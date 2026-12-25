// SPDX-License-Identifier: Apache-2.0
// The run parameter max_unfilled_orders caps the working orders the order
// machine's book holds at once. A working order leaves the book when it
// trades, is cancelled or is replaced, so none of them has filled any part.
// An exit instruction counts beside them while it stands.
#include "cancel_by_number.hpp"

#include <pineforge/native_run_spec.hpp>
#include <pineforge/native_order_link.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/run_failure.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// Builds with the source layer also run the setting through a Pine run:
// test_open_order_cap_pine.cpp.

namespace {
using namespace pineforge::order_machine;

constexpr Market market{1, 1}; // one unit a step, one point a tick

struct Book {
    Account account{market, {1e9, 1, 1, 1}};
    Machine machine{market, &account};

    Book() {
        machine.jump(100);
        machine.start();
    }

    // A buy limit at 50 cannot fill while the price stays at 100.
    Ticket rest(const std::string& key, double level = 50) {
        return machine.place(machine.quote({key, key}, Side::Buy, 1, {Price::Limit, level}))
            .front().place;
    }
};

bool fail(const std::string& what) {
    std::cerr << "FAIL: " << what << '\n';
    return false;
}

// Three resting orders under a parameter of three, then a fourth.
bool stops_one_past_the_parameter() {
    Book book;
    book.machine.set_max_unfilled_orders(3);
    for (int i = 0; i < 3; ++i) book.rest("rest " + std::to_string(i));
    try {
        book.rest("one more");
    } catch (const std::runtime_error& error) {
        const auto* info = dynamic_cast<const pineforge::RunFailureInfo*>(&error);
        if (!info) return fail(std::string("an uncoded stop: ") + error.what());
        const std::string code = pineforge::run_failure_code_name(info->run_failure_code());
        const auto& args = info->run_failure().args;
        const std::string json = args ? *args : "";
        const std::string text = error.what();
        const std::string expected_text =
            "max_unfilled_orders: placing this order would make 4 unfilled orders open in the "
            "book, more than the limit of 3";
        if (code != "max_unfilled_orders_exceeded")
            return fail("the stop has code '" + code + "', expected max_unfilled_orders_exceeded");
        if (json != "{\"count\":4,\"limit\":3}")
            return fail("the stop has arguments " + json + ", expected {\"count\":4,\"limit\":3}");
        if (text != expected_text) return fail("the stop reads '" + text + "'");
        if (book.machine.orders().size() != 3)
            return fail("the refused order entered the book: "
                        + std::to_string(book.machine.orders().size()) + " orders");
        return true;
    }
    return fail("a fourth resting order under max_unfilled_orders 3 did not stop the run; the "
                "book holds " + std::to_string(book.machine.orders().size()) + " orders");
}

// Exactly as many resting orders as the parameter: the run goes on to its end.
bool runs_at_the_parameter() {
    Book book;
    book.machine.set_max_unfilled_orders(3);
    for (int i = 0; i < 3; ++i) book.rest("rest " + std::to_string(i));
    for (const double price : {100.0, 99.0, 101.0, 100.0}) {
        if (!book.machine.jump(price).empty()) return fail("a resting order at 50 filled");
        book.machine.start();
    }
    if (book.machine.orders().size() != 3)
        return fail("expected 3 working orders at the end, got "
                    + std::to_string(book.machine.orders().size()));
    return true;
}

// Two resting orders and a market order fill the parameter of three. The
// market order fills at the next price, so one more resting order fits.
bool a_filled_order_leaves_the_count() {
    Book book;
    book.machine.set_max_unfilled_orders(3);
    book.rest("rest 0");
    book.rest("rest 1");
    book.machine.place(book.machine.quote({"market", "market"}, Side::Buy, 1, {}));
    const auto fills = book.machine.jump(100);
    if (fills.size() != 1 || book.machine.orders().size() != 2)
        return fail("expected the market order to fill and leave two working orders, got "
                    + std::to_string(fills.size()) + " fills and "
                    + std::to_string(book.machine.orders().size()) + " working orders");
    book.machine.start();
    book.rest("rest 2");
    if (book.machine.orders().size() != 3)
        return fail("expected 3 working orders after the fill, got "
                    + std::to_string(book.machine.orders().size()));
    return true;
}

// At the parameter, a replacement takes the place of the order it replaces
// and a cancelled order frees its place.
bool replaced_and_cancelled_orders_leave_the_count() {
    Book book;
    book.machine.set_max_unfilled_orders(3);
    book.rest("rest 0");
    const Ticket second = book.rest("rest 1");
    const Ticket third = book.rest("rest 2");
    book.machine.place(book.machine.quote({"rest 1", "rest 1"}, Side::Buy, 1, {Price::Limit, 49}),
                       second);
    if (book.machine.orders().size() != 3)
        return fail("expected 3 working orders after the replacement, got "
                    + std::to_string(book.machine.orders().size()));
    cancel_by_number(book.machine, {third});
    book.rest("rest 3");
    if (book.machine.orders().size() != 3)
        return fail("expected 3 working orders after the cancel and a new order, got "
                    + std::to_string(book.machine.orders().size()));
    return true;
}

// Two exits and a resting order fill the parameter of three. One more of either
// kind is refused before any of it is stored.
bool exits_and_orders_share_the_count() {
    Book book;
    auto& machine = book.machine;
    machine.set_max_unfilled_orders(3);
    machine.place(machine.quote({"lot", "lot"}, Side::Buy, 1, {}));
    if (machine.jump(100).size() != 1) return fail("the lot did not open");
    machine.start();
    const auto exit = [&](const std::string& key) {
        machine.protect({{key, key}, {"lot"}, pineforge::QuantityIntent::all(), {{Price::Limit, 200}}});
    };
    // The first exit has the lot's one unit and the second has none.
    exit("first");
    exit("second");
    book.rest("rest");
    const auto refused = [&](auto send, const std::string& exits) {
        try {
            send();
        } catch (const std::runtime_error& error) {
            return error.what() == "max_unfilled_orders: placing this order would make 4 unfilled "
                                   "orders open in the book, more than the limit of 3; exit "
                                   "instructions among them: " + exits
                && machine.orders().size() == 1 && machine.cover().size() == 2
                && machine.lots().front().exits.size() == 2;
        }
        return false;
    };
    if (!refused([&] { exit("third"); }, "3"))
        return fail("a third exit beside one order was not refused whole");
    if (!refused([&] { book.rest("one more"); }, "2"))
        return fail("a second order beside two exits was not refused whole");
    return true;
}

// Unset, the parameter reads its default, and a few resting orders run as
// they always did.
bool default_parameter() {
    if (kDefaultMaxUnfilledOrders != 100000)
        return fail("the default reads " + std::to_string(kDefaultMaxUnfilledOrders));
    Book book;
    if (book.machine.max_unfilled_orders() != 100000)
        return fail("an unset parameter reads " + std::to_string(book.machine.max_unfilled_orders()));
    for (int i = 0; i < 5; ++i) book.rest("rest " + std::to_string(i));
    for (const double price : {100.0, 99.0}) {
        if (!book.machine.jump(price).empty()) return fail("a resting order at 50 filled");
        book.machine.start();
    }
    if (book.machine.orders().size() != 5)
        return fail("expected 5 working orders, got "
                    + std::to_string(book.machine.orders().size()));
    return true;
}

// A run spec that never sets the field carries the one named default.
bool native_run_raises_the_cap() {
    namespace no = pineforge::native_order;
    pineforge::NativeRunSpec spec;
    spec.identity = {"open-order-cap", 1};
    spec.initial_capital = 1e9;
    spec.point_value = spec.account_fx = 1;
    spec.max_unfilled_orders = 100001;
    const no::WorkingRequestCore journal(spec.identity);
    pineforge::NativeOrderLink link(journal, spec, fill_run_grid(1, 1));
    link.start(100);
    const auto rest = [&](std::uint64_t incarnation) {
        auto definition = std::make_shared<no::RequestDefinition>();
        definition->handle.incarnation = incarnation;
        definition->request.intent = no::Transact{1};
        definition->request.trigger = no::Limit{50};
        no::LiveRequest live;
        live.definition = definition;
        live.remaining = no::RemainingUnits{1};
        live.authority = no::BookTransaction{};
        live.trigger_state = no::LimitReady{};
        live.traits = no::order_trait::limited;
        link.place(live);
    };
    for (std::uint64_t i = 1; i <= spec.max_unfilled_orders; ++i) rest(i);
    if (link.state().orders.size() != 100001) return fail("native cap did not admit 100001 orders");
    try {
        rest(100002);
    } catch (const std::runtime_error& error) {
        const auto* info = dynamic_cast<const pineforge::RunFailureInfo*>(&error);
        if (!info || info->run_failure_code() != pineforge::RunFailureCode::max_unfilled_orders_exceeded)
            return fail(std::string("unexpected native stop: ") + error.what());
        const auto& args = info->run_failure().args;
        if (!args || *args != R"({"count":100002,"limit":100001})")
            return fail("wrong count or limit for refused order");
        if (link.state().orders.size() != 100001) return fail("refused order entered the book");
        return true;
    }
    return fail("native cap admitted order 100002");
}

bool spec_default_is_the_constant() {
    pineforge::NativeRunSpec spec;
    if (spec.max_unfilled_orders != kDefaultMaxUnfilledOrders)
        return fail("an unset run spec reads " + std::to_string(spec.max_unfilled_orders));
    return true;
}

// The run-spec digest, which is also the report's spec identity, moves only
// when the field is off its default: set to 7 it changes, set back to the
// default it is the digest of a spec that never set it.
bool digest_folds_only_off_the_default() {
    pineforge::NativeRunSpec spec;
    const std::uint64_t unset = pineforge::native_run_spec_digest(spec);
    spec.max_unfilled_orders = 7;
    const std::uint64_t seven = pineforge::native_run_spec_digest(spec);
    spec.max_unfilled_orders = kDefaultMaxUnfilledOrders;
    const std::uint64_t back = pineforge::native_run_spec_digest(spec);
    if (seven == unset) return fail("a cap of 7 left the run-spec digest unchanged");
    if (back != unset) return fail("the default cap set explicitly moved the run-spec digest");
    return true;
}

bool run(const char* name, bool (*check)()) {
    try {
        if (check()) return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << name << " threw: " << error.what() << '\n';
        return false;
    }
    std::cerr << "  in " << name << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = run("stops_one_past_the_parameter", stops_one_past_the_parameter);
    ok &= run("runs_at_the_parameter", runs_at_the_parameter);
    ok &= run("a_filled_order_leaves_the_count", a_filled_order_leaves_the_count);
    ok &= run("replaced_and_cancelled_orders_leave_the_count",
              replaced_and_cancelled_orders_leave_the_count);
    ok &= run("exits_and_orders_share_the_count", exits_and_orders_share_the_count);
    ok &= run("default_parameter", default_parameter);
    ok &= run("spec_default_is_the_constant", spec_default_is_the_constant);
    ok &= run("native_run_raises_the_cap", native_run_raises_the_cap);
    ok &= run("digest_folds_only_off_the_default", digest_folds_only_off_the_default);
    return ok ? 0 : 1;
}
