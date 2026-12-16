#pragma once

#include <pineforge/native_run_spec.hpp>

namespace pineforge::internal {

// Both native APIs accept the same grid words.
constexpr bool valid_price_grid(NativePriceGrid grid) noexcept {
    switch (grid) {
    case NativePriceGrid::None:
    case NativePriceGrid::QuantizeFills:
    case NativePriceGrid::QuantizeFillsAndTriggers:
        return true;
    }
    return false;
}

} // namespace pineforge::internal
