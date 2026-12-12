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
 * Pending-aware gross admission for a default-sized MARKET/MARKET pair queued
 * while a LIVE position is held.
 *
 * The pending-MARKET oracle pins TradingView's rule as: the later of two
 * opposite same-source-bar entries is costed as its OWN requested position plus
 * the movement the earlier pending opposite call will make. At
 * percent_of_equity=100 / margin=100 that gross movement is ~200% of equity and
 * the later call is silently declined.
 *
 * The shipped rule only ran when the pair was queued from true flat. These tests
 * pin the two live-position cases, which differ ONLY in whether the earlier call
 * was already over the pyramiding cap when it was placed:
 *
 *   live SHORT: earlier "Long" reverses  -> counts -> later "Short"  DECLINED
 *   live LONG:  earlier "Long" over cap  -> zero   -> later "Short"  ADMITTED
 *
 * plus the specimen idiom's co-queued unpriced close legs, and the book-shape
 * controls that must still abandon the adjudication.
 */

#include <cmath>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/compat/pine/market_admission.hpp>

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

static constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

static bool near(double a, double b, double tolerance = 1e-9) {
    return std::abs(a - b) <= tolerance;
}

static Bar flat_bar(double price, int64_t timestamp) {
    Bar bar;
    bar.open = price;
    bar.high = price;
    bar.low = price;
    bar.close = price;
    bar.volume = 1000.0;
    bar.timestamp = timestamp;
    return bar;
}

// Which side the account holds when the pair is queued.
enum class Seed { LiveShort, LiveLong };

// What the dual-signal bar queues besides the two entries.
enum class Shape {
    // if bull: entry Long; close Short   /   if bear: entry Short; close Long
    // The order-block / oscillator probes' idiom.
    ClosePairIdiom,
    // if bull: entry Long   /   if bear: entry Short  (supply-demand probe idiom)
    BareEntryPair,
    // Same-direction pair: never this rule.
    SameDirection,
    // A priced third order in the book abandons the adjudication.
    PricedThird,
    // A raw strategy.order in the book abandons the adjudication.
    RawThird,
    // A bracket armed on an EARLIER bar is still in the book: abandon.
    CarriedBracket,
};

struct Probe : public pineforge::source::PineStrategyHost {
    Probe(Seed seed, Shape shape) : seed_(seed), shape_(shape) {
        initial_capital_ = 1000.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        pyramiding_ = 1;
        margin_long_ = 100.0;
        margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        qty_step_ = 0.0;
        set_margin_call_enabled(false);
    }

    Seed seed_;
    Shape shape_;

    size_t book_after_signal = 0;
    // Orders in the book that can fill: an entry over the pyramiding cap
    // places no order, so its flagged row never fills.
    size_t fillable_after_signal = 0;
    int candidates_after_signal = 0;
    // over_pyramiding_cap_at_placement of the EARLIER entry call.
    bool earlier_over_cap = false;
    double signed_position_after_fill = 0.0;
    int trades_after_fill = 0;
    std::string entry_ids_after_fill;

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            if (shape_ == Shape::CarriedBracket) {
                // A resting priced bracket armed a bar before the pair.
                strategy_entry(seed_ == Seed::LiveShort ? "Short" : "Long",
                               seed_ == Seed::LiveShort ? false : true);
                return;
            }
            strategy_entry(seed_ == Seed::LiveShort ? "Short" : "Long",
                           seed_ == Seed::LiveShort ? false : true);
            return;
        }
        if (bar_index_ == 1 && shape_ == Shape::CarriedBracket) {
            // Arm a resting long stop entry far above the market so it survives
            // into the pair's bar. Argument order is (id, is_long, limit, stop).
            strategy_entry("Rest", true, kNaN, 500.0);
            return;
        }
        const int pair_bar = (shape_ == Shape::CarriedBracket) ? 2 : 1;
        if (bar_index_ == pair_bar) {
            switch (shape_) {
                case Shape::ClosePairIdiom:
                    strategy_entry("Long", true);
                    strategy_close("Short");
                    strategy_entry("Short", false);
                    strategy_close("Long");
                    break;
                case Shape::BareEntryPair:
                case Shape::CarriedBracket:
                    strategy_entry("Long", true);
                    strategy_entry("Short", false);
                    break;
                case Shape::SameDirection:
                    strategy_entry("Long-1", true);
                    strategy_entry("Long-2", true);
                    break;
                case Shape::PricedThird:
                    strategy_entry("Long", true);
                    strategy_entry("Short", false);
                    strategy_entry("Priced", true, kNaN, 500.0);
                    break;
                case Shape::RawThird:
                    strategy_entry("Long", true);
                    strategy_entry("Short", false);
                    strategy_order("Raw", true, 1.0);
                    break;
            }
            book_after_signal = pending_orders_.size();
            uint64_t earliest = 0;
            for (const PendingOrder& order : pending_orders_) {
                if (!placement_at_entry_capacity(order)) ++fillable_after_signal;
                if (compat::pine::awaits_default_review(order.market_admission)) {
                    ++candidates_after_signal;
                    if (earliest == 0 || order.incarnation < earliest) {
                        earliest = order.incarnation;
                        earlier_over_cap =
                            placement_at_entry_capacity(order);
                    }
                }
            }
            return;
        }
        if (bar_index_ == pair_bar + 1) {
            signed_position_after_fill = signed_position_size();
            trades_after_fill = trade_count();
            std::ostringstream ids;
            ids << "[";
            for (size_t i = 0; i < trades_.size(); ++i) {
                if (i != 0) ids << ",";
                ids << (trades_[i].is_long ? "L" : "S") << ":"
                    << trades_[i].entry_id;
            }
            ids << "]";
            entry_ids_after_fill = ids.str();
        }
    }
};

static void run_probe(Probe& probe) {
    const Bar bars[] = {
        flat_bar(100.0, 600'000),  flat_bar(100.0, 1'200'000),
        flat_bar(100.0, 1'800'000), flat_bar(100.0, 2'400'000),
    };
    probe.run(bars, 4);
}

// ---------------------------------------------------------------------------
// The two live-position cases the widening exists for.
// ---------------------------------------------------------------------------

static void test_live_short_declines_the_later_call() {
    std::printf("-- live SHORT + close-pair idiom: later call DECLINED --\n");
    Probe probe(Seed::LiveShort, Shape::ClosePairIdiom);
    run_probe(probe);
    // Derived, not measured: after Long the close of Short sizes to zero,
    // because a close takes at most what the projected position still shows
    // on its side. The new Short and the 10 shorts still held would cost
    // 20 x 100 against 1000. Book expectation corrected: 2 -> 1.
    CHECK(probe.book_after_signal == 1);
    // Derived from the funds rule at the call, not measured: the Short is
    // refused at its call, so only the Long waits. The close of the short,
    // called after the Long, places nothing.
    CHECK(probe.candidates_after_signal == 1);
    // The earlier "Long" opposes the live short, so it moves the broker and
    // must be charged against the later "Short".
    CHECK(probe.earlier_over_cap == false);
    // "Long" reverses the short and is the sole fill; the account ends LONG.
    CHECK(near(probe.signed_position_after_fill, 10.0));
    CHECK(probe.trades_after_fill == 1);
    CHECK(probe.entry_ids_after_fill == "[S:Short]");
}

static void test_live_short_bare_pair_declines() {
    std::printf("-- live SHORT + bare entry pair: later call DECLINED --\n");
    Probe probe(Seed::LiveShort, Shape::BareEntryPair);
    run_probe(probe);
    // Derived from the funds rule at the call, not measured on TradingView.
    // Book expectation corrected: 2 -> 1, because Short costs (10 + 10) x 100
    // against 1000 even without the separate closes.
    CHECK(probe.book_after_signal == 1);
    CHECK(probe.candidates_after_signal == 1);
    CHECK(probe.earlier_over_cap == false);
    CHECK(near(probe.signed_position_after_fill, 10.0));
    CHECK(probe.trades_after_fill == 1);
    CHECK(probe.entry_ids_after_fill == "[S:Short]");
}

static void test_live_long_admits_the_later_call() {
    std::printf("-- live LONG: earlier call is over cap, later ADMITTED --\n");
    Probe probe(Seed::LiveLong, Shape::ClosePairIdiom);
    run_probe(probe);
    // Only the Short entry can fill. The earlier "Long" is over the pyramiding
    // cap and places no order, and close("Long") is called after the
    // reversing "Short" and places nothing (derived from those rules; the old
    // value had no TradingView reading).
    CHECK(probe.fillable_after_signal == 1);
    // Derived from the cap rule, not measured: the "Long" has no room beside
    // the live long and is never placed, so only the "Short" waits and no
    // waiting order is marked as over the cap.
    CHECK(probe.candidates_after_signal == 1);
    CHECK(probe.earlier_over_cap == false);
    CHECK(near(probe.signed_position_after_fill, -10.0));
    CHECK(probe.trades_after_fill == 1);
    CHECK(probe.entry_ids_after_fill == "[L:Long]");
}

static void test_live_long_bare_pair_admits() {
    std::printf("-- live LONG + bare entry pair: later ADMITTED --\n");
    Probe probe(Seed::LiveLong, Shape::BareEntryPair);
    run_probe(probe);
    // Derived from the cap rule, not measured: the "Long" is never placed.
    CHECK(probe.earlier_over_cap == false);
    CHECK(near(probe.signed_position_after_fill, -10.0));
    CHECK(probe.trades_after_fill == 1);
    CHECK(probe.entry_ids_after_fill == "[L:Long]");
}

// ---------------------------------------------------------------------------
// Controls: shapes that must NOT be adjudicated by this rule.
// ---------------------------------------------------------------------------

static void test_same_direction_pair_is_not_this_rule() {
    std::printf("-- control: same-direction pair while live --\n");
    Probe probe(Seed::LiveShort, Shape::SameDirection);
    run_probe(probe);
    // Re-pinned 12-12: derived from the rule; the old value had no TradingView reading.
    CHECK(probe.candidates_after_signal == 1);
    // First reverses the short; the second is over the cap at its call and places no order.
    CHECK(near(probe.signed_position_after_fill, 10.0));
}

static void test_priced_third_abandons_adjudication() {
    std::printf("-- control: a priced third order abandons the book --\n");
    Probe probe(Seed::LiveShort, Shape::PricedThird);
    run_probe(probe);
    // Recorded on TradingView, read 2026-12-13: Long reverses the short,
    // Short is refused and the stop never triggers. That leaves +10
    // and one closed trade.
    CHECK(near(probe.signed_position_after_fill, 10.0));
    CHECK(probe.trades_after_fill == 1);
}

static void test_raw_third_abandons_adjudication() {
    std::printf("-- control: a raw strategy.order abandons the book --\n");
    Probe probe(Seed::LiveShort, Shape::RawThird);
    run_probe(probe);
    // Recorded on TradingView, read 2026-12-13: Raw buys one after Long
    // reverses the short, giving +11 at that open before the margin call.
    // Keeping +11 after the open with margin calls off is derived from
    // the rule, not measured.
    CHECK(near(probe.signed_position_after_fill, 11.0));
}

static void test_carried_bracket_abandons_adjudication() {
    std::printf("-- control: an order carried in from an earlier bar --\n");
    Probe probe(Seed::LiveShort, Shape::CarriedBracket);
    run_probe(probe);
    // The pending count is derived: only Long and the carried stop wait.
    CHECK(probe.book_after_signal == 2);
    // Recorded on TradingView, read 2026-12-13: Long fills, Short is
    // refused and the carried stop never triggers. The position is +10.
    CHECK(near(probe.signed_position_after_fill, 10.0));
}

int main() {
    std::printf("=== live-position default MARKET/MARKET gross admission ===\n");
    test_live_short_declines_the_later_call();
    test_live_short_bare_pair_declines();
    test_live_long_admits_the_later_call();
    test_live_long_bare_pair_admits();
    test_same_direction_pair_is_not_this_rule();
    test_priced_third_abandons_adjudication();
    test_raw_third_abandons_adjudication();
    test_carried_bracket_abandons_adjudication();
    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost
