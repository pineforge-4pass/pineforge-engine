// SPDX-License-Identifier: Apache-2.0
//
// Counts the rows that an exit goes over while its entry still waits: orders, lots and
// calls, from the call to the journal at the end of the calculation. A grid lets many
// entries wait under names of their own, each with its exit, and sends all of them
// again on every bar. Such an exit has one entry to look at, and it costs no more when
// many others wait.
#include <pineforge/bar.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "order_link_replay.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using order_action::TradeWork;

class Grid final : public source::PineStrategyHost {
public:
    Grid(int entries, bool moves) : entries_(entries), moves_(moves) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = entries;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        const double limit = 10 + (moves_ ? pine_bar_index() : 0);
        for (int i = 0; i < entries_; ++i) {
            const auto number = std::to_string(i);
            strategy_entry("L" + number, true, limit, none, 1);
            strategy_exit("X" + number, "L" + number, 1'000, 1);
        }
    }

    bool check() {
        const std::vector<Bar> bars{
            {100, 101, 99, 100, 1, 60'000},  {100, 101, 99, 100, 1, 120'000},
            {100, 101, 99, 100, 1, 180'000}, {100, 101, 99, 100, 1, 240'000},
        };
        TradeWork::active = &work_;
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        TradeWork::active = nullptr;
        const auto& machine = source::OrderLinkTest::active(link_).machine;
        const auto entries = static_cast<std::size_t>(entries_);
        if (last_run_status() || machine.orders().size() != entries || machine.cover().size() != entries) {
            std::fprintf(stderr, "NOT COMPARED: status %d/0, error '%s'/'', orders %zu/%zu, exits %zu/%zu\n",
                         last_run_status(), last_error().c_str(), machine.orders().size(), entries,
                         machine.cover().size(), entries);
            return false;
        }
        // A list that has changed is gone over a few times before the rows of a name
        // are found in one step, once for all calls of a bar.
        constexpr std::uint64_t most = 40;
        const auto each = work_.asked / (entries * bars.size());
        std::printf("%s %d entries%s: %llu rows an exit, at most %llu\n", each <= most ? "PASS" : "FAIL",
                    entries_, moves_ ? " at other prices on every bar" : "",
                    static_cast<unsigned long long>(each), static_cast<unsigned long long>(most));
        return each <= most;
    }

private:
    const int entries_;
    const bool moves_;
    TradeWork work_;
};
} // namespace

int main() {
    bool good = true;
    for (const bool moves : {false, true})
        for (const int entries : {100, 400}) good &= Grid(entries, moves).check();
    return good ? 0 : 1;
}
