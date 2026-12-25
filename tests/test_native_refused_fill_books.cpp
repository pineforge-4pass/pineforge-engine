// A fill the kernel refuses is never traded, so after the refusal the order
// machine's book and the host's book are still one book.
//
// Target: what the order machine asks before it trades a fill
// (order_machine::Machine::refusal): the price, the limits of the run and the money.
//
// The run allows long openings only. The first calculation sends a market
// sale from flat, an opening the run refuses (OpeningDirection). The second
// sends a market buy of one unit, the third closes the book.
//
// Red before the fix: the machine traded the sale and opened a short lot; the
// kernel then refused the delivered fill, which only cancelled the machine's
// order by key, so the machine kept the short lot and its account kept the
// booking. The buy then closed that short lot in the machine while it opened a
// long lot on the host's flat book; its delivered cut named the refused
// opening, settlement answered InvalidBook, the run failed at the second bar
// ("native settlement commit failed") and neither the buy nor the exit was
// applied.
//
// The machine's lots have no public read. The applied event stands for them:
// it carries the split of the machine's own trade (opened and closed units),
// which the kernel installs only when it equals its inspection of the host's
// book. A buy that opens one unit and closes none says the machine held no
// short lot.
//
// The second row asks the machine alone. It is short one unit, and the run holds
// at most one unit. A stop that would close the short and open two units more is
// refused. Nothing has traded, so the short and the other member of the cancel
// group stay. Red before the fix: every refusal at a fill ended the cancel group.
//
// The third row sends an order that turns the position while the account is
// short of money, in a run that allows one lot. The margin call takes its unit
// before the turn, so the turn closes what is left and both books hold its one
// lot. Red before the change: the call waited behind the turn.
//
// The fourth row sends a close of everything at a price that is not there yet,
// and trades two orders at once behind it. The limit on the units refuses the
// first. The second turns the position, and the close buys back what it leaves.
// Red before the fix: the refused order gave the close its lots, so the turn
// ended the close and the short stayed.
//
// Source-free: it drives the native host and the order machine only.
#include "native_current_fixture.hpp"

#include <pineforge/order_money.hpp>

#include <cstdio>

using namespace r4_test;

namespace {

void refused_opening_leaves_one_book() {
    Host h;
    no::SubmitResult first{};
    h.calculation = [&first](Host& host) {
        switch (host.calculations - 1) {
        case 0: first = host.submit(tx(-1, "short")); break;
        case 1: put(host, tx(1, "long")); break;
        case 2:
            // The host's book after the buy: one long lot of one unit.
            REQUIRE(host.lots().size() == 1);
            near(host.lots().front().qty, 1.0);
            near(host.physical_position().signed_units, 1.0);
            put(host, flat("exit"));
            break;
        default: break;
        }
    };
    auto setup = spec("refused-fill-books");
    setup.allowed_open_directions = NativeOpenDirections::Long;
    run(h, setup, {100, 100, 100, 100});
    if (!h.last_error().empty()) std::printf("  %s: error '%s'\n", scenario, h.last_error().c_str());
    CHECK(h.last_error().empty());
    CHECK(h.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(h.calculations == 4);

    // The sale was refused, at the call or at its fill, and nothing of it was booked.
    bool refused = first.status == no::SubmitStatus::Rejected;
    for (const auto& row : events<no::MatchRejectedEvent>(h)) {
        if (row.request().label == "short")
            refused = refused || row.reason == no::MatchRejectReason::OpeningDirection;
    }
    CHECK(refused);
    const auto applied = events<no::ExecutionAppliedEvent>(h);
    for (const auto& row : applied) CHECK(row.request().label != "short");

    // Each later fill's split is the machine's own trade and matches the host's
    // book: the buy opened one lot and closed none, the exit closed that lot.
    REQUIRE(applied.size() == 2);
    CHECK(applied[0].request().label == "long");
    CHECK(applied[0].opened_units == 1 && applied[0].closed_units == 0);
    CHECK(applied[1].request().label == "exit");
    CHECK(applied[1].closed_units == 1 && applied[1].opened_units == 0);
    CHECK(h.lots().empty());
    near(h.physical_position().signed_units, 0.0);
}

// docs/pages/native-engine.md: "The short and any peers in the cancel group stay in place."
void refused_opening_leaves_the_group() {
    using namespace order_machine;
    Limits::Terms terms;
    terms.units = 1;
    const Limits limits(terms);
    Machine machine({1, 1}, nullptr, &limits);
    const auto place = [&](const char* key, Side side, Steps steps, Price price) {
        machine.place(machine.quote({key, key, From::NextPoint, {Group::Cancel, "pair"}},
                                    side, steps, price));
    };
    machine.jump(100);
    machine.start();
    place("short", Side::Sell, 1, {});
    machine.jump(100);
    REQUIRE(machine.held() == -1);
    machine.start();
    // Closing one of three units leaves two to open, one more than allowed.
    place("turn", Side::Buy, 3, {Price::Stop, 102});
    place("peer", Side::Buy, 1, {Price::Limit, 90});
    const auto turn = machine.jump(102);
    REQUIRE(turn.size() == 1);
    CHECK(turn.front().terms.key == "turn" && turn.front().refused);
    CHECK(machine.held() == -1);
    REQUIRE(machine.orders().size() == 1);
    CHECK(machine.orders().front().terms.key == "peer");
    // The peer then closes the short.
    machine.jump(90);
    CHECK(machine.held() == 0 && machine.orders().empty());
}

// docs/pages/native-engine.md: "A margin call trades at once, at the price at
// which the account's look finds the shortage".
void margin_call_before_a_turn(double side) {
    Host h;
    h.calculation = [side](Host& host) {
        switch (host.calculations) {
        case 1: put(host, tx(10 * side, "entry")); break;
        case 2:
            // Nine units at 100 need 9 * 100 * 0.5 = 450. Two fees leave
            // 620 - 2 * 110 = 400, so the look behind this calculation
            // calls for 50 / 50 = 1 unit. The call's own fee is left out.
            apply(host, put(host, reduce(1, "trim")));
            put(host, tx(-11 * side, "turn"));
            break;
        case 3:
            CHECK(host.lots().size() == 1);
            put(host, flat("exit"));
            break;
        default: break;
        }
    };
    auto setup = spec("margin-call-before-a-turn", 110);
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.initial_capital = 620;
    setup.quantity_grid = 1;
    setup.max_open_lots = 1;
    setup.margin = NativeMarginModel{.5, .5, .5, .5, 1, false};
    run(h, setup, {100, 100, 100, 100});
    if (!h.last_error().empty()) std::printf("  %s: error '%s'\n", scenario, h.last_error().c_str());
    completed(h);
    CHECK(events<no::MatchRejectedEvent>(h).empty());

    const auto applied = events<no::ExecutionAppliedEvent>(h);
    // expectation corrected: 4 fills -> 5, because the call trades at the close
    // that finds the shortage and no longer waits behind the turn.
    REQUIRE(applied.size() == 5);
    CHECK(applied[2].definition->origin == no::RequestOrigin::KernelLiquidation);
    CHECK(applied[2].interval_index() == 1);
    CHECK(applied[2].closed_units == 1 && applied[2].opened_units == 0);
    // The turn closes the eight left and opens 11 - 8 = 3.
    // expectation corrected: 9 closed -> 8, for the same reason.
    CHECK(applied[3].request().label == "turn");
    CHECK(applied[3].closed_units == 8 && applied[3].opened_units == -3 * side);
    CHECK(applied[4].request().label == "exit");
    CHECK(applied[4].closed_units == 3 && applied[4].opened_units == 0);
    CHECK(h.lots().empty());
    // Every fill is at 100, so only the fees are gone.
    // expectation corrected: 4 fees -> 5, one for the call.
    near(h.balance(), 620 - 5 * 110);
}

// docs/pages/native-engine.md: a close that waits "is looked at again after the next
// fill at that price", and a refusal concerns "the one order".
void refused_order_leaves_a_waiting_close() {
    Host h;
    h.calculation = [](Host& host) {
        if (host.calculations == 1) apply(host, put(host, tx(2, "entry")));
        if (host.calculations != 2) return;
        auto close = flat("close");
        close.trigger = no::Limit{110}; // to sell the two it needs a rise
        put(host, close);
        // 2 + 100 units are more than ten.
        const auto result = host.execute_current(command(put(host, tx(100, "more"))));
        const auto* refused = std::get_if<no::MatchRejectedEvent>(&result);
        REQUIRE(refused && refused->reason == no::MatchRejectReason::MaxAbsUnits);
        apply(host, put(host, tx(-4, "turn")));
    };
    auto setup = spec("refused-order-waiting-close");
    setup.max_abs_units = 10;
    run(h, setup, {100, 100, 100});
    completed(h);
    // The turn leaves 2 - 4 = -2, and 110 is a good price to buy them back at 100.
    const auto applied = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(applied.size() == 3);
    CHECK(applied[2].request().label == "close" && applied[2].closed_units == 2);
    near(applied[2].resolved_price, 100);
    CHECK(h.physical_position().signed_units == 0);
}

}  // namespace

int main() {
    test("a refused opening leaves one book", refused_opening_leaves_one_book);
    test("a refused opening leaves its cancel group", refused_opening_leaves_the_group);
    test("a margin call before a turn of a long leaves one book", [] { margin_call_before_a_turn(1); });
    test("a margin call before a turn of a short leaves one book", [] { margin_call_before_a_turn(-1); });
    test("a refused order leaves a waiting close waiting", refused_order_leaves_a_waiting_close);
    std::printf("test_native_refused_fill_books: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
