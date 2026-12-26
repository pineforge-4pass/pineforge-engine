#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// A market can trade on a holiday, and the exchange counts that trading for the next trading day. Here the holiday is
// Friday, 30 March 2029. It and the weekend count for Monday, 2 April, and nobody tells the run of it. The exchange's
// file of days shows it: that day opens on the Friday. A request for months puts them together from this file, so April
// begins there, and March has ended with Thursday, the 29th: "With lookahead off, a chart bar sees the last period that
// has ended by the chart bar's end" (docs/pages/mtf.md). So the chart bars from then on show March's close up to the
// end of the data, which lies inside April.
//
// The chart has a bar for each date. The hours have several entries, and the Monday opens on the Saturday ahead of it.
// All of it is made up: the k-th date opens at k and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);  // a Monday
constexpr Stamp holiday = native_calendar::native_civil_days(2029, 3, 30);
constexpr Stamp last_date = native_calendar::native_civil_days(2029, 4, 27);

// The trading day for which the exchange counts a date.
Stamp trading_day(Stamp date) {
    while ((date - first_date) % 7 > 4 || date == holiday) ++date;
    return date;
}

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
    void evaluate_security(int, const Bar& bar, bool whole) override {
        if (whole) shown = bar.close;
    }
    void on_source_bar(const Bar&) override { reads.push_back(shown); }
};
}  // namespace

int main() {
    std::vector<Bar> chart, days;
    std::vector<int> months;  // of the trading day of each date
    Stamp held = 0;           // the trading day of the last bar on file
    for (Stamp date = first_date; date <= last_date; ++date) {
        const auto opens = static_cast<double>(chart.size() + 1);
        chart.push_back({opens, opens + 0.5, opens, opens + 0.5, 1, date * 24 * hour});
        const Stamp counts = trading_day(date);
        months.push_back(static_cast<int>(native_calendar::native_civil_date(counts).month));
        if (counts == held) {
            days.back().high = days.back().close = opens + 0.5;
            days.back().volume += 1;
            continue;
        }
        held = counts;
        days.push_back(chart.back());
        days.back().timestamp += ((date - first_date) % 7 > 4 ? 10 : 9) * hour;
    }
    Script script;
    const bool given = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    script.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    if (!given || script.last_run_status() || !script.last_error().empty() || script.reads.size() != chart.size()) {
        std::cerr << "NOT COMPARED: expected a run with " << chart.size() << " chart bars, got " << script.reads.size()
                  << ", error '" << script.last_error() << "'\n";
        return 1;
    }
    int wrong = 0;
    double right = 0;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (i + 1 < chart.size() && months[i + 1] != months[i]) right = chart[i].close;  // the last date of its month
        if (script.reads[i] == right || ++wrong > 3) continue;
        const auto civil = native_calendar::native_civil_date(chart[i].timestamp / (24 * hour));
        std::cerr << "FAIL on the chart bar of " << civil.year << '-' << civil.month << '-' << civil.day
                  << ": expected the month's close " << right << ", got " << script.reads[i] << '\n';
    }
    if (wrong) std::cerr << wrong << " of " << chart.size() << " chart bars are wrong\n";
    return wrong ? 1 : 0;
}
