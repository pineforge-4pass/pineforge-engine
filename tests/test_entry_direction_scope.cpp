// SPDX-License-Identifier: Apache-2.0
#include "../src/source/order_link_run.hpp"

#include <orders/entries.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>

namespace pineforge::source {
struct OrderLinkTest {
    static auto& run(OrderLink& link) { return *link.run_; }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;

// Rule 4: a direction declaration limits the caller's own entry units.
// A direct order on the same book still gets its requested size.
struct Host final : source::PineStrategyHost {
    explicit Host(bool buy) : buy(buy) {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_pine_risk_direction(buy ? -1 : 1);
    }

    void on_source_bar(const Bar&) override {
        ++callbacks;
        set_pine_risk_direction(0);
        auto& book = source::OrderLinkTest::run(link_);
        const auto side = buy ? order_machine::Side::Buy : order_machine::Side::Sell;
        const pine::orders::OrderCall call{"entry", side, 2};
        strategy_entry(call.id, buy, call.limit, call.stop, call.qty);
        const auto& pending = book.machine.orders();
        if (!pending.empty()) {
            std::cerr << "Barred entry: expected 0 orders, got " << pending.size() << '\n';
            return;
        }
        pine::orders::entry(book.machine, book.settings, book.moment(), call);
        if (pending.size() != 1) {
            std::cerr << "Direct entry: expected 1 order, got " << pending.size() << '\n';
            return;
        }
        const auto& order = pending.front();
        const auto steps = order.side == side ? order.steps : -order.steps;
        if (steps != 2)
            std::cerr << "Direct entry: expected 2 steps on requested side, got " << steps << '\n';
        matched = steps == 2;
        strategy_cancel(call.id);
    }

    bool buy;
    int callbacks = 0;
    bool matched = false;
};
} // namespace

int main() {
    const pineforge::Bar bar{100, 100, 100, 100, 1, 1'704'067'200'000LL};
    for (bool buy : {false, true}) {
        Host host(buy);
        host.run(&bar, 1, "1", "1");
        if (host.last_run_status() != 0 || !host.last_error().empty() || host.callbacks != 1) {
            std::cerr << "NOT COMPARED: expected status 0, no error and 1 callback; got "
                      << host.last_run_status() << ", '" << host.last_error() << "', "
                      << host.callbacks << '\n';
            return 1;
        }
        if (!host.matched) return 1;
    }
}
