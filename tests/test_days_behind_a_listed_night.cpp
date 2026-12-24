#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// With a night apart from the day, as in 1700-0100,0900-1500:23456, the night in front of a Friday off counts for the
// Monday behind it: "it opens on the trading date before its own, so behind a day off on the last one that traded"
// (docs/pages/timeframes.md). The run's lists say so, by the date of the day off or by all trading days.
//
// The chart can end in that night, or right before it, while the exchange's own bars of days "go on behind the chart's
// end. With lookahead on, the week and the month in which the chart ends then hold those later days, too, as recorded
// on TradingView" (docs/pages/mtf.md). The week of the Friday ends with its Thursday all the same, and the Monday's bar
// is in the next one. So it is with two weeks. By the list of all trading days that bar counted for the Friday, so the
// week and the two weeks before it showed the Monday's close from their first bar on.
//
// The k-th row trades at k. The exchange's days with all of their rows close a quarter above the last one, and the
// others at 90000 and their date. The dates and the hours are made up, but for the calendar of 2031.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 60;                     // of a row, in minutes
constexpr int opening = 540, closing = 900;    // in minutes of the date
constexpr int evening = 1020, morning = 1500;  // the night's, in minutes of the date before
constexpr int first_date = -4;                 // of the rows, a Thursday
constexpr double quarter = 0.25, behind = 90'000;

// Date 0 is Monday, 3 March 2031. Two weeks begin on it, counted from the year's first Monday.
constexpr Stamp day_of(int date) { return native_calendar::native_civil_days(2031, 3, 3) + date; }
constexpr Stamp instant(int date, int at) { return (day_of(date) * 1440 + at) * minute; }

struct Ask {
    const char* timeframe;
    int days;
    bool made;  // by the script while it runs, else known before
};
// Those that are known before the run come first.
const std::vector<Ask> asks{{"W", 7, false}, {"2W", 14, false}, {"W", 7, true}, {"2W", 14, true}};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { value = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps the close that each request shows on each chart bar, with lookahead.
struct Script final : source::PineStrategyHost {
    std::vector<double> shown = std::vector<double>(asks.size(), 0);
    std::vector<std::pair<double, std::vector<double>>> reads;  // with the chart bar's close

    Script() {
        runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("1700-0100,0900-1500:23456");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { shown[static_cast<std::size_t>(id)] = bar.close; }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (!asks[i].made) continue;
            const auto handle = service.get_or_create({100 + i, asks[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(asks[i].timeframe, true, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        reads.emplace_back(bar.close, shown);
    }
};

// `off`: the Friday. The chart ends in the night in front of it, or with the Thursday. The run is told of it by the
// list of all trading days or by its date, and the exchange stamps its days at midnight or at their opening.
bool check(int off, bool in_night, bool listed, bool at_midnight, const std::string& chart) {
    std::vector<Bar> input, days;
    std::vector<int> dates;        // of each row
    std::map<int, double> closes;  // of the exchange's days
    std::vector<std::pair<Stamp, Stamp>> list;
    int before = first_date - 1;
    for (int date = first_date; date < off + 7; ++date) {
        if ((date + 7) % 7 > 4 || date == off) continue;
        const auto trade = [&](Stamp from, Stamp until) {
            for (Stamp at = from; at < until; at += length * minute) {
                const auto price = static_cast<double>(input.size() + 1);
                input.push_back({price, price, price, price, 1, at});
                dates.push_back(date);
            }
        };
        const bool whole = date < off;
        if (whole || (in_night && date == off + 3)) trade(instant(before, evening), instant(before, morning));
        if (whole) trade(instant(date, opening), instant(date, closing));
        const Stamp opens = instant(before, evening);
        if (date <= off + 3) list.emplace_back(opens, instant(date, closing));
        const double close = whole ? static_cast<double>(input.size()) + quarter : behind + date;
        closes[date] = close;
        days.push_back({close, close, close, close, 1, at_midnight ? instant(date, 0) : opens});
        before = date;
    }
    Script script;
    const auto civil = native_calendar::native_civil_date(day_of(off));
    bool ready = listed ? script.set_symbol_calendar(list)
                        : script.add_session_holiday(civil.year * 10000 + civil.month * 100 + civil.day);
    ready = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size())) && ready;
    script.run(input.data(), static_cast<int>(input.size()), std::to_string(length), chart);
    const std::string name = "Friday " + std::to_string(off) + " off, told by "
        + (listed ? "all trading days" : "its date") + ", the chart ends "
        + (in_night ? "in the night in front of it" : "with the Thursday") + ", days stamped at "
        + (at_midnight ? "midnight" : "their opening") + ", chart " + chart;
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script.reads.size()
                  << " chart bars, error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const Ask& ask = asks[request];
        for (const auto& [close, shown] : script.reads) {
            const int date = dates[static_cast<std::size_t>(close) - 1];
            if (date < 0) continue;
            const auto last = std::prev(closes.lower_bound((date / ask.days + 1) * ask.days));
            if (shown[request] == last->second) continue;
            std::cerr << "FAIL [" << name << "] " << ask.timeframe << (ask.made ? ", made while it runs" : "")
                      << ", on the chart bar that ends with row " << close << ", which counts for date " << date
                      << ": expected the close " << last->second << " of date " << last->first << ", got "
                      << shown[request] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int off : {4, 11, 18, 25})
        for (const bool in_night : {true, false})
            for (const bool listed : {true, false})
                for (const bool at_midnight : {true, false})
                    for (const char* chart : {"240", "D"}) ok &= check(off, in_night, listed, at_midnight, chart);
    return ok ? 0 : 1;
}
