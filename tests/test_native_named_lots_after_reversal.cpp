// A stop that names its lots ends with the reversal that closes them. The lot
// the reversal opens is not one of them, not even under the same label, so the
// stop never closes it.

#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

void stop_ends_with_its_lots(double side) {
    Host host;
    no::RequestHandle first, second, stop, reversal;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            first = put(h, tx(side, "lot"));
            second = put(h, tx(2 * side, "lot"));
        } else if (h.calculations == 2) {
            near(h.physical_position().signed_units, 3 * side);
            auto order = flat("stop");
            order.owner = no::BindOpenings{{first, second}, h.cycle()};
            order.trigger = no::Stop{100 - 10 * side};
            stop = put(h, order);
        } else if (h.calculations == 3) {
            // Five units the other way: three close both lots, two open one.
            reversal = put(h, tx(-5 * side, "lot"));
        } else if (h.calculations == 4) {
            near(h.physical_position().signed_units, -2 * side);
            CHECK(h.native_working_requests().empty());
        }
    };
    // The stop stands at 90 or at 110. The last two prices pass both.
    run(host, spec("named-lots-after-reversal"), {100, 100, 100, 100, 80, 120});
    completed(host);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[2].handle() == reversal);
    near(fills[2].closed_units, 3);
    near(fills[2].opened_units, -2 * side);

    // The native engine page: the stop binds a fixed set of lots, and a new
    // lot with the same label is excluded. The C header: an order whose owner
    // left the book is cancelled as OwnerGone.
    const auto ended = events<no::CancelledEvent>(host);
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].handle() == stop);
    CHECK(ended[0].reason == no::CancelReason::OwnerGone);
    CHECK(ended[0].cause && ended[0].cause->ordinal == fills[2].ordinal);
    near(host.physical_position().signed_units, -2 * side);
}

}  // namespace

int main() {
    test("long lots reversed to short", [] { stop_ends_with_its_lots(1); });
    test("short lots reversed to long", [] { stop_ends_with_its_lots(-1); });
    std::printf("test_native_named_lots_after_reversal: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
