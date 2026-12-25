#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A date can trade behind its hours alone, as India's exchanges do for an hour in the evening of Diwali. "Such an
// evening is that date's own trading: a requested day, week or month takes it, and is over with the last of its
// bars" (docs/pages/mtf.md). The exchange's own bars of days can lack that date. A week and a month that are made of
// them have their prices, and the evening still lies in the week and in the month of its own date.
//
// So the week before a Monday's evening is over with its Friday, and the month before the evening of a 1 April with
// 31 March. Beside such days both came one chart bar later, with the evening, since the last day on file before the
// evening held it. With lookahead the new week and the new month begin with the evening's bar. All of this holds on
// a chart of days and on one within the day.
//
// The k-th row trades at k, and the exchange's own days close a quarter above theirs. The dates and the hours are
// made up, but for the calendar of 2031.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 30;  // of a row, in minutes
constexpr int opening = 540, closing = 900, evening_from = 1080, night = 1200;  // in minutes of the date
constexpr int all_dates = 40, april = 29;  // date 0 is Monday, 3 March 2031, and 1 April is a Tuesday
constexpr double quarter = 0.25;
constexpr const char* weekdays[]{"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};

constexpr Stamp day_of(int date) { return native_calendar::native_civil_days(2031, 3, 3) + date; }
constexpr Stamp instant(int date, int at) { return (day_of(date) * 1440 + at) * minute; }

struct Ask {
    const char* timeframe;
    bool ahead, made;  // with lookahead; made by the script while it runs, else known before
};
// Those that are known before the run come first.
const std::vector<Ask> asks{{"W", false, false}, {"M", false, false}, {"W", true, false}, {"M", true, false},
                            {"W", false, true}, {"M", false, true}, {"W", true, true}, {"M", true, true}};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) value = bar.close; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps the close that each request shows on each chart bar, 0 where it shows nothing.
struct Script final : source::PineStrategyHost {
    std::vector<double> shown = std::vector<double>(asks.size(), 0);
    std::vector<std::pair<double, std::vector<double>>> reads;  // with the chart bar's close

    Script() {
        runtime_contexts().enable_history();
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(ask.timeframe, ask.ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        reads.emplace_back(bar.close, shown);
    }
};

// `listed`: the run is told of the date as a day off, `filed`: it has the exchange's own bars of days, `width`: of
// the chart's bars, in minutes, 0 for days.
bool check(int evening, bool listed, bool filed, int width) {
    std::vector<Bar> input, days;
    struct ChartBar {
        int date, cell;
        double price;  // the close that its date gives its week and its month, 0 for none
    };
    std::vector<ChartBar> bars;
    for (int date = 0; date < all_dates; ++date) {
        const bool alone = date == evening;
        if (date % 7 > 4 && !alone) continue;
        for (int at = alone ? evening_from : opening; at < (alone ? night : closing); at += length) {
            const auto price = static_cast<double>(input.size() + 1);
            input.push_back({price, price, price, price, 1, instant(date, at)});
            const int cell = width ? (at - opening) / width : 0;
            if (bars.empty() || bars.back().date != date || bars.back().cell != cell) bars.push_back({date, cell, 0});
            bars.back().price = !filed ? price : alone ? 0 : price + quarter;
            if (alone) continue;
            if (at == opening) days.push_back(input.back());
            days.back().high = days.back().close = price + quarter;
        }
    }
    Script script;
    const auto civil = native_calendar::native_civil_date(day_of(evening));
    bool ready = !listed || script.add_session_holiday(civil.year * 10000 + civil.month * 100 + civil.day);
    if (filed) ready = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size())) && ready;
    const std::string chart = width ? std::to_string(width) : "D";
    script.run(input.data(), static_cast<int>(input.size()), std::to_string(length), chart);
    const std::string name = std::string("the evening of ") + (evening == april ? "1 April, a " : "a ")
        + weekdays[evening % 7] + (listed ? ", listed as a day off" : "")
        + (filed ? ", beside the exchange's own days" : "") + ", chart " + chart;
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars.size() << " chart bars, got "
                  << script.reads.size() << ", error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const Ask& ask = asks[request];
        const bool week = std::string(ask.timeframe) == "W";
        const auto of = [&](std::size_t at) { return week ? bars[at].date / 7 : bars[at].date >= april ? 1 : 0; };
        double expected = 0;
        for (std::size_t bar = 0; bar < bars.size() && of(bar) != of(bars.size() - 1); ++bar) {
            // The period that holds this chart bar, up to its last one, and the last close that it has.
            auto last = bar;
            while (of(last + 1) == of(bar)) ++last;
            auto priced = last;
            while (bars[priced].price == 0) --priced;
            if (ask.ahead || last == bar) expected = bars[priced].price;
            const double got = script.reads[bar].second[request];
            if (got == expected) continue;
            std::cerr << "FAIL [" << name << "] " << ask.timeframe << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", on a chart bar of day " << bars[bar].date
                      << ", a " << weekdays[bars[bar].date % 7] << ": expected the close " << expected << ", got "
                      << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int evening : {9, 10, 11, 12, 13, 14, 15, april - 1, april})
        for (const bool listed : {false, true})
            for (const bool filed : {false, true})
                for (const int width : {0, 240}) ok &= check(evening, listed, filed, width);
    return ok ? 0 : 1;
}
