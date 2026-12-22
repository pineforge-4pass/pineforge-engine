/*
 * test_exit_bracket_pending_entry_leg.cpp — TV binds exit brackets to ENTRY
 * INSTANCES via from_entry, not to the net position.
 *
 * A strategy.exit re-issue MODIFIES every live leg carrying that exit id (each
 * keeping its own binding) and ADDITIONALLY arms one new leg bound to the
 * pending entry order whose id == from_entry, if one exists at that moment.
 * The engine armed exactly ONE order per exit id, so a re-issue that coincided
 * with a pending same-id entry under-reserved: two qty=1 brackets covered only
 * 2 units of a position that became 4.
 *
 * The paired-bracket probe's rule, illustrated synthetically,
 * pyramiding=2, ETH-USDT-USDT 15m. The three shapes below must
 * hold SIMULTANEOUSLY; each one falsifies a different naive rule.
 *
 * (i)  LEG MULTIPLICITY. A 2u long carried from a prior bar with both
 *      LongT1/LongT2 live; an OR bar re-issues both brackets (stop
 *      re-priced to orLow=1410.00) while a same-id 2u entry is pending.
 *      The stop closes FOUR units at 1410.00 later, tagged T1/T2/T1/T2 —
 *      a full bracket pair PER ENTRY INSTANCE, carried pair first (FIFO):
 *          T1 1410.00 q1  carried entry @1400.00
 *          T2 1410.00 q1  carried entry @1400.00
 *          T1 1410.00 q1  added entry   @1420.00
 *          T2 1410.00 q1  added entry   @1420.00
 *      Engine pre-fix: only the carried pair closed; the added 2u collapsed
 *      into one unprotected trade that survived to a later reversal.
 *
 * (ii) THE COUNTER-CASE that refutes a blanket multiply. Same
 *      shape (live carried Short bracket + pending same-id entry, both
 *      brackets re-issued in the same block) but ShortT1 had already been
 *      CONSUMED earlier, so it has no live leg and arms only the ONE
 *      pending-entry leg. A single T1 later closes exactly 1 unit
 *      (the carried remnant, FIFO). `reserved = qty * (open legs + pending
 *      entries)` would close 2 units at 1422.00 and desync later trades —
 *      a regression on a locus the engine already matches. Green both pre- and
 *      post-fix by construction: it is the guard, not the repro.
 *
 * (iii) NO ADMISSIBLE PENDING ENTRY. The third short is over
 *      pyramiding=2 and TV rejects it, so the re-issue binds to nothing new:
 *      ShortT1 (no live leg, no admissible pending entry) arms NOTHING because
 *      the two live ShortT2 legs already reserve the whole position, and
 *      ShortT2 re-arms BOTH its legs. A later stop @1426.00 closes 2 units
 *      tagged "T2 Exit" / "T2 Exit" — the double-T2 label that only this model
 *      reproduces. Needs the pyramiding-count fix (an entry the cap will
 *      refuse at fill contributes no bracket leg). Assertions retain original inputs.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <pineforge/engine.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/source/order_link_run.hpp"

#include "oracle_fixture_config_shim.hpp"
#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>

using namespace pineforge;

namespace pineforge::source {
struct OrderLinkTest {
    static const auto& machine(const OrderLink& link) { return link.run_->machine; }
    static std::size_t pending(const OrderLink& link) { return link.run_->pending_children.size(); }
};
} // namespace pineforge::source

static int tests_passed = 0;
static int tests_failed = 0;
static int setup_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

// Failed foundations are errors, never evidence for a reservation mismatch.
#define CHECK_SETUP(expr)                                                       \
    do {                                                                       \
        const bool setup_ok = static_cast<bool>(expr);                          \
        CHECK(setup_ok);                                                       \
        if (!setup_ok) {                                                       \
            std::printf("SETUP FAILURE %s:%d %s\n", __FILE__, __LINE__, #expr); \
            ++setup_failed;                                                    \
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

class BracketProbe : public pineforge::source::PineStrategyHost {
public:
    BracketProbe() {
        initial_capital_ = 1000000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 2.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        pyramiding_ = 2;
        process_orders_on_close_ = false;
    }

    std::string exit_id(int i) const { return closed_trade_exit_id(i); }
    double entry_price(int i) const { return closed_trade_entry_price(i); }
    double exit_price(int i) const { return closed_trade_exit_price(i); }
    double size(int i) const { return closed_trade_size(i); }
    double position_size() const { return signed_position_size(); }

    int rows_with_exit_id(const std::string& xid) const {
        int n = 0;
        for (int i = 0; i < trade_count(); ++i) {
            if (closed_trade_exit_id(i) == xid) ++n;
        }
        return n;
    }

protected:
    // The strategy's bracket pair: qty=1 T1/T2 legs sharing one stop, both
    // attached to entry id "L" — the paired-bracket probe's shape.
    void arm_brackets(double t1_limit, double t2_limit, double stop) {
        strategy_exit("T1", "L", t1_limit, stop, kNaN, kNaN, kNaN,
                      100.0, "", 1.0);
        strategy_exit("T2", "L", t2_limit, stop, kNaN, kNaN, kNaN,
                      100.0, "", 1.0);
    }
};

// ── (i) A re-issue over a pending same-id entry arms both legs ─────────────
//
//  bar 0  entry L(2u) + T1/T2 (stop 90)          [flat: one deferred leg each]
//  bar 1  L fills @100                            pos 2u  [L:2]
//  bar 2  entry L(2u) AGAIN + T1/T2 re-issued (stop 95) while L is pending
//         -> T1: 1 live leg + 1 pending entry = 2 legs
//         -> T2: 1 live leg + 1 pending entry = 2 legs
//  bar 3  L#2 fills @110                          pos 4u  [L:2 @100, L:2 @110]
//  bar 4  low 90 crosses the 95 stop -> ALL FOUR legs fire @95
class CarriedPairProbe : public BracketProbe {
public:
    void on_source_bar(const Bar& /*bar*/) override {
        switch (bar_index_) {
            case 0:
                strategy_entry("L", true, kNaN, kNaN, 2.0);
                arm_brackets(200.0, 300.0, 90.0);
                break;
            case 2:
                strategy_entry("L", true, kNaN, kNaN, 2.0);
                arm_brackets(210.0, 310.0, 95.0);
                break;
            default: break;
        }
    }
};

static std::vector<Bar> carried_pair_bars() {
    return {
        mk(100, 101,  99, 100, 1000),   // 0
        mk(100, 101,  99, 100, 2000),   // 1  L fills @100
        mk(100, 101,  99, 100, 3000),   // 2  re-issue over the pending L
        mk(110, 111, 105, 110, 4000),   // 3  L#2 fills @110
        mk(105, 106,  90,  95, 5000),   // 4  stop 95 crossed
        mk( 95,  96,  94,  95, 6000),   // 5
    };
}

// ── (ii)+(iii): consumed leg, then a cap-refused entry ─────────────────────
//
//  bar 0  entry L(2u) + T1(lim 110)/T2(lim 150), stop 80
//  bar 1  L fills @100                            pos 2u  [A:2]
//  bar 2  high 111 -> T1 limit 110 fills 1u       pos 1u  [A:1]   T1 CONSUMED
//  bar 3  entry L(2u) + T1(lim 105)/T2(lim 150) re-issued while L is pending
//         -> T1: 0 live legs + 1 pending entry = ONE leg      <- (ii)
//         -> T2: 1 live leg  + 1 pending entry = two legs
//  bar 4  L#2 fills @100                          pos 3u  [A:1, B:2]  count 2
//  bar 5  high 106 -> T1 limit 105 fills exactly 1u (FIFO -> A's remnant)
//         pos 2u [B:2]; entry count stays 2 (monotone)
//         then: entry L(2u) + T1(lim 200)/T2(lim 250) re-issued, stop 95
//         -> the pending L is over pyramiding=2: no admissible pending entry
//         -> T1: 0 live legs, and the two live T2 legs already reserve the
//                whole 2u position -> NOTHING armed                <- (iii)
//         -> T2: 2 live legs, no pending entry -> BOTH re-armed
//  bar 6  L#3's fill attempt is refused by the pyramiding cap  pos 2u
//  bar 7  low 90 crosses the 95 stop -> 2 units @95, BOTH tagged T2
class ConsumedLegProbe : public BracketProbe {
public:
    void on_source_bar(const Bar& /*bar*/) override {
        switch (bar_index_) {
            case 0:
                strategy_entry("L", true, kNaN, kNaN, 2.0);
                arm_brackets(110.0, 150.0, 80.0);
                break;
            case 3:
                strategy_entry("L", true, kNaN, kNaN, 2.0);
                arm_brackets(105.0, 150.0, 80.0);
                break;
            case 5:
                strategy_entry("L", true, kNaN, kNaN, 2.0);
                arm_brackets(200.0, 250.0, 95.0);
                break;
            default: break;
        }
    }
};

static std::vector<Bar> consumed_leg_bars() {
    return {
        mk(100, 101,  99, 100, 1000),   // 0
        mk(100, 101,  99, 100, 2000),   // 1  L fills @100
        mk(100, 111,  99, 100, 3000),   // 2  T1 limit 110 -> 1u
        mk(100, 101,  99, 100, 4000),   // 3  re-issue over the pending L
        mk(100, 101,  99, 100, 5000),   // 4  L#2 fills @100
        mk(100, 106,  99, 100, 6000),   // 5  T1 limit 105 -> exactly 1u
        mk(100, 101,  99, 100, 7000),   // 6  L#3 refused by the cap
        mk(100, 101,  90,  95, 8000),   // 7  stop 95 crossed
        mk( 95,  96,  94,  95, 9000),   // 8
    };
}

}  // namespace

// ---- (i) four units exit at the stop, a full pair per entry instance -------

static void test_reissue_over_pending_entry_arms_a_pair_per_instance() {
    std::printf("test_reissue_over_pending_entry_arms_a_pair_per_instance\n");
    CarriedPairProbe eng;
    auto bars = carried_pair_bars();
    eng.run(bars.data(), (int)bars.size());

    // TV's row ordering: T1/T2 against the carried lot (FIFO first), then T1/T2
    // against the added lot. Pre-fix only the first two rows existed and 2
    // units survived unprotected.
    CHECK(eng.trade_count() == 4);
    CHECK(eng.rows_with_exit_id("T1") == 2);
    CHECK(eng.rows_with_exit_id("T2") == 2);
    for (int i = 0; i < eng.trade_count() && i < 4; ++i) {
        CHECK(near(eng.size(i), 1.0));
        CHECK(near(eng.exit_price(i), 95.0));
    }
    // Recorded on TradingView (the paired-bracket probe): T1 then T2 close the carried lot before T1 then T2 close the add.
    if (eng.trade_count() == 4) {
        CHECK(eng.exit_id(0) == std::string("T1"));
        CHECK(near(eng.entry_price(0), 100.0));   // carried lot
        CHECK(eng.exit_id(1) == std::string("T2"));
        CHECK(near(eng.entry_price(1), 100.0));   // carried lot
        CHECK(eng.exit_id(2) == std::string("T1"));
        CHECK(near(eng.entry_price(2), 110.0));   // added lot
        CHECK(eng.exit_id(3) == std::string("T2"));
        CHECK(near(eng.entry_price(3), 110.0));   // added lot
    }
    CHECK(near(eng.position_size(), 0.0));        // pre-fix: 2.0 survived
}

namespace {

class WaitingExitProbe final : public BracketProbe {
public:
    WaitingExitProbe() {
        // Keep each stop on its own lot so FIFO cannot hide which filled first.
        close_entries_rule_any_ = true;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("A", true, kNaN, kNaN, 2.0);
        if (bar_index_ == 1) {
            strategy_entry("B", true, 96.0, kNaN, 1.0);
            strategy_exit("XB", "B", kNaN, 90.0, kNaN, kNaN, kNaN, 100.0, "", 1.0);
        }
        if (bar_index_ == 2)
            strategy_exit("XA", "A", kNaN, 90.0, kNaN, kNaN, kNaN, 100.0, "", 2.0);
    }
};

}  // namespace

static void test_waiting_exit_takes_age_at_entry_fill() {
    WaitingExitProbe eng;
    const std::vector<Bar> bars{
        mk(100, 101, 99, 100, 1000),
        mk(100, 101, 99, 100, 2000),  // A opens; B and XB are placed.
        mk(100, 101, 98, 100, 3000),  // XA starts working while B waits.
        mk(100, 101, 95,  97, 4000),  // B fills and XB starts working.
        mk( 97,  98, 89,  91, 5000),  // Both stops are reached.
    };
    eng.run(bars.data(), static_cast<int>(bars.size()));
    CHECK_SETUP(eng.last_error().empty());

    // Derived, not measured: XA works before XB because XB waits for B to fill.
    CHECK(eng.trade_count() == 2);
    if (eng.trade_count() != 2) return;
    const auto first = eng.get_trade(0);
    const auto second = eng.get_trade(1);
    CHECK(first.entry_id == "A" && first.exit_id == "XA");
    CHECK(first.entry_bar_index == 1 && first.exit_bar_index == 4);
    CHECK(near(first.qty, 2.0) && near(first.entry_price, 100.0) && near(first.exit_price, 90.0));
    CHECK(second.entry_id == "B" && second.exit_id == "XB");
    CHECK(second.entry_bar_index == 3 && second.exit_bar_index == 4);
    CHECK(near(second.qty, 1.0) && near(second.entry_price, 96.0) && near(second.exit_price, 90.0));
}

static void test_cancel_waiting_bracket_without_replacement() {
    struct Probe final : BracketProbe {
        std::uint64_t tail = 0;
        bool observed = false;
        void on_source_bar(const Bar&) override {
            const auto& machine = source::OrderLinkTest::machine(link_);
            if (bar_index_ == 0) {
                strategy_entry("entry", true, 90, kNaN, 1);
                strategy_exit("guard", "entry", kNaN, kNaN, kNaN, kNaN, kNaN,
                              100, {}, kNaN, {}, 10, 10);
            } else if (bar_index_ == 1) {
                CHECK_SETUP(source::OrderLinkTest::pending(link_) == 2);
                tail = machine.state().tail;
                strategy_cancel("guard");
            } else if (bar_index_ == 2) {
                CHECK_SETUP(machine.orders().size() == 1 && machine.cover().empty());
                CHECK(machine.state().tail == tail);
                CHECK(source::OrderLinkTest::pending(link_) == 0);
                observed = true;
            }
        }
    } probe;
    probe.set_syminfo_mintick(0.01);
    const auto bars = carried_pair_bars();
    probe.run(bars.data(), 3);
    CHECK_SETUP(probe.last_error().empty() && probe.observed);
}

static void test_bracket_birth_and_next_order() {
    namespace no = pineforge::native_order;
    struct Probe final : BracketProbe {
        bool delivered = false;
        void on_source_bar(const Bar&) override {
            if (bar_index_ == 0) {
                strategy_entry("entry", true, kNaN, kNaN, 1);
                strategy_exit("guard", "entry", kNaN, kNaN, kNaN, kNaN, kNaN,
                              100, {}, kNaN, {}, 1000, 1000);
            } else if (bar_index_ == 1) {
                // Delivery must retire the waiting pair before another calculation.
                CHECK_SETUP(position_size() == 1);
                CHECK(source::OrderLinkTest::pending(link_) == 0);
                delivered = true;
                strategy_entry("fresh", true, kNaN, kNaN, 1);
            }
        }
    } probe;
    probe.set_syminfo_mintick(0.01);
    probe.fixture_retain_all_events();
    const auto bars = carried_pair_bars();
    probe.run(bars.data(), 3);
    CHECK_SETUP(probe.last_error().empty() && probe.delivered && probe.position_size() == 2);
    std::vector<no::DefinitionRef> accepted;
    std::vector<std::uint64_t> armed;
    int fresh = 0;
    for (const auto& row : probe.native_events(0)) {
        if (!row.command) continue;
        if (const auto* create = std::get_if<no::AcceptedEvent>(&*row.command)) {
            accepted.push_back(create->definition);
            // expectation corrected: 4 -> 7 for the fresh entry, because the exit now
            // takes its own number and a place for each of its two prices when its lot
            // opens. Measured on TradingView with owned scripts (2026-12-22): an exit
            // takes its place in the queue when its lot opens.
            const bool late = create->definition->request.label == "fresh";
            CHECK(create->handle().incarnation == (late ? 7 : accepted.size()));
            CHECK(create->birth().acceptance_ordinal == create->ordinal);
        } else if (const auto* arm = std::get_if<no::ArmedEvent>(&*row.command)) {
            const auto& child = *arm->definition;
            const auto id = child.handle.incarnation;
            CHECK_SETUP(id >= 2 && id <= 3 && id <= accepted.size());
            if (id < 2 || id > 3 || id > accepted.size()) continue;
            CHECK(child.handle == accepted[id - 1]->handle);
            CHECK(child.birth == accepted[id - 1]->birth);
            CHECK(child.birth.acceptance_ordinal < arm->ordinal);
            armed.push_back(id);
        } else if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
            if (fill->request().label != "fresh") continue;
            ++fresh;
            // expectation corrected: 4 -> 7 twice, because the exit took 4, 5 and 6 at the
            // opening. Measured on TradingView with owned scripts (2026-12-22): an exit
            // takes its place in the queue when its lot opens.
            CHECK(fill->handle().incarnation == 7);
            CHECK(fill->opened_lot_incarnation == 7);
        }
    }
    CHECK(accepted.size() == 4 && accepted.back()->request.label == "fresh");
    CHECK(armed.size() == 2 && armed.front() != armed.back());
    CHECK(fresh == 1);
}

// ---- (ii) a consumed leg arms ONE leg; the limit closes exactly 1 unit -----
// ---- (iii) a cap-refused entry arms no new leg; both T2 legs re-price ------

static void test_consumed_leg_and_capped_entry() {
    std::printf("test_consumed_leg_and_capped_entry\n");
    ConsumedLegProbe eng;
    auto bars = consumed_leg_bars();
    eng.run(bars.data(), (int)bars.size());

    // rows: T1@110 (1u), T1@105 (1u), then the 2-unit stop-out @95.
    CHECK(eng.trade_count() == 4);
    if (eng.trade_count() < 4) return;

    // (ii) the 2026-03-27 locus. ShortT1 had no live leg, so the re-issue arms
    // exactly ONE leg and the limit touch closes exactly ONE unit — FIFO
    // against the carried remnant. A blanket qty*(legs+pending) multiply would
    // close 2 here.
    CHECK(eng.exit_id(0) == std::string("T1"));
    CHECK(near(eng.size(0), 1.0));
    CHECK(near(eng.exit_price(0), 110.0));
    CHECK(eng.exit_id(1) == std::string("T1"));
    CHECK(near(eng.size(1), 1.0));
    CHECK(near(eng.exit_price(1), 105.0));
    CHECK(near(eng.entry_price(1), 100.0));       // the carried remnant, FIFO

    // (iii) the 2026-03-29 locus. The over-cap entry never fills, so no third
    // lot appears; T1 arms nothing and BOTH surviving T2 legs fire at the stop.
    CHECK(eng.exit_id(2) == std::string("T2"));
    CHECK(near(eng.size(2), 1.0));
    CHECK(near(eng.exit_price(2), 95.0));
    CHECK(eng.exit_id(3) == std::string("T2"));
    CHECK(near(eng.size(3), 1.0));
    CHECK(near(eng.exit_price(3), 95.0));
    CHECK(eng.rows_with_exit_id("T1") == 2);      // never a third T1
    CHECK(eng.rows_with_exit_id("T2") == 2);
    CHECK(near(eng.position_size(), 0.0));
}

// ---- rerun determinism (handle reuse) --------------------------------------

static void test_rerun_reproduces_the_leg_census() {
    std::printf("test_rerun_reproduces_the_leg_census\n");
    CarriedPairProbe eng;
    auto bars = carried_pair_bars();
    eng.run(bars.data(), (int)bars.size());
    CHECK(eng.trade_count() == 4);

    eng.run(bars.data(), (int)bars.size());
    CHECK(eng.trade_count() == 4);
    CHECK(eng.rows_with_exit_id("T1") == 2);
    CHECK(eng.rows_with_exit_id("T2") == 2);
    CHECK(near(eng.position_size(), 0.0));
}

namespace {

class PartialReservationProbe : public source::PineStrategyHost {
public:
    struct Opening {
        std::uint64_t origin;
        std::string id;
        int bar;
        double units;
    };
    PartialReservationProbe(const source::PineStrategyConfig& config,
                            double tick, double quantity_step) {
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", quantity_step);
    }

    using source::PineStrategyHost::native_state;
    double position() const { return signed_position_size(); }
    std::vector<Opening> openings;

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                const NativeDecisionContext& context) override {
        if (std::abs(event.opened_units) > 0.0) {
            openings.push_back({event.handle().incarnation, event.request().label,
                               static_cast<int>(context.coordinate.interval_index),
                               std::abs(event.opened_units)});
        }
    }
};

static bool run_reservation(PartialReservationProbe& probe,
                            const std::vector<Bar>& bars, const std::string& label) {
    probe.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    CHECK_SETUP(probe.last_error().empty());
    if (!probe.last_error().empty()) {
        std::printf("SETUP FAILURE [%s]: %s\n", label.c_str(), probe.last_error().c_str());
        return false;
    }
    return true;
}

class AddBarPercentProbe final : public PartialReservationProbe {
public:
    explicit AddBarPercentProbe(int add_bar, bool from_average = false, int close_delay = 1)
        : PartialReservationProbe(config(), 0.01, 0.00001), add_bar_(add_bar),
          from_average_(from_average), close_delay_(close_delay) {}

    struct TakeProfit { std::uint64_t handle; int bar; double units, reserved; };
    std::vector<TakeProfit> fills;
    std::vector<std::pair<std::uint64_t, int>> spent;

    void on_source_bar(const Bar&) override {
        // Rule 9 marks the lot that spent its share. FIFO trade rows can
        // name a different opening, and a round can fill both shares.
        const auto& machine = source::OrderLinkTest::machine(link_);
        for (const auto& lot : machine.lots()) {
            const auto& done = machine.done(lot);
            const auto uses = std::count(done.begin(), done.end(), "TP");
            if (!uses) continue;
            CHECK(uses == 1 && lot.id == "Long" && lot.steps * 2 == lot.size);
            if (std::none_of(spent.begin(), spent.end(), [&](const auto& seen) {
                    return seen.first == lot.number;
                }))
                spent.emplace_back(lot.number, bar_index_);
        }
        if (bar_index_ == 0 || bar_index_ == add_bar_ - 1)
            strategy_entry("Long", true, kNaN, kNaN, 0.02);
        if (position() > 0.0)
            strategy_exit("TP", "Long", from_average_ ? position_avg_price() * 1.01 : 101,
                          kNaN, kNaN, kNaN, kNaN, 50.0);
        if (bar_index_ == add_bar_ + close_delay_) strategy_close("Long");
    }

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        PartialReservationProbe::on_native_applied_event(event, context);
        if (event.request().label != "TP") return;
        const auto handle = event.handle().incarnation;
        const auto* reserved = std::get_if<native_order::RemainingProjectionUnits>(
            &event.remaining_before);
        CHECK(reserved != nullptr);
        if (reserved)
            fills.push_back({handle, static_cast<int>(context.coordinate.interval_index),
                             event.closed_units, reserved->q});
    }

private:
    static source::PineStrategyConfig config() {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 10000;
        cfg.pyramiding = 2;
        cfg.close_entries_rule_any = false;
        return cfg;
    }
    int add_bar_;
    bool from_average_;
    int close_delay_;
};

static void test_percent_exit_on_add_fill_bar() {
    for (bool gap : {false, true}) {
        const int add_bar = gap ? 2 : 3;
        AddBarPercentProbe probe(add_bar);
        std::vector<Bar> bars;
        for (int i = 0; i <= add_bar + 2; ++i) {
            const auto time = (i + 1) * 60000LL;
            if (i < add_bar) bars.push_back(mk(100, 100.25, 99.75, 100, time));
            else if (i == add_bar && !gap) bars.push_back(mk(100.5, 102, 100.25, 101.5, time));
            else bars.push_back(mk(102, 103, 101.5, 102, time));
        }
        if (!run_reservation(probe, bars, "percent exit on add fill")) continue;
        CHECK_SETUP(probe.openings.size() == 2);
        if (probe.openings.size() != 2) continue;
        const auto& first = probe.openings[0];
        const auto& add = probe.openings[1];
        CHECK_SETUP(first.bar == 1 && add.bar == add_bar && first.origin != add.origin);
        CHECK_SETUP(near(first.units, 0.02) && near(add.units, 0.02));

        // Each fill spends its own opening's share; FIFO books both against the first lot.
        CHECK(probe.fills.size() == 2);
        if (probe.fills.size() == 2) {
            CHECK(probe.fills[0].handle != probe.fills[1].handle);
            for (const auto& fill : probe.fills)
                CHECK(fill.bar == add_bar && near(fill.units, 0.01) && near(fill.reserved, 0.01));
            CHECK(probe.spent.size() == 2);
            for (const auto& opening : probe.openings)
                CHECK(std::count(probe.spent.begin(), probe.spent.end(),
                                 std::make_pair(opening.origin, add_bar)) == 1);
        }
        CHECK(probe.trade_count() == 3);
        if (probe.trade_count() != 3) continue;
        for (int i = 0; i != 2; ++i) {
            const auto trade = probe.get_trade(i);
            CHECK(trade.exit_id == "TP" && trade.exit_bar_index == add_bar);
            CHECK(trade.entry_incarnation == first.origin && near(trade.qty, 0.01));
            CHECK(near(trade.exit_price, gap ? 102.0 : 101.0));
        }
        const auto remainder = probe.get_trade(2);
        // strategy.close("Long") closed the remainder.
        CHECK(remainder.exit_id == "Close entry(s) order Long" && remainder.exit_bar_index == add_bar + 2);
        CHECK(remainder.entry_incarnation == add.origin && near(remainder.qty, 0.02));
    }
}

static void test_percent_add_after_first_take_profit() {
    // The first opening has already spent TP when the add is placed. Its
    // remaining 0.01 lot still sets the limit and is first in the FIFO book.
    for (bool resting : {false, true}) {
        AddBarPercentProbe probe(3, true, 2);
        const std::vector<Bar> bars{
            mk(100, 100, 100, 100, 60000),
            mk(100, 100, 100, 100, 120000),
            mk(101, 102, 100, 100, 180000),  // first TP at 101; queue the add
            resting ? mk(98.5, 100, 98, 99, 240000) : mk(102, 103, 101, 102, 240000),
            mk(99, 101, 98, 100, 300000),   // repriced TP at 99.99 if still working
            mk(101, 103, 100, 102, 360000), // another touch must not spend either share again
            mk(102, 103, 101, 102, 420000),
        };
        if (!run_reservation(probe, bars, "add after spent percentage exit")) continue;
        CHECK_SETUP(probe.openings.size() == 2);
        if (probe.openings.size() != 2) continue;
        const auto& first = probe.openings[0];
        const auto& add = probe.openings[1];
        CHECK_SETUP(first.bar == 1 && add.bar == 3 && first.origin != add.origin);
        CHECK_SETUP(near(first.units, 0.02) && near(add.units, 0.02));
        CHECK(probe.fills.size() == 2);
        if (probe.fills.size() == 2) {
            CHECK(probe.spent.size() == 2);
            CHECK(probe.fills[0].bar == 2 && probe.spent.size() == 2
                  && probe.spent[0] == std::make_pair(first.origin, 2));
            CHECK(probe.fills[1].bar == (resting ? 4 : 3) && probe.spent.size() == 2
                  && probe.spent[1] == std::make_pair(add.origin, resting ? 4 : 3));
            CHECK(probe.fills[0].handle != probe.fills[1].handle);
            for (const auto& fill : probe.fills)
                CHECK(near(fill.units, 0.01) && near(fill.reserved, 0.01));
        }
        CHECK(probe.trade_count() == 3);
        if (probe.trade_count() != 3) continue;
        const auto tp = probe.get_trade(1);
        CHECK(tp.exit_id == "TP" && tp.entry_incarnation == first.origin && near(tp.qty, 0.01));
        CHECK(tp.exit_bar_index == (resting ? 4 : 3) && near(tp.exit_price, resting ? 99.99 : 102));
        const auto tail = probe.get_trade(2);
        // strategy.close("Long") closed the tail.
        CHECK(tail.exit_id == "Close entry(s) order Long" && tail.exit_bar_index == 6);
        CHECK(tail.entry_incarnation == add.origin && near(tail.qty, 0.02));
    }
}

class PercentAfterFillProbe final : public PartialReservationProbe {
public:
    PercentAfterFillProbe() : PartialReservationProbe(configuration(), 0.01, 1.0) {}

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true, kNaN, kNaN, 4.0);
        if (bar_index_ == 3) strategy_entry("L", true, kNaN, kNaN, 6.0);
        if (bar_index_ >= 1 && bar_index_ <= 6)
            strategy_exit("TP", "L", 110.0, kNaN, kNaN, kNaN, kNaN, 50.0);
        if (bar_index_ == 5) {
            position_before_touch = position();
            const auto& pending = pending_intent_view();
            CHECK(pending.size() == 1);
            CHECK(pending.copy_v1(0, &working) == 0);
        }
        if (bar_index_ == 7) {
            position_after_retouch = position();
            strategy_close("L");
        }
    }

    struct Fill {
        std::uint64_t handle;
        int bar;
        double units;
        std::size_t first_row, rows;
    };
    std::vector<Fill> tp;
    pf_pending_order_v1_t working{};
    double position_before_touch = kNaN;
    double position_after_retouch = kNaN;

private:
    static source::PineStrategyConfig configuration() {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.pyramiding = 2;
        cfg.close_entries_rule_any = false;
        cfg.margin_long = cfg.margin_short = 0.0;
        return cfg;
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        PartialReservationProbe::on_native_applied_event(event, context);
        if (event.request().label == "TP" && event.closed_units > 0.0)
            tp.push_back({event.handle().incarnation, event.interval_index(), event.closed_units,
                          event.first_trade_index, event.closed_trade_count});
    }
};

static void test_percentage_reissue_after_fill_covers_only_the_add() {
    PercentAfterFillProbe probe;
    const std::vector<Bar> bars = {
        mk(100, 101, 99, 100,  60000),  // submit 4
        mk(100, 101, 99, 100, 120000),  // open 4, place TP
        mk(100, 111, 99, 100, 180000),  // TP spends the first opening's 2
        mk(100, 111, 99, 100, 240000),  // retouch, then submit 6
        mk(104, 105, 103, 104, 300000), // open 6; reissue with both lots held
        mk(104, 105, 103, 104, 360000), // reissue again before the touch
        mk(104, 111, 103, 104, 420000), // the add owns 3; FIFO books 2 + 1
        mk(104, 111, 103, 104, 480000), // retouch; close the remainder
        mk(103, 104, 102, 103, 540000),
    };
    if (!run_reservation(probe, bars, "percent-after-fill")) return;
    CHECK_SETUP(probe.openings.size() == 2);
    if (probe.openings.size() != 2) return;
    const auto& first = probe.openings[0];
    const auto& add = probe.openings[1];
    CHECK_SETUP(first.id == "L" && first.bar == 1 && near(first.units, 4.0));
    CHECK_SETUP(add.id == "L" && add.bar == 4 && near(add.units, 6.0));
    CHECK_SETUP(first.origin != 0 && add.origin != 0 && first.origin != add.origin);
    CHECK_SETUP(!probe.tp.empty() && probe.tp[0].bar == 2 && near(probe.tp[0].units, 2.0));
    double add_bar_tp_units = 0;
    for (const auto& fill : probe.tp)
        if (fill.bar == 6) add_bar_tp_units += fill.units;
    CHECK(near(add_bar_tp_units, 3.0)); // Half the 6-unit add.
    CHECK(probe.tp.size() == 2);
    if (probe.tp.size() != 2) return;
    const auto& fill = probe.tp[1];
    CHECK(fill.handle != probe.tp[0].handle && fill.bar == 6 && near(fill.units, 3.0));
    CHECK(fill.first_row == 1 && fill.rows == 2);
    // Derived from rule 10; the old value had no TradingView reading.
    // Only the add grants TP another half. Check the standing order before
    // it fills and the position after the next touch (rule 9).
    const auto& leg = probe.working;
    CHECK(std::string(leg.id) == "TP" && std::string(leg.from_entry) == "L");
    CHECK(leg.quantity_intent_kind == 3); // A fraction, no explicit quantity.
    CHECK(near(leg.qty_percent, 50.0));
    CHECK(near(leg.qty, 3.0));
    CHECK(near(leg.qty, add.units * leg.qty_percent / 100.0));
    CHECK(near(probe.position_before_touch, 8.0));
    CHECK(near(probe.position_after_retouch, 5.0));
    CHECK(probe.trade_count() == 4);
    if (probe.trade_count() != 4) return;
    for (int i = 0; i < 4; ++i) {
        const auto row = probe.get_trade(i);
        CHECK(!row.open_at_end && row.is_long);
        CHECK(row.entry_id == "L" && row.entry_incarnation == (i < 2 ? first.origin : add.origin));
        CHECK(row.entry_bar_index == (i < 2 ? 1 : 4));
        CHECK(near(row.entry_price, i < 2 ? 100.0 : 104.0));
        // strategy.close("L") closed the last row after strategy.exit("TP").
        CHECK(row.exit_id == (i < 3 ? "TP" : "Close entry(s) order L"));
        CHECK(row.exit_bar_index == (i == 0 ? 2 : i < 3 ? 6 : 8));
        CHECK(near(row.exit_price, i < 3 ? 110.0 : 103.0));
        CHECK(near(row.qty, i < 2 ? 2.0 : i == 2 ? 1.0 : 5.0));
    }
    CHECK(near(probe.position(), 0.0));
}

} // namespace

int main(int argc, char** argv) {
    std::printf("=== test_exit_bracket_pending_entry_leg ===\n");

    const std::string row = argc == 2 ? argv[1] : "";
    if (argc > 2 || (!row.empty() && row != "controls"
                    && row != "percent-on-add"
                    && row != "percent-after-fill" && row != "unequal-percent-after-fill"
                    && row != "waiting-exit-age")) {
        std::printf("unknown reservation row\n");
        return 2;
    }
    if (row.empty() || row == "controls") {
        test_cancel_waiting_bracket_without_replacement();
        test_bracket_birth_and_next_order();
        test_reissue_over_pending_entry_arms_a_pair_per_instance();
        test_consumed_leg_and_capped_entry();
        test_rerun_reproduces_the_leg_census();
    }
    if (row.empty() || row == "waiting-exit-age")
        test_waiting_exit_takes_age_at_entry_fill();
    if (row.empty() || row == "percent-on-add")
        test_percent_exit_on_add_fill_bar();
    if (row.empty() || row == "percent-after-fill")
        test_percent_add_after_first_take_profit();
    if (row.empty() || row == "unequal-percent-after-fill")
        test_percentage_reissue_after_fill_covers_only_the_add();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    std::printf("setup failures: %d\n", setup_failed);
    if (setup_failed > 0) return 2;
    return (tests_failed > 0) ? 1 : 0;
}
