// SPDX-License-Identifier: Apache-2.0
#include "order_reading.hpp"
#include <orders/risk.hpp>
#include <pineforge/position_close_obligation.hpp>
#include <cstdint>
#include <iostream>

namespace {
using namespace pineforge::order_machine;
using pine::orders::Risk;
using Reason = Risk::Reason;

int opening_requests() {
    using pineforge::broker::PositionCloseObligation;
    using pineforge::broker::PositionCloseRequest;
    const PositionCloseRequest a{1, 8, 4, "first"};
    const PositionCloseRequest b{2, 8, 4, "second"};
    const auto take = [](PositionCloseObligation& due, int bar) {
        const auto action = due.take_at_open(bar, 8);
        return action ? action->action_id : std::uint64_t{0};
    };
    PositionCloseObligation ab, ba;
    ab.schedule(a);
    ab.schedule(b);
    ba.schedule(b);
    ba.schedule(a);
    // Kept at the earlier value: no TradingView reading yet.
    constexpr std::array<std::uint64_t, 4> actions{2, 0, 1, 0};
    const int order = order_reading::compare("actions at the two opens", actions,
        std::array{take(ab, 5), take(ab, 6), take(ba, 5), take(ba, 6)});

    PositionCloseObligation due;
    due.schedule(a);
    const auto early = due.take_at_open(4, 9);
    const bool waiting = due.pending();
    const auto attempt = due.take_at_open(5, 9);
    // Kept at the earlier value: no TradingView reading yet.
    constexpr std::array cycle{false, true, false, false};
    return order | order_reading::compare("attempt and pending before and at the due open",
        cycle, std::array{early.has_value(), waiting, attempt.has_value(), due.pending()});
}

// The count and drawdown are both due at this look. Neither the order
// of the enum nor a recorded count versus daily loss selects the cause.
bool pending_drawdown() {
    Risk risk(200);
    risk.limits.fills_per_day = 2;
    risk.limits.drawdown.amounts[0] = 5;
    risk.count_fill(0, 0);
    risk.count_fill(1, 0);
    risk.drawdown(192);
    Due margin;
    // Kept at the earlier value: no TradingView reading yet.
    constexpr auto expected = Reason::Drawdown;
    const auto cause = risk.passed(192, false, true, margin);
    if (cause == expected) return true;
    std::cerr << "FAIL expected pending drawdown, got " << static_cast<int>(cause) << '\n';
    return false;
}

// Exercise one trigger at a time. The waiting cut or turn still trades
// before the forced close, which takes the balance at collection.
bool close_at_extreme(int count, bool turn, double next_open) {
    const Market market{1, 0.01};
    Account account(market, {200, 1, 0, 0});
    pine::orders::Desk book(market, [](const auto&, auto, auto) { return std::size_t{0}; }, &account);
    Risk risk(200);
    risk.limits.fills_per_day = count;
    if (turn) risk.limits.loss_per_day.amounts[0] = 5;
    book.start();
    book.order({"A", "A"}, Side::Buy, 4);
    book.order({"W", "W"}, Side::Sell, 1, {Price::Stop, 98});
    if (turn) book.order({"T", "T"}, Side::Sell, 5, {Price::Stop, 98});
    else book.order({"V", "V"}, Side::Sell, 2, {Price::Stop, 98});
    const auto entry = book.jump(100);
    risk.mark_day(account.equity(100));
    const auto cuts = book.extreme(98);
    if (entry.size() != 1 || entry.front().opened != 4 || cuts.size() != 2 ||
        cuts.front().terms.key != "W" || cuts.back().terms.key != (turn ? "T" : "V") ||
        book.held() != (turn ? -2 : 1)) {
        std::cerr << "NOT COMPARED expected A 4, W then " << (turn ? "T" : "V")
                  << ", got " << entry.size() << " openings, " << cuts.size()
                  << " cuts and balance " << book.held() << '\n';
        return false;
    }
    risk.count_fill(0, book.state().tick);
    for (const auto& cut : cuts) risk.count_fill(cut.taken.size(), book.state().tick);
    const auto equity = account.equity(98);
    // Four units lose two each, including the units still held.
    if (risk.day_equity() != 200 || equity != 192) {
        std::cerr << "NOT COMPARED expected opening equity 200 and halt equity 192, got "
                  << risk.day_equity().value_or(0) << " and " << equity << '\n';
        return false;
    }
    risk.look_loss(equity);
    Due margin;
    const auto due = risk.passed(equity, false, book.held() != 0, margin);
    // Derived from rule 22 (machine play); no TradingView reading
    const auto expected = turn ? Reason::LossPerDay : Reason::FillsPerDay;
    if (due != expected) {
        std::cerr << "FAIL count " << count << ", turn " << turn
                  << ": expected cause " << static_cast<int>(expected)
                  << ", got " << static_cast<int>(due) << '\n';
        return false;
    }
    book.account_close(Risk::close(due, 1));
    const auto forced = book.margin_call(98);
    // Recorded on TradingView (SWXC reading).
    // The count sells the last unit of A. After a turn the loss buys
    // back the two units of T, not the three closed by T.
    const auto owner = turn ? cuts.back().lot : entry.front().lot;
    if (forced.size() != 1 || forced.front().taken.size() != 1 ||
        forced.front().taken.front().lot != owner || forced.front().price != 98 ||
        forced.front().steps != (turn ? 2 : 1) || book.held() != 0) {
        std::cerr << "FAIL expected one forced close at 98 against lot " << owner
                  << ", got " << forced.size() << " closes and balance " << book.held() << '\n';
        return false;
    }
    risk.count_fill(1, book.state().tick);
    for (double open : {next_open, 99.0}) {
        const auto later = book.jump(open);
        if (!later.empty() || risk.pending_balance() != Reason::None ||
            risk.passed(account.equity(open), false, false, margin) != Reason::None) {
            std::cerr << "FAIL expected no further close, got a pending action or "
                      << later.size() << " fills at " << open << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    bool ok = opening_requests() == 0;
    ok &= pending_drawdown();
    for (double open : {98.0, 98.01}) {
        ok &= close_at_extreme(2, false, open);
        ok &= close_at_extreme(3, false, open);
        ok &= close_at_extreme(0, true, open);
    }
    return ok ? 0 : 1;
}
