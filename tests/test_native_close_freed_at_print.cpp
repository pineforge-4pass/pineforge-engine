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
        if (h.calculations == 3) CHECK(h.physical_position().signed_units == 0);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        // After one, both remaining units are reserved. The plain order
        // two can still trade and release the last unit for rest.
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
    if (fills.size() != 4) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 4 executions, got %zu (%s)\n",
                     scenario, fills.size(), host.last_error().c_str());
        ++failures;
        return;
    }
    CHECK(fills[0].handle() == lot && fills[0].opened_units == 3 * side && fills[0].resolved_price == 100);
    CHECK(fills[1].handle() == one);
    CHECK(fills[2].handle() == two);
    CHECK(fills[3].handle() == rest);
    for (std::size_t i = 1; i < fills.size(); ++i) {
        CHECK(fills[i].closed_units == 1 && fills[i].opened_units == 0);
        CHECK(fills[i].resolved_price == limit);
        CHECK(fills[i].interval_index() == 2);
        CHECK(fills[i].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    }
    CHECK(host.lots().empty() && host.native_working_requests().empty());
}
} // namespace

int main() {
    test("cancelled sale frees the close at 105", [] { freed_at_print(1, 105, 106, 104); });
    test("cancelled buy frees the close at 95", [] { freed_at_print(-1, 95, 94, 96); });
    return failures != 0;
}
