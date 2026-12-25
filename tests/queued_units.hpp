#pragma once
#include <pineforge/native_order_link.hpp>

#include <string>

// The units that a request's order names in the queue of its run, 0 without one.
inline double queued_units(const pineforge::NativeOrderLink& link,
                           const pineforge::native_order::RequestHandle& request) {
    const auto key = std::to_string(request.incarnation);
    for (const auto& order : link.state().orders)
        if (order.terms.key == key) return link.units(order.steps);
    return 0;
}
