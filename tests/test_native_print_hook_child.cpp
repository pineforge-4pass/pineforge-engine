// A child sent from the print hook, on the leg on which its parent fills later,
// follows the first-match rule of any other child. The native engine page says:
// AtArmPrint lets it match at the print that armed it if that print already
// satisfies its level. With AfterArmPrint that print is consumed. A later
// crossing on the same leg counts under both.

#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;
using First = no::NativeArmFirstMatch;

struct Book final : Host {
    Book(First match, double price) : first_match(match), level(price) {}

    // The first print of the leg is 103. The parent still waits for 106.
    void on_native_print_end(const NativeDecisionContext&) override {
        if (child.incarnation) return;
        const auto point = current_execution_point();
        REQUIRE(point && point->price == 103);
        no::Request offer{no::Reduce{no::OwnerOpenedUnits{}}, "child", ""};
        offer.trigger = no::Limit{level};
        offer.owner = no::WaitForApplied{parent, no::NativeArmVisibility::Working, first_match};
        child = put(*this, offer);
    }

    First first_match;
    double level;
    no::RequestHandle parent, child;
};

void child_fill(First match, double level, double price, bool at_parents_print) {
    Book host(match, level);
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto first = tx(1, "first");
        first.trigger = no::Stop{103};
        put(h, first);
        auto parent = tx(2, "parent");
        parent.trigger = no::Stop{106};
        host.parent = put(h, parent);
    };
    REQUIRE(host.configure_native(spec("print-hook-child")).status == NativeSetupStatus::Applied);
    // The second bar walks 100, 99, 110, 105.
    const Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 110, 99, 105, 1, T + 60'000}};
    host.run(bars, 2);
    completed(host);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].handle() == host.parent);
    near(fills[1].resolved_price, 106);
    CHECK(fills[2].handle() == host.child);
    near(fills[2].resolved_price, price);
    near(fills[2].closed_units, 2);
    CHECK((fills[2].cursor == fills[1].cursor) == at_parents_print);
}

}  // namespace

int main() {
    // An offer at 104 is already met at 106, and trades at that print.
    // expectation corrected: 110 -> 106, because a child is an order from its entry's
    // opening on, wherever on the way it was sent, and "AtArmPrint (the default) lets a
    // reached level match on the owner's print" (native_order.hpp).
    test("met at the arming print", [] { child_fill(First::AtArmPrint, 104, 106, true); });
    // With that print spent, the next one is the high.
    test("arming print spent", [] { child_fill(First::AfterArmPrint, 104, 110, false); });
    // An offer at 108 is crossed on the way from 106 to 110.
    test("crossed later, by default", [] { child_fill(First::AtArmPrint, 108, 108, false); });
    test("crossed later, print spent", [] { child_fill(First::AfterArmPrint, 108, 108, false); });
    std::printf("test_native_print_hook_child: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
