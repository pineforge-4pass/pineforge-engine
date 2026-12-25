// A29 CHECK-parity native-route twin. Base body copied from ab9714be;
// rewrite only owner-private drives/reads while retaining literal checks.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define PendingOrder L4dPendingOrder
#define pending_orders_ l4d_pending_rows()
#define OrderType L4dOrderType
#define ShortSeedCollisionRole L4dShortSeedRole
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

/*
 * test_pyramiding_count_partial_drain.cpp — `pyramiding` bounds the number of
 * OCCUPIED ENTRY SLOTS in the current directional position, tested at
 * admission time. A slot is returned when the entry is retired by a CLOSE-PATH
 * order (strategy.close / close_all / reversal / broker close) and is NOT
 * returned when another logical entry's BRACKET drains it by FIFO. R20 adds
 * the proved ordinary two-distinct-ID exception: brackets fully retiring
 * their own unique lot release its slot if no earlier foreign/ambiguous
 * bracket slice shadowed it. Reaching flat releases every slot.
 *
 * Bug (pre-fix): settle_position_after_partial_exit() unconditionally
 * re-derived position_entry_count_ from pyramid_entries_.size(). A
 * strategy.exit bracket fill that DRAINED an entry leg while the position
 * stayed open therefore handed the pyramid slot back, and the next
 * same-direction market entry filled an add TradingView rejects.
 *
 * Ground truth (clause 4 — bracket drain PINS the slot) —
 * the paired-bracket probe's rule, pyramiding=2,
 * ETH-USDT-USDT 15m, illustrated synthetically (original inputs stay below):
 *
 *   bar A  SHORT 2u @1500.00                              first entry
 *   bar B  ShortT1 limit 1460.00 fills 1u                  (never flat)
 *   bar C  SHORT 2u @1462.00                              second entry admitted
 *   bar D  limit 1422.00 fills 1u = the first entry's remnant
 *          -> that leg drains; pyramid_entries_.size() 2 -> 1
 *   bar E  SHORT would be entry 3 > pyramiding 2           entry rejected
 *
 * Both reductions of the first entry were `strategy.exit` T1 bracket fills,
 * i.e. the entry was FULLY closed and TV still refused the third entry.
 *
 * The synthetic price gate on bar E is true (prior close 1420.00 <
 * vwap 1425.00 and < orMid 1423.00) and the strategy.exit calls in the SAME
 * if-block execute (the carried stops re-arm from orHigh=1470.00
 * to orHigh=1426.00 and fire later). Pine runs the block; the
 * broker emulator refused only the entry. Tape-wide rescan of
 * the original window confirms a single day on which TV skipped a
 * gate-satisfied OR entry; the entries at streak=2 were all admitted, and
 * none came at streak=3.
 *
 * Ground truth (clause 3 — close-path retirement RELEASES the slot) —
 * the grid-bot probe, pyramiding=200: many entry fills over
 * few REUSED entry ids, far more than 200 entries between two flats, and
 * always far fewer than 200 CONCURRENT open entries. Every exit is
 * strategy.close("L"+i) — zero strategy.exit calls in the script. TV admits
 * all. A counter that never released would refuse more than half. The same
 * shape holds for the xau grid (pyramiding=50, 48 levels).
 *
 * Fix: settle_position_after_partial_exit() takes the reduction cause. Only
 * PositionReductionCause::BRACKET_EXIT keeps the counter monotone
 * (std::max against pyramid_entries_.size()); every other cause re-derives it
 * from pyramid_entries_.size(). The cause is derived at the EXIT-order fill
 * site from the kClosePrefix ("__close__") id stamp that strategy.close /
 * close_all put on their materialised EXIT orders.
 *
 *   A. locus-2 shape: entry A 2u, BRACKET partial exit 1u, entry B 2u
 *      (count=2), BRACKET partial exit drains A's remnant, third
 *      same-direction MARKET entry is REJECTED — no fill event, no trade row,
 *      position untouched.
 *      (RED pre-fix: the drain reset count to 1 and the third entry filled.)
 *   B. counterfactual: after a full close the counter resets and the very
 *      same entry call admits again.
 *   C. a partial exit that does NOT drain a leg is inert either way (the
 *      second entry still admits) — pins that the fix only bites on drain.
 *   D. the grid-bot clause: A's exact shape but the draining exit is
 *      strategy.close("A", qty=1) instead of a bracket leg — the slot IS
 *      returned and the third same-direction entry is ADMITTED.
 *      (RED under the unconditional-monotone rule: count stays 2 and the
 *      third entry is refused, which is the grid-bot probe's regression.)
 */

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

static bool near(double a, double b, double tol = 1e-6) {
    return std::fabs(a - b) <= tol;
}

namespace {

static constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

static Bar mk(double o, double h, double l, double c, int64_t ts) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c;
    b.volume = 1000.0; b.timestamp = ts;
    return b;
}

class PyramidProbe : public pineforge::source::PineStrategyHost {
public:
    PyramidProbe() {
        initial_capital_ = 1000000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 2.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        pyramiding_ = 2;
        process_orders_on_close_ = false;
    }

    std::string entry_id(int i) const { return closed_trade_entry_id(i); }
    std::string exit_id(int i) const { return BacktestEngine::closed_trade_exit_id(i); }
    double size(int i) const { return closed_trade_size(i); }
    double exit_price(int i) const { return closed_trade_exit_price(i); }
    double position_size() const { return signed_position_size(); }

    // Count closed rows whose entry lot came from a given entry id.
    int rows_for_entry(const std::string& id) const {
        int n = 0;
        for (int i = 0; i < trade_count(); ++i) {
            if (closed_trade_entry_id(i) == id) ++n;
        }
        return n;
    }
};

// ── A/B: the locus-2 trace (every reduction is a strategy.exit BRACKET) ───
//
// X1/X2 are strategy.exit legs: their pending EXIT orders carry the plain ids
// "X1"/"X2", NOT the "__close__" stamp, so the fill site classifies both as
// PositionReductionCause::BRACKET_EXIT. The exit_id assertions below pin that
// — a rewrite that routed the drain through strategy.close would change them.
//
//  bar 0  signal entry A (2u)
//  bar 1  A fills @100                      pos 2u   [A:2]        count 1
//         signal exit X1 from A, limit 110, qty 1
//  bar 2  X1 fills 1u @110                  pos 1u   [A:1]        count 1
//         signal entry B (2u)
//  bar 3  B fills @100                      pos 3u   [A:1, B:2]   count 2
//         signal exit X2 from B, limit 120, qty 1
//  bar 4  X2 fills 1u @120 (FIFO -> drains A)  BRACKET_EXIT
//                                           pos 2u   [B:2]        count 2 (fixed)
//                                                                       1 (pre-fix)
//         signal entry C (2u)                       <- must be REJECTED
//  bar 5  C's fill attempt lands here
//  bar 6  (flat_reset only) close_all signalled
//  bar 7  close_all fills; signal entry D (2u)
//  bar 8  D fills                                   <- must be ADMITTED
//  bar 9  close_all signalled
//  bar 10 close_all fills
class DrainProbe : public PyramidProbe {
public:
    explicit DrainProbe(bool flat_reset_tail, bool owned_drain = false)
        : flat_reset_tail_(flat_reset_tail), owned_drain_(owned_drain) {}
    std::string third_id = "C";
    int slots_after_drain = -1;

    void on_source_bar(const Bar& /*bar*/) override {
        switch (bar_index_) {
            case 0: strategy_entry("A", true, kNaN, kNaN, 2.0); break;
            case 1: strategy_exit("X1", "A", 110.0, kNaN, kNaN, kNaN, kNaN,
                                  100.0, "", 1.0); break;
            case 2: strategy_entry("B", true, kNaN, kNaN, 2.0); break;
            case 3: strategy_exit("X2", owned_drain_ ? "A" : "B", 120.0, kNaN, kNaN, kNaN, kNaN,
                                  100.0, "", 1.0); break;
            case 4:
                slots_after_drain = position_entry_count_;
                strategy_entry(third_id, true, kNaN, kNaN, 2.0); break;
            case 6: if (flat_reset_tail_) strategy_close_all(); break;
            case 7: if (flat_reset_tail_) strategy_entry("D", true, kNaN, kNaN, 2.0);
                    break;
            case 9: if (flat_reset_tail_) strategy_close_all(); break;
            default: break;
        }
    }

private:
    bool flat_reset_tail_;
    bool owned_drain_;
};

static std::vector<Bar> drain_bars() {
    return {
        mk(100, 101,  99, 100, 1000),   // 0
        mk(100, 101,  99, 100, 2000),   // 1  A fills @100
        mk(100, 111,  99, 100, 3000),   // 2  X1 limit 110
        mk(100, 101,  99, 100, 4000),   // 3  B fills @100
        mk(100, 121,  99, 100, 5000),   // 4  X2 limit 120 (drains A)
        mk(100, 101,  99, 100, 6000),   // 5  C's fill attempt
        mk(100, 101,  99, 100, 7000),   // 6
        mk(100, 101,  99, 100, 8000),   // 7
        mk(100, 101,  99, 100, 9000),   // 8
        mk(100, 101,  99, 100, 10000),  // 9
        mk(100, 101,  99, 100, 11000),  // 10
    };
}

}  // namespace

// ---- A: the drained pyramid slot is NOT handed back ------------------------

static void test_drained_leg_does_not_free_a_pyramid_slot() {
    std::printf("test_drained_leg_does_not_free_a_pyramid_slot\n");
    DrainProbe eng(/*flat_reset_tail=*/false);
    auto bars = drain_bars();
    eng.run(bars.data(), (int)bars.size());

    // Only the two partial-exit rows exist. Entry C never filled: no fill
    // event, no trade row, and the live position is still exactly B's 2 units.
    CHECK(eng.trade_count() == 2);
    CHECK(eng.entry_id(0) == std::string("A"));
    CHECK(eng.exit_id(0) == std::string("X1"));
    CHECK(near(eng.size(0), 1.0));
    CHECK(near(eng.exit_price(0), 110.0));
    CHECK(eng.entry_id(1) == std::string("A"));      // FIFO drains A's remnant
    // The draining exit is a strategy.exit BRACKET leg (no "__close__" stamp)
    // -> BRACKET_EXIT -> the slot stays occupied. Scenario D is the same shape
    // with a close-path drain and the opposite verdict.
    CHECK(eng.exit_id(1) == std::string("X2"));
    CHECK(near(eng.size(1), 1.0));
    CHECK(near(eng.exit_price(1), 120.0));
    CHECK(eng.rows_for_entry("C") == 0);
    CHECK(near(eng.position_size(), 2.0));           // pre-fix: 4.0
}

// ---- B: a full close resets the counter; the same call then admits ---------

static void test_flat_reset_readmits_the_entry() {
    std::printf("test_flat_reset_readmits_the_entry\n");
    DrainProbe eng(/*flat_reset_tail=*/true);
    auto bars = drain_bars();
    eng.run(bars.data(), (int)bars.size());

    // X1(1u from A) + X2(1u from A) + close_all(2u from B) + close_all(2u from D)
    CHECK(eng.trade_count() == 4);
    CHECK(eng.rows_for_entry("C") == 0);             // still rejected
    CHECK(eng.entry_id(2) == std::string("B"));
    CHECK(near(eng.size(2), 2.0));
    // D opened a fresh position after FLAT -> count reset to 1 -> admitted.
    CHECK(eng.entry_id(3) == std::string("D"));
    CHECK(near(eng.size(3), 2.0));
    CHECK(near(eng.position_size(), 0.0));
}

// ---- C: a non-draining partial exit stays inert ---------------------------

namespace {

// Same shape, but the first partial exit takes only half of A's 2 units and
// the second entry follows immediately: no leg is ever drained, so the
// monotone counter and the size-derived counter agree throughout.
class NoDrainProbe : public PyramidProbe {
public:
    void on_source_bar(const Bar& /*bar*/) override {
        switch (bar_index_) {
            case 0: strategy_entry("A", true, kNaN, kNaN, 2.0); break;
            case 1: strategy_exit("X1", "A", 110.0, kNaN, kNaN, kNaN, kNaN,
                                  100.0, "", 1.0); break;
            case 2: strategy_entry("B", true, kNaN, kNaN, 2.0); break;
            case 4: strategy_close_all(); break;
            default: break;
        }
    }
};

}  // namespace

static void test_partial_exit_without_drain_is_inert() {
    std::printf("test_partial_exit_without_drain_is_inert\n");
    NoDrainProbe eng;
    auto bars = drain_bars();
    eng.run(bars.data(), (int)bars.size());

    // A(2u) - 1u exit = 1u remnant, then B(2u) admits (entry #2 <= 2).
    // close_all on bar 4 flushes both surviving lots at bar 5's open.
    CHECK(eng.trade_count() == 3);
    CHECK(eng.exit_id(0) == std::string("X1"));
    CHECK(near(eng.size(0), 1.0));
    CHECK(eng.entry_id(1) == std::string("A"));
    CHECK(near(eng.size(1), 1.0));
    CHECK(eng.entry_id(2) == std::string("B"));
    CHECK(near(eng.size(2), 2.0));
    CHECK(near(eng.position_size(), 0.0));
}

// ---- D: a CLOSE-PATH drain DOES free the pyramid slot ---------------------

namespace {

// ── D: scenario A's shape, with strategy.close doing the draining ─────────
//
// The grid-bot clause. The grid-bot probe reuses its entry ids for many fills and
// retires every one with strategy.close(); TV never refuses an entry even
// though far more than 200 accumulate between flats under a cap of 200, because
// occupancy stays far below it. A rule that pinned the slot on ANY reduction
// would refuse more than half of the TV-admitted entries.
//
//  bar 0  signal entry A (2u)
//  bar 1  A fills @100                      pos 2u   [A:2]        count 1
//         signal exit X1 from A, limit 110, qty 1   (BRACKET, non-draining)
//  bar 2  X1 fills 1u @110                  pos 1u   [A:1]        count 1
//         signal entry B (2u)
//  bar 3  B fills @100                      pos 3u   [A:1, B:2]   count 2
//         signal strategy.close("A", qty=1) -> deferred EXIT "__close__A"
//  bar 4  "__close__A" fills 1u @open 100 (FIFO -> drains A's remnant)
//                                           pos 2u   [B:2]        count 1
//         signal entry C (2u)                       <- must be ADMITTED
//  bar 5  C fills @100                      pos 4u   [B:2, C:2]   count 2
//  bar 6  close_all signalled
//  bar 7  close_all fills -> flat
class CloseDrainProbe : public PyramidProbe {
public:
    void on_source_bar(const Bar& /*bar*/) override {
        switch (bar_index_) {
            case 0: strategy_entry("A", true, kNaN, kNaN, 2.0); break;
            case 1: strategy_exit("X1", "A", 110.0, kNaN, kNaN, kNaN, kNaN,
                                  100.0, "", 1.0); break;
            case 2: strategy_entry("B", true, kNaN, kNaN, 2.0); break;
            case 3: strategy_close("A", "drain", /*qty=*/1.0); break;
            case 4: strategy_entry("C", true, kNaN, kNaN, 2.0); break;
            case 6: strategy_close_all(); break;
            default: break;
        }
    }
};

}  // namespace

static void test_close_path_drain_frees_a_pyramid_slot() {
    std::printf("test_close_path_drain_frees_a_pyramid_slot\n");
    CloseDrainProbe eng;
    auto bars = drain_bars();
    eng.run(bars.data(), (int)bars.size());

    // X1(A 1u @110) + __close__A(A 1u @100) + close_all(B 2u) + close_all(C 2u)
    CHECK(eng.trade_count() == 4);

    CHECK(eng.entry_id(0) == std::string("A"));
    CHECK(eng.exit_id(0) == std::string("X1"));       // bracket leg, no drain
    CHECK(near(eng.size(0), 1.0));
    CHECK(near(eng.exit_price(0), 110.0));

    // The DRAIN of A's remnant travels the close path: the materialised EXIT
    // order carries the kClosePrefix stamp, so the reduction cause is
    // SCRIPT_ORDER and the pyramid slot is returned.
    CHECK(eng.entry_id(1) == std::string("A"));
    // strategy.close("A") drained the remnant.
    CHECK(eng.exit_id(1) == std::string("Close entry(s) order A"));
    CHECK(near(eng.size(1), 1.0));
    CHECK(near(eng.exit_price(1), 100.0));

    // The third same-direction entry is ADMITTED — this is exactly the cell
    // the unconditional-monotone rule got wrong (RED there: 0 rows for C,
    // trade_count 3, final position 2u).
    CHECK(eng.rows_for_entry("C") == 1);
    CHECK(eng.entry_id(2) == std::string("B"));
    CHECK(near(eng.size(2), 2.0));
    CHECK(eng.entry_id(3) == std::string("C"));
    CHECK(near(eng.size(3), 2.0));
    CHECK(near(eng.position_size(), 0.0));
}

// R20 covered TV owner/cross-owner contrast: an A-bound bracket retiring
// the unique A lot returns one slot while B remains. The original X2-from-B
// fixture above drains A by FIFO on behalf of B and must keep both slots.
static void test_owned_bracket_retirement_returns_slot() {
    for (const std::string& id : {std::string("C"),std::string("A")}) {
        DrainProbe eng(false, true);
        eng.third_id=id;
        auto bars=drain_bars();
        eng.run(bars.data(),static_cast<int>(bars.size()));
        CHECK(eng.slots_after_drain==1);
        CHECK(eng.trade_count()==2);
        CHECK(eng.entry_id(0)=="A" && eng.entry_id(1)=="A");
        CHECK(eng.exit_id(0)=="X1" && eng.exit_id(1)=="X2");
        CHECK(near(eng.position_size(),4.0));
    }
}

class OwnedHistoryProbe : public PyramidProbe {
public:
    bool cross_first=false;
    bool is_long=true, full_first=false;
    double first_qty=1, final_qty=1;
    int slots=-1;
    void on_source_bar(const Bar&) override {
        switch(bar_index_) {
            case 0:
                slots=-1;
                strategy_entry("A",is_long,kNaN,kNaN,2);
                strategy_entry("B",is_long,kNaN,kNaN,2);break;
            case 1: strategy_exit("X1",cross_first?"B":"A",is_long?110:90,kNaN,kNaN,kNaN,kNaN,100,"",first_qty);break;
            case 3:
                if(!full_first) strategy_exit("X2","A",is_long?120:80,kNaN,kNaN,kNaN,kNaN,100,"",final_qty);
                break;
            case 4:
                slots=position_entry_count_;
                strategy_entry("C",is_long,kNaN,kNaN,2);break;
        }
    }
};
static void test_prior_cross_owner_slice_keeps_slot() {
    for(bool cross : {false,true}) {
        OwnedHistoryProbe p;p.cross_first=cross;auto bars=drain_bars();
        p.run(bars.data(),static_cast<int>(bars.size()));
        // Derived, not measured: rule 15 reports both slices against A, leaving one lot in the FIFO list.
        CHECK(p.slots==1);
        CHECK(near(p.position_size(),cross?2:4));
        CHECK(p.trade_count()==2);
        CHECK(p.entry_id(0)=="A" && p.entry_id(1)=="A");
    }
}

static void test_owned_slot_full_zero_and_reuse() {
    for(bool is_long : {false,true}) {
        auto bars=drain_bars();
        if(!is_long) for(auto& b:bars) {
            const double hi=b.high,lo=b.low;
            b.open=200-b.open;b.high=200-lo;b.low=200-hi;b.close=200-b.close;
        }
        for(bool zero_first : {false,true}) {
            OwnedHistoryProbe p;p.is_long=is_long;
            p.full_first=!zero_first;p.first_qty=zero_first?0:2;
            p.final_qty=2;p.cross_first=zero_first;
            p.run(bars.data(),static_cast<int>(bars.size()));
            // Derived, not measured: zero units select 100% of B, so the next exit closes the last lot, A.
            CHECK(p.slots==(zero_first?0:1));
            // Derived, not measured: rule 4 adds two units to a flat book or to B's two remaining units.
            CHECK(near(p.position_size(),(is_long?1:-1)*(zero_first?2:4)));
            // Derived, not measured: the omitted-size rule closes B before A when the first quantity is zero.
            CHECK(p.trade_count()==(zero_first?2:1));
            // expectation corrected: 2 -> -2 for the short mirror, because
            // Pine sizes encode the configured side; long remains +2.
            CHECK(near(p.size(0),is_long?2:-2));
        }
        OwnedHistoryProbe reuse;reuse.is_long=is_long;reuse.cross_first=true;
        reuse.run(bars.data(),static_cast<int>(bars.size()));
        // Derived, not measured: rule 15 charges both one-unit exits to A, leaving only B on the list.
        CHECK(reuse.slots==1);
        reuse.cross_first=false;
        reuse.run(bars.data(),static_cast<int>(bars.size()));
        CHECK(reuse.slots==1);
        CHECK(near(reuse.position_size(),is_long?4:-4));
    }
}

int main() {
    std::printf("=== test_pyramiding_count_partial_drain ===\n");

    test_drained_leg_does_not_free_a_pyramid_slot();
    test_flat_reset_readmits_the_entry();
    test_partial_exit_without_drain_is_inert();
    test_close_path_drain_frees_a_pyramid_slot();
    test_owned_bracket_retirement_returns_slot();
    test_prior_cross_owner_slice_keeps_slot();
    test_owned_slot_full_zero_and_reuse();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return (tests_failed > 0) ? 1 : 0;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost
