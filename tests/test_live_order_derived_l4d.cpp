// Derived, not measured: the native host exposes the same order and position values through its public queries.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define PendingOrder L4dPendingOrder
#define OrderType L4dOrderType
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

// Derived, not measured: the engine and the C interface report the same pending orders, positions and trailing prices.
// Include the C declarations first so their prototypes stay visible.
#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>
using namespace pineforge;
using pineforge::source::PendingOrder;
namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)
bool near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }
Bar flat_bar(double p, int64_t ts) { return Bar{p, p, p, p, 1.0, ts}; }
const double kNaN = std::numeric_limits<double>::quiet_NaN();

// Derived, not measured: the partition tells callers how the order quantity was determined.
constexpr int kExplicit = 0, kFrozenPlacement = 1;

// ---------------------------------------------------------------------------
// A. Explicit-qty MARKET entry + offset bracket (the brief's case).
// Bar 0: strategy.entry("L", qty=2) + strategy.exit("x", "L", profit=300t,
// loss=200t); mintick 0.01. The MARKET rests until bar 1's open (100).
class ExplicitBracketProbe final : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            // strategy_entry(id, is_long, limit, stop, qty, ...) on this branch.
            strategy_entry("L", true, kNaN, kNaN, 2.0);
            // strategy_exit(id, from_entry, limit, stop, trail_points,
            //   trail_offset, trail_price, qty_percent, comment, qty,
            //   oca_name, profit_ticks, loss_ticks)
            strategy_exit("x", "L", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0, "",
                          kNaN, "", /*profit_ticks=*/300.0, /*loss_ticks=*/200.0);
        }
    }
};

void test_explicit_bracket() {
    std::vector<Bar> bars = {flat_bar(100, 0)};
    ExplicitBracketProbe s0; s0.set_syminfo_mintick(0.01); s0.run(bars.data(), 1);
    // After bar 0: MARKET entry resting (index 0), exit resting unresolved (1).
    CHECK(s0.pending_order_count() == 2);
    CHECK(s0.pending_order_at(0).type == OrderType::MARKET);
    CHECK(s0.pending_order_at(1).type == OrderType::EXIT);
    double qty = 0; int close_only = -1, partition = -1;
    CHECK(s0.probe_fill_qty(0, 100.0, &qty, &close_only, &partition) == 0);
    // Derived, not measured: without a lot step the explicit two units stay two.
    CHECK(near(qty, 2.0) && partition == kExplicit && close_only == 0);
    // An EXIT has no opening size: rc 1, outputs cleared.
    qty = 7; close_only = 7; partition = 7;
    CHECK(s0.probe_fill_qty(1, 100.0, &qty, &close_only, &partition) == 1);
    CHECK(std::isnan(qty) && close_only == 0 && partition == -1);
    // The from_entry "L" has not filled: unresolved, offsets unresolvable.
    CHECK(s0.pending_order_level_resolved(1) == 0);
    CHECK(s0.pending_order_level_resolved(0) == 1);   // entries always resolve
    double stop = 0, limit = 0, trail = 0;
    CHECK(s0.pending_order_effective_levels(1, &stop, &limit, &trail) == 0);
    CHECK(std::isnan(stop) && std::isnan(limit) && std::isnan(trail));
    // Flat: no average price, no cycle, no trail best.
    CHECK(s0.position_cycle_seq() == 0);
    CHECK(std::isnan(s0.trail_best_price()));
    // Bounds / null-pointer contract.
    CHECK(s0.probe_fill_qty(2, 100.0, &qty, &close_only, &partition) == -1);
    CHECK(s0.probe_fill_qty(-1, 100.0, &qty, &close_only, &partition) == -1);
    CHECK(s0.probe_fill_qty(0, 100.0, nullptr, &close_only, &partition) == -1);
    CHECK(s0.pending_order_level_resolved(2) == -1);
    CHECK(s0.pending_order_effective_levels(2, &stop, &limit, &trail) == -1);
    CHECK(s0.pending_order_effective_levels(0, &stop, nullptr, &trail) == -1);

    bars.push_back(flat_bar(100, 60'000));
    ExplicitBracketProbe s1; s1.set_syminfo_mintick(0.01); s1.run(bars.data(), 2);
    // Entry filled at bar 1's open = 100; only the bracket rests.
    // Derived from rule 11 (machine play); no TradingView reading
    CHECK(s1.pending_order_count() == 2);
    CHECK(s1.pending_order_at(0).type == OrderType::EXIT);
    CHECK(s1.pending_order_level_resolved(0) == 1);
    stop = kNaN; limit = kNaN; trail = kNaN;
    CHECK(s1.pending_order_effective_levels(0, &stop, &limit, &trail) == 0);
    // Derived, not measured: the fill price anchors both exit offsets.
    //   limit = entry + dir * profit_ticks * mintick = 100 + 300 * 0.01 = 103
    //   stop  = entry - dir * loss_ticks   * mintick = 100 - 200 * 0.01 = 98
    // Derived from rule 11 (machine play); no TradingView reading
    double other_stop = kNaN, other_limit = kNaN, other_trail = kNaN;
    CHECK(s1.pending_order_effective_levels(1, &other_stop, &other_limit, &other_trail) == 0);
    CHECK(std::isnan(trail) && std::isnan(other_trail));
    CHECK((near(limit, 103.0) && std::isnan(stop) && near(other_stop, 98.0) && std::isnan(other_limit))
          || (near(other_limit, 103.0) && std::isnan(other_stop) && near(stop, 98.0) && std::isnan(limit)));
    CHECK(near(s1.position_avg_price(), 100.0));
    CHECK(s1.position_cycle_seq() >= 1);
    // Derived from rule 12 (machine play); no TradingView reading
    CHECK(std::isnan(s1.pending_intent_view().trail_best_price()));

    // C ABI: same values through the exports; NULL handle -> -1 / NaN / 0.
    pf_strategy_t h = &s1;
    qty = 0; close_only = -1; partition = -1;
    CHECK(strategy_pending_order_fill_qty(h, 0, 100.0, &qty, &close_only, &partition) == 1);
    CHECK(strategy_pending_order_level_resolved(h, 0) == 1);
    stop = kNaN; limit = kNaN; trail = kNaN;
    CHECK(strategy_pending_order_effective_levels(h, 0, &stop, &limit, &trail) == 0);
    // Derived from rule 11 (machine play); no TradingView reading
    other_stop = other_limit = other_trail = kNaN;
    CHECK(strategy_pending_order_effective_levels(h, 1, &other_stop, &other_limit, &other_trail) == 0);
    CHECK(std::isnan(trail) && std::isnan(other_trail));
    CHECK((near(limit, 103.0) && std::isnan(stop) && near(other_stop, 98.0) && std::isnan(other_limit))
          || (near(other_limit, 103.0) && std::isnan(other_stop) && near(stop, 98.0) && std::isnan(limit)));
    CHECK(near(strategy_position_avg_price(h), 100.0));
    CHECK(strategy_position_cycle_seq(h) == s1.position_cycle_seq());
    // Derived from rule 12 (machine play); no TradingView reading
    CHECK(std::isnan(strategy_trail_best_price(h)));
    CHECK(strategy_pending_order_fill_qty(nullptr, 0, 100.0, &qty, &close_only, &partition) == -1);
    CHECK(strategy_pending_order_level_resolved(nullptr, 0) == -1);
    CHECK(strategy_pending_order_effective_levels(nullptr, 0, &stop, &limit, &trail) == -1);
    CHECK(std::isnan(strategy_position_avg_price(nullptr)));
    CHECK(std::isnan(strategy_trail_best_price(nullptr)));
    CHECK(strategy_position_cycle_seq(nullptr) == -1);
    // Derived from rule 11 (machine play); no TradingView reading
    CHECK(strategy_pending_order_level_resolved(h, 1) == 1);
    CHECK(strategy_pending_order_level_resolved(h, 2) == -1);   // out of range
}

// ---------------------------------------------------------------------------
// Measured on TradingView (2026-12-10): a resting percentage stop keeps its size across a gap.
// Derived, not measured: 10000 divided by the stop level of 101 gives 99 whole units in the placement partition.
class DefaultStopProbe final : public pineforge::source::PineStrategyHost {
public:
    DefaultStopProbe() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        qty_step_ = 1.0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("S", true, kNaN, /*stop=*/101.0);
    }
};

void test_default_stop_placement() {
    std::vector<Bar> bars = {flat_bar(100, 0)};
    DefaultStopProbe s; s.set_syminfo_mintick(0.01); s.run(bars.data(), 1);
    CHECK(s.pending_order_count() == 1);
    const PendingOrder& o = s.pending_order_at(0);
    // Derived from rule 18; the old value had no TradingView reading
    CHECK(o.type == OrderType::ENTRY && near(o.qty, 99.0) && o.qty_type == -1);
    // Derived from rule 18; the old value had no TradingView reading
    CHECK(std::isnan(o.default_stop_placement_qty));
    double qty = 0; int close_only = -1, partition = -1;
    CHECK(s.probe_fill_qty(0, 101.0, &qty, &close_only, &partition) == 0);
    CHECK(near(qty, 99.0) && partition == kFrozenPlacement && close_only == 0);
    // Derived from rule 18; the old value had no TradingView reading
    CHECK(qty == o.qty && std::isnan(o.frozen_default_qty));
    // A gap-through open above the level dispatches the same placement qty.
    CHECK(s.probe_fill_qty(0, 105.0, &qty, &close_only, &partition) == 0);
    CHECK(near(qty, 99.0) && partition == kFrozenPlacement);
    CHECK(s.probe_fill_qty(0, 0.0, &qty, &close_only, &partition) == 0);
    // Derived from the rule; the old value had no TradingView reading.
    // A zero quote cannot resize the working stop.
    CHECK(near(qty, 99.0) && partition == kFrozenPlacement && close_only == 0);
    CHECK(s.pending_order_level_resolved(0) == 1);
    double stop = 0, limit = 0, trail = 0;
    CHECK(s.pending_order_effective_levels(0, &stop, &limit, &trail) == 0);
    // An entry's own priced legs are reported verbatim.
    CHECK(near(stop, 101.0) && std::isnan(limit) && std::isnan(trail));
}

// ---------------------------------------------------------------------------
// Derived, not measured: the percentage market entry fixes 100 units at the close; the fixed default supplies three.
class PercentMarketProbe final : public pineforge::source::PineStrategyHost {
public:
    PercentMarketProbe() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        qty_step_ = 1.0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("M", true);
    }
};
class FixedMarketProbe final : public pineforge::source::PineStrategyHost {
public:
    FixedMarketProbe() { default_qty_type_ = QtyType::FIXED; default_qty_value_ = 3.0; }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("M", true);
    }
};
// strategy.order from flat with an explicit size of 3.5 on a lot step of 1:
// rounding down gives 3, while the size taken as sent (3.5), rounding to
// the nearest step (4) and the default size (1) all give other values.
class RawOrderProbe final : public pineforge::source::PineStrategyHost {
public:
    RawOrderProbe() { qty_step_ = 1.0; }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_order("R", true, 3.5);
    }
};

void test_default_market_partitions() {
    std::vector<Bar> bars = {flat_bar(100, 0)};
    {
        PercentMarketProbe s; s.set_syminfo_mintick(0.01); s.run(bars.data(), 1);
        CHECK(s.pending_order_count() == 1);
        const PendingOrder& o = s.pending_order_at(0);
        // Derived from rule 18; the old value had no TradingView reading
        CHECK(o.type == OrderType::MARKET && near(o.qty, 100.0) && o.qty_type == -1);
        // Derived from rule 18; the old value had no TradingView reading
        CHECK(std::isnan(o.frozen_default_qty));
        double qty = 0; int close_only = -1, partition = -1;
        CHECK(s.probe_fill_qty(0, 100.0, &qty, &close_only, &partition) == 0);
        CHECK(near(qty, 100.0) && partition == kFrozenPlacement && close_only == 0);
        // Derived, not measured: a different quote cannot change a frozen quantity.
        CHECK(s.probe_fill_qty(0, 50.0, &qty, &close_only, &partition) == 0);
        CHECK(near(qty, 100.0) && partition == kFrozenPlacement);
    }
    {
        FixedMarketProbe s; s.set_syminfo_mintick(0.01); s.run(bars.data(), 1);
        CHECK(s.pending_order_count() == 1);
        // Derived from rule 18; the old value had no TradingView reading
        const PendingOrder& o = s.pending_order_at(0);
        CHECK(near(o.qty, 3.0) && std::isnan(o.frozen_default_qty));
        double qty = 0; int close_only = -1, partition = -1;
        CHECK(s.probe_fill_qty(0, 100.0, &qty, &close_only, &partition) == 0);
        // Derived from the rule; the old value had no TradingView reading.
        CHECK(near(qty, 3.0) && partition == kFrozenPlacement && close_only == 0);
    }
    {
        RawOrderProbe s; s.set_syminfo_mintick(0.01); s.run(bars.data(), 1);
        CHECK(s.pending_order_count() == 1);
        CHECK(s.pending_order_at(0).type == OrderType::RAW_ORDER);
        double qty = 0; int close_only = -1, partition = -1;
        CHECK(s.probe_fill_qty(0, 100.0, &qty, &close_only, &partition) == 0);
        // Recorded on TradingView 2026-12-11: an explicit size is rounded down
        // to the lot step, for strategy.order from flat too, so 3.5 fills 3.
        // The waiting order shows the size that will fill.
        CHECK(near(qty, 3.0) && partition == kExplicit && close_only == 0);
    }
}

// ---------------------------------------------------------------------------
// Derived, not measured: a sell stop placed from flat closes a later long of the same size and opens nothing. Its mirror, a buy stop against a short, was measured on TradingView (2026-12-12).
class PriorCycleProbe final : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("S", false, kNaN, /*stop=*/95.0, 1.0);
        if (bar_index_ == 1) strategy_entry("L", true, kNaN, kNaN, 1.0);
    }
};

// The public POD uses ENTRY for both market and priced strategy.entry orders.
int find_projected_order(const source::PineStrategyHost& host, const std::string& id,
                         OrderType type, pf_pending_order_v1_t& row) {
    for (int i = 0; i < host.pending_order_count(); ++i) {
        if (host.observe_pending_copy_v1(i, &row) == 0 && id == row.id
            && row.type == static_cast<int>(type)) return i;
    }
    return -1;
}

void test_prior_cycle_close_only() {
    std::vector<Bar> bars = {flat_bar(100, 0), flat_bar(100, 60'000), flat_bar(100, 120'000)};
    PriorCycleProbe s; s.set_syminfo_mintick(0.01); s.run(bars.data(), 3);
    CHECK(s.position_cycle_seq() >= 1);
    CHECK(near(s.position_avg_price(), 100.0));
    pf_pending_order_v1_t stop{};
    const int idx = find_projected_order(s, "S", OrderType::ENTRY, stop);
    CHECK(idx >= 0);
    if (idx >= 0) {
        const PendingOrder& o = s.pending_order_at(idx);
        CHECK(o.created_position_side == PositionSide::FLAT);
        CHECK(stop.reverses_same_bar_market_from_flat == 0);
        double qty = 0; int close_only = -1, partition = -1;
        CHECK(s.probe_fill_qty(idx, 95.0, &qty, &close_only, &partition) == 0);
        // Derived from the rule; the old value had no TradingView reading.
        // The later long takes the entire sell, leaving no opening units.
        CHECK(near(qty, 0.0) && partition == kExplicit && close_only == 1);
    }
    // Same book, no opposite live position: not close-only.
    PriorCycleProbe f; f.set_syminfo_mintick(0.01); f.run(bars.data(), 1);
    CHECK(f.pending_order_count() == 1);
    double qty = 0; int close_only = -1, partition = -1;
    CHECK(f.probe_fill_qty(0, 95.0, &qty, &close_only, &partition) == 0);
    CHECK(near(qty, 1.0) && partition == kExplicit && close_only == 0);
}

// ---------------------------------------------------------------------------
// Derived, not measured: a short's trailing level is the entry price minus the activation distance in ticks.
class TrailProbe final : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("S", false, kNaN, kNaN, 1.0);
            strategy_exit("t", "S", kNaN, kNaN, /*trail_points=*/50.0,
                          /*trail_offset=*/10.0, kNaN, 100.0, "", kNaN, "",
                          /*profit_ticks=*/300.0, /*loss_ticks=*/200.0);
        }
    }
};

void test_trail_activation_short() {
    std::vector<Bar> bars = {flat_bar(100, 0), flat_bar(100, 60'000)};
    TrailProbe s; s.set_syminfo_mintick(0.01); s.run(bars.data(), 2);
    // Derived from rule 11 (machine play); no TradingView reading
    CHECK(s.pending_order_count() == 2);
    CHECK(s.pending_order_level_resolved(0) == 1);
    double stop = 0, limit = 0, trail = 0;
    CHECK(s.pending_order_effective_levels(0, &stop, &limit, &trail) == 0);
    // Short: dir = -1 -> limit = 100 - 3 = 97, stop = 100 + 2 = 102,
    // trail activation = 100 - 50 * 0.01 = 99.5.
    // Derived from rule 11 (machine play); no TradingView reading
    double other_stop = kNaN, other_limit = kNaN, other_trail = kNaN;
    CHECK(s.pending_order_effective_levels(1, &other_stop, &other_limit, &other_trail) == 0);
    CHECK((near(limit, 97.0) && std::isnan(stop) && std::isnan(trail)
           && near(other_stop, 102.0) && std::isnan(other_limit) && near(other_trail, 99.5))
          || (near(other_limit, 97.0) && std::isnan(other_stop) && std::isnan(other_trail)
              && near(stop, 102.0) && std::isnan(limit) && near(trail, 99.5)));
    CHECK(near(s.trail_best_price(), 100.0));   // short: min(fill, bar.low)
}
// ---------------------------------------------------------------------------
// Derived, not measured: earlier market calls on the bar determine how many opposite units the next entry includes.
class SbmtProbe final : public pineforge::source::PineStrategyHost {
public:
    enum class Shape { Reversal, ReversalAfterClose, KeptOverCap, FlatPair };
    SbmtProbe(Shape shape, double default_qty) : shape_(shape) {
        initial_capital_ = 1'000'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = default_qty;
    }
    void on_source_bar(const Bar&) override {
        switch (shape_) {
            case Shape::Reversal:
                if (bar_index_ == 0) strategy_entry("Long", true);
                if (bar_index_ == 2) strategy_entry("Short", false);
                break;
            case Shape::ReversalAfterClose:
                if (bar_index_ == 0) strategy_entry("Long", true);
                if (bar_index_ == 2) { strategy_close("Long"); strategy_entry("Short", false); }
                break;
            case Shape::KeptOverCap:
                if (bar_index_ == 0) strategy_entry("Long", true);
                if (bar_index_ == 2) { strategy_entry("Short", false); strategy_entry("Long", true); }
                break;
            case Shape::FlatPair:
                if (bar_index_ == 0) { strategy_entry("Long", true); strategy_entry("Short", false); }
                break;
        }
    }
private:
    Shape shape_;
};

int find_market(const pineforge::source::PineStrategyHost& e, const std::string& id, bool is_long) {
    for (int i = 0; i < e.pending_order_count(); ++i) {
        const PendingOrder& o = e.pending_order_at(i);
        if (o.id == id && o.is_long == is_long && o.type == OrderType::MARKET) return i;
    }
    return -1;
}

void test_sbmt_kernels() {
    const std::vector<Bar> bars = {flat_bar(100, 0), flat_bar(100, 60'000), flat_bar(100, 120'000)};
    double qty = 0; int close_only = -1, partition = -1;
    {   // Long 1 live; Short own 1 + held 1 = tx 2 -> remainder 2 - min(2, 1) = 1.
        SbmtProbe s(SbmtProbe::Shape::Reversal, 1.0); s.set_syminfo_mintick(0.01);
        s.run(bars.data(), 3);
        CHECK(s.position_cycle_seq() >= 1);
        const int i = find_market(s, "Short", false);
        CHECK(i >= 0);
        if (i >= 0) {
            const PendingOrder& o = s.pending_order_at(i);
            // Derived from rule 4; the old value had no TradingView reading
            CHECK(o.pine_frozen_market_instruction.active()
                  && near(o.pine_frozen_market_instruction.transaction()->transaction_units, 2.0)
                  && std::isnan(o.pine_frozen_market_instruction.transaction()->own_units));
            CHECK(s.probe_fill_qty(i, 100.0, &qty, &close_only, &partition) == 0);
            CHECK(near(qty, 1.0) && partition == kFrozenPlacement && close_only == 0);
        }
    }
    {   // Long 2 live; close(Long) releases 2 -> held 0 -> tx = own 2; against
        // the still-live 2 the reversal kernel closes 2 and opens nothing.
        SbmtProbe s(SbmtProbe::Shape::ReversalAfterClose, 2.0); s.set_syminfo_mintick(0.01);
        s.run(bars.data(), 3);
        const int i = find_market(s, "Short", false);
        CHECK(i >= 0);
        if (i >= 0) {
            const PendingOrder& o = s.pending_order_at(i);
            CHECK(o.pine_frozen_market_instruction.active() && near(o.pine_frozen_market_instruction.transaction()->transaction_units, 2.0));
            CHECK(s.probe_fill_qty(i, 100.0, &qty, &close_only, &partition) == 0);
            CHECK(near(qty, 0.0) && partition == kFrozenPlacement && close_only == 1);
        }
    }
    {
        // Derived, not measured: the next buy includes its own unit and the pending sell's opening unit.
        SbmtProbe s(SbmtProbe::Shape::KeptOverCap, 1.0); s.set_syminfo_mintick(0.01);
        s.run(bars.data(), 3);
        const int i = find_market(s, "Long", true);
        CHECK(i >= 0);
        if (i >= 0) {
            const PendingOrder& o = s.pending_order_at(i);
            // Derived from the cap rule, not measured: the buy meets the turned
            // position and has room, so it isn't marked as over the cap.
            CHECK(o.pine_frozen_market_instruction.active() && o.pine_frozen_market_instruction.transaction());
            CHECK(!placement_at_entry_capacity(o));
            CHECK(o.pine_frozen_market_instruction.transaction() && near(o.pine_frozen_market_instruction.transaction()->transaction_units, 2.0));
            CHECK(s.probe_fill_qty(i, 100.0, &qty, &close_only, &partition) == 0);
            CHECK(near(qty, 2.0) && partition == kFrozenPlacement && close_only == 0);
        }
        // The Short: own 1 + held opposite 1 = tx 2 against live 1 -> remainder 1.
        const int j = find_market(s, "Short", false);
        CHECK(j >= 0);
        if (j >= 0) {
            CHECK(near(s.pending_order_at(j).pine_frozen_market_instruction.transaction()->transaction_units, 2.0));
            CHECK(s.probe_fill_qty(j, 100.0, &qty, &close_only, &partition) == 0);
            CHECK(near(qty, 1.0) && partition == kFrozenPlacement && close_only == 0);
        }
    }
    {   // Both calls fix their size. The second includes the first one's unit.
        SbmtProbe s(SbmtProbe::Shape::FlatPair, 1.0); s.set_syminfo_mintick(0.01);
        s.run(bars.data(), 1);
        CHECK(s.position_cycle_seq() == 0);
        const int i = find_market(s, "Long", true);
        const int j = find_market(s, "Short", false);
        CHECK(i >= 0 && j >= 0);
        if (i >= 0 && j >= 0) {
            CHECK(near(s.pending_order_at(i).pine_frozen_market_instruction.transaction()->transaction_units, 1.0));
            CHECK(near(s.pending_order_at(j).pine_frozen_market_instruction.transaction()->transaction_units, 2.0));
            CHECK(s.probe_fill_qty(i, 100.0, &qty, &close_only, &partition) == 0);
            // Derived from the rule; the old value had no TradingView reading.
            CHECK(near(qty, 1.0) && partition == kFrozenPlacement && close_only == 0);
            CHECK(s.probe_fill_qty(j, 100.0, &qty, &close_only, &partition) == 0);
            CHECK(near(qty, 2.0) && partition == kFrozenPlacement && close_only == 0);
        }
    }
}

// ---------------------------------------------------------------------------
// Derived, not measured: the final sell closes both long lots and opens only the excess short.

// ---------------------------------------------------------------------------
// Derived, not measured: the two resting orders have different levels even when queried at the same price.
class SlipProbe final : public pineforge::source::PineStrategyHost {
public:
    SlipProbe() {
        initial_capital_ = 10000.0;
        default_qty_type_ = QtyType::CASH;
        default_qty_value_ = 1000.0;
        slippage_ = 2;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("S", true, kNaN, /*stop=*/101.0);
            strategy_entry("L", true, /*limit=*/99.0);
        }
    }
};

void test_limit_route_slippage() {
    const std::vector<Bar> bars = {flat_bar(100, 0)};
    SlipProbe s; s.set_syminfo_mintick(0.01); s.run(bars.data(), 1);
    CHECK(s.pending_order_count() == 2);
    int is = -1, il = -1;
    for (int i = 0; i < s.pending_order_count(); ++i) {
        if (s.pending_order_at(i).id == "S") is = i;
        if (s.pending_order_at(i).id == "L") il = i;
    }
    CHECK(is >= 0 && il >= 0);
    if (is < 0 || il < 0) return;
    double qs = 0, ql = 0; int close_only = -1, ps = -1, pl = -1;
    CHECK(s.probe_fill_qty(is, 100.0, &qs, &close_only, &ps) == 0);
    CHECK(s.probe_fill_qty(il, 100.0, &ql, &close_only, &pl) == 0);
    // Derived, not measured: the pending query below the stop keeps the slipped size.
    CHECK(ps == kFrozenPlacement);
    // Derived from rule 18 (machine play); no TradingView reading
    CHECK(near(qs, 9.8990, 1e-9));
    // Derived, not measured: a quote above a resting buy limit leaves its cash quantity fixed at the limit.
    CHECK(pl == kFrozenPlacement);
    // Derived from rule 18 (machine play); no TradingView reading
    CHECK(near(ql, 10.1010, 1e-9));
    CHECK(qs < ql);
}
}  // namespace

int main() {
    test_explicit_bracket();
    test_default_stop_placement();
    test_default_market_partitions();
    test_prior_cycle_close_only();
    test_trail_activation_short();
    test_sbmt_kernels();
    test_limit_route_slippage();
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef OrderType
#undef PendingOrder
#undef PineStrategyHost
