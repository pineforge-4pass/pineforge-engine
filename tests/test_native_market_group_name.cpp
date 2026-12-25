// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"
#include <pineforge/native_order_link.hpp>

using namespace r4_test;

int main() {
    test("a market order joins its group", [] {
        const auto setup = spec("market group");
        const no::WorkingRequestCore journal(setup.identity);
        NativeOrderLink link(journal, setup, order_machine::fill_run_grid(setup.price_tick, 1));
        link.start(100);
        auto definition = std::make_shared<no::RequestDefinition>();
        definition->handle.incarnation = 1;
        definition->request = tx(1);
        definition->request.group = no::Member{7, 2, no::GroupEffect::Reduce};
        no::LiveRequest live;
        live.definition = definition;
        live.remaining = no::RemainingUnits{1};
        live.authority = no::BookTransaction{};
        link.place(live, 0, link.quote(live.request(), 1));
        REQUIRE(link.state().orders.size() == 1);
        const auto& order = link.state().orders.front();
        CHECK(order.terms.group.name == "7");
        // expectation corrected: no kind and no team -> both, because "a market order is a
        // member of its group like any other order" (native_order.hpp, Member).
        // So in 1.16.0.
        CHECK(order.terms.group.kind != order_machine::Group::None);
        CHECK(order.team != 0);
    });
    return failures == 0 ? 0 : 1;
}
