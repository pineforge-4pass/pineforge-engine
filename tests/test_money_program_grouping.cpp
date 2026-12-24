// SPDX-License-Identifier: Apache-2.0
#include <orders/entries.hpp>
#include <orders/plain.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge::order_machine;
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

// Derived: (0.2 - 0.1) × 3 × 3 keeps the last bit of the first product.
bool realized_profit() {
    Account account({1, 0.1}, {1, 3});
    account.booked({1, 3, 0.1, true, 0, 3, {}}, 0);
    account.booked({1, 3, 0.2, false, 0, 3, {{1, 3}}}, 0);
    return check("realized profit", account.state().gain, 0.9000000000000001);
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

// The mark costs exactly 100. One tick of slippage puts the buy above the price limit.
bool entry_one_tick_over_budget() {
    constexpr double tick = 0x1p-25;
    const Market market{1, tick, tick};
    Account account(market, {100});
    pine::orders::Desk book(market, &account);
    book.jump(100);
    book.start();
    const auto result = book.entry({"buy", "buy"}, Side::Buy, 1, 1).at(0);
    return check("one tick over budget", result.what == Outcome::What::Refused &&
                 result.why == Outcome::Why::Money && book.orders().empty(), true);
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
    // Multiplying .1 by 3 before applying .3 puts unit margin just
    // above .09. The shortage of .18 covers one whole step.
    Account priced({1, 0.1}, {1.62, 3, 0.3, 0.3});
    priced.booked({1, 20, 0.1, true, 0, 20, {}}, 0);
    if (!check("unit margin", priced.look(0.1, 0).steps, 4)) return false;
    constexpr Steps held = 7'000'000'050;
    Account account({1, 0.01}, {2'030'000'015, 1, 1, 1, Terms::PerOrder, 29});
    account.booked({1, -held, 0.29, true, 0, held, {}}, 0);
    // The tick product puts the requirement just below the half.
    // Need rounds to 2,030,000,014. The fee leaves 28 to cover.
    return check("margin cut", account.look(0.29, 0).steps, 4 * 96);
}

// Derived from rule 21b; no TradingView reading of these numbers.
// The smallest tradable amount on this grid is one step of five units.
bool coarse_quantity_step() {
    Account account({5, 1}, {500, 1, 1, 1, Terms::PerOrder, 1});
    account.booked({1, 1, 100, true, 0, 1, {}}, 0);
    return check("one unit on a five-unit grid", account.look(100, 0).steps, 1);
}

bool fractional_shortfall() {
    // Required 4.5e-301 less equity 4.2e-301 restores 0.08 units.
    // Below one step, one unit rounds to three steps of 0.3.
    Account account({0.3, 0.25}, {7.2e-301, 1e-300, 0.5, 0.5});
    account.booked({1, 4, 1.0, true, 0, 4, {}}, 0);
    const auto due = account.look(0.75, 0);
    return check("fractional shortfall", due.sent, true)
        && check("fractional steps", due.steps, 3);
}

double size(const Settings& settings, double price, double equity) {
    return pine::orders::order_size(settings, {price, equity}, Side::Buy, {},
                                    pine::orders::none, "strategy.entry").units;
}

// Recorded on TradingView: divide the percent by 100 first, then take that share of the equity.
bool percent_budget() {
    Settings settings{1, 1, 1};
    settings.declare_size(SizeKind::PercentOfEquity, 29);
    // expectation corrected: 2'030'000'015 -> 2'030'000'014, because 29 / 100 lies just below
    // 0.29 in doubles and the budget just below the half. Multiplying first puts it on the half.
    bool ok = check("percent budget", size(settings, 1, 7'000'000'050), 2'030'000'014);

    // Where a margin is declared, a share of negative equity buys nothing, whatever the fee.
    settings.margin_long = 100;
    settings.declare_size(SizeKind::PercentOfEquity, 150, Terms::PerOrder, 2);
    return check("share of negative equity", size(settings, 4, -4), 0) && ok;
}

bool fee_on_converted_price() {
    Settings settings{1, 0.01, 2};
    settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::Percent, 0.00000004);
    // Derived from rule 18b; no TradingView reading of these numbers
    // 1 / r(.50 * 2 * 1.0000000004) = 1; 1 / (r(.50 * 1.0000000004) * 2) falls below one.
    return check("converted price", size(settings, 0.50, 1), 1);
}

bool fee_and_step_boundaries() {
    // Derived from rule 18b; no TradingView reading of these numbers
    // Only a positive percentage rounds the fee-inclusive price.
    Settings settings{1, 1e-10, 1};
    settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::Percent, 4e-8);
    bool ok = check("positive percent", size(settings, 1, 1), 1);
    settings.declare_size(SizeKind::PercentOfEquity, 100);
    ok &= check("zero percent preserves price", size(settings, 1.0000000004, 1), 0);
    settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::PerUnit, 4e-10);
    ok &= check("unit charge preserves sum", size(settings, 1, 1), 0);
    // expectation corrected: 2000000000 -> 1999999999, because the money is rounded
    // before the fee comes off (recorded on TradingView): r(2,000,000,000.25) - 0.75.
    settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::PerOrder, 0.75);
    ok &= check("per-order fee", size(settings, 1, 2'000'000'000.25), 1'999'999'999);
    return ok;
}

// The fee cannot give a price of zero a size. At any other price it counts with the price.
bool straight_line_price() {
    Settings settings{1, 1, 1};
    settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::PerUnit, 1e307);
    const auto sell = [&](double qty) {
        return pine::orders::order_size(settings, {1, 1e307}, Side::Sell, {}, qty, "strategy.entry").units;
    };
    settings.slippage = 1;
    bool ok = check("zero price before fee", sell(pine::orders::none), 0);
    settings.slippage = 2;
    ok &= check("supplied size", sell(1), 1);
    // expectation corrected: RE10024 -> one unit, because a unit costs its price and its fee
    // together (recorded on TradingView). -1 and 1e307 come to 1e307, which is all the money.
    ok &= check("negative price with its fee", sell(pine::orders::none), 1);
    return ok;
}

bool cut_before_sign() {
    Settings settings{1, 0.0005, 1};
    settings.declare_size(SizeKind::Cash, 0.0005);
    bool ok = check("positive price below one step", size(settings, 0.001, 10), 0);
    ok &= check("positive price buys one step", size(settings, 0.0005, 10), 1);
    // expectation corrected: RE10024 -> nothing, because a size counts once it is cut to whole
    // steps (recorded on TradingView), and half a step below zero is cut to nothing as well.
    ok &= check("negative price below one step", size(settings, -0.001, 10), 0);
    return ok;
}

namespace orders = pine::orders;

// The template needs one signature before it can share a table with entry.
Outcome::Why plain_order(orders::Desk& book, const Settings& settings, const orders::Moment& at,
                         const orders::OrderCall& call) {
    return orders::order(book, settings, at, call);
}

orders::Desk desk(double step, Money* money = nullptr) {
    return orders::Desk({step, 1}, money);
}

// Derived from rule 18c; no TradingView reading of these numbers
bool signed_cash_size() {
    Settings tiny{1, 1e-300, 1};
    tiny.declare_size(SizeKind::Cash, 1e-300);
    bool ok = check("tiny budget buys a unit", size(tiny, 1e-300, 1), 1);

    struct Quotes final : pineforge::source::PineStrategyHost {
        Quotes() {
            pineforge::source::PineStrategyConfig config;
            config.default_qty_type = static_cast<int>(pineforge::QtyType::CASH);
            config.default_qty_value = 10;
            configure_pine_strategy(config);
            set_syminfo_mintick(1);
            set_syminfo_metadata("qty_step", 1);
        }
        void on_source_bar(const pineforge::Bar&) override {
            matched = check("positive quote", default_entry_qty(2), 5);
            matched &= check("zero quote", default_entry_qty(0), 0);
            matched &= check("negative quote", default_entry_qty(-2), -5);
        }
        bool matched = false;
    } quotes;
    const pineforge::Bar bar{2, 2, 2, 2, 1, 0};
    quotes.run(&bar, 1);
    ok &= check("cash quotes", quotes.last_error().empty() && quotes.matched, true);
    return ok;
}

bool size_failure(const std::runtime_error& error, const char* function, const char* code,
                  const char* text) {
    const auto failure = pineforge::classify_run_failure(error);
    const auto args = std::string("{\"argument\":\"") + code + "\",\"function\":\""
                    + function + "\",\"rule\":\"must_be_positive\"}";
    return check(function, failure.code == pineforge::RunFailureCode::pine_invalid_argument &&
                 failure.args && *failure.args == args && error.what() == std::string(text), true);
}

template<class Submit>
bool percent_at_deficit(Submit submit, const Settings& settings, const Terms& terms,
                        double price, bool stops = true) {
    Account account({settings.step, 1}, terms);
    auto book = desk(settings.step, &account);
    book.jump(price);
    book.start();
    const char* name = submit == orders::entry ? "strategy.entry" : "strategy.order";
    try {
        const auto why = submit(book, settings, {price, account.equity(price)},
                                {"percent", Side::Buy});
        if (!stops)
            return check(name, why == Outcome::Why::NoUnits && book.orders().empty(), true);
    } catch (const std::runtime_error& error) {
        if (!stops) return check(name, false, true);
        return size_failure(error, name, "RE10141",
                   "Cannot create an order with negative quantity. Current qty_type is "
                   "percent_of_equity and equity is less than 0.")
            && check("nothing placed on error", book.orders().empty(), true);
    }
    return check("missing RE10141", false, true);
}

// A share of equity at prices of zero and below, with its fee. The size counts once it is cut to
// whole steps. The rule was recorded on TradingView, the numbers here are made up.
bool fee_beside_low_price() {
    constexpr double stopped = -1;
    struct Row { Terms::Fee kind; double fee, price, units; };
    // The share is a fifth of 900.
    constexpr Row rows[] = {
        {Terms::PerUnit, 5, -2, 60},      // a unit costs 3
        {Terms::PerUnit, 5, 0, 0},        // no size at a price of zero
        {Terms::PerUnit, 5, -5, stopped}, // a unit costs nothing, and 180 / 0 is no number
        {Terms::PerOrder, 180, -2, 0},    // the fee takes all of the money
        {Terms::PerOrder, 179, -2, 0},    // half a unit below zero
        {Terms::PerOrder, 300, -2, 60},   // 120 less than nothing at -2
    };
    bool ok = true;
    for (const auto& row : rows) {
        Settings settings{1, 1, 1};
        settings.declare_size(SizeKind::PercentOfEquity, 20, row.kind, row.fee);
        for (const auto submit : {orders::entry, plain_order}) {
            const char* name = submit == orders::entry ? "strategy.entry" : "strategy.order";
            for (const auto side : {Side::Buy, Side::Sell}) {
                const auto placed = [&](const char* kind, double here, double limit, double stop) {
                    auto book = desk(1);
                    book.jump(here);
                    book.start();
                    double units = stopped;
                    try {
                        submit(book, settings, {here, 900}, {"in", side, orders::none, limit, stop});
                        units = book.orders().empty() ? 0 : book.orders().front().steps;
                    } catch (const std::runtime_error& error) {
                        ok &= size_failure(error, name, "RE10024",
                            "RE10024: quantity must be between 0 and 1,000,000,000,000 units "
                            "after the cut to whole steps.");
                    }
                    ok &= check((std::string(kind) + " at " + std::to_string(row.price) + ", fee "
                                 + std::to_string(row.fee)).c_str(), units, row.units);
                };
                const double worse = side == Side::Buy ? 2 : -2;
                placed("market", row.price, orders::none, orders::none);
                placed("limit", row.price + worse, row.price, orders::none);
                placed("stop", row.price - worse, orders::none, row.price);
            }
        }
    }
    return ok;
}

bool quantity_at_call() {
    bool ok = true;
    Account mixed({1, 1}, {-1, 1, 0, 1});
    const auto from_flat = [&](bool entry, Outcome::Why sell_reason) {
        const auto place = [&](Side side) {
            auto book = desk(1, &mixed);
            book.jump(1);
            book.start();
            return entry ? book.entry({"in", "in"}, side, 1, 1).at(0)
                         : book.order({"in", "in"}, side, 1).at(0);
        };
        const auto buy = place(Side::Buy);
        const auto sell = place(Side::Sell);
        ok &= check("free buy below zero", buy.what == Outcome::What::Placed &&
                    buy.why == Outcome::Why::None, true);
        ok &= check("paid sell below zero", sell.what == Outcome::What::Refused &&
                    sell.why == sell_reason, true);
    };
    from_flat(false, Outcome::Why::Money);
    from_flat(true, Outcome::Why::NoUnits);
    for (const auto submit : {orders::entry, plain_order}) {
        const char* name = submit == orders::entry ? "strategy.entry" : "strategy.order";
        const auto submit_size = [&](const Settings& settings, double price, double equity,
                                     double qty, double expected_steps) {
            Account account({settings.step, 1}, {equity, 1, 0, 0});
            auto book = desk(settings.step, &account);
            book.jump(price);
            book.start();
            try {
                submit(book, settings, {price, equity}, {"in", Side::Buy, qty});
            } catch (const std::runtime_error& error) {
                return check(name, std::isnan(expected_steps) && book.orders().empty(), true)
                    && size_failure(error, name, "RE10024",
                        "RE10024: quantity must be between 0 and 1,000,000,000,000 units "
                        "after the cut to whole steps.");
            }
            if (std::isnan(expected_steps)) return check(name, false, true);
            if (!expected_steps) return check(name, book.orders().empty(), true);
            return check(name, book.orders().size(), 1)
                && check(name, book.orders().front().steps, expected_steps);
        };
        const auto compare = [&](double step, double amount, double price, double qty, double expected_steps,
                                 SizeKind kind = SizeKind::Cash, double equity = 10) {
            Settings settings{step, 1, 1};
            settings.declare_size(kind, amount);
            return submit_size(settings, price, equity, qty, expected_steps);
        };
        // expectation corrected: 30'000'000 -> 3, because the book counts declared steps.
        // Rule 18: floor(0.31 / 0.100000001) = 3. Only the reported size rounds to 0.30.
        ok &= compare(0.100000001, 10, 1, 0.31, 3);
        ok &= check("reported size", whole_step_size(0.31, 0.100000001).units, 0.3);
        ok &= compare(1, 10, 1, 2, 2);
        ok &= compare(1, 10, 2, orders::none, 5);
        ok &= compare(1, 10, 0, orders::none, 0);
        ok &= compare(1, 10, -2, orders::none, orders::none);
        // expectation corrected: RE10024 -> nothing, because -1 / -2 is half a unit, and a size
        // counts once it is cut to whole steps (recorded on TradingView).
        ok &= compare(1, 100, -2, orders::none, 0, SizeKind::PercentOfEquity, -1);
        // Derived from rule 18 (docs/order-machine.md :626): -1 / 2 is half a unit,
        // below the step of 1, so the call has no units.
        Settings percent{1, 1, 1};
        percent.declare_size(SizeKind::PercentOfEquity, 100);
        ok &= percent_at_deficit(submit, percent, {-1, 1, 0, 0}, 2, false);
        // Recorded on TradingView (2026-12-15): a size below 0 after the cut to whole steps stops the script at the call.
        ok &= compare(1, 10, 1, -1, orders::none);
        ok &= compare(0.5, 10, 1, -0.5, orders::none);
        ok &= compare(1, 10, 1, -0.5, 0);
        // Recorded on TradingView (2026-12-15): the upper limit applies to whole steps.
        ok &= compare(1, 1'000'000'000'000.4, 1, orders::none, 1'000'000'000'000);
        ok &= compare(1, 1'000'000'000'001.4, 1, orders::none, orders::none);
        ok &= compare(1, 10, 1, 1'000'000'000'000.4, 1'000'000'000'000);
        ok &= compare(1, 10, 1, 1'000'000'000'001.4, orders::none);
        // The rules for very large sizes (docs/order-machine.md, "The Pine mapping") were recorded
        // on TradingView. The sizes here are made up, and what they come to is worked out from
        // the rules.
        // 2^64 whole units stop the script. A whole size is its own count, so nothing comes
        // back. Derived: every larger one stops the script too.
        // expectation corrected: nothing placed -> a stop for 9e99, 1e100 and 1e307 units and
        // for 1e100 in cash, because the recorded sizes of nothing stand on steps finer than 1.
        for (const double units : {1e20, 0x1p64, 1e63, 1e64, 9e99, 1e100, 1e307})
            ok &= compare(1, 10, 1, units, orders::none);
        for (const double cash : {1e20, 1e100})
            ok &= compare(1, cash, 1, orders::none, orders::none);
        // On steps of 0.01 every power of ten from 1e62 on is a size of nothing: 1e64 steps are
        // a multiple of 2^64. The count of 1e61 comes back as -2^63 and stops the script.
        ok &= compare(0.01, 10, 1, 1e61, orders::none);
        for (int power = 62; power <= 100; ++power)
            ok &= compare(0.01, 10, 1, std::stod("1e" + std::to_string(power)), 0);
        // On steps of 0.002 1e90 and 1e300 units are nothing too.
        for (const double units : {1e90, 1e300}) ok &= compare(0.002, 10, 1, units, 0);
        // Derived: so is a size that cash comes to.
        ok &= compare(0.01, 1e90, 1, orders::none, 0);
        // What comes back is the order. A size counts by its shortest decimal, the first one
        // here by 184467440737095550. These counts are 1, 2 and 3 times 2^64 and a rest, and
        // the rest is placed.
        ok &= compare(0.01, 10, 1, 184'467'440'737'095'552., 3'384);
        ok &= compare(0.01, 10, 1, 184'467'440'737'095'584., 6'384);
        ok &= compare(0.01, 10, 1, 184'467'440'737'095'616., 8'384);
        ok &= compare(0.01, 10, 1, 368'934'881'474'191'104., 6'768);
        ok &= compare(0.01, 10, 1, 553'402'322'211'286'592., 5'152);
        // A count that comes back below zero stops the script. This one comes back as -1,616.
        ok &= compare(0.01, 10, 1, 184'467'440'737'095'488., orders::none);
        // A size is held against the limit as its count times the step, in doubles. The limit
        // itself is placed on steps of 1, 0.25, 0.002 and 0.00005. On 0.00002 it comes to a
        // hair more and stops the script.
        ok &= compare(1, 10, 1, 1e12, 1e12);
        ok &= compare(0.25, 10, 1, 1e12, 4e12);
        ok &= compare(0.002, 10, 1, 1e12, 5e14);
        ok &= compare(0.00005, 10, 1, 1e12, 2e16);
        ok &= compare(0.00002, 10, 1, 1e12, orders::none);
        // On 0.00005 two steps above the limit come to the limit and are placed, four steps
        // above stop the script. A count next to 2e16 reads 2e16 here.
        ok &= compare(0.00005, 10, 1, 999'999'999'999.9998, 19'999'999'999'999'996.);
        ok &= compare(0.00005, 10, 1, 999'999'999'999.9999, 2e16);
        ok &= compare(0.00005, 10, 1, 1'000'000'000'000.0001, 2e16);
        ok &= compare(0.00005, 10, 1, 1'000'000'000'000.0002, orders::none);

        Settings settings{1, 1, 1};
        settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::PerOrder, 2);
        ok &= submit_size(settings, 1, -1, -1, orders::none);
        ok &= submit_size(settings, 1, 1, orders::none, orders::none);
        ok &= submit_size(settings, -1, 4, orders::none, orders::none);
        // expectation corrected: RE10024 -> RE10141, because the 12 units are the share of a
        // negative equity (docs/order-machine.md, "Sizing from money").
        ok &= percent_at_deficit(submit, settings, {-10, 1, 0, 0}, -1);
        settings.declare_size(SizeKind::Units, 1);
        ok &= submit_size(settings, 100, -10, orders::none, 1);
        settings.declare_size(SizeKind::Cash, 100);
        ok &= submit_size(settings, 100, -10, orders::none, 1);

        settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::PerOrder, 2);
        // Without margin, -1 less the order fee of 2 is three units below zero, so it stops
        // (docs/order-machine.md :626).
        ok &= percent_at_deficit(submit, settings, {-1, 1, 0, 0}, 1);
        // expectation corrected: nothing placed -> RE10024. Derived from "Sizing from money" in
        // docs/order-machine.md: an equity of zero goes through the same sum, so the fee
        // leaves -2, which is two units below zero at 1 and two units at -1.
        ok &= submit_size(settings, 1, 0, orders::none, orders::none);
        ok &= submit_size(settings, -1, 0, orders::none, 2);
        // Derived: without the fee nothing is left of it, and that is no size.
        ok &= compare(1, 100, 1, orders::none, 0, SizeKind::PercentOfEquity, 0);

        // Derived: price and fee come to zero, so the share of a negative equity is no number.
        settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::PerUnit, 3);
        ok &= submit_size(settings, -3, -10, orders::none, orders::none);
        // With a margin declared it has no units before any sum.
        settings.margin_short = 100;
        ok &= submit_size(settings, -3, -10, orders::none, 0);
    }
    return ok;
}

bool free_side_sizes() {
    Account account({1, 1}, {-8, 1, 0, 0});
    auto book = desk(1, &account);
    book.jump(4);
    book.start();
    const orders::Moment at{4, account.equity(4)};
    Settings settings{1, 1, 1};
    settings.declare_size(SizeKind::Units, 2);
    orders::entry(book, settings, at, {"fixed", Side::Buy});
    settings.declare_size(SizeKind::Cash, 12);
    orders::order(book, settings, at, {"cash", Side::Sell});
    const auto fills = book.jump(4);
    return check("free fills", fills.size(), 2)
        && check("fixed buy", fills[0].side == Side::Buy && fills[0].opened == 2, true)
        && check("cash sell", fills[1].side == Side::Sell && fills[1].steps == 3, true)
        && check("cash remainder", book.held(), -1);
}

bool negative_percent(double short_margin, double equity, double percent,
                      double price = 4, bool whole_step = true) {
    bool ok = true;
    Settings settings{1, 1, 1};
    settings.margin_short = short_margin * 100;
    settings.declare_size(SizeKind::PercentOfEquity, percent);
    for (const auto submit : {orders::entry, plain_order})
        ok &= percent_at_deficit(submit, settings, {equity, 1, 0, short_margin}, price,
                                 short_margin == 0 && whole_step);
    return ok;
}

bool mixed_rates() {
    using Why = Outcome::Why;
    const auto row = [](auto submit, SizeKind kind, Side first, Why expected) {
        const Terms terms{-8, 1, 1, 0};
        Account account({1, 1}, terms);
        auto book = desk(1, &account);
        book.jump(4);
        book.start();
        const orders::Moment at{4, account.equity(4)};
        Settings settings{1, 1, 1};
        settings.margin_long = terms.long_margin * 100;
        settings.declare_size(kind, 50);
        const auto sell = [&] { return submit(book, settings, at, {"sell", Side::Sell, 2}); };
        bool placed = true;
        if (first == Side::Sell) placed &= check("sell first", sell() == Why::None, true);
        const auto buy = submit(book, settings, at, {"buy", Side::Buy});
        placed &= check("paid buy", buy == expected, true);
        if (first == Side::Buy) placed &= check("sell second", sell() == Why::None, true);
        placed &= check("only sell placed", book.orders().size(), 1);
        const auto fills = book.jump(4);
        return check("one fill", fills.size(), 1)
            && check("short opened", fills.front().side == Side::Sell &&
                     fills.front().opened == 2 && book.held() == -2, true) && placed;
    };
    bool ok = row(orders::entry, SizeKind::Units, Side::Buy, Why::NoUnits);
    ok &= row(orders::entry, SizeKind::Units, Side::Sell, Why::Money);
    ok &= row(orders::entry, SizeKind::Cash, Side::Buy, Why::NoUnits);
    ok &= row(orders::entry, SizeKind::Cash, Side::Sell, Why::Money);
    ok &= row(orders::entry, SizeKind::PercentOfEquity, Side::Buy, Why::NoUnits);
    ok &= row(orders::entry, SizeKind::PercentOfEquity, Side::Sell, Why::Money);
    // expectation corrected (four rows): NoUnits -> Money. Below zero equity the size of a
    // margined buy is cut as the call gives it, and the funds test then refuses it.
    // docs/order-machine.md: "Below zero equity, (i) always fails".
    ok &= row(plain_order, SizeKind::Units, Side::Buy, Why::Money);
    ok &= row(plain_order, SizeKind::Units, Side::Sell, Why::Money);
    ok &= row(plain_order, SizeKind::Cash, Side::Buy, Why::Money);
    ok &= row(plain_order, SizeKind::Cash, Side::Sell, Why::Money);
    ok &= row(plain_order, SizeKind::PercentOfEquity, Side::Buy, Why::NoUnits);
    ok &= row(plain_order, SizeKind::PercentOfEquity, Side::Sell, Why::NoUnits);
    return ok;
}

bool funded_size() {
    Account account({1, 1}, {8, 1, 1, 1});
    auto book = desk(1, &account);
    book.jump(4);
    book.start();
    const orders::Moment at{4, account.equity(4)};
    Settings settings{1, 1, 1};
    settings.declare_size(SizeKind::PercentOfEquity, 100);
    const auto large = orders::order(book, settings, at, {"large", Side::Buy, 3});
    orders::entry(book, settings, at, {"fits", Side::Buy});
    const auto fills = book.jump(4);
    return check("over budget", large == Outcome::Why::Money, true)
        && check("one funded fill", fills.size(), 1)
        && check("exact budget", fills.front().opened == 2 && book.held() == 2, true);
}

bool projected_entry_limit() {
    const orders::Moment at{40, 100};
    const auto add = [&](double step, double request, Steps expected) {
        Settings settings{step, 1, 1, 2};
        auto book = desk(step);
        book.jump(at.price);
        book.start();
        orders::entry(book, settings, at, {"first", Side::Buy, 800'000'000'000});
        orders::entry(book, settings, at, {"bid", Side::Buy, request, 39});
        return check("NOT COMPARED: market and bid", book.orders().size(), 2)
            && check("bid after projected buy", book.orders().back().steps, expected);
    };
    // Rule 4: 1 trillion less 800 billion leaves 200 billion. At 1e-7
    // the limit is 1e19 steps, but the bid fits in 2e18.
    bool ok = add(1, 300'000'000'000, 200'000'000'000);
    ok &= add(1e-7, 300'000'000'000, 2'000'000'000'000'000'000);
    ok &= add(1, 199'999'999'999, 199'999'999'999);
    return ok;
}

bool room_at_placement() {
    Settings settings{0.01, 1, 1, 3};
    settings.most_units = 0.02;
    const orders::Moment moment{100, 10};
    auto book = desk(settings.step);
    book.jump(moment.price);
    book.start();

    const orders::OrderCall limit{"A", Side::Buy, 0.01, 99};
    orders::entry(book, settings, moment, limit);
    bool ok = check("waiting limit", book.orders().size(), 1)
           && check("waiting limit", book.orders().front().steps, 1);
    orders::entry(book, settings, moment, {"M", Side::Buy, 0.02});
    orders::entry(book, settings, moment, limit);
    const auto why = orders::entry(book, settings, moment, {"B", Side::Buy, 0.01});
    ok &= check("new id after market", why == Outcome::Why::NoUnits, true);

    const auto market = book.jump(moment.price);
    ok &= check("market after limit", market.size(), 1)
       && check("market after limit", market.front().terms.key == "M", true)
       && check("market after limit", market.front().steps, 2);
    const auto waiting = book.point(limit.limit);
    ok &= check("recalled limit", waiting.size(), 1)
       && check("recalled limit", waiting.front().terms.key == "A", true)
       && check("recalled limit", waiting.front().steps, 1);
    ok &= check("position after both fills", book.held() * settings.step, 0.03);
    return ok;
}

bool zero_own_size() {
    Settings settings{1, 1, 1};
    settings.declare_size(SizeKind::Cash, 10);
    const auto removes_older = [&](double price, double qty, double step = 1) {
        settings.step = step;
        auto flat = desk(step);
        flat.jump(2);
        flat.start();
        flat.entry({"in", "in", orders::Entry}, Side::Buy, 1, 1, {Price::Limit, 1});
        if (!check("standing entry", flat.orders().size(), 1)) return false;
        orders::entry(flat, settings, {price, 10}, {"in", Side::Buy, qty});
        return check("no replacement", flat.orders().empty() && flat.jump(2).empty(), true);
    };
    // Derived from rule 5a and rule 18c; no TradingView reading of these numbers
    bool ok = removes_older(0, orders::none);
    // docs/order-machine.md: "No units: place nothing and remove the older order."
    // On steps of 0.01 1e70 units are a size of nothing.
    ok &= removes_older(2, 1e70, 0.01);
    // Three units, which the book counts in steps.
    const auto closes_three = [&](double price, double qty, double step = 1, Steps three = 3) {
        settings.step = step;
        auto book = desk(step);
        book.jump(2);
        book.start();
        book.order({"short", "short"}, Side::Sell, 3);
        book.jump(2);
        if (!check("short before entry", book.held(), -three)) return false;
        book.start();
        orders::entry(book, settings, {price, 10}, {"in", Side::Buy, qty});
        const auto fills = book.jump(2);
        return check("one close", fills.size(), 1) && check("closed", fills[0].steps, three)
            && check("opened", fills[0].opened, 0) && check("flat after entry", book.held(), 0);
    };
    // Derived from the general path (no special case); no TradingView reading
    ok &= closes_three(0, orders::none);
    // Recorded on TradingView (2026-12-15): a negative half cut to zero closes the opposite three.
    ok &= closes_three(2, -0.5);
    // So does every other size of nothing, however large it is as written. Three units are 300
    // steps of 0.01.
    ok &= closes_three(2, 1e70, 0.01, 300);
    return ok;
}

} // namespace

int main() {
    std::cerr << std::setprecision(17);
    bool ok = entry_one_tick_over_budget();
    ok &= short_margin_high();
    ok &= realized_profit();
    ok &= short_margin_tie();
    ok &= average_at_call();
    ok &= funded_long();
    ok &= margin_cut();
    ok &= coarse_quantity_step();
    ok &= fractional_shortfall();
    ok &= percent_budget();
    ok &= fee_on_converted_price();
    ok &= fee_and_step_boundaries();
    ok &= fee_beside_low_price();
    ok &= straight_line_price();
    ok &= cut_before_sign();
    ok &= signed_cash_size();
    ok &= quantity_at_call();
    ok &= free_side_sizes();
    ok &= negative_percent(0, -8, 50);
    // Rule 18b (5): a margin is declared, so a share of negative equity buys nothing.
    ok &= negative_percent(1, -8, 50);
    // Derived from rule 18 (docs/order-machine.md :626): -0.25, 0 and -0.5 units are below
    // the step of 1, so these calls have no units.
    ok &= negative_percent(0, -10, 10, 4, false);
    ok &= negative_percent(0, -10, 0, 4, false);
    ok &= negative_percent(0, -1, 100, 2, false);
    ok &= mixed_rates();
    ok &= funded_size();
    ok &= projected_entry_limit();
    ok &= room_at_placement();
    ok &= zero_own_size();
    return ok ? 0 : 1;
}
