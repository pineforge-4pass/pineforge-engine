#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// Hours can count a Saturday and a Sunday for the Monday behind them. Beside a chart with one bar for each trading day
// the exchange's daily file can still have a bar for each date. April 2029 begins with a Sunday, and by the hours with
// the Monday, whose day opens on Saturday, 31 March. The month is one whole up to its last trading day, and so is every
// other one, whatever dates the file has: "With lookahead off, a chart bar sees the last period that has ended by the
// chart bar's end" (docs/pages/mtf.md).
//
// The dates and the prices are made up: the k-th date opens at k and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);  // a Monday
constexpr Stamp last_date = native_calendar::native_civil_days(2029, 9, 28);
constexpr Stamp hour = 3'600'000;

struct Script final : source::PineStrategyHost {
    double shown = 0;           // the month's close, 0 for none
    std::vector<double> reads;  // of each chart bar

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-2300:3456|1000F2-1900F2,1000F1-1900F1,0900-2300:2");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "M", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown = bar.close;
    }
    void on_source_bar(const Bar&) override { reads.push_back(shown); }
};
}  // namespace

int main() {
    std::vector<Bar> by_date, days;
    std::vector<int> months;  // of each trading day
    for (Stamp date = first_date; date <= last_date; ++date) {
        const auto opens = static_cast<double>(date - first_date + 1);
        const auto weekday = (date - first_date) % 7;  // 0 is a Monday
        const bool weekend = weekday > 4;
        by_date.push_back({opens, opens + 0.5, opens, opens + 0.5, 1, date * 24 * hour});
        if (weekday == 6 || (weekday == 0 && !days.empty())) {  // it goes on with the day that began on the Saturday
            days.back().high = days.back().close = opens + 0.5;
            days.back().volume += 1;
            continue;
        }
        days.push_back(by_date.back());
        days.back().timestamp += (weekend ? 10 : 9) * hour;
        months.push_back(native_calendar::native_civil_date(weekend ? date + 2 : date).month);
    }
    Script script;
    const bool given = script.set_native_security_feed("D", by_date.data(), static_cast<int>(by_date.size()));
    script.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    if (!given || script.last_run_status() || !script.last_error().empty() || script.reads.size() != days.size()) {
        std::cerr << "NOT COMPARED: expected a run with " << days.size() << " chart bars, got " << script.reads.size()
                  << ", error '" << script.last_error() << "'\n";
        return 1;
    }
    int wrong = 0;
    double right = 0;
    for (std::size_t i = 0; i < days.size(); ++i) {
        if (i + 1 == days.size() || months[i + 1] != months[i]) right = days[i].close;  // the last one of its month
        if (script.reads[i] == right || ++wrong > 3) continue;
        const auto civil = native_calendar::native_civil_date(days[i].timestamp / (24 * hour));
        std::cerr << "FAIL on the chart bar of " << civil.year << '-' << civil.month << '-' << civil.day
                  << ": expected the month's close " << right << ", got " << script.reads[i] << '\n';
    }
    if (wrong) std::cerr << wrong << " of " << days.size() << " chart bars are wrong\n";
    return wrong ? 1 : 0;
}
