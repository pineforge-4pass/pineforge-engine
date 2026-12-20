#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

// Public native-route admission twin.  It covers the source command boundary
// that precedes a margin-policy slice: an exact-funded explicit opening is
// accepted, while an over-notional opening is absent before native matching.
//
// It also carries the margin-gate cases ported from the retired
// tests/test_margin_admission_gate.cpp (B, C, D, E, G, H, I, K, L, M, N). Each
// keeps the legacy fixture's prices, sizes, capital, margins and slippage.
// The host is set up through configure_pine_strategy and driven
// through strategy_entry; the book is read through physical_position(),
// trade_count() and get_trade().

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int passed = 0;
int failed = 0;
#define CHECK(expr) do {                                                       \
    if (expr) ++passed; else {                                                 \
        ++failed; std::printf("FAIL %d %s\n", __LINE__, #expr);               \
    }                                                                          \
} while (0)
bool near(double a, double b, double tolerance = 1e-9) {
    return std::abs(a - b) <= tolerance;
}

class AdmissionHost final : public source::PineStrategyHost {
public:
    AdmissionHost(bool is_long, double units, double capital)
        : is_long_(is_long), units_(units) {
        initial_capital_ = capital;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = units;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        margin_long_ = margin_short_ = 100.0;
        process_orders_on_close_ = true;
        pyramiding_ = 1;
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0)
            strategy_entry("entry", is_long_, kNaN, kNaN, units_);
    }

    double position() const { return physical_position().signed_units; }
    std::size_t lots() const { return physical_position().lot_count; }

private:
    bool is_long_;
    double units_;
};

void test_exact_margin_tie_is_admitted() {
    const Bar tape[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 1000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 2000},
    };
    for (bool is_long : {false, true}) {
        AdmissionHost host(is_long, 10.0, 1000.0);
        host.run(tape, 2);
        CHECK(host.last_error().empty());
        CHECK(host.trade_count() == 0);
        CHECK(near(host.position(), is_long ? 10.0 : -10.0));
        CHECK(host.lots() == 1);
    }
}

void test_over_notional_opening_is_dropped_at_source_command_boundary() {
    const Bar tape[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 1000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 2000},
    };
    for (bool is_long : {false, true}) {
        AdmissionHost host(is_long, 10.01, 1000.0);
        host.run(tape, 2);
        CHECK(host.last_error().empty());
        CHECK(host.trade_count() == 0);
        CHECK(near(host.position(), 0.0));
        CHECK(host.lots() == 0);
    }
}

// ---------------------------------------------------------------------------
// Margin-gate cases ported from tests/test_margin_admission_gate.cpp.
// ---------------------------------------------------------------------------

// All prices are on-tick (mintick 0.01), so the zero-slippage directional snap
// is an identity.
Bar mk_bar(std::int64_t ts, double o, double h, double l, double c) {
    return {o, h, l, c, 1.0, ts};
}

// The legacy probe's setup: capital 10000, zero commission, zero slippage and
// margins 100. A case changes one field before it builds its host, as the
// legacy case assigned the member of the same name.
source::PineStrategyConfig gate_config(QtyType qty_type, double qty_value,
                                       int pyramiding) {
    source::PineStrategyConfig config;
    config.initial_capital = 10000.0;
    config.default_qty_type = static_cast<int>(qty_type);
    config.default_qty_value = qty_value;
    config.pyramiding = pyramiding;
    config.margin_long = 100.0;
    config.margin_short = 100.0;
    config.commission_type = static_cast<int>(CommissionType::PERCENT);
    config.commission_value = 0.0;
    config.slippage = 0;
    return config;
}

// Scripted probe: one action per bar.
//   'L' default long "L", 'A' default long add "L2", 'S' default short "S",
//   'B' default long then short in one execution, 'C' default short then long
//   in one execution, 'E' explicit-qty long then short in one execution,
//   '.' nothing.
class GateProbe final : public source::PineStrategyHost {
public:
    explicit GateProbe(const source::PineStrategyConfig& config,
                       double qty_step = 0.0) {
        configure_pine_strategy(config);
        qty_step_ = qty_step;
    }

    std::string script;

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index < 0 || index >= static_cast<int>(script.size())) return;
        switch (script[static_cast<std::size_t>(index)]) {
            case 'L': strategy_entry("L", true); break;
            case 'A': strategy_entry("L2", true); break;
            case 'S': strategy_entry("S", false); break;
            case 'B':
                strategy_entry("L", true);
                strategy_entry("S", false);
                break;
            case 'C':
                strategy_entry("S", false);
                strategy_entry("L", true);
                break;
            case 'E':
                strategy_entry("L", true, kNaN, kNaN, 1.0);
                strategy_entry("S", false, kNaN, kNaN, 1.0);
                break;
            default: break;
        }
    }
};

// The side and the unsigned quantity of the open book: the legacy
// position_side_ and position_qty_.
PositionSide gate_side(const GateProbe& host) {
    const double units = host.physical_position().signed_units;
    if (units > 0.0) return PositionSide::LONG;
    if (units < 0.0) return PositionSide::SHORT;
    return PositionSide::FLAT;
}

double gate_qty(const GateProbe& host) {
    return std::abs(host.physical_position().signed_units);
}

void run_constant_100_script(GateProbe& host, const std::string& script) {
    host.script = script;
    std::vector<Bar> bars(5, mk_bar(1000, 100, 100, 100, 100));
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i].timestamp = static_cast<std::int64_t>((i + 1) * 1000);
    host.run(bars.data(), static_cast<int>(bars.size()));
}

// Ported from tests/test_margin_admission_gate.cpp:167.
void test_all_in_same_dir_add_declined() {
    // B. Same-direction add at pct=100: DECLINED (free_funds ~= 0). With
    // pyramiding=2 the decline comes from the margin gate, not the pyramiding
    // limit.
    GateProbe host(gate_config(QtyType::PERCENT_OF_EQUITY, 100.0, 2));
    host.script = "LA..";
    std::vector<Bar> bars = {
        mk_bar(1000, 100, 100, 100, 100),   // L placed (frozen 100)
        mk_bar(2000, 100, 100, 100, 100),   // L fills: LONG 100 @100; L2 placed
        mk_bar(3000, 100, 100, 100, 100),   // L2: held=10000, free=0 -> DROP
        mk_bar(4000, 100, 100, 100, 100),
    };
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(gate_side(host) == PositionSide::LONG);
    CHECK(near(gate_qty(host), 100.0));   // NOT 200
    CHECK(host.trade_count() == 0);       // no phantom fills/closes
}

// Ported from tests/test_margin_admission_gate.cpp:185.
void test_fractional_same_dir_add_admitted() {
    // C. Same-direction add at pct=10 with one prior lot: ADMITTED.
    //    held = 1000, free_funds = 9000, required = 1000.
    GateProbe host(gate_config(QtyType::PERCENT_OF_EQUITY, 10.0, 2));
    host.script = "LA..";
    std::vector<Bar> bars = {
        mk_bar(1000, 100, 100, 100, 100),
        mk_bar(2000, 100, 100, 100, 100),   // L fills: LONG 10 @100; L2 placed
        mk_bar(3000, 100, 100, 100, 100),   // L2 fills: LONG 20
        mk_bar(4000, 100, 100, 100, 100),
    };
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(gate_side(host) == PositionSide::LONG);
    CHECK(near(gate_qty(host), 20.0));
}

// Ported from tests/test_margin_admission_gate.cpp:205.
void test_reversal_declined_on_adverse_gap() {
    // D. TRUE reversal on an adverse-gap fill bar: DECLINED. Frozen short:
    //    eq_S = 10000 + (110-100)*100 = 11000, qty = 11000/110 = 100,
    //    sizing_price 110. Fill gaps to 111: required = 100*111 = 11100 >
    //    11000 -> the flip is silently dropped; the LONG stays open and no
    //    trade row is emitted.
    GateProbe host(gate_config(QtyType::PERCENT_OF_EQUITY, 100.0, 1));
    host.script = "LS..";
    std::vector<Bar> bars = {
        mk_bar(1000, 100, 100, 100, 100),   // L placed (frozen 100)
        mk_bar(2000, 100, 112, 99, 110),    // L fills @100; S placed
        mk_bar(3000, 111, 112, 110, 111),   // gap up: 100*111 > 11000 -> DROP
        mk_bar(4000, 111, 111, 111, 111),
    };
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(gate_side(host) == PositionSide::LONG);   // flip did NOT happen
    CHECK(near(gate_qty(host), 100.0));
    CHECK(host.trade_count() == 0);
}

// Ported from tests/test_margin_admission_gate.cpp:224.
void test_reversal_admitted_at_exact_tie() {
    // E. Reversal at the exact tie (fill_price == sizing_price): the cost
    //    equals the free funds, and equal is enough. The flip happens with
    //    the frozen qty. At the high of 111 the account has 10900 and the
    //    short needs 11100, so a margin call buys back four times the 200
    //    missing: 4 * floor(200 / 111 in steps of 1e-8) (rule 21).
    GateProbe host(gate_config(QtyType::PERCENT_OF_EQUITY, 100.0, 1));
    host.script = "LS..";
    std::vector<Bar> bars = {
        mk_bar(1000, 100, 100, 100, 100),
        mk_bar(2000, 100, 112, 99, 110),    // L fills @100; S placed (frozen
                                            //   100 = 11000/110, sizing 110)
        mk_bar(3000, 110, 111, 109, 110),   // fill 110 == sizing_price: tie
        mk_bar(4000, 110, 110, 110, 110),
    };
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(gate_side(host) == PositionSide::SHORT);
    // expectation corrected: 100 units and 1 trade -> 92.7927928 and 2,
    // because the call at 111 buys 7.2072072 units back (rule 21).
    CHECK(near(gate_qty(host), 92.7927928));
    CHECK(host.trade_count() == 2);
    if (host.trade_count() == 2) {
        const Trade t0 = host.get_trade(0);
        CHECK(t0.is_long);
        CHECK(near(t0.exit_price, 110.0));
        CHECK(near(t0.pnl, 1000.0));
        const Trade t1 = host.get_trade(1);
        CHECK(!t1.is_long);
        CHECK(near(t1.qty, 7.2072072));
        CHECK(near(t1.exit_price, 111.0));
    }
}

// Ported from tests/test_margin_admission_gate.cpp:295.
void test_slipped_short_reversal_zero_gap_closes_only() {
    // G. The short is sized at 99.98, but tested at the 100 signal mark.
    source::PineStrategyConfig config =
        gate_config(QtyType::PERCENT_OF_EQUITY, 100.0, 1);
    config.slippage = 2;                       // 2 ticks @ mintick 0.01
    GateProbe host(config);
    host.script = "LS..";
    std::vector<Bar> bars = {
        mk_bar(1000, 100, 100, 100, 100),    // L placed
        mk_bar(2000, 100, 100, 100, 100),    // L fills (buy @100.02); S placed
        mk_bar(3000, 100, 100, 100, 100),    // no gap: sell fills @99.98
        mk_bar(4000, 100, 100, 100, 100),
    };
    host.run(bars.data(), static_cast<int>(bars.size()));
    // expectation corrected: SHORT -> FLAT, because rules :205 and :210
    // leave only the close when the requested opening costs more than E.
    CHECK(gate_side(host) == PositionSide::FLAT);
    CHECK(host.trade_count() == 1);
    CHECK(host.trade_count() == 1 && near(host.get_trade(0).exit_price, 99.98));
}

// Ported from tests/test_margin_admission_gate.cpp:336.
void test_reversal_lot_step_slack() {
    // H. Lot-step slack on the REVERSAL arm: a reversal whose adverse gap
    //    costs less than one lot is DECLINED (float guard), and so is one far
    //    above a lot.
    {   // H.1 1-tick adverse gap, shortfall $1.00 against a $1.0001 lot.
        GateProbe host(gate_config(QtyType::PERCENT_OF_EQUITY, 100.0, 1),
                       /*qty_step=*/0.01);   // one lot @ ~100 = ~$1.00 notional
        host.script = "LS..";
        std::vector<Bar> bars = {
            mk_bar(1000, 100, 100, 100, 100),
            mk_bar(2000, 100, 100, 100, 100),   // LONG 100 @100
            mk_bar(3000, 100.01, 100.01, 100.01, 100.01),  // 1-tick gap: costs $1.00 < one lot
            mk_bar(4000, 100.01, 100.01, 100.01, 100.01),
        };
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(gate_side(host) == PositionSide::LONG);    // declined (was SHORT)
        CHECK(host.trade_count() == 0);                  // close leg suppressed
    }
    {   // H.2 a gap far above one lot.
        GateProbe host(gate_config(QtyType::PERCENT_OF_EQUITY, 100.0, 1),
                       /*qty_step=*/0.01);
        host.script = "LS..";
        std::vector<Bar> bars = {
            mk_bar(1000, 100, 100, 100, 100),
            mk_bar(2000, 100, 100, 100, 100),   // LONG 100 @100
            mk_bar(3000, 101, 101, 101, 101),   // $100 over budget >> one lot
            mk_bar(4000, 101, 101, 101, 101),
        };
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(gate_side(host) == PositionSide::LONG);    // declined
    }
}

// Ported from tests/test_margin_admission_gate.cpp:374.
void test_fractional_add_marked_to_market() {
    // I. A FRACTIONAL same-direction add is gated against MARK-TO-MARKET free
    //    margin (pct=50, pyramiding=2). The underwater add is admitted and the
    //    profitable add is DECLINED; a cost-basis rule would invert both.
    {   // I.1 UNDERWATER: price 100 -> 90. equity 9500, held 50*90=4500,
        // free 5000, required 52.78*90=4750 -> ADMITTED.
        GateProbe host(gate_config(QtyType::PERCENT_OF_EQUITY, 50.0, 2));
        host.script = "LA..";
        std::vector<Bar> bars = {
            mk_bar(1000, 100, 100, 100, 100),
            mk_bar(2000, 100, 110, 90, 90),   // L fills @100; down; L2 placed
            mk_bar(3000, 90, 90, 90, 90),
            mk_bar(4000, 90, 90, 90, 90),
        };
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(gate_side(host) == PositionSide::LONG);
        CHECK(gate_qty(host) > 50.0);      // add went on
    }
    {   // I.2 PROFITABLE: price 100 -> 110. equity 10500, held 50*110=5500,
        // free 5000, required 47.73*110=5250 -> DECLINED.
        GateProbe host(gate_config(QtyType::PERCENT_OF_EQUITY, 50.0, 2));
        host.script = "LA..";
        std::vector<Bar> bars = {
            mk_bar(1000, 100, 100, 100, 100),
            mk_bar(2000, 100, 110, 90, 110),  // L fills @100; up; L2 placed
            mk_bar(3000, 110, 110, 110, 110),
            mk_bar(4000, 110, 110, 110, 110),
        };
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(gate_side(host) == PositionSide::LONG);
        CHECK(near(gate_qty(host), 50.0));   // add dropped
    }
}

// Ported from tests/test_margin_admission_gate.cpp:438.
void test_margin_above_100_flat_open_declined() {
    // K. The requested 100 units at 100 require 20000 against 10000.
    source::PineStrategyConfig config =
        gate_config(QtyType::PERCENT_OF_EQUITY, 100.0, 1);
    config.margin_long = 200.0;            // 0.5x leverage
    GateProbe host(config);
    host.script = "L..";
    std::vector<Bar> bars = {
        mk_bar(1000, 100, 100, 100, 100),
        mk_bar(2000, 100, 100, 100, 100),
        mk_bar(3000, 100, 100, 100, 100),
    };
    host.run(bars.data(), static_cast<int>(bars.size()));
    // expectation corrected: LONG / 100 -> FLAT / 0, because rules :210
    // applies the declared margin even when it exceeds 100 percent.
    CHECK(gate_side(host) == PositionSide::FLAT);
    CHECK(near(gate_qty(host), 0.0));
}

// Ported from tests/test_margin_admission_gate.cpp:467.
void test_same_side_market_becomes_reversal_free_margin_gate() {
    // L. The first buy projects a long, so the second call sells two.
    //    At the call the filled position is still short one (rules :84, :211):
    //      held margin       = live_qty(1) * price(100) = 100
    //      reversal order    = close_qty(1) + new_qty(1) = 2 * 100 = 200
    //      total requirement = 300
    //    With equity 299 the second order is silently declined, leaving the
    //    first reversal's LONG open. At the exact equity=300 boundary the
    //    second order is admitted; 301 is the funded control.
    {
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 299.0;
        GateProbe host(config);
        run_constant_100_script(host, "S.B..");
        CHECK(host.trade_count() == 1);              // Seed closed by L only
        CHECK(gate_side(host) == PositionSide::LONG);
        CHECK(near(gate_qty(host), 1.0));
    }
    {
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 300.0;
        GateProbe host(config);
        run_constant_100_script(host, "S.B..");
        CHECK(host.trade_count() == 2);              // exact tie is admitted
        CHECK(gate_side(host) == PositionSide::SHORT);
        CHECK(near(gate_qty(host), 1.0));
    }
    {
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 301.0;
        GateProbe host(config);
        run_constant_100_script(host, "S.B..");
        CHECK(host.trade_count() == 2);
        CHECK(gate_side(host) == PositionSide::SHORT);
        CHECK(near(gate_qty(host), 1.0));
    }
}

// Ported from tests/test_margin_admission_gate.cpp:517.
void test_same_side_role_change_scope_controls() {
    // M. An explicit size and a default size face the same test. The
    // filled short and a sell of two cost 300 at the short margin rate.
    {   // M.1 explicit quantity
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 299.0;
        GateProbe host(config);
        run_constant_100_script(host, "S.E..");
        // expectation corrected: 2 / SHORT -> 1 / LONG, because rules :211
        // refuses the second order at 300 > 299 even with an explicit size.
        CHECK(host.trade_count() == 1);
        CHECK(gate_side(host) == PositionSide::LONG);
        CHECK(near(gate_qty(host), 1.0));
    }
    {   // M.2 the first buy has not filled at the second call
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 299.0;
        config.margin_long = 50.0;
        config.margin_short = 100.0;     // requested side
        GateProbe host(config);
        run_constant_100_script(host, "S.B..");
        // expectation corrected: 2 / SHORT -> 1 / LONG, because rules :211
        // counts the filled short, not the projected long at half margin.
        CHECK(host.trade_count() == 1);
        CHECK(gate_side(host) == PositionSide::LONG);
        CHECK(near(gate_qty(host), 1.0));
    }
    {   // M.3 requested-side margin != 100 is inert
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 299.0;
        config.margin_long = 100.0;      // live held side before the second fill
        config.margin_short = 50.0;      // requested side
        GateProbe host(config);
        run_constant_100_script(host, "S.B..");
        CHECK(host.trade_count() == 2);
        CHECK(gate_side(host) == PositionSide::SHORT);
        CHECK(near(gate_qty(host), 1.0));
    }
    {   // M.4 ordinary same-direction FIXED add is inert
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 2);
        config.initial_capital = 299.0;
        GateProbe host(config);
        run_constant_100_script(host, "LA...");
        CHECK(host.trade_count() == 0);
        CHECK(gate_side(host) == PositionSide::LONG);
        CHECK(near(gate_qty(host), 2.0));
    }
    {   // M.5 percent-of-equity pair goes to gross admission
        source::PineStrategyConfig config =
            gate_config(QtyType::PERCENT_OF_EQUITY, 100.0, 1);
        config.initial_capital = 300.0;
        GateProbe host(config);
        run_constant_100_script(host, "S.B..");
        CHECK(host.trade_count() == 1);
        CHECK(gate_side(host) == PositionSide::LONG);
        CHECK(near(gate_qty(host), 3.0));
    }
}

// Ported from tests/test_margin_admission_gate.cpp:583.
void test_same_side_role_change_slippage_basis() {
    // N. Each seed has lost 1 at the 100 mark. A sell of two needs
    // 300 at the call, so capitals 301 and 300 straddle that boundary.
    // A buy of two also needs 100 + 2*101 = 302 for the price test.
    // At both 305 and 304 it clears that test before either sibling fills.
    {   // N.1 slipped SHORT transaction exact tie admits
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 301.0;
        config.slippage = 100;
        GateProbe host(config);
        run_constant_100_script(host, "S.B..");
        CHECK(host.trade_count() == 2);
        CHECK(gate_side(host) == PositionSide::SHORT);
        if (host.trade_count() == 2) {
            const Trade first = host.get_trade(0);
            const Trade second = host.get_trade(1);
            CHECK(near(first.entry_price, 99.0));
            CHECK(near(first.exit_price, 101.0));
            CHECK(near(second.entry_price, 101.0));
            CHECK(near(second.exit_price, 99.0));
        }
    }
    {   // N.2 slipped SHORT transaction one dollar short declines
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 300.0;
        config.slippage = 100;
        GateProbe host(config);
        run_constant_100_script(host, "S.B..");
        CHECK(host.trade_count() == 1);
        CHECK(gate_side(host) == PositionSide::LONG);
        if (host.trade_count() == 1) {
            const Trade first = host.get_trade(0);
            CHECK(near(first.entry_price, 99.0));
            CHECK(near(first.exit_price, 101.0));
        }
    }
    {   // N.3 both admitted
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 305.0;
        config.slippage = 100;
        GateProbe host(config);
        run_constant_100_script(host, "L.C..");
        CHECK(host.trade_count() == 2);
        CHECK(gate_side(host) == PositionSide::LONG);
        if (host.trade_count() == 2) {
            const Trade first = host.get_trade(0);
            const Trade second = host.get_trade(1);
            CHECK(near(first.entry_price, 101.0));
            CHECK(near(first.exit_price, 99.0));
            // expectation corrected: 99 / 101 -> 101 / 99, because rules :297
            // fills the buy before the sell, which cuts both long lots.
            CHECK(near(second.entry_price, 101.0));
            CHECK(near(second.exit_price, 99.0));
        }
    }
    {   // N.4 equity 303 still covers 302
        source::PineStrategyConfig config = gate_config(QtyType::FIXED, 1.0, 1);
        config.initial_capital = 304.0;
        config.slippage = 100;
        GateProbe host(config);
        run_constant_100_script(host, "L.C..");
        // expectation corrected: 1 / SHORT -> 2 / LONG, because rules :211,
        // :212 and :213 test both orders at the call and rules :297 buys first.
        CHECK(host.trade_count() == 2);
        CHECK(gate_side(host) == PositionSide::LONG);
        if (host.trade_count() == 2) {
            const Trade first = host.get_trade(0);
            CHECK(near(first.entry_price, 101.0));
            CHECK(near(first.exit_price, 99.0));
            const Trade second = host.get_trade(1);
            CHECK(near(second.entry_price, 101.0));
            CHECK(near(second.exit_price, 99.0));
        }
    }
}

}  // namespace

int main() {
    test_exact_margin_tie_is_admitted();
    test_over_notional_opening_is_dropped_at_source_command_boundary();
    test_all_in_same_dir_add_declined();
    test_fractional_same_dir_add_admitted();
    test_reversal_declined_on_adverse_gap();
    test_reversal_admitted_at_exact_tie();
    test_slipped_short_reversal_zero_gap_closes_only();
    test_reversal_lot_step_slack();
    test_fractional_add_marked_to_market();
    test_margin_above_100_flat_open_declined();
    test_same_side_market_becomes_reversal_free_margin_gate();
    test_same_side_role_change_scope_controls();
    test_same_side_role_change_slippage_basis();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
