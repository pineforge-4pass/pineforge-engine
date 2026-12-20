#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <iostream>

namespace {
using namespace pineforge;

int declaration = 0;
int reads = 0;

class LeveragedLong final : public source::PineStrategyHost {
public:
    LeveragedLong() {
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        source::PineStrategyConfig config;
        config.initial_capital = 550;
        config.margin_long = 50;
        config.default_qty_value = 10;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("buy", true);
    }
};

bool first_call(const char* row, int declared, double expected, bool begin = false) {
    // Buy ten at 100. Equity is 10 * price - 450, required margin is
    // 5 * price. Both lows are below the margin threshold of 90.
    constexpr std::array<Bar, 6> bars{{
        {100, 100, 100, 100, 1, 120'000},
        {100, 100, 100, 100, 1, 180'000},
        {100, 100, 100, 100, 1, 240'000},
        {100, 100, 100, 100, 1, 300'000},
        {100, 100,  80, 100, 1, 360'000},
        {100, 100,  70, 100, 1, 420'000},
    }};
    declaration = declared;
    reads = 0;
    LeveragedLong host;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "2", begin);
    if (host.last_run_status() != 0 || !host.last_error().empty() || !host.trade_count()) {
        std::cerr << row << " NOT COMPARED: expected a completed run with a margin call at "
                  << expected << ", got status " << host.last_run_status() << ", error '"
                  << host.last_error() << "' and " << host.trade_count() << " trades\n";
        return false;
    }
    const Trade first = host.get_trade(0);
    // Case a: "expected = the first margin call the magnifier gives;"
    // Case c: "no declaration and no setting: the chart-bar margin call (the default), as a control."
    if (first.close_cause == execution::CloseCause::Liquidation && first.exit_price == expected)
        return true;
    std::cerr << row << " FAIL: expected a first margin call at " << expected
              << ", got '" << first.exit_comment << "' at " << first.exit_price << '\n';
    return false;
}
} // namespace

// Stand in for the compiled module. Zero reports no declaration.
extern "C" int strategy_declares_bar_magnifier() {
    ++reads;
    return declaration;
}

int main() {
    // Ruling: "the script's use_bar_magnifier declaration takes effect ONCE,
    // before the run opens and before the first price is delivered."
    // docs/order-machine.md:189 "Walk each smaller bar in turn by rule 1."
    // docs/order-machine.md:699 "The account looks at each pause, at the closing
    // looks of rule 3a and after each lot a fill closes, cuts or opens."
    bool ok = first_call("declared magnifier", 1, 80);
    if (ok && reads != 1) {
        std::cerr << "declared magnifier FAIL: expected one declaration read, got " << reads << '\n';
        ok = false;
    }

    // Ruling: "The run's explicit settings (StrategyOverrides) rank over the
    // declaration; an unset field never overrides; the engine default (off) is last."
    // docs/order-machine.md:144 "A bar is walked from its open over the nearer
    // extreme and the other extreme to its close."
    ok &= first_call("no declaration", 0, 70);

    // Ruling: "A host begin argument set to true keeps its effect today (the
    // magnifier is on)." No declaration and the begin argument on: the same
    // bars give the magnifier's first margin call, the value the declared
    // case expects.
    ok &= first_call("begin argument", 0, 80, true);
    return ok ? 0 : 1;
}
