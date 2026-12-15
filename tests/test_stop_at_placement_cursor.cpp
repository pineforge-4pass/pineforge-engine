// SPDX-License-Identifier: Apache-2.0
#include "order_reading.hpp"
#include <pineforge/compat/pine/exit_activation.hpp>

int main() {
    using namespace order_reading;
    using namespace pineforge::compat::pine;
    // Recorded on TradingView (PBX reading).
    // A touch or a crossing at placement joins the round on either side.
    constexpr std::array held{false, false, false, false};
    const auto at = [](int direction, double cursor) {
        ExitPlacementEvidence placement;
        placement.position_cycle = 1;
        placement.entry_bar = 3;
        placement.direction = direction;
        placement.cursor_price = cursor;
        placement.stop_level = 100;
        return ExitActivationPolicy{placement}.holds_stop();
    };
    return compare("stop held (long touch, long past, short touch, short past)", held,
                   std::array{at(1, 100), at(1, 99), at(-1, 100), at(-1, 101)});
}
