#pragma once

#include <pineforge/native_run_spec.hpp>

namespace pineforge::internal {

// Both native APIs accept the same grid words. The retired word 1 has no name.
constexpr bool valid_price_grid(NativePriceGrid grid) noexcept {
    switch (grid) {
    case NativePriceGrid::None:
    case NativePriceGrid::QuantizeFillsAndTriggers:
        return true;
    }
    return false;
}

} // namespace pineforge::internal
