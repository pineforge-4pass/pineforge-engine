// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace pineforge;
using source::OrderLink;
using Piece = OrderLink::Piece;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t day = 86'400'000;

struct Strategy final : source::PineStrategyHost {
    OrderLink link{*this};

    Strategy(CommissionType type = CommissionType::PERCENT, double fee = 0, int entries = 1,
             double tick = 0.01, bool on_close = false) {
        syminfo_.mintick = syminfo_mintick_ = tick;
        syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital = 10'000;
        config_.pyramiding = entries;
        commission_type_ = type;
        config_.commission_type = static_cast<int>(type);
        commission_value_ = config_.commission_value = fee;
        config_.calc_on_every_history_tick = true;
        config_.process_orders_on_close = on_close;
        reset_run_state();
        link.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }
};

bool sale(double high, double limit, double units, std::size_t expected_open) {
    Strategy s;
    s.link.bar({100, 111, 99, 110, day, 0, 1}, [&](const Piece& point, bool closing) {
        if (point.close == 100) {
            s.link.most_loss_per_day(limit, false);
            s.link.entry("carry", true, none, none, units, {}, {}, 0);
        }
        if (!closing) return;
        OrderLink::Exit exit{};
        exit.id = "take";
        exit.from_entry = "carry";
        exit.qty = 1;
        exit.limit = 115;
        exit.percent = exit.stop = exit.profit = exit.loss = none;
        exit.trail_price = exit.trail_points = exit.trail_offset = none;
        s.link.exit(exit);
    });

    // The sale removes 10 of opening profit before the gain of 15 posts.
    // With two units, the one sold earns 5
    // since the open and the other loses 14 at the low: net loss 9.
    s.link.bar({110, high, 96, 108, 2 * day, 1, 2}, [&](const Piece& point, bool) {
        if (units == 1 && point.close == 96)
            s.link.entry("again", true, none, none, 1, {}, {}, 0);
    });
    s.link.end();
    const auto lots = s.native_open_lots(108);
    if (s.closed_trade_count() != 1 || lots.size() != expected_open) {
        std::cerr << "NOT COMPARED high " << high << " cap " << limit << " units " << units
                  << ": expected 1 closed and " << expected_open << " open, got " << s.closed_trade_count()
                  << " and " << lots.size() << '\n';
        return false;
    }
    const auto trade = s.closed_trade(0);
    if (trade.entry_bar_index != 0 || trade.entry_price != 100 || trade.exit_bar_index != 1
        || trade.exit_id != "take" || trade.exit_price != 115 || trade.pnl != 15) {
        std::cerr << "FAIL high " << high << " cap " << limit
                  << ": expected take 100 -> 115, gain 15"
                  << "; got " << trade.exit_id << ' ' << trade.entry_price << " -> "
                  << trade.exit_price << ", gain " << trade.pnl << '\n';
        return false;
    }
    for (const auto& lot : lots) {
        const char* name = units == 1 ? "again" : "carry";
        const double price = units == 1 ? 96 : 100;
        if (lot.entry_label != name || lot.signed_units != 1 || lot.entry_price != price
            || lot.entry_bar_index != (units == 1 ? 1 : 0)) {
            std::cerr << "FAIL high " << high << " cap " << limit << ": expected one " << name
                      << " at " << price << ", got " << lot.signed_units << ' ' << lot.entry_label
                      << " at " << lot.entry_price << '\n';
            return false;
        }
    }
    return true;
}

bool flat_after_cut(bool carried, double fee, double limit, std::size_t expected_closed) {
    Strategy s(CommissionType::CASH_PER_ORDER, fee);
    s.link.bar({100, 111, 99, 110, day, 0, 1}, [&](const Piece& point, bool closing) {
        if (point.close == 100) {
            s.link.most_loss_per_day(limit, false);
            s.link.entry("carry", true, none, none, 1, {}, {}, 0);
        }
        if (closing) s.link.order("cut", false, none, 99, 1, {}, {}, 0);
    });
    const auto time = carried ? 2 * day : day + 60'000;
    s.link.bar({110, 111, 96, 108, time, 1, carried ? 2 : 1}, [&](const Piece& point, bool) {
        if (point.close == 96) s.link.entry("again", true, none, none, 1, {}, {}, 0);
    });
    s.link.end();
    if (!s.closed_trade_count() || s.closed_trade(0).exit_id != "cut"
        || s.closed_trade(0).exit_price != 99) {
        std::cerr << "NOT COMPARED: expected cut at 99, got "
                  << (s.closed_trade_count() ? s.closed_trade(0).exit_id : "no trade")
                  << " at " << (s.closed_trade_count() ? s.closed_trade(0).exit_price : none) << '\n';
        return false;
    }
    const auto open = s.native_open_lots(108);
    if (expected_closed == 1) {
        if (s.closed_trade_count() == 1 && open.empty()) return true;
        std::cerr << "FAIL expected one closed trade and no open lots, got "
                  << s.closed_trade_count() << " closed and " << open.size() << " open\n";
        return false;
    }
    // The next entry meets the limit before the recovery.
    if (s.closed_trade_count() == 2 && open.empty()) {
        const auto retry = s.closed_trade(1);
        if (retry.entry_id == "again" && retry.entry_price == 96
            && retry.close_cause == execution::CloseCause::RiskLimit) return true;
        std::cerr << "FAIL expected loss close of again at entry 96, got "
                  << retry.entry_id << " at " << retry.entry_price << " closed by "
                  << retry.exit_comment << '\n';
        return false;
    }
    std::cerr << "FAIL expected two closed trades and no open lots, got "
              << s.closed_trade_count() << " closed and " << open.size() << " open\n";
    return false;
}

bool one_sale_of_two_lots() {
    Strategy s(CommissionType::PERCENT, 0, 2);
    s.link.bar({110, 111, 90, 100, day, 0, 1}, [&](const Piece& point, bool closing) {
        if (point.close == 110) s.link.entry("first", true, none, none, 1, {}, {}, 0);
        if (point.close == 90) s.link.entry("second", true, none, none, 1, {}, {}, 0);
        if (!closing) return;
        s.link.most_loss_per_day(5, false);
        s.link.order("both", false, none, none, 2, {}, {}, 0);
    });
    // The last look sees the first lot's posted loss of 10, not the second lot's gain.
    s.link.bar({100, 101, 99, 100, day + 60'000, 1, 1}, [&](const Piece& point, bool) {
        if (point.close == 101) s.link.entry("again", true, none, none, 1, {}, {}, 0);
    });
    s.link.end();
    if (s.closed_trade_count() != 2) {
        std::cerr << "NOT COMPARED: expected two sold lots, got " << s.closed_trade_count() << '\n';
        return false;
    }
    const auto first = s.closed_trade(0);
    const auto second = s.closed_trade(1);
    if (first.exit_id != "both" || second.exit_id != "both" || first.pnl != -10 || second.pnl != 10) {
        std::cerr << "NOT COMPARED: expected both -10 and both 10, got " << first.exit_id << ' '
                  << first.pnl << " and " << second.exit_id << ' ' << second.pnl << '\n';
        return false;
    }
    const auto lots = s.native_open_lots(100);
    // expectation corrected: one open lot -> none, because rule 21a looks after every lot, also the last.
    if (lots.empty()) return true;
    std::cerr << "FAIL expected the later call to be refused, got " << lots.size() << " open\n";
    return false;
}

void two_buys(Strategy& s, double limit, double units) {
    s.link.bar({100, 100, 100, 100, day, 0, 1}, [&](const Piece&, bool closing) {
        if (!closing) return;
        s.link.most_loss_per_day(limit, false);
        s.link.entry("first", true, none, none, units, {}, {}, 0);
        s.link.entry("second", true, none, none, units, {}, {}, 0);
    });
}

bool loss_trade(const Trade& trade, const char* id, int bar, double entry, double units,
                int close_bar, double price) {
    if (trade.is_long && trade.entry_id == id && trade.entry_bar_index == bar && trade.entry_price == entry
        && trade.qty == units && trade.exit_bar_index == close_bar && trade.exit_price == price
        && trade.exit_comment == source::kIntradayLossComment
        && trade.close_cause == execution::CloseCause::RiskLimit) return true;
    std::cerr << "FAIL expected long " << units << ' ' << id << " at " << bar << '@' << entry
              << " loss close at " << close_bar << '@' << price << ", got "
              << (trade.is_long ? trade.qty : -trade.qty) << ' ' << trade.entry_id
              << " at " << trade.entry_bar_index << '@' << trade.entry_price
              << ' ' << trade.exit_comment << " at " << trade.exit_bar_index << '@' << trade.exit_price << '\n';
    return false;
}

bool finished_flat(Strategy& s, int bar, std::size_t expected) {
    // Give the later market order another open in the same session.
    s.link.bar({100, 100, 100, 100, day + bar * 60'000, bar, 1}, [](const Piece&, bool) {});
    s.link.end();
    const auto open = s.native_open_lots(100).size();
    if (s.closed_trade_count() == expected && open == 0) return true;
    std::cerr << "NOT COMPARED expected " << expected << " closed and no open lots after the late call, got "
              << s.closed_trade_count() << " closed and " << open << " open\n";
    return false;
}

bool repeated_open(bool entry, double limit, double price) {
    Strategy s(CommissionType::CASH_PER_CONTRACT, 0.5, 2);
    two_buys(s, limit, 10);
    // At 90 the two lots have lost 200 plus 10 in fees. The stop costs
    // another 5. A new buy at 90 takes the loss from 215 to 220.
    s.link.bar({100, 101, 90, 90, day + 60'000, 1, 1}, [&](const Piece& point, bool closing) {
        if (point.close == 100) {
            OrderLink::Exit exit{};
            exit.id = "stop";
            exit.from_entry = "first";
            exit.qty = 10;
            exit.stop = 90;
            exit.percent = exit.limit = exit.profit = exit.loss = none;
            exit.trail_price = exit.trail_points = exit.trail_offset = none;
            s.link.exit(exit);
        }
        if (closing && entry) s.link.entry("entry", true, none, none, 10, {}, {}, 0);
    });
    const auto lots = s.native_open_lots(90);
    if (s.closed_trade_count() != 1 || lots.size() != 1) {
        std::cerr << "NOT COMPARED expected only the stop and one open lot, got "
                  << s.closed_trade_count() << " closed and " << lots.size() << " open\n";
        return false;
    }
    const auto stop = s.closed_trade(0);
    if (!stop.is_long || stop.entry_id != "first" || stop.entry_bar_index != 1 || stop.entry_price != 100
        || stop.exit_id != "stop" || stop.exit_bar_index != 1 || stop.exit_price != 90
        || stop.qty != 10 || stop.commission != 10 || lots.front().signed_units != 10) {
        std::cerr << "NOT COMPARED expected first 10 at 100, stop at 90, fees 10 and 10 left, got "
                  << stop.entry_id << ' ' << stop.qty << " at " << stop.entry_price << ", "
                  << stop.exit_id << " at " << stop.exit_price << ", fees " << stop.commission
                  << " and " << lots.front().signed_units << " left\n";
        return false;
    }
    // The low comes first, so only the open can close the position at 90.
    s.link.bar({90, 92, 89, 91, day + 120'000, 2, 1}, [&](const Piece&, bool closing) {
        if (closing) s.link.entry("late", true, none, none, 1, {}, {}, 0);
    });
    if (!finished_flat(s, 3, entry ? 3 : 2)) return false;
    return loss_trade(s.closed_trade(1), "second", 1, 100, 10, 2, price)
        && (!entry || loss_trade(s.closed_trade(2), "entry", 2, 90, 10, 2, price));
}

bool stop_at_open(bool buy) {
    Strategy s;
    const double open = buy ? 9.99 : 10.01;
    const double next = buy ? 10.50 : 9.50;
    s.link.bar({10, 10, 10, 10, day, 0, 1}, [&](const Piece&, bool closing) {
        if (!closing) return;
        s.link.most_loss_per_day(6, false);
        s.link.entry("held", buy, none, none, 701, {}, {}, 0);
    });
    s.link.bar({10, 10, 10, 10, day + 60'000, 1, 1}, [&](const Piece&, bool closing) {
        if (closing) s.link.order("stop", !buy, none, open, 700, {}, {}, 0);
    });
    // Derived from rules 21a and 22.
    // The stop leaves a loss of 0.01 at the open.
    // The next price sees the posted 7 less the last unit's gain of 0.50.
    s.link.bar({open, buy ? next : open, buy ? open : next, 10, day + 120'000, 2, 1},
               [](const Piece&, bool) {});
    s.link.end();
    if (s.closed_trade_count() != 2) {
        std::cerr << "NOT COMPARED: expected stop and loss close, got " << s.closed_trade_count() << '\n';
        return false;
    }
    const auto cut = s.closed_trade(0);
    const auto last = s.closed_trade(1);
    if (cut.is_long == buy && cut.entry_price == 10 && cut.exit_id == "stop" && cut.qty == 700
        && cut.exit_bar_index == 2 && cut.exit_price == open && last.is_long == buy && last.qty == 1
        && last.exit_bar_index == 2 && last.exit_price == next
        && last.exit_comment == source::kIntradayLossComment
        && last.close_cause == execution::CloseCause::RiskLimit) return true;
    std::cerr << "FAIL expected stop 700 at " << open << " and loss close 1 at " << next
              << ", got " << cut.exit_id << ' ' << cut.qty << " at " << cut.exit_price
              << " and " << last.exit_comment << ' ' << last.qty << " at " << last.exit_price << '\n';
    return false;
}

// Derived from rules 21a and 22.
// The two cuts belong to one fill. Only the first look sees a loss:
// removing the gain leaves -6, then that gain posts before the second cut.
bool equal_after_lot(int d) {
    Strategy s(CommissionType::PERCENT, 0, 3);
    const double prices[] = {100.0, 100.0 - 6 * d, 100.0, 100.0 + 6 * d};
    const char* ids[] = {"gain", "even", "loss"};
    for (int i = 0; i < 4; ++i) {
        const double p = prices[i];
        s.link.bar({p, p, p, p, day + i * 60'000, i, 1}, [&](const Piece&, bool closing) {
            if (!closing) return;
            if (i < 3) s.link.entry(ids[i], d > 0, none, none, 1, {}, {}, 0);
            else {
                s.link.most_loss_per_day(6, false);
                s.link.order("cut", d < 0, none, none, 2, {}, {}, 0);
            }
        });
    }
    s.link.bar({100, 101, 99, 100, day + 240'000, 4, 1}, [](const Piece&, bool) {});
    s.link.end();
    if (s.closed_trade_count() == 3) {
        const auto gain = s.closed_trade(0);
        const auto even = s.closed_trade(1);
        const auto last = s.closed_trade(2);
        if (gain.exit_id == "cut" && gain.pnl == 6 && even.exit_id == "cut" && even.pnl == 0
            && last.entry_id == "loss" && last.is_long == (d > 0) && last.exit_bar_index == 4
            && last.exit_price == 100 && last.pnl == -6 && last.exit_comment == source::kIntradayLossComment)
            return true;
    }
    std::cerr << "FAIL side " << d << ": expected two cuts and a loss close at 100, got "
              << s.closed_trade_count() << " trades\n";
    return false;
}

// Derived from rules 21a and 22.
// No order is due at the first extreme. Two units lose exactly 6 there.
bool equal_at_halt(int d) {
    Strategy s;
    s.link.bar({100, 100, 100, 100, day, 0, 1}, [&](const Piece&, bool closing) {
        if (!closing) return;
        s.link.most_loss_per_day(6, false);
        s.link.entry("held", d > 0, none, none, 2, {}, {}, 0);
    });
    const double at = 100 - 3 * d;
    s.link.bar({100, d > 0 ? 104 : at, d > 0 ? at : 96, 100, day + 60'000, 1, 1},
               [](const Piece&, bool) {});
    s.link.end();
    if (s.closed_trade_count() == 1) {
        const auto t = s.closed_trade(0);
        if (t.is_long == (d > 0) && t.entry_price == 100 && t.qty == 2 && t.exit_price == at
            && t.pnl == -6 && t.exit_comment == source::kIntradayLossComment) return true;
    }
    std::cerr << "FAIL side " << d << ": expected one loss close at " << at << ", got "
              << s.closed_trade_count() << " trades\n";
    return false;
}

void carry_winner(Strategy& s, int d) {
    s.link.bar({100, 100, 100, 100, day, 0, 1}, [&](const Piece&, bool closing) {
        if (!closing) return;
        s.link.most_loss_per_day(4, false);
        s.link.entry("carry", d > 0, none, none, 1, {}, {}, 0);
    });
}

// Derived from rules 21a and 22. Closing the old lot removes the
// opening profit before it posts. The new side then earns one point.
bool reverse_winner(int d, double profit) {
    Strategy s(CommissionType::PERCENT, 0, 2, 0.25, true);
    carry_winner(s, d);
    const double turn = 100 + d * profit;
    const double open = turn - d;
    s.link.bar({turn, turn, turn, turn, 2 * day, 1, 2}, [&](const Piece&, bool closing) {
        if (closing) s.link.order("turn", d < 0, none, none, 2, {}, {}, 0);
    });
    s.link.bar({open, open, open, open, 2 * day + 60'000, 2, 2}, [&](const Piece&, bool closing) {
        if (closing) s.link.entry("again", d < 0, none, none, 1, {}, {}, 0);
    });
    s.link.end();
    const auto lots = s.native_open_lots(open);
    if (!s.closed_trade_count() || s.closed_trade(0).entry_id != "carry"
        || s.closed_trade(0).exit_id != "turn" || s.closed_trade(0).pnl != profit) {
        std::cerr << "NOT COMPARED: expected carry to earn " << profit << " at " << turn << '\n';
        return false;
    }
    if (profit == 4 && s.closed_trade_count() == 2 && lots.empty()) {
        const auto t = s.closed_trade(1);
        if (t.entry_id == "turn" && t.is_long == (d < 0) && t.qty == 1
            && t.entry_bar_index == 1 && t.entry_price == turn && t.exit_bar_index == 2
            && t.exit_price == open && t.pnl == 1 && t.exit_comment == source::kIntradayLossComment
            && t.close_cause == execution::CloseCause::RiskLimit) return true;
    }
    if (profit == 3.75 && s.closed_trade_count() == 1 && lots.size() == 2
        && lots[0].entry_label == "turn" && lots[0].entry_price == turn && lots[0].signed_units == -d
        && lots[1].entry_label == "again" && lots[1].entry_price == open && lots[1].signed_units == -d)
        return true;
    std::cerr << "FAIL reversal at " << turn << ", next open " << open << ": got "
              << s.closed_trade_count() << " closed and " << lots.size() << " open\n";
    return false;
}

// Derived from rules 21a, 21d and 22. The close has no units at its
// turn at the next open. The waiting limit trades after that turn.
bool exit_winner(int d) {
    Strategy s(CommissionType::PERCENT, 0, 3, 0.25, true);
    carry_winner(s, d);
    const double base = 100 + 4 * d;
    const double open = base - d;
    s.link.bar({base, base, base, base, 2 * day, 1, 2}, [&](const Piece&, bool closing) {
        if (!closing) return;
        s.link.entry("waiting", d > 0, open, none, 1, {}, {}, 0);
        OrderLink::Exit exit{};
        exit.id = "take";
        exit.from_entry = "carry";
        exit.qty = 1;
        exit.limit = base;
        exit.percent = exit.stop = exit.profit = exit.loss = none;
        exit.trail_price = exit.trail_points = exit.trail_offset = none;
        s.link.exit(exit);
    });
    if (s.closed_trade_count() != 1 || s.closed_trade(0).exit_id != "take"
        || s.closed_trade(0).exit_bar_index != 1 || s.closed_trade(0).exit_price != base
        || s.closed_trade(0).pnl != 4 || !s.native_open_lots(base).empty()) {
        std::cerr << "NOT COMPARED: expected take at " << base << " to leave no units\n";
        return false;
    }
    s.link.bar({open, open, open, open, 2 * day + 60'000, 2, 2}, [&](const Piece&, bool closing) {
        if (closing) s.link.entry("late", d > 0, none, none, 1, {}, {}, 0);
    });
    const auto held = s.native_open_lots(open);
    if (s.closed_trade_count() != 1 || held.size() != 1 || held[0].entry_label != "waiting"
        || held[0].signed_units != d || held[0].entry_price != open || held[0].entry_bar_index != 2) {
        std::cerr << "FAIL expected only waiting at " << open << ", got " << held.size()
                  << " open and " << s.closed_trade_count() << " closed\n";
        return false;
    }
    s.link.bar({open, open, open, open, 3 * day, 3, 3}, [&](const Piece&, bool closing) {
        if (closing) s.link.entry("next", d > 0, none, none, 1, {}, {}, 0);
    });
    s.link.end();
    const auto lots = s.native_open_lots(open);
    if (s.closed_trade_count() == 1 && lots.size() == 2 && lots[0].entry_label == "waiting"
        && lots[1].entry_label == "next" && lots[1].signed_units == d && lots[1].entry_bar_index == 3)
        return true;
    std::cerr << "FAIL side " << d << ": expected waiting and next to remain open\n";
    return false;
}

bool same_tick_buys() {
    Strategy s(CommissionType::CASH_PER_ORDER, 1, 2);
    two_buys(s, 1, 1);
    s.link.bar({100, 101, 98, 99, day + 60'000, 1, 1}, [&](const Piece&, bool closing) {
        if (closing) s.link.entry("late", true, none, none, 1, {}, {}, 0);
    });
    return finished_flat(s, 2, 2)
        && loss_trade(s.closed_trade(0), "first", 1, 100, 1, 1, 100)
        && loss_trade(s.closed_trade(1), "second", 1, 100, 1, 1, 100);
}
} // namespace

int main() {
    bool ok = true;
    for (double high : {115.0, 116.0}) {
        // The sale of the last unit takes 10 off the day's opening equity.
        // Only the limit below 10 stops the later entry.
        ok &= sale(high, 9.99, 1, 0);
        ok &= sale(high, 10.01, 1, 1);
    }
    ok &= sale(115, 10.01, 2, 1);
    // The earlier entry fee counts in both the base and the last look.
    ok &= flat_after_cut(true, 0, 9.99, 1);
    // expectation corrected: 2 -> 1, because rule 21a looks after every lot, also the last.
    ok &= flat_after_cut(true, 1, 9.99, 1);
    // Bought today, the unit loses at most 2 while held. The sale fee
    // takes that to 3.
    ok &= flat_after_cut(false, 1, 2.5, 2);
    ok &= one_sale_of_two_lots();
    ok &= stop_at_open(true);
    ok &= stop_at_open(false);
    for (int d : {1, -1}) {
        ok &= equal_after_lot(d);
        ok &= equal_at_halt(d);
        ok &= reverse_winner(d, 4);
        ok &= reverse_winner(d, 3.75);
        ok &= exit_winner(d);
    }
    struct Row { bool entry; double limit, price; };
    constexpr Row rows[] = {
        {true, 212, 90},
        {true, 217, 89},
        {false, 212, 89},
        {true, 230, 89},
    };
    for (const auto& row : rows) {
        if (!repeated_open(row.entry, row.limit, row.price)) {
            std::cerr << "FAIL repeated open: entry " << row.entry << ", limit " << row.limit << '\n';
            ok = false;
        }
    }
    ok &= same_tick_buys();
    return ok ? 0 : 1;
}
