// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

using namespace r4_test;

int main() {
    test("a resting target uses the position left by the market order", [] {
        Host host;
        no::RequestHandle target, sale;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(1));
            if (h.calculations != 2) return;
            REQUIRE(h.physical_position().signed_units == 1);
            // The limit quotes two while long. After the sale it must buy
            // three to cover the short and open the requested two. The sale is
            // sent first, so it has its turn first.
            sale = put(h, tx(-2, "sale"));
            target = put(h, {no::ReverseTo{2}, "target", "", no::Limit{99}});
        };
        auto setup = spec("target-after-turn");
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        run(host, setup, {100, 100, 99});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 3);
        CHECK(fills[1].handle() == sale && fills[1].closed_units == 1 && fills[1].opened_units == -1);
        CHECK(fills[2].handle() == target && fills[2].terminal);
        CHECK(fills[2].cursor.point.path_phase == NativePathPhase::Open);
        CHECK(fills[2].cursor.point.ordinal == fills[1].cursor.point.ordinal);
        CHECK(fills[2].closed_units == 1 && fills[2].opened_units == 2);
        CHECK(host.physical_position().signed_units == 2);
    });
    return failures != 0;
}
