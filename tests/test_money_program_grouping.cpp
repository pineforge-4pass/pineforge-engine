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

// Derived from rule 21a and rule 21b (machine play); no TradingView reading
bool margin_cut() {
    // Rule 21b: .18 divided by the price times the complete rate
    // counts two steps, so the order requests eight.
    Account priced({1, 0.1}, {1.62, 3, 0.3, 0.3});
    priced.booked({1, 20, 0.1, true, 0, 20, {}}, 0);
    if (!check("price times rate", priced.look(0.1, 0).steps, 8)) return false;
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
    return pine::orders::own_units(settings, {price, equity, 1, true}, Side::Buy, {},
                                   pine::orders::none);
}

// Derived, not measured: take the percentage of equity before dividing by 100.
bool percent_budget() {
    Settings settings{1, 1, 1};
    settings.declare_size(SizeKind::PercentOfEquity, 29);
    // Multiplying first puts the budget exactly on the half.
    return check("percent budget", size(settings, 1, 7'000'000'050), 2'030'000'015);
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
    // Derived from rule 18b; no TradingView reading of these numbers
    // Cutting after subtraction would round 1,999,999,999.50 up a unit.
    settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::PerOrder, 0.75);
    ok &= check("per-order fee", size(settings, 1, 2'000'000'000.25), 1'999'999'999);
    return ok;
}

bool negative_price_error(const std::runtime_error& error) {
    return pineforge::classify_run_failure(error).code == pineforge::RunFailureCode::strategy_runtime_error
        && std::string(error.what()) == "RE10024: negative price for cash sizing";
}

// The fee cannot make a zero or negative sizing price positive.
bool straight_line_price() {
    Settings settings{1, 1, 1};
    settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::PerUnit, 1e307);
    const pine::orders::Moment moment{1, 1e307, 1, true};
    const auto sell = [&](double qty) {
        return pine::orders::own_units(settings, moment, Side::Sell, {}, qty);
    };
    settings.slippage = 1;
    bool ok = check("zero price before fee", sell(pine::orders::none), 0);
    settings.slippage = 2;
    ok &= check("supplied size", sell(1), 1);
    try {
        (void)sell(pine::orders::none);
    } catch (const std::runtime_error& error) {
        ok &= check("negative price before fee", negative_price_error(error), true);
        return ok;
    }
    return check("negative price did not stop", false, true);
}

bool price_before_step_cut() {
    Settings settings{1, 0.0005, 1};
    settings.declare_size(SizeKind::Cash, 0.0005);
    // A positive quote buys less than one step. A negative quote must
    // raise the price error before the cut can turn either half into zero.
    bool ok = check("positive price below one step", size(settings, 0.001, 10), 0);
    ok &= check("positive price buys one step", size(settings, 0.0005, 10), 1);
    try {
        (void)size(settings, -0.001, 10);
    } catch (const std::runtime_error& error) {
        ok &= check("negative price below one step", negative_price_error(error), true);
        return ok;
    }
    return check("negative price did not stop before the cut", false, true);
}

namespace orders = pine::orders;

orders::Desk desk(double step) {
    return orders::Desk({step, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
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

bool quantity_at_call() {
    bool ok = true;
    // Below zero either positive margin stops written and sized orders alike.
    for (const auto side : {Side::Buy, Side::Sell}) {
        Account account({1, 1}, {-1, 1, 0, 1});
        for (bool entry : {false, true}) {
            const auto allowed = account.asked({entry, side, 1, 1, {}, 0, 1});
            ok &= check("no units below zero", allowed.units, 0);
        }
    }
    for (const auto submit : {orders::entry, orders::order}) {
        const char* name = submit == orders::entry ? "strategy.entry" : "strategy.order";
        const auto compare = [&](double step, double amount, double price, double qty, double expected_steps,
                                 SizeKind kind = SizeKind::Cash, double equity = 10) {
            Settings settings{step, 1, 1};
            settings.declare_size(kind, amount);
            auto book = desk(step);
            book.jump(price);
            book.start();
            try {
                submit(book, settings, {price, equity, 1, true}, {"in", Side::Buy, qty});
            } catch (const std::runtime_error& error) {
                if (price < 0)
                    return check(name, negative_price_error(error) && book.orders().empty(), true);
                const auto failure = pineforge::classify_run_failure(error);
                const auto args = std::string("{\"argument\":\"RE10024\",\"function\":\"")
                                + name + "\",\"rule\":\"must_be_positive\"}";
                return check(name, std::isnan(expected_steps) &&
                    failure.code == pineforge::RunFailureCode::pine_invalid_argument &&
                    failure.args && *failure.args == args && book.orders().empty(), true);
            }
            if (std::isnan(expected_steps)) return check(name, false, true);
            if (!expected_steps) return check(name, book.orders().empty(), true);
            return check(name, book.orders().size(), 1)
                && check(name, book.orders().front().steps, expected_steps);
        };
        // Three steps round to 0.30 units, just below the third step.
        ok &= compare(0.100000001, 10, 1, 0.31, 3);
        ok &= compare(1, 10, 1, 2, 2);
        // Derived from rule 18c; no TradingView reading of these numbers
        ok &= compare(1, 10, 2, orders::none, 5);
        ok &= compare(1, 10, 0, orders::none, 0);
        ok &= compare(1, 10, -2, orders::none, orders::none);
        ok &= compare(1, 100, -2, orders::none, orders::none, SizeKind::PercentOfEquity, -1);
        ok &= compare(1, 100, 2, orders::none, 0, SizeKind::PercentOfEquity, -1);
        // Recorded on TradingView (2026-12-15): a size below 0 after the cut to whole steps stops the script at the call.
        ok &= compare(1, 10, 1, -1, orders::none);
        ok &= compare(0.5, 10, 1, -0.5, orders::none);
        ok &= compare(1, 10, 1, -0.5, 0);
        // Recorded on TradingView (2026-12-15): the upper limit applies to whole steps.
        ok &= compare(1, 1'000'000'000'000.4, 1, orders::none, 1'000'000'000'000);
        ok &= compare(1, 1'000'000'000'001.4, 1, orders::none, orders::none);
        ok &= compare(1, 10, 1, 1'000'000'000'000.4, 1'000'000'000'000);
        ok &= compare(1, 10, 1, 1'000'000'000'001.4, orders::none);

        for (double limit : {100.0, orders::infinity}) {
            Settings settings{1, 1, 1};
            settings.declare_size(SizeKind::PercentOfEquity, 100, Terms::PerOrder, 2, limit);
            auto book = desk(1);
            book.jump(1);
            book.start();
            submit(book, settings, {1, -1, 1, true}, {"in", Side::Buy});
            ok &= check(name, book.orders().empty(), true);
        }
    }
    return ok;
}

bool room_at_placement() {
    Settings settings{0.01, 1, 1, 3};
    settings.most_units = 0.02;
    const orders::Moment moment{100, 10, 1, true};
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
    auto flat = desk(1);
    flat.jump(2);
    flat.start();
    flat.entry({"in", "in", orders::Entry}, Side::Buy, 1, 1, {Price::Limit, 1});
    if (!check("standing entry", flat.orders().size(), 1)) return false;
    // Derived from rule 5a and rule 18c; no TradingView reading of these numbers
    orders::entry(flat, settings, {0, 10, 1, true}, {"in", Side::Buy});
    bool ok = check("no replacement", flat.orders().empty() && flat.jump(2).empty(), true);
    const auto closes_three = [&](double price, double qty) {
        auto book = desk(1);
        book.jump(2);
        book.start();
        book.order({"short", "short"}, Side::Sell, 3);
        book.jump(2);
        if (!check("short before entry", book.held(), -3)) return false;
        book.start();
        orders::entry(book, settings, {price, 10, 1, true}, {"in", Side::Buy, qty});
        const auto fills = book.jump(2);
        return check("one close", fills.size(), 1) && check("closed", fills[0].steps, 3)
            && check("opened", fills[0].opened, 0) && check("flat after entry", book.held(), 0);
    };
    // Derived from the general path (no special case); no TradingView reading
    ok &= closes_three(0, orders::none);
    // Recorded on TradingView (2026-12-15): a negative half cut to zero closes the opposite three.
    ok &= closes_three(2, -0.5);
    return ok;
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
    ok &= fractional_shortfall();
    ok &= percent_budget();
    ok &= fee_on_converted_price();
    ok &= fee_and_step_boundaries();
    ok &= straight_line_price();
    ok &= price_before_step_cut();
    ok &= signed_cash_size();
    ok &= quantity_at_call();
    ok &= room_at_placement();
    ok &= zero_own_size();
    return ok ? 0 : 1;
}
