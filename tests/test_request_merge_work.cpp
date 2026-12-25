#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/native_execution_consumer.hpp"
#include "../src/source/pine_host_reads.hpp"
#include "../src/timezone.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// A request on a finer feed asks the calendar at the edges of a stretch. The bars
// between them join its bucket and ask nothing: one-minute bars need no more
// questions than five-minute bars of the same hours, whether or not the symbol has
// a list of trading days or trades in the evening before each of them, and with
// lookahead as without it. That goes too for the bars of a month that began before
// the data, which the request leaves out, also beside a listed holiday, for a daily
// chart, whose own bars tell the weeks and months apart, for periods of two days, and
// for a request that reads the chart's own bars, or reads ahead in them. The bars
// between the edges don't take the whole step either, also where the run joins the
// chart from them. A request with rows of its own whose buckets end inside a bar of
// the chart asks the calendar with every bar, but reads no time frame from its text
// again. The dates and prices are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr int opens = 9 * 60, closes = 15 * 60;     // from Monday to Friday
constexpr int dusk = 17 * 60, night = 25 * 60;      // on the trading day before, Friday's for a Monday
constexpr int weeks = 2, friday = -3;               // the first day of the month, before the chart

struct Asked {
    std::uint64_t texts = 0, searches = 0, lookups = 0, steps = 0, rounds = 0;
};

// When a request reads a period: once it has ended, or whole with its first bar,
// there with gaps or without them.
enum class Reads { ended, whole, gapped };

class Host final : public source::PineStrategyHost {
public:
    Host(const char* request, Reads reads, bool evenings) : request_(request), reads_(reads) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(evenings ? "1700-0100,0900-1500" : "0900-1500:23456");
    }

    std::vector<Asked> asked;  // so far, as each bar of the chart begins its calculation
    int periods = 0;           // that the request has read
    double volume = 0;         // of all of them

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, request_, input_tf_, reads_ != Reads::ended, reads_ == Reads::gapped);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (reads_ == Reads::ended && !complete) return;
        ++periods;
        volume += bar.volume;
    }
    void on_source_bar(const Bar&) override {
        asked.push_back({Scope::timeframes_read_for_test, Scope::days_searched_for_test,
                         Scope::calendar_lookups_for_test, source::detail::request_steps_for_test,
                         source::detail::request_rounds_for_test});
    }

    const char* const request_;
    const Reads reads_;
};

template<class Visit>
void each_day(int first, int count, const Visit& visit) {
    for (int date = first; date < count * 7; ++date)
        if ((date + 7) % 7 < 5) visit(monday + date * day_ms);
}

std::vector<Bar> bars_of(int minutes, int first = 0, bool evenings = false) {
    std::vector<Bar> bars;
    const auto trade = [&](std::int64_t midnight, int from, int until) {
        for (int time = from; time < until; time += minutes)
            bars.push_back({100, 100, 100, 100, 1, midnight + time * minute});
    };
    each_day(first, weeks, [&](std::int64_t midnight) {
        const bool begins_week = (midnight - monday) % (7 * day_ms) == 0;
        if (evenings) trade(midnight - (begins_week ? 3 : 1) * day_ms, dusk, night);
        trade(midnight, opens, closes);
    });
    return bars;
}

struct Request {
    const char* timeframe;
    int periods;    // in both weeks
    bool listed;    // the symbol has a list of its days
    Reads reads;
    bool own;       // the bars are the chart's own
    bool evenings;  // each day has one before it
    bool own_row = false;  // its first period comes ready-made, from a feed of its width
    bool daily = false;    // the chart has one bar a day
    bool served = false;   // the exchange's daily bars are there as well
    bool holiday = false;  // the first Wednesday is one, without bars
    bool joined = false;   // the run joins the bars of the chart from these
};

// What the hours from the first to the last bar of the chart ask, with bars of `minutes`
// beside those of the chart or in their place.
std::optional<Asked> run(const Request& request, int minutes) {
    const int width = request.own ? minutes : request.daily ? 1440 : 60;
    const auto name = request.daily ? std::string("1D") : std::to_string(width);
    const auto traded_bars = [&](std::vector<Bar> bars) {
        const auto off = monday + 2 * day_ms;
        if (request.holiday)
            bars.erase(std::remove_if(bars.begin(), bars.end(), [&](const Bar& bar) {
                return off <= bar.timestamp && bar.timestamp < off + day_ms;
            }), bars.end());
        return bars;
    };
    // With evenings the chart itself begins on that Friday. Its first bar then shows that the
    // day was off, and the month begins there. One that is left out needs a later start. Where
    // the first period comes ready-made, the finer bars begin with it.
    const int start = request.evenings && !request.periods ? 1 : 0;
    const auto chart = traded_bars(bars_of(width, start, request.evenings));
    const auto finer = traded_bars(
        bars_of(minutes, request.evenings || request.own_row || request.joined ? start : friday, request.evenings));
    // The list goes on after the last bar: a week that ends it has no known end.
    SessionDates days;
    each_day(friday, weeks + 1, [&](std::int64_t midnight) {
        days.emplace_back(midnight + opens * minute, midnight + closes * minute);
    });
    const Bar row{100, 100, 100, 100, 90.0 / minutes, monday + opens * minute};
    const auto official = bars_of(1440, friday);
    Host host(request.timeframe, request.reads, request.evenings);
    const bool taken = (!request.listed || host.set_symbol_calendar(days))
        && (!request.holiday || host.add_session_holiday(20300306))
        && (!request.own_row || host.set_native_security_feed(request.timeframe, &row, 1))
        && (!request.served
            || host.set_native_security_feed("D", official.data(), static_cast<int>(official.size())))
        && (request.own || request.joined
            || host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), std::to_string(minutes)));
    const auto& bars = request.joined ? finer : chart;
    const auto input = request.joined ? std::to_string(minutes) : name;
    if (taken) host.run(bars.data(), static_cast<int>(bars.size()), input, name);
    // A period that is read whole with its first bar is put together from the chart's bars.
    const int read = request.reads == Reads::ended ? minutes : width;
    const int traded = closes - opens + (request.evenings ? night - dusk : 0);
    // A day, a week and a month have the official prices of the daily bars, on a daily chart the
    // chart's own. One of these has a volume of one. Beside the exchange's daily bars two days are put
    // together from the finer ones.
    // expectation corrected: a volume of 720 and 3600 for two days on a daily chart -> 10, because they
    // are made of the chart's own days now, as their close shows on TradingView (recorded).
    const bool of_days = request.daily || (request.served && request.timeframe[0] > '9');
    const double volume = !request.periods ? 0 : weeks * 5 * (of_days ? 1 : traded / read);
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty() || host.asked.size() != chart.size()
        || host.periods != request.periods || host.volume != volume) {
        std::cerr << "NOT COMPARED " << request.timeframe << " from bars of " << minutes
                  << (request.evenings ? " with evenings" : "") << ": expected "
                  << chart.size() << " bars, " << request.periods << " periods with a volume of "
                  << volume << " and no error, got " << host.asked.size() << " bars, " << host.periods
                  << " periods with " << host.volume << ", '" << host.last_error() << "'\n";
        return std::nullopt;
    }
    const auto &first = host.asked.front(), &last = host.asked.back();
    return Asked{last.texts - first.texts, last.searches - first.searches, last.lookups - first.lookups,
                 last.steps - first.steps, last.rounds - first.rounds};
}

std::optional<std::int64_t> next_open(const void* bars, std::size_t position) {
    const auto& all = *static_cast<const std::vector<Bar>*>(bars);
    return position + 1 < all.size() ? all[position + 1].timestamp : std::numeric_limits<std::int64_t>::max();
}

// The inputs that build the chart's own bars go the same way. This is how many of
// them are taken with all the questions about the end of a chart bar.
std::uint64_t asking_inputs(const char* chart, int minutes) {
    const auto inputs = bars_of(minutes);
    NativeRunSpec spec;
    spec.input_tf = std::to_string(minutes);
    spec.script_tf = chart;
    spec.timezone = "UTC";
    spec.session = "0900-1500:23456";
    const Scope call;  // as within a run
    ScriptBucketCursor walk(spec, {}, inputs.front().timestamp, inputs.back().timestamp, {next_open, &inputs});
    const auto before = Scope::full_steps_for_test;
    for (const auto& input : inputs) walk.next(input);
    return Scope::full_steps_for_test - before;
}
}  // namespace

int main() {
    // The periods without evenings and with them, where that is asked for. The first Monday
    // is the year's 45th weekday, so it begins a period of two days.
    constexpr struct { const char* timeframe; int plain, with_evenings; } requests[] = {
        {"120", 30, 70}, {"240", 20, 40}, {"1440", 10, -1}, {"D", 10, 10}, {"2D", 5, -1}, {"W", 2, 2}, {"M", 0, 0}};
    constexpr struct { const char* name; Reads reads; bool own, daily; } ways[] = {
        {"", Reads::ended, false, false}, {", with lookahead", Reads::whole, false, false},
        {", with lookahead and gaps", Reads::gapped, false, false},
        {", on a daily chart", Reads::ended, false, true},
        {", from the chart's bars", Reads::ended, true, false},
        {", with lookahead in the chart's bars", Reads::whole, true, false}};
    constexpr struct { const char* name; bool listed, evenings, served, holiday; } symbols[] = {
        {"", true, false, false, false}, {", no list", false, false, false, false},
        {", no list, with evenings", false, true, false, false},
        {", no list, with the exchange's daily bars", false, false, true, false},
        {", no list, with a holiday", false, false, false, true}};
    bool ok = true;
    for (const auto& [symbol, listed, evenings, served, holiday] : symbols) {
        for (const auto& [name, reads, own, daily] : ways) {
            // Without a list the kernel feeds such a request itself.
            if (own && reads == Reads::ended && !listed) continue;
            // An evening apart from its day is a bar of its own in bars_of().
            if (daily && evenings) continue;
            // Those daily bars tell when a period ends. One that is read whole ends before.
            if (served && (reads != Reads::ended || own)) continue;
            // Beside a holiday the chart asks for each of its own bars.
            if (holiday && own) continue;
            for (const auto& [timeframe, plain, with_evenings] : requests) {
                const int periods = evenings ? with_evenings : plain;
                // Only two days, a week and a month are longer than a bar of the daily chart.
                if (periods < 0 || (daily && plain > 5)) continue;
                // Two days are counted from the year's first one, and the list begins later.
                if (timeframe == std::string("2D") && (listed || reads != Reads::ended)) continue;
                // Beside a holiday a period that is read asks for each bar, a left-out one doesn't.
                if (holiday && plain) continue;
                const Request request{timeframe, periods, listed, reads, own, evenings, false, daily, served, holiday};
                const auto five = run(request, 5), one = run(request, 1);
                if (!five || !one) {
                    ok = false;
                    continue;
                }
                // Finer bars go round the requests several at a time. The chart's own don't go round.
                const bool same = one->texts <= five->texts && one->searches <= five->searches
                    && one->lookups <= five->lookups && one->steps <= five->steps
                    && one->rounds <= five->rounds && (one->rounds == 0) == own;
                (same ? std::cout : std::cerr)
                    << (same ? "" : "FAIL ") << timeframe << symbol << name
                    << ": texts read, days searched, calendars looked up, whole steps and rounds: "
                    << five->texts << ", " << five->searches << ", " << five->lookups << ", " << five->steps
                    << ", " << five->rounds << " with bars of five minutes, " << one->texts << ", " << one->searches
                    << ", " << one->lookups << ", " << one->steps << ", " << one->rounds
                    << " with bars of one, expected no more\n";
                ok = ok && same;
            }
        }
    }
    for (const char* chart : {"60", "240", "D"}) {
        const auto five = asking_inputs(chart, 5), one = asking_inputs(chart, 1);
        const bool same = five && one && one <= five;
        (same ? std::cout : std::cerr)
            << (same ? "" : "FAIL ") << "a chart of " << chart << ": " << five << " asking inputs of five minutes, "
            << one << " of one, expected no more\n";
        ok = ok && same;
    }
    const Request ready{"90", 40, false, Reads::ended, false, false, true};
    const auto five = run(ready, 5), one = run(ready, 1);
    const bool same = five && one && one->texts <= five->texts;
    if (five && one) {
        (same ? std::cout : std::cerr)
            << (same ? "" : "FAIL ") << ready.timeframe << ", its first period ready-made: texts read: "
            << five->texts << " with bars of five minutes, " << one->texts
            << " with bars of one, expected no more\n";
    }
    ok = ok && same;
    // The chart joins its bars by questions of its own, so the whole steps alone are compared there.
    constexpr struct { const char* timeframe; int periods; } asked[] = {{"1440", 10}, {"D", 10}, {"2D", 5}, {"W", 2}};
    for (const bool listed : {true, false}) {
        for (const auto& [timeframe, periods] : asked) {
            // Two days are counted from the year's first one, and the list begins later.
            if (listed && timeframe == std::string("2D")) continue;
            Request joined{timeframe, periods, listed, Reads::ended, false, false};
            joined.joined = true;
            const auto five = run(joined, 5), one = run(joined, 1);
            const bool same = five && one && one->steps <= five->steps;
            if (five && one) {
                (same ? std::cout : std::cerr)
                    << (same ? "" : "FAIL ") << timeframe << (listed ? "" : ", no list")
                    << ", on a chart that the run joins: whole steps: " << five->steps << " with bars of five minutes, "
                    << one->steps << " with bars of one, expected no more\n";
            }
            ok = ok && same;
        }
    }
    return ok ? 0 : 1;
}
