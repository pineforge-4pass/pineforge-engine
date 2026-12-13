#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"
/*
 * A valid strategy.exit bracket can be armed before its from_entry MARKET
 * parent fills. When the parent opens at the next bar's open and that open has
 * already breached the retained stop, TradingView scratches the new position
 * at the same open. This applies to parents placed from true flat and to
 * opposite-side market reversals. Correctly-sided stops continue to walk the
 * remaining entry-bar path and fill at their level.
 *
 * The six cells mirror the clean-room TradingView probe
 * order-market-reversal-resting-bracket-gap-01 (A-F).
 *
 * The LIMIT-leg cells below pin finding 278 seed (b)
 * (the stale-exit probe, six tape events): on a
 * reversal fill bar TV still honors the STANDING prior-bar strategy.exit
 * whose levels were computed from the OLD (reversed-away) position's avg
 * price. A limit already marketable at the fill bar's open fills AT THE
 * OPEN — a duration-0 PnL-0 trade for the new position — and the re-priced
 * bracket issued at that bar's close governs afterwards. Equality with the
 * open is marketable (synthetic entry and exit both 25.00 on a later bar).
 *
 * Scope: these cells exercise exit ORDER lifecycle only (when a standing
 * strategy.exit may fill on its parent's fill bar). They do not touch the
 * reverted same-bar position_size visibility class, the #146 same-tick
 * close+reverse sequencing kernel, or ordinary non-reversal exit re-issues
 * (see the OngoingPositionReissue control).
 */

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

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

enum class Cell {
    FlatLongGap,
    FlatShortGap,
    ReversalLongGap,
    ReversalShortGap,
    ReversalLongPostOpen,
    ReversalShortPostOpen,
};

class PrearmedMarketBracketProbe final : public pineforge::source::PineStrategyHost {
public:
    explicit PrearmedMarketBracketProbe(Cell cell) : cell_(cell) {
        initial_capital_ = 100'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 1;
        process_orders_on_close_ = false;
        calc_on_order_fills_ = false;
    }

    double live_qty() const { return position_qty_; }
    bool is_flat() const { return position_side_ == PositionSide::FLAT; }

    void on_source_bar(const Bar&) override {
        const bool flat_parent = cell_ == Cell::FlatLongGap
                              || cell_ == Cell::FlatShortGap;
        const bool opens_long = cell_ == Cell::FlatLongGap
                             || cell_ == Cell::ReversalLongGap
                             || cell_ == Cell::ReversalLongPostOpen;

        if (flat_parent && bar_index_ == 0) {
            strategy_entry("E", opens_long, kNaN, kNaN, 1.0, "flat parent");
            strategy_exit("X", "E", opens_long ? 120.0 : 80.0,
                          /*stop=*/opens_long ? 105.0 : 95.0,
                          kNaN, kNaN, kNaN, 100.0, "prearmed gap");
            return;
        }

        if (!flat_parent && bar_index_ == 0) {
            strategy_entry("OLD", !opens_long, kNaN, kNaN, 1.0, "seed");
            return;
        }

        if (!flat_parent && bar_index_ == 1) {
            strategy_entry("E", opens_long, kNaN, kNaN, 1.0, "reverse parent");
            const bool post_open = cell_ == Cell::ReversalLongPostOpen
                                || cell_ == Cell::ReversalShortPostOpen;
            const double stop = opens_long
                ? (post_open ? 95.0 : 105.0)
                : (post_open ? 105.0 : 95.0);
            strategy_exit("X", "E", opens_long ? 120.0 : 80.0, stop,
                          kNaN, kNaN, kNaN, 100.0, "prearmed stop");
        }
    }

private:
    Cell cell_;
};

static Bar bar(int64_t ts, double o, double h, double l, double c) {
    return {o, h, l, c, 1'000.0, ts};
}

static void check_flat_gap(Cell cell, bool is_long) {
    PrearmedMarketBracketProbe probe(cell);
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 101.0, 99.0, 100.0),
        bar(2'000, 100.0, 102.0, 98.0, 100.0),
        bar(3'000, 100.0, 102.0, 98.0, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 1);
    if (probe.trade_count() != 1) return;
    const Trade& t = probe.get_trade(0);
    CHECK(t.is_long == is_long);
    CHECK(t.entry_bar_index == 1);
    CHECK(t.exit_bar_index == 1);
    CHECK(near(t.entry_price, 100.0));
    CHECK(near(t.exit_price, 100.0));
    CHECK(near(t.qty, 1.0));
    CHECK(near(t.pnl, 0.0));
    CHECK(t.exit_id == "X");
    CHECK(probe.is_flat());
    CHECK(near(probe.live_qty(), 0.0));
}

static void check_reversal(Cell cell, bool new_is_long, bool post_open) {
    PrearmedMarketBracketProbe probe(cell);
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 101.0, 99.0, 100.0),
        bar(2'000, 100.0, 101.0, 99.0, 100.0),
        // Gap cells have a wrong-side stop and must scratch at O=100. The
        // post-open controls have a correctly-sided stop at 95/105, crossed
        // later by L=90 or H=110 and filled at that level.
        bar(3'000, 100.0, 110.0, 90.0, 100.0),
        bar(4'000, 100.0, 110.0, 90.0, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 2);
    if (probe.trade_count() != 2) return;
    const Trade& old = probe.get_trade(0);
    const Trade& fresh = probe.get_trade(1);
    CHECK(old.is_long != new_is_long);
    CHECK(fresh.is_long == new_is_long);
    CHECK(fresh.entry_bar_index == 2);
    CHECK(fresh.exit_bar_index == 2);
    CHECK(near(fresh.entry_price, 100.0));
    CHECK(near(fresh.exit_price,
               post_open ? (new_is_long ? 95.0 : 105.0) : 100.0));
    CHECK(near(fresh.qty, 1.0));
    CHECK(near(fresh.pnl,
               post_open ? -5.0 : 0.0));
    CHECK(fresh.exit_id == "X");
    CHECK(probe.is_flat());
    CHECK(near(probe.live_qty(), 0.0));
}

// An exit for a part of its entry, called with the entry from flat. The price
// has passed one of its levels when the entry opens: the exit fills at that
// open. The rest stays open without an exit, because this exit has traded on
// the lot, although its level stays passed on the next bar.
struct PartialAtOpen {
    const char* name;
    bool buy;
    double units;
    double percent;
    double qty;           // NaN: the percentage decides
    double limit, stop;   // the open is 100
    double second;        // units of a second entry called after the first
    double part;          // what the exit takes
};

class PartialBracketAtOpen final : public pineforge::source::PineStrategyHost {
public:
    explicit PartialBracketAtOpen(const PartialAtOpen& row) : row_(row) {
        initial_capital_ = 100'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 3;
        set_syminfo_metadata("qty_step", 5e-10);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ != 0) return;
        strategy_entry("E", row_.buy, kNaN, kNaN, row_.units);
        if (row_.second > 0.0) strategy_entry("C", row_.buy, kNaN, kNaN, row_.second);
        strategy_exit("X", "E", row_.limit, row_.stop,
                      kNaN, kNaN, kNaN, row_.percent, "partial", row_.qty);
    }

    double live_qty() const { return position_qty_; }

private:
    const PartialAtOpen& row_;
};

static void check_partial_exit_fills_at_parent_open(const PartialAtOpen& row) {
    PartialBracketAtOpen probe(row);
    const int before = tests_failed;
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 101.0, 99.0, 100.0),
        bar(2'000, 100.0, 102.0, 98.0, 100.0),
        bar(3'000, 100.0, 102.0, 98.0, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 1);
    CHECK(near(probe.live_qty(), row.units + row.second - row.part));
    if (probe.trade_count() == 1) {
        const Trade& t = probe.get_trade(0);
        CHECK(t.is_long == row.buy);
        CHECK(t.entry_bar_index == 1);
        CHECK(t.exit_bar_index == 1);
        CHECK(near(t.entry_price, 100.0));
        CHECK(near(t.exit_price, 100.0));
        CHECK(near(t.qty, row.part));
        CHECK(t.exit_id == "X");
    }
    std::printf("%s %s\n", tests_failed == before ? "PASS" : "FAIL", row.name);
}

// A turn of two units with two exits for one unit each, all called in one
// calculation. The next open is past a level of both exits. The turn and both
// exits fill at that open, and the end is flat.
struct TurnWithTwoExits {
    const char* name;
    bool buy;             // the side of the new trade
    bool close_first;     // strategy.close of the old trade before the entry
    double first_limit, second_limit, stop;   // the open is 100
};

class TurnAtOpen final : public pineforge::source::PineStrategyHost {
public:
    explicit TurnAtOpen(const TurnWithTwoExits& row) : row_(row) {
        initial_capital_ = 100'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 1;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("OLD", !row_.buy, kNaN, kNaN, 3.0);
        if (bar_index_ != 1) return;
        if (row_.close_first) strategy_close("OLD");
        strategy_entry("E", row_.buy, kNaN, kNaN, 2.0);
        strategy_exit("X1", "E", row_.first_limit, row_.stop,
                      kNaN, kNaN, kNaN, 100.0, "first", 1.0);
        strategy_exit("X2", "E", row_.second_limit, row_.stop,
                      kNaN, kNaN, kNaN, 100.0, "second", 1.0);
    }

    double live_qty() const { return position_qty_; }

private:
    const TurnWithTwoExits& row_;
};

static void check_turn_fills_both_exits_at_open(const TurnWithTwoExits& row) {
    TurnAtOpen probe(row);
    const int before = tests_failed;
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 101.0, 99.0, 100.0),
        bar(2'000, 100.0, 101.0, 99.0, 100.0),
        bar(3'000, 100.0, 102.0, 98.0, 100.0),
        bar(4'000, 100.0, 102.0, 98.0, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(near(probe.live_qty(), 0.0));
    CHECK(probe.trade_count() == 3);
    if (probe.trade_count() == 3) {
        const Trade& old = probe.get_trade(0);
        CHECK(old.is_long != row.buy);
        CHECK(old.exit_bar_index == 2);
        CHECK(near(old.qty, 3.0));
        for (int i = 1; i < 3; ++i) {
            const Trade& t = probe.get_trade(i);
            CHECK(t.is_long == row.buy);
            CHECK(t.entry_bar_index == 2);
            CHECK(t.exit_bar_index == 2);
            CHECK(near(t.entry_price, 100.0));
            CHECK(near(t.exit_price, 100.0));
            CHECK(near(t.qty, 1.0));
            CHECK(t.exit_id == (i == 1 ? "X1" : "X2"));
        }
    }
    std::printf("%s %s\n", tests_failed == before ? "PASS" : "FAIL", row.name);
}

// Two turns recorded on TradingView, 2026-12-13, every call as in the
// recording. The exit of the new trade has its stop already passed at the open
// where the trade opens, and fills at that open. The level of "far" is never
// reached.
class RecordedTurn final : public pineforge::source::PineStrategyHost {
public:
    explicit RecordedTurn(bool to_long) : to_long_(to_long) {
        initial_capital_ = 100'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = to_long ? 2 : 3;
    }

    void on_source_bar(const Bar&) override {
        if (to_long_) {
            if (bar_index_ == 0) strategy_entry("B", false, kNaN, kNaN, 1.0);
            if (bar_index_ == 1) {
                strategy_entry("D", true, /*limit=*/90.0, kNaN, 1.0);
                strategy_exit("Y", "A", /*limit=*/110.0, kNaN,
                              kNaN, kNaN, kNaN, 100.0, "", 1.0);
            }
            if (bar_index_ == 2) {
                strategy_entry("A", true, kNaN, kNaN, 3.0);
                strategy_exit("X", "C", /*limit=*/103.0, kNaN);
                strategy_entry("D", true, kNaN, /*stop=*/110.0, 3.0);
                strategy_exit("X", "A", kNaN, /*stop=*/105.0);
            }
            return;
        }
        if (bar_index_ == 0) {
            strategy_entry("E", true, kNaN, kNaN, 5.0);
            strategy_entry("C", true, kNaN, kNaN, 4.0);
        }
        if (bar_index_ == 2) {
            strategy_exit("Y", "A", /*limit=*/103.0, /*stop=*/110.0,
                          kNaN, kNaN, kNaN, 100.0, "", 3.0);
            strategy_entry("A", false, /*limit=*/96.0, kNaN, 3.0);
            strategy_close_all();
            strategy_cancel("Q");
            strategy_entry("A", false, kNaN, kNaN, 2.0);
            strategy_exit("X", "A", /*limit=*/90.0, /*stop=*/96.0,
                          kNaN, kNaN, kNaN, 100.0, "", 1.0);
        }
    }

    double live_qty() const { return position_qty_; }
    bool is_long() const { return position_side_ == PositionSide::LONG; }

private:
    bool to_long_;
};

static void check_recorded_turn(bool to_long) {
    RecordedTurn probe(to_long);
    const int before = tests_failed;
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 101.0, 99.0, 100.0),
        bar(2'000, 100.0, 101.0, 99.0, 100.0),
        bar(3'000, 100.0, 101.0, 99.0, 100.0),
        bar(4'000, 100.0, 101.0, 99.0, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    const int held = to_long ? 1 : 2;   // trades open before the turn
    CHECK(probe.last_error().empty());
    CHECK(near(std::fabs(probe.live_qty()), to_long ? 0.0 : 1.0));
    if (!to_long) CHECK(!probe.is_long());
    CHECK(probe.trade_count() == held + 1);
    if (probe.trade_count() == held + 1) {
        for (int i = 0; i < held; ++i) {
            CHECK(probe.get_trade(i).is_long != to_long);
            CHECK(probe.get_trade(i).exit_bar_index == 3);
        }
        const Trade& t = probe.get_trade(held);
        CHECK(t.entry_id == "A" && t.exit_id == "X");
        CHECK(t.is_long == to_long);
        CHECK(t.entry_bar_index == 3 && t.exit_bar_index == 3);
        CHECK(near(t.entry_price, 100.0) && near(t.exit_price, 100.0));
        CHECK(near(t.qty, to_long ? 3.0 : 1.0));
    }
    std::printf("%s recorded turn to %s\n", tests_failed == before ? "PASS" : "FAIL",
                to_long ? "long" : "short");
}

// ── LIMIT-leg cells (finding 278 seed (b), the stale-exit probe) ──

enum class LimitCell {
    FlatLongLimit,        // flat parent, TP limit below the fill open
    FlatShortLimit,       // flat parent, TP limit above the fill open
    ReversalLongLimit,    // short→long reversal, stale old-avg TP below open
    ReversalShortLimit,   // long→short reversal, stale old-avg TP above open
    ReversalLongLimitEq,  // the stale-exit probe's equality shape: limit == open exactly
    ReversalLongLimitPostOpen,   // correctly-sided limit, fills later at level
    ReversalShortLimitPostOpen,  // correctly-sided limit, fills later at level
    ReversalDualMarketable,      // stop AND limit marketable: open scratch
};

class PrearmedLimitBracketProbe final : public pineforge::source::PineStrategyHost {
public:
    explicit PrearmedLimitBracketProbe(LimitCell cell) : cell_(cell) {
        initial_capital_ = 100'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 1;
        process_orders_on_close_ = false;
        calc_on_order_fills_ = false;
    }

    double live_qty() const { return position_qty_; }
    bool is_flat() const { return position_side_ == PositionSide::FLAT; }

    void on_source_bar(const Bar&) override {
        const bool flat_parent = cell_ == LimitCell::FlatLongLimit
                              || cell_ == LimitCell::FlatShortLimit;
        const bool opens_long = cell_ != LimitCell::FlatShortLimit
                             && cell_ != LimitCell::ReversalShortLimit
                             && cell_ != LimitCell::ReversalShortLimitPostOpen;

        double limit_px;
        double stop_px;
        switch (cell_) {
            case LimitCell::FlatLongLimit:
            case LimitCell::ReversalLongLimit:
                // Marketable at the O=100 fill open (open >= limit) with a
                // correctly-sided, non-gapped stop sibling.
                limit_px = 95.0;
                stop_px = 90.0;
                break;
            case LimitCell::FlatShortLimit:
            case LimitCell::ReversalShortLimit:
                limit_px = 105.0;
                stop_px = 110.0;
                break;
            case LimitCell::ReversalLongLimitEq:
                // Equality is marketable (the stale-exit probe: open == limit).
                limit_px = 100.0;
                stop_px = 90.0;
                break;
            case LimitCell::ReversalLongLimitPostOpen:
                limit_px = 110.0;   // above open: not marketable at open
                stop_px = 80.0;     // out of the bar's range: limit leg fills
                break;
            case LimitCell::ReversalShortLimitPostOpen:
                limit_px = 90.0;    // below open: not marketable at open
                stop_px = 120.0;    // out of the bar's range: limit leg fills
                break;
            case LimitCell::ReversalDualMarketable:
                limit_px = 95.0;    // marketable at open ...
                stop_px = 105.0;    // ... and the stop is gapped too
                break;
        }

        if (flat_parent && bar_index_ == 0) {
            strategy_entry("E", opens_long, kNaN, kNaN, 1.0, "flat parent");
            strategy_exit("X", "E", limit_px, stop_px,
                          kNaN, kNaN, kNaN, 100.0, "prearmed limit");
            return;
        }

        if (!flat_parent && bar_index_ == 0) {
            strategy_entry("OLD", !opens_long, kNaN, kNaN, 1.0, "seed");
            return;
        }

        if (!flat_parent && bar_index_ == 1) {
            strategy_entry("E", opens_long, kNaN, kNaN, 1.0, "reverse parent");
            strategy_exit("X", "E", limit_px, stop_px,
                          kNaN, kNaN, kNaN, 100.0, "stale old-avg bracket");
        }
    }

private:
    LimitCell cell_;
};

static void check_flat_limit_gap(LimitCell cell, bool is_long) {
    PrearmedLimitBracketProbe probe(cell);
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 101.0, 99.0, 100.0),
        bar(2'000, 100.0, 102.0, 98.0, 100.0),
        bar(3'000, 100.0, 102.0, 98.0, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 1);
    if (probe.trade_count() != 1) return;
    const Trade& t = probe.get_trade(0);
    CHECK(t.is_long == is_long);
    CHECK(t.entry_bar_index == 1);
    CHECK(t.exit_bar_index == 1);
    // Fill books at the OPEN (limit-or-better), not at the limit level.
    CHECK(near(t.entry_price, 100.0));
    CHECK(near(t.exit_price, 100.0));
    CHECK(near(t.qty, 1.0));
    CHECK(near(t.pnl, 0.0));
    CHECK(t.exit_id == "X");
    CHECK(probe.is_flat());
    CHECK(near(probe.live_qty(), 0.0));
}

static void check_reversal_limit(LimitCell cell, bool new_is_long,
                                 bool post_open) {
    PrearmedLimitBracketProbe probe(cell);
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 101.0, 99.0, 100.0),
        bar(2'000, 100.0, 101.0, 99.0, 100.0),
        // Marketable cells scratch at O=100 (duration-0, PnL-0). The
        // post-open controls carry a correctly-sided limit at 110/90,
        // touched later by H=110 / L=90 and filled at that level.
        bar(3'000, 100.0, 110.0, 90.0, 100.0),
        bar(4'000, 100.0, 110.0, 90.0, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 2);
    if (probe.trade_count() != 2) return;
    const Trade& old = probe.get_trade(0);
    const Trade& fresh = probe.get_trade(1);
    CHECK(old.is_long != new_is_long);
    CHECK(fresh.is_long == new_is_long);
    CHECK(fresh.entry_bar_index == 2);
    CHECK(fresh.exit_bar_index == 2);
    CHECK(near(fresh.entry_price, 100.0));
    CHECK(near(fresh.exit_price,
               post_open ? (new_is_long ? 110.0 : 90.0) : 100.0));
    CHECK(near(fresh.qty, 1.0));
    CHECK(near(fresh.pnl, post_open ? 10.0 : 0.0));
    CHECK(fresh.exit_id == "X");
    CHECK(probe.is_flat());
    CHECK(near(probe.live_qty(), 0.0));
}

// Dual-marketable bracket (stop gapped AND limit marketable at the open):
// scratches at the open like the single-leg cells. Pinned by
// a third-party strategy (OANDA:EURUSD 15m); a synthetic example is an
// entry and exit both at 2.00000 on the same opening point:
// duration 0, PnL 0. (Before that exemplar the cell held the entry bar and
// fired on the NEXT bar's open; see test_prearmed_bracket_fill_bar.cpp for
// the tape-shaped cells.)
static void check_reversal_dual_marketable_scratches_at_open() {
    PrearmedLimitBracketProbe probe(LimitCell::ReversalDualMarketable);
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 101.0, 99.0, 100.0),
        bar(2'000, 100.0, 101.0, 99.0, 100.0),
        bar(3'000, 100.0, 101.0, 99.0, 100.0),
        bar(4'000, 100.0, 101.0, 99.0, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 2);
    if (probe.trade_count() != 2) return;
    const Trade& fresh = probe.get_trade(1);
    CHECK(fresh.entry_bar_index == 2);
    CHECK(fresh.exit_bar_index == 2);   // the entry bar
    CHECK(near(fresh.entry_price, 100.0));
    CHECK(near(fresh.exit_price, 100.0));
    CHECK(near(fresh.pnl, 0.0));
}

// Ordinary non-reversal exit re-issue control: the position has been open
// since an EARLIER bar when a fresh strategy.exit with a marketable limit is
// issued. The prearmed oracle must not treat it as a parent-fill-bar scratch
// (position_open_bar_ gate): the exit fills on its ordinary next-bar
// resting-order path and the trade keeps its original entry bar.
class OngoingPositionReissue final : public pineforge::source::PineStrategyHost {
public:
    OngoingPositionReissue() {
        initial_capital_ = 100'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 1;
    }

    double live_qty() const { return position_qty_; }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("E", true, kNaN, kNaN, 1.0, "hold");
        } else if (bar_index_ == 2) {
            strategy_exit("X", "E", /*limit=*/99.0, kNaN,
                          kNaN, kNaN, kNaN, 100.0, "re-issue");
        }
    }
};

static void check_ongoing_position_reissue_keeps_entry() {
    OngoingPositionReissue probe;
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 100.5, 99.5, 100.0),
        bar(2'000, 100.0, 100.5, 99.5, 100.0),
        bar(3'000, 100.0, 100.5, 99.5, 100.0),
        bar(4'000, 100.0, 100.5, 99.5, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(probe.trade_count() == 1);
    if (probe.trade_count() != 1) return;
    const Trade& t = probe.get_trade(0);
    CHECK(t.entry_bar_index == 1);   // original entry preserved
    CHECK(t.exit_bar_index == 3);    // fills on the re-issue's next bar
    CHECK(near(t.entry_price, 100.0));
    CHECK(near(t.exit_price, 100.0));
    CHECK(near(probe.live_qty(), 0.0));
}

class MultipleFlatParents final : public pineforge::source::PineStrategyHost {
public:
    MultipleFlatParents() {
        initial_capital_ = 100'000.0;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        pyramiding_ = 2;
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ != 0) return;
        strategy_entry("E", true, kNaN, kNaN, 1.0);
        strategy_entry("F", true, kNaN, kNaN, 1.0);
        strategy_exit("X", "E", 120.0, 105.0,
                      kNaN, kNaN, kNaN, 100.0, "multi-parent");
    }

    double live_qty() const { return position_qty_; }
};

// Two entries of different ids open at one print that is already past the
// stop of an exit from one of them. Both entries fill, then the exit fills at
// that same open, and the other unit stays. Recorded on TradingView,
// 2026-12-13: both sides, either order of the entries, an exit from either.
static void check_multiple_market_parents_do_not_share_scratch() {
    MultipleFlatParents probe;
    std::vector<Bar> bars = {
        bar(1'000, 100.0, 101.0, 99.0, 100.0),
        bar(2'000, 100.0, 102.0, 98.0, 100.0),
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));

    CHECK(probe.last_error().empty());
    CHECK(near(probe.live_qty(), 1.0));
    CHECK(probe.trade_count() == 1);
    if (probe.trade_count() != 1) return;
    const Trade& t = probe.get_trade(0);
    CHECK(t.entry_bar_index == 1);
    CHECK(t.exit_bar_index == 1);
    CHECK(near(t.exit_price, 100.0));
    CHECK(near(t.qty, 1.0));
    CHECK(t.exit_id == "X");
}

struct FillBarBracket {
    const char* name;
    bool buy;
    double units, qty, tick, open, high, low, limit, stop, expected_price, expected_qty;
};

class RestingBracket final : public source::PineStrategyHost {
public:
    explicit RestingBracket(const FillBarBracket& row) : row(row) {
        configure_pine_strategy({});
        set_syminfo_mintick(row.tick);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("entry", row.buy, kNaN, kNaN, row.units);
        if (std::isnan(row.qty)) strategy_exit("exit", "entry", row.limit, row.stop);
        else strategy_exit("exit", "entry", row.limit, row.stop, kNaN, kNaN, kNaN, 100.0, {}, row.qty);
    }

private:
    const FillBarBracket& row;
};

static void check_resting_bracket(const FillBarBracket& row) {
    RestingBracket book(row);
    const int before = tests_failed;
    const Bar bars[] = {
        bar(1704067200000LL, row.open, row.open, row.open, row.open),
        bar(1704068100000LL, row.open, row.high, row.low, row.open),
    };
    book.run(bars, 2, "15", "15", false);
    if (!book.last_error().empty()) {
        std::printf("NOT COMPARED %s: expected normal completion, got %s\n", row.name, book.last_error().c_str());
        ++tests_failed;
        return;
    }
    const auto n = book.closed_trade_count();
    CHECK(n == 1);
    if (n != 1) {
        std::printf("NOT COMPARED %s trade fields: expected 1 closed trade, got %zu\n", row.name, n);
        return;
    }
    const auto trade = book.get_trade(0);
    CHECK(trade.entry_bar_index == 1 && trade.exit_bar_index == 1);
    CHECK(trade.entry_id == "entry" && trade.exit_id == "exit" && trade.is_long == row.buy);
    CHECK(near(trade.entry_price, row.open) && near(trade.exit_price, row.expected_price));
    CHECK(near(trade.qty, row.expected_qty));
    CHECK(near(book.live_position_size(), (row.buy ? 1 : -1) * (row.units - row.expected_qty)));
    std::printf("%s %s\n", tests_failed == before ? "PASS" : "FAIL", row.name);
}

int main() {
    std::printf("prearmed MARKET-parent bracket gap exits\n");

    check_flat_gap(Cell::FlatLongGap, true);
    check_flat_gap(Cell::FlatShortGap, false);
    check_reversal(Cell::ReversalLongGap, true, false);
    check_reversal(Cell::ReversalShortGap, false, false);
    check_reversal(Cell::ReversalLongPostOpen, true, true);
    check_reversal(Cell::ReversalShortPostOpen, false, true);
    const PartialAtOpen partial[] = {
        // Recorded on TradingView, 2026-12-13.
        {"half at a passed limit, long", true, 2, 50, kNaN, 97, 50, 0, 1},
        // Recorded on TradingView, 2026-12-13.
        {"half at a passed limit, short", false, 2, 50, kNaN, 103, 150, 0, 1},
        // Recorded on TradingView, 2026-12-13.
        {"half at a passed stop beside a second entry, long", true, 2, 50, kNaN, 150, 103, 1, 1},
        // Derived, not measured: recorded with longs.
        {"half at a passed stop beside a second entry, short", false, 2, 50, kNaN, 50, 97, 1, 1},
        // Derived, not measured: recorded with a percentage and a second entry.
        {"a number of units at a passed stop", true, 1, 100, 0.5, 120, 105, 0, 0.5},
        // Derived, not measured: recorded with a percentage.
        {"a number of units at a passed limit", true, 1, 100, 0.5, 95, 90, 0, 0.5},
        // Derived, not measured: a number just below the lot is a part too.
        {"nearly the whole lot at a passed stop", true, 1, 100, 0.9999999995, 120, 105, 0, 0.9999999995},
    };
    for (const auto& row : partial) check_partial_exit_fills_at_parent_open(row);
    const TurnWithTwoExits turns[] = {
        // Derived, not measured: the two recorded turns below have one exit for
        // the new trade, not two.
        {"turn to long, one stop passed for both exits", true, false, 120, 130, 105},
        {"turn to short, one stop passed for both exits", false, false, 80, 70, 95},
        {"close and turn to long, one stop passed for both exits", true, true, 120, 130, 105},
        {"close and turn to short, one stop passed for both exits", false, true, 80, 70, 95},
        {"turn to long, both limits passed", true, false, 97, 96, 50},
        {"turn to short, both limits passed", false, false, 103, 104, 150},
    };
    for (const auto& row : turns) check_turn_fills_both_exits_at_open(row);
    check_recorded_turn(true);
    check_recorded_turn(false);
    check_multiple_market_parents_do_not_share_scratch();

    // LIMIT-leg cells (finding 278 seed (b), the stale-exit probe).
    check_flat_limit_gap(LimitCell::FlatLongLimit, true);
    check_flat_limit_gap(LimitCell::FlatShortLimit, false);
    check_reversal_limit(LimitCell::ReversalLongLimit, true, false);
    check_reversal_limit(LimitCell::ReversalShortLimit, false, false);
    check_reversal_limit(LimitCell::ReversalLongLimitEq, true, false);
    check_reversal_limit(LimitCell::ReversalLongLimitPostOpen, true, true);
    check_reversal_limit(LimitCell::ReversalShortLimitPostOpen, false, true);
    check_reversal_dual_marketable_scratches_at_open();
    check_ongoing_position_reissue_keeps_entry();

    const FillBarBracket rows[] = {
        // measured on TradingView with owned scripts (2026-12-05)
        {"B1", true, 5, 2, 0.25, 100, 104, 99, 103, 97, 103, 2},
        // measured on TradingView with owned scripts (2026-12-05)
        {"B2", true, 9, 4, 0.125, 72, 72.5, 70, 73, 70.875, 70.875, 4},
    };
    for (const auto& row : rows) check_resting_bracket(row);

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
