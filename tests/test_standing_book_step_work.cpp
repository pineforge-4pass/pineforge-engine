// SPDX-License-Identifier: Apache-2.0
//
// Counts the rows that one cancel, one fill and the calculations around them
// go over, and then those of the open lots' report. A fill touches the lot it
// opens, a cancel the lots that have exits, and a calculation the calls that
// have ended since the last one. Lots and orders that only stand there add
// nothing. The report finds each open lot behind the one before it.
//
// A close is no part of this: the average price and the paid fees of the lots
// that stay are additions over all of them.
#include <pineforge/bar.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "order_link_replay.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using order_action::TradeWork;

class Book final : public source::PineStrategyHost {
public:
    Book(int lots, int orders) : lots_(lots), orders_(orders) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            for (int i = 0; i < orders_; ++i) strategy_order("W" + std::to_string(i), true, 1, 10);
            for (int i = 0; i < lots_; ++i) strategy_order("L" + std::to_string(i), true, 1);
            break;
        case 2:
            before_ = work_;
            strategy_cancel("W0");
            strategy_order("New", true, 1);
            break;
        case 4:
            after_ = work_;
            break;
        }
    }

    bool check() {
        // The second bar shows the first lots every price that follows. The
        // new lot opens on the fourth.
        const std::vector<Bar> bars{
            {100, 100, 100, 100, 1, 60'000},  {100, 110, 90, 100, 1, 120'000},
            {100, 100, 100, 100, 1, 180'000}, {100, 105, 95, 100, 1, 240'000},
            {100, 100, 100, 100, 1, 300'000},
        };
        TradeWork::active = &work_;
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        TradeWork::active = nullptr;
        const auto held = static_cast<std::uint64_t>(lots_ + 1);
        const auto open = static_cast<std::uint64_t>(physical_position().lot_count);
        const auto waiting = source::OrderLinkTest::active(link_).machine.orders().size();
        const auto report = work_.listed - after_.listed;
        if (last_run_status() || open != held || waiting != static_cast<std::size_t>(orders_ - 1) || report < held) {
            std::fprintf(stderr, "NOT COMPARED: status %d/0, error '%s'/'', lots %llu/%llu, orders %zu/%d, "
                         "rows of the report %llu/%llu or more\n",
                         last_run_status(), last_error().c_str(), static_cast<unsigned long long>(open),
                         static_cast<unsigned long long>(held), waiting, orders_ - 1,
                         static_cast<unsigned long long>(report), static_cast<unsigned long long>(held));
            return false;
        }
        // Asked are the cancelled order and the filled one. The new lot's row
        // is written with its fill and before the next calculation. The end of
        // a run marks the open lots twice.
        const auto asked = after_.asked - before_.asked, listed = after_.listed - before_.listed;
        const bool same = asked == 2 && listed == 2 && report <= 2 * held;
        std::printf("%s %d lots, %d orders: asked %llu/2, listed %llu/2, in the report at most %llu/%llu\n",
                    same ? "PASS" : "FAIL", lots_, orders_, static_cast<unsigned long long>(asked),
                    static_cast<unsigned long long>(listed), static_cast<unsigned long long>(report),
                    static_cast<unsigned long long>(2 * held));
        return same;
    }

private:
    const int lots_, orders_;
    TradeWork work_, before_, after_;
};
} // namespace

int main() {
    const bool small = Book(100, 1'000).check();
    const bool large = Book(400, 4'000).check();
    return small && large ? 0 : 1;
}
