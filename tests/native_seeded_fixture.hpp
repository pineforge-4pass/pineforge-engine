#pragma once
// Host::seed: a lot of the test's own price and fee, without an order.
#include "native_current_fixture.hpp"
#include "planted_lots.hpp"

namespace r4_test {

inline void Host::seed(double q, double price, uint64_t incarnation, double paid) {
    const auto result = planted::settle(*this, order_action::Transact{q},
        ex::Fill{price, "literal", "", incarnation, paid},
        ex::PhysicalExecutionContext{current_bar_.timestamp, bar_index_, {}});
    REQUIRE(result.status == ex::Status::Applied);
}

} // namespace r4_test
