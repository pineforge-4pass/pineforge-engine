// SPDX-License-Identifier: Apache-2.0
#include <orders/sizes.hpp>
#include <pineforge/order_money.hpp>

#include <iomanip>
#include <iostream>

namespace {
using namespace pineforge::order_machine;
using pine::orders::FeeKind;
using pine::orders::Settings;
using pine::orders::SizeKind;

bool check(const char* name, double actual, double expected) {
    if (actual == expected) return true;
    std::cerr << name << " FAIL: expected " << expected << ", got " << actual << '\n';
    return false;
}

// The high is 35 * 0.01, one double above 35 / 100. With an average
// of 0.30 the short is one double below the required 8.75. Adding the
// two lot profits or dividing the high by 100 instead gives a tie.
bool short_margin_high() {
    Account account({1, 0.01}, {10});
    account.booked({1, -15, 0.32, true, 0, 15, {}}, 0);
    account.booked({2, -10, 0.27, true, 0, 10, {}}, 0);
    return check("short margin high", account.look(0.35, 0).sent, true);
}

// Derived, not measured: apply the point value to the units before the move.
bool realized_profit() {
    Account account({1, 0.1}, {1, 3});
    account.booked({1, 3, 0.1, true, 0, 3, {}}, 0);
    account.booked({1, 3, 0.2, false, 0, 3, {{1, 3}}}, 0);
    // The three units earn nine per point, applied to a move of 0.1.
    return check("realized profit", account.state().gain, 0.9);
}

// Recorded on TradingView, 2026-12-13: a short margin call fires iff E + Q × (A − H) < R, with no tolerance.
bool short_margin_tie() {
    // One share at 15 ticks and three at 20 give A = 0.18750000000000003.
    // At 100 ticks, 7.25 + 4 * (A - 1) is exactly 4. Adding the two
    // lot profits instead leaves the account one double below 4.
    const auto sent = [](Steps shares, double capital) {
        Account account({1, 0.01}, {capital});
        account.booked({1, -1, 0.15, true, 0, 1, {}}, 0);
        account.booked({2, -shares, 0.20, true, 0, shares, {}}, 0);
        return account.look(1, 0).sent;
    };
    bool ok = check("short margin tie", sent(3, 7.25), false);
    ok &= check("one share more", sent(4, 7.25), true);
    ok &= check("one share less", sent(2, 7.25), false);
    ok &= check("one cent spare", sent(3, 7.26), false);
    ok &= check("one cent short", sent(3, 7.24), true);
    return ok;
}

// Derived from rule 17 and rule 19 (machine play); no TradingView reading
// A buy of eight against four shorts leaves four.
// The average entry puts equity exactly at four. Adding the two gains
// separately puts it one double below the cost of the new position.
bool average_at_call() {
    Account account({1, 0.01}, {7.25});
    account.booked({1, -1, 0.15, true, 0, 1, {}}, 0);
    account.booked({2, -3, 0.20, true, 0, 3, {}}, 0);
    const auto buy = account.asked({false, Side::Buy, 8, 8, {}, -4, 1});
    return check("equity at call", account.equity(1), 4)
        && check("buy across the tie", buy.units, 8);
}

// Derived from rule 17 and rule 21 (machine play); no TradingView reading
bool funded_long() {
    Account account({1, 0.01}, {0.30});
    // (3 * 0.10) / 3 gives 0.10000000000000002. At the fill and the
    // next look, equity is one double below the required 0.30.
    const auto entry = account.booked({1, 3, 0.10, true, 0, 3, {}}, 0);
    bool ok = check("equity at entry", account.equity(0.10), 0.29999999999999993);
    ok &= check("long at entry", entry.sent, true);
    ok &= check("long at entry mark", account.look(0.10, 0).sent, true);
    // At nine ticks equity is still just below the required 0.27.
    ok &= check("long at low", account.look(0.09, 0).steps, 1);
    return ok;
}

bool margin_cut() {
    constexpr Steps held = 7'000'000'050;
    Account account({1, 0.01}, {2'030'000'015, 1, 1, 1, Terms::PerOrder, 29});
    account.booked({1, -held, 0.29, true, 0, held, {}}, 0);
    // Derived from rule 21b (machine play); no TradingView reading
    return check("margin cut", account.look(0.29, 0).steps, 4 * 96);
}

// Kept at the earlier value: no TradingView reading yet.
// A one-unit fallback rounds to zero steps when a step is five units.
bool coarse_quantity_step() {
    Account account({5, 1}, {500, 1, 1, 1, Terms::PerOrder, 1});
    account.booked({1, 1, 100, true, 0, 1, {}}, 0);
    return check("one unit on a five-unit grid", account.look(100, 0).steps, 0);
}

double size(const Settings& settings, double price, double equity) {
    return pine::orders::own_units(settings, {price, equity, 1, true}, Side::Buy, {},
                                   pine::orders::none);
}

// Derived, not measured: take the percentage of equity before dividing by 100.
bool percent_budget() {
    const Settings settings{1, 1, 1, 1, SizeKind::PercentOfEquity, 29};
    // Multiplying first puts the budget exactly on the half.
    return check("percent budget", size(settings, 1, 7'000'000'050), 2'030'000'015);
}

// Deduct the fee before rounding the budget.
bool per_order_fee() {
    const Settings settings{1, 1, 1, 1, SizeKind::PercentOfEquity, 100, FeeKind::PerOrder, 0.75};
    // Only the net budget is on the half. It rounds up to the next unit.
    return check("per-order fee", size(settings, 1, 2'000'000'000.25), 2'000'000'000);
}

} // namespace

int main() {
    std::cerr << std::setprecision(17);
    bool ok = short_margin_high();
    ok &= realized_profit();
    ok &= short_margin_tie();
    ok &= average_at_call();
    ok &= funded_long();
    ok &= margin_cut();
    ok &= coarse_quantity_step();
    ok &= percent_budget();
    ok &= per_order_fee();
    return ok ? 0 : 1;
}
