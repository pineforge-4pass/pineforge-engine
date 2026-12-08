#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>

using namespace pineforge;

namespace {
constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kOrigin = 5 * kMinute;
constexpr Bar kBars[] = {
    {100, 102, 96, 100, 1, kMinute},
    {100, 103, 98, 101, 1, 2 * kMinute},
    {101, 103, 92, 100, 1, 3 * kMinute},
    {100, 103, 95, 101, 1, 4 * kMinute},
    {101, 106, 99, 104, 1, kOrigin},
    {110, 114, 90, 108, 1, 6 * kMinute},
    {108, 111, 97, 105, 1, 7 * kMinute},
};

class ChartEntry final : public source::PineStrategyHost {
public:
    ChartEntry() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.src_series_active = true;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar& bar) override {
        const double previous_low = source_series("low")[1];
        if (bar.timestamp == 2 * kMinute)
            strategy_entry("prefix", false, na<double>(), previous_low, 1.0);
        if (bar.timestamp == 3 * kMinute) strategy_close("prefix");
        if (bar.timestamp == kOrigin) {
            origin_low = previous_low;
            origin_index = pine_bar_index();
            last_index = pine_last_bar_index();
            strategy_entry("entry", false, na<double>(), previous_low, 1.0);
        }
        if (bar.timestamp == 6 * kMinute) {
            open_entry_index = open_trade_entry_bar_index(0);
            strategy_close("entry");
        }
        if (bar.timestamp == 7 * kMinute && trade_count() > 0) {
            closed_entry_index = closed_trade_entry_bar_index(trade_count() - 1);
            closed_exit_index = closed_trade_exit_bar_index(trade_count() - 1);
        }
    }

    double origin_low = na<double>();
    int origin_index = -1;
    int last_index = -1;
    int open_entry_index = -1;
    int closed_entry_index = -1;
    int closed_exit_index = -1;
};

/*
Not measured on TradingView: the bars are invented and every expected value is derived by hand here.
Without a declaration, the second bar reads the first low (96). The third bar opens
at 101 and drops through 96 to 92, filling the short stop; the close fills on bar four.
The fifth bar then has index 4 and reads the fourth low (95). The sixth bar opens
at 110 and drops through 95 to 90, so the second short stop fills at 95.
With the fifth bar declared as the first, the first order never runs. The fifth
bar has index 0 and no previous low. Its entry fills at the sixth open (110).
In both cases the sixth bar's close command fills at the seventh open.
The last two bars are therefore at indices 5 and 6 without a declaration
and 1 and 2 with it, including when read through the trade accessors.
*/
void check_chart_origin(bool declare) {
    ChartEntry host;
    if (declare) {
        host.set_syminfo_metadata("series_origin_ms", static_cast<double>(kOrigin));
        host.set_syminfo_metadata("security_range_start_na_warmup", 0.0);
    }
    host.run(kBars, 7, "1", "1");
    const char* row = declare ? "declared" : "undeclared";
    const auto& error = host.last_error();
    std::fprintf(stderr, "%s[%s] run error: \"%s\"; expected empty\n",
                 error.empty() ? "" : "NOT COMPARED ", row, error.c_str());
    assert(error.empty());

    const int count = host.trade_count();
    if (count < 1)
        std::fprintf(stderr, "NOT COMPARED [%s]: closed rows %d; expected at least 1\n",
                     row, count);
    else
        std::fprintf(stderr, "[%s] closed rows: %d; expected at least 1\n", row, count);
    assert(count >= 1);

    int early_fills = 0;
    for (int i = 0; i < count; ++i)
        if (host.get_trade(i).entry_time < kOrigin) ++early_fills;
    const int expected_early = declare ? 0 : 1;
    std::fprintf(stderr, "[%s] entries before origin: %d; expected %d\n", row,
                 early_fills, expected_early);
    assert(early_fills == expected_early);

    const auto& trade = host.get_trade(count - 1);
    const auto expected_time = static_cast<long long>(6 * kMinute);
    std::fprintf(stderr, "[%s] entry time: %lld; expected %lld\n", row,
                 static_cast<long long>(trade.entry_time), expected_time);
    assert(trade.entry_time == expected_time);
    const double expected_price = declare ? 110.0 : 95.0;
    std::fprintf(stderr, "[%s] entry price: %.17g; expected %.17g\n", row,
                 trade.entry_price, expected_price);
    assert(trade.entry_price == expected_price);

    std::fprintf(stderr, "[%s] low[1]: %.17g; expected %s\n", row, host.origin_low,
                 declare ? "na" : "95");
    assert(declare ? std::isnan(host.origin_low) : host.origin_low == 95.0);
    const int expected_index = declare ? 0 : 4;
    std::fprintf(stderr, "[%s] bar_index: %d; expected %d\n", row,
                 host.origin_index, expected_index);
    assert(host.origin_index == expected_index);
    const int expected_entry_index = expected_index + 1;
    const int expected_last_index = expected_index + 2;
    std::fprintf(stderr, "[%s] last index: %d; expected %d\n", row,
                 host.last_index, expected_last_index);
    assert(host.last_index == expected_last_index);
    std::fprintf(stderr, "[%s] open entry index: %d; expected %d\n", row,
                 host.open_entry_index, expected_entry_index);
    assert(host.open_entry_index == expected_entry_index);
    std::fprintf(stderr, "[%s] closed entry index: %d; expected %d\n", row,
                 host.closed_entry_index, expected_entry_index);
    assert(host.closed_entry_index == expected_entry_index);
    std::fprintf(stderr, "[%s] closed exit index: %d; expected %d\n", row,
                 host.closed_exit_index, expected_last_index);
    assert(host.closed_exit_index == expected_last_index);
}
}  // namespace

int main() {
    check_chart_origin(false);
    check_chart_origin(true);
}
