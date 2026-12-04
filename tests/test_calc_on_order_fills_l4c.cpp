#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"
/*
 * Calc-on-order-fills historical broker scheduling.
 *
 * These fixtures intentionally exercise the semantic seams that a broad
 * "run on_bar again after process_pending_orders" loop misses:
 *   - one broker fill per recalc, with a monotonic O -> near -> far -> C path;
 *   - the four historical fill-event budget (including exits, not just opens);
 *   - orders born in a recalc can only inspect the current/remaining path;
 *   - process_orders_on_close fills recalc at C without replaying the wick;
 *   - historical recalc executions expose barstate.isnew/isconfirmed together;
 *   - script state rolls back to the committed checkpoint, broker state does not;
 *   - the flag-off path and an explicit false override retain legacy behaviour.
 */

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/series.hpp>

using namespace pineforge;
using pineforge::source::PendingOrder;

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

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

bool near(double a, double b, double eps = 1e-9) {
    return std::fabs(a - b) <= eps;
}

std::vector<Bar> standard_feed() {
    return {
        {100.0, 101.0,  99.0, 100.0, 1000.0,   900'000},
        {100.0, 110.0,  90.0, 105.0, 1000.0, 1'800'000},
        {105.0, 106.0, 104.0, 105.0, 1000.0, 2'700'000},
    };
}

class CoofBase : public pineforge::source::PineStrategyHost {
public:
    explicit CoofBase(bool enabled = true) {
        calc_on_order_fills_ = enabled;
        initial_capital_ = 100'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        pyramiding_ = 10;
        slippage_ = 0;
        commission_value_ = 0.0;
    }

    double signed_size() const { return signed_position_size(); }
    int open_lot_count() const { return static_cast<int>(pyramid_entries_.size()); }
    std::vector<double> open_lot_prices() const {
        std::vector<double> out;
        for (const auto& lot : pyramid_entries_) out.push_back(lot.price);
        return out;
    }
    std::vector<std::string> open_lot_ids() const {
        std::vector<std::string> out;
        for (const auto& lot : pyramid_entries_) out.push_back(lot.entry_id);
        return out;
    }
    bool coof_enabled() const { return calc_on_order_fills_; }
};

// Q1 TV pin: a carried market entry fills at O, its post-fill strategy.close
// fills on that same historical bar at the same price.
class MarketCloseProbe final : public CoofBase {
public:
    using CoofBase::CoofBase;

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && trades_.empty()) {
            strategy_entry("L", true);
        } else if (position_side_ == PositionSide::LONG) {
            strategy_close("L", "", kNaN, kNaN, false, 8'009);
        }
    }
};

void test_market_close_fills_same_bar_at_entry_price() {
    std::printf("test_market_close_fills_same_bar_at_entry_price\n");
    MarketCloseProbe p;
    auto bars = standard_feed();
    p.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(p.last_error().empty());
    CHECK(p.trade_count() == 1);
    if (p.trade_count() == 1) {
        const Trade& t = p.get_trade(0);
        CHECK(t.entry_bar_index == 1);
        CHECK(t.exit_bar_index == 1);
        CHECK(near(t.entry_price, 100.0));
        CHECK(near(t.exit_price, 100.0));
    }
}

// Q3 TV pin: the bracket does not exist until the entry-fill recalc. Its stop
// must become live for the REMAINING path and fill at its level, not at the
// later endpoint and not on the following bar.
class BracketProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && trades_.empty()) {
            strategy_entry("L", true);
        }
        if (position_side_ == PositionSide::LONG) {
            strategy_exit("X", "L", kNaN, 99.0);
        }
    }
};

void test_recalc_bracket_uses_remaining_path() {
    std::printf("test_recalc_bracket_uses_remaining_path\n");
    BracketProbe p;
    auto bars = standard_feed();
    p.run(bars.data(), 2);

    CHECK(p.last_error().empty());
    CHECK(p.trade_count() == 1);
    if (p.trade_count() == 1) {
        const Trade& t = p.get_trade(0);
        CHECK(t.entry_bar_index == 1);
        CHECK(t.exit_bar_index == 1);
        CHECK(near(t.entry_price, 100.0));
        CHECK(near(t.exit_price, 99.0));
    }

    // The same contract on real lower-TF magnifier data: endpoint count and
    // termination come from the supplied lower bars (4 OHLC ticks each), and
    // the recalc-created stop sees only endpoints after the entry fill.
    BracketProbe magnified;
    Bar lower[] = {
        {100.0, 101.0,  99.0, 100.0, 500.0,  60'000},
        {100.0, 101.0,  99.0, 100.0, 500.0, 120'000},
        {100.0, 102.0,  98.0, 101.0, 500.0, 180'000},
        {101.0, 103.0, 100.0, 102.0, 500.0, 240'000},
    };
    magnified.run(lower, 4, "1", "2", /*bar_magnifier=*/true,
                  /*magnifier_samples=*/4,
                  MagnifierDistribution::ENDPOINTS);
    CHECK(magnified.last_error().empty());
    CHECK(magnified.trade_count() == 1);
    if (magnified.trade_count() == 1) {
        const Trade& t = magnified.get_trade(0);
        CHECK(t.entry_bar_index == 1);
        CHECK(t.exit_bar_index == 1);
        CHECK(near(t.entry_price, 100.0));
        CHECK(near(t.exit_price, 99.0));
    }
}

// Q2 TV pin: a historical non-magnified bar supplies four broker fill events.
// A carried market order and the first recalc order both execute at O; later
// recalc orders advance monotonically to the near and far endpoints. For this
// tie-distance bar the standard path is O -> L -> H -> C, so use a high-near
// bar below to pin the exported O,O,H,L sequence exactly.
class RefillProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ <= 1 && position_qty_ < 6.0) {
            strategy_entry("L" + std::to_string(position_entry_count_), true);
        }
    }
};

void test_historical_refill_is_exact_o_o_near_far_and_capped_at_four() {
    std::printf("test_historical_refill_is_exact_o_o_near_far_and_capped_at_four\n");
    RefillProbe p;
    // |H-O|=1 < |O-L|=10 => O -> H -> L -> C.
    Bar bars[] = {
        {100.0, 101.0,  99.0, 100.0, 1000.0,   900'000},
        {100.0, 101.0,  90.0,  95.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    CHECK(p.open_lot_count() == 4);
    const std::vector<double> px = p.open_lot_prices();
    CHECK(px.size() == 4);
    if (px.size() == 4) {
        CHECK(near(px[0], 100.0));
        CHECK(near(px[1], 100.0));
        CHECK(near(px[2], 101.0));
        CHECK(near(px[3],  90.0));
    }

    // Real lower-TF magnifier data supplies 60 endpoint ticks for the second
    // script bar (15 lower bars x O/H/L/C), so the six-unit strategy cap—not a
    // hard-coded four/16-iteration loop—must become the binding limit.
    RefillProbe magnified;
    std::vector<Bar> lower;
    lower.reserve(30);
    for (int i = 0; i < 30; ++i) {
        const double o = (i < 15) ? 100.0 : 100.0 + (i - 15) * 0.1;
        lower.push_back({o, o + 1.0, o - 1.0, o + 0.25,
                         500.0, static_cast<int64_t>(i) * 60'000});
    }
    magnified.run(lower.data(), static_cast<int>(lower.size()),
                  "1", "15", /*bar_magnifier=*/true,
                  /*magnifier_samples=*/4,
                  MagnifierDistribution::ENDPOINTS);
    CHECK(magnified.last_error().empty());
    CHECK(magnified.open_lot_count() == 6);
}

// Only the historical bar's O has the documented same-point two-fill
// exception. When a resting priced entry lands exactly on H/L, ab9714be
// consumed that endpoint before its fill recalc ran, so a recalc-born market
// add waited for the NEXT waypoint/tick even when the fill price equalled the
// endpoint. On the chart path TradingView fills it AT that endpoint (lab tv
// pa3-f4-stop-w1-mkt-*: a stop entry exactly on a bar's first extreme, then the
// market add, both at the extreme; R5 lane PAR-ORDERS-3); the magnifier's
// sub-bar tick keeps the NEXT-tick rule (the row below).
class EndpointMarketAddProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("Stop", true, kNaN, 105.0);
        } else if (bar_index_ == 1 && coof_fill_recalc_active_
                   && position_entry_count_ == 1) {
            strategy_entry("Add", true);
        }
    }
};

void test_non_open_endpoint_fill_consumes_point_before_market_add() {
    std::printf(
        "test_non_open_endpoint_fill_consumes_point_before_market_add\n");
    EndpointMarketAddProbe p;
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0, 900'000},
        {100.0, 105.0, 90.0, 100.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    const std::vector<double> px = p.open_lot_prices();
    CHECK(px.size() == 2);
    if (px.size() == 2) {
        CHECK(near(px[0], 105.0));
        // expectation corrected (R5 lane PAR-ORDERS-3): the add's lot 90 (the
        // bar's second extreme, the next waypoint) -> 105 (the first extreme
        // the stop entry's fill ended the leg on), as TradingView books the
        // add of pa3-f4-stop-w1-mkt-long / -short.
        CHECK(near(px[1], 105.0));
    }
}

void test_magnifier_endpoint_fill_consumes_tick_before_market_add() {
    std::printf(
        "test_magnifier_endpoint_fill_consumes_tick_before_market_add\n");
    EndpointMarketAddProbe p;
    Bar lower[] = {
        {100.0, 101.0,  99.0, 100.0, 500.0,       0},
        {100.0, 101.0,  99.0, 100.0, 500.0,  60'000},
        {100.0, 105.0,  90.0, 100.0, 500.0, 120'000},
        {100.0, 101.0,  99.0, 100.0, 500.0, 180'000},
    };
    p.run(lower, 4, "1", "2", /*bar_magnifier=*/true,
          /*magnifier_samples=*/4, MagnifierDistribution::ENDPOINTS);

    CHECK(p.last_error().empty());
    const std::vector<double> px = p.open_lot_prices();
    CHECK(px.size() == 2);
    if (px.size() == 2) {
        CHECK(near(px[0], 105.0));
        CHECK(near(px[1], 90.0));
    }
}

// Real lower-timeframe bars are distinct broker epochs.  A gap from one
// sub-bar's close to the next sub-bar's open is not a traversed price segment:
// a resting limit crossed by that gap fills at the new open, never at an
// interpolated price inside the gap.  The non-COOF magnifier path already
// preserves this boundary; this fixture pins the COOF scheduler to the same
// contract.
class MagnifierGapBoundaryProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && pending_orders_.empty() && trades_.empty()) {
            strategy_entry("GapLimit", true, 95.0, kNaN, 1.0);
        }
    }
};

void test_real_magnifier_gap_fills_limit_at_fresh_subbar_open() {
    std::printf(
        "test_real_magnifier_gap_fills_limit_at_fresh_subbar_open\n");
    MagnifierGapBoundaryProbe p;
    Bar lower[] = {
        // Script bar 0: place the carried 95 limit at the completed close.
        {100.0, 101.0, 99.0, 100.0, 1000.0,       0},
        {100.0, 101.0, 99.0, 100.0, 1000.0,  60'000},
        // Script bar 1: first sub-bar stays above 95; the second gaps to 90.
        {100.0, 101.0, 99.0, 100.0, 1000.0, 120'000},
        { 90.0,  92.0, 88.0,  91.0, 1000.0, 180'000},
    };
    p.run(lower, 4, "1", "2", /*bar_magnifier=*/true,
          /*magnifier_samples=*/4, MagnifierDistribution::ENDPOINTS);

    CHECK(p.last_error().empty());
    CHECK(near(p.signed_size(), 1.0));
    CHECK(p.open_lot_count() == 1);
    if (p.open_lot_count() == 1) {
        CHECK(near(p.open_lot_prices().front(), 90.0));
    }
}

class MagnifierGapStopBoundaryProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && pending_orders_.empty() && trades_.empty()) {
            strategy_entry("GapStop", true, kNaN, 105.0, 1.0);
        }
    }
};

void test_real_magnifier_gap_fills_stop_at_fresh_subbar_open() {
    std::printf(
        "test_real_magnifier_gap_fills_stop_at_fresh_subbar_open\n");
    MagnifierGapStopBoundaryProbe p;
    Bar lower[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,       0},
        {100.0, 101.0, 99.0, 100.0, 1000.0,  60'000},
        {100.0, 104.0, 99.0, 100.0, 1000.0, 120'000},
        {110.0, 112.0,108.0, 111.0, 1000.0, 180'000},
    };
    p.run(lower, 4, "1", "2", /*bar_magnifier=*/true,
          /*magnifier_samples=*/4, MagnifierDistribution::ENDPOINTS);

    CHECK(p.last_error().empty());
    CHECK(near(p.signed_size(), 1.0));
    CHECK(p.open_lot_count() == 1);
    if (p.open_lot_count() == 1) {
        CHECK(near(p.open_lot_prices().front(), 110.0));
    }
}

// Mutation killer for termination counters that count only entries (or only
// newly-created trade rows). Entry and market-close fills must each consume an
// event. Four events produce exactly two round trips: O/O then H/L.
class AlternatingFillKindsProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && trades_.empty()
            && position_side_ == PositionSide::FLAT) {
            strategy_entry("L0", true);
            return;
        }
        if (bar_index_ != 1) return;
        if (position_side_ == PositionSide::LONG) {
            strategy_close(pyramid_entries_.front().entry_id);
        } else if (trades_.size() < 2) {
            strategy_entry("L" + std::to_string(trades_.size() + 1), true);
        }
    }
};

void test_exit_fills_consume_historical_event_budget() {
    std::printf("test_exit_fills_consume_historical_event_budget\n");
    AlternatingFillKindsProbe p;
    Bar bars[] = {
        {100.0, 101.0,  99.0, 100.0, 1000.0,   900'000},
        {100.0, 101.0,  90.0,  95.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    CHECK(p.trade_count() == 2);
    if (p.trade_count() == 2) {
        CHECK(near(p.get_trade(0).entry_price, 100.0));
        CHECK(near(p.get_trade(0).exit_price, 100.0));
        CHECK(near(p.get_trade(1).entry_price, 101.0));
        CHECK(near(p.get_trade(1).exit_price, 90.0));
    }
    CHECK(near(p.signed_size(), 0.0));
}

// A source-order scan is not a chronological scheduler. Both resting buy
// stops are touched on the same rising segment, but the farther stop was
// created first. TV fills Near@105 before Far@108; after the first fill the
// cursor must continue from 105 so the farther trigger remains reachable.
class RestingPricedChronologyProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("Far", true, kNaN, 108.0);
            strategy_entry("Near", true, kNaN, 105.0);
        }
    }
};

void test_same_segment_priced_orders_fill_nearest_first() {
    std::printf("test_same_segment_priced_orders_fill_nearest_first\n");
    RestingPricedChronologyProbe p;
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 110.0, 99.0, 100.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    const auto ids = p.open_lot_ids();
    const auto px = p.open_lot_prices();
    CHECK(ids.size() == 2);
    CHECK(px.size() == 2);
    if (ids.size() == 2 && px.size() == 2) {
        CHECK(ids[0] == "Near");
        CHECK(ids[1] == "Far");
        CHECK(near(px[0], 105.0));
        CHECK(near(px[1], 108.0));
    }
}

// Stop-limit activation is broker state, not a property that can be
// reconstructed from each shortened scheduler segment. A activates on O->H;
// B fills first on H->L; resuming from B@100 must retain A's activation so its
// limit can fill later at 95.
class StopLimitActivationProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("A", true, 95.0, 105.0);
            strategy_entry("B", true, 100.0, kNaN);
        }
    }
};

void test_stop_limit_activation_survives_segment_split() {
    std::printf("test_stop_limit_activation_survives_segment_split\n");
    StopLimitActivationProbe p;
    Bar bars[] = {
        {102.0, 103.0, 101.0, 102.0, 1000.0,   900'000},
        {102.0, 110.0,  90.0, 100.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    const auto ids = p.open_lot_ids();
    const auto px = p.open_lot_prices();
    CHECK(ids.size() == 2);
    CHECK(px.size() == 2);
    if (ids.size() == 2 && px.size() == 2) {
        CHECK(ids[0] == "B");
        CHECK(ids[1] == "A");
        CHECK(near(px[0], 100.0));
        CHECK(near(px[1], 95.0));
    }
}

// With the fixed 4-event budget removed the broker cursor traverses the
// WHOLE O->L->H->C path, so A's stop=108 IS genuinely reached on the L->H leg
// (the bar prints 110) and A activates; its limit=95 then fills on bar index 2
// when the low reaches 90. (The old budget stopped the cursor at 105 and A
// never armed — a truncation artifact, not TV behaviour.) A is a resting order,
// not a cascade order, so the cascade waypoint gate never applies to it.
class StopLimitSpeculationProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("M0", true);
            strategy_entry("M1", true);
            strategy_entry("A", true, 95.0, 108.0);
            strategy_entry("B103", true, kNaN, 103.0);
            strategy_entry("B105", true, kNaN, 105.0);
        }
    }
};

void test_stop_limit_activation_commits_only_through_consumed_cursor() {
    std::printf("test_stop_limit_activation_commits_only_through_consumed_cursor\n");
    StopLimitSpeculationProbe p;
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 110.0, 85.0, 100.0, 1000.0, 1'800'000},
        {100.0, 104.0, 90.0,  95.0, 1000.0, 2'700'000},
    };
    p.run(bars, 3);

    CHECK(p.last_error().empty());
    const auto ids = p.open_lot_ids();
    const auto lpx = p.open_lot_prices();
    CHECK(ids.size() == 5);
    if (ids.size() == 5) {
        CHECK(ids[0] == "M0");
        CHECK(ids[1] == "M1");
        CHECK(ids[2] == "B103");
        CHECK(ids[3] == "B105");
        CHECK(ids[4] == "A");        // A's stop=108 is truly reached; it
        CHECK(near(lpx[4], 95.0));   // arms and its limit fills at 95 on bar 2.
    }
}

// The legacy one-priced-entry-per-bar throttle predates COOF. A priced entry
// born in a fill recalc belongs to the new broker epoch and may itself fill,
// recalc, and place another priced entry on the remaining same-bar segment.
// L1 is placed by the bar-OPEN recalc (standard: exact fill at 105);
// L2 is placed by the MID-BAR recalc that L1's fill triggered, so it is a
// cascade order and GAP-fills at the next extreme waypoint (W2=110), not at its
// interpolated 108 level on the L->H segment.
class RecalcPricedEntryCascadeProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("L0", true);
        } else if (bar_index_ == 1 && position_entry_count_ == 1) {
            strategy_entry("L1", true, kNaN, 105.0);
        } else if (bar_index_ == 1 && position_entry_count_ == 2) {
            strategy_entry("L2", true, kNaN, 108.0);
        }
    }
};

void test_fill_recalc_priced_entries_bypass_legacy_bar_throttle() {
    std::printf("test_fill_recalc_priced_entries_bypass_legacy_bar_throttle\n");
    RecalcPricedEntryCascadeProbe p;
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 110.0, 90.0, 100.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    const auto ids = p.open_lot_ids();
    const auto px = p.open_lot_prices();
    CHECK(ids.size() == 3);
    CHECK(px.size() == 3);
    if (ids.size() == 3 && px.size() == 3) {
        CHECK(ids[0] == "L0");
        CHECK(ids[1] == "L1");
        CHECK(ids[2] == "L2");
        CHECK(near(px[0], 100.0));
        CHECK(near(px[1], 105.0));
        // Cascade L2 gap-fills at the extreme waypoint W2=110, not at
        // its interpolated 108 level inside the L->H segment.
        CHECK(near(px[2], 110.0));
    }
}

// Recalc origin is an event epoch, not a permanent exemption. A stop emitted
// by a prior bar's fill recalc and carried overnight must re-enter the legacy
// one-priced-entry-per-bar arbitration on the later bar.
class RecalcPricedCarryThrottleProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("L0", true);
        } else if (bar_index_ == 1 && coof_fill_recalc_active_
                   && position_entry_count_ == 1) {
            strategy_entry("Carry", true, kNaN, 108.0);
        } else if (bar_index_ == 1 && !coof_fill_recalc_active_
                   && position_entry_count_ == 1) {
            strategy_entry("First", true, kNaN, 105.0);
        }
    }
};

void test_recalc_priced_entry_exemption_expires_after_creation_bar() {
    std::printf("test_recalc_priced_entry_exemption_expires_after_creation_bar\n");
    RecalcPricedCarryThrottleProbe p;
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 106.0, 90.0, 100.0, 1000.0, 1'800'000},
        {100.0, 110.0, 85.0, 100.0, 1000.0, 2'700'000},
    };
    p.run(bars, 3);

    CHECK(p.last_error().empty());
    const auto ids = p.open_lot_ids();
    CHECK(ids.size() == 2);
    if (ids.size() == 2) {
        CHECK(ids[0] == "L0");
        CHECK(ids[1] == "First");
    }
}

// A full close's stale-order cancellation belongs to the position cycle it
// ended. Once New0 opens a fresh cycle, New1/New2 emitted by its recalcs must
// not be mistaken for adds attached to the old closed long merely because all
// events share one historical bar.
class CloseReopenCycleProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("Old", true);
            return;
        }
        if (bar_index_ == 1 && position_side_ == PositionSide::LONG
            && !coof_fill_recalc_active_) {
            strategy_close("Old");
            return;
        }
        if (bar_index_ != 2) return;
        if (position_side_ == PositionSide::FLAT) {
            strategy_entry("New0", true);
        } else if (position_entry_count_ < 3) {
            strategy_entry("New" + std::to_string(position_entry_count_), true);
        }
    }
};

void test_close_cleanup_does_not_leak_into_new_position_cycle() {
    std::printf("test_close_cleanup_does_not_leak_into_new_position_cycle\n");
    CloseReopenCycleProbe p;
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 101.0, 99.0, 100.0, 1000.0, 1'800'000},
        {100.0, 105.0, 90.0,  95.0, 1000.0, 2'700'000},
    };
    p.run(bars, 3);

    CHECK(p.last_error().empty());
    const auto ids = p.open_lot_ids();
    const auto px = p.open_lot_prices();
    CHECK(ids.size() == 3);
    CHECK(px.size() == 3);
    if (ids.size() == 3 && px.size() == 3) {
        CHECK(ids[0] == "New0");
        CHECK(ids[1] == "New1");
        CHECK(ids[2] == "New2");
        CHECK(near(px[0], 100.0));
        CHECK(near(px[1], 105.0));
        CHECK(near(px[2], 90.0));
    }
}

// A COOF-created bracket may contain one leg that is already marketable at the
// entry-fill cursor. A stop already through the open fill that recalculated
// executes at that fill: TradingView books a zero-length trade at the open
// (lab tv w4-f19c-{long,short}-plain-coof cells LA and SA; R5 lane
// W4-ENG-POOC-SAMEPASS), where ab9714be carried it to the next bar. A limit
// at or through the open print fills at that print on the entry bar, ahead of
// a correctly-sided sibling (lab tv tests/fixtures/coof_open_limit
// td-fp17-coof-open cells LA and LE; R5 lane TAIL-D), where the adapter
// carried it to the next bar.
class RecalcEntryBarBracketProbe final : public CoofBase {
public:
    enum class Shape {
        WRONG_STOP_ONLY,
        WRONG_LIMIT_ONLY,
        WRONG_STOP_VALID_LIMIT,
        VALID_STOP_WRONG_LIMIT,
    };

    explicit RecalcEntryBarBracketProbe(Shape shape) : shape_(shape) {}

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("L", true);
        } else if (bar_index_ == 1 && position_side_ == PositionSide::LONG
                   && coof_fill_recalc_active_) {
            switch (shape_) {
            case Shape::WRONG_STOP_ONLY:
                strategy_exit("X", "L", kNaN, 105.0);
                break;
            case Shape::WRONG_LIMIT_ONLY:
                strategy_exit("X", "L", 95.0, kNaN);
                break;
            case Shape::WRONG_STOP_VALID_LIMIT:
                strategy_exit("X", "L", 110.0, 105.0);
                break;
            case Shape::VALID_STOP_WRONG_LIMIT:
                strategy_exit("X", "L", 90.0, 95.0);
                break;
            }
        }
    }

private:
    Shape shape_;
};

void test_recalc_wrong_side_entry_bar_legs_fill_at_the_open() {
    std::printf("test_recalc_wrong_side_entry_bar_legs_fill_at_the_open\n");
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 105.0, 90.0,  95.0, 1000.0, 1'800'000},
        {104.0, 106.0, 103.0, 105.0, 1000.0, 2'700'000},
    };

    for (auto shape : {
             RecalcEntryBarBracketProbe::Shape::WRONG_STOP_ONLY,
             RecalcEntryBarBracketProbe::Shape::WRONG_LIMIT_ONLY,
         }) {
        RecalcEntryBarBracketProbe p(shape);
        p.run(bars, 3);
        CHECK(p.last_error().empty());
        CHECK(p.trade_count() == 1);
        if (p.trade_count() == 1) {
            const Trade& t = p.get_trade(0);
            // expectation corrected (R5 lane W4-ENG-POOC-SAMEPASS): the
            // through stop 104 on bar 2 -> 100 at the fill on bar 1, as
            // TradingView books w4-f19c cells LA and SA; and (R5 lane TAIL-D)
            // the through limit 104 on bar 2 -> 100 at the open print on bar
            // 1, as TradingView books td-fp17-coof-open cell LE.
            CHECK(near(t.entry_price, 100.0));
            CHECK(near(t.exit_price, 100.0));
            CHECK(t.entry_bar_index == 1);
            CHECK(t.exit_bar_index == 1);
        }
    }
}

void test_recalc_through_stop_fills_before_valid_limit_leg() {
    std::printf("test_recalc_through_stop_fills_before_valid_limit_leg\n");
    RecalcEntryBarBracketProbe p(
        RecalcEntryBarBracketProbe::Shape::WRONG_STOP_VALID_LIMIT);
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 112.0, 90.0, 100.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    CHECK(p.trade_count() == 1);
    if (p.trade_count() == 1) {
        const Trade& t = p.get_trade(0);
        CHECK(near(t.entry_price, 100.0));
        // expectation corrected (R5 lane W4-ENG-POOC-SAMEPASS): the valid
        // limit 110 -> the through stop at the fill, 100 (lab tv w4-f19c).
        CHECK(near(t.exit_price, 100.0));
        CHECK(t.entry_bar_index == 1);
        CHECK(t.exit_bar_index == 1);
    }
}

void test_recalc_through_limit_fills_before_valid_stop_leg() {
    std::printf("test_recalc_through_limit_fills_before_valid_stop_leg\n");
    RecalcEntryBarBracketProbe p(
        RecalcEntryBarBracketProbe::Shape::VALID_STOP_WRONG_LIMIT);
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 106.0, 90.0, 100.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    CHECK(p.trade_count() == 1);
    if (p.trade_count() == 1) {
        const Trade& t = p.get_trade(0);
        CHECK(near(t.entry_price, 100.0));
        // expectation corrected (R5 lane TAIL-D): the valid stop 95 -> the
        // through limit at the open print 100, as TradingView books
        // td-fp17-coof-open cell LA.
        CHECK(near(t.exit_price, 100.0));
        CHECK(t.entry_bar_index == 1);
        CHECK(t.exit_bar_index == 1);
    }
}

// A first fill that occurs inside an OHLC path segment is not a second broker
// tick at that price. A market entry created by its COOF recalc fills at the
// segment's next waypoint. This is distinct from the bar-open exception where
// a carried market fill and the first order it creates may both consume O.
//
// The second short deliberately inherits an already-marketable buy-limit. Its
// entry must be L=90, the limit must remain dormant for that entry bar, and the
// carried limit must exit at 95 on the next bar.
class InteriorExitReentryCarryProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("S0", false);
            return;
        }

        if (position_side_ == PositionSide::SHORT) {
            if (position_open_bar_ == 1) {
                strategy_exit("X0", "S0", 95.0, kNaN);
            } else if (position_open_bar_ == 2) {
                strategy_exit("X1", "S1", 95.0, kNaN);
            }
            return;
        }

        if (bar_index_ == 2 && coof_fill_recalc_active_) {
            strategy_entry("S1", false);
        }
    }
};

void test_interior_fill_recalc_market_entry_waits_for_next_waypoint() {
    std::printf("test_interior_fill_recalc_market_entry_waits_for_next_waypoint\n");
    InteriorExitReentryCarryProbe p;
    Bar bars[] = {
        {100.0, 101.0,  99.0, 100.0, 1000.0,   900'000},
        {100.0, 102.0,  98.0, 101.0, 1000.0, 1'800'000},
        {100.0, 105.0,  90.0,  92.0, 1000.0, 2'700'000},
        {100.0, 101.0,  90.0,  96.0, 1000.0, 3'600'000},
    };
    p.run(bars, 4);

    CHECK(p.last_error().empty());
    CHECK(p.trade_count() == 2);
    if (p.trade_count() == 2) {
        const Trade& first = p.get_trade(0);
        CHECK(near(first.entry_price, 100.0));
        CHECK(near(first.exit_price, 95.0));
        CHECK(first.entry_bar_index == 1);
        CHECK(first.exit_bar_index == 2);

        const Trade& carried = p.get_trade(1);
        CHECK(near(carried.entry_price, 90.0));
        CHECK(near(carried.exit_price, 95.0));
        CHECK(carried.entry_bar_index == 2);
        CHECK(carried.exit_bar_index == 3);
    }
}

// process_orders_on_close grants the same-tick close shortcut only at the
// bar's actual C execution. At an intrabar fill-recalc cursor, an ordinary
// close waits for the next waypoint; immediately=true remains selective and
// executes at the current cursor.
class PoocCursorTimingProbe final : public CoofBase {
public:
    explicit PoocCursorTimingProbe(bool immediate) : immediate_(immediate) {
        process_orders_on_close_ = true;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("A", true, kNaN, 100.0);
            return;
        }
        if (bar_index_ != 1) return;
        if (position_entry_count_ == 1) {
            strategy_entry("B", true);
        } else if (position_entry_count_ == 2) {
            strategy_close("", "", kNaN, kNaN, immediate_);
        }
    }

private:
    bool immediate_;
};

void test_pooc_same_tick_requires_close_cursor_or_immediately() {
    std::printf("test_pooc_same_tick_requires_close_cursor_or_immediately\n");
    Bar bars[] = {
        {90.0, 95.0, 85.0, 90.0, 1000.0,   900'000},
        {100.0, 105.0, 90.0, 95.0, 1000.0, 1'800'000},
    };

    PoocCursorTimingProbe ordinary(false);
    ordinary.run(bars, 2);
    CHECK(ordinary.last_error().empty());
    CHECK(ordinary.trade_count() == 2);
    if (ordinary.trade_count() == 2) {
        CHECK(near(ordinary.get_trade(0).exit_price, 105.0));
        CHECK(near(ordinary.get_trade(1).exit_price, 105.0));
    }

    PoocCursorTimingProbe immediate(true);
    immediate.run(bars, 2);
    CHECK(immediate.last_error().empty());
    CHECK(immediate.trade_count() == 2);
    if (immediate.trade_count() == 2) {
        CHECK(near(immediate.get_trade(0).exit_price, 100.0));
        CHECK(near(immediate.get_trade(1).exit_price, 100.0));
    }
}

// Six-argument codegen path at an intrabar COOF cursor. The nonzero callsite
// token must not accidentally enable the POOC bar-close queue before C; the
// existing id-scoped COOF close path remains in charge at this cursor.
class PoocIdCursorTimingProbe final : public CoofBase {
public:
    PoocIdCursorTimingProbe() {
        process_orders_on_close_ = true;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("A", true, kNaN, 100.0);
            return;
        }
        if (bar_index_ == 1 && position_side_ == PositionSide::LONG
            && trades_.empty()) {
            if (coof_fill_recalc_active_) ++intrabar_close_calls;
            strategy_close("A", "", kNaN, kNaN, false, 8'014);
            queued_callsite_count =
                static_cast<int>(callsite_close_callsites_.size());
        }
    }

    int intrabar_close_calls = 0;
    int queued_callsite_count = -1;
};

void test_tokenized_close_respects_coof_cursor_timing() {
    std::printf("test_tokenized_close_respects_coof_cursor_timing\n");
    Bar bars[] = {
        {90.0, 95.0, 85.0, 90.0, 1000.0,   900'000},
        {100.0, 105.0, 90.0, 95.0, 1000.0, 1'800'000},
    };

    PoocIdCursorTimingProbe tokenized;
    tokenized.run(bars, 2);
    CHECK(tokenized.last_error().empty());
    CHECK(tokenized.intrabar_close_calls == 1);
    CHECK(tokenized.queued_callsite_count == 0);
    CHECK(tokenized.trade_count() == 1);
    if (tokenized.trade_count() == 1) {
        CHECK(near(tokenized.get_trade(0).exit_price, 100.0));
    }
}

// A stop entry fills on L->H and its recalc creates both a market add and a
// stop exit for the first lot. The add fills at H; the exit then reaches its
// exact stop on H->C. Its fill-recalc cursor is therefore both active and at
// bar close while the added lot remains open. That broker point is already
// consumed, so an ordinary six-argument close must bypass the same-bar
// callsite queue.
class PoocCloseAtCRecalcProbe final : public CoofBase {
public:
    PoocCloseAtCRecalcProbe() {
        process_orders_on_close_ = true;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("A", true, kNaN, 105.0);
            return;
        }
        if (bar_index_ != 1 || !coof_fill_recalc_active_) return;
        if (!cascade_issued_ && !coof_cursor_is_bar_close_) {
            cascade_issued_ = true;
            strategy_entry("B", true);
            strategy_exit("XA", "A", kNaN, 100.0);
        } else if (coof_cursor_is_bar_close_ && !close_issued_) {
            close_issued_ = true;
            ++close_at_c_recalc_calls;
            strategy_close("B", "", kNaN, kNaN, false, 8'015);
            queued_callsite_count =
                static_cast<int>(callsite_close_callsites_.size());
            deferred_close_count = 0;
            deferred_close_born_at_c = false;
            for (const PendingOrder& order : pending_orders_) {
                if (order.type == OrderType::EXIT
                    && order.id == "__close__B") {
                    ++deferred_close_count;
                    deferred_close_born_at_c =
                        order.birth.from_fill()
                        && order.birth.at_terminal_fill();
                }
            }
            const auto ledger = id_unclosed_qty_.find("B");
            ledger_after_close = ledger == id_unclosed_qty_.end()
                ? 0.0 : ledger->second;
        }
    }

    int close_at_c_recalc_calls = 0;
    int queued_callsite_count = -1;
    int deferred_close_count = -1;
    bool deferred_close_born_at_c = false;
    double ledger_after_close = -1.0;

private:
    bool cascade_issued_ = false;
    bool close_issued_ = false;
};

void test_tokenized_close_bypasses_consumed_coof_c_cursor() {
    std::printf("test_tokenized_close_bypasses_consumed_coof_c_cursor\n");
    PoocCloseAtCRecalcProbe p;
    Bar bars[] = {
        {90.0, 95.0, 85.0, 90.0, 1000.0,   900'000},
        {100.0, 110.0, 90.0, 100.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    CHECK(p.close_at_c_recalc_calls == 1);
    CHECK(p.queued_callsite_count == 0);
    CHECK(p.deferred_close_count == 1);
    CHECK(p.deferred_close_born_at_c);
    CHECK(near(p.ledger_after_close, 1.0));
}

// A priced bracket born in an INTRABAR fill recalc is a cascade EXIT and
// follows Model S ("R-cascade-gapjump"): held on its in-flight leg, then it
// gap-fills at that leg-end waypoint if its level is in the in-flight remainder,
// and EXACT-level fills on any subsequent leg. Entry stop L=105 fills mid-bar
// (path tie -> O=100,L=90,H=110,C=100 => O->L->H->C), so the exit's in-flight
// leg is L->H (90->110) and the subsequent leg is H->C (110->100).
//   sl=102: below the rising in-flight leg, but the reversed subsequent leg
//           110->100 crosses it — EXACT fill at 102, SAME bar (cascade residual
//           fix; pre-fix this rolled because only the W2=110 extreme was eligible).
//   tp=112: not in the in-flight remainder (105,110] and never reached on the
//           down subsequent leg — it rolls to the next bar (rises to 113 there).
class PoocIntrabarBracketProbe final : public CoofBase {
public:
    enum class Leg { STOP, LIMIT };
    explicit PoocIntrabarBracketProbe(Leg leg) : leg_(leg) {
        process_orders_on_close_ = true;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && trades_.empty()) {
            strategy_entry("L", true, kNaN, 105.0);
        } else if (position_side_ == PositionSide::LONG) {
            if (leg_ == Leg::STOP) {
                strategy_exit("X", "L", kNaN, 102.0);
            } else {
                strategy_exit("X", "L", 112.0, kNaN);
            }
        }
    }

private:
    Leg leg_;
};

void test_pooc_intrabar_recalc_priced_order_uses_remaining_path() {
    std::printf("test_pooc_intrabar_recalc_priced_order_uses_remaining_path\n");
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 110.0, 90.0, 100.0, 1000.0, 1'800'000},
        {103.0, 113.0, 95.0,  98.0, 1000.0, 2'700'000},
    };

    // Cascade sl=102 (Model S): the subsequent leg H->C (110->100) crosses
    // it, so it EXACT-level fills at 102 on the SAME bar (bar 1), not at the
    // W2=110 extreme and not rolled to the next bar.
    PoocIntrabarBracketProbe stop(PoocIntrabarBracketProbe::Leg::STOP);
    stop.run(bars, 3);
    CHECK(stop.last_error().empty());
    CHECK(stop.trade_count() == 1);
    if (stop.trade_count() == 1) {
        CHECK(near(stop.get_trade(0).entry_price, 105.0));
        CHECK(near(stop.get_trade(0).exit_price, 102.0));
        CHECK(stop.get_trade(0).entry_bar_index == 1);
    CHECK(stop.get_trade(0).exit_bar_index == 1);   // Cascade residual: was 2
    }

    // Cascade tp=112 is likewise unreachable at W2=110 on bar 1; it converts to
    // a resting limit and fills at 112 on bar 2 (which rises to 113), NOT at an
    // interpolated level on the bar-1 105->110 segment.
    PoocIntrabarBracketProbe limit(PoocIntrabarBracketProbe::Leg::LIMIT);
    limit.run(bars, 3);
    CHECK(limit.last_error().empty());
    CHECK(limit.trade_count() == 1);
    if (limit.trade_count() == 1) {
        CHECK(near(limit.get_trade(0).entry_price, 105.0));
        CHECK(near(limit.get_trade(0).exit_price, 112.0));
        CHECK(limit.get_trade(0).entry_bar_index == 1);
        CHECK(limit.get_trade(0).exit_bar_index == 2);
    }
}

// Generated classes own the concrete deep-copy representation. This manual
// analogue pins the engine's lifecycle: snapshot once; restore before every
// historical execution; commit only the last execution. Script state rolls
// back, while position/trades/orders remain live across recalc executions.
class RollbackProbe final : public CoofBase {
public:
    int script_scalar = 0;
    Series<int> script_series{32};
    std::vector<int> script_collection;

    int snapshot_calls = 0;
    int restore_calls = 0;
    int commit_calls = 0;
    std::vector<int> scalar_before_body;
    std::vector<int> body_bar;
    std::vector<bool> body_isnew;
    std::vector<bool> body_isconfirmed;

    void on_source_bar(const Bar&) override {
        scalar_before_body.push_back(script_scalar);
        body_bar.push_back(bar_index_);
        body_isnew.push_back(is_first_tick_);
        body_isconfirmed.push_back(is_last_tick_);

        ++script_scalar;
        if (history_advances_new_bar()) script_series.push(script_scalar);
        else script_series.update(script_scalar);
        script_collection.push_back(bar_index_);

        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && trades_.empty()) {
            strategy_entry("L", true);
        } else if (position_side_ == PositionSide::LONG) {
            strategy_close("L", "", kNaN, kNaN, false, 8'010);
        }
    }

protected:
    void snapshot_script_state() override {
        ++snapshot_calls;
        checkpoint_scalar_ = script_scalar;
        checkpoint_series_ = script_series;
        checkpoint_collection_ = script_collection;
    }

    void restore_script_state() override {
        ++restore_calls;
        script_scalar = checkpoint_scalar_;
        script_series = checkpoint_series_;
        script_collection = checkpoint_collection_;
    }

    void commit_script_state() override {
        ++commit_calls;
        checkpoint_scalar_ = script_scalar;
        checkpoint_series_ = script_series;
        checkpoint_collection_ = script_collection;
    }

private:
    int checkpoint_scalar_ = 0;
    Series<int> checkpoint_series_{32};
    std::vector<int> checkpoint_collection_;
};

void test_historical_barstate_and_committed_state_rollback_hooks() {
    std::printf("test_historical_barstate_and_committed_state_rollback_hooks\n");
    RollbackProbe p;
    auto bars = standard_feed();
    p.run(bars.data(), 2);

    CHECK(p.last_error().empty());
    CHECK(p.trade_count() == 1);  // broker state persisted through rollback
    CHECK(p.snapshot_calls == 2);
    CHECK(p.commit_calls == 2);
    // Every script execution restores its starting checkpoint.  The repaired
    // scheduler additionally restores the completed ordinary-close checkpoint
    // after post-C recalcs so speculative C state cannot become live state.
    CHECK(p.restore_calls == static_cast<int>(p.body_bar.size()) + 2);

    // Only one committed mutation per historical bar survives.
    CHECK(p.script_scalar == 2);
    CHECK(p.script_series.size() == 2);
    CHECK(p.script_series[0] == 2);
    CHECK(p.script_series[1] == 1);
    CHECK(p.script_collection.size() == 2);
    if (p.script_collection.size() == 2) {
        CHECK(p.script_collection[0] == 0);
        CHECK(p.script_collection[1] == 1);
    }

    int bar1_executions = 0;
    for (std::size_t i = 0; i < p.body_bar.size(); ++i) {
        CHECK(p.body_isnew[i]);
        CHECK(p.body_isconfirmed[i]);
        if (p.body_bar[i] == 1) {
            ++bar1_executions;
            CHECK(p.scalar_before_body[i] == 1);
        }
    }
    CHECK(bar1_executions == 3);  // entry fill, close fill, final close calc
}

// A fill produced by the ordinary process_orders_on_close pass occurs at the
// historical bar's terminal C tick. There is no later broker tick on which to
// run a fill-triggered body for that bar. In particular, such a body must not
// create a priced order that wakes over the next bar before its ordinary close
// execution can issue the durable order. This is the terminal-fill probe's shape.
class PoocTerminalBracketProbe final : public CoofBase {
public:
    explicit PoocTerminalBracketProbe(bool is_long) : is_long_(is_long) {
        process_orders_on_close_ = true;
        pyramiding_ = 0;
    }

    void on_source_bar(const Bar&) override {
        const std::string entry_id = is_long_ ? "L" : "S";
        if (coof_fill_recalc_active_ && coof_cursor_is_bar_close_) {
            ++terminal_recalc_calls;
            if (position_side_ != PositionSide::FLAT) {
                strategy_exit("X", entry_id,
                              is_long_ ? 105.0 : 95.0, kNaN);
            }
            return;
        }
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && trades_.empty()) {
            strategy_entry(entry_id, is_long_);
        } else if (bar_index_ == 1
                   && position_side_ != PositionSide::FLAT) {
            strategy_exit("X", entry_id, kNaN,
                          is_long_ ? 95.0 : 105.0);
        }
    }

    int terminal_recalc_calls = 0;

private:
    bool is_long_;
};

void test_pooc_terminal_close_fill_has_no_recalc_or_c_born_order() {
    std::printf(
        "test_pooc_terminal_close_fill_has_no_recalc_or_c_born_order\n");
    for (bool is_long : {true, false}) {
        PoocTerminalBracketProbe p(is_long);
        Bar bars[] = {
            {100.0, 110.0, 90.0, 100.0, 1000.0,   900'000},
            {100.0, 106.0, 94.0, 100.0, 1000.0, 1'800'000},
            {100.0, 106.0, 94.0, 100.0, 1000.0, 2'700'000},
        };
        p.run(bars, 3);

        CHECK(p.last_error().empty());
        CHECK(p.terminal_recalc_calls == 0);
        CHECK(p.trade_count() == 1);
        if (p.trade_count() == 1) {
            const Trade& t = p.get_trade(0);
            CHECK(t.entry_bar_index == 0);
            CHECK(t.exit_bar_index == 2);
            CHECK(near(t.entry_price, 100.0));
            CHECK(near(t.exit_price, is_long ? 95.0 : 105.0));
        }
        CHECK(near(p.signed_size(), 0.0));
    }
}

void test_magnifier_pooc_terminal_close_fill_has_no_recalc_or_c_born_order() {
    std::printf(
        "test_magnifier_pooc_terminal_close_fill_has_no_recalc_or_c_born_order\n");
    for (bool is_long : {true, false}) {
        PoocTerminalBracketProbe p(is_long);
        Bar lower[] = {
            {100.0, 105.0, 95.0, 102.0, 500.0,       0},
            {102.0, 110.0, 90.0, 100.0, 500.0,  60'000},
            {100.0, 103.0, 97.0, 101.0, 500.0, 120'000},
            {101.0, 106.0, 94.0, 100.0, 500.0, 180'000},
            {100.0, 103.0, 97.0, 101.0, 500.0, 240'000},
            {101.0, 106.0, 94.0, 100.0, 500.0, 300'000},
        };
        p.run(lower, 6, "1", "2", /*bar_magnifier=*/true,
              /*magnifier_samples=*/4, MagnifierDistribution::ENDPOINTS);

        CHECK(p.last_error().empty());
        CHECK(p.terminal_recalc_calls == 0);
        CHECK(p.trade_count() == 1);
        if (p.trade_count() == 1) {
            const Trade& t = p.get_trade(0);
            CHECK(t.entry_bar_index == 0);
            CHECK(t.exit_bar_index == 2);
            CHECK(near(t.entry_price, 100.0));
            CHECK(near(t.exit_price, is_long ? 95.0 : 105.0));
        }
        CHECK(near(p.signed_size(), 0.0));
    }
}

// Per-trade excursion begins at a POOC entry's C fill. A fill-triggered body
// after that terminal tick would call update_per_trade_extremes() with the
// completed entry bar and retroactively count its pre-entry high/low.
class PoocTerminalExcursionProbe final : public CoofBase {
public:
    explicit PoocTerminalExcursionProbe(bool is_long) : is_long_(is_long) {
        process_orders_on_close_ = true;
        pyramiding_ = 0;
    }

    void on_source_bar(const Bar&) override {
        if (coof_fill_recalc_active_ && coof_cursor_is_bar_close_) {
            ++terminal_recalc_calls;
            return;
        }
        const std::string entry_id = is_long_ ? "L" : "S";
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && trades_.empty()) {
            strategy_entry(entry_id, is_long_);
        } else if (bar_index_ == 1
                   && position_side_ != PositionSide::FLAT) {
            strategy_close(entry_id);
        }
    }

    int terminal_recalc_calls = 0;

private:
    bool is_long_;
};

void test_pooc_terminal_fill_does_not_backfill_entry_bar_excursion() {
    std::printf(
        "test_pooc_terminal_fill_does_not_backfill_entry_bar_excursion\n");
    for (bool is_long : {true, false}) {
        PoocTerminalExcursionProbe p(is_long);
        Bar bars[] = {
            {100.0, 120.0, 80.0, 100.0, 1000.0,   900'000},
            {100.0, 101.0, 99.0, 100.0, 1000.0, 1'800'000},
        };
        p.run(bars, 2);

        CHECK(p.last_error().empty());
        CHECK(p.terminal_recalc_calls == 0);
        CHECK(p.trade_count() == 1);
        if (p.trade_count() == 1) {
            const Trade& t = p.get_trade(0);
            CHECK(t.entry_bar_index == 0);
            CHECK(t.exit_bar_index == 1);
            CHECK(near(t.entry_price, 100.0));
            CHECK(near(t.exit_price, 100.0));
            CHECK(near(t.max_runup, 1.0));
            CHECK(near(t.max_drawdown, 1.0));
        }
    }
}

// Delta control: the ordinary close pass enters at C. Its next ordinary close
// pass closes at the next C; neither terminal fill triggers another body.
class PoocCloseCursorSingleUseProbe final : public CoofBase {
public:
    PoocCloseCursorSingleUseProbe() {
        process_orders_on_close_ = true;
        pyramiding_ = 0;
    }

    void on_source_bar(const Bar&) override {
        if (coof_fill_recalc_active_ && coof_cursor_is_bar_close_) {
            ++terminal_recalc_calls;
        }
        if (position_side_ == PositionSide::FLAT) {
            strategy_entry("L", true);
        } else {
            strategy_close("L", "", kNaN, kNaN, false, 8'011);
        }
    }

    int terminal_recalc_calls = 0;
};

void test_delta_pooc_close_fills_are_terminal() {
    std::printf("test_delta_pooc_close_fills_are_terminal\n");
    PoocCloseCursorSingleUseProbe p;
    Bar bars[] = {
        {100.0, 110.0, 90.0, 104.0, 1000.0, 900'000},
        {104.0, 112.0, 98.0, 106.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    CHECK(p.terminal_recalc_calls == 0);
    CHECK(p.trade_count() == 1);
    if (p.trade_count() == 1) {
        const Trade& t = p.get_trade(0);
        CHECK(t.entry_bar_index == 0);
        CHECK(t.exit_bar_index == 1);
        CHECK(near(t.entry_price, 104.0));
        CHECK(near(t.exit_price, 106.0));
    }
}

void test_delta_magnifier_pooc_close_fills_are_terminal() {
    std::printf(
        "test_delta_magnifier_pooc_close_fills_are_terminal\n");
    PoocCloseCursorSingleUseProbe p;
    Bar lower[] = {
        {100.0, 103.0,  99.0, 101.0, 500.0,       0},
        {101.0, 105.0, 100.0, 104.0, 500.0,  60'000},
        {104.0, 109.0, 103.0, 105.0, 500.0, 120'000},
        {105.0, 110.0, 102.0, 106.0, 500.0, 180'000},
    };
    p.run(lower, 4, "1", "2", /*bar_magnifier=*/true,
          /*magnifier_samples=*/4, MagnifierDistribution::ENDPOINTS);

    CHECK(p.last_error().empty());
    CHECK(p.terminal_recalc_calls == 0);
    CHECK(p.trade_count() == 1);
    if (p.trade_count() == 1) {
        const Trade& t = p.get_trade(0);
        CHECK(t.entry_bar_index == 0);
        CHECK(t.exit_bar_index == 1);
        CHECK(near(t.entry_price, 104.0));
        CHECK(near(t.exit_price, 106.0));
    }
}

// MrWick control: breakout/daily mutations and its bracket are issued by the
// ordinary C execution. They remain committed without a terminal fill body.
class PoocBreakoutStateScheduleProbe final : public CoofBase {
public:
    PoocBreakoutStateScheduleProbe() {
        process_orders_on_close_ = true;
        pyramiding_ = 0;
    }

    void on_source_bar(const Bar&) override {
        if (coof_fill_recalc_active_ && coof_cursor_is_bar_close_) {
            ++terminal_recalc_calls;
        }
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && !first_breakout_seen) {
            first_breakout_seen = true;
            continuation_taken = true;
            breakout_direction = 1;
            strategy_entry("L", true);
        }
        if (bar_index_ == 1 && position_side_ == PositionSide::LONG
            && first_breakout_seen && continuation_taken
            && breakout_direction == 1) {
            strategy_close("L");
        }
    }

    bool first_breakout_seen = false;
    bool continuation_taken = false;
    int breakout_direction = 0;
    int terminal_recalc_calls = 0;

protected:
    void snapshot_script_state() override {
        checkpoint_first_breakout_seen_ = first_breakout_seen;
        checkpoint_continuation_taken_ = continuation_taken;
        checkpoint_breakout_direction_ = breakout_direction;
    }
    void restore_script_state() override {
        first_breakout_seen = checkpoint_first_breakout_seen_;
        continuation_taken = checkpoint_continuation_taken_;
        breakout_direction = checkpoint_breakout_direction_;
    }
    void commit_script_state() override {
        snapshot_script_state();
    }

private:
    bool checkpoint_first_breakout_seen_ = false;
    bool checkpoint_continuation_taken_ = false;
    int checkpoint_breakout_direction_ = 0;
};

void test_mrwick_ordinary_close_state_survives_without_terminal_recalc() {
    std::printf(
        "test_mrwick_ordinary_close_state_survives_without_terminal_recalc\n");
    PoocBreakoutStateScheduleProbe p;
    Bar bars[] = {
        {100.0, 110.0, 90.0, 104.0, 1000.0, 900'000},
        {104.0, 112.0, 98.0, 106.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    CHECK(p.terminal_recalc_calls == 0);
    CHECK(p.trade_count() == 1);
    if (p.trade_count() == 1) {
        const Trade& t = p.get_trade(0);
        CHECK(t.entry_bar_index == 0);
        CHECK(t.exit_bar_index == 1);
        CHECK(near(t.entry_price, 104.0));
        CHECK(near(t.exit_price, 106.0));
    }
    CHECK(p.first_breakout_seen);
    CHECK(p.continuation_taken);
    CHECK(p.breakout_direction == 1);
}

// Wayward control: a close and opposite entry emitted by the one ordinary C
// execution are siblings at the same live broker epoch and both fill there.
class PoocOrdinaryCloseReversalSiblingProbe final : public CoofBase {
public:
    PoocOrdinaryCloseReversalSiblingProbe() {
        process_orders_on_close_ = true;
        pyramiding_ = 0;
    }

    void on_source_bar(const Bar&) override {
        if (coof_fill_recalc_active_ && coof_cursor_is_bar_close_) {
            ++terminal_recalc_calls;
        }
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && trades_.empty()) {
            strategy_entry("L", true);
            return;
        }
        if (bar_index_ == 1 && position_side_ == PositionSide::LONG
            && !coof_fill_recalc_active_) {
            strategy_close("L");
            strategy_entry("S", false);
        }
    }

    int terminal_recalc_calls = 0;
};

void test_pooc_ordinary_close_reversal_siblings_share_live_c() {
    std::printf("test_pooc_ordinary_close_reversal_siblings_share_live_c\n");
    PoocOrdinaryCloseReversalSiblingProbe p;
    Bar bars[] = {
        {100.0, 110.0, 90.0, 104.0, 1000.0, 900'000},
        {104.0, 112.0, 98.0, 106.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    CHECK(p.terminal_recalc_calls == 0);
    CHECK(p.trade_count() == 1);
    if (p.trade_count() == 1) {
        const Trade& t = p.get_trade(0);
        CHECK(t.entry_bar_index == 0);
        CHECK(t.exit_bar_index == 1);
        CHECK(near(t.entry_price, 104.0));
        CHECK(near(t.exit_price, 106.0));
    }
    CHECK(near(p.signed_size(), -1.0));
}

// TradingView applies NO per-bar fill-event budget. A carried five-unit
// entry fills at O and each fill recalc closes one more unit immediately; with
// the fixed 4-event cap removed, all five one-unit closes execute and the
// position ends flat (the old budget stopped after three, leaving 2 units).
// This control is deliberately non-POOC: its carried entry fills at O, so all
// recalculations occur before the terminal close phase.
class RecalcChainBudgetProbe final : public CoofBase {
public:
    void on_source_bar(const Bar&) override {
        if (position_side_ == PositionSide::FLAT && trades_.empty()) {
            strategy_entry("L", true, kNaN, kNaN, 5.0);
        } else if (position_side_ == PositionSide::LONG) {
            strategy_close("L", "", 1.0, kNaN, /*immediately=*/true);
        }
    }
};

void test_intrabar_direct_fill_from_last_recalc_respects_event_budget() {
    std::printf(
        "test_intrabar_direct_fill_from_last_recalc_respects_event_budget\n");
    RecalcChainBudgetProbe p;
    Bar bars[] = {
        {100.0, 101.0, 99.0, 100.0, 1000.0,   900'000},
        {100.0, 110.0, 90.0, 104.0, 1000.0, 1'800'000},
    };
    p.run(bars, 2);

    CHECK(p.last_error().empty());
    // No fill-event budget — all five one-unit closes execute (was 3).
    CHECK(p.trade_count() == 5);
    CHECK(near(p.signed_size(), 0.0));
}

struct IdentitySnapshot {
    std::vector<Trade> trades;
    double signed_size = 0.0;
    int body_calls = 0;
    int snapshot_calls = 0;
    int restore_calls = 0;
    int commit_calls = 0;
};

class FalsePathProbe final : public CoofBase {
public:
    explicit FalsePathProbe(bool enabled) : CoofBase(enabled) {}

    void on_source_bar(const Bar&) override {
        ++body_calls;
        if (bar_index_ == 0) strategy_entry("L", true);
        if (position_side_ == PositionSide::LONG && bar_index_ >= 1) {
            strategy_close("L");
        }
    }

    IdentitySnapshot result() const {
        IdentitySnapshot out;
        for (int i = 0; i < trade_count(); ++i) out.trades.push_back(get_trade(i));
        out.signed_size = signed_position_size();
        out.body_calls = body_calls;
        out.snapshot_calls = snapshot_calls;
        out.restore_calls = restore_calls;
        out.commit_calls = commit_calls;
        return out;
    }

    int body_calls = 0;
    int snapshot_calls = 0;
    int restore_calls = 0;
    int commit_calls = 0;

protected:
    void snapshot_script_state() override { ++snapshot_calls; }
    void restore_script_state() override { ++restore_calls; }
    void commit_script_state() override { ++commit_calls; }
};

bool identical_trade(const Trade& a, const Trade& b) {
    return a.entry_time == b.entry_time && a.exit_time == b.exit_time
        && a.entry_bar_index == b.entry_bar_index
        && a.exit_bar_index == b.exit_bar_index
        && a.is_long == b.is_long && a.entry_id == b.entry_id
        && a.exit_id == b.exit_id && a.entry_comment == b.entry_comment
        && a.exit_comment == b.exit_comment && a.entry_price == b.entry_price
        && a.exit_price == b.exit_price && a.qty == b.qty && a.pnl == b.pnl
        && a.pnl_pct == b.pnl_pct && a.max_runup == b.max_runup
        && a.max_drawdown == b.max_drawdown && a.commission == b.commission;
}

void test_false_flag_path_is_legacy_identical_and_never_calls_hooks() {
    std::printf("test_false_flag_path_is_legacy_identical_and_never_calls_hooks\n");
    FalsePathProbe default_false(false);
    FalsePathProbe explicit_false(false);
    auto bars = standard_feed();
    default_false.run(bars.data(), static_cast<int>(bars.size()));

    source::StrategyOverrides ov;
    ov.calc_on_order_fills = 0;
    std::unordered_map<std::string, std::string> inputs;
    SymInfo sym;
    explicit_false.run(bars.data(), static_cast<int>(bars.size()),
                       "15", "15", inputs, sym, &ov);

    const IdentitySnapshot a = default_false.result();
    const IdentitySnapshot b = explicit_false.result();
    CHECK(a.trades.size() == b.trades.size());
    for (std::size_t i = 0; i < a.trades.size() && i < b.trades.size(); ++i) {
        CHECK(identical_trade(a.trades[i], b.trades[i]));
    }
    CHECK(a.signed_size == b.signed_size);
    CHECK(a.body_calls == static_cast<int>(bars.size()));
    CHECK(b.body_calls == static_cast<int>(bars.size()));
    CHECK(a.snapshot_calls == 0 && a.restore_calls == 0 && a.commit_calls == 0);
    CHECK(b.snapshot_calls == 0 && b.restore_calls == 0 && b.commit_calls == 0);
}

void test_strategy_override_can_enable_and_disable_coof() {
    std::printf("test_strategy_override_can_enable_and_disable_coof\n");
    auto bars = standard_feed();
    std::unordered_map<std::string, std::string> inputs;
    SymInfo sym;

    MarketCloseProbe enabled_by_override(false);
    source::StrategyOverrides on;
    on.calc_on_order_fills = 1;
    enabled_by_override.run(bars.data(), static_cast<int>(bars.size()),
                            "15", "15", inputs, sym, &on);
    CHECK(enabled_by_override.coof_enabled());
    CHECK(enabled_by_override.trade_count() == 1);
    if (enabled_by_override.trade_count() == 1) {
        CHECK(enabled_by_override.get_trade(0).entry_bar_index
              == enabled_by_override.get_trade(0).exit_bar_index);
    }

    MarketCloseProbe disabled_by_override(true);
    source::StrategyOverrides off;
    off.calc_on_order_fills = 0;
    disabled_by_override.run(bars.data(), static_cast<int>(bars.size()),
                             "15", "15", inputs, sym, &off);
    CHECK(!disabled_by_override.coof_enabled());
    CHECK(disabled_by_override.trade_count() == 1);
    if (disabled_by_override.trade_count() == 1) {
        CHECK(disabled_by_override.get_trade(0).exit_bar_index
              > disabled_by_override.get_trade(0).entry_bar_index);
    }
}

struct StopCycle {
    const char* name;
    bool buy, loss_limit;
    double units, tick, open, extreme, close, distance;
    bool use_entry_for_last = false;
};

class StopCycleBook final : public CoofBase {
public:
    explicit StopCycleBook(StopCycle row) : row(row) {
        set_syminfo_mintick(row.tick);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    void on_source_bar(const Bar& b) override {
        if (row.loss_limit) set_pine_risk_max_intraday_loss(9000.0, false);
        const int i = pine_bar_index();
        const double side = row.buy ? 1 : -1;
        if (i == 0) {
            strategy_entry("held", row.buy, kNaN, kNaN, row.units);
        } else if (i == 1 && !coof_fill_recalc_active_) {
            initial = live_position_size();
            strategy_exit("stop0", "held", kNaN, b.close - side * row.distance);
        } else if (i == 2 && coof_fill_recalc_active_) {
            reads.push_back({b, variable++});
            const auto n = closed_trade_count();
            if (live_position_size() == 0.0 && n != 0) {
                const auto last = get_trade(static_cast<int>(n - 1));
                if (last.exit_id == "stop0") strategy_entry("again", row.buy, kNaN, kNaN, row.units);
                if (last.exit_id == "stop1") {
                    if (row.use_entry_for_last) strategy_entry("last", row.buy, kNaN, kNaN, row.units);
                    else strategy_order("last", row.buy, row.units);
                }
            } else if (n == 1) {
                level = b.close - side * row.distance;
                strategy_exit("stop1", "again", kNaN, level);
            }
        } else if (i == 3 && !coof_fill_recalc_active_) {
            strategy_close("last");
        }
    }

    void snapshot_script_state() override { saved = variable; }
    void restore_script_state() override { variable = saved; }
    void commit_script_state() override { saved = variable; }

    StopCycle row;
    int variable = 0, saved = 0;
    double initial = kNaN, level = kNaN;
    std::vector<std::pair<Bar, int>> reads;
};

void check_stop_cycle(StopCycle row) {
    const int before = tests_failed;
    const double side = row.buy ? 1 : -1;
    const double seed = row.open + side * 2 * row.distance;
    const Bar bars[] = {
        {seed, seed, seed, seed, 100, 900000},
        {seed, seed, seed, seed, 100, 1800000},
        {row.open, row.buy ? row.open : row.extreme, row.buy ? row.extreme : row.open,
         row.close, 100, 2700000},
        {seed, seed, seed, seed, 100, 3600000},
        {seed, seed, seed, seed, 100, 4500000},
    };
    StopCycleBook book(row);
    book.run(bars, 5, "15", "15", false);
    if (!book.last_error().empty() || book.initial != side * row.units) {
        std::printf("NOT COMPARED %s: expected initial %g and normal completion; got %g, '%s'\n",
                    row.name, side * row.units, book.initial, book.last_error().c_str());
        ++tests_failed;
        return;
    }
    const auto n = book.closed_trade_count();
    if (n != 3) {
        std::printf("FAIL %s: expected 3 closed trades, got %zu; NOT COMPARED trade fields\n", row.name, n);
        ++tests_failed;
        return;
    }
    const auto held = book.get_trade(0), again = book.get_trade(1), last = book.get_trade(2);
    std::printf("%s: stop %g at level %g, re-entry %g\n",
                row.name, again.exit_price, row.extreme, last.entry_price);
    CHECK(held.entry_id == "held" && held.exit_id == "stop0" && held.exit_bar_index == 2);
    CHECK(held.entry_price == seed && held.exit_price == row.open && held.entry_bar_index == 1);
    CHECK(again.entry_id == "again" && again.exit_id == "stop1" && again.entry_bar_index == 2);
    CHECK(again.entry_price == row.open && again.exit_bar_index == 2);
    // On a bar with two cycles, a short's second stop fills at the next intrabar path point after it is placed,
    // and the second re-entry at the next path point after that stop (measured on TradingView with owned
    // scripts, 2026-12-05); these rows do not assert those prices.
    CHECK(book.level == row.extreme && (!row.buy || again.exit_price == row.extreme));
    CHECK(last.entry_id == "last" && last.entry_bar_index == 2);
    CHECK(last.exit_id == "__close__last" && last.exit_bar_index == 4 && last.exit_price == seed);
    for (const auto* t : {&held, &again, &last}) {
        CHECK(t->is_long == row.buy && t->qty == row.units);
    }
    CHECK(book.reads.size() == 4);
    for (const auto& read : book.reads) {
        CHECK(read.first.open == bars[2].open && read.first.high == bars[2].high
              && read.first.low == bars[2].low && read.first.close == bars[2].close);
        std::printf("NOT COMPARED %s: recalc counter %d\n", row.name, read.second);
    }
    std::printf("%s %s\n", tests_failed == before ? "PASS" : "FAIL", row.name);
}

}  // namespace

int main() {
    test_market_close_fills_same_bar_at_entry_price();
    test_recalc_bracket_uses_remaining_path();
    test_historical_refill_is_exact_o_o_near_far_and_capped_at_four();
    test_non_open_endpoint_fill_consumes_point_before_market_add();
    test_magnifier_endpoint_fill_consumes_tick_before_market_add();
    test_real_magnifier_gap_fills_limit_at_fresh_subbar_open();
    test_real_magnifier_gap_fills_stop_at_fresh_subbar_open();
    test_exit_fills_consume_historical_event_budget();
    test_same_segment_priced_orders_fill_nearest_first();
    test_stop_limit_activation_survives_segment_split();
    test_stop_limit_activation_commits_only_through_consumed_cursor();
    test_fill_recalc_priced_entries_bypass_legacy_bar_throttle();
    test_recalc_priced_entry_exemption_expires_after_creation_bar();
    test_close_cleanup_does_not_leak_into_new_position_cycle();
    test_recalc_wrong_side_entry_bar_legs_fill_at_the_open();
    test_recalc_through_stop_fills_before_valid_limit_leg();
    test_recalc_through_limit_fills_before_valid_stop_leg();
    test_interior_fill_recalc_market_entry_waits_for_next_waypoint();
    test_pooc_same_tick_requires_close_cursor_or_immediately();
    test_tokenized_close_respects_coof_cursor_timing();
    test_tokenized_close_bypasses_consumed_coof_c_cursor();
    test_pooc_intrabar_recalc_priced_order_uses_remaining_path();
    test_historical_barstate_and_committed_state_rollback_hooks();
    test_pooc_terminal_close_fill_has_no_recalc_or_c_born_order();
    test_magnifier_pooc_terminal_close_fill_has_no_recalc_or_c_born_order();
    test_pooc_terminal_fill_does_not_backfill_entry_bar_excursion();
    test_delta_pooc_close_fills_are_terminal();
    test_delta_magnifier_pooc_close_fills_are_terminal();
    test_mrwick_ordinary_close_state_survives_without_terminal_recalc();
    test_pooc_ordinary_close_reversal_siblings_share_live_c();
    test_intrabar_direct_fill_from_last_recalc_respects_event_budget();
    test_false_flag_path_is_legacy_identical_and_never_calls_hooks();
    test_strategy_override_can_enable_and_disable_coof();

    const StopCycle cycles[] = {
        // derived from the measured rule; not measured on TradingView
        {"D1", true, false, 2, 0.25, 100, 90, 94, 4},
        // derived from the measured rule; not measured on TradingView
        {"D2", true, false, 7, 0.125, 41.25, 37.5, 40.75, 3.25, true},
        // derived from the measured rule; not measured on TradingView
        {"D3", true, true, 2, 0.25, 100, 90, 94, 4},
        // derived from the measured rule; not measured on TradingView
        {"D1m", false, false, 2, 0.25, 100, 110, 106, 4},
    };
    for (const auto& row : cycles) check_stop_cycle(row);

    if (tests_failed == 0) {
        std::printf("test_calc_on_order_fills PASSED (%d checks)\n", tests_passed);
        return 0;
    }
    std::printf("test_calc_on_order_fills FAILED (%d failed, %d passed)\n",
                tests_failed, tests_passed);
    return 1;
}
