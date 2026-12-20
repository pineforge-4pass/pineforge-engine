// A fill the kernel refuses is never traded, so after the refusal the order
// machine's book and the host's book are still one book.
//
// Target: the one admission the order machine asks before it trades a fill
// (order_machine::Money::admits, asked in order_machine::Machine::fill),
// answered by the kernel through NativeOrderLink::admits and
// NativeExecutionConsumer::admission (src/native_execution_consumer.cpp).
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
// The second row asks that admission for a fill whose machine order has a key
// that is not a decimal incarnation (NativeOrderLink::admitted): it names no
// request, so the kernel is not asked and nothing throws. Red before the fix:
// the key was read with std::stoull, which throws std::invalid_argument on it.
//
// Source-free: it drives the native host and the order link only.
#include "native_current_fixture.hpp"

#include <pineforge/native_order_link.hpp>

#include <cstdint>
#include <cstdio>
#include <exception>
#include <vector>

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

void non_decimal_key_is_not_asked() {
    std::vector<std::uint64_t> asked;
    const NativeOrderLink::Admission admission =
        [&asked](std::uint64_t incarnation, double, bool, bool, bool) {
            asked.push_back(incarnation);
            return false;
        };
    order_machine::Order order;
    order.terms.key = "cover";
    order.steps = 1;
    bool threw = false;
    bool admitted = false;
    try {
        admitted = NativeOrderLink::admitted(admission, order, 100.0, 1, 0);
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(!threw);
    CHECK(admitted);
    CHECK(asked.empty());

    // A decimal key asks the kernel about that incarnation, and its answer stands.
    order.terms.key = "42";
    CHECK(!NativeOrderLink::admitted(admission, order, 100.0, 1, 0));
    REQUIRE(asked.size() == 1);
    CHECK(asked.front() == 42);
}

}  // namespace

int main() {
    test("a refused opening leaves one book", refused_opening_leaves_one_book);
    test("a non-decimal key is not asked", non_decimal_key_is_not_asked);
    std::printf("test_native_refused_fill_books: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
