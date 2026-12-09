// After a short margin call the book is checked again at the call's own fill
// price. While it is still short there, another call follows at the next path
// point that moved in its favour, even if the mark at that point is covered.
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

constexpr int kCallBar = 2;

struct Scenario {
    const char* name;
    double capital;
    double percent;
    double commission;
    int slippage;
    double open;
    double high;
    double low;
    double close;
    double first_qty;
    double second_qty;
    bool follow_at_low;
};

class ShortBook final : public source::PineStrategyHost {
public:
    explicit ShortBook(const Scenario& scenario) {
        attach_pine_execution_adapter();
        set_syminfo_type("futures");
        set_syminfo_mintick(0.1);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        source::PineStrategyConfig config;
        config.initial_capital = scenario.capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = scenario.percent;
        config.pyramiding = 1;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = scenario.commission;
        config.slippage = scenario.slippage;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("Seed", false);
    }
};

std::vector<Trade> margin_calls(const ShortBook& book) {
    std::vector<Trade> calls;
    for (int index = 0; index < book.trade_count(); ++index) {
        const Trade trade = book.get_trade(index);
        if (!trade.is_long && trade.exit_bar_index == kCallBar
            && trade.exit_comment == "Margin call") {
            calls.push_back(trade);
        }
    }
    return calls;
}

bool near(double actual, double expected) {
    return std::abs(actual - expected) <= 1e-9;
}

bool check(const Scenario& scenario) {
    const std::array<Bar, 4> bars{{
        {100.0, 100.0, 100.0, 100.0, 1.0, 900'000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 1'800'000},
        {scenario.open, scenario.high, scenario.low, scenario.close, 1.0, 2'700'000},
        {scenario.close, scenario.close, scenario.close, scenario.close, 1.0, 3'600'000},
    }};
    ShortBook book(scenario);
    book.run(bars.data(), static_cast<int>(bars.size()));
    const auto calls = margin_calls(book);
    const std::size_t expected_calls = scenario.second_qty > 0.0 ? 2U : 1U;
    const double slippage = scenario.slippage * 0.1;
    const double first_call = scenario.open + slippage;
    const double second_point = scenario.follow_at_low ? scenario.low : scenario.high;
    const double second_call = second_point + slippage;
    if (!book.last_error().empty() || calls.size() != expected_calls) {
        std::printf("%s NOT COMPARED: expected %zu margin calls on bar %d and no error; "
                    "got %zu calls, error '%s'\n",
                    scenario.name, expected_calls, kCallBar, calls.size(), book.last_error().c_str());
        return false;
    }
    if (!near(calls[0].qty, scenario.first_qty)
        || !near(calls[0].exit_price, first_call)) {
        std::printf("%s FAIL: expected %.17g at %.17g; got %.17g at %.17g\n",
                    scenario.name, scenario.first_qty, first_call,
                    calls[0].qty, calls[0].exit_price);
        return false;
    }
    if (scenario.second_qty > 0.0
        && (!near(calls[1].qty, scenario.second_qty)
            || !near(calls[1].exit_price, second_call))) {
        std::printf("%s FAIL: expected %.17g at %.17g; got %.17g at %.17g\n",
                    scenario.name, scenario.second_qty, second_call,
                    calls[1].qty, calls[1].exit_price);
        return false;
    }
    return true;
}
} // namespace

int main() {
    const Scenario rows[] = {
        // Measured on TradingView (2026-12-05): the book is still short at the
        // opening call's slipped fill, so one contract is called at the low plus
        // slippage. Derived from the measured rule; not measured: the numbers.
        {"short follow-up at next path point", 2508.0, 100.0, 1.0, 3,
         103.6, 104.2, 103.2, 104.2, 1.0, 1.0, true},
        // Measured on TradingView (2026-12-05): the book is covered at the
        // opening call's slipped fill, so nothing is called at the low and the
        // next call is at the high plus slippage. Derived from the measured
        // rule; not measured: the numbers.
        {"short covered at next path point", 2516.0, 100.0, 1.0, 3,
         103.6, 104.2, 103.2, 104.2, 1.0, 1.0, false},
    };
    int failed = 0;
    for (const Scenario& scenario : rows) {
        if (!check(scenario)) ++failed;
    }
    return failed == 0 ? 0 : 1;
}
