// The run-up follows the account's path, docs/order-machine.md :852-:861. Its percent base is the definition in docs/pages/metrics.md.
#include <pineforge/metrics_fold.hpp>
#include <pineforge/metrics_stream.hpp>
#include "equity_runup_fixture.hpp"

#include <cstdint>
#include <initializer_list>
#include <stdexcept>

int main() {
    equity_runup::Strategy strategy(equity_runup::Example::High, true);
    strategy.play();
    // One unit rises from 100 to 101 before closing the bar at 97.
    // The rise is 1 and its high is 1000 + 1 = 1001.
    equity_runup::require(strategy.report().max_equity_runup_pct == 1.0 / 1001.0 * 100.0);
}
