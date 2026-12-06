// Issue #1141: under process_orders_on_close with pyramiding=1, a stop entry
// submitted while the same-direction position (or an earlier same-bar market
// entry on that side) already fills the pyramiding allowance must never fill
// after a later market or limit reversal, with or without the bar magnifier,
// and its bound exit must never act. When pyramiding=2 leaves room for the
// stop entry, it fills (boundary rows w1/w2).
// TradingView readings (pineforge-engine#1141): a first round (r1, r2, rk1,
// rk2) and a second round (u1, u2, uk1, uk2,
// r1, r2, rk1, rk2, w1, w2).
// With process_orders_on_close=false the same stop entry never fills either, every fill one bar later (x1/x2); at pyramiding=2 it fills (y1/y2).
// Setup form follows tests/test_reversal_exit_owner_gate.cpp:201-215.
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
constexpr double kCapital = 1000000.0;
constexpr double kTick = 0.01;
constexpr double kStopDistance = 8.0;
constexpr double kLossTicks = 400.0;
constexpr double kLossDistance = kLossTicks * kTick;
constexpr std::int64_t kStart = 1775088000000LL; // 2026-04-02 00:00 UTC
constexpr std::int64_t kStep = 900000LL;         // 15m bars

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6; }

Bar mk(int i, double o, double h, double l, double cl) {
    return Bar{o, h, l, cl, 1000.0, kStart + static_cast<std::int64_t>(i) * kStep};
}

struct ExpectedTrade {
    std::string entry_id;
    std::string exit_id;
    bool is_long;
    double qty;
    int entry_bar;
    int exit_bar;
    double entry_price;
    double exit_price;
    bool exit_from_bracket;
};

enum class Shape {
    MarketReversalNextBarStop,
    MarketReversalSameBarStop,
    FlatStopControl,
    LimitReversalSameBarStop,
    MarketReversalMultipleOppositeEntries,
    UnreversedOppositePosition,
    MarketReversalPyr2AtCap,
    CoplacedWhileHoldingEntry,
    CoplacedWhileHoldingOrder,
    LimitReversalCloseAllHeldBar,
    Margin0CoplacedCloseThenStop,
    StopReversalNextBarStop,
    MarketReversalStopExitAfterReversal,
};

struct Case {
    const char* tag;
    const char* name;
    Shape shape;
    bool stop_is_long;
    bool with_stop;
    bool expect_stop_fill;
    bool use_bar_magnifier;
    int pyramiding;
    double initial_capital;
    double default_qty_value;
    double commission_value;
    double margin_long;
    double margin_short;
    double base_price;
    double stop_distance;
    double limit_price;
    double stop_price;
    double firing_extreme;
    double close_price;
    double expected_pos_before_close_all;
    const char* stop_oca_name = "";
    int stop_oca_type = 0;
    const char* held_oca_name = "";
    int held_oca_type = 0;
    bool bind_reversal_exit = false;
    bool process_orders_on_close = true;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig config;
        config.initial_capital = c_.initial_capital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = c_.default_qty_value;
        config.pyramiding = c_.pyramiding;
        config.process_orders_on_close = c_.process_orders_on_close;
        config.calc_on_order_fills = false;
        config.margin_long = c_.margin_long;
        config.margin_short = c_.margin_short;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = c_.commission_value;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(kTick);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == previous_) return;
        previous_ = i;
        const std::string tag = c_.tag;
        const double dir = c_.stop_is_long ? 1.0 : -1.0;
        const double stop_px = c_.base_price + dir * c_.stop_distance;

        if (c_.shape == Shape::MarketReversalNextBarStop) {
            if (i == 0) {
                strategy_entry(tag + "-held", c_.stop_is_long, kNaN, kNaN, c_.default_qty_value);
            } else if (i == 1) {
                pos_at_stop = live_position_size();
                if (c_.stop_oca_name[0] != '\0') {
                    strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px,
                                   c_.default_qty_value, {}, c_.stop_oca_name, c_.stop_oca_type);
                } else {
                    strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px, c_.default_qty_value);
                }
                strategy_exit(tag + "-x", tag + "-stop", kNaN, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, kNaN, {}, kNaN, kLossTicks);
            } else if (i == 2) {
                strategy_entry(tag + "-rev", !c_.stop_is_long, kNaN, kNaN, c_.default_qty_value);
            } else if (i == 4) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 5) {
                pos_final = live_position_size();
            }
            return;
        }

        if (c_.shape == Shape::MarketReversalSameBarStop) {
            if (i == 0) {
                pos_at_stop = live_position_size();
                if (c_.held_oca_name[0] != '\0') {
                    strategy_entry(tag + "-held", c_.stop_is_long, kNaN, kNaN, kNaN, {},
                                   c_.held_oca_name, c_.held_oca_type);
                } else {
                    strategy_entry(tag + "-held", c_.stop_is_long);
                }
                strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px);
                strategy_exit(tag + "-x", tag + "-stop", kNaN, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, kNaN, {}, kNaN, kLossTicks);
            } else if (i == 1) {
                pos_after_held = live_position_size();
                strategy_entry(tag + "-rev", !c_.stop_is_long);
            } else if (i == 3) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 4) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (c_.shape == Shape::MarketReversalMultipleOppositeEntries) {
            if (i == 0) {
                strategy_entry(tag + "-held", c_.stop_is_long);
            } else if (i == 1) {
                pos_at_stop = live_position_size();
                strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px);
                strategy_exit(tag + "-x", tag + "-stop", kNaN, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, kNaN, {}, kNaN, kLossTicks);
            } else if (i == 2) {
                strategy_entry(tag + "-rev1", !c_.stop_is_long);
            } else if (i == 3) {
                strategy_entry(tag + "-back", c_.stop_is_long);
            } else if (i == 4) {
                strategy_entry(tag + "-rev2", !c_.stop_is_long);
            } else if (i == 6) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 7) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (c_.shape == Shape::UnreversedOppositePosition) {
            if (i == 0) {
                strategy_entry(tag + "-held", c_.stop_is_long);
            } else if (i == 1) {
                pos_at_stop = live_position_size();
                strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px);
                const double tp_px = c_.base_price + dir * 2.0;
                strategy_exit(tag + "-tp", tag + "-held", tp_px, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, kNaN, {}, kNaN, kNaN);
            } else if (i == 2) {
                pos_after_held = live_position_size();
                strategy_entry(tag + "-opp", !c_.stop_is_long);
            } else if (i == 4) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 5) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (c_.shape == Shape::MarketReversalPyr2AtCap) {
            if (i == 0) {
                strategy_entry(tag + "-held1", c_.stop_is_long);
            } else if (i == 1) {
                strategy_entry(tag + "-held2", c_.stop_is_long);
            } else if (i == 2) {
                pos_at_stop = live_position_size();
                strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px);
                strategy_exit(tag + "-x", tag + "-stop", kNaN, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, kNaN, {}, kNaN, kLossTicks);
            } else if (i == 3) {
                strategy_entry(tag + "-rev", !c_.stop_is_long);
            } else if (i == 5) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 6) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (c_.shape == Shape::CoplacedWhileHoldingEntry
            || c_.shape == Shape::CoplacedWhileHoldingOrder) {
            if (i == 0) {
                if (c_.shape == Shape::CoplacedWhileHoldingOrder) {
                    strategy_order(tag + "-o", !c_.stop_is_long, c_.default_qty_value,
                                   kNaN, kNaN, {}, 0);
                } else {
                    strategy_entry(tag + "-pre", !c_.stop_is_long);
                }
            } else if (i == 1) {
                pos_at_stop = live_position_size();
                strategy_entry(tag + "-held", c_.stop_is_long);
                strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px);
                strategy_exit(tag + "-x", tag + "-stop", kNaN, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, kNaN, {}, kNaN, kLossTicks);
            } else if (i == 2) {
                pos_after_held = live_position_size();
                strategy_entry(tag + "-rev", !c_.stop_is_long);
            } else if (i == 4) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 5) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (c_.shape == Shape::LimitReversalSameBarStop) {
            if (i == 0) {
                strategy_entry(tag + "-L", c_.stop_is_long);
            } else if (i == 1) {
                pos_at_stop = live_position_size();
                if (c_.with_stop) {
                    strategy_entry(tag + "-S", c_.stop_is_long, kNaN, c_.stop_price);
                    strategy_exit(tag + "-X", tag + "-S", kNaN, kNaN, kNaN, kNaN, kNaN,
                                  100.0, {}, kNaN, {}, kNaN, kLossTicks);
                }
                strategy_entry(tag + "-B", !c_.stop_is_long, c_.limit_price, kNaN);
                if (c_.bind_reversal_exit) {
                    const double b_limit = c_.base_price - dir * 16.0;
                    const double b_stop = c_.base_price + dir * 24.0;
                    strategy_exit(tag + "-Y", tag + "-B", b_limit, b_stop, kNaN, kNaN, kNaN,
                                  100.0, {}, kNaN, {}, kNaN, kNaN);
                }
            } else if (i == 5) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 6) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (c_.shape == Shape::LimitReversalCloseAllHeldBar) {
            if (i == 0) {
                strategy_entry(tag + "-A", c_.stop_is_long);
            } else if (i == 1) {
                strategy_close_all();
                strategy_entry(tag + "-L", c_.stop_is_long);
            } else if (i == 2) {
                pos_at_stop = live_position_size();
                if (c_.with_stop) {
                    strategy_entry(tag + "-S", c_.stop_is_long, kNaN, c_.stop_price);
                    strategy_exit(tag + "-X", tag + "-S", kNaN, kNaN, kNaN, kNaN, kNaN,
                                  100.0, {}, kNaN, {}, kNaN, kLossTicks);
                }
                strategy_entry(tag + "-B", !c_.stop_is_long, c_.limit_price, kNaN);
            } else if (i == 6) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 7) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (c_.shape == Shape::Margin0CoplacedCloseThenStop) {
            if (i == 0) {
                pos_at_stop = live_position_size();
                strategy_entry(tag + "-A", c_.stop_is_long);
                strategy_entry(tag + "-S", c_.stop_is_long, kNaN, stop_px);
            } else if (i == 1) {
                pos_after_held = live_position_size();
                strategy_close(tag + "-A");
            } else if (i == 3) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 4) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (c_.shape == Shape::StopReversalNextBarStop) {
            if (i == 0) {
                strategy_entry(tag + "-held", c_.stop_is_long);
            } else if (i == 1) {
                pos_at_stop = live_position_size();
                strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px);
                const double rev_stop_px = c_.base_price - dir * 2.0;
                strategy_entry(tag + "-rev", !c_.stop_is_long, kNaN, rev_stop_px);
            } else if (i == 2) {
                pos_after_held = live_position_size();
            } else if (i == 4) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 5) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (c_.shape == Shape::MarketReversalStopExitAfterReversal) {
            if (i == 0) {
                strategy_entry(tag + "-held", c_.stop_is_long);
            } else if (i == 1) {
                pos_at_stop = live_position_size();
                strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px);
            } else if (i == 2) {
                strategy_entry(tag + "-rev", !c_.stop_is_long);
            } else if (i == 3) {
                pos_after_held = live_position_size();
                strategy_exit(tag + "-x", tag + "-stop", kNaN, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, kNaN, {}, kNaN, kLossTicks);
            } else if (i == 5) {
                pos_before_close_all = live_position_size();
                strategy_close_all();
            } else if (i == 6) {
                pos_final = live_position_size();
                strategy_cancel_all();
            }
            return;
        }

        if (i == 0) {
            pos_at_stop = live_position_size();
            strategy_entry(tag + "-stop", c_.stop_is_long, kNaN, stop_px);
            strategy_exit(tag + "-x", tag + "-stop", kNaN, kNaN, kNaN, kNaN, kNaN,
                          100.0, {}, kNaN, {}, kNaN, kLossTicks);
        } else if (i == 1) {
            pos_after_fill = live_position_size();
        } else if (i == 2) {
            pos_before_close_all = live_position_size();
            strategy_close_all();
        } else if (i == 3) {
            pos_final = live_position_size();
            strategy_cancel_all();
        }
    }

    const Case& c_;
    int previous_ = -1;
    double pos_at_stop = kNaN;
    double pos_after_held = kNaN;
    double pos_after_fill = kNaN;
    double pos_before_close_all = kNaN;
    double pos_final = kNaN;
};

std::vector<Bar> bars_for(const Case& c) {
    const double base = c.base_price;
    const double dir = c.stop_is_long ? 1.0 : -1.0;
    const double stop_px = base + dir * c.stop_distance;
    if (c.shape == Shape::MarketReversalNextBarStop) {
        const double close_px = base + dir * 6.0;
        const Bar reach = c.expect_stop_fill
            ? (c.stop_is_long
                ? mk(3, base + 2.0, stop_px, base + 1.0, stop_px - 1.0)
                : mk(3, base - 2.0, base - 1.0, stop_px, stop_px + 1.0))
            : (c.stop_is_long
                ? mk(3, base + 2.0, base + 10.0, base + 1.0, base + 9.0)
                : mk(3, base - 2.0, base - 1.0, base - 10.0, base - 9.0));
        const Bar close_bar = c.stop_is_long
            ? mk(4, base + 9.0, base + 10.0, base + 2.0, close_px)
            : mk(4, base - 9.0, base - 2.0, base - 10.0, close_px);
        return {
            mk(0, base, base + 1.0, base - 1.0, base),
            mk(1, base, base + 1.0, base - 1.0, base),
            mk(2, base, base + 1.0, base - 1.0, base),
            reach,
            close_bar,
            mk(5, close_px, close_px + 1.0, close_px - 1.0, close_px),
        };
    }
    if (c.shape == Shape::MarketReversalMultipleOppositeEntries) {
        const double close_px = stop_px - dir * 2.0;
        const Bar reach = c.stop_is_long
            ? mk(5, base + 2.0, stop_px, base + 1.0, stop_px - 1.0)
            : mk(5, base - 2.0, base - 1.0, stop_px, stop_px + 1.0);
        const Bar close_bar = c.stop_is_long
            ? mk(6, stop_px - 1.0, stop_px - 0.5, stop_px - 3.0, close_px)
            : mk(6, stop_px + 1.0, stop_px + 3.0, stop_px + 0.5, close_px);
        return {
            mk(0, base, base + 1.0, base - 1.0, base),
            mk(1, base, base + 1.0, base - 1.0, base),
            mk(2, base, base + 1.0, base - 1.0, base),
            mk(3, base, base + 1.0, base - 1.0, base),
            mk(4, base, base + 1.0, base - 1.0, base),
            reach,
            close_bar,
            mk(7, close_px, close_px + 1.0, close_px - 1.0, close_px),
        };
    }
    if (c.shape == Shape::UnreversedOppositePosition) {
        const double tp_px = base + dir * 2.0;
        const double close_px = stop_px - dir * 2.0;
        const Bar tp_bar = c.stop_is_long
            ? mk(2, base + 1.0, base + 3.0, base + 0.5, tp_px)
            : mk(2, base - 1.0, base - 0.5, base - 3.0, tp_px);
        const Bar reach = c.stop_is_long
            ? mk(3, tp_px + 1.0, stop_px, tp_px + 0.5, stop_px - 1.0)
            : mk(3, tp_px - 1.0, tp_px - 0.5, stop_px, stop_px + 1.0);
        const Bar close_bar = c.stop_is_long
            ? mk(4, stop_px - 1.0, stop_px - 0.5, stop_px - 3.0, close_px)
            : mk(4, stop_px + 1.0, stop_px + 3.0, stop_px + 0.5, close_px);
        return {
            mk(0, base, base + 1.0, base - 1.0, base),
            mk(1, base, base + 1.0, base - 1.0, base),
            tp_bar,
            reach,
            close_bar,
            mk(5, close_px, close_px + 1.0, close_px - 1.0, close_px),
        };
    }
    if (c.shape == Shape::MarketReversalPyr2AtCap) {
        const double close_px = stop_px - dir * 2.0;
        const Bar reach = c.stop_is_long
            ? mk(4, base + 2.0, stop_px, base + 1.0, stop_px - 1.0)
            : mk(4, base - 2.0, base - 1.0, stop_px, stop_px + 1.0);
        const Bar close_bar = c.stop_is_long
            ? mk(5, stop_px - 1.0, stop_px - 0.5, stop_px - 3.0, close_px)
            : mk(5, stop_px + 1.0, stop_px + 3.0, stop_px + 0.5, close_px);
        return {
            mk(0, base, base + 1.0, base - 1.0, base),
            mk(1, base, base + 1.0, base - 1.0, base),
            mk(2, base, base + 1.0, base - 1.0, base),
            mk(3, base, base + 1.0, base - 1.0, base),
            reach,
            close_bar,
            mk(6, close_px, close_px + 1.0, close_px - 1.0, close_px),
        };
    }
    if (c.shape == Shape::CoplacedWhileHoldingEntry
        || c.shape == Shape::CoplacedWhileHoldingOrder) {
        const double close_px = stop_px - dir * 2.0;
        const Bar reach = c.stop_is_long
            ? mk(3, base + 2.0, stop_px, base + 1.0, stop_px - 1.0)
            : mk(3, base - 2.0, base - 1.0, stop_px, stop_px + 1.0);
        const Bar close_bar = c.stop_is_long
            ? mk(4, stop_px - 1.0, stop_px - 0.5, stop_px - 3.0, close_px)
            : mk(4, stop_px + 1.0, stop_px + 3.0, stop_px + 0.5, close_px);
        return {
            mk(0, base, base + 1.0, base - 1.0, base),
            mk(1, base, base + 1.0, base - 1.0, base),
            mk(2, base, base + 1.0, base - 1.0, base),
            reach,
            close_bar,
            mk(5, close_px, close_px + 1.0, close_px - 1.0, close_px),
        };
    }
    if (c.shape == Shape::MarketReversalSameBarStop) {
        const double close_px = stop_px - dir * 2.0;
        const Bar reach = c.stop_is_long
            ? mk(2, base + 2.0, stop_px, base + 1.0, stop_px - 1.0)
            : mk(2, base - 2.0, base - 1.0, stop_px, stop_px + 1.0);
        const Bar close_bar = c.stop_is_long
            ? mk(3, stop_px - 1.0, stop_px - 0.5, stop_px - 3.0, close_px)
            : mk(3, stop_px + 1.0, stop_px + 3.0, stop_px + 0.5, close_px);
        return {
            mk(0, base, base + 1.0, base - 1.0, base),
            mk(1, base, base + 1.0, base - 1.0, base),
            reach,
            close_bar,
            mk(4, close_px, close_px + 1.0, close_px - 1.0, close_px),
        };
    }
    if (c.shape == Shape::LimitReversalSameBarStop) {
        const double close_px = c.close_price;
        const Bar firing = c.stop_is_long
            ? mk(2, base, c.firing_extreme, base - 0.5, close_px)
            : mk(2, base, base + 0.5, c.firing_extreme, close_px);
        return {
            mk(0, base, base + 0.5, base - 0.5, base),
            mk(1, base, base + 0.5, base - 0.5, base),
            firing,
            mk(3, close_px, close_px + 0.5, close_px - 0.5, close_px),
            mk(4, close_px, close_px + 0.5, close_px - 0.5, close_px),
            mk(5, close_px, close_px + 0.5, close_px - 0.5, close_px),
            mk(6, close_px, close_px + 0.5, close_px - 0.5, close_px),
        };
    }
    if (c.shape == Shape::LimitReversalCloseAllHeldBar) {
        const double close_px = c.close_price;
        const Bar firing = c.stop_is_long
            ? mk(3, base, c.firing_extreme, base - 0.5, close_px)
            : mk(3, base, base + 0.5, c.firing_extreme, close_px);
        return {
            mk(0, base, base + 0.5, base - 0.5, base),
            mk(1, base, base + 0.5, base - 0.5, base),
            mk(2, base, base + 0.5, base - 0.5, base),
            firing,
            mk(4, close_px, close_px + 0.5, close_px - 0.5, close_px),
            mk(5, close_px, close_px + 0.5, close_px - 0.5, close_px),
            mk(6, close_px, close_px + 0.5, close_px - 0.5, close_px),
            mk(7, close_px, close_px + 0.5, close_px - 0.5, close_px),
        };
    }
    if (c.shape == Shape::Margin0CoplacedCloseThenStop) {
        const double close_px = stop_px - dir * 2.0;
        const Bar reach = c.stop_is_long
            ? mk(2, base + 2.0, stop_px, base + 1.0, stop_px - 1.0)
            : mk(2, base - 2.0, base - 1.0, stop_px, stop_px + 1.0);
        const Bar close_bar = c.stop_is_long
            ? mk(3, stop_px - 1.0, stop_px - 0.5, stop_px - 3.0, close_px)
            : mk(3, stop_px + 1.0, stop_px + 3.0, stop_px + 0.5, close_px);
        return {
            mk(0, base, base + 1.0, base - 1.0, base),
            mk(1, base, base + 1.0, base - 1.0, base),
            reach,
            close_bar,
            mk(4, close_px, close_px + 1.0, close_px - 1.0, close_px),
        };
    }
    if (c.shape == Shape::StopReversalNextBarStop) {
        const double close_px = stop_px - dir * 2.0;
        const Bar rev_bar = c.stop_is_long
            ? mk(2, base, base + 1.0, base - 3.0, base - 2.0)
            : mk(2, base, base + 3.0, base - 1.0, base + 2.0);
        const Bar reach = c.stop_is_long
            ? mk(3, base - 1.0, stop_px, base - 1.5, stop_px - 1.0)
            : mk(3, base + 1.0, base + 1.5, stop_px, stop_px + 1.0);
        const Bar close_bar = c.stop_is_long
            ? mk(4, stop_px - 1.0, stop_px - 0.5, stop_px - 3.0, close_px)
            : mk(4, stop_px + 1.0, stop_px + 3.0, stop_px + 0.5, close_px);
        return {
            mk(0, base, base + 1.0, base - 1.0, base),
            mk(1, base, base + 1.0, base - 1.0, base),
            rev_bar,
            reach,
            close_bar,
            mk(5, close_px, close_px + 1.0, close_px - 1.0, close_px),
        };
    }
    if (c.shape == Shape::MarketReversalStopExitAfterReversal) {
        const double close_px = stop_px - dir * 2.0;
        const Bar reach = c.stop_is_long
            ? mk(4, base + 2.0, stop_px, base + 1.0, stop_px - 1.0)
            : mk(4, base - 2.0, base - 1.0, stop_px, stop_px + 1.0);
        const Bar close_bar = c.stop_is_long
            ? mk(5, stop_px - 1.0, stop_px - 0.5, stop_px - 3.0, close_px)
            : mk(5, stop_px + 1.0, stop_px + 3.0, stop_px + 0.5, close_px);
        return {
            mk(0, base, base + 1.0, base - 1.0, base),
            mk(1, base, base + 1.0, base - 1.0, base),
            mk(2, base, base + 1.0, base - 1.0, base),
            mk(3, base, base + 1.0, base - 1.0, base),
            reach,
            close_bar,
            mk(6, close_px, close_px + 1.0, close_px - 1.0, close_px),
        };
    }
    const double loss_px = stop_px - dir * kLossDistance;
    const double end_px = loss_px + (c.stop_is_long ? 0.5 : -0.5);
    const Bar fill_bar = c.stop_is_long
        ? mk(1, stop_px - 3.0, stop_px, stop_px - 3.5, stop_px - 0.5)
        : mk(1, stop_px + 3.0, stop_px + 3.5, stop_px, stop_px + 0.5);
    const Bar exit_bar = c.stop_is_long
        ? mk(2, stop_px - 0.5, stop_px, loss_px, end_px)
        : mk(2, stop_px + 0.5, loss_px, stop_px, end_px);
    return {
        mk(0, base, base + 1.0, base - 1.0, base),
        fill_bar,
        exit_bar,
        mk(3, end_px, end_px + 0.5, end_px - 0.5, end_px),
    };
}

std::vector<ExpectedTrade> expected_trades_for(const Case& c) {
    const std::string tag = c.tag;
    const double base = c.base_price;
    const double dir = c.stop_is_long ? 1.0 : -1.0;
    const double stop_px = base + dir * c.stop_distance;
    if (c.shape == Shape::MarketReversalNextBarStop) {
        if (c.expect_stop_fill) {
            return {
                {tag + "-held", tag + "-rev", c.stop_is_long, c.default_qty_value, 0, 2, base, base, false},
                {tag + "-rev", tag + "-stop", !c.stop_is_long, c.default_qty_value, 2, 3, base, stop_px, false},
            };
        }
        const double close_px = base + dir * 6.0;
        if (!c.process_orders_on_close) {
            const double rev_px = base + dir * 2.0;
            return {
                {tag + "-held", tag + "-rev", c.stop_is_long, c.default_qty_value, 1, 3, base, rev_px, false},
                {tag + "-rev", "__close__", !c.stop_is_long, c.default_qty_value, 3, 5, rev_px, close_px, false},
            };
        }
        return {
            {tag + "-held", tag + "-rev", c.stop_is_long, c.default_qty_value, 0, 2, base, base, false},
            {tag + "-rev", "__close__", !c.stop_is_long, c.default_qty_value, 2, 4, base, close_px, false},
        };
    }
    if (c.shape == Shape::MarketReversalMultipleOppositeEntries) {
        return {
            {tag + "-held", tag + "-rev1", c.stop_is_long, c.default_qty_value, 0, 2, base, base, false},
            {tag + "-rev1", tag + "-back", !c.stop_is_long, c.default_qty_value, 2, 3, base, base, false},
            {tag + "-back", tag + "-rev2", c.stop_is_long, c.default_qty_value, 3, 4, base, base, false},
            {tag + "-rev2", tag + "-stop", !c.stop_is_long, c.default_qty_value, 4, 5, base, stop_px, false},
        };
    }
    if (c.shape == Shape::UnreversedOppositePosition) {
        const double tp_px = base + dir * 2.0;
        return {
            {tag + "-held", tag + "-tp", c.stop_is_long, c.default_qty_value, 0, 2, base, tp_px, true},
            {tag + "-opp", tag + "-stop", !c.stop_is_long, c.default_qty_value, 2, 3, tp_px, stop_px, false},
        };
    }
    if (c.shape == Shape::MarketReversalPyr2AtCap) {
        return {
            {tag + "-held1", tag + "-rev", c.stop_is_long, c.default_qty_value, 0, 3, base, base, false},
            {tag + "-held2", tag + "-rev", c.stop_is_long, c.default_qty_value, 1, 3, base, base, false},
            {tag + "-rev", tag + "-stop", !c.stop_is_long, c.default_qty_value, 3, 4, base, stop_px, false},
        };
    }
    if (c.shape == Shape::CoplacedWhileHoldingEntry
        || c.shape == Shape::CoplacedWhileHoldingOrder) {
        const std::string first = c.shape == Shape::CoplacedWhileHoldingOrder
            ? tag + "-o" : tag + "-pre";
        const double close_px = stop_px - dir * 2.0;
        return {
            {first, tag + "-held", !c.stop_is_long, c.default_qty_value, 0, 1, base, base, false},
            {tag + "-held", tag + "-rev", c.stop_is_long, c.default_qty_value, 1, 2, base, base, false},
            {tag + "-rev", tag + "-stop", !c.stop_is_long, c.default_qty_value, 2, 3, base, stop_px, false},
            {tag + "-stop", "__close__", c.stop_is_long, c.default_qty_value, 3, 4, stop_px, close_px, false},
        };
    }
    if (c.shape == Shape::MarketReversalSameBarStop) {
        if (c.expect_stop_fill) {
            return {
                {tag + "-held", tag + "-rev", c.stop_is_long, c.default_qty_value, 0, 1, base, base, false},
                {tag + "-rev", tag + "-stop", !c.stop_is_long, c.default_qty_value, 1, 2, base, stop_px, false},
            };
        }
        const double close_px = stop_px - dir * 2.0;
        return {
            {tag + "-held", tag + "-rev", c.stop_is_long, c.default_qty_value, 0, 1, base, base, false},
            {tag + "-rev", "__close__", !c.stop_is_long, c.default_qty_value, 1, 3, base, close_px, false},
        };
    }
    if (c.shape == Shape::LimitReversalSameBarStop) {
        if (c.expect_stop_fill) {
            return {
                {tag + "-L", tag + "-B", c.stop_is_long, c.default_qty_value, 0, 2, base, c.limit_price, false},
                {tag + "-B", tag + "-S", !c.stop_is_long, c.default_qty_value, 2, 2, c.limit_price, c.stop_price, false},
            };
        }
        return {
            {tag + "-L", tag + "-B", c.stop_is_long, c.default_qty_value, 0, 2, base, c.limit_price, false},
            {tag + "-B", "__close__", !c.stop_is_long, c.default_qty_value, 2, 5, c.limit_price, c.close_price, false},
        };
    }
    if (c.shape == Shape::LimitReversalCloseAllHeldBar) {
        return {
            {tag + "-A", "__close__", c.stop_is_long, c.default_qty_value, 0, 1, base, base, false},
            {tag + "-L", tag + "-B", c.stop_is_long, c.default_qty_value, 1, 3, base, c.limit_price, false},
            {tag + "-B", tag + "-S", !c.stop_is_long, c.default_qty_value, 3, 3, c.limit_price, c.stop_price, false},
        };
    }
    if (c.shape == Shape::Margin0CoplacedCloseThenStop) {
        const double close_px = stop_px - dir * 2.0;
        return {
            {tag + "-A", "__close__" + tag + "-A", c.stop_is_long, c.default_qty_value, 0, 1, base, base, false},
            {tag + "-S", "__close__", c.stop_is_long, c.default_qty_value, 2, 3, stop_px, close_px, false},
        };
    }
    if (c.shape == Shape::StopReversalNextBarStop) {
        const double rev_stop_px = base - dir * 2.0;
        return {
            {tag + "-held", tag + "-rev", c.stop_is_long, c.default_qty_value, 0, 2, base, rev_stop_px, false},
            {tag + "-rev", tag + "-stop", !c.stop_is_long, c.default_qty_value, 2, 3, rev_stop_px, stop_px, false},
        };
    }
    if (c.shape == Shape::MarketReversalStopExitAfterReversal) {
        return {
            {tag + "-held", tag + "-rev", c.stop_is_long, c.default_qty_value, 0, 2, base, base, false},
            {tag + "-rev", tag + "-stop", !c.stop_is_long, c.default_qty_value, 2, 4, base, stop_px, false},
        };
    }
    const double loss_px = stop_px - dir * kLossDistance;
    return {
        {tag + "-stop", tag + "-x", c.stop_is_long, c.default_qty_value, 1, 2, stop_px, loss_px, true},
    };
}

int run_case(const Case& c) {
    const std::vector<Bar> bars = bars_for(c);
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", c.use_bar_magnifier);

    const double dir = c.stop_is_long ? 1.0 : -1.0;
    const double expected_at_stop =
        (c.shape == Shape::MarketReversalNextBarStop
         || c.shape == Shape::LimitReversalSameBarStop
         || c.shape == Shape::LimitReversalCloseAllHeldBar
         || c.shape == Shape::MarketReversalMultipleOppositeEntries
         || c.shape == Shape::UnreversedOppositePosition
         || c.shape == Shape::StopReversalNextBarStop
         || c.shape == Shape::MarketReversalStopExitAfterReversal)
            ? dir * c.default_qty_value
            : (c.shape == Shape::MarketReversalPyr2AtCap
                ? dir * 2.0 * c.default_qty_value
                : ((c.shape == Shape::CoplacedWhileHoldingEntry
                    || c.shape == Shape::CoplacedWhileHoldingOrder)
                    ? -dir * c.default_qty_value
                    : 0.0));
    const bool shape_setup_ok =
        (c.shape == Shape::MarketReversalSameBarStop
         || c.shape == Shape::Margin0CoplacedCloseThenStop
         || c.shape == Shape::CoplacedWhileHoldingEntry
         || c.shape == Shape::CoplacedWhileHoldingOrder)
             ? near(host.pos_after_held, dir * c.default_qty_value)
             : ((c.shape == Shape::StopReversalNextBarStop
                 || c.shape == Shape::MarketReversalStopExitAfterReversal)
                    ? near(host.pos_after_held, -dir * c.default_qty_value)
                    : (c.shape == Shape::UnreversedOppositePosition
                           ? near(host.pos_after_held, 0.0)
                           : (c.shape == Shape::FlatStopControl
                                  ? near(host.pos_after_fill, dir * c.default_qty_value)
                                  : true)));
    const bool setup_ok = host.last_run_status() == 0 && host.last_error().empty()
        && near(host.pos_at_stop, expected_at_stop) && shape_setup_ok;
    if (!setup_ok) {
        std::fprintf(stderr,
                     "NOT COMPARED %s %s: status=%d error='%s' pos_at_stop=%g (expected %g) "
                     "pos_after_held=%g pos_after_fill=%g\n",
                     c.tag, c.name, host.last_run_status(), host.last_error().c_str(),
                     host.pos_at_stop, expected_at_stop, host.pos_after_held, host.pos_after_fill);
        return 2;
    }

    const std::vector<ExpectedTrade> expected = expected_trades_for(c);
    bool ok = near(host.pos_before_close_all, c.expected_pos_before_close_all)
        && near(host.pos_final, 0.0)
        && near(host.live_position_size(), 0.0)
        && host.closed_trade_count() == expected.size();
    if (ok) {
        for (std::size_t idx = 0; idx < expected.size(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            const ExpectedTrade& want = expected[idx];
            if (got.entry_id != want.entry_id || got.exit_id != want.exit_id
                || got.is_long != want.is_long || !near(got.qty, want.qty)
                || got.entry_bar_index != want.entry_bar
                || got.exit_bar_index != want.exit_bar
                || !near(got.entry_price, want.entry_price)
                || !near(got.exit_price, want.exit_price)
                || got.exit_from_bracket != want.exit_from_bracket
                || got.open_at_end) {
                ok = false;
                break;
            }
        }
    }
    std::printf("%s %s %s: pos_before_close_all=%g (expected %g) trades=%zu (expected %zu)\n",
                ok ? "PASS" : "FAIL", c.tag, c.name, host.pos_before_close_all,
                c.expected_pos_before_close_all, host.closed_trade_count(), expected.size());
    if (!ok) {
        for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            std::printf("  got[%zu]: entry=%s@bar%d:%.2f exit=%s@bar%d:%.2f side=%s qty=%g bracket=%d\n",
                        idx, got.entry_id.c_str(), got.entry_bar_index, got.entry_price,
                        got.exit_id.c_str(), got.exit_bar_index, got.exit_price,
                        got.is_long ? "long" : "short", got.qty, got.exit_from_bracket ? 1 : 0);
        }
    }
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        // Round 2: market reversal, magnifier off, stop placed on bar 1 after held fills.
        {"r1", "held-short-stop-after-long-reversal", Shape::MarketReversalNextBarStop,
         false, true, false, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 1.0},
        {"r2", "held-long-stop-after-short-reversal", Shape::MarketReversalNextBarStop,
         true, true, false, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2046.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, -1.0},
        {"rk1", "flat-short-stop-control", Shape::FlatStopControl,
         false, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2058.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0},
        {"rk2", "flat-long-stop-control", Shape::FlatStopControl,
         true, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2047.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0},

        // Second TradingView round, limit reversal (magnifier off, qty 2, margin 25/100, comm 0.1%).
        // u1 TradingView trades L->B 2.0000, B->close_all 2.0000; position -2
        {"u1", "held-long-stop-after-short-limit-reversal", Shape::LimitReversalSameBarStop,
         true, true, false, false, 1, 100000.0, 2.0, 0.1, 25.0, 100.0,
         2316.00, 0.0, 2318.03, 2320.07, 2321.81, 2321.00, -2.0},
        // u2 TradingView trades L->B 2.0000, B->close_all 2.0000; position 2
        {"u2", "held-short-stop-after-long-limit-reversal", Shape::LimitReversalSameBarStop,
         false, true, false, false, 1, 100000.0, 2.0, 0.1, 25.0, 100.0,
         2315.46, 0.0, 2309.69, 2303.92, 2298.98, 2300.00, 2.0},
        // uk1 control, TradingView trades L->B 2.0000, B->close_all 2.0000; position -2
        {"uk1", "short-limit-reversal-control", Shape::LimitReversalSameBarStop,
         true, false, false, false, 1, 100000.0, 2.0, 0.1, 25.0, 100.0,
         2312.07, 0.0, 2313.41, kNaN, 2315.90, 2315.00, -2.0},
        // uk2 control, TradingView trades L->B 2.0000, B->close_all 2.0000; position 2
        {"uk2", "long-limit-reversal-control", Shape::LimitReversalSameBarStop,
         false, false, false, false, 1, 100000.0, 2.0, 0.1, 25.0, 100.0,
         2315.52, 0.0, 2314.31, kNaN, 2312.06, 2313.00, 2.0},

        // Second TradingView round, market reversal (use_bar_magnifier=true, pyramiding=1, b==0 held+stop).
        // r1 TradingView trades held->rev 1.0000, rev->close_all 1.0000; position 1
        {"r1", "held-short-stop-after-long-reversal-mag1", Shape::MarketReversalSameBarStop,
         false, true, false, true, 1, 100000.0, 1.0, 0.0, 100.0, 100.0,
         2060.0, 8.0, kNaN, kNaN, kNaN, kNaN, 1.0},
        // r2 TradingView trades held->rev 1.0000, rev->close_all 1.0000; position -1
        {"r2", "held-long-stop-after-short-reversal-mag1", Shape::MarketReversalSameBarStop,
         true, true, false, true, 1, 100000.0, 1.0, 0.0, 100.0, 100.0,
         2046.0, 25.0, kNaN, kNaN, kNaN, kNaN, -1.0},
        // rk1 control, TradingView trades stop->x 1.0000; position flat
        {"rk1", "flat-short-stop-control-mag1", Shape::FlatStopControl,
         false, true, true, true, 1, 100000.0, 1.0, 0.0, 100.0, 100.0,
         2058.0, 5.0, kNaN, kNaN, kNaN, kNaN, 0.0},
        // rk2 control, TradingView trades stop->x 1.0000; position flat
        {"rk2", "flat-long-stop-control-mag1", Shape::FlatStopControl,
         true, true, true, true, 1, 100000.0, 1.0, 0.0, 100.0, 100.0,
         2047.0, 10.0, kNaN, kNaN, kNaN, kNaN, 0.0},

        // Second TradingView round, BOUNDARY pyramiding=2 (use_bar_magnifier=true, stop fills).
        // w1 TradingView trades held->rev 1.0000, rev->stop 1.0000; position flat
        {"w1", "pyr2-short-stop-fills-after-long-reversal-mag1", Shape::MarketReversalSameBarStop,
         false, true, true, true, 2, 100000.0, 1.0, 0.0, 100.0, 100.0,
         2060.0, 8.0, kNaN, kNaN, kNaN, kNaN, 0.0},
        // w2 TradingView trades held->rev 1.0000, rev->stop 1.0000; position flat
        {"w2", "pyr2-long-stop-fills-after-short-reversal-mag1", Shape::MarketReversalSameBarStop,
         true, true, true, true, 2, 100000.0, 1.0, 0.0, 100.0, 100.0,
         2046.0, 25.0, kNaN, kNaN, kNaN, kNaN, 0.0},

        // Round 4 BOUNDARY rows (TradingView not read; kept as today / main).
        // Main behaviour derived from 7a14dff~2 (rule3 absent at submit_or_replace:5109-5115)
        // and pre-guard validate_precommit (7a14dff~4:18985-18990): prior_cycle_close_only
        // (pine_adapter.cpp:19044-19055) -> CloseOpposite (19098) when created_side != live_side
        // (g1-g5, r2b, r3b: stop closes opposite lot to flat), and ReverseTo (18864) when
        // created_side == live_side (r1b, r4b: stop reverses opposite lot to stop side).
        // G1: TradingView not read; kept as today (held stop in an OCA group).
        {"g1", "boundary-g1-held-stop-in-oca-group", Shape::MarketReversalNextBarStop,
         false, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0, "g1", 1},
        // G2: TradingView not read; kept as today (more than one opposite market entry before firing).
        {"g2", "boundary-g2-multiple-opposite-market-entries", Shape::MarketReversalMultipleOppositeEntries,
         false, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0},
        // G3: TradingView not read; kept as today (guard alone with magnifier on, outside flat co-placed shape).
        {"g3", "boundary-g3-guard-alone-with-magnifier-on", Shape::MarketReversalNextBarStop,
         false, true, true, true, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0},
        // G4: TradingView not read; kept as today (stop opposite a held position that was not reversed).
        {"g4", "boundary-g4-stop-opposite-unreversed-position", Shape::UnreversedOppositePosition,
         false, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0},
        // G5: TradingView not read; kept as today (guard under pyramiding=2 at cap).
        {"g5", "boundary-g5-guard-pyramiding-2", Shape::MarketReversalPyr2AtCap,
         false, true, true, false, 2, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0},
        // R1: TradingView not read; kept as today (co-placed while already holding entry lots).
        {"r1b", "boundary-r1-coplaced-while-holding-entry-lot", Shape::CoplacedWhileHoldingEntry,
         false, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, -1.0},
        // R2: TradingView not read; kept as today (co-placed with fixed qty other than read unit qty).
        {"r2b", "boundary-r2-coplaced-fixed-qty-other-than-one", Shape::MarketReversalSameBarStop,
         false, true, true, false, 1, kCapital, 2.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0},
        // R3: TradingView not read; kept as today (co-placed market entry in an OCA group).
        {"r3b", "boundary-r3-coplaced-market-entry-in-oca", Shape::MarketReversalSameBarStop,
         false, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0, "", 0, "r3g", 2},
        // R4: TradingView not read; kept as today (co-placed while holding a lot opened by strategy.order).
        {"r4b", "boundary-r4-coplaced-while-holding-order-lot", Shape::CoplacedWhileHoldingOrder,
         false, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, -1.0},

        // Round 5 BOUNDARY rows (not read; kept as today / main).
        // G6: not read; kept as today (exit bound by from_entry to B pending when S triggers).
        {"g6", "boundary-g6-bound-exit-pending-for-reversal", Shape::LimitReversalSameBarStop,
         true, true, true, false, 1, 100000.0, 2.0, 0.1, 25.0, 100.0,
         2316.00, 0.0, 2318.03, 2320.07, 2321.81, 2321.00, 0.0, "", 0, "", 0, true},
        // G7: not read; kept as today (held lot opened on a bar that also ran strategy.close_all).
        {"g7", "boundary-g7-held-lot-opened-on-close-all-bar", Shape::LimitReversalCloseAllHeldBar,
         true, true, true, false, 1, 100000.0, 2.0, 0.1, 25.0, 100.0,
         2316.00, 0.0, 2318.03, 2320.07, 2321.81, 2321.00, 0.0},

        // Round 6 review rows (not read; kept as today / main).
        // M0: not read; kept as today (margins 0, POOC, pyr=1, qty=1, bar t from flat
        // entry("A", long) + entry("S", long, stop), bar t+1 close("A"), bar t+2 reach S).
        // Derived from main (e500569e:src/source/pine_adapter.cpp:5109-5115, 12171):
        // S has projection_over_pyramiding=false on main so withdraw_unplaced_cap_adds
        // leaves S live at bar 1 open; close("A") closes A at bar 1 close (base); S opens
        // long from flat at bar 2 (stop_px) and close_all closes S at bar 3 (close_px).
        {"m0", "margin0-coplaced-close-then-stop", Shape::Margin0CoplacedCloseThenStop,
         true, true, true, true, 1, kCapital, 1.0, 0.0, 0.0, 0.0,
         2046.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 1.0},
        // N2: not read; kept as today (stop co-placed from flat with bar magnifier off;
        // r1/r2/u1/u2 read held next-bar stops with magnifier off while r1-mag1/r2-mag1/w1/w2
        // read flat co-placement only with magnifier on).
        {"n2", "boundary-n2-coplaced-magnifier-off", Shape::MarketReversalSameBarStop,
         false, true, true, false, 1, 100000.0, 1.0, 0.0, 100.0, 100.0,
         2060.0, 8.0, kNaN, kNaN, kNaN, kNaN, 0.0},
        // G4K: not read; kept as today (held position reversed by a stop entry, not a read
        // market or unmagnified limit reversal; split from reversed_held_position).
        {"g4k", "boundary-g4k-stop-entry-reversal", Shape::StopReversalNextBarStop,
         false, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0},
        // G6S: not read; kept as today (exit bound by from_entry to the stop itself pending
        // when the stop triggers; split from no_bound_exit_pending_for_stop_or_reversal).
        {"g6s", "boundary-g6s-bound-exit-pending-for-stop", Shape::MarketReversalStopExitAfterReversal,
         false, true, true, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0},

        // Third TradingView reading for #1141's shape (engine issue #1128).
        // x rows: process_orders_on_close=false, pyramiding=1, magnifier off.
        // y rows: process_orders_on_close=true, pyramiding=2, magnifier off.
        // x1 TradingView trades held->rev 1.0000, rev->close_all 1.0000; position 1; each fill one bar after r1's.
        {"x1", "held-short-stop-after-long-reversal-next-open", Shape::MarketReversalNextBarStop,
         false, true, false, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 1.0, "", 0, "", 0, false, false},
        // x2 TradingView trades held->rev 1.0000, rev->close_all 1.0000; position -1; each fill one bar after r2's.
        {"x2", "held-long-stop-after-short-reversal-next-open", Shape::MarketReversalNextBarStop,
         true, true, false, false, 1, kCapital, 1.0, 0.0, 100.0, 100.0,
         2046.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, -1.0, "", 0, "", 0, false, false},
        // y1 TradingView trades held->rev 1.0000, rev->stop 1.0000; position flat.
        {"y1", "held-short-stop-after-long-reversal-pyr2-fills", Shape::MarketReversalNextBarStop,
         false, true, true, false, 2, kCapital, 1.0, 0.0, 100.0, 100.0,
         2060.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0, "", 0, "", 0, false, true},
        // y2 TradingView trades held->rev 1.0000, rev->stop 1.0000; position flat.
        {"y2", "held-long-stop-after-short-reversal-pyr2-fills", Shape::MarketReversalNextBarStop,
         true, true, true, false, 2, kCapital, 1.0, 0.0, 100.0, 100.0,
         2046.0, kStopDistance, kNaN, kNaN, kNaN, kNaN, 0.0, "", 0, "", 0, false, true},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
