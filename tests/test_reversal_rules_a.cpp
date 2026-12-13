#include <pineforge/bar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
using Config = source::PineStrategyConfig;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr double level = 64;
constexpr std::int64_t interval = 15 * 60'000;
constexpr std::int64_t day = 24 * 60 * 60'000LL;
constexpr std::int64_t origin = 8 * day;

using Bars = std::vector<Bar>;
Bars bars(int count = 6, double price = level, std::int64_t step = interval) {
    Bars result;
    for (int i = 0; i < count; ++i)
        result.push_back({price, price, price, price, 1, origin + i * step});
    return result;
}

Config settings(int cap = 1, bool on_close = false) {
    Config c;
    c.initial_capital = 16'384;
    c.pyramiding = cap;
    c.process_orders_on_close = on_close;
    return c;
}

class Book final : public source::PineStrategyHost {
public:
    using Calls = std::function<void(Book&, int)>;
    Book(Config c, Calls calls, double tick = 0.01, double point = 1, double step = 0)
        : calls_(std::move(calls)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(c);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(point);
        if (step > 0) set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override { calls_(*this, pine_bar_index()); }
    void held() {
        before = live_position_size();
        starting_lots = static_cast<int>(physical_position().lot_count);
        starting_trades = trade_count();
    }
    std::string exit_name(int i) const { return closed_trade_exit_id(i); }
    std::int64_t sub_bars() const { return diag_magnifier_sub_bars_processed_; }
    void entry(const char* id, bool buy, double qty) {
        strategy_entry(id, buy, missing, missing, qty);
    }
    double before = missing;
    int starting_lots = -1, starting_trades = -1;
private:
    Calls calls_;
};

// Positive units are long. An empty closer denotes an open lot in the report.
// Omit a price or a bar when the public case does not distinguish it.
struct Lot {
    const char* entry;
    double units;
    const char* closer = "";
    int entered = -1, exited = -1;
    double entry_price = missing, exit_price = missing;
    const char* comment = "";
    bool opening_print = false;
    bool same_instant = false;
};

enum class Result { match, difference, not_compared };

Result compare(Book& b, const Bars& feed, double before, int starting_lots,
               double after, std::initializer_list<Lot> expected,
               bool daily = false, std::initializer_list<std::string_view> other_closers = {},
               int expected_sub_bars = 0) {
    const auto period = daily ? day : interval;
    b.run(feed.data(), static_cast<int>(feed.size()), daily ? "60" : "15",
          daily ? "1D" : "15", expected_sub_bars > 0);
    if (b.last_run_status() != 0 || !b.last_error().empty()
        || b.before != before || b.starting_lots != starting_lots
        || b.starting_trades != 0) {
        std::fprintf(stderr, "NOT COMPARED: status %d expected 0; error '%s' expected ''; starting position %g"
                     " expected %g, lots %d expected %d, closed trades %d expected 0\n",
                     b.last_run_status(), b.last_error().c_str(), b.before, before,
                     b.starting_lots, starting_lots, b.starting_trades);
        return Result::not_compared;
    }
    if (b.sub_bars() != expected_sub_bars) {
        std::fprintf(stderr, "NOT COMPARED: magnifier sub-bars %lld expected %d\n",
                     static_cast<long long>(b.sub_bars()), expected_sub_bars);
        return Result::not_compared;
    }

    bool same = true;
    if (b.live_position_size() != after) {
        std::fprintf(stderr, "ending position %g, expected %g\n", b.live_position_size(), after);
        same = false;
    }
    const int count = b.report_trade_count();
    if (count != static_cast<int>(expected.size())) {
        std::fprintf(stderr, "lot count differs: got %d, expected %zu\n", count, expected.size());
        return Result::difference;
    }

    int i = 0;
    for (const Lot& want : expected) {
        const Trade got = b.get_report_trade(i);
        const bool open = i >= b.trade_count();
        const std::string close = open ? got.exit_id : b.exit_name(i);
        const std::string_view closer = want.closer;
        bool exit_matches = open && closer.empty() && close.empty();
        if (!open) {
            if (closer == "whole position") {
                // close_all has no user id. Exclude every other possible closer
                // in this case, including a margin call or a protective exit.
                exit_matches = b.closed_trade_close_cause(i) == PF_CLOSE_CAUSE_SCRIPT
                    && !close.empty() && other_closers.size() != 0
                    && std::find(other_closers.begin(), other_closers.end(), close)
                        == other_closers.end();
            } else if (closer == "Margin call") {
                exit_matches = got.exit_comment == closer
                    && b.closed_trade_close_cause(i) == PF_CLOSE_CAUSE_LIQUIDATION;
            } else {
                // "closed": the account names the lot but not its closer.
                exit_matches = closer == "closed" || (!closer.empty() && close == closer);
            }
        }
        const auto in_bar = [&](int index, std::int64_t at, int bar) {
            if (bar < 0) return true;
            const auto start = origin + bar * period;
            return index == bar
                && (want.opening_print ? at == start : at >= start && at < start + period);
        };
        const double units = got.is_long ? got.qty : -got.qty;
        if (got.entry_id != want.entry || units != want.units || !exit_matches
            || got.open_at_end != open || !in_bar(got.entry_bar_index, got.entry_time, want.entered)
            || !in_bar(got.exit_bar_index, got.exit_time, want.exited)
            || (want.same_instant && got.entry_time != got.exit_time)
            || (!std::isnan(want.entry_price) && got.entry_price != want.entry_price)
            || (!std::isnan(want.exit_price) && got.exit_price != want.exit_price)
            || (*want.comment && got.exit_comment != want.comment)) {
            std::fprintf(stderr, "lot %d: %s %g -> %s (%s), bars %d/%d at %lld/%lld, prices %g/%g;"
                         " expected %s %g -> %s (%s), bars %d/%d, prices %g/%g\n",
                         i, got.entry_id.c_str(), units, open ? "open" : close.c_str(),
                         got.exit_comment.c_str(), got.entry_bar_index, got.exit_bar_index,
                         static_cast<long long>(got.entry_time), static_cast<long long>(got.exit_time),
                         got.entry_price, got.exit_price,
                         want.entry, want.units, closer.empty() ? "open" : want.closer,
                         want.comment, want.entered, want.exited, want.entry_price, want.exit_price);
            same = false;
        }
        ++i;
    }
    return same ? Result::match : Result::difference;
}

// #1167 2026-11-30: short then long from flat. The buy has both units before the sell takes one.
Result sell_then_buy_from_flat() {
    Book b(settings(3, true), [](Book& s, int i) {
        if (i != 2) return;
        s.held();
        s.strategy_entry("sell", false);
        s.strategy_entry("buy", true);
    });
    return compare(b, bars(), 0, 0, 1, {{"buy", 1, "sell", 2, 2}, {"buy", 1, "", 2}});
}

// #139 2026-07-25: the market reversal uses equity at the sending close, even across a gap.
Result market_turn_across_a_gap() {
    Config c = settings();
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = 50;
    const double held = c.initial_capital / 2 / level;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i == 2) { s.held(); s.strategy_entry("turn", false); }
    });
    Bars feed = bars();
    const double next = level * 0.75;
    for (int i = 3; i < 6; ++i) feed[i] = {next, next, next, next, 1, origin + i * interval};
    return compare(b, feed, held, 1, -held,
                   {{"held", held, "turn", 1, 3, level, next}, {"turn", -held, "", 3, -1, next}});
}

// #1187 2026-11-30: the cash budget buys between two quantity steps, nearer the higher one.
Result cash_size_between_steps() {
    Config c = settings();
    c.default_qty_type = static_cast<int>(QtyType::CASH);
    const double step = 0.25;
    const double lower = 3 + step;
    c.default_qty_value = level * (lower + 0.75 * step);
    Book b(c, [](Book& s, int i) {
        if (i == 1) { s.held(); s.strategy_entry("cash", true); }
    }, 0.01, 1, step);
    return compare(b, bars(), 0, 0, lower, {{"cash", lower, "", 2, -1, level}});
}

// #1218 2026-12-01: the exit stop and the limit reversal share a group name. The limit
// rests for two more bars after the stop takes the long, then opens both units.
Result resting_limit_after_a_stop_exit() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.entry("held", true, 1);
        if (i != 1) return;
        s.held();
        s.strategy_exit("guard", "held", missing, level - 2, missing, missing, missing,
                        100, "", missing, "pair");
        s.strategy_entry("limit", false, level + 3, missing, 1, "", "pair", 1);
    });
    Bars feed = bars();
    feed[2] = {level - 3, level - 1, level - 4, level - 2, 1, origin + 2 * interval};
    feed[4].high = level + 4;
    return compare(b, feed, 1, 1, -2, {{"held", 1, "guard", 1, 2, level, level - 3},
                                      {"limit", -2, "", 4, -1, level + 3}});
}

Result half_close_then_turn(bool any) {
    Config c = settings(2);
    c.close_entries_rule_any = any;
    constexpr double lot = 4, turn = 3, half = lot / 2;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.entry("first", false, lot);
        if (i == 1) s.entry("second", false, lot);
        if (i != 2) return;
        s.held();
        s.strategy_close("second", "partial", missing, 50);
        s.entry("turn", true, turn);
    });
    // Derived, not measured: closing two of eight shorts leaves six,
    // so the turn buys nine.
    // Recorded on TradingView (2026-12-03): under ANY it takes both whole lots,
    // and the close doesn't trade. One of its nine units is left to open.
    if (any)
        return compare(b, bars(), -2 * lot, 2, 1,
                       {{"first", -lot, "turn", 1, 3, level, level},
                        {"second", -lot, "turn", 2, 3, level, level},
                        {"turn", 1, "", 3, 5, level, level}});
    // FIFO takes the two from the first lot. The turn closes the other six
    // and opens three.
    const double first_left = lot - half;
    return compare(b, bars(), -2 * lot, 2, turn,
                   {{"first", -half, "Close entry(s) order second", 1, 3, level, level, "partial"},
                    {"first", -first_left, "turn", 1, 3, level, level},
                    {"second", -lot, "turn", 2, 3, level, level},
                    {"turn", turn, "", 3, 5, level, level}});
}
// #1236 2026-12-03: FIFO charges the named half close to the oldest lot.
// The turn buys the remaining shorts and opens its own three units.
Result first_in_first_out_half_close() { return half_close_then_turn(false); }
// #1236 2026-12-03: the turn takes both whole lots under ANY.
Result any_lot_half_close() { return half_close_then_turn(true); }

// #1167 2026-11-30: cancelling the first lot's own bracket restores its size to the
// turn. The close still takes that lot and the turn takes the other one.
Result cancel_the_closed_lots_bracket() {
    Book b(settings(3), [](Book& s, int i) {
        if (i == 0) {
            s.entry("first", true, 1);
            s.strategy_exit("guard", "first", level * 2, level / 2);
        }
        if (i == 1) s.entry("second", true, 1);
        if (i != 2) return;
        s.held();
        s.strategy_close("first");
        s.strategy_cancel("guard");
        s.entry("turn", false, 1);
    });
    return compare(b, bars(), 2, 2, -2, {{"first", 1, "Close entry(s) order first", 1, 3},
                                        {"second", 1, "turn", 2, 3}, {"turn", -2, "", 3}});
}

// #1044 2026-11-26: two closes of the old id find nothing after the whole-position close.
Result two_closes_of_the_old_id() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_close_all();
        s.strategy_entry("turn", false);
        s.strategy_close("held", "first close");
        s.strategy_close("held", "second close");
    });
    return compare(b, bars(), 1, 1, -1, {{"held", 1, "whole position", 1, 3},
                                        {"turn", -1, "", 3}}, false,
                   {"turn", "Close entry(s) order held"});
}

// #1263 2026-12-04; #1292 2026-12-04, 2026-12-05: the replacement sells the
// held unit before the whole close. Later bars reach the buy limit, then the sell limit.
Result repeated_default_turn_beside_limits() {
    Config c = settings(2);
    c.close_entries_rule_any = true;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_entry("turn", false, missing, missing, missing, "first call");
        s.strategy_close_all();
        s.strategy_order("below", true, 1, level - 2);
        s.strategy_order("above", false, 1, level + 2);
        s.strategy_entry("turn", false, missing, missing, missing, "second call");
    });
    Bars feed = bars();
    feed[4].low = level - 3;
    feed[5].high = level + 3;
    return compare(b, feed, 1, 1, 0, {{"held", 1, "turn", 1, 3, level, level, "second call"},
                                      {"below", 1, "above", 4, 5, level - 2, level + 2}});
}

// #1053 2026-11-26 (process_orders_on_close not stated): the named close
// precedes the turn. This row places both at the closing print.
Result partial_close_at_the_closing_print() {
    Book b(settings(3, true), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("first", true);
        if (i == 1) s.strategy_entry("second", true);
        if (i != 2) return;
        s.held();
        s.strategy_close("first");
        s.strategy_entry("turn", false);
    });
    return compare(b, bars(), 2, 2, -1, {{"first", 1, "Close entry(s) order first", 0, 2},
                                        {"second", 1, "turn", 1, 2}, {"turn", -1, "", 2}});
}

// #1146 2026-11-29: close before both entries. The buy called last trades ahead of the sell.
Result close_then_sell_then_buy() {
    Book b(settings(3, true), [](Book& s, int i) {
        if (i == 0) s.entry("held", true, 1);
        if (i != 2) return;
        s.held();
        s.strategy_close("held");
        s.entry("sell", false, 1);
        s.entry("buy", true, 1);
    });
    return compare(b, bars(), 1, 1, 1, {{"held", 1, "Close entry(s) order held", 0, 2},
                                       {"buy", 1, "sell", 2, 2}, {"buy", 1, "", 2}});
}

// Derived, not measured: the turn takes the only long unit, so
// close_all has nothing left to close and the new short stays open.
Result close_all_after_one_turn() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_entry("turn", false);
        s.strategy_close_all();
    });
    return compare(b, bars(), 1, 1, -1, {{"held", 1, "turn", 1, 3, level, level},
                                         {"turn", -1, "", 3, 5, level, level}});
}

// With the magnifier on, the sell stop opens a short at the touch.
// The buy limit closes it at once even though it was called first.
Result sell_stop_beside_a_buy_limit() {
    constexpr double touch = level - 3;
    Book b(settings(), [](Book& s, int i) {
        if (i != 1) return;
        s.held();
        s.strategy_entry("limit", true, touch);
        s.strategy_entry("stop", false, missing, touch);
    });
    Bars feed = bars(4 * 24, level, day / 24);
    feed[2 * 24 + 6].low = touch;
    return compare(b, feed, 0, 0, 0,  // Measured on TradingView (2026-12-08): flat after the touch.
                   {{"stop", -1, "limit", 2, 2, touch, touch, "", true, true}},  // Measured on TradingView (2026-12-08): the limit closes the short at the same price and time.
                   true, {}, 4 * 24);
}

// #1144 2026-12-03: the higher buy limit was placed first, but the lower buy is
// listed first when both limits fill at the same open.
Result two_buy_limits_at_one_open() {
    Book b(settings(2), [](Book& s, int i) {
        if (i != 1) return;
        s.held();
        s.strategy_order("higher", true, 2, level + 1);
        s.strategy_order("lower", true, 3, level - 1);
    });
    Bars feed = bars();
    const double gap = level - 2;
    feed[2] = {gap, gap, gap, gap, 1, origin + 2 * interval};
    return compare(b, feed, 0, 0, 5, {{"lower", 3, "", 2, -1, gap}, {"higher", 2, "", 2, -1, gap}});
}

// #1478 2026-12-08: two stops are reached at the same open. Both are reissued
// while short and neither is marketable before the gap. The short's stop
// takes it whole; the admitted long carries that short and is called whole.
Result gap_through_two_resting_stops() {
    constexpr double capital = 160'000, point = 4, at = 80, stop = at * 1.003, gap = 80.75;
    Config c = settings();
    c.initial_capital = capital;
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = 99;
    Book b(c, [](Book& s, int i) {
        const double position = s.live_position_size();
        if (i == 2) s.held();
        if (position < 0) {
            s.strategy_exit("guard", "short", missing, stop);
            s.strategy_entry("long", true, missing, stop);
        } else if (position > 0) {
            s.strategy_close("long");
        } else if (i == 0) {
            s.strategy_entry("short", false);
        } else {
            s.strategy_cancel("long");
        }
    }, 0.01, point, 1);
    Bars feed = bars(5, at);
    feed[3] = {gap, gap, gap, gap, 1, origin + 3 * interval};
    feed[4] = {gap, gap, gap, gap, 1, origin + 4 * interval};
    const double short_qty = std::floor(capital * 0.99 / (at * point));
    const double own = std::floor(capital * 0.99 / (stop * point));
    return compare(b, feed, -short_qty, 1, 0,
                   {{"short", -short_qty, "guard", 1, 3, at, gap, "", true},
                    {"long", short_qty + own, "Margin call", 3, 3, gap, gap, "", true, true}});
}

// #1057 2026-11-26: cancelling the held id leaves its named close due at the next open.
Result cancel_the_id_after_its_close() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_close("held");
        s.strategy_cancel("held");
    });
    return compare(b, bars(), 1, 1, 0, {{"held", 1, "Close entry(s) order held", 1, 3}});
}

// #1131 2026-11-29: a whole-book cancellation on the closing bar also withdraws the close.
Result cancel_all_after_a_named_close() {
    Book b(settings(0, true), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_close("held");
        s.strategy_cancel_all();
    });
    return compare(b, bars(), 1, 1, 1, {{"held", 1, "", 0}});
}

// #1227 2026-12-02: after close_all, write three short limits in one cancel group.
// Only the nearest limit is reached first; nothing has withdrawn it.
Result short_limits_written_after_close_all() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_close_all();
        s.strategy_entry("near", false, level + 2, missing, 1, "", "limits", 1);
        s.strategy_entry("middle", false, level + 4, missing, 1, "", "limits", 1);
        s.strategy_entry("far", false, level + 6, missing, 1, "", "limits", 1);
    });
    Bars feed = bars();
    feed[4].high = level + 8;
    return compare(b, feed, 1, 1, -1, {{"held", 1, "whole position", 1, 3},
                                      {"near", -1, "", 4, -1, level + 2}}, false,
                   {"near", "middle", "far"});
}

// #1046 2026-11-26: two different short ids, with a second close of the long between
// them. Only the first short gets a lot at a cap of one.
Result two_short_ids_behind_a_close() {
    Book b(settings(1), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_close("held", "first close");
        s.strategy_entry("first", false);
        s.strategy_close("held", "second close");
        s.strategy_entry("second", false);
    });
    return compare(b, bars(), 1, 1, -1, {{"held", 1, "Close entry(s) order held", 1, 3},
                                        {"first", -1, "", 3}});
}

// #1056 2026-11-26: a repeated turn before close_all leaves the book flat.
// partial: checks only the held lot and when it closed; the closer was not reported.
Result close_all_after_a_repeated_turn() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_entry("turn", false);
        s.strategy_entry("turn", false);
        s.strategy_close_all();
    });
    return compare(b, bars(), 1, 1, 0, {{"held", 1, "closed", 1, 3}});
}

// #1058 2026-11-26: a named close between repeated turns leaves the book flat.
// partial: checks only the held lot and when it closed; the closer was not reported.
Result named_close_between_repeated_turns() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_entry("turn", false);
        s.strategy_close("held");
        s.strategy_entry("turn", false);
    });
    return compare(b, bars(), 1, 1, 0, {{"held", 1, "closed", 1, 3}});
}

// #1146 2026-11-29: with one long already held, a second long called ahead of the
// sell is at the cap. The sell takes the first long and opens one short.
Result add_at_the_cap_before_a_turn() {
    Book b(settings(1, true), [](Book& s, int i) {
        if (i == 0) s.entry("held", true, 1);
        if (i != 2) return;
        s.held();
        s.entry("add", true, 1);
        s.entry("turn", false, 1);
    });
    return compare(b, bars(), 1, 1, -1, {{"held", 1, "turn", 0, 2}, {"turn", -1, "", 2}});
}

// #1438 2026-12-07: a sell stop admitted while long still fills into an existing
// short at a cap of one. It keeps both its own unit and the long's unit.
Result sell_stop_admitted_before_another_short() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.entry("held", true, 1);
        if (i == 1) {
            s.held();
            s.strategy_entry("waiting", false, missing, level - 4, 1);
            s.strategy_close("held");
        }
        if (i == 2) s.strategy_entry("nearer", false, missing, level - 2, 1);
    });
    Bars feed = bars();
    feed[3].low = level - 3;
    feed[4].low = level - 5;
    return compare(b, feed, 1, 1, -3, {{"held", 1, "Close entry(s) order held", 1, 2},
                                      {"nearer", -1, "", 3, -1, level - 2},
                                      {"waiting", -2, "", 4, -1, level - 4}});
}

// #1055 2026-11-26: after the close, the new long can take its place on the same open.
Result same_side_entry_behind_the_close() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", true);
        if (i != 2) return;
        s.held();
        s.strategy_close("held");
        s.strategy_entry("next", true);
    });
    Bars feed = bars();
    // Separate the next open from both closes.
    feed[3] = {level + 2, level + 3, level, level, 1, origin + 3 * interval};
    return compare(b, feed, 1, 1, 1, {{"held", 1, "Close entry(s) order held", 1, 3, level, level + 2},
                                     {"next", 1, "", 3, -1, level + 2}});
}

// #1222 2026-12-02: two closes and two entries at the closing print. The old side
// cannot re-enter. The half-equity case had no commission or prior calls.
Result reentry_of_the_just_closed_id() {
    Config c = settings(1, true);
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = 50;
    const double units = c.initial_capital / 2 / level;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.strategy_entry("old", true);
        if (i != 2) return;
        s.held();
        s.strategy_close("old");
        s.strategy_entry("other", false);
        s.strategy_close("other");
        s.strategy_entry("old", true);
    });
    return compare(b, bars(), units, 1, -units, {{"old", units, "Close entry(s) order old", 0, 2},
                                                {"other", -units, "", 2}});
}

// #1378 2026-12-06: at full margin, a market reversal too large for the account
// takes the held lot under its own id and opens nothing.
Result unaffordable_turn_at_full_margin() {
    const Config c = settings(0);
    const double funded = c.initial_capital / level;
    Book b(c, [funded](Book& s, int i) {
        if (i == 0) s.entry("held", true, funded / 2);
        if (i != 2) return;
        s.held();
        s.entry("turn", false, funded * 2);
    });
    return compare(b, bars(), funded / 2, 1, 0, {{"held", funded / 2, "turn", 1, 3}});
}

// #1137 2026-11-29; #1131 2026-11-29: the first reading gives the order of
// the new lots; the second gives the bracket, extra lot and trim size.
// A whole-position close on the next bar shows both new lots in order.
Result trim_then_turn_at_the_closing_print() {
    double before_flatten = missing;
    Book b(settings(0, true), [&](Book& s, int i) {
        if (i == 0) {
            s.entry("first", false, 1);
            s.strategy_exit("guard", "first", level / 2, level * 2);
        }
        if (i == 1) s.strategy_order("extra", false, 1);
        if (i == 2) {
            s.held();
            s.strategy_close("first");
            s.strategy_cancel("guard");
            s.strategy_order("trim", true, 2);
            s.entry("new", true, 1);
        }
        if (i == 3) { before_flatten = s.live_position_size(); s.strategy_close_all(); }
    });
    const auto result = compare(b, bars(), -2, 2, 0,
                                {{"first", -1, "Close entry(s) order first", 0, 2},
                                 {"extra", -1, "trim", 1, 2}, {"trim", 1, "whole position", 2, 3},
                                 {"new", 1, "whole position", 2, 3}}, false,
                                {"Close entry(s) order first", "guard", "trim", "new"});
    if (result != Result::match || before_flatten == 2) return result;
    std::fprintf(stderr, "position after the trim and entry %g, expected 2\n", before_flatten);
    return Result::difference;
}

// A mark names the reading beside a table of the engine's own fills.
constexpr const char* off = nullptr;
constexpr auto mark_sell_then_buy_from_flat = off;
constexpr auto mark_market_turn_across_a_gap = off;
constexpr auto mark_cash_size_between_steps = off;
constexpr auto mark_resting_limit_after_a_stop_exit = off;
constexpr auto mark_first_in_first_out_half_close = off;
constexpr auto mark_cancel_the_closed_lots_bracket = off;
constexpr auto mark_two_closes_of_the_old_id = off;
constexpr auto mark_repeated_default_turn_beside_limits = off;
constexpr auto mark_partial_close_at_the_closing_print = off;
constexpr auto mark_close_then_sell_then_buy = off;
constexpr auto mark_close_all_after_one_turn = off;
constexpr auto mark_close_all_after_a_repeated_turn = off;
constexpr auto mark_named_close_between_repeated_turns = off;
constexpr auto mark_sell_stop_beside_a_buy_limit = off;
constexpr auto mark_two_buy_limits_at_one_open = off;
constexpr auto mark_gap_through_two_resting_stops = off;
constexpr auto mark_any_lot_half_close = off;
constexpr auto mark_cancel_the_id_after_its_close = off;
constexpr auto mark_cancel_all_after_a_named_close = off;
constexpr auto mark_short_limits_written_after_close_all = off;
constexpr auto mark_two_short_ids_behind_a_close = off;
constexpr auto mark_add_at_the_cap_before_a_turn = off;
constexpr auto mark_sell_stop_admitted_before_another_short = off;
constexpr auto mark_same_side_entry_behind_the_close = off;
constexpr auto mark_reentry_of_the_just_closed_id = off;
constexpr auto mark_unaffordable_turn_at_full_margin = off;
constexpr auto mark_trim_then_turn_at_the_closing_print = off;

// #1236: the named half close leaves six projected short units. The buy
// must carry those six plus its own three, regardless of lot attribution.
Result half_close_turn_transaction(bool any) {
    Config c = settings(2);
    c.close_entries_rule_any = any;
    constexpr double lot = 4, turn = 3, half = lot / 2;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.entry("first", false, lot);
        if (i == 1) s.entry("second", false, lot);
        if (i != 2) return;
        s.held();
        s.strategy_close("second", "partial", missing, 50);
        s.entry("turn", true, turn);
    });
    b.fixture_retain_all_events();
    const Bars feed = bars();
    b.run(feed.data(), static_cast<int>(feed.size()), "15", "15", false);
    if (b.last_run_status() != 0 || !b.last_error().empty() || b.before != -2 * lot
        || b.starting_lots != 2 || b.starting_trades != 0) {
        std::fprintf(stderr, "turn setup: status %d, error '%s', position %g, lots %d, trades %d\n",
                     b.last_run_status(), b.last_error().c_str(), b.before, b.starting_lots, b.starting_trades);
        return Result::not_compared;
    }

    int fills = 0;
    double submitted = missing;
    for (const auto& event : b.native_events(0)) {
        if (!event.command) continue;
        const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command);
        if (!fill || fill->request().label != "turn") continue;
        ++fills;
        if (const auto* tx = std::get_if<native_order::Transact>(&fill->request().intent))
            submitted = tx->signed_units;
    }
    constexpr double expected = 2 * lot - half + turn;
    if (fills == 1 && submitted == expected) return Result::match;
    std::fprintf(stderr, "turn applied %d times, signed transaction %g; expected one buy of %g\n",
                 fills, submitted, expected);
    return Result::difference;
}

Result fifo_half_close_turn_transaction() { return half_close_turn_transaction(false); }
Result any_half_close_turn_transaction() { return half_close_turn_transaction(true); }

template<class Visit>
bool read_pending(const Book& s, int bar, Visit visit) {
    const int count = s.pending_order_count();
    for (int j = 0; j < count; ++j) {
        pf_pending_order_v1_t order{};
        const int status = s.pending_intent_view().copy_v1(j, &order);
        if (status != 0) {
            std::fprintf(stderr, "NOT COMPARED: bar %d pending row %d of %d: copy_v1 returned %d expected 0\n",
                         bar, j, count, status);
            return false;
        }
        visit(order);
    }
    return true;
}

// The sell stop has never opened a lot. A fill on another label cannot
// end the relative exit waiting for the stop's first lot (K5, P5).
Result resting_entry_keeps_relative_exit_across_turns() {
    double after_sell = missing, after_buy = missing;
    struct Pending {
        bool readable = false;
        int stops = 0, exits = 0;
        pf_pending_order_v1_t stop{}, exit{};
    } before, after;
    Book b(settings(2, true), [&](Book& s, int i) {
        if (i == 0) s.entry("initial", true, 1);
        if (i == 1) {
            s.held();
            s.strategy_entry("resting", false, missing, level - 4, 1);
            s.strategy_exit("profit", "resting", missing, missing, missing,
                            missing, missing, 100, "", missing, "", 2);
        }
        if (i == 2 || i == 4) {
            auto& pending = i == 2 ? before : after;
            pending.readable = read_pending(s, i, [&](const pf_pending_order_v1_t& order) {
                const std::string_view id(order.id);
                if (id == "resting") { ++pending.stops; pending.stop = order; }
                if (id == "profit") { ++pending.exits; pending.exit = order; }
            });
        }
        if (i == 2) s.entry("sell", false, 1);
        if (i == 3) { after_sell = s.live_position_size(); s.entry("buy", true, 1); }
        if (i == 4) after_buy = s.live_position_size();
    }, 1);
    auto feed = bars(8);
    feed[5].low = level - 4;
    feed[6].low = level - 6;
    const auto result = compare(b, feed, 1, 1, 0,
        {{"initial", 1, "sell", 0, 2}, {"sell", -1, "buy", 2, 3},
         {"buy", 1, "resting", 3, 5}, {"resting", -1, "profit", 5, 6, level - 4, level - 6}});
    // Rules 4, 15 and 16 (RULES.md:68,147,150): the other entries turn +1 to -1 and back.
    if (after_sell != -1 || after_buy != 1) {
        std::fprintf(stderr, "NOT COMPARED: positions %g/%g, expected -1/+1\n", after_sell, after_buy);
        return Result::not_compared;
    }
    for (const auto* p : {&before, &after}) {
        const int bar = p == &before ? 2 : 4;
        // Rules 9 and 15 (RULES.md:88,147): one named exit waits with its entry across both turns.
        if (!p->readable || p->stops != 1 || p->exits != 1) {
            std::fprintf(stderr, "NOT COMPARED: bar %d readable %d expected 1, resting/profit rows %d/%d expected 1/1\n",
                         bar, int(p->readable), p->stops, p->exits);
            return Result::not_compared;
        }
        const auto& stop = p->stop;
        const auto& exit = p->exit;
        // Rule 4 (RULES.md:68): sell the held unit plus one of its own at the submitted stop.
        if (stop.is_long || stop.qty != 2 || stop.stop_price != level - 4 || !std::isnan(stop.limit_price)) {
            std::fprintf(stderr, "bar %d resting: %s %g stop %g limit %g, expected sell 2 stop 60 only\n",
                         bar, stop.is_long ? "buy" : "sell", stop.qty, stop.stop_price, stop.limit_price);
            return Result::difference;
        }
        // Rules 9, 12a and 16 (RULES.md:88,111,150): no lot yet to size or price the two-tick profit.
        if (std::string_view(exit.from_entry) != "resting" || exit.profit_ticks != 2 ||
            !std::isnan(exit.qty) || !std::isnan(exit.limit_price)) {
            std::fprintf(stderr, "bar %d profit: parent %s ticks %g qty %g limit %g, "
                         "expected resting, 2 ticks, unresolved quantity and limit\n",
                         bar, exit.from_entry, exit.profit_ticks, exit.qty, exit.limit_price);
            return Result::difference;
        }
    }
    return result;
}

// Inspect the working orders in the sending calculation. A fill-time cap
// can leave the same final position while wrongly accepting the second sell.
Result entry_cap_uses_the_projected_side() {
    for (int cap : {1, 2}) {
        auto c = settings(cap);
        c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        c.default_qty_value = 3.125; // eight units on this flat feed
        int first = 0, second = 0;
        bool readable = false;
        Book b(c, [&](Book& s, int i) {
            if (i == 0) s.entry("held", true, 5);
            if (i != 2) return;
            s.held();
            s.strategy_entry("first", false);
            s.strategy_entry("second", false);
            readable = read_pending(s, i, [&](const pf_pending_order_v1_t& order) {
                if (order.is_long) return;
                const std::string_view id(order.id);
                first += id == "first";
                second += id == "second";
            });
        });
        const auto feed = bars();
        const auto result = cap == 1
            ? compare(b, feed, 5, 1, -8, {{"held", 5, "first", 1, 3}, {"first", -8, "", 3}})
            : compare(b, feed, 5, 1, -16, {{"held", 5, "first", 1, 3},
                                            {"first", -8, "", 3}, {"second", -8, "", 3}});
        if (!readable) {
            std::fprintf(stderr, "NOT COMPARED: cap %d pending sells unreadable, expected both calls observed\n", cap);
            return Result::not_compared;
        }
        if (result != Result::match) return result;
        // Rules 4, 6 and 18 (RULES.md:68,77,158-161): the first sell projects one
        // short lot of 8. Only cap 2 admits the second sell in this calculation.
        if (first != 1 || second != cap - 1) {
            std::fprintf(stderr, "cap %d: working sells at the call %d/%d, expected 1/%d\n",
                         cap, first, second, cap - 1);
            return Result::difference;
        }
    }
    return Result::match;
}

// Check both the lack of a price at the call and the position at the open.
Result partial_market_close_has_no_limit() {
    Config c = settings();
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = 12.5;
    int entries = 0, closes = 0;
    Book b(c, [&](Book& s, int i) {
        if (i == 0) s.strategy_entry("held", false);
        if (i != 2) return;
        s.held();
        s.strategy_entry("buy", true);
        s.strategy_entry("held", false);
        entries = s.pending_order_count();
        s.strategy_close("held", "partial", missing, 50);
        for (int j = 0; j < s.pending_order_count(); ++j) {
            pf_pending_order_v1_t order{};
            if (s.pending_intent_view().copy_v1(j, &order)) { closes = -1; return; }
            if (std::string_view(order.id) == "__close__held" && order.qty == 16
                && std::isnan(order.limit_price) && std::isnan(order.stop_price)) ++closes;
        }
    });
    const auto feed = bars();
    b.run(feed.data(), static_cast<int>(feed.size()), "15", "15", false);
    if (b.last_run_status() != 0 || !b.last_error().empty() || b.before != -32
        || b.starting_lots != 1 || entries != 2) {
        std::fprintf(stderr, "NOT COMPARED: status %d expected 0; error '%s' expected '';"
                     " held %g expected -32; lots %d expected 1; queued entries %d expected 2\n",
                     b.last_run_status(), b.last_error().c_str(), b.before, b.starting_lots, entries);
        return Result::not_compared;
    }
    // Derived from rules 7 and 13, not measured: the two buys trade
    // before the 64-unit sale, leaving a short of 16.
    if (closes == 1 && b.live_position_size() == -16 && !b.pending_order_count()) return Result::match;
    std::fprintf(stderr, "partial market closes %d/1 position %g/-16 pending %d/0\n",
                 closes, b.live_position_size(), b.pending_order_count());
    return Result::difference;
}

Result priced_entry_keeps_its_quantity_at_the_close() {
    Book b(settings(1, true), [](Book& s, int i) {
        if (i == 0) s.entry("held", false, 5);
        if (i != 2) return;
        s.held();
        s.strategy_entry("buy", true, level + 1, missing, 2);
    });
    return compare(b, bars(), -5, 1, 2, {{"held", -5, "buy", 0, 2, level, level},
                                         {"buy", 2, "", 2, -1, level}});
}

// The closing print reaches the stop. The next open reaches only the
// limit: the order can fill there only if that first print armed it.
// Derived from the rule (a stop-limit fills at the first point at or
// better than its limit, the triggering point included); no
// TradingView reading of this shape.
Result closing_print_arms_the_working_stop_limit() {
    for (bool buy : {false, true}) {
        const double sign = buy ? 1 : -1;
        const double limit = level - sign * 2;
        const double better = limit - sign;
        Book b(settings(2, true), [&](Book& s, int i) {
            if (i == 0) s.entry("held", !buy, 3);
            if (i != 2) return;
            s.held();
            s.strategy_entry("resting", buy, limit, level, 2);
        }, 1);
        auto feed = bars();
        for (std::size_t i = 3; i < feed.size(); ++i)
            feed[i] = {better, better, better, better, 1, feed[i].timestamp};
        const auto result = compare(b, feed, -sign * 3, 1, sign * 2,
            {{"held", -sign * 3, "resting", 0, 3, level, better},
             {"resting", sign * 2, "", 3, -1, better}});
        if (result != Result::match) return result;
    }
    return Result::match;
}

// A percentage exit has no contracts to reserve before its own entry
// fills. The unrelated open lot is a different size; the entry's explicit
// operand is not a filled lot either.
Result exit_waits_for_its_named_lot() {
    int legs = 0;
    bool readable = true;
    double before_fill = missing;
    Book b(settings(2), [&](Book& s, int i) {
        if (i == 0) s.entry("held", true, 8);
        if (i != 2) return;
        s.held();
        s.strategy_entry("pending", false, level + 4, missing, 4);
        s.strategy_exit("half", "pending", level - 8, missing,
                        missing, missing, missing, 50);
        for (int n = 0; n < s.pending_order_count(); ++n) {
            pf_pending_order_v1_t row{};
            if (s.pending_intent_view().copy_v1(n, &row) != 0) {
                readable = false;
                continue;
            }
            if (std::string_view(row.id) == "half" && std::string_view(row.from_entry) == "pending") {
                ++legs;
                before_fill = row.qty;
            }
        }
    });
    auto feed = bars();
    feed[3].high = level + 4;
    feed[4].low = level - 8;
    const auto result = compare(b, feed, 8, 1, -2,
        {{"held", 8, "pending", 1, 3}, {"pending", -2, "half", 3, 4}, {"pending", -2, "", 3}});
    if (!readable || legs != 1) {
        std::fprintf(stderr, "NOT COMPARED: readable=%d expected 1, pending exit rows=%d expected 1\n",
                     int(readable), legs);
        return Result::not_compared;
    }
    if (result != Result::match) return result;
    if (std::isnan(before_fill)) return Result::match;
    std::fprintf(stderr, "exit reserved %g contracts before its first lot; expected unsized\n", before_fill);
    return Result::difference;
}

// A pending sell limit of this id has not moved P. Replacing it with a
// market add to the held long must retain only the new buy in the queue.
Result market_recall_replaces_staged_limit() {
    Config c = settings(2);
    c.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    c.commission_value = 1;
    int prior = 0;
    Book b(c, [&](Book& s, int i) {
        if (i == 0) s.entry("held", true, 3);
        if (i != 2) return;
        s.held();
        s.strategy_entry("next", false, level + 8, missing, 2);
        pf_pending_order_v1_t order{};
        prior = s.pending_order_count() == 1 && !s.pending_intent_view().copy_v1(0, &order)
            && std::string_view(order.id) == "next" && order.limit_price == level + 8
            && !order.is_long && order.qty == 5;
        s.entry("next", true, 1);
    });
    const auto result = compare(b, bars(), 3, 1, 4, {{"held", 3, "", 1}, {"next", 1, "", 3}});
    if (prior != 1) {
        std::fprintf(stderr, "NOT COMPARED: %d sell limits before the market recall, expected 1\n", prior);
        return Result::not_compared;
    }
    return result;
}

// Four long units need 512. After all entry fees the book has 510,
// whether the buy opens from flat or first closes a one-unit short.
Result opening_margin_counts_the_whole_market_ticket() {
    for (bool has_short : {false, true}) {
        Config c = settings();
        c.initial_capital = has_short ? 530 : 520;
        c.margin_long = c.margin_short = 100;
        c.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        c.commission_value = 10;
        Book b(c, [&](Book& s, int i) {
            if (i == 0 && has_short) s.entry("prior", false, 1);
            if (i == 2) { s.held(); s.entry("buy", true, 4); }
        }, 1, 2, 1);
        b.fixture_retain_all_events();
        const auto feed = bars();
        b.run(feed.data(), static_cast<int>(feed.size()), "15", "15", false);
        int buys = 0, calls = 0;
        double opened = missing, closed = missing, ticket = missing, buy_price = missing;
        double called = missing, call_price = missing, call_fee = missing;
        std::int64_t buy_time = -1, call_time = -1;
        std::uint64_t buy_seq = 0, call_seq = 0;
        for (const auto& e : b.native_events(0)) {
            if (!e.command) continue;
            const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*e.command);
            if (!fill) continue;
            if (fill->request().label == "buy") {
                ++buys;
                opened = fill->opened_units; closed = fill->closed_units;
                ticket = fill->current_ticket; buy_price = fill->resolved_price;
                buy_time = fill->effective_time_ms(); buy_seq = fill->ordinal;
            } else if (fill->request().comment == "Margin call") {
                ++calls;
                called = fill->closed_units; call_price = fill->resolved_price;
                call_fee = fill->current_ticket;
                call_time = fill->effective_time_ms(); call_seq = fill->ordinal;
            }
        }
        const double prior = has_short ? 1 : 0;
        const auto open_time = origin + 3 * interval;
        if (b.last_run_status() != 0 || !b.last_error().empty() || b.before != -prior
            || buys != 1 || opened != 4 || closed != prior || ticket != 10
            || buy_price != level || buy_time != open_time) {
            std::fprintf(stderr, "NOT COMPARED: status %d/0 error '%s'/'' prior %g/%g; buys %d/1,"
                " opened %g/4 closed %g/%g fee %g/10 price %g/%g time %lld/%lld\n",
                b.last_run_status(), b.last_error().c_str(), b.before, -prior, buys, opened, closed,
                prior, ticket, buy_price, level, static_cast<long long>(buy_time),
                static_cast<long long>(open_time));
            return Result::not_compared;
        }
        if (calls != 1 || call_seq <= buy_seq || call_time != buy_time || call_price != level
            || called != 1 || call_fee != 10 || b.live_position_size() != 3) {
            std::fprintf(stderr, "prior %g: calls %d/1 units %g/1 price %g/%g fee %g/10,"
                " time %lld/%lld after buy %d/1 final %g/3\n", -prior, calls, called, call_price,
                level, call_fee, static_cast<long long>(call_time), static_cast<long long>(buy_time),
                int(call_seq > buy_seq), b.live_position_size());
            return Result::difference;
        }
        const int expected_trades = has_short ? 2 : 1;
        const auto lots = b.native_open_lots(level);
        if (b.trade_count() != expected_trades || lots.size() != 1) {
            std::fprintf(stderr, "NOT COMPARED: fee allocation needs %d closed lots and 1 open lot;"
                         " got %d and %zu\n", expected_trades, b.trade_count(), lots.size());
            return Result::not_compared;
        }
        // One ticket is divided over the buy's one closed and four opened
        // units (just the four opened units from flat). Each later close
        // pays its own ticket.
        const double entry_share = ticket / (closed + opened);
        const double seed_fee = has_short ? b.get_trade(0).commission : 0.0;
        const double expected_seed_fee = has_short ? 10 + entry_share : 0.0;
        const double liquidated_fee = b.get_trade(expected_trades - 1).commission;
        if (seed_fee != expected_seed_fee || liquidated_fee != call_fee + entry_share
            || lots.front().entry_commission != 3 * entry_share) {
            std::fprintf(stderr, "commission recorded/expected: seed %g/%g, called unit %g/%g,"
                         " open lot %g/%g\n", seed_fee, expected_seed_fee, liquidated_fee,
                         call_fee + entry_share, lots.front().entry_commission, 3 * entry_share);
            return Result::difference;
        }
    }
    return Result::match;
}

struct Row {
    std::string_view name;
    Result (*check)();
    const char* mark;
};

#define ROW(shape) {"reversal_rules_a_" #shape, shape, mark_##shape}
constexpr Row rows[] = {
    {"reversal_rules_a_closing_print_arms_the_working_stop_limit",
     closing_print_arms_the_working_stop_limit, off},
    {"reversal_rules_a_resting_entry_keeps_relative_exit_across_turns",
     resting_entry_keeps_relative_exit_across_turns, off},
    {"reversal_rules_a_entry_cap_uses_the_projected_side", entry_cap_uses_the_projected_side, off},
    {"reversal_rules_a_opening_margin_counts_the_whole_market_ticket",
     opening_margin_counts_the_whole_market_ticket, off},
    {"reversal_rules_a_market_recall_replaces_staged_limit", market_recall_replaces_staged_limit, off},
    {"reversal_rules_a_exit_waits_for_its_named_lot", exit_waits_for_its_named_lot, off},
    ROW(sell_then_buy_from_flat),
    ROW(market_turn_across_a_gap),
    ROW(cash_size_between_steps),
    ROW(resting_limit_after_a_stop_exit),
    ROW(first_in_first_out_half_close),
    ROW(cancel_the_closed_lots_bracket),
    ROW(two_closes_of_the_old_id),
    ROW(repeated_default_turn_beside_limits),
    ROW(partial_close_at_the_closing_print),
    ROW(close_then_sell_then_buy),
    ROW(close_all_after_one_turn),
    ROW(close_all_after_a_repeated_turn),
    ROW(named_close_between_repeated_turns),
    ROW(sell_stop_beside_a_buy_limit),
    ROW(two_buy_limits_at_one_open),
    ROW(gap_through_two_resting_stops),
    ROW(any_lot_half_close),
    ROW(cancel_the_id_after_its_close),
    ROW(cancel_all_after_a_named_close),
    ROW(short_limits_written_after_close_all),
    ROW(two_short_ids_behind_a_close),
    ROW(add_at_the_cap_before_a_turn),
    ROW(sell_stop_admitted_before_another_short),
    ROW(same_side_entry_behind_the_close),
    ROW(reentry_of_the_just_closed_id),
    ROW(unaffordable_turn_at_full_margin),
    ROW(trim_then_turn_at_the_closing_print),
    {"reversal_rules_a_fifo_half_close_turn_transaction", fifo_half_close_turn_transaction, off},
    {"reversal_rules_a_any_half_close_turn_transaction", any_half_close_turn_transaction, off},
    {"reversal_rules_a_partial_market_close_has_no_limit", partial_market_close_has_no_limit, off},
    {"reversal_rules_a_priced_entry_keeps_its_quantity_at_the_close",
     priced_entry_keeps_its_quantity_at_the_close, off},
};
#undef ROW
}  // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        for (const auto& row : rows) {
            if (row.name != argv[1]) continue;
            const Result result = row.check();
            if (result == Result::not_compared) {
                std::fprintf(stderr, "NOT COMPARED %s: starting conditions above\n", argv[1]);
                return 2;
            }
            std::printf("%s %s%s%s\n", result == Result::match ? "PASS" : "FAIL", argv[1],
                        row.mark ? "; engine only: " : "", row.mark ? row.mark : "");
            return result == Result::match ? 0 : 1;
        }
    }
    std::fprintf(stderr, "NOT COMPARED: row argument '%s', expected one registered row name\n",
                 argc == 2 ? argv[1] : "(absent or extra)");
    return 2;
}
