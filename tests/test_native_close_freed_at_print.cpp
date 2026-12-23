// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

void freed_at_print(double side, double limit, double end, double next) {
    Host host;
    no::RequestHandle lot, one, rest, two, waiting;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) lot = put(h, tx(3 * side, "lot"));
        if (h.calculations == 2) {
            auto first = tx(-side, "one");
            auto close = flat("rest");
            auto second = tx(-side, "two");
            first.trigger = close.trigger = second.trigger = no::Limit{limit};
            one = put(h, first);
            rest = put(h, close);
            two = put(h, second);
        }
        if (h.calculations == 3) CHECK(h.physical_position().signed_units == -side); // renewed: rule 16, "two" opens.
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        // The reply waits while rest and two take their turns at this price.
        if (fill.handle() == one) waiting = put(h, tx(-2 * side, "waiting"));
        if (fill.handle() == two) REQUIRE(h.cancel(waiting).status == no::CancelStatus::Cancelled);
    };
    auto setup = spec("close-freed-at-print");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {
        {100, 100, 100, 100, 1, T},
        {100, 100, 100, 100, 1, T + 60000},
        {100, std::max(100., end), std::min(100., end), end, 1, T + 120000},
        {next, next, next, next, 1, T + 180000},
    };
    host.run(bars, 4);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (fills.size() != 4 || host.lots().size() != 1) { // renewed: rule 16, the second transaction opens one lot.
        std::fprintf(stderr, "NOT COMPARED %s: executions %zu/4, lots %zu/1 (%s)\n",
                     scenario, fills.size(), host.lots().size(), host.last_error().c_str());
        ++failures;
        return;
    }
    CHECK(fills[0].handle() == lot && fills[0].opened_units == 3 * side && fills[0].resolved_price == 100);
    CHECK(fills[1].handle() == one);
    CHECK(fills[2].handle() == rest); // renewed: rule 13, rest has the earlier ticket.
    CHECK(fills[3].handle() == two); // renewed: rule 13, two follows rest at the same price.
    CHECK(fills[1].closed_units == 1 && fills[1].opened_units == 0);
    CHECK(fills[2].closed_units == 2 && fills[2].opened_units == 0); // renewed: rule 15, rest takes both units.
    CHECK(fills[3].closed_units == 0 && fills[3].opened_units == -side); // renewed: rule 16, two opens from flat.
    for (std::size_t i = 1; i < fills.size(); ++i) {
        CHECK(fills[i].resolved_price == limit);
        CHECK(fills[i].interval_index() == 2);
        CHECK(fills[i].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    }
    CHECK(host.lots()[0].entry_incarnation == two.incarnation); // renewed: rule 16, two owns the lot.
    CHECK(host.physical_position().signed_units == -side); // renewed: rule 16, the opposite unit remains.
    CHECK(host.native_working_requests().empty());
}

void freed_at_print(double side, double limit, double next) {
    struct Book final : Host {
        double direction = 0;
        no::RequestHandle waiting;

        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            // Two distinct prints on one leg, both with price improvement:
            // sell 103 + 2 and 104 + 1, or buy 97 - 2 and 96 - 1.
            const auto& label = facts.definition->request.label;
            if (label == "one") terms.resolved_price += 2 * direction;
            if (label == "two") terms.resolved_price += direction;
            return terms;
        }

        void on_native_print_end(const NativeDecisionContext& context) override {
            if (context.coordinate.interval_index != 2) return;
            const double held = physical_position().signed_units * direction;
            if (held == 2) waiting = put(*this, tx(-2 * direction, "waiting"));
            if (held == 1) {
                REQUIRE(native_working_request(waiting).has_value());
                REQUIRE(cancel(waiting).status == no::CancelStatus::Cancelled);
            }
        }
    } host;
    host.direction = side;
    no::RequestHandle lot, one, rest, two;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) lot = put(h, tx(3 * side, "lot"));
        if (h.calculations == 2) {
            auto first = tx(-side, "one");
            auto close = flat("rest");
            auto second = tx(-side, "two");
            first.trigger = no::Limit{limit - 2 * side};
            // At the second crossing, "rest" closes both units before "two"
            // opens one in the other direction. The hook sends "waiting" at
            // market, and it trades at the next opening.
            close.trigger = second.trigger = no::Limit{limit - side};
            one = put(h, first);
            rest = put(h, close);
            two = put(h, second);
        }
        // "A market order trades at an opening" (docs/pages/native-engine.md).
        // expectation corrected: -3 -> -1 unit at this close, because "waiting"
        // no longer trades at the end of the leg on which it was sent.
        if (h.calculations == 3) CHECK(h.physical_position().signed_units == -side);
    };
    auto setup = spec("close-freed-at-print");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {
        {100, 100, 100, 100, 1, T},
        {100, 100, 100, 100, 1, T + 60000},
        {100, std::max(100., limit), std::min(100., limit), limit, 1, T + 120000},
        {next, next, next, next, 1, T + 180000},
    };
    host.run(bars, 4);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (fills.size() != 5) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 5 executions, got %zu (%s)\n",
                     scenario, fills.size(), host.last_error().c_str());
        ++failures;
        return;
    }
    CHECK(fills[0].handle() == lot && fills[0].opened_units == 3 * side && fills[0].resolved_price == 100);
    CHECK(fills[1].handle() == one);
    CHECK(fills[2].handle() == rest);
    CHECK(fills[3].handle() == two);
    CHECK(fills[1].cursor.t < fills[2].cursor.t && fills[2].cursor.t == fills[3].cursor.t);
    const auto cancelled = events<no::CancelledEvent>(host);
    REQUIRE(cancelled.empty());
    CHECK(fills[4].handle() == host.waiting);
    CHECK(fills[2].ordinal < fills[3].ordinal && fills[3].ordinal < fills[4].ordinal);
    CHECK(fills[1].closed_units == 1 && fills[1].opened_units == 0);
    CHECK(fills[2].closed_units == 2 && fills[2].opened_units == 0);
    CHECK(fills[3].closed_units == 0 && fills[3].opened_units == -side);
    CHECK(fills[4].closed_units == 0 && fills[4].opened_units == -2 * side);
    CHECK(fills[1].resolved_price == limit);
    CHECK(fills[2].resolved_price == limit - side);
    CHECK(fills[3].resolved_price == limit);
    // expectation corrected: the end of bar 2's leg -> the open of bar 3, for the same reason.
    CHECK(fills[4].resolved_price == next);
    for (std::size_t i = 1; i < 4; ++i) {
        CHECK(fills[i].interval_index() == 2);
        CHECK(fills[i].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    }
    CHECK(fills[4].interval_index() == 3);
    CHECK(host.lots().size() == 2 && host.native_working_requests().empty());
}
} // namespace

int main() {
    test("the close precedes the second sale at 105", [] { freed_at_print(1, 105, 106, 104); });
    test("the close precedes the second buy at 95", [] { freed_at_print(-1, 95, 94, 96); });
    test("cancelled sale frees the close at 105", [] { freed_at_print(1, 105, 104); });
    test("cancelled buy frees the close at 95", [] { freed_at_print(-1, 95, 96); });
    return failures != 0;
}
