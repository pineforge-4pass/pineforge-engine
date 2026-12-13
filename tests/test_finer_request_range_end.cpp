#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t hour = 3'600'000;
constexpr std::int64_t day = 24 * hour;
constexpr std::int64_t start = 20'000 * day;
constexpr std::int64_t last_day = start + day;
constexpr std::int64_t range_end = last_day + 4 * hour;

class DailyStrategy final : public source::PineStrategyHost {
public:
    DailyStrategy() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_metadata("series_end_ms", range_end);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "240", input_tf_, false, false);
    }

    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) requested = bar;
    }

    void on_source_bar(const Bar& bar) override {
        reads.push_back(requested);
        if (bar.timestamp == last_day && requested.timestamp > range_end)
            strategy_entry("Long", true);
    }

    Bar requested{};
    std::vector<Bar> reads;
};
}  // namespace

int main() {
    // Each hour closes one point higher. The 04:00 bar on the second day
    // closes at 132, including its 07:00 input. The 08:00 bar is too late.
    const pineforge::Bar chart[] = {
        {100, 124, 100, 124, 24, start},
        {124, 148, 124, 148, 24, last_day},
    };
    std::vector<pineforge::Bar> hourly;
    for (int i = 0; i < 48; ++i) {
        const double open = 100 + i;
        hourly.push_back({open, open + 1, open, open + 1, 1, start + i * hour});
    }
    DailyStrategy script;
    if (!script.set_aux_security_feed(hourly.data(), static_cast<int>(hourly.size()), "60")) {
        std::cerr << "NOT COMPARED: expected an hourly feed, got " << script.last_error() << '\n';
        return 1;
    }
    script.run(chart, 2, "1D", "1D");
    if (!script.last_error().empty() || script.reads.size() != 2) {
        std::cerr << "NOT COMPARED: expected two daily reads and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return 1;
    }
    const auto& first = script.reads.front();
    if (first.timestamp != last_day - 4 * hour || first.close != 124) {
        std::cerr << "NOT COMPARED: expected first day to read " << last_day - 4 * hour
                  << " at 124, got " << first.timestamp << " at " << first.close << '\n';
        return 1;
    }
    // Recorded on TradingView, 2026-12-13: a requested smaller timeframe holds only the bars that open at or before the range's end.
    const auto& last = script.reads.back();
    if (script.report_trade_count() != 0 || last.timestamp != range_end || last.close != 132) {
        std::cerr << "FAIL: expected no entry and a four-hour bar opening at " << range_end
                  << " with close 132, got " << script.report_trade_count() << " entries and "
                  << last.timestamp << " with close " << last.close << '\n';
        return 1;
    }
    return 0;
}
