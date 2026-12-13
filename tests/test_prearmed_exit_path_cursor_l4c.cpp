#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"
/*
 * A resting strategy.exit bracket becomes eligible only once its priced
 * from_entry parent fills. On that entry bar it may consume the remaining
 * synthetic OHLC path, never a stop touch that preceded the parent fill.
 *
 * The four cells mirror the TradingView-pinned clean-room probe
 * order-pooc-resting-bracket-path-01: A/C have a pre-entry-only stop touch and
 * must exit next bar; B/D touch the stop after entry and must exit same bar.
 */

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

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

static bool near(double a, double b, double tol = 1e-9) {
    return std::fabs(a - b) <= tol;
}

static constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

enum class Cell { LongPre, LongPost, ShortPre, ShortPost };

class RestingBracketProbe final : public pineforge::source::PineStrategyHost {
public:
    explicit RestingBracketProbe(Cell cell) : cell_(cell) {
        initial_capital_ = 1'000'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 1;
        process_orders_on_close_ = true;
        calc_on_order_fills_ = false;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ != 0) return;
        const bool is_long = cell_ == Cell::LongPre || cell_ == Cell::LongPost;
        const double entry = is_long ? 110.0 : 90.0;
        const double stop = is_long ? 90.0 : 110.0;
        strategy_entry("E", is_long, kNaN, entry, 1.0, "priced parent");
        strategy_exit("X", "E", kNaN, stop, kNaN, kNaN, kNaN,
                      100.0, "resting child");
    }

private:
    Cell cell_;
};

// Cancelling the entry leaves an existing exit waiting for the next lot.
// An exit called for the first time without a lot or entry cannot wait.
static bool pending_stop(const source::PendingIntentView& view, const std::string& id,
                         const std::string& parent, double stop) {
    for (int i = 0; i < view.size(); ++i) {
        pf_pending_order_v1_t order{};
        if (view.copy_v1(i, &order) == 0 && order.id == id && order.from_entry == parent
            && order.stop_price == stop)
            return true;
    }
    return false;
}

enum class BookVariant {
    ExactPair,
    FreshChild,
    PostCancelDoubleReissue,
    InterleavedThird,
    InterleavedFourth,
    IncarnationGap,
    ChildOca,
    SharedOca,
    MultipleChildren,
    RepeatedCancel,
    CancelledReissue,
};

class FreshParentProbe final : public pineforge::source::PineStrategyHost {
public:
    FreshParentProbe(Cell cell, int parent_first_factor,
                     BookVariant variant = BookVariant::ExactPair,
                     bool pine_attachment = true)
        : cell_(cell), variant_(variant) {
        if (pine_attachment) attach_pine_execution_adapter();
        initial_capital_ = 1'000'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 1;
        process_orders_on_close_ = true;
        calc_on_order_fills_ = false;
        if (parent_first_factor >= 0) {
            set_syminfo_metadata(
                "flat_retained_child_fresh_parent_order",
                parent_first_factor ? 1.0 : 0.0);
        }
    }

    void on_source_bar(const Bar&) override {
        const bool is_long =
            cell_ == Cell::LongPre || cell_ == Cell::LongPost;
        const double child_stop = is_long ? 90.0 : 110.0;
        const double child_limit = is_long ? 130.0 : 70.0;
        if (bar_index_ == 0) {
            strategy_entry("E", is_long, kNaN,
                           is_long ? 130.0 : 70.0,
                           kNaN, "original parent",
                           variant_ == BookVariant::SharedOca ? "G" : "",
                           variant_ == BookVariant::SharedOca ? 1 : 0);
            if (variant_ != BookVariant::FreshChild
                && variant_ != BookVariant::PostCancelDoubleReissue) {
                strategy_exit("X", "E", child_limit, child_stop,
                              kNaN, kNaN, kNaN, 100.0,
                              "retained child");
            }
            if (variant_ == BookVariant::InterleavedThird
                || variant_ == BookVariant::InterleavedFourth) {
                strategy_entry("U", is_long, kNaN,
                               is_long ? 1'000.0 : 1.0,
                               1.0, "unrelated resting parent");
                if (variant_ == BookVariant::InterleavedFourth)
                    strategy_entry("V", is_long, kNaN,
                                   is_long ? 2'000.0 : 0.5,
                                   1.0, "fourth unrelated parent");
            } else if (variant_ == BookVariant::MultipleChildren) {
                strategy_exit("Y", "E", child_limit, child_stop,
                              kNaN, kNaN, kNaN, 100.0,
                              "second retained child");
            }
        } else if (bar_index_ == 1) {
            const auto& view = pending_intent_view();
            const bool waiting = variant_ != BookVariant::FreshChild
                && variant_ != BookVariant::PostCancelDoubleReissue;
            CHECK(pending_stop(view, "E", "", child_limit));
            CHECK(pending_stop(view, "X", "E", child_stop) == waiting);
            strategy_cancel("E");
            CHECK(!pending_stop(view, "E", "", child_limit));
            CHECK(pending_stop(view, "X", "E", child_stop) == waiting);
            if (variant_ == BookVariant::CancelledReissue)
                strategy_entry("E", is_long, kNaN, is_long ? 130.0 : 70.0);
            if (variant_ == BookVariant::RepeatedCancel
                || variant_ == BookVariant::CancelledReissue)
                strategy_cancel("E");
            if (variant_ == BookVariant::PostCancelDoubleReissue) {
                strategy_exit("X", "E", child_limit, child_stop,
                              kNaN, kNaN, kNaN, 100.0,
                              "post-cancel fresh child");
                strategy_entry("E", is_long, kNaN,
                               is_long ? 110.0 : 90.0,
                               kNaN, "fresh parent");
                strategy_exit("X", "E", child_limit, child_stop,
                              kNaN, kNaN, kNaN, 100.0,
                              "post-cancel reissued child");
            } else if (variant_ == BookVariant::FreshChild) {
                strategy_exit("X", "E", child_limit, child_stop,
                              kNaN, kNaN, kNaN, 100.0, "fresh child");
                strategy_entry("E", is_long, kNaN,
                               is_long ? 110.0 : 90.0,
                               kNaN, "fresh parent");
            } else {
                strategy_entry("E", is_long, kNaN,
                               is_long ? 110.0 : 90.0,
                               kNaN, "fresh parent",
                               variant_ == BookVariant::SharedOca ? "G" : "",
                               variant_ == BookVariant::SharedOca ? 1 : 0);
                if (variant_ == BookVariant::IncarnationGap) {
                    strategy_entry("U", is_long, kNaN,
                                   is_long ? 1'000.0 : 1.0, 1.0);
                    strategy_cancel("U");
                }
                strategy_exit("X", "E", child_limit, child_stop,
                              kNaN, kNaN, kNaN, 100.0,
                              "retained child", kNaN,
                              variant_ == BookVariant::ChildOca
                                  || variant_ == BookVariant::SharedOca ? "G" : "");
            }
            if (variant_ == BookVariant::MultipleChildren) {
                strategy_exit("Y", "E", child_limit, child_stop,
                              kNaN, kNaN, kNaN, 100.0,
                              "second retained child");
            }
            pending_book_size_on_reissue = view.size();
            CHECK(pending_stop(view, "E", "", is_long ? 110.0 : 90.0));
            CHECK(pending_stop(view, "X", "E", child_stop) == (variant_ != BookVariant::FreshChild));
        } else if (bar_index_ == 2) {
            position_seen_on_trigger_bar = signed_position_size();
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back(fill.request().label);
    }

    bool entry_then_exit() const { return fills == std::vector<std::string>{"E", "X"}; }
    std::vector<std::string> fills;
    int pending_book_size_on_reissue = -1;
    double position_seen_on_trigger_bar = kNaN;

private:
    Cell cell_;
    BookVariant variant_;
};

class CancelScopeProbe final : public pineforge::source::PineStrategyHost {
public:
    CancelScopeProbe() {
        process_orders_on_close_ = true;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("E", true, kNaN, 130.0, kNaN,
                           "cancelled parent");
            strategy_exit("X", "E", 130.0, 90.0,
                          kNaN, kNaN, kNaN, 100.0,
                          "surviving child");
            CHECK(pending_order_count() == 2);
            CHECK(pending_stop(pending_intent_view(), "E", "", 130.0));
            strategy_cancel("E");
            CHECK(pending_order_count() == 1);
            CHECK(pending_stop(pending_intent_view(), "X", "E", 90.0));
        } else if (bar_index_ == 1) {
            CHECK(pending_order_count() == 1);
            CHECK(pending_stop(pending_intent_view(), "X", "E", 90.0));
            strategy_entry("E", true, kNaN, 130.0, kNaN,
                           "later fresh parent");
            CHECK(pending_order_count() == 2);
            CHECK(pending_stop(pending_intent_view(), "E", "", 130.0));
            CHECK(pending_stop(pending_intent_view(), "X", "E", 90.0));
        }
    }
};

static Bar bar(double o, double h, double l, double c, int64_t ts) {
    return {o, h, l, c, 1'000.0, ts};
}

static void check_cell(Cell cell, bool is_long, bool pre_entry_touch) {
    RestingBracketProbe probe(cell);
    Bar bars[3] = {
        bar(100.0, 101.0, 99.0, 100.0, 900'000),
        // LongPre:  O->L->H->C, SL 90 before entry 110.
        // LongPost: O->H->L->C, entry 110 before SL 90.
        // ShortPre: O->H->L->C, SL 110 before entry 90.
        // ShortPost:O->L->H->C, entry 90 before SL 110.
        cell == Cell::LongPre
            ? bar(100.0, 120.0, 80.0, 105.0, 1'800'000)
            : cell == Cell::LongPost
                ? bar(100.0, 115.0, 80.0, 105.0, 1'800'000)
                : cell == Cell::ShortPre
                    ? bar(100.0, 115.0, 80.0, 95.0, 1'800'000)
                    : bar(100.0, 120.0, 85.0, 95.0, 1'800'000),
        is_long
            ? bar(105.0, 108.0, 85.0, 95.0, 2'700'000)
            : bar(95.0, 115.0, 90.0, 100.0, 2'700'000),
    };

    probe.run(bars, 3);

    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 1);
    if (probe.trade_count() != 1) return;
    const Trade& trade = probe.get_trade(0);
    CHECK(trade.is_long == is_long);
    CHECK(near(trade.entry_price, is_long ? 110.0 : 90.0));
    CHECK(near(trade.exit_price, is_long ? 90.0 : 110.0));
    CHECK(trade.entry_bar_index == 1);
    CHECK(trade.exit_bar_index == (pre_entry_touch ? 2 : 1));
}

static void check_fresh_parent_cell(Cell cell, bool is_long,
                                    bool pre_entry_touch,
                                    int parent_first_factor,
                                    BookVariant variant = BookVariant::ExactPair) {
    FreshParentProbe probe(cell, parent_first_factor, variant);
    Bar bars[4] = {
        bar(100.0, 101.0, 99.0, 100.0, 900'000),
        bar(100.0, 105.0, 95.0, 100.0, 1'800'000),
        cell == Cell::LongPre
            ? bar(100.0, 120.0, 80.0, 105.0, 2'700'000)
            : cell == Cell::LongPost
                ? bar(100.0, 115.0, 80.0, 105.0, 2'700'000)
                : cell == Cell::ShortPre
                    ? bar(100.0, 115.0, 80.0, 95.0, 2'700'000)
                    : bar(100.0, 120.0, 85.0, 95.0, 2'700'000),
        is_long
            ? bar(105.0, 108.0, 85.0, 95.0, 3'600'000)
            : bar(95.0, 115.0, 90.0, 100.0, 3'600'000),
    };

    probe.run(bars, 4);

    CHECK(probe.last_error().empty());
    // expectation corrected: 2 -> 1 for an exit called with no parent,
    // because it cannot wait for an entry that has not been sent yet.
    const bool covered = variant != BookVariant::FreshChild;
    const bool extra = variant == BookVariant::InterleavedThird
        || variant == BookVariant::MultipleChildren;
    CHECK(probe.pending_book_size_on_reissue == 1 + covered + extra);
    const double signed_open_qty = is_long ? 1.0 : -1.0;
    // expectation corrected: +/-1 -> 0 for a stop reached after entry,
    // because the close calculation sees both fills on the path.
    const double expected_visible_qty = covered && !pre_entry_touch ? 0.0 : signed_open_qty;
    CHECK(near(probe.position_seen_on_trigger_bar, expected_visible_qty));
    if (!covered) {
        CHECK(probe.fills == std::vector<std::string>{"E"});
        CHECK(probe.trade_count() == 0);
        CHECK(probe.live_position_size() == signed_open_qty);
        CHECK(probe.position_avg_price() == (is_long ? 110.0 : 90.0));
        return;
    }
    CHECK(probe.entry_then_exit());
    CHECK(probe.live_position_size() == 0.0);
    CHECK(probe.trade_count() == 1);
    if (probe.trade_count() != 1) return;
    const Trade& trade = probe.get_trade(0);
    CHECK(trade.entry_id == "E" && trade.exit_id == "X");
    CHECK(trade.qty == 1.0 && trade.exit_from_bracket);
    CHECK(trade.is_long == is_long);
    CHECK(near(trade.entry_price, is_long ? 110.0 : 90.0));
    CHECK(near(trade.exit_price, is_long ? 90.0 : 110.0));
    CHECK(trade.entry_bar_index == 2);
    CHECK(trade.exit_bar_index == (pre_entry_touch ? 3 : 2));
}

static void check_cancel_scope() {
    CancelScopeProbe probe;
    Bar bars[2] = {
        bar(100.0, 101.0, 99.0, 100.0, 900'000),
        bar(100.0, 101.0, 99.0, 100.0, 1'800'000),
    };
    probe.run(bars, 2);
    CHECK(probe.last_error().empty());
    CHECK(probe.pending_order_count() == 2);
    CHECK(probe.live_position_size() == 0.0);
    CHECK(probe.trade_count() == 0);
}

// Metadata is still part of the host's state. It cannot change which
// prices the exit sees after its parent has filled.
static void check_explicit_attachment_boundary() {
    const Bar bars[] = {
        bar(100,101,99,100,900000), bar(100,105,95,100,1800000),
        bar(100,115,80,105,2700000), bar(105,108,85,95,3600000),
    };
    const char* key = "flat_retained_child_fresh_parent_order";
    const double values[] = {0.0, -0.0, -1.0, kNaN,
        std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(), 0.5, 1.0};
    for (double value : values) {
        for (bool attached : {false, true}) {
            FreshParentProbe probe(Cell::LongPost, -1, BookVariant::ExactPair, attached);
            // Exercise the actual base/C transport, not a derived shadow setter.
            strategy_set_syminfo_metadata(static_cast<BacktestEngine*>(&probe), key, value);
            if (!attached) probe.enable_pine_intraday_cap(); // cap-only is not execution attachment
            probe.run(bars, 4);
            CHECK(probe.last_error().empty());
            CHECK(probe.position_seen_on_trigger_bar == 0.0);
            CHECK(probe.trade_count() == 1);
            CHECK(probe.entry_then_exit());
            if (probe.trade_count() == 1) {
                CHECK(near(probe.get_trade(0).entry_price, 110));
                CHECK(near(probe.get_trade(0).exit_price, 90));
                CHECK(probe.get_trade(0).exit_bar_index == 2);
            }
        }
    }
    FreshParentProbe bare(Cell::LongPost, -1, BookVariant::ExactPair, false);
    bare.run(bars, 4);
    CHECK(bare.last_error().empty());
    CHECK(bare.position_seen_on_trigger_bar == 0.0);
    CHECK(bare.trade_count() == 1 && bare.entry_then_exit());

    for (BookVariant variant : {BookVariant::InterleavedFourth,
             BookVariant::IncarnationGap, BookVariant::ChildOca, BookVariant::SharedOca}) {
        FreshParentProbe probe(Cell::LongPost, -1, variant);
        probe.run(bars, 4);
        CHECK(probe.last_error().empty());
        // A TradingView reading for groups sharing a name (rules 8 and 14). After cancelling E, the
        // strategy reissues the entry stop E and the limit and stop for exit X.
        // E's cancel group and X's reduce group share a name. E fills first,
        // then X's stop closes the position on the same bar.
        CHECK(probe.position_seen_on_trigger_bar == 0.0);
        CHECK(probe.pending_book_size_on_reissue ==
              (variant == BookVariant::InterleavedFourth ? 4 : 2));
        CHECK(probe.trade_count() == 1 && probe.entry_then_exit());
        if (probe.trade_count() == 1) {
            CHECK(near(probe.get_trade(0).entry_price, 110));
            CHECK(near(probe.get_trade(0).exit_price, 90));
            CHECK(probe.get_trade(0).entry_bar_index == 2);
            CHECK(probe.get_trade(0).exit_bar_index == 2);
        }
    }

    FreshParentProbe source(Cell::LongPost, -1, BookVariant::ExactPair, false);
    const auto native_hash = source.broker_state_hash();
    source.enable_pine_intraday_cap();
    const auto cap_hash = source.broker_state_hash();
    source.attach_pine_execution_adapter();
    CHECK(native_hash != cap_hash);
    CHECK(cap_hash != source.broker_state_hash()); // priority attachment has its own hash
    const auto attached_hash = source.broker_state_hash();
    source.set_syminfo_metadata(key, 0.0);
    CHECK(attached_hash != source.broker_state_hash());
    const auto before_reattach = source.broker_state_hash();
    source.attach_pine_execution_adapter(); // idempotent, must preserve off
    CHECK(source.broker_state_hash() == before_reattach);
    source.run(bars, 4);
    FreshParentProbe copy(Cell::LongPost, -1, BookVariant::ExactPair, false);
    copy.enable_pine_intraday_cap();
    copy.attach_pine_execution_adapter();
    copy.set_syminfo_metadata(key, 0.0);
    copy.run(bars, 4);
    CHECK(copy.broker_state_hash() == source.broker_state_hash());
    copy.run(nullptr, 0);
    const auto source_hash = source.broker_state_hash();
    copy.set_syminfo_metadata(key, 1.0);
    CHECK(source.broker_state_hash() == source_hash);
    copy.run(bars, 4);
    CHECK(copy.last_error().empty() && source.last_error().empty());
    CHECK(copy.position_seen_on_trigger_bar == 0.0);
    CHECK(source.position_seen_on_trigger_bar == 0.0);

    FreshParentProbe delayed(Cell::LongPost, 0, BookVariant::ExactPair, false);
    delayed.attach_pine_execution_adapter();
    delayed.run(bars, 4);
    CHECK(delayed.last_error().empty());
    CHECK(delayed.position_seen_on_trigger_bar == 0.0);
}

int main() {
    std::printf("pre-armed from_entry bracket path cursor\n");
    check_cell(Cell::LongPre, true, true);
    check_cell(Cell::LongPost, true, false);
    check_cell(Cell::ShortPre, false, true);
    check_cell(Cell::ShortPost, false, false);

    std::printf("retained child / fresh parent broker order\n");
    for (bool factor : {false, true}) {
        check_fresh_parent_cell(Cell::LongPre, true, true, factor);
        check_fresh_parent_cell(Cell::LongPost, true, false, factor);
        check_fresh_parent_cell(Cell::ShortPre, false, true, factor);
        check_fresh_parent_cell(Cell::ShortPost, false, false, factor);
    }
    check_fresh_parent_cell(Cell::LongPost, true, false,
                            /*production default=*/-1);
    check_fresh_parent_cell(Cell::ShortPost, false, false,
                            /*production default=*/-1);

    // Recorded on TradingView 2026-12-13, on both sides: with an exit waiting for the entry,
    // cancelling that entry twice in one calculation gives what one cancel gives, also when
    // the entry is sent again in between. The bar reaches the entry's stop and then the exit's
    // stop. Both fill there, and the calculation at the bar's close finds no position.
    std::printf("a second cancel changes nothing\n");
    check_fresh_parent_cell(Cell::LongPost, true, false, -1, BookVariant::RepeatedCancel);
    check_fresh_parent_cell(Cell::ShortPost, false, false, -1, BookVariant::RepeatedCancel);
    check_fresh_parent_cell(Cell::LongPost, true, false, -1, BookVariant::CancelledReissue);
    check_fresh_parent_cell(Cell::ShortPost, false, false, -1, BookVariant::CancelledReissue);

    std::printf("other orders and exits called before the new entry\n");
    for (bool is_long : {true, false}) {
        const auto cell = is_long ? Cell::LongPost : Cell::ShortPost;
        check_fresh_parent_cell(cell, is_long, false, true, BookVariant::InterleavedThird);
        check_fresh_parent_cell(cell, is_long, false, true, BookVariant::MultipleChildren);
        check_fresh_parent_cell(cell, is_long, false, true, BookVariant::FreshChild);
        check_fresh_parent_cell(cell, is_long, false, true, BookVariant::PostCancelDoubleReissue);
    }

    std::printf("cancel scope and attachment\n");
    check_cancel_scope();
    check_explicit_attachment_boundary();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
