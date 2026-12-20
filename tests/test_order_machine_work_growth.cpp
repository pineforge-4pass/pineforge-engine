// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>

namespace {
using pineforge::source::OrderLink;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Strategy final : pineforge::source::PineStrategyHost {
    Strategy() {
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital = 100'000;
        config_.process_orders_on_close = true;
        reset_run_state();
        link_.begin();
    }

    void on_source_bar(const pineforge::Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    std::optional<std::uint64_t> measure(int count) {
        std::uint64_t steps = 0;
        for (int i = 0; i < count; ++i) {
            // Keep one order name. Each fill adds one lot, one distinct
            // note and one distinct comment of the same length.
            const auto comment = std::to_string(1000 + i);
            link_.bar({100, 100, 100, 100, 60'000LL * (i + 1), i, 0},
                      [&](const OrderLink::Piece&, bool) {
                          link_.order("L", true, none, none, 1, comment, {}, 0);
                      });
            const auto lots = physical_position().lot_count;
            const auto tail = open_trade_entry_comment(i);
            if (lots != static_cast<std::size_t>(i + 1) || tail != comment) {
                std::cerr << "NOT COMPARED: expected " << i + 1 << " lots and tail " << comment
                          << ", got " << lots << " lots and tail '" << tail << "'\n";
                return std::nullopt;
            }

            pineforge::BrokerStateHashSink sink;
            const auto writes = link_.hash_state_and_count_text_writes(sink);
            if (!writes) {
                std::cerr << "NOT COMPARED: bar " << i
                          << " expected text writes for a new comment, got 0\n";
                return std::nullopt;
            }
            steps += writes;
        }
        link_.end();
        return steps;
    }
};
} // namespace

int main() {
    constexpr int n = 64;
    const auto small = Strategy{}.measure(n);
    if (!small) return 1;
    const auto large = Strategy{}.measure(4 * n);
    if (!large) return 1;
    const auto bound = 4 * *small;
    std::cout << "steps(" << n << ")=" << *small << " steps(" << 4 * n << ")=" << *large
              << " bound=" << bound << '\n';
    return *large <= bound ? 0 : 1;
}
