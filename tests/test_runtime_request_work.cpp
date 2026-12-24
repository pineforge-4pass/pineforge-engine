#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/timezone.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A request whose time frame is known only during the run asks the calendar at the edges
// of a stretch, as a registered one does. The bars between them ask nothing: one-minute
// bars need no more questions than five-minute bars of the same hours, with lookahead as
// without it, with a list of trading days as without one, and beside the exchange's daily
// bars as without them. That goes too for the bars of a month that began before the data,
// which the request leaves out, and for an array from the rows beside the chart. The dates
// and prices are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr int opens = 9 * 60, closes = 15 * 60;     // from Monday to Friday
constexpr int weeks = 2, friday = -3;               // the first day of the month, before the data

struct Asked {
    std::uint64_t texts = 0, searches = 0, lookups = 0, buckets = 0;
};
Asked asked_so_far() {
    return {Scope::timeframes_read_for_test, Scope::days_searched_for_test,
            Scope::calendar_lookups_for_test, Scope::buckets_asked_for_test};
}

struct Request {
    const char* timeframe;
    bool array, ahead, listed, served;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Request& request) : request_(request) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }

    Asked asked;           // by the request alone, from the second bar of the chart on
    std::size_t bars = 0;  // of the chart
    int periods = 0;       // that the request has read
    double volume = 0;     // of all of them

private:
    void configure_security_evaluators() override { security_eval_states_.clear(); }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override {
        if (!cursor_)
            cursor_.emplace(make_runtime_security_cursor(request_.timeframe, request_.ahead, false, request_.array));
        const auto before = asked_so_far();
        cursor_->feed({bar, bars, bars + 1}, [&](const Bar& requested, bool) {
            ++periods;
            volume += requested.volume;
        }, [] {});
        const auto after = asked_so_far();
        if (!bars++) return;
        asked.texts += after.texts - before.texts;
        asked.searches += after.searches - before.searches;
        asked.lookups += after.lookups - before.lookups;
        asked.buckets += after.buckets - before.buckets;
    }

    const Request request_;
    std::optional<source::PineRuntimeSecurityCursor> cursor_;
};

template<class Visit>
void each_day(int first, int count, const Visit& visit) {
    for (int date = first; date < count * 7; ++date)
        if ((date + 7) % 7 < 5) visit(monday + date * day_ms);
}

// Bars of so many minutes, each with as much volume, so the same hours have the same.
std::vector<Bar> bars_of(int minutes) {
    std::vector<Bar> bars;
    each_day(0, weeks, [&](std::int64_t midnight) {
        for (int time = opens; time < closes; time += minutes)
            bars.push_back({100, 100, 100, 100, static_cast<double>(minutes), midnight + time * minute});
    });
    return bars;
}

struct Played {
    Asked asked;
    int periods;
    double volume;
};

// The chart's own bars have so many minutes. An array takes them beside a chart of 60.
std::optional<Played> play(const Request& request, int minutes) {
    const auto rows = bars_of(minutes), chart = request.array ? bars_of(60) : rows;
    const auto name = std::to_string(request.array ? 60 : minutes);
    // The list goes on after the last bar: a week that ends it has no known end.
    SessionDates days;
    each_day(friday, weeks + 1, [&](std::int64_t midnight) {
        days.emplace_back(midnight + opens * minute, midnight + closes * minute);
    });
    std::vector<Bar> daily;
    each_day(0, weeks, [&](std::int64_t midnight) {
        daily.push_back({100, 100, 100, 100, closes - opens, midnight + opens * minute});
    });
    Host host(request);
    const bool taken = (!request.listed || host.set_symbol_calendar(days))
        && (!request.served || host.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size())))
        && (!request.array
            || host.set_aux_security_feed(rows.data(), static_cast<int>(rows.size()), std::to_string(minutes)));
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()), name, name);
    if (taken && host.last_run_status() == 0 && host.last_error().empty() && host.bars == chart.size())
        return Played{host.asked, host.periods, host.volume};
    std::cerr << "NOT COMPARED " << request.timeframe << " from bars of " << minutes << ": expected " << chart.size()
              << " bars and no error, got " << host.bars << ", '" << host.last_error() << "'\n";
    return std::nullopt;
}
}  // namespace

int main() {
    constexpr struct { const char* timeframe; bool array, left_out; } requests[] = {
        {"120", false, false}, {"240", false, false}, {"1440", false, false}, {"D", false, false},
        {"W", false, false}, {"M", false, true}, {"30", true, false}};
    bool ok = true;
    for (const int days : {0, 1, 2, 3}) {
        const bool listed = days % 2 == 0, served = days > 1;
        for (const bool ahead : {false, true}) {
            for (const auto& [timeframe, array, left_out] : requests) {
                if (array && ahead) continue;
                const Request request{timeframe, array, ahead, listed, served};
                const auto five = play(request, 5), one = play(request, 1);
                if (!five || !one) {
                    ok = false;
                    continue;
                }
                const bool read = five->periods == one->periods && five->volume == one->volume
                    && (one->periods == 0) == left_out;
                const auto &a = five->asked, &b = one->asked;
                const bool same = read && b.texts <= a.texts && b.searches <= a.searches
                    && b.lookups <= a.lookups && b.buckets <= a.buckets;
                (same ? std::cout : std::cerr)
                    << (same ? "" : "FAIL ") << timeframe << (array ? ", an array" : "")
                    << (listed ? "" : ", no list") << (served ? ", beside daily bars" : "")
                    << (ahead ? ", with lookahead" : "")
                    << ": texts read, days searched, calendars looked up and buckets asked for: "
                    << a.texts << ", " << a.searches << ", " << a.lookups << ", " << a.buckets
                    << " with bars of five minutes, " << b.texts << ", " << b.searches << ", " << b.lookups << ", "
                    << b.buckets << " with bars of one, expected no more; periods and volume " << five->periods << ", "
                    << five->volume << " and " << one->periods << ", " << one->volume << ", expected the same\n";
                ok = ok && same;
            }
        }
    }
    return ok ? 0 : 1;
}
