// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"
#include <pineforge/native_order_link.hpp>

using namespace r4_test;

int main() {
    test("a market order keeps its group name without joining the group", [] {
        const auto setup = spec("market group");
        NativeOrderLink link(setup, order_machine::fill_run_grid(setup.price_tick, 1),
                             [](auto, double, bool, bool, bool) { return true; });
        link.start(100);
        auto definition = std::make_shared<no::RequestDefinition>();
        definition->handle.incarnation = 1;
        definition->request = tx(1);
        definition->request.group = no::Member{7, 2, no::GroupEffect::Reduce};
        no::LiveRequest live;
        live.definition = definition;
        live.remaining = no::RemainingUnits{1};
        live.authority = no::BookTransaction{};
        auto quote = link.quote(live.request(), 1, 100);
        CHECK(quote.order.terms.group.name == "7");
        link.place(live, 0, std::move(quote));
        REQUIRE(link.state().orders.size() == 1);
        const auto& order = link.state().orders.front();
        CHECK(order.terms.group.name == "7");
        CHECK(order.terms.group.kind == order_machine::Group::None);
        CHECK(order.team == 0);
    });
    return failures == 0 ? 0 : 1;
}
