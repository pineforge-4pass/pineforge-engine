// Refs #1053: with two lots held, a same-bar strategy.close(<one lot's id>)
// followed by an opposite strategy.entry closes the named lot by its own close,
// reverses only the remaining lot through the new entry, and opens the new
// entry's own quantity, for both process_orders_on_close true and false.
// TradingView's trade list (2026-12-02) shows the named lot closing by its
// own close order and the remaining lot closing by the opposite entry.
// The opposite entry opens at its own quantity.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1704067200000LL;
constexpr std::int64_t kStep = 900000LL;

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6; }

constexpr double pooc_turn_limit(bool lot_is_long) {
    return lot_is_long ? 203.25 : 196.75;
}

enum class Shape {
    CloseAndReverse,
    OppositeOnly,
    CloseOnly,
    CloseAllCancelledBeforePartialClose,
    ExplicitQtyPartialClose,
    LimitOppositeAfterPartialClose,
    FlattenedAndReopenedNewCycle,
    CloseEntriesRuleAny,
    SubLotQtyPartialClose,
    PercentPartialClose,
    SingleLotExplicitQtyWithAdd,
    MagnifierCoofCloseAndReverse,
    SecondLotByOrder,
    SecondLotByOrderDefaultQty,
    SecondLotByOrderDefaultQtyAlt,
    PoocAndCoof,
    PoocAndCoofRecalc,
    NextOpenCancelFlag,
    NextOpenCancelBeforeClose,
    NextOpenCancelUnplacedId,
    NextOpenCancelGoneExit,
    PoocCancelFlagPyr2,
    PoocCancelAfterTurn,
    CloseAllReopen,
    PercentOfEquitySizing,
    PoeDefaultExplicitFixedEntry,
    RestedLimitTurn,
    ReopenWithPendingRelativeExit,
    NextOpenKeepBracket,
    CashSizedUnequalLots,
    MagnifierCloseAndReverse,
};

enum class Schedule {
    PoocStaggered,
    NextOpenStaggered,
    NextOpenSameBarPair,
    NextOpenSameBarPairCoof,
};

bool is_same_bar_pair(Schedule s) {
    return s == Schedule::NextOpenSameBarPair || s == Schedule::NextOpenSameBarPairCoof;
}

struct ExpectedTrade {
    std::string entry_id;
    std::string exit_id;
    bool is_long;
    double qty;
    bool check_ids = true;
};

struct Case {
    const char* tag;
    const char* name;
    Schedule schedule;
    Shape shape;
    bool lot_is_long;
    double expected_after;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.calc_on_order_fills = false;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        switch (c.schedule) {
        case Schedule::PoocStaggered:
            cfg.initial_capital = 100000.0;
            cfg.pyramiding = 3;
            cfg.default_qty_value = 1.0;
            cfg.commission_type = static_cast<int>(CommissionType::PERCENT);
            cfg.process_orders_on_close = true;
            break;
        case Schedule::NextOpenStaggered:
            cfg.initial_capital = 100000.0;
            cfg.pyramiding = 3;
            cfg.default_qty_value = 1.0;
            cfg.commission_type = static_cast<int>(CommissionType::PERCENT);
            cfg.process_orders_on_close = false;
            break;
        case Schedule::NextOpenSameBarPair:
        case Schedule::NextOpenSameBarPairCoof:
            cfg.initial_capital = 10000.0;
            cfg.pyramiding = 2;
            cfg.default_qty_value = 2.0;
            cfg.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            cfg.process_orders_on_close = false;
            cfg.calc_on_order_fills = c.schedule == Schedule::NextOpenSameBarPairCoof;
            break;
        }
        cfg.close_entries_rule_any = c.shape == Shape::CloseEntriesRuleAny;
        if (c.shape == Shape::SecondLotByOrder
            || c.shape == Shape::SecondLotByOrderDefaultQty
            || c.shape == Shape::SecondLotByOrderDefaultQtyAlt) {
            cfg.pyramiding = 0;
        }
        if (c.shape == Shape::PoocAndCoof || c.shape == Shape::PoocAndCoofRecalc)
            cfg.calc_on_order_fills = true;
        if (c.shape == Shape::PercentOfEquitySizing
            || c.shape == Shape::PoeDefaultExplicitFixedEntry) {
            cfg.initial_capital = 10000.0;
            cfg.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            cfg.default_qty_value = 9.0;
        }
        if (c.shape == Shape::CashSizedUnequalLots) {
            cfg.default_qty_type = static_cast<int>(QtyType::CASH);
            cfg.default_qty_value = 790.0;
        }
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        if (c.shape == Shape::PercentOfEquitySizing) {
            set_syminfo_metadata("qty_step", 1.0);
        }
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const std::string tag(c_.tag);
        const bool lot_long = c_.lot_is_long;
        const bool opp_long = !lot_long;
        if (c_.schedule == Schedule::PoocStaggered) {
            if (i == 0 && !placed_base_) {
                placed_base_ = true;
                strategy_entry(tag + "-base", lot_long, kNaN, kNaN, 1.0);
                if (c_.shape == Shape::PoocCancelFlagPyr2
                    || c_.shape == Shape::PoocCancelAfterTurn) {
                    strategy_exit(tag + "-base-x", tag + "-base",
                                  lot_long ? 250.0 : 150.0, lot_long ? 150.0 : 250.0);
                }
            } else if (i == 1 && !placed_extra_
                       && c_.shape != Shape::FlattenedAndReopenedNewCycle
                       && c_.shape != Shape::ReopenWithPendingRelativeExit) {
                placed_extra_ = true;
                if (c_.shape == Shape::SecondLotByOrder
                    || c_.shape == Shape::SecondLotByOrderDefaultQty
                    || c_.shape == Shape::SecondLotByOrderDefaultQtyAlt) {
                    strategy_order(tag + "-extra", lot_long, 1.0);
                } else if (c_.shape == Shape::PoocAndCoofRecalc) {
                    // Rests past bar 1 close (199.0 long / 201.0 short) and fills
                    // at bar 2 open (198.0 / 202.0), triggering a fill recalculation.
                    strategy_entry(tag + "-extra", lot_long, lot_long ? 198.25 : 201.75, kNaN, 1.0);
                } else {
                    strategy_entry(tag + "-extra", lot_long, kNaN, kNaN, 1.0);
                }
            } else if (i == 2 && !acted_) {
                acted_ = true;
                pos_before = live_position_size();
                if (c_.shape == Shape::FlattenedAndReopenedNewCycle) {
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-reopen", lot_long, kNaN, kNaN, 1.0);
                    strategy_entry(tag + "-turn", opp_long, kNaN, kNaN, 1.0);
                } else if (c_.shape == Shape::ReopenWithPendingRelativeExit) {
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-reopen", lot_long, kNaN, kNaN, 1.0);
                    strategy_entry(tag + "-turn", opp_long, kNaN, kNaN, 1.0);
                    strategy_exit(tag + "-px", tag + "-turn", kNaN, kNaN, kNaN, kNaN, kNaN,
                                  100.0, {}, kNaN, {}, 100.0, 100.0);
                } else if (c_.shape == Shape::ExplicitQtyPartialClose) {
                    strategy_close(tag + "-base", "", 1.0);
                    strategy_entry(tag + "-turn", opp_long, kNaN, kNaN, 1.0);
                } else if (c_.shape == Shape::CloseAllCancelledBeforePartialClose) {
                    strategy_close_all();
                    strategy_cancel_all();
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::LimitOppositeAfterPartialClose) {
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-turn", opp_long, pooc_turn_limit(lot_long));
                } else if (c_.shape == Shape::SecondLotByOrderDefaultQty
                           || c_.shape == Shape::SecondLotByOrderDefaultQtyAlt) {
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::PoocCancelFlagPyr2) {
                    strategy_cancel(tag + "-base-x");
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-turn", opp_long, kNaN, kNaN, 1.0);
                } else if (c_.shape == Shape::PoocCancelAfterTurn) {
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-turn", opp_long);
                    strategy_cancel(tag + "-base-x");
                } else {
                    if (c_.shape != Shape::OppositeOnly) strategy_close(tag + "-base");
                    if (c_.shape != Shape::CloseOnly)
                        strategy_entry(tag + "-turn", opp_long, kNaN, kNaN, 1.0);
                }
            } else if (i == 3 && std::isnan(pos_after)) {
                pos_after = live_position_size();
                strategy_close_all();
            } else if (i == 4 && std::isnan(pos_final)) {
                strategy_cancel_all();
                pos_final = live_position_size();
            }
            return;
        }
        if (c_.schedule == Schedule::NextOpenStaggered) {
            if (i == 0) {
                if (c_.shape == Shape::PoeDefaultExplicitFixedEntry) {
                    strategy_entry(tag + "-base", lot_long, kNaN, kNaN, 1.0);
                } else {
                    strategy_entry(tag + "-base", lot_long);
                }
                if (c_.shape == Shape::NextOpenCancelFlag
                    || c_.shape == Shape::NextOpenKeepBracket
                    || c_.shape == Shape::NextOpenCancelBeforeClose
                    || c_.shape == Shape::NextOpenCancelUnplacedId
                    || c_.shape == Shape::NextOpenCancelGoneExit) {
                    strategy_exit(tag + "-base-x", tag + "-base",
                                  lot_long ? 250.0 : 150.0, lot_long ? 150.0 : 250.0);
                }
            } else if (i == 1 && c_.shape != Shape::CloseAllReopen
                       && c_.shape != Shape::FlattenedAndReopenedNewCycle) {
                if (c_.shape == Shape::PoeDefaultExplicitFixedEntry) {
                    strategy_entry(tag + "-extra", lot_long, kNaN, kNaN, 1.0);
                } else if (c_.shape == Shape::CashSizedUnequalLots) {
                    strategy_entry(tag + "-extra", lot_long, kNaN, kNaN, 2.0);
                } else {
                    strategy_entry(tag + "-extra", lot_long);
                }
            } else if (i == 2 && c_.shape == Shape::NextOpenCancelGoneExit) {
                strategy_cancel(tag + "-base-x");
            } else if (i == 3) {
                pos_before = live_position_size();
                if (c_.shape == Shape::CloseAllCancelledBeforePartialClose) {
                    strategy_close_all();
                    strategy_cancel_all();
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::ExplicitQtyPartialClose) {
                    strategy_close(tag + "-base", "", 1.0);
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::LimitOppositeAfterPartialClose) {
                    strategy_close(tag + "-base");
                    // Bar 4 opens at 204.0 with [203.5, 204.5], so 204.25 (short)
                    // and 203.75 (long) rest past the open close and fill intrabar.
                    strategy_entry(tag + "-turn", opp_long, opp_long ? 203.75 : 204.25);
                } else if (c_.shape == Shape::NextOpenCancelFlag) {
                    strategy_close(tag + "-base");
                    strategy_cancel(tag + "-base-x");
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::NextOpenCancelBeforeClose) {
                    strategy_cancel(tag + "-base-x");
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::NextOpenCancelUnplacedId) {
                    strategy_cancel(tag + "-base-x");
                    strategy_close(tag + "-base");
                    strategy_cancel(tag + "-unplaced");
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::NextOpenCancelGoneExit) {
                    strategy_close(tag + "-base");
                    strategy_cancel(tag + "-base-x");
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::CloseAllReopen) {
                    strategy_close_all();
                    strategy_entry(tag + "-reopen", lot_long);
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::FlattenedAndReopenedNewCycle) {
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-reopen", lot_long);
                    strategy_entry(tag + "-turn", opp_long);
                } else if (c_.shape == Shape::CashSizedUnequalLots) {
                    strategy_close(tag + "-extra");
                    strategy_entry(tag + "-turn", opp_long, kNaN, kNaN, 3.0);
                } else if (c_.shape == Shape::PoeDefaultExplicitFixedEntry) {
                    strategy_close(tag + "-base");
                    strategy_entry(tag + "-turn", opp_long, kNaN, kNaN, 1.0);
                } else if (c_.shape == Shape::RestedLimitTurn) {
                    strategy_close(tag + "-base");
                    // Bar 4 stays inside [203.5, 204.5] (long-first) or [195.5, 196.5]
                    // (short-first), so the limit rests until bar 5.
                    strategy_entry(tag + "-turn", opp_long, opp_long ? 194.75 : 205.25);
                } else {
                    if (c_.shape != Shape::OppositeOnly) strategy_close(tag + "-base");
                    if (c_.shape != Shape::CloseOnly) strategy_entry(tag + "-turn", opp_long);
                }
            } else if (i == 6) {
                pos_after = live_position_size();
                strategy_close_all();
            } else if (i == 7) {
                strategy_cancel_all();
            } else if (i == 8) {
                pos_final = live_position_size();
            }
            return;
        }
        if (i == 0) {
            if (c_.shape == Shape::SingleLotExplicitQtyWithAdd) {
                strategy_entry(tag + "-A", lot_long, kNaN, kNaN, 1.0);
            } else {
                strategy_entry(tag + "-A", lot_long);
                if (c_.shape != Shape::PercentPartialClose) strategy_entry(tag + "-B", lot_long);
            }
        } else if (i == 3) {
            pos_before = live_position_size();
            if (c_.shape == Shape::SubLotQtyPartialClose) {
                strategy_close(tag + "-A", "", 1.0);
                strategy_entry(tag + "-S", opp_long);
            } else if (c_.shape == Shape::PercentPartialClose) {
                strategy_close(tag + "-A", "", kNaN, 50.0);
                strategy_entry(tag + "-S", opp_long);
            } else if (c_.shape == Shape::SingleLotExplicitQtyWithAdd) {
                strategy_entry(tag + "-B", lot_long, kNaN, kNaN, 1.0);
                strategy_close(tag + "-A", "", 1.0);
                strategy_entry(tag + "-S", opp_long, kNaN, kNaN, 2.0);
            } else {
                if (c_.shape != Shape::OppositeOnly) strategy_close(tag + "-A");
                if (c_.shape != Shape::CloseOnly) strategy_entry(tag + "-S", opp_long);
            }
        } else if (i == 6) {
            pos_after = live_position_size();
            strategy_close_all();
        } else if (i == 8) {
            strategy_cancel_all();
            pos_final = live_position_size();
        }
    }

    const Case& c_;
    bool placed_base_ = false;
    bool placed_extra_ = false;
    bool acted_ = false;
    double pos_before = kNaN;
    double pos_after = kNaN;
    double pos_final = kNaN;
};

std::vector<ExpectedTrade> expected_trades_for(const Case& c) {
    const std::string tag(c.tag);
    const bool pair = is_same_bar_pair(c.schedule);
    const std::string first = tag + (pair ? "-A" : "-base");
    const std::string second = tag + (pair ? "-B" : "-extra");
    const std::string turn = tag + (pair ? "-S" : "-turn");
    const double opened_qty = c.shape == Shape::PercentOfEquitySizing ? 4.0 : (pair ? 2.0 : 1.0);
    const double lot_qty = c.shape == Shape::SingleLotExplicitQtyWithAdd ? 1.0 : opened_qty;
    switch (c.shape) {
    case Shape::CloseAndReverse:
    case Shape::MagnifierCloseAndReverse:
    case Shape::MagnifierCoofCloseAndReverse:
    case Shape::CloseEntriesRuleAny:
    case Shape::SingleLotExplicitQtyWithAdd:
    case Shape::NextOpenKeepBracket:
    case Shape::CloseAllCancelledBeforePartialClose:
    case Shape::ExplicitQtyPartialClose:
    case Shape::LimitOppositeAfterPartialClose:
    case Shape::RestedLimitTurn:
    case Shape::PercentOfEquitySizing:
    case Shape::PoeDefaultExplicitFixedEntry:
    case Shape::PoocAndCoof:
    case Shape::NextOpenCancelGoneExit:
    case Shape::NextOpenCancelBeforeClose:
    case Shape::NextOpenCancelUnplacedId:
    case Shape::SecondLotByOrder:
    case Shape::SecondLotByOrderDefaultQty:
    case Shape::SecondLotByOrderDefaultQtyAlt:
    case Shape::PoocCancelFlagPyr2:
    case Shape::PoocCancelAfterTurn:
        return {
            {first, "__close__" + first, c.lot_is_long, lot_qty},
            {second, turn, c.lot_is_long, lot_qty},
            {turn, "__close__", !c.lot_is_long, opened_qty},
        };
    case Shape::OppositeOnly:
        return {
            {first, turn, c.lot_is_long, lot_qty},
            {second, turn, c.lot_is_long, lot_qty},
            {turn, "__close__", !c.lot_is_long, lot_qty},
        };
    case Shape::CloseOnly:
        return {
            {first, "__close__" + first, c.lot_is_long, lot_qty},
            {second, "__close__", c.lot_is_long, lot_qty},
        };
    case Shape::FlattenedAndReopenedNewCycle:
        // Derived, not measured: at the next open the buy fills first,
        // whether it reopens the long or reverses the short.
        if (c.lot_is_long) {
            return {
                {first, "__close__" + first, c.lot_is_long, lot_qty},
                {tag + "-reopen", turn, c.lot_is_long, lot_qty},
                {turn, "__close__", !c.lot_is_long, lot_qty},
            };
        }
        // TradingView (2026-12-02) fills the long turn first, so the reopen closes it.
        return {
            {first, "__close__" + first, false, lot_qty},
            {turn, tag + "-reopen", true, lot_qty},
            {turn, "__close__", true, lot_qty},
        };
    case Shape::NextOpenCancelFlag:
        return {
            {first, "__close__" + first, c.lot_is_long, lot_qty},
            {second, turn, c.lot_is_long, lot_qty},
            {turn, "__close__", !c.lot_is_long, 2.0 * lot_qty},
        };
    case Shape::PoocAndCoofRecalc:
        return {
            {first, "__close__" + first, c.lot_is_long, lot_qty},
            {second, turn, c.lot_is_long, lot_qty},
        };
    case Shape::CloseAllReopen:
        return {
            {first, "__close__", c.lot_is_long, lot_qty},
            // Derived, not measured: the buy opens first and the sell takes one long.
            {c.lot_is_long ? tag + "-reopen" : turn, c.lot_is_long ? turn : tag + "-reopen", true, lot_qty},
            // Derived, not measured: the turn trades two, leaving one for the last close.
            {turn, "__close__", !c.lot_is_long, lot_qty},
        };
    case Shape::ReopenWithPendingRelativeExit:
        return {
            {first, "__close__" + first, c.lot_is_long, lot_qty},
            {turn, tag + "-reopen", !c.lot_is_long, lot_qty},
            {turn, tag + "-px", !c.lot_is_long, lot_qty},
        };
    case Shape::SubLotQtyPartialClose:
        return {
            {first, "__close__" + first, c.lot_is_long, 1.0},
            {first, turn, c.lot_is_long, 1.0},
            {second, turn, c.lot_is_long, lot_qty},
            {turn, "__close__", !c.lot_is_long, opened_qty},
        };
    case Shape::PercentPartialClose:
        return {
            {first, "__close__" + first, c.lot_is_long, 1.0},
            {first, turn, c.lot_is_long, 1.0},
            {turn, "__close__", !c.lot_is_long, opened_qty},
        };
    case Shape::CashSizedUnequalLots:
        return {
            {first, "__close__" + second, c.lot_is_long, 2.0},
            {first, turn, c.lot_is_long, 1.95},
            {second, turn, c.lot_is_long, 2.0},
            {turn, "__close__", !c.lot_is_long, 3.0},
        };
    }
    return {};
}

int run_case(const Case& c) {
    const int n_bars = c.schedule == Schedule::PoocStaggered ? 6 : 9;
    const bool pooc_limit = c.schedule == Schedule::PoocStaggered
        && c.shape == Shape::LimitOppositeAfterPartialClose;
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(n_bars));
    const double step = (((c.shape == Shape::RestedLimitTurn || pooc_limit) && !c.lot_is_long)
                         || c.shape == Shape::SecondLotByOrderDefaultQtyAlt
                         || (c.shape == Shape::PoocAndCoofRecalc && c.lot_is_long)) ? -1.0 : 1.0;
    for (int i = 0; i < n_bars; ++i) {
        // The cash entry is submitted and filled at a reference price of 200.
        const double p = c.shape == Shape::CashSizedUnequalLots && i == 1
            ? 200.0 : 200.0 + step * i;
        bars.push_back({p, p + 0.5, p - 0.5, p, 1000.0, kStart + i * kStep});
    }
    Host host(c);
    if (c.shape == Shape::MagnifierCoofCloseAndReverse
        || c.shape == Shape::MagnifierCloseAndReverse) {
        host.run(bars.data(), static_cast<int>(bars.size()), "", "", true, 4,
                 MagnifierDistribution::ENDPOINTS);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    }

    const double lot_qty = c.shape == Shape::PercentOfEquitySizing
        ? 4.0
        : (c.shape == Shape::SingleLotExplicitQtyWithAdd
               ? 1.0
               : (is_same_bar_pair(c.schedule) ? 2.0 : 1.0));
    const double held_lots = (c.shape == Shape::FlattenedAndReopenedNewCycle
                              || c.shape == Shape::ReopenWithPendingRelativeExit
                              || c.shape == Shape::CloseAllReopen
                              || c.shape == Shape::PercentPartialClose
                              || c.shape == Shape::SingleLotExplicitQtyWithAdd)
        ? 1.0
        : 2.0;
    const double held_qty = c.shape == Shape::CashSizedUnequalLots ? 5.95 : held_lots * lot_qty;
    const double expected_before = c.lot_is_long ? held_qty : -held_qty;
    if (!host.last_error().empty() || !near(host.pos_before, expected_before)
        || std::isnan(host.pos_after) || std::isnan(host.pos_final)) {
        std::fprintf(
            stderr,
            "NOT COMPARED %s %s: error='%s' pos_before=%g expected=%g pos_after=%g pos_final=%g\n",
            c.tag, c.name, host.last_error().c_str(), host.pos_before, expected_before,
            host.pos_after, host.pos_final);
        return 2;
    }

    const std::vector<ExpectedTrade> expected = expected_trades_for(c);
    bool ok = near(host.pos_after, c.expected_after)
        && near(host.pos_final, 0.0)
        && host.closed_trade_count() == expected.size();
    if (ok) {
        for (std::size_t idx = 0; idx < expected.size(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            const ExpectedTrade& want = expected[idx];
            const bool wrong_limit_price = pooc_limit
                && ((idx == 1 && !near(got.exit_price, pooc_turn_limit(c.lot_is_long)))
                    || (idx == 2 && !near(got.entry_price, pooc_turn_limit(c.lot_is_long))));
            if ((want.check_ids && (got.entry_id != want.entry_id || got.exit_id != want.exit_id))
                || got.is_long != want.is_long || !near(got.qty, want.qty) || wrong_limit_price) {
                ok = false;
                break;
            }
        }
    }
    std::printf("%s %s %s: pos_after=%g (expected %g) trades=%zu (expected %zu)\n",
                ok ? "PASS" : "FAIL", c.tag, c.name, host.pos_after, c.expected_after,
                host.closed_trade_count(), expected.size());
    if (!ok) {
        for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            std::printf("  got[%zu]: entry=%s exit=%s side=%s qty=%g\n", idx,
                        got.entry_id.c_str(), got.exit_id.c_str(),
                        got.is_long ? "long" : "short", got.qty);
            if (pooc_limit && (idx == 1 || idx == 2))
                std::printf("  got[%zu]: %s_price=%g (expected %g)\n", idx,
                            idx == 1 ? "exit" : "entry",
                            idx == 1 ? got.exit_price : got.entry_price,
                            pooc_turn_limit(c.lot_is_long));
        }
    }
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"g1", "pooc-close-then-reverse-long-to-short", Schedule::PoocStaggered, Shape::CloseAndReverse, true, -1.0},
        {"g2", "pooc-close-then-reverse-short-to-long", Schedule::PoocStaggered, Shape::CloseAndReverse, false, 1.0},
        {"gk1", "pooc-control-opposite-only-long-to-short", Schedule::PoocStaggered, Shape::OppositeOnly, true, -1.0},
        {"gk2", "pooc-control-opposite-only-short-to-long", Schedule::PoocStaggered, Shape::OppositeOnly, false, 1.0},
        {"gk3", "pooc-control-close-only-long", Schedule::PoocStaggered, Shape::CloseOnly, true, 1.0},
        {"gk4", "pooc-control-close-only-short", Schedule::PoocStaggered, Shape::CloseOnly, false, -1.0},
        {"x1", "next-open-close-then-reverse-long-to-short", Schedule::NextOpenStaggered, Shape::CloseAndReverse, true, -1.0},
        {"x2", "next-open-close-then-reverse-short-to-long", Schedule::NextOpenStaggered, Shape::CloseAndReverse, false, 1.0},
        {"xk1", "next-open-control-opposite-only-long-to-short", Schedule::NextOpenStaggered, Shape::OppositeOnly, true, -1.0},
        {"q1", "same-bar-pair-close-then-reverse-long-to-short", Schedule::NextOpenSameBarPair, Shape::CloseAndReverse, true, -2.0},
        {"q2", "same-bar-pair-close-then-reverse-short-to-long", Schedule::NextOpenSameBarPair, Shape::CloseAndReverse, false, 2.0},
        {"qk1", "same-bar-pair-control-opposite-only-long-to-short", Schedule::NextOpenSameBarPair, Shape::OppositeOnly, true, -2.0},
        {"qk2", "same-bar-pair-control-opposite-only-short-to-long", Schedule::NextOpenSameBarPair, Shape::OppositeOnly, false, 2.0},
        {"qk3", "same-bar-pair-control-close-only-long", Schedule::NextOpenSameBarPair, Shape::CloseOnly, true, 2.0},
        {"qk4", "same-bar-pair-control-close-only-short", Schedule::NextOpenSameBarPair, Shape::CloseOnly, false, -2.0},
        {"q1c", "same-bar-pair-coof-close-then-reverse-long-to-short", Schedule::NextOpenSameBarPairCoof, Shape::CloseAndReverse, true, -2.0},
        {"q2c", "same-bar-pair-coof-close-then-reverse-short-to-long", Schedule::NextOpenSameBarPairCoof, Shape::CloseAndReverse, false, 2.0},
        {"qk1c", "same-bar-pair-coof-control-opposite-only-long-to-short", Schedule::NextOpenSameBarPairCoof, Shape::OppositeOnly, true, -2.0},
        {"qk2c", "same-bar-pair-coof-control-opposite-only-short-to-long", Schedule::NextOpenSameBarPairCoof, Shape::OppositeOnly, false, 2.0},
        {"qk3c", "same-bar-pair-coof-control-close-only-long", Schedule::NextOpenSameBarPairCoof, Shape::CloseOnly, true, 2.0},
        {"qk4c", "same-bar-pair-coof-control-close-only-short", Schedule::NextOpenSameBarPairCoof, Shape::CloseOnly, false, -2.0},
        {"sc-reverse-to", "next-open-close-all-cancelled-before-partial-close-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::CloseAllCancelledBeforePartialClose, true, -1.0},
        {"sc-reverse-to-m", "next-open-close-all-cancelled-before-partial-close-short-to-long-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::CloseAllCancelledBeforePartialClose, false, 1.0},
        // Bar 2: cancel the close-all; closing base leaves 2 - 1 = 1 long.
        // The turn closes extra (1 - 1 = 0), opens 1 short, and the final close takes it.
        {"sc-reverse-to-pooc", "pooc-close-all-cancelled-before-partial-close-follows-tradingview",
         Schedule::PoocStaggered, Shape::CloseAllCancelledBeforePartialClose, true, -1.0},
        // Bar 2: cancel the close-all; closing base leaves -2 + 1 = -1 short.
        // The turn closes extra (-1 + 1 = 0), opens 1 long, and the final close takes it.
        {"sc-reverse-to-pooc-m", "pooc-close-all-cancelled-before-partial-close-short-to-long-follows-tradingview",
         Schedule::PoocStaggered, Shape::CloseAllCancelledBeforePartialClose, false, 1.0},
        {"sc-close-first", "next-open-explicit-qty-partial-close-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::ExplicitQtyPartialClose, true, -1.0},
        {"sc-close-first-m", "next-open-explicit-qty-partial-close-short-to-long-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::ExplicitQtyPartialClose, false, 1.0},
        {"sc-close-first-pooc", "pooc-explicit-qty-partial-close-follows-tradingview",
         Schedule::PoocStaggered, Shape::ExplicitQtyPartialClose, true, -1.0},
        {"sc-close-first-pooc-m", "pooc-explicit-qty-partial-close-short-to-long-follows-tradingview",
         Schedule::PoocStaggered, Shape::ExplicitQtyPartialClose, false, 1.0},
        {"sc-market-only", "next-open-limit-opposite-entry-after-partial-close-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::LimitOppositeAfterPartialClose, true, -1.0},
        {"sc-market-only-m", "next-open-limit-opposite-entry-after-partial-close-short-to-long-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::LimitOppositeAfterPartialClose, false, 1.0},
        // Bar 2 closes base at 202: 2 - 1 = 1 long. Bar 3 opens at 203 and
        // reaches 203.25; the limit closes extra and opens 1 short for the final close.
        {"sc-market-only-pooc", "pooc-limit-opposite-entry-after-partial-close-follows-tradingview",
         Schedule::PoocStaggered, Shape::LimitOppositeAfterPartialClose, true, -1.0},
        // Bar 2 closes base at 198: -2 + 1 = -1 short. Bar 3 opens at 197 and
        // reaches 196.75; the limit closes extra and opens 1 long for the final close.
        {"sc-market-only-pooc-m", "pooc-limit-opposite-entry-after-partial-close-short-to-long-follows-tradingview",
         Schedule::PoocStaggered, Shape::LimitOppositeAfterPartialClose, false, 1.0},
        {"sc-same-cycle", "pooc-flattened-and-reopened-new-cycle-follows-tradingview",
         Schedule::PoocStaggered, Shape::FlattenedAndReopenedNewCycle, true, -1.0},
        {"sc-same-cycle-m", "pooc-flattened-and-reopened-new-cycle-short-to-long-follows-tradingview",
         Schedule::PoocStaggered, Shape::FlattenedAndReopenedNewCycle, false, 1.0},
        // Bar 4: close 1 base (1 - 1 = 0); reopen 1 long. The turn closes
        // that 1 long and opens 1 short for the final close.
        {"sc-same-cycle-next-open", "next-open-flattened-and-reopened-new-cycle-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::FlattenedAndReopenedNewCycle, true, -1.0},
        // Bar 4: the close ends the 1 short. The turn fills first and opens 2 long;
        // the reopen closes 1 of them, and the final close takes the other.
        {"sc-same-cycle-next-open-m", "next-open-flattened-and-reopened-new-cycle-short-to-long-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::FlattenedAndReopenedNewCycle, false, 1.0},
        // Base is 790 / 200 = 3.95 long; extra adds 2. On bar 4 the close of
        // extra takes 2 from base, leaving 1.95 + 2. The turn closes both at
        // those quantities and opens 3 short for the final close.
        {"sc-cash-unequal", "next-open-unequal-cash-sized-lots-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::CashSizedUnequalLots, true, -3.0},
        // Base is 790 / 200 = 3.95 short; extra adds 2 short. On bar 4 the close
        // of extra takes 2 from base, leaving -1.95 - 2. The turn closes both
        // at those quantities and opens 3 long for the final close.
        {"sc-cash-unequal-m", "next-open-unequal-cash-sized-lots-short-to-long-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::CashSizedUnequalLots, false, 3.0},
        // With the magnifier on, bar 4 still closes base (2 - 1 = 1).
        // The turn closes extra and opens 1 short for the final close.
        {"sc-magnifier", "next-open-close-then-reverse-with-magnifier-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::MagnifierCloseAndReverse, true, -1.0},
        // Derived, not measured: closing the named lot leaves one of two longs, so selling two opens one short.
        // The same calls with other sizes were measured on TradingView (2026-12-12).
        {"nr-any", "any-closes-base-then-reverses-extra",
         Schedule::NextOpenStaggered, Shape::CloseEntriesRuleAny, true, -1.0},
        // Derived, not measured: closing one of four leaves one in A and two in B, so selling five opens two short.
        // The sizing rule was measured on TradingView (2026-12-12).
        {"nr-subqty", "partial-close-by-qty-then-reverse-both-lots",
         Schedule::NextOpenSameBarPair, Shape::SubLotQtyPartialClose, true, -2.0},
        // Measured on TradingView (2026-12-12): the close takes half of two.
        // The sell of three takes the other one and opens two short.
        {"nr-pct", "half-close-then-sell-three-to-open-two-short",
         Schedule::NextOpenSameBarPair, Shape::PercentPartialClose, true, -2.0},
        // Derived, not measured: adding one in B and closing A leaves 1 + 1 - 1 = 1 long.
        // The sell of three closes B and opens two short.
        {"nr-single-qty", "add-before-explicit-close-then-reverse-the-add",
         Schedule::NextOpenSameBarPairCoof, Shape::SingleLotExplicitQtyWithAdd, true, -2.0},
        // Derived, not measured: closing A takes two of four units out of the projection.
        // The sell of four closes B's two and opens two short.
        {"nr-mag-coof", "magnifier-coof-close-first-lot-then-reverse-second",
         Schedule::NextOpenSameBarPairCoof, Shape::MagnifierCoofCloseAndReverse, true, -2.0},
        // TradingView reading (#1155, 2026-12-08): the explicit-qty turn closes the order lot and
        // opens its own unit, as the default quantity does
        {"nr-order-lot", "second-lot-by-order-follows-tradingview",
         Schedule::PoocStaggered, Shape::SecondLotByOrder, true, -1.0},
        {"nr-order-lot-m", "second-lot-by-order-short-to-long-follows-tradingview",
         Schedule::PoocStaggered, Shape::SecondLotByOrder, false, 1.0},
        // Main reverses here (-1/+1, 3 trades): the close executes at once under
        // process_orders_on_close, so no close precedes the turn (measured on main too).
        {"nr-pooc-coof", "pooc-and-coof-not-read-keeps-main",
         Schedule::PoocStaggered, Shape::PoocAndCoof, true, -1.0},
        {"nr-pooc-coof-m", "pooc-and-coof-short-to-long-not-read-keeps-main",
         Schedule::PoocStaggered, Shape::PoocAndCoof, false, 1.0},
        // scope pin: not read by TradingView; kept as today
        // Prior engine (e500569e) ends flat (0, 2 trades) when close and opposite
        // entry run inside a fill recalculation under process_orders_on_close:
        // bar 2 open fill schedules recalculation (src/source/pine_scheduler_native.cpp:885-912,
        // 999-1046), coof_recalc_active_ disables pooc_immediate_fifo so the close stays
        // pending (src/source/pine_adapter.cpp:11949-11953), place_entry marks
        // projection_after_close and stages the turn behind the close (:8426-8442,
        // :9192-9243, :10180-10183), on_applied releases and executes the turn after
        // the close fills (:27880-28022), and opposite_opening_shape returns Transact
        // (:18962, :19023-19065).
        {"nr-pooc-coof-recalc", "pooc-and-coof-recalc-not-read-keeps-main",
         Schedule::PoocStaggered, Shape::PoocAndCoofRecalc, true, 0.0},
        {"nr-pooc-coof-recalc-m", "pooc-and-coof-recalc-short-to-long-not-read-keeps-main",
         Schedule::PoocStaggered, Shape::PoocAndCoofRecalc, false, 0.0},
        // TradingView reading (2026-12-02): cancelling the bracket after the close sizes the turn against the book before the close.
        {"nr-cancel-flag", "next-open-cancel-flag-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::NextOpenCancelFlag, true, -2.0},
        {"nr-cancel-flag-m", "next-open-cancel-flag-short-to-long-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::NextOpenCancelFlag, false, 2.0},
        // TradingView reading (#1167, 2026-12-02): with the bracket kept, the turn closes the extra lot and opens one opposite lot.
        {"nr-keep-bracket", "next-open-close-then-reverse-bracket-kept-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::NextOpenKeepBracket, true, -1.0},
        {"nr-keep-bracket-m", "next-open-close-then-reverse-bracket-kept-short-to-long-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::NextOpenKeepBracket, false, 1.0},
        // Derived, not measured: base + reopen minus close and turn = 1 + 1 - 1 - 2.
        {"nr-close-all", "close-all-reopen-not-read-keeps-main",
         Schedule::NextOpenStaggered, Shape::CloseAllReopen, true, -1.0},
        // Derived, not measured: base + close + turn minus reopen = -1 + 1 + 2 - 1.
        {"nr-close-all-m", "close-all-reopen-short-to-long-not-read-keeps-main",
         Schedule::NextOpenStaggered, Shape::CloseAllReopen, false, 1.0},
        // Derived, not measured: nine percent of equity gives each entry a size of four whole units.
        // Closing four of eight leaves four, so the turn trades eight and opens four.
        {"nr-poe", "percent-of-equity-close-four-then-reverse-to-short",
         Schedule::NextOpenStaggered, Shape::PercentOfEquitySizing, true, -4.0},
        {"nr-poe-m", "percent-of-equity-close-four-then-reverse-to-long",
         Schedule::NextOpenStaggered, Shape::PercentOfEquitySizing, false, 4.0},
        // Derived, not measured: the close leaves one of two units in the projection.
        // The limit keeps its size of two while it waits, then closes one and opens one.
        {"nr-rested-limit", "resting-limit-closes-extra-and-opens-short",
         Schedule::NextOpenStaggered, Shape::RestedLimitTurn, true, -1.0},
        {"nr-rested-limit-m", "resting-limit-closes-extra-and-opens-long",
         Schedule::NextOpenStaggered, Shape::RestedLimitTurn, false, 1.0},
        // Derived, not measured: the base's own close fills first, leaving one for the turn of two.
        // The one-unit position measured on TradingView (2026-12-02) stays the same.
        {"a1-order-default", "default-turn-closes-order-lot-and-opens-short",
         Schedule::PoocStaggered, Shape::SecondLotByOrderDefaultQty, true, -1.0},
        {"a1-order-default-m", "default-turn-closes-order-lot-and-opens-long",
         Schedule::PoocStaggered, Shape::SecondLotByOrderDefaultQty, false, 1.0},
        // Derived, not measured: the base's own close fills first, leaving one for the turn of two.
        // The one-unit position measured on TradingView (2026-12-02) stays the same on falling prices.
        {"a1-order-default-alt", "falling-feed-default-turn-closes-order-lot-and-opens-short",
         Schedule::PoocStaggered, Shape::SecondLotByOrderDefaultQtyAlt, true, -1.0},
        {"a1-order-default-alt-m", "falling-feed-default-turn-closes-order-lot-and-opens-long",
         Schedule::PoocStaggered, Shape::SecondLotByOrderDefaultQtyAlt, false, 1.0},
        // Derived, not measured: after the bracket is cancelled, the close takes one of two units,
        // so the turn trades two and opens one. The rule was measured on TradingView (2026-12-12).
        {"nr-pooc-cancel-pyr2", "pooc-cancel-before-close-then-reverse-to-short",
         Schedule::PoocStaggered, Shape::PoocCancelFlagPyr2, true, -1.0},
        {"nr-pooc-cancel-pyr2-m", "pooc-cancel-before-close-then-reverse-to-long",
         Schedule::PoocStaggered, Shape::PoocCancelFlagPyr2, false, 1.0},
        // Derived, not measured as one case, from two TradingView readings (2026-12-12, 2026-12-13):
        // a cancel sent after the turn leaves the turn's size, and a close is withdrawn only by a
        // cancel of its own id or by cancel_all. The close takes base, then the turn trades two.
        {"nr-pooc-cancel-after-turn", "pooc-cancel-after-turn-keeps-the-close",
         Schedule::PoocStaggered, Shape::PoocCancelAfterTurn, true, -1.0},
        {"nr-pooc-cancel-after-turn-m", "pooc-cancel-after-turn-short-to-long-keeps-the-close",
         Schedule::PoocStaggered, Shape::PoocCancelAfterTurn, false, 1.0},
        // Derived, not measured: cancelling first leaves the close to take one of two units,
        // so the turn trades two and opens one. The rule was measured on TradingView (2026-12-12).
        {"nr-cancel-before-close", "next-open-cancel-before-close-then-reverse-to-short",
         Schedule::NextOpenStaggered, Shape::NextOpenCancelBeforeClose, true, -1.0},
        {"nr-cancel-before-close-m", "next-open-cancel-before-close-then-reverse-to-long",
         Schedule::NextOpenStaggered, Shape::NextOpenCancelBeforeClose, false, 1.0},
        // Derived, not measured: a cancel that finds no order changes nothing.
        // The close leaves one of two units, so the turn trades two and opens one.
        {"nr-cancel-unplaced-id", "cancel-unused-id-keeps-close-then-reverse-to-short",
         Schedule::NextOpenStaggered, Shape::NextOpenCancelUnplacedId, true, -1.0},
        {"nr-cancel-unplaced-id-m", "cancel-unused-id-keeps-close-then-reverse-to-long",
         Schedule::NextOpenStaggered, Shape::NextOpenCancelUnplacedId, false, 1.0},
        // scope pin: not read; a cancel that matches no exit cancelled with this bar's close must not change the result
        {"nr-cancel-gone-exit", "next-open-cancel-gone-exit-does-not-carry",
         Schedule::NextOpenStaggered, Shape::NextOpenCancelGoneExit, true, -1.0},
        {"nr-cancel-gone-exit-m", "next-open-cancel-gone-exit-short-to-long-does-not-carry",
         Schedule::NextOpenStaggered, Shape::NextOpenCancelGoneExit, false, 1.0},
        // Explicit fixed entry qty on a percent_of_equity strategy follows the read rule.
        {"sc-poe-default-fixed-entry", "poe-default-explicit-fixed-entry-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::PoeDefaultExplicitFixedEntry, true, -1.0},
        {"sc-poe-default-fixed-entry-m", "poe-default-explicit-fixed-entry-short-to-long-follows-tradingview",
         Schedule::NextOpenStaggered, Shape::PoeDefaultExplicitFixedEntry, false, 1.0},
        // Derived, not measured: after the base closes, the buy fills before the reopen and opens two long.
        // The reopen sells one and the relative exit takes the last one at the next open.
        {"nr-reopen-rel-exit", "pooc-reopen-and-relative-exit-each-close-one-long",
         Schedule::PoocStaggered, Shape::ReopenWithPendingRelativeExit, false, 0.0},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
