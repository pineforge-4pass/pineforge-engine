#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A chart bar shows the last requested bar that is over by its own end. Each trading day ends with a
// short chart bar here, and some days don't have it. The run is given all of its trading days, so it
// knows that such a day goes on behind its last bar. A missing bar never ends a day: what would end
// with it comes with the next day's first bar. That rule was recorded on TradingView, and
// docs/pages/timeframes.md has it: "Where the chart's bars stop before that, the value comes with the
// first bar of the next trading day."
// Only on hours that begin at night the last whole bar ends the day where none comes in the short rest
// behind it. A live run doesn't know that none comes, and waits there, too (docs/pages/streaming.md).
// It is the same for every kind of symbol, whether the chart's bars come in whole, with finer ones
// beside them or made of finer ones, over history and live, for a request that is known before the run
// and for one that the script makes. The dates, the hours and the prices are made up.
//
// "A request inside the expression of another one runs as on a chart of the outer timeframe"
// (docs/pages/mtf.md). So inside a request of 15 minutes the same holds on a chart of a day, whose own
// bar reaches the close, and on one of 5 minutes, for whose bars the rest behind the last whole 15
// minutes can still be long enough. Each bar of that request shows what a chart bar of 15 minutes does.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp width = 15 * minute, finer = 5 * minute;  // a chart bar and a finer one

// January 2030. The 1st is a Tuesday, and a date that 7 divides is a Monday.
constexpr Stamp midnight(int date) { return (native_calendar::native_civil_days(2030, 1, 1) + date - 1) * day; }
constexpr bool trades(int date) { return date % 7 < 5; }

struct Market {
    const char *name, *hours;
    std::vector<std::pair<int, int>> parts;  // of a trading day, in minutes from midnight of its date
    bool night = false;  // the first part opens on the evening of the weekday before
};

struct Span {
    Stamp opens, ends;
};

std::vector<Span> parts_of(const Market& market, int date) {
    std::vector<Span> parts;
    for (const auto& [opens, closes] : market.parts) {
        const auto from = midnight(!market.night || !parts.empty() ? date : date % 7 ? date - 1 : date - 3);
        parts.push_back({from + opens * minute, from + closes * minute});
    }
    return parts;
}

struct ChartBar {
    Stamp opens, ends;
    int date;
};

// From Monday, the 7th, to 10:00 on Monday, the 21st. These days lack their last bar: a Thursday that
// ends a pair of days, and both Fridays, which end a week.
constexpr int without_last[]{10, 11, 18};

std::vector<ChartBar> chart_of(const Market& market) {
    std::vector<ChartBar> bars;
    for (int date = 7; date <= 21; ++date) {
        if (!trades(date)) continue;
        const auto parts = parts_of(market, date);
        auto stops = date == 21 ? midnight(date) + 600 * minute : parts.back().ends;
        if (std::count(std::begin(without_last), std::end(without_last), date))
            stops -= (parts.back().ends - parts.back().opens) % width;
        for (const auto& part : parts)
            for (auto at = part.opens; at < std::min(part.ends, stops); at += width)
                bars.push_back({at, std::min(at + width, part.ends), date});
    }
    return bars;
}

constexpr const char* timeframes[]{"45", "240", "D", "2D", "W"};
constexpr std::size_t asked = std::size(timeframes);

// The bars of a timeframe on the days that the run lists: all from the 1st to the 31st. Pairs of days
// count from the 1st.
std::vector<Span> bars_of(const Market& market, const std::string& timeframe) {
    std::vector<Span> bars;
    int place = 0;
    for (int date = 1; date <= 31; ++date) {
        if (!trades(date)) continue;
        const auto parts = parts_of(market, date);
        const bool goes_on = timeframe == "W" ? date % 7 != 0 : timeframe == "2D" && place % 2 != 0;
        ++place;
        if (timeframe == "45" || timeframe == "240") {
            const Stamp length = std::stoi(timeframe) * minute;
            for (const auto& part : parts)
                for (auto at = part.opens; at < part.ends; at += length)
                    bars.push_back({at, std::min(at + length, part.ends)});
        } else if (goes_on && !bars.empty()) {
            bars.back().ends = parts.back().ends;
        } else {
            bars.push_back({parts.front().opens, parts.back().ends});
        }
    }
    return bars;
}

// What each chart bar shows: how many chart bars had come when the requested bar ended, 0 for none.
std::vector<double> expected(const Market& market, const std::string& timeframe,
                             const std::vector<ChartBar>& chart, bool live) {
    const auto bars = bars_of(market, timeframe);
    auto next = bars.begin();
    std::vector<double> shown;
    double value = 0;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        auto over = chart[i].ends;
        const auto closes = parts_of(market, chart[i].date).back().ends;
        const bool last = i + 1 < chart.size() && chart[i + 1].date != chart[i].date;
        if (market.night && !live && last && closes - over < width) over = closes;
        for (; next != bars.end() && next->ends <= over; ++next) {
            const auto behind = std::find_if(chart.begin(), chart.end(),
                                             [&](const ChartBar& bar) { return bar.opens >= next->ends; });
            if (behind != chart.begin() && (behind - 1)->opens >= next->opens)
                value = static_cast<double>(behind - chart.begin());
        }
        shown.push_back(value);
    }
    return shown;
}

struct Chart final : source::PineStrategyHost {
    const std::vector<Bar>& input;
    std::vector<double> shown;  // by the requests known before the run, and then by those of the script
    std::vector<std::vector<double>> reads;  // on each chart bar

    explicit Chart(const std::vector<Bar>& rows) : input(rows), shown(2 * asked, 0.0), cursors_(asked) {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        for (const auto end = chart_time_close(); fed_ < input.size() && input[fed_].timestamp < end; ++fed_)
            for (std::size_t i = 0; i < asked; ++i) {
                auto& cursor = cursors_[i];
                if (!cursor) cursor.emplace(make_runtime_security_cursor(timeframes[i], false, false, false));
                cursor->feed({input[fed_], fed_, fed_ + 1}, [&](const Bar& requested, bool complete) {
                    if (complete) shown[asked + i] = requested.close;
                }, [] {});
            }
        reads.push_back(shown);
    }

private:
    std::uint64_t fed_ = 0;
    std::vector<std::optional<source::PineRuntimeSecurityCursor>> cursors_;
};

// All trading days of the month.
SessionDates days_of(const Market& market) {
    SessionDates days;
    for (int date = 1; date <= 31; ++date) {
        if (!trades(date)) continue;
        const auto parts = parts_of(market, date);
        days.emplace_back(parts.front().opens, parts.back().ends);
    }
    return days;
}

// Compares what was read on each bar, or on the first ones of them.
bool compare(const std::string& name, const Market& market, const std::vector<ChartBar>& bars,
             const std::vector<std::vector<double>>& reads, bool live) {
    bool ok = true;
    for (std::size_t request = 0; request < reads.front().size(); ++request) {
        const char* const timeframe = timeframes[request % asked];
        const auto want = expected(market, timeframe, bars, live);
        std::size_t wrong = 0, first = 0;
        for (std::size_t i = 0; i < reads.size(); ++i)
            if (reads[i][request] != want[i] && !wrong++) first = i;
        if (!wrong) continue;
        ok = false;
        const auto at = (bars[first].opens - midnight(bars[first].date)) / minute;
        std::cerr << "FAIL " << name << ", \"" << timeframe << '"' << (request < asked ? "" : ", made by the script")
                  << ": " << wrong << " of " << reads.size() << " chart bars, first on the " << bars[first].date
                  << "th at minute " << at << ": expected the close of bar " << want[first] << ", got "
                  << reads[first][request] << '\n';
    }
    return ok;
}

// How the chart's bars come in.
enum class Way { whole, beside, joined };
constexpr const char* way_names[]{"whole bars", "whole bars and finer ones beside them", "bars made of finer ones"};

// Over history, or live from the first bar of the trading date `live_from` on.
bool check(const Market& market, const char* type, Way way, int live_from) {
    const auto chart_bars = chart_of(market);
    std::vector<Bar> chart_rows, finer_rows;
    std::size_t known_bars = 0, known_rows = 0;  // before that date
    for (const auto& bar : chart_bars) {
        const double price = static_cast<double>(chart_rows.size() + 1);
        chart_rows.push_back({price, price, price, price, 1, bar.opens});
        for (auto at = bar.opens; at < bar.ends; at += finer)
            finer_rows.push_back({price, price, price, price, 1, at});
        if (bar.date >= live_from) continue;
        known_bars = chart_rows.size();
        known_rows = finer_rows.size();
    }
    const bool joined = way == Way::joined;
    const auto& input = joined ? finer_rows : chart_rows;
    const std::string input_tf = joined ? "5" : "15";

    Chart chart(input);
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(market.hours);
    chart.set_syminfo_type(type);
    bool played = chart.set_symbol_calendar(days_of(market));
    if (way == Way::beside)
        played = played && chart.set_aux_security_feed(finer_rows.data(), static_cast<int>(finer_rows.size()), "5");
    if (live_from) {
        const auto known = joined ? known_rows : known_bars;
        played = played && chart.stream_begin(input.data(), static_cast<int>(known), input_tf, "15");
        for (auto i = known; played && i < input.size(); ++i) {
            // Behind a gap the feed says that nothing traded in it.
            const auto at = input[i].timestamp;
            if (at - input[i - 1].timestamp > (joined ? finer : width)) played = chart.stream_advance_time(at);
            played = played && chart.stream_push_bar(input[i]);
        }
        played = played && chart.stream_end(false);
    } else if (played) {
        chart.run(input.data(), static_cast<int>(input.size()), input_tf, "15");
        played = !chart.last_run_status();
    }
    const auto name = std::string(market.name) + " (" + market.hours + "), '" + type + "', "
        + way_names[static_cast<int>(way)] + (live_from ? ", live from the " + std::to_string(live_from) + "th" : "");
    if (!played || !chart.last_error().empty() || chart.reads.size() != chart_bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << chart_bars.size()
                  << " chart bars without an error, got " << chart.reads.size() << " and '" << chart.last_error()
                  << "'\n";
        return false;
    }
    return compare(name, market, chart_bars, chart.reads, live_from != 0);
}

// What generated code builds for a request in the expression of another one.
struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = 0;

    explicit Inner(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) value = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// A request of 15 minutes that asks for the five timeframes.
struct Outer final : source::PineStrategyHost {
    std::vector<std::vector<double>> reads;  // on each of its bars

    Outer() { runtime_contexts().enable_history(); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "15", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool complete) override {
        auto& service = runtime_contexts();
        std::vector<double> shown;
        for (std::size_t i = 0; i < asked; ++i) {
            const auto handle = service.get_or_create({1 + i, timeframes[i], service.active_context()}, [&] {
                return std::make_unique<Inner>(make_runtime_security_cursor(timeframes[i], false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown.push_back(dynamic_cast<Inner&>(service.published(handle)).value);
        }
        if (complete) reads.push_back(std::move(shown));
    }
    void on_source_bar(const Bar&) override {}
};

// On a chart of a day made of the finer bars, or on one of these bars themselves. "With a list of trading
// days [...] the list says when a day ends: the days that it names at their own close, all others at the
// usual one" (docs/pages/timeframes.md). It names all trading days here, or one day off alone.
bool check_inside(const Market& market, const char* type, bool all_days, bool on_a_day) {
    const auto bars = chart_of(market);
    std::vector<Bar> rows;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double price = static_cast<double>(i + 1);
        for (auto at = bars[i].opens; at < bars[i].ends; at += finer)
            rows.push_back({price, price, price, price, 1, at});
    }
    Outer outer;
    outer.set_syminfo_timezone("UTC");
    outer.set_syminfo_session(market.hours);
    outer.set_syminfo_type(type);
    const bool told = all_days ? outer.set_symbol_calendar(days_of(market)) : outer.add_session_holiday(20291225);
    if (told) outer.run(rows.data(), static_cast<int>(rows.size()), "5", on_a_day ? "1D" : "5");
    const auto name = std::string(market.name) + " (" + market.hours + "), '" + type
        + "', inside a request of 15 minutes on a chart of " + (on_a_day ? "a day" : "5 minutes") + ", told of "
        + (all_days ? "all trading days" : "one day off");
    // The rows end inside the last day, and the chart doesn't have to read its bars.
    const auto whole = static_cast<std::size_t>(std::count_if(bars.begin(), bars.end(),
        [&](const ChartBar& bar) { return bar.date < bars.back().date; }));
    const auto got = outer.reads.size();
    if (!told || outer.last_run_status() || !outer.last_error().empty() || got < whole || got > bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << whole << " to " << bars.size()
                  << " bars without an error, got " << got << " and '" << outer.last_error() << "'\n";
        return false;
    }
    return compare(name, market, bars, outer.reads, false);
}
}  // namespace

int main() {
    const Market markets[]{{"one part", "0845-1346", {{525, 826}}},
                           {"two parts", "0900-1130,1230-1431", {{540, 690}, {750, 871}}},
                           {"a night and a day", "1500-0500,0845-1346", {{900, 1740}, {525, 826}}, true}};
    // The rest of ten minutes behind 13:45 holds bars of 5 minutes, but no whole one of 15.
    const Market longer_rest{"a night and a longer day", "1500-0500,0845-1355", {{900, 1740}, {525, 835}}, true};
    const auto inside = [](const Market& market, const char* type) {
        bool ok = true;
        for (const bool all_days : {true, false})
            for (const bool on_a_day : {true, false}) ok &= check_inside(market, type, all_days, on_a_day);
        return ok;
    };
    bool ok = true;
    for (const char* type : {"futures", "crypto"}) {
        for (const auto& market : markets) {
            for (const Way way : {Way::whole, Way::beside, Way::joined}) {
                ok &= check(market, type, way, 0);
                if (way == Way::beside) continue;  // a live run takes no second feed
                // Behind the first day, and right behind one that lacks its last bar.
                for (const int live_from : {8, 11}) ok &= check(market, type, way, live_from);
            }
            ok &= inside(market, type);
        }
        ok &= inside(longer_rest, type);
    }
    return ok ? 0 : 1;
}
