// R24 covered BTC/XAU controls isolate signal-cost admission when a fractional
// minimum lot is worth more than one account unit. Synthetic timestamps keep
// these compact command fixtures independent of a historical backtest.
//
// Ported from the retired tests/test_high_value_signal_cost.cpp. The legacy
// bodies set protected engine members and read the owner's pending orders; this
// file configures the same values through the public host configuration and
// reads the closed trades through trade_count() / get_trade(). The frozen
// quantity of the Long entry is read the way the sibling twins read it (the
// quantity of its filled trade, NaN when it never filled; see
// test_high_value_price_admission_l4d.cpp:86).
#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;
namespace {
constexpr double qnan = std::numeric_limits<double>::quiet_NaN();
int passed = 0, failed = 0;
#define CHECK(x) do { if (x) ++passed; else { ++failed; std::printf("FAIL %d %s\n", __LINE__, #x); } } while (0)
bool near(double a, double b) { return std::abs(a - b) < 1e-8; }

class Reversal : public pineforge::source::PineStrategyHost {
public:
    bool separate_close, explicit_quantity;
    bool resting_bracket = false;
    double observed = qnan, frozen = qnan;
    Reversal(double extra, bool separate = true, bool literal = false)
        : separate_close(separate), explicit_quantity(literal) {
        source::PineStrategyConfig config;
        config.initial_capital = 1060181.9245162997 + extra;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1.0;
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("Short", false, qnan, qnan, 9.10793);
            if (resting_bracket) strategy_exit("Resting", "Short", 100.0, 200000.0);
        }
        if (pine_bar_index() == 1) {
            strategy_entry("Long", true, qnan, qnan, explicit_quantity ? 9.36259 : qnan);
            if (separate_close) strategy_close("Short", "Separate close");
        }
        if (pine_bar_index() == 2) { observed = signed_position_size(); strategy_close_all(); }
    }
    // The frozen quantity of Long: the quantity of its filled trade, as the
    // sibling twins read it. An entry that never filled leaves it NaN.
    void read_frozen() {
        for (int index = 0; index < trade_count(); ++index)
            if (get_trade(index).entry_id == "Long") frozen = get_trade(index).qty;
    }
};

// Ported from tests/test_high_value_signal_cost.cpp:52.
void test_reversal_signal_cost_boundary() {
    const std::vector<Bar> bars = {
        {111500.77, 111500.77, 111500.77, 111500.77, 1, 1000},
        {111500.77, 112400.0, 111500.77, 112380.33, 1, 2000},
        {112380.32, 112485.28, 112300.0, 112448.7, 1, 3000},
        {112297.92, 112575.27, 112259.05, 112312.64, 1, 4000},
    };
    for (double extra : {-0.001, -0.0004, -0.0001, 0.0, 0.0001, 0.0003, 0.0004, 0.0005, 0.001}) {
        Reversal engine(extra);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        engine.read_frozen();
        const bool admitted = extra <= -0.0004 || extra >= 0.0004;
        const double quantity = extra <= -0.0004 ? 9.36258 : 9.36259;
        // expectation corrected: 9.36259 -> NaN when not admitted, because that entry has no
        // frozen quantity (the form of test_high_value_price_admission_l4d.cpp:99-103).
        if (admitted) CHECK(near(engine.frozen, quantity));
        else CHECK(std::isnan(engine.frozen));
        CHECK(near(engine.observed, admitted ? quantity : 0.0));
        CHECK(engine.trade_count() == (admitted ? 2 : 1));
        if (engine.trade_count() == 0) continue;
        CHECK(engine.get_trade(0).exit_time == 3000);
        CHECK(near(engine.get_trade(0).qty, 9.10793));
        CHECK(near(engine.get_trade(0).exit_price, 112380.32));
        if (admitted && engine.trade_count() == 2) {
            CHECK(engine.get_trade(1).entry_time == 3000);
            CHECK(near(engine.get_trade(1).qty, quantity));
        }
    }
    // Without a separate close, a rounded-cost decline must still close the
    // old side. This distinguishes it from the whole-order price-scale drop.
    Reversal bare(0.0, false);
    bare.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(bare.observed, 0.0));
    CHECK(bare.trade_count() == 1);
    CHECK(bare.trade_count() > 0 && bare.get_trade(0).exit_time == 3000);
    // Literal quantities already use the max(signal, fill) affordability path.
    Reversal literal(0.0, true, true);
    literal.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(literal.observed, 0.0));
    CHECK(literal.trade_count() == 1);
    // A resting exit cannot fund the opening part of the turn. Its prices
    // have not traded and the market close puts it to sleep (rules :94).
    Reversal bracket(0.0);
    bracket.resting_bracket = true;
    bracket.run(bars.data(), static_cast<int>(bars.size()));
    // expectation corrected: 9.36259 / 2 -> 0 / 1, because rules :209 and
    // :210 test the entry at the same mark with or without the bracket.
    CHECK(near(bracket.observed, 0.0));
    CHECK(bracket.trade_count() == 1);
    CHECK(bracket.trade_count() == 1 && bracket.get_trade(0).entry_id == "Short");
}

enum class Context { ORDINARY, FEE, FX, MULTIPLIER, INTEGER_LOTS, CLOSE_FILL, RESTING_ENTRY };
class Flat : public pineforge::source::PineStrategyHost {
public:
    double observed = qnan;
    Context context;
    Flat(double capital, double step, double tick, Context mode = Context::ORDINARY)
        : context(mode) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 0;
        if (mode == Context::FEE) config.commission_value = 0.1;
        if (mode == Context::CLOSE_FILL) config.process_orders_on_close = true;
        configure_pine_strategy(config);
        qty_step_ = step;
        syminfo_mintick_ = tick;
        syminfo_.pointvalue = 1.0;
        if (mode == Context::FX) set_account_currency_fx_scalar(2.0);
        if (mode == Context::MULTIPLIER) syminfo_.pointvalue = 2.0;
        if (mode == Context::INTEGER_LOTS) qty_step_ = 1.0;
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("Long", true);
            if (context == Context::RESTING_ENTRY) strategy_entry("Parked", true, 300.0, qnan, 0.01);
        }
        if (pine_bar_index() == 1) { observed = signed_position_size(); strategy_close_all(); }
    }
};

// Ported from tests/test_high_value_signal_cost.cpp:129.
void test_flat_signal_cost_across_price_scales() {
    const std::vector<Bar> btc = {
        {112380.33, 112380.33, 112380.33, 112380.33, 1, 1000},
        {112380.32, 112485.28, 112300.0, 112448.7, 1, 2000},
        {112297.92, 112575.27, 112259.05, 112312.64, 1, 3000},
    };
    for (double extra : {0.0, 0.0004}) {
        Flat engine(1052170.9536054998 + extra, 0.00001, 0.01);
        engine.run(btc.data(), static_cast<int>(btc.size()));
        CHECK(near(engine.observed, extra == 0.0 ? 0.0 : 9.36259));
        CHECK(engine.trade_count() == (extra == 0.0 ? 0 : 1));
    }
    const std::vector<Bar> xau = {
        {3445.31, 3446.015, 3443.295, 3443.625, 1, 1000},
        {3443.565, 3446.015, 3443.295, 3444.0, 1, 2000},
        {3439.505, 3441.0, 3438.0, 3440.0, 1, 3000},
    };
    for (double extra : {-0.001, -0.0001, 0.0, 0.0001}) {
        Flat engine(1033087.5 + extra, 0.01, 0.001);
        engine.run(xau.data(), static_cast<int>(xau.size()));
        const bool admitted = extra != -0.0001;
        CHECK(near(engine.observed, !admitted ? 0.0 : extra == -0.001 ? 299.99 : 300.0));
        CHECK(engine.trade_count() == (admitted ? 1 : 0));
        if (admitted && engine.trade_count() == 1) {
            CHECK(near(engine.get_trade(0).entry_price, 3443.565));
            CHECK(near(engine.get_trade(0).exit_price, 3439.505));
        }
    }
    // Reserving the percentage fee lowers the requested size (rules :206).
    {
        Flat engine(1033087.4999, 0.01, 0.001, Context::FEE);
        engine.run(xau.data(), static_cast<int>(xau.size()));
        CHECK(engine.observed > 0.0);
        CHECK(engine.trade_count() > 0);
    }
    // expectation corrected: positive position / trades -> 0 / 0, because
    // rules :207 sizes from rounded money but rules :210 compares rounded
    // cost to equity. Neither execution timing nor a resting order exempts
    // the entry. FX and point value scale the cost too (rules :200).
    for (Context mode : {Context::FX, Context::MULTIPLIER, Context::CLOSE_FILL,
                         Context::RESTING_ENTRY}) {
        double capital = 1033087.4999;
        if (mode == Context::FX || mode == Context::MULTIPLIER) capital = 2066174.9999;
        // 300.03 * 3443.625 = 1033190.80875 rounds to 1033190.809.
        if (mode == Context::CLOSE_FILL) capital = 1033190.8088;
        Flat engine(capital, 0.01, 0.001, mode);
        engine.run(xau.data(), static_cast<int>(xau.size()));
        CHECK(near(engine.observed, 0.0));
        CHECK(engine.trade_count() == 0);
    }
    // expectation corrected: 0 units -> 300.02, because the product of the
    // two doubles is 1033156.3724999999. It rounds to 1033156.372, which the
    // capital covers. On paper the cost is half a step higher.
    {
        Flat engine(1033156.3729, 0.01, 0.001, Context::CLOSE_FILL);
        engine.run(xau.data(), static_cast<int>(xau.size()));
        CHECK(near(engine.observed, 300.02));
        CHECK(engine.trade_count() == 1);
    }
    // Whole lots: 300 lots at the 3443.625 signal close cost 1033087.5, a
    // rounding tie over the 1033087.4999 equity, which TradingView drops
    // whatever the next open does (lab tv tests/fixtures/whole_lot_tie
    // jd-flat-tie-gapdown; R5 lane TAIL-D).
    Flat whole(1033087.4999, 0.01, 0.001, Context::INTEGER_LOTS);
    whole.run(xau.data(), static_cast<int>(xau.size()));
    CHECK(near(whole.observed, 0.0));
    CHECK(whole.trade_count() == 0);
}
}
int main() {
    test_reversal_signal_cost_boundary();
    test_flat_signal_cost_across_price_scales();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
