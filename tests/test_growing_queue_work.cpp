// SPDX-License-Identifier: Apache-2.0
//
// Counts the orders, senders and notes that one bar goes over while a position is open and
// every bar lays one more limit order that the price never comes to. A bar looks at the order
// it has laid, however many wait already. That holds for every single bar: the notes and texts
// are gone over when some of them have served, and here all are still in use.
#include <pineforge/bar.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "order_link_replay.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using order_action::TradeWork;

constexpr int bar_count = 5'000;

// The bars that begin with so many waiting orders, and the most that one of them goes over.
struct Span {
    std::size_t from, to;
    int bars;
    std::uint64_t most;

    void look(std::size_t waiting, std::uint64_t visited) {
        if (waiting < from || waiting >= to) return;
        ++bars;
        most = std::max(most, visited);
    }
};

class Queue final : public source::PineStrategyHost {
public:
    Queue() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    // From one call to the next lie the first call's orders, the way of the bar and what a
    // calculation does before it starts.
    void on_source_bar(const Bar&) override {
        const auto waiting = source::OrderLinkTest::active(link_).machine.orders().size();
        const auto now = visits(), visited = now - before_;
        for (auto* span : {&few_, &many_, &held_}) span->look(waiting, visited);
        before_ = now;

        const int bar = pine_bar_index();
        if (!bar) strategy_order("held", true, 1);
        strategy_order("waits " + std::to_string(bar), true, 1, 50);
    }

    bool check() {
        std::vector<Bar> bars;
        for (int i = 0; i < bar_count; ++i) bars.push_back({100, 101, 99, 100, 1, (i + 1) * 60'000LL});
        TradeWork::active = &work_;
        run(bars.data(), bar_count, "1", "1");
        TradeWork::active = nullptr;
        const auto waiting = source::OrderLinkTest::active(link_).machine.orders().size();
        const auto lots = physical_position().lot_count;
        if (last_run_status() || waiting != static_cast<std::size_t>(bar_count) || lots != 1
            || few_.bars != 1'000 || many_.bars != 1'000) {
            std::fprintf(stderr, "NOT COMPARED: status %d/0, error '%s'/'', orders %zu/%d, lots %zu/1, "
                                 "bars with 1000 orders and more %d/1000, with 4000 and more %d/1000\n",
                         last_run_status(), last_error().c_str(), waiting, bar_count,
                         static_cast<std::size_t>(lots), few_.bars, many_.bars);
            return false;
        }
        constexpr std::uint64_t most = 10;
        const bool same = few_.most == many_.most && held_.most <= most;
        std::printf("%s one bar goes over %llu orders, senders and notes at most while 1000 to 1999 orders wait, "
                    "over %llu while 4000 to 4999 wait, the same expected, and over %llu/%llu on any bar\n",
                    same ? "PASS" : "FAIL", static_cast<unsigned long long>(few_.most),
                    static_cast<unsigned long long>(many_.most), static_cast<unsigned long long>(held_.most),
                    static_cast<unsigned long long>(most));
        return same;
    }

private:
    std::uint64_t visits() const {
        const auto& w = work_;
        const auto orders = w.queued + w.indexed + w.queue_rows + w.book_rows + w.close_looks
                            + w.closes_sought + w.round_rows + w.member_rows;
        return orders + w.asked + w.lookups + w.listed + w.ranked + w.word_looks;
    }

    Span few_{1'000, 2'000, 0, 0}, many_{4'000, 5'000, 0, 0};
    Span held_{2, bar_count, 0, 0}; // every bar behind the one that opens the position
    std::uint64_t before_ = 0;
    TradeWork work_;
};
} // namespace

int main() { return Queue().check() ? 0 : 1; }
