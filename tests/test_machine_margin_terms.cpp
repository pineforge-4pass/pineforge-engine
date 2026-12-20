// SPDX-License-Identifier: Apache-2.0
#include <orders/entries.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/order_money.hpp>

#include <iostream>
#include <string>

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

std::size_t rank(const std::string&, std::size_t, std::size_t younger) {
    return younger;
}

bool open_long(Machine& machine, Steps steps) {
    machine.jump(100);
    machine.start();
    machine.place(machine.quote({"held", "held"}, Side::Buy, steps, {}));
    const auto fills = machine.jump(100);
    machine.start();
    return require("opening fills", fills.size(), 1u)
        && require("opening steps", machine.held(), steps);
}

void maintenance_share() {
    const Market market{1, 1};
    Terms terms{1200, 1, 0.6, 0.6};
    terms.maintenance_long = 0.5;
    Account account(market, terms);
    Machine machine(market, rank, &account);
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
    Machine machine(market, rank, &account);
    if (!open_long(machine, 40)) return;

    // A shortage of 100 at 45 per unit gives four whole half steps.
    // Multiplying those four steps by one and a half closes six steps.
    machine.look(90);
    const auto fills = machine.margin_call(90);
    if (!require("sized fills", fills.size(), 1u)) return;
    CHECK(fills[0].margin && fills[0].steps == 6);
    CHECK(machine.held() == 34);
}

// Use the issue number as the order's name, even when it trades nothing.
struct NamedCalls final : Money {
    Account account;

    NamedCalls(Market market, Terms terms) : account(market, terms) {}

    Allowed asked(const Asked& call) override { return account.asked(call); }
    Due booked(const Booked& lot, Steps waiting) override { return account.booked(lot, waiting); }
    Due look(double price, Steps waiting) override { return account.look(price, waiting); }
    std::string margin_call_id(Ticket number) const override {
        return "Margin call " + std::to_string(number);
    }
};

void call_numbers() {
    const Market market{1, 1};
    const Terms terms{1000, 1, 0.5, 0.5};
    NamedCalls money(market, terms);
    Machine machine(market, rank, &money);
    if (!open_long(machine, 20)) return;

    machine.look(95);
    const auto first = machine.margin_call(95);
    if (!require("first call", first.size(), 1u)) return;
    CHECK(first[0].margin && first[0].steps == 4);
    CHECK(first[0].terms.lot_id == "Margin call 0");

    // The price rises past the second call's ceiling. It still has a number.
    machine.look(75);
    const auto second = machine.margin_call(80);
    if (!require("second call", second.size(), 1u)) return;
    CHECK(second[0].refused && second[0].steps == 0);
    CHECK(second[0].terms.lot_id == "Margin call 1");
    CHECK(machine.held() == 16);
    CHECK(machine.state().margin_calls == 2);

    NamedCalls resumed(market, terms);
    resumed.account.restore(money.account.state());
    Machine restored(market, rank, &resumed);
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
    model.shortfall_multiple = 2;
    const auto terms = margin_terms(model, Terms{1200, 1, 1, 1, Terms::PerUnit, 1});
    CHECK(terms.long_margin == 0.6 && terms.short_margin == 0.4);
    CHECK(terms.call_multiple == 2);
    Account account(market, terms);
    Machine machine(market, rank, &account);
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
    Machine short_book(market, rank, &disabled);
    short_book.jump(100);
    short_book.place(short_book.quote({"short", "short"}, Side::Sell, 20, {}));
    short_book.jump(100);
    if (!require("short opening", short_book.held(), -20)) return;
    short_book.look(150);
    CHECK(!disabled.liquidation_price() && short_book.orders().empty());

    // The short side needs 960 against 620. Seven whole units at 48 each
    // count twice, using the same multiple as the long side.
    model.maintenance_short = 0.375;
    const auto mark_terms = margin_terms(model, Terms{1200, 1, 1, 1, Terms::PerUnit, 1});
    Account marked(market, mark_terms);
    Machine path(market, rank, &marked);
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
    Account posting(market, margin_terms(model, Terms{1200}));
    Machine opened(market, rank, &posting);
    if (!open_long(opened, 20)) return;
    if (!require("calls after opening", opened.orders().size(), 1u)) return;
    CHECK(opened.orders()[0].margin && opened.orders()[0].steps == 16);
    const auto immediate = opened.margin_call(100);
    if (!require("posting fills", immediate.size(), 1u)) return;
    CHECK(immediate[0].margin && immediate[0].steps == 16 && opened.held() == 4);
}

void restore_rounding() {
    const Market market{0.5, 1};
    pineforge::NativeMarginModel model;
    model.initial_long = model.initial_short = 0.6;
    model.maintenance_long = 0.5;
    Account account(market, margin_terms(model, Terms{1200}));
    Machine machine(market, rank, &account);
    if (!open_long(machine, 40)) return;

    // A shortage of 10 at 39.5 per unit is below a half step.
    // The call still takes one whole unit, or two half steps.
    machine.look(79);
    const auto fills = machine.margin_call(79);
    if (!require("below-step fills", fills.size(), 1u)) return;
    CHECK(fills[0].margin && fills[0].steps == 2 && machine.held() == 38);
}

void stop_size(bool recall) {
    const Market market{1, 1};
    const Terms terms{10400, 1, 0.5, 0.5, Terms::Percent, 10};
    Account account(market, terms);
    orders::Desk machine(market, rank, &account);
    if (!open_long(machine, 40)) return;
    orders::Settings settings{market.step, market.tick, terms.point_value};
    settings.entries = 2;
    settings.declare_size(orders::SizeKind::PercentOfEquity, 25, terms.fee_kind, terms.fee);
    const orders::OrderCall stop{"waiting", Side::Buy, orders::none, orders::none, 125};
    const auto send = [&](double price) {
        const orders::Moment now{price, account.equity(price), 1, false};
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
    stop_size(false);
    stop_size(true);
    return failures ? 1 : 0;
}
