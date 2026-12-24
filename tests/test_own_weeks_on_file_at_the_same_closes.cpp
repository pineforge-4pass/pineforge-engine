#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A chart of weeks or months and the exchange's own bars of that length beside it can both be stamped where each of
// them ends. A request for the chart's own timeframe has these bars of the exchange, and "over history each chart bar
// reads itself, with lookahead on or off" (docs/pages/mtf.md). So on each chart bar it shows the exchange's prices of
// that very week or month and the `time` of the chart bar. With a list of all trading days that is so, too, where the
// first weekday of a week or a month is off, and where a night stands apart from the day: a Monday behind a Friday off
// opens on Thursday's evening there.
//
// The dates and the prices are made up. The weeks and the months count from 1 on. Each trades at its number, and the
// exchange's bar closes a quarter higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
// Two Mondays, the first days of two months, and two Fridays: one in front of a month and one in front of a week.
constexpr Stamp off[]{on(1, 20), on(2, 28), on(4, 1), on(4, 11), on(5, 1), on(5, 26)};
bool trades(Stamp date) {
    for (const Stamp one : off)
        if (one == date) return false;
    return weekday(date) < 5;
}

struct Market {
    const char *hours, *zone, *type;
    int behind_utc;     // in minutes
    int opens, closes;  // in minutes from midnight of the date; an evening opens ahead of it
    bool night;         // one apart from the day: it trades behind the last date that did

    Stamp at(Stamp date, int minutes) const { return (date * 1440 + behind_utc + minutes) * 60'000; }
    Stamp opening(Stamp date) const {
        if (!night) return at(date, opens);
        do --date; while (!trades(date));
        return at(date + 1, opens);
    }
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", "stock", 300, 570, 960, false},
                           {"1800-1700", "Etc/GMT+5", "futures", 300, -360, 1020, false},
                           {"1500-0500,0845-1345", "Etc/GMT-8", "futures", -480, -540, 825, true}};

struct Chart {
    const char* timeframe;
    Stamp first, last;

    double number(Stamp date) const {
        return timeframe[1] == 'W' ? static_cast<double>((date - first) / 7 + 1)
                                   : static_cast<double>(native_calendar::native_civil_date(date).month);
    }
};
constexpr Chart charts[]{{"1W", on(1, 6), on(6, 20)}, {"1M", on(1, 1), on(6, 30)}};

struct Script final : source::PineStrategyHost {
    using Looks = std::array<Bar, 2>;  // without lookahead and with it
    std::vector<Looks> looks;          // by chart bar

    Script(const Market& market, const char* timeframe) : timeframe_(timeframe) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int id : {0, 1}) register_security_eval(id, timeframe_, input_tf_, id == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) known_[static_cast<std::size_t>(id)] = bar;
    }
    void on_source_bar(const Bar&) override { looks.push_back(known_); }

    const std::string timeframe_;
    Looks known_{};
};

bool check(const Market& market, const Chart& chart) {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = chart.first; date <= chart.last; ++date) {
        if (!trades(date)) continue;
        const Stamp closes = market.at(date, market.closes);
        const double number = chart.number(date);
        if (rows.empty() || rows.back().close != number) rows.push_back({number, number, number, number, 1, closes});
        rows.back().timestamp = closes;
        list.emplace_back(market.opening(date), closes);
    }
    std::vector<Bar> file = rows;
    for (Bar& bar : file) bar.high = bar.close = bar.close + 0.25;
    const int count = static_cast<int>(rows.size());
    const auto name = std::string("[") + market.hours + ", \"" + chart.timeframe + "\"] ";
    Script script(market, chart.timeframe);
    if (script.set_symbol_calendar(list) && script.set_native_security_feed(chart.timeframe, file.data(), count))
        script.run(rows.data(), count, chart.timeframe, chart.timeframe);
    if (!script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << count << " chart bars, got " << script.looks.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const std::size_t id : {std::size_t{0}, std::size_t{1}})
        for (std::size_t bar = 0; bar < rows.size(); ++bar) {
            const Bar &shown = script.looks[bar][id], &right = file[bar];
            const bool same = shown.open == right.open && shown.close == right.close;
            if (same && shown.timestamp == right.timestamp) continue;
            ok = false;
            std::cerr << "FAIL " << name << (id ? "with lookahead" : "without it") << ", first on chart bar " << bar + 1
                      << ": expected " << right.open << " to " << right.close << " and the chart bar's time, got "
                      << shown.open << " to " << shown.close << " and one "
                      << (shown.timestamp - right.timestamp) / 60'000 << " minutes behind it\n";
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts) ok &= check(market, chart);
    return ok ? 0 : 1;
}
