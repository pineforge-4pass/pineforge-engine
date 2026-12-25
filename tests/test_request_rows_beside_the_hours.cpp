#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The data can have rows before the open and behind the close although the run gives the regular
// hours alone. "On a `regular` chart within the day such a bar is in no requested day, week or month:
// each of these ends with the last bar that opens inside the hours. A chart bar that the run joins can
// go on behind the close", as one of an hour, of 90 minutes and of four hours does here. "It keeps all of
// its bars, and the requested day ends with the last one of them before the close." So the same rows show
// the same day on each of these charts. "A chart of days, weeks or months that the run joins from shorter
// bars leaves such bars out, too". One row alone at the close belongs to its day: "A bar that opens exactly
// at the close of a day is the print there if no other bar follows it before the next session." Not so
// where the data have rows before the open. Then it is late trading, like the bar from 16:00 on in a
// share's bars of four hours that begin at 04:00 (docs/pages/mtf.md).
// By the clock that begins a day at its open, Monday's early rows lie in the week before: they
// don't keep it open. A week or a month that began before the data is left out, also where only
// such rows would tell of it.
//
// That holds for a request that is written in the script, alone or beside others, for one that the
// script makes while it runs and for one inside another request, with lookahead, with gaps and in
// Heikin-Ashi bars, and in a live run as over history. The dates, the hours and the volumes are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int width = 15;                 // of a row, in minutes
constexpr int opens = 570, closes = 960;  // the hours 0930-1600, in minutes of the day
constexpr int short_close = 780, short_end = 870;
constexpr int behind_utc = 300;           // New York in winter

// The volumes of a row inside the hours, before the open and behind the close. A sum of them
// tells how many rows of each kind it has.
constexpr double inside = 1, early = 10'000, late = 100'000'000;
std::string told(double volume) {
    const auto all = static_cast<long long>(volume);
    if (!all) return "nothing";
    return std::to_string(all % 10'000) + '+' + std::to_string(all / 10'000 % 10'000) + '+'
        + std::to_string(all / 100'000'000);
}

// Days since 1970-01-01, and the place of such a day in its week: Monday is 1.
constexpr Stamp on(int year, int month, int date) {
    return native_calendar::native_civil_days(year, month, date);
}
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }

struct Case {
    const char* name;
    Stamp first, last;      // the dates of the rows
    int before, behind;     // how many rows each date has before its open and from its close on
    std::vector<std::string> timeframes;
    std::vector<std::string> charts{"15", "60", "90", "240", "D"};
    Stamp short_day = 0;    // closes at 13:00 by a list of all trading days, with rows up to 14:30
    bool by_date = false;   // told by its date alone instead, without that list
};

struct Ask {
    std::string timeframe;
    bool made;  // by the script while it runs, else it is written there
    bool ahead = false, gaps = false, heikin = false;
    bool inside = false;  // made in the expression of a request for the chart's own bars
};
std::string words(const Ask& ask) {
    return ask.timeframe + (ask.made ? ", made while it runs" : ", written in the script")
        + (ask.ahead ? ", lookahead" : "") + (ask.gaps ? ", gaps" : "") + (ask.heikin ? ", Heikin-Ashi" : "")
        + (ask.inside ? ", inside another request" : "");
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    const Ask& ask;
    double value = 0;

    Made(source::PineRuntimeSecurityCursor made, const Ask& asked) : cursor(std::move(made)), ask(asked) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete || ask.ahead) value = bar.volume; },
                    [&] { if (ask.gaps) value = 0; });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps the volume that each request shows on each chart bar, 0 where it shows nothing.
struct Chart final : source::PineStrategyHost {
    const std::vector<Ask>& asks;
    const std::string& own;            // the chart's timeframe
    std::vector<std::size_t> written;  // their places in the list
    std::vector<double> shown;
    std::vector<std::pair<Stamp, std::vector<double>>> reads;  // with the chart bar's time

    Chart(const std::vector<Ask>& list, const std::string& chart) : asks(list), own(chart), shown(list.size(), 0) {
        if (std::any_of(asks.begin(), asks.end(), [](const Ask& ask) { return ask.made; }))
            runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        written.clear();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (asks[i].made) continue;
            register_security_eval(static_cast<int>(written.size()), asks[i].timeframe, input_tf_,
                                   asks[i].ahead, asks[i].gaps);
            written.push_back(i);
        }
        // The one around the others comes last.
        if (std::any_of(asks.begin(), asks.end(), [](const Ask& ask) { return ask.inside; }))
            register_security_eval(static_cast<int>(written.size()), own, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (place == written.size()) {
            if (complete) make(true);
            return;
        }
        const auto i = written[place];
        if (complete || asks[i].ahead) shown[i] = bar.volume;
    }
    void clear_security(int id) override {
        if (static_cast<std::size_t>(id) < written.size()) shown[written[static_cast<std::size_t>(id)]] = 0;
    }
    void on_source_bar(const Bar& bar) override {
        make(false);
        reads.emplace_back(bar.timestamp, shown);
    }
    // The requests that the script makes now, in its body or inside another one.
    void make(bool inside) {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made || ask.inside != inside) continue;
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(ask.timeframe, ask.ahead, ask.gaps, false, ask.heikin), ask);
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
    }
};

struct ChartBar {
    Stamp opened;  // in minutes since 1970, by the clock of the exchange
    bool trades;   // it opens inside the hours of a date with trading, or is the print at their close
    double volume = 0;
};

struct Market {
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
    std::vector<ChartBar> bars;
    std::vector<Bar> joined;  // the same bars, each with all of its rows
    SessionDates list;        // all trading days, where the case has a short one
};

Market market_of(const Case& c, const std::string& chart) {
    Market market;
    for (Stamp date = c.first; date <= c.last; ++date)
        if (weekday(date) <= 5) market.dates.push_back(date);
    const auto close_of = [&](Stamp date) { return date == c.short_day ? short_close : closes; };
    const int length = chart == "D" ? 1440 : std::stoi(chart);
    const bool prints = c.behind == 1 && !c.before;  // the row at a close is the print there
    for (const Stamp date : market.dates) {
        const int close = close_of(date), end = date == c.short_day ? short_end : close + c.behind * width;
        for (int at = opens - c.before * width; at < end; at += width) {
            const double price = static_cast<double>(market.rows.size() + 1);
            market.rows.push_back({price, price, price, price, at < opens ? early : at < close ? inside : late,
                                   (date * 1440 + at + behind_utc) * minute});
            // expectation corrected: on the chart of days the early rows were in the bar before and the
            // late ones in their day's -> in none, because that chart holds the rows inside the hours
            // and the print at the close alone, as a requested day does (docs/pages/mtf.md).
            if (chart == "D" && (at < opens || (at >= close && !prints))) continue;
            // The chart cuts its bars from the open on, also before it and behind the close.
            const int cell = at < opens ? (at - opens + 1) / length - 1 : (at - opens) / length;
            const Stamp opened = date * 1440 + opens + cell * length, day = opened / 1440;
            if (market.bars.empty() || market.bars.back().opened != opened) {
                const bool print = prints && opened % 1440 == close_of(day);
                const bool held = print || (opened % 1440 >= opens && opened % 1440 < close_of(day));
                market.bars.push_back(
                    {opened, held && std::binary_search(market.dates.begin(), market.dates.end(), day)});
                market.joined.push_back({price, price, price, price, 0, (opened + behind_utc) * minute});
            }
            market.joined.back().high = market.joined.back().close = price;
            market.joined.back().volume += market.rows.back().volume;
            // expectation corrected: on the chart of 60 minutes the short Friday's day, week and month
            // had the two late rows in the chart bar of 12:30 -> none of them, because a day that
            // closed early for two recorded shares lies nearer to the last row before the close than
            // to the later ones of that chart bar (docs/pages/timeframes.md).
            // expectation corrected: there every other day, its week and its month had the late rows in the
            // chart bar of 15:30 -> none of them, because a requested day ends with the last bar before the
            // close wherever the run has such bars, as in 1.16.0 (docs/pages/mtf.md).
            if (at < close || prints) market.bars.back().volume += market.rows.back().volume;
        }
    }
    if (c.short_day && !c.by_date)  // it goes on behind the data
        for (Stamp date = c.first; date <= c.last + 7; ++date)
            if (weekday(date) <= 5)
                market.list.emplace_back((date * 1440 + opens + behind_utc) * minute,
                                         (date * 1440 + close_of(date) + behind_utc) * minute);
    return market;
}

// Names the period that holds a date: a pair by its number, a week by its Monday, a month by the
// first weekday in it. Pairs count the dates with rows, from 1 January on.
Stamp period(const std::string& timeframe, const std::vector<Stamp>& dates, Stamp date) {
    if (timeframe == "D") return date;
    if (timeframe == "2D") return (std::upper_bound(dates.begin(), dates.end(), date) - dates.begin() + 1) / 2;
    if (timeframe == "W") return date - weekday(date) + 1;
    const auto civil = native_calendar::native_civil_date(date);
    Stamp first = on(static_cast<int>(civil.year), civil.month, 1);
    while (weekday(first) > 5) ++first;
    return first;
}

// What each chart bar shows of the request.
std::vector<double> expected(const Case& c, const Market& market, const Ask& ask) {
    struct Requested {
        Stamp name;
        std::size_t first, last;  // chart bars
        double volume;
    };
    std::vector<Requested> all;
    for (std::size_t i = 0; i < market.bars.size(); ++i) {
        const auto& bar = market.bars[i];
        if (!bar.trades) continue;
        const Stamp name = period(ask.timeframe, market.dates, bar.opened / 1440);
        if (all.empty() || all.back().name != name) all.push_back({name, i, i, 0});
        all.back().last = i;
        all.back().volume += bar.volume;
    }
    std::vector<double> want(market.bars.size());
    const bool counted = ask.timeframe == "D" || ask.timeframe == "2D";
    for (std::size_t n = 0; n < all.size(); ++n) {
        const auto& requested = all[n];
        if (!counted && requested.name < c.first) continue;  // it began before the data
        // Behind the last date only the day is over.
        if (!ask.ahead && n + 1 == all.size() && ask.timeframe != "D") break;
        const auto from = ask.ahead ? requested.first : requested.last;
        std::fill(want.begin() + static_cast<std::ptrdiff_t>(from),
                  ask.gaps ? want.begin() + static_cast<std::ptrdiff_t>(from) + 1 : want.end(), requested.volume);
    }
    return want;
}

// How the rows come: over history, one by one in a live run, or as a feed beside the chart's own bars.
enum class Way { history, live, beside };
constexpr const char* way_names[]{"", ", live", ", the rows beside the chart's bars"};

bool check(const Case& c, const std::string& chart, const std::vector<Ask>& asks, Way way = Way::history) {
    const Market market = market_of(c, chart);
    const auto& [dates, rows, bars, joined, list] = market;
    Chart host(asks, chart);
    host.set_syminfo_type("index");
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session("0930-1600");
    bool played = list.empty() || host.set_symbol_calendar(list);
    if (c.by_date) {
        const auto date = native_calendar::native_civil_date(c.short_day);
        played = host.add_session_correction(
            static_cast<int>(date.year * 10'000 + date.month * 100 + date.day), "0930-1300");
    }
    const int count = static_cast<int>(rows.size());
    if (way == Way::live) {
        // The first half is there when the live run begins.
        const std::size_t known = rows.size() / 2;
        played = played && host.stream_begin(rows.data(), static_cast<int>(known), std::to_string(width), chart);
        for (auto i = known; played && i < rows.size(); ++i) played = host.stream_push_bar(rows[i]);
        played = played && host.stream_end(false);
    } else if (way == Way::beside) {
        played = played && host.set_aux_security_feed(rows.data(), count, std::to_string(width));
        if (played) host.run(joined.data(), static_cast<int>(joined.size()), chart, chart);
    } else if (played) {
        host.run(rows.data(), count, std::to_string(width), chart);
    }
    const std::string name = std::string(c.name) + ", chart " + chart + way_names[static_cast<int>(way)]
        + (asks.size() == 1 ? ", alone" : "");
    // The last chart bar isn't calculated where rows are missing at its end.
    bool same = host.reads.size() == bars.size() || host.reads.size() + 1 == bars.size();
    for (std::size_t i = 0; same && i < host.reads.size(); ++i)
        same = host.reads[i].first == (bars[i].opened + behind_utc) * minute;
    if (!played || host.last_run_status() || !host.last_error().empty() || !same) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars.size() << " chart bars without an error, got "
                  << host.reads.size() << ", status " << host.last_run_status() << ", error '" << host.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const auto want = expected(c, market, asks[request]);
        for (std::size_t i = 0; i < host.reads.size(); ++i) {
            const double got = host.reads[i].second[request];
            if (got == want[i]) continue;
            const auto date = native_calendar::native_civil_date(bars[i].opened / 1440);
            const auto at = bars[i].opened % 1440;
            std::cerr << "FAIL [" << name << "] " << words(asks[request]) << ", chart bar " << date.year << '-'
                      << date.month << '-' << date.day << ' ' << at / 60 << (at % 60 < 10 ? ":0" : ":") << at % 60
                      << ": expected rows inside+before+behind " << told(want[i]) << ", got " << told(got) << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    // From Monday, 1 January 2024, on every period begins with the data. January ends on a
    // Wednesday. From Thursday, 19 December 2024, on the first week and the first month are cut.
    const Stamp whole = on(2024, 1, 1), whole_end = on(2024, 2, 6);
    const Stamp cut = on(2024, 12, 19), cut_end = on(2025, 2, 4);
    const std::vector<std::string> every{"D", "2D", "W", "M"}, longer{"W", "M"};
    std::vector<Case> cases;
    const struct {
        const char* name;
        int before, behind;
    } kinds[] = {{"a row at the close", 0, 1}, {"early rows", 6, 0}, {"late rows", 0, 16},
                 {"early and late rows", 6, 16}, {"early rows and one at the close", 6, 1}};
    for (const auto& kind : kinds) {
        cases.push_back({kind.name, whole, whole_end, kind.before, kind.behind, every});
        cases.push_back({kind.name, cut, cut_end, kind.before, kind.behind, longer});
    }
    cases.push_back({"early rows, and a short Friday by the list", whole, whole_end, 6, 0, {"D", "W", "M"},
                     {"15", "60"}, on(2024, 1, 12)});
    cases.push_back({"early rows, and a short Friday by its date", whole, whole_end, 6, 0, every,
                     {"15", "60"}, on(2024, 1, 12), true});
    const std::vector<std::string> over_the_close{"60", "90", "240"};
    cases.push_back({"late rows, and a short Friday by the list", whole, whole_end, 0, 16, {"D", "W", "M"},
                     over_the_close, on(2024, 1, 12)});
    cases.push_back({"late rows, and a short Friday by its date", whole, whole_end, 0, 16, every,
                     over_the_close, on(2024, 1, 12), true});

    bool ok = true;
    for (const auto& c : cases) {
        for (const auto& chart : c.charts) {
            // Whether a chart bar goes on behind the close, in data that no period began before, and whether
            // it has late trading there, not the print at the close alone.
            const bool goes_on = c.first == whole
                && std::count(over_the_close.begin(), over_the_close.end(), chart) > 0;
            const bool trades_late = goes_on && c.before + c.behind > 1 && c.behind;
            std::vector<Ask> asks;
            for (const auto& timeframe : c.timeframes) {
                if (timeframe == chart) continue;  // the chart's own bars
                // Alone it can be a series of the engine itself, which knows nothing of the script.
                ok &= check(c, chart, {{timeframe, false}});
                for (const bool made : {false, true}) {
                    asks.push_back({timeframe, made});
                    asks.push_back({timeframe, made, true});
                    asks.push_back({timeframe, made, false, true});
                }
                asks.push_back({timeframe, true, false, false, true});
                if (!trades_late) continue;
                for (const bool ahead : {false, true}) asks.push_back({timeframe, true, ahead, false, false, true});
            }
            ok &= check(c, chart, asks);
            // With lookahead a live run shows a period as far as it has come.
            asks.erase(std::remove_if(asks.begin(), asks.end(), [](const Ask& ask) { return ask.ahead; }), asks.end());
            if (chart == "15") ok &= check(c, chart, asks, Way::live);
            // Beside a feed only a request that is written in the script and has no lookahead reads its rows.
            asks.erase(std::remove_if(asks.begin(), asks.end(), [](const Ask& ask) { return ask.made; }), asks.end());
            if (goes_on && !c.before) ok &= check(c, chart, asks, Way::beside);
        }
    }
    return ok ? 0 : 1;
}
