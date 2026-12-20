// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

void refused_replacement_keeps_the_opening() {
    Host host;
    no::RequestHandle bid;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            bid = put(h, {no::Transact{1}, "entry", "", no::Limit{99}});
            const auto changed = h.replace(bid, {no::Transact{-1}, "entry", "", no::Limit{101}});
            CHECK(changed.status == no::ReplaceStatus::ReplaceRejected);
            CHECK(changed.reason == no::RequestRejectReason::PlacementAdmission);
            CHECK(!changed.successor);
            CHECK(h.native_working_request(bid));
        } else if (h.calculations == 2) {
            put(h, tx(-1, "sell"));
        }
    };
    auto setup = spec("replace-direction");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 98, 98});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (fills.size() != 2) {
        std::fprintf(stderr, "NOT COMPARED opening and cut: expected 2 fills, got %zu (%s)\n",
                     fills.size(), host.last_error().c_str());
        ++failures;
        return;
    }
    CHECK(fills.front().handle() == bid && fills.front().opened_units == 1);
    CHECK(fills.back().closed_units == 1 && fills.back().opened_units == 0);
    CHECK(host.lots().empty());
}
} // namespace

int main() {
    r4_test::test("refused replacement keeps the opening", refused_replacement_keeps_the_opening);
    return r4_test::failures == 0 ? 0 : 1;
}
