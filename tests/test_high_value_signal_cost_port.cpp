// What an entry costs at its signal, where a fractional minimum lot is worth
// more than one account unit. The size comes from the equity to ten digits, and
// the cost, to ten digits too, has to lie within the equity with all of its
// digits: an entry can be declined for less than a thousandth. The prices and
// the capital are made up.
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
        config.initial_capital = 1004203.28361 + extra;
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
            strategy_entry("Short", false, qnan, qnan, 8.0);
            if (resting_bracket) strategy_exit("Resting", "Short", 100.0, 200000.0);
        }
        if (pine_bar_index() == 1) {
            strategy_entry("Long", true, qnan, qnan, explicit_quantity ? 8.33501 : qnan);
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
        {119500.25, 119500.25, 119500.25, 119500.25, 1, 1000},
        {119500.25, 120100.00, 119500.25, 120000.25, 1, 2000},
        {120000.24, 120200.00, 119900.00, 120100.00, 1, 3000},
        {119950.00, 120150.00, 119850.00, 119900.00, 1, 4000},
    };
    // At the signal the short of 8 has lost 4000, so 1000203.28361 is left.
    // 8.33501 * 120000.25 = 1000203.2837525 rounds to 1000203.284. From 0.0004 more
    // on the equity covers that, and with 0.0004 less it buys one step less.
    // expectation corrected: the sizes and prices of the old bars -> those below,
    // because the prices are made up.
    for (double extra : {-0.001, -0.0004, -0.0001, 0.0, 0.0001, 0.0003, 0.0004, 0.0005, 0.001}) {
        Reversal engine(extra);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        engine.read_frozen();
        const bool admitted = extra <= -0.0004 || extra >= 0.0004;
        const double quantity = extra <= -0.0004 ? 8.335 : 8.33501;
        // expectation corrected: the size -> NaN when not admitted, because that entry has no
        // frozen quantity (the form of test_high_value_price_admission_l4d.cpp:99-103).
        if (admitted) CHECK(near(engine.frozen, quantity));
        else CHECK(std::isnan(engine.frozen));
        CHECK(near(engine.observed, admitted ? quantity : 0.0));
        CHECK(engine.trade_count() == (admitted ? 2 : 1));
        if (engine.trade_count() == 0) continue;
        CHECK(engine.get_trade(0).exit_time == 3000);
        CHECK(near(engine.get_trade(0).qty, 8.0));
        CHECK(near(engine.get_trade(0).exit_price, 120000.24));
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
    // expectation corrected: a long and two trades -> none and one trade, because rules
    // :209 and :210 test the entry at the same mark with or without the bracket.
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
    // expectation corrected: the sizes and prices of the old bars -> those below,
    // because the prices are made up.
    const std::vector<Bar> high = {
        {120000.25, 120000.25, 120000.25, 120000.25, 1, 1000},
        {120000.24, 120200.00, 119900.00, 120100.00, 1, 2000},
        {119950.00, 120150.00, 119850.00, 119900.00, 1, 3000},
    };
    for (double extra : {0.0, 0.0004}) {
        Flat engine(1000203.28361 + extra, 0.00001, 0.01);
        engine.run(high.data(), static_cast<int>(high.size()));
        CHECK(near(engine.observed, extra == 0.0 ? 0.0 : 8.33501));
        CHECK(engine.trade_count() == (extra == 0.0 ? 0 : 1));
    }
    // 340 * 3000.375 = 1020127.5 has no digit to round away. A tenth of a thousandth
    // less rounds up to it, so the size stays and the cost isn't covered.
    const std::vector<Bar> low = {
        {3000.500, 3001.250, 2999.500, 3000.375, 1, 1000},
        {3000.100, 3001.000, 2999.000, 3000.500, 1, 2000},
        {2997.005, 2998.000, 2996.000, 2997.500, 1, 3000},
    };
    for (double extra : {-0.001, -0.0001, 0.0, 0.0001}) {
        Flat engine(1020127.5 + extra, 0.01, 0.001);
        engine.run(low.data(), static_cast<int>(low.size()));
        const bool admitted = extra != -0.0001;
        CHECK(near(engine.observed, !admitted ? 0.0 : extra == -0.001 ? 339.99 : 340.0));
        CHECK(engine.trade_count() == (admitted ? 1 : 0));
        if (admitted && engine.trade_count() == 1) {
            CHECK(near(engine.get_trade(0).entry_price, 3000.100));
            CHECK(near(engine.get_trade(0).exit_price, 2997.005));
        }
    }
    // Reserving the percentage fee lowers the requested size (rules :206).
    {
        Flat engine(1020127.4999, 0.01, 0.001, Context::FEE);
        engine.run(low.data(), static_cast<int>(low.size()));
        CHECK(engine.observed > 0.0);
        CHECK(engine.trade_count() > 0);
    }
    // expectation corrected: positive position / trades -> 0 / 0, because
    // rules :207 sizes from rounded money but rules :210 compares rounded
    // cost to equity. Neither execution timing nor a resting order exempts
    // the entry. FX and point value scale the cost too (rules :200).
    for (Context mode : {Context::FX, Context::MULTIPLIER, Context::CLOSE_FILL,
                         Context::RESTING_ENTRY}) {
        double capital = 1020127.4999;
        if (mode == Context::FX || mode == Context::MULTIPLIER) capital = 2040254.9999;
        // 340.01 * 3000.375 = 1020157.50375 rounds to 1020157.504.
        if (mode == Context::CLOSE_FILL) capital = 1020157.5038;
        Flat engine(capital, 0.01, 0.001, mode);
        engine.run(low.data(), static_cast<int>(low.size()));
        CHECK(near(engine.observed, 0.0));
        CHECK(engine.trade_count() == 0);
    }
    // The product of the doubles 340.58 and 3000.375 is 1021867.7174999999. It
    // rounds to 1021867.717, which the capital covers. On paper the cost is
    // 1021867.7175, which rounds to 1021867.718. These lots bind all the money, and
    // at no price of the next bar does their need round up: there is no margin call.
    {
        Flat engine(1021867.7179, 0.01, 0.001, Context::CLOSE_FILL);
        engine.run(low.data(), static_cast<int>(low.size()));
        CHECK(near(engine.observed, 340.58));
        CHECK(engine.trade_count() == 1);
    }
    // Whole lots: 340 lots at the 3000.375 signal close cost 1020127.5, a
    // rounding tie over the 1020127.4999 equity, which TradingView drops
    // whatever the next open does.
    Flat whole(1020127.4999, 0.01, 0.001, Context::INTEGER_LOTS);
    whole.run(low.data(), static_cast<int>(low.size()));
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
