// SPDX-License-Identifier: Apache-2.0
#include <orders/entries.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_rules.hpp>

#include <cmath>
#include <iostream>
#include <optional>
#include <string>
#include <tuple>

namespace {
using namespace pineforge::order_machine;
namespace orders = pine::orders;

int failures = 0;

#define CHECK(condition)                                                         \
    do {                                                                         \
        if (!(condition)) {                                                      \
            std::cerr << "FAIL " << __func__ << ':' << __LINE__ << ' '           \
                      << #condition << '\n';                                     \
            ++failures;                                                          \
        }                                                                        \
    } while (false)

template<class T, class U>
bool require(const char* what, T actual, U expected) {
    if (actual == expected) return true;
    std::cerr << "NOT COMPARED " << what << ": actual " << actual
              << ", expected " << expected << '\n';
    ++failures;
    return false;
}

// The terms of a run whose calls wait for their turn and sell whole steps.
Terms waiting_terms(const pineforge::NativeMarginModel& model, const Terms& base) {
    pineforge::NativeOrderRules rules;
    rules.looks_after_each_lot = rules.account_closes_wait = rules.margin_call_without_level = true;
    return pineforge::money_rules(rules, margin_terms(model, base));
}

// For a caller that trades a margin call itself, behind the whole round.
struct Caller final : Machine {
    using Machine::Machine;
    using Machine::call_here;
};

bool open(Machine& machine, Side side, Steps steps, double price = 100) {
    machine.jump(price);
    machine.start();
    machine.place(machine.quote({"held", "held"}, side, steps, {}));
    const auto fills = machine.jump(price);
    machine.start();
    return require("opening fills", fills.size(), 1u)
        && require("opening steps", machine.held(), side == Side::Buy ? steps : -steps);
}

bool open_long(Machine& machine, Steps steps, double price = 100) {
    return open(machine, Side::Buy, steps, price);
}

void maintenance_share() {
    const Market market{1, 1};
    Terms terms{1200, 1, 0.6, 0.6};
    terms.maintenance_long = 0.5;
    Account account(market, terms);
    Machine machine(market, &account);
    machine.jump(100);
    CHECK(machine.quote({"over", "over"}, Side::Buy, 21, {}).why == Outcome::Why::Money);
    if (!open_long(machine, 20)) return;

    // Opening needs 60%. The holding needs 50% and equality is enough.
    CHECK(account.liquidation_price() == 80);
    machine.look(90);
    CHECK(machine.orders().empty());
    machine.look(80);
    CHECK(machine.orders().empty());
    machine.look(72);
    const auto fills = machine.margin_call(72);
    if (!require("maintenance fills", fills.size(), 1u)) return;
    CHECK(fills[0].margin && fills[0].steps == 8);
}

void call_size() {
    const Market market{0.5, 1};
    Terms terms{1000, 1, 0.5, 0.5};
    terms.call_multiple = 1.5;
    Account account(market, terms);
    Machine machine(market, &account);
    if (!open_long(machine, 40)) return;

    // A shortage of 100 at 45 per unit gives four whole half steps.
    // Multiplying those four steps by one and a half closes six steps.
    machine.look(90);
    const auto fills = machine.margin_call(90);
    if (!require("sized fills", fills.size(), 1u)) return;
    CHECK(fills[0].margin && fills[0].steps == 6);
    CHECK(machine.held() == 34);
}

// A call's name has its number, even when it trades nothing.
void call_numbers() {
    const Market market{1, 1};
    const Terms terms{1000, 1, 0.5, 0.5};
    Account money(market, terms);
    Machine machine(market, &money);
    if (!open_long(machine, 20)) return;

    machine.look(95);
    const auto first = machine.margin_call(95);
    if (!require("first call", first.size(), 1u)) return;
    CHECK(first[0].margin && first[0].steps == 4);
    CHECK(first[0].terms.lot_id == "Margin call 0" && first[0].terms.key == "Margin call 0");

    // The price rises past the second call's ceiling. It still has a number.
    machine.look(75);
    const auto second = machine.margin_call(80);
    if (!require("second call", second.size(), 1u)) return;
    CHECK(second[0].refused && second[0].steps == 0);
    CHECK(second[0].terms.lot_id == "Margin call 1");
    CHECK(machine.held() == 16);
    CHECK(machine.state().margin_calls == 2);

    Account resumed(market, terms);
    resumed.restore(money.state());
    Machine restored(market, &resumed);
    restored.restore(machine.state());
    restored.start();
    CHECK(restored.state().margin_calls == 2);
    restored.look(70);
    const auto third = restored.margin_call(70);
    if (!require("third call", third.size(), 1u)) return;
    CHECK(third[0].margin && third[0].steps == 4);
    CHECK(third[0].terms.lot_id == "Margin call 2");
    CHECK(restored.state().margin_calls == 3);
}

void mapped_checks() {
    const Market market{1, 1};
    pineforge::NativeMarginModel model;
    model.initial_long = 0.6;
    model.initial_short = 0.4;
    model.maintenance_long = 0.5;
    model.margin_call_multiple = 2;
    const auto terms = waiting_terms(model, Terms{1200, 1, 1, 1, Terms::PerUnit, 1});
    CHECK(terms.long_margin == 0.6 && terms.short_margin == 0.4);
    CHECK(terms.call_multiple == 2);
    Account account(market, terms);
    Machine machine(market, &account);
    if (!open_long(machine, 20)) return;

    // The opening fee reduces both the equity and the money behind the level.
    CHECK(account.equity(80) == 780);
    CHECK(account.liquidation_price() == 82);
    machine.look(82);
    CHECK(machine.orders().empty());
    machine.look(80);
    // The level is a quote. A call still trades at its turn after recovery.
    const auto recovered = machine.margin_call(82);
    if (!require("recovered fills", recovered.size(), 1u)) return;
    CHECK(recovered[0].margin && recovered[0].price == 82 && recovered[0].steps == 1);
    CHECK(recovered[0].price_order.kind == Price::Market);

    // An omitted maintenance share disables liquidation on that side.
    Account disabled(market, terms);
    Machine short_book(market, &disabled);
    short_book.jump(100);
    short_book.place(short_book.quote({"short", "short"}, Side::Sell, 20, {}));
    short_book.jump(100);
    if (!require("short opening", short_book.held(), -20)) return;
    short_book.look(150);
    CHECK(!disabled.liquidation_price() && short_book.orders().empty());

    // The short side needs 960 against 620. Seven whole units at 48 each
    // count twice, using the same multiple as the long side.
    model.maintenance_short = 0.375;
    const auto mark_terms = waiting_terms(model, Terms{1200, 1, 1, 1, Terms::PerUnit, 1});
    Account marked(market, mark_terms);
    Machine path(market, &marked);
    marked.restore(disabled.state());
    path.restore(short_book.state());
    path.look(128);
    const auto at_mark = path.margin_call(128);
    if (!require("mark fills", at_mark.size(), 1u)) return;
    CHECK(at_mark[0].margin && at_mark[0].price == 128 && at_mark[0].steps == 14);
    CHECK(at_mark[0].price_order.kind == Price::Market);

    // Posting the opening sees the shortage before the next explicit look.
    model.initial_long = 0;
    model.maintenance_long = 1;
    Account posting(market, waiting_terms(model, Terms{1200}));
    Machine opened(market, &posting);
    if (!open_long(opened, 20)) return;
    if (!require("calls after opening", opened.orders().size(), 1u)) return;
    CHECK(opened.orders()[0].margin && opened.orders()[0].steps == 16);
    const auto immediate = opened.margin_call(100);
    if (!require("posting fills", immediate.size(), 1u)) return;
    CHECK(immediate[0].margin && immediate[0].steps == 16 && opened.held() == 4);
}

// A shortage of 10 at 39.5 per unit is .25 of a unit, below one half step.
void restore_rounding() {
    const Market market{0.5, 1};
    pineforge::NativeMarginModel model;
    model.initial_long = model.initial_short = 0.6;
    model.maintenance_long = 0.5;
    const Terms program = waiting_terms(model, Terms{1200});

    // A program's call takes the whole steps in the multiple. Once .25 has none.
    // Source: docs/pages/native-engine.md: "A margin call sells the shortage times
    // `margin_call_multiple`, cut to whole steps and at most what is held. If that
    // leaves none, there is no call."
    // expectation corrected: 2 half steps -> no call, because one whole unit is the script's rule.
    Account account(market, program);
    Machine machine(market, &account);
    if (!open_long(machine, 40)) return;
    machine.look(79);
    CHECK(machine.orders().empty() && machine.margin_call(79).empty() && machine.held() == 40);
    CHECK(machine.state().margin_calls == 0);

    // The script's terms with the same shares still take one whole unit, or two half steps.
    Terms script = program;
    script.call_whole_unit = true;
    Account scripted(market, script);
    Machine beside(market, &scripted);
    if (!open_long(beside, 40)) return;
    beside.look(79);
    const auto fills = beside.margin_call(79);
    if (!require("below-step fills", fills.size(), 1u)) return;
    CHECK(fills[0].margin && fills[0].steps == 2 && beside.held() == 38);
}

// Recorded on TradingView with steps of 10 and of 100 units: a call for less than one step takes
// one whole unit, and all that is held where a step is larger than that. The money is our own.
// Four steps from 100 at half margin lack 20. That is the margin of .5 units at 80 and of .32 at 125.
void below_a_large_step() {
    for (const double step : {1., 10., 100.})
        for (const auto side : {Side::Buy, Side::Sell}) {
            const double at = side == Side::Buy ? 80 : 125, units = 4 * step;
            const double needed = units * at / 2, lost = units * std::abs(at - 100);
            const Market market{step, 1};
            Account account(market, Terms{needed + lost - 20, 1, 0.5, 0.5});
            Machine machine(market, &account);
            if (!open(machine, side, 4)) return;
            machine.look(at);
            const auto fills = machine.margin_call(at);
            if (!require("large-step fills", fills.size(), 1u)) return;
            CHECK(fills[0].margin && fills[0].steps == (step > 1 ? 4 : 1));
        }
}

// The values of a call, each alone on terms that have none of them. Such a call trades at once:
// whoever asks for it at the price gets it.
void call_values() {
    pineforge::NativeMarginModel model;
    model.initial_long = 0.5;
    // How many calls, the steps that they sold at their turn, and those that the caller gets to sell.
    using Called = std::tuple<Ticket, Steps, Steps>;
    const auto call = [&](bool Terms::*value, double keep, const Market& market, double capital,
                          Steps held, double bought, double at) {
        model.maintenance_long = keep;
        Terms terms = pineforge::money_rules({}, margin_terms(model, Terms{capital}));
        if (value) terms.*value = true;
        Account account(market, terms);
        Caller machine(market, &account);
        if (!open_long(machine, held, bought)) return Called{};
        machine.look(at);
        machine.margin_call(at);
        const Steps sold = held - machine.held();
        const auto found = machine.call_here(at);
        return Called{machine.state().margin_calls, sold, found ? found->steps : 0};
    };

    // At 75 the holding needs 750 and has 500. What is missing pays for 6.67 units.
    const Market whole{1, 1};
    CHECK(call(nullptr, 0.5, whole, 1000, 20, 100, 75) == Called(1, 0, 6));
    CHECK(call(&Terms::call_whole_unit, 0.5, whole, 1000, 20, 100, 75) == Called(1, 0, 7));
    // 500 covers the 14 units left up to 71.43, so a call that waits for its turn is refused at 75.
    CHECK(call(&Terms::call_waits, 0.5, whole, 1000, 20, 100, 75) == Called(1, 0, 0));

    // At 1 the holding needs 2,000,000,000.5 and has just that. The need as rounded money
    // is half a unit of money more, which pays for one unit or two half steps.
    const Market half{0.5, 1};
    CHECK(call(nullptr, 0.5, half, 6000000001.5, 8000000002, 2, 1) == Called(0, 0, 0));
    CHECK(call(&Terms::call_whole_unit, 0.5, half, 6000000001.5, 8000000002, 2, 1) == Called(1, 0, 2));

    // A holding that has to cover its whole worth has no price at which its money ends. It needs
    // 2000 at 100 and has 1000, which pays for ten units.
    CHECK(call(nullptr, 1, whole, 1000, 20, 100, 100) == Called(0, 0, 0));
    CHECK(call(&Terms::call_without_level, 1, whole, 1000, 20, 100, 100) == Called(1, 0, 10));
}

// Twenty units bought at 100 with 1200 have to keep 1800. What is missing pays for 6.67 of them.
// At 500 they need 9000 and have 9200. An account that looks after each lot has found the call
// within the fill. It stands without a number until its caller asks behind the round.
void call_within_a_fill(bool looks_after_each_lot) {
    pineforge::NativeMarginModel model;
    model.maintenance_long = 0.9;
    pineforge::NativeOrderRules rules;
    rules.looks_after_each_lot = looks_after_each_lot;
    const Market market{1, 1};
    Account account(market, pineforge::money_rules(rules, margin_terms(model, Terms{1200})));
    Caller machine(market, &account);
    if (!open_long(machine, 20)) return;
    if (!require("calls in the queue", machine.orders().size(), looks_after_each_lot ? 1u : 0u)) return;
    CHECK(machine.margin_call(100).empty() && machine.state().margin_calls == 0);

    const auto call = machine.call_here(500);
    CHECK(machine.orders().empty() && machine.held() == 20);
    if (!require("calls at 500", call.has_value(), looks_after_each_lot) || !call) return;
    // It is no order of the queue, but it has the number, the name and the side of one.
    CHECK(call->margin && is_account_call(call->terms) && !call->place);
    CHECK(call->terms.key == "Margin call 0" && call->terms.lot_id == "Margin call 0");
    CHECK(call->side == Side::Sell && call->steps == 6 && machine.state().margin_calls == 1);
}

// A limit that leaves calls nothing stops the account's call, too. That one takes no number.
void stopped_call() {
    pineforge::NativeMarginModel model;
    model.maintenance_long = 0.9;
    Limits::Terms stop;
    stop.drawdown = Limits::Loss{10};
    stop.left_to_calls = 0;
    Limits limits(stop);
    limits.look(1200);
    const Market market{1, 1};
    Account account(market, pineforge::money_rules({}, margin_terms(model, Terms{1200})));
    Caller machine(market, &account, &limits);
    if (!open_long(machine, 20)) return;
    limits.look(1180);
    CHECK(!machine.call_here(99) && machine.state().margin_calls == 0);
    // The same look finds the call where the limit leaves it its units.
    stop.left_to_calls.reset();
    limits.declare(stop);
    CHECK(machine.call_here(99) && machine.state().margin_calls == 1);
}

// Where calls wait, such a limit also takes away the one that waits already, and none is made. But
// "every look at which money is missing, or at which a call found after a lot still waits, takes the
// next number, made or not" (docs/order-machine.md, rule 21; recorded on TradingView).
// expectation corrected: 0 -> 1 number at the stopped look, and so 1 -> 2 behind the next one.
void stopped_call_that_waits() {
    pineforge::NativeMarginModel model;
    model.maintenance_long = 0.9;
    Limits::Terms stop;
    stop.drawdown = Limits::Loss{10};
    stop.left_to_calls = 0;
    Limits limits(stop);
    limits.look(1200);
    const Market market{1, 1};
    Account account(market, waiting_terms(model, Terms{1200}));
    Machine machine(market, &account, &limits);
    // The fill at 100 leaves 1,200 against 1,800, so the call that it finds waits here.
    if (!open_long(machine, 20) || !require("found in the fill", machine.orders().size(), 1u)) return;
    limits.look(1180);
    machine.look(99);
    CHECK(machine.orders().empty() && machine.state().margin_calls == 1);
    // The same look makes one where the limit leaves it its units.
    stop.left_to_calls.reset();
    limits.declare(stop);
    machine.look(99);
    CHECK(machine.orders().size() == 1 && machine.state().margin_calls == 2);
}

// An account that calls for `missing` units at a look, by an exit of its own on each lot.
struct ShortMoney final : Money {
    Steps missing = 0;

    Due booked(const Booked&, Steps) override { return {}; }
    Due look(double, Steps) override { return {missing, std::nullopt, missing != 0}; }
};

// A margin call also stands for the lots that open later. The fills of the day have come to their
// limit, and before any look a waiting order opens Q. While the limit holds no order is made, so the
// call leaves Q alone. As long as the day has a fill left it takes its four units of Q at once.
// Red before the change: it took them in both.
void later_lot_behind_the_last_fill(bool reached) {
    ShortMoney money;
    Limits::Terms stop;
    stop.day_fills = 2;
    stop.left_to_calls = 0;
    Limits limits(stop);
    limits.start_day(1, 1000);
    orders::Desk machine({1, 1}, &money, &limits);
    machine.jump(100);
    machine.start();
    machine.order({"P", "P"}, Side::Buy, 10);
    machine.order({"Q", "Q"}, Side::Buy, 6, {Price::Stop, 110});
    if (!require("fills at 100", machine.jump(100).size(), 1u)) return;
    limits.filled(1000);

    money.missing = 4;
    machine.look(100);
    money.missing = 0;
    const auto called = machine.reply();
    if (!require("fills of the call", called.size(), 1u)) return;
    CHECK(called[0].terms.key == "Margin call 0" && called[0].steps == 4 && machine.held() == 6);

    if (reached) limits.filled(1000);
    CHECK(!limits.stopped()); // no look has found it yet
    const auto fills = machine.point(110);
    if (!require("fills at 110", !fills.empty(), true)) return;
    CHECK(fills[0].terms.key == "Q" && fills[0].steps == 6);
    CHECK(fills.size() == (reached ? 1u : 2u));
    CHECK(machine.held() == (reached ? 12 : 8));
}

void stop_size(bool recall) {
    const Market market{1, 1};
    const Terms terms{10400, 1, 0.5, 0.5, Terms::Percent, 10};
    Account account(market, terms);
    orders::Desk machine(market, &account);
    if (!open_long(machine, 40)) return;
    orders::Settings settings{market.step, market.tick, terms.point_value};
    settings.entries = 2;
    settings.declare_size(orders::SizeKind::PercentOfEquity, 25, terms.fee_kind, terms.fee);
    const orders::OrderCall stop{"waiting", Side::Buy, orders::none, orders::none, 125};
    const auto send = [&](double price) {
        const orders::Moment now{price, account.equity(price)};
        CHECK(orders::entry(machine, settings, now, stop) == Outcome::Why::None);
    };

    // A quarter of 10,000 buys 18 at the stop including the fee, or 20 without it.
    if (!require("first equity", account.equity(100), 10000.0)) return;
    send(100);
    if (!require("waiting stops", machine.orders().size(), 1u)) return;
    CHECK(machine.orders()[0].steps == 18);
    machine.start();
    CHECK(machine.point(75).empty());
    machine.start();

    // Only a new call uses the lower equity. The later gap resizes neither order.
    if (!require("later equity", account.equity(75), 9000.0)) return;
    if (recall) send(75);
    if (!require("remaining stops", machine.orders().size(), 1u)) return;
    const Steps expected = recall ? 16 : 18;
    CHECK(machine.orders()[0].steps == expected);
    if (!require("gap equity", account.equity(200), 14000.0)) return;
    const auto fills = machine.jump(200);
    if (!require("stop fills", fills.size(), 1u)) return;
    CHECK(fills[0].price == 200 && fills[0].opened == expected);
}
} // namespace

int main() {
    maintenance_share();
    call_size();
    call_numbers();
    mapped_checks();
    restore_rounding();
    below_a_large_step();
    call_values();
    call_within_a_fill(true);
    call_within_a_fill(false);
    stopped_call();
    stopped_call_that_waits();
    later_lot_behind_the_last_fill(true);
    later_lot_behind_the_last_fill(false);
    stop_size(false);
    stop_size(true);
    return failures ? 1 : 0;
}
