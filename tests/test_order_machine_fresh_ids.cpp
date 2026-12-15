#include "order_words.hpp"

#include <pineforge/order_run.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <iostream>
#include <ratio>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;
using pineforge::QuantityIntent;
using Milliseconds = std::chrono::duration<double, std::milli>;

struct FreshIds final : Host {
    Machine machine{{1, 1}, order_words::lot_rank};
    Run run{machine, {}, *this};
    std::size_t entries = 0, opened = 0, closed = 0;

    bool passed(double) override { return false; }

    void calculate(double, bool) override {
        if (!machine.held()) {
            const auto id = "e" + std::to_string(++entries);
            machine.entry({id, id}, Side::Buy, 1, 1);
        }
        machine.exit({"exit", "exit"}, {}, QuantityIntent::all(),
                     {{Price::Stop, 5, true}, {Price::Limit, 5, true}});
    }

    void filled(const Fill& fill) override {
        if (fill.opened) ++opened;
        closed += fill.taken.size();
    }

    Milliseconds bars(int first, int last) {
        const auto start = std::chrono::steady_clock::now();
        for (int bar = first; bar <= last; ++bar) {
            // Open on even bars. Odd bars reach the stop or the limit in turn.
            run.open(100);
            run.move(bar % 4 == 1 ? 94 : 99);
            run.move(bar % 4 == 3 ? 106 : 101);
            run.close(100);
        }
        return std::chrono::steady_clock::now() - start;
    }
};

bool fresh_ids() {
    FreshIds host;
    const auto early = host.bars(1, 1000);
    host.bars(1001, 4000);
    const auto late = host.bars(4001, 5000);
    std::cout << "bars 1-1000: " << early.count() << " ms, bars 4001-5000: "
              << late.count() << " ms\n";
    const auto& state = host.machine.state();
    if (host.entries != 2500 || host.opened != host.entries || host.closed != 2499 ||
        state.seen.size() != host.entries || state.seen_at.size() != state.seen.size()) {
        std::cerr << "NOT COMPARED: expected 2500 entries and openings, 2499 closes and 2500 ids; got "
                  << host.entries << " entries, " << host.opened << " openings, "
                  << host.closed << " closes, " << state.seen.size() << " ids and "
                  << state.seen_at.size() << " positions\n";
        return false;
    }
    if (late > 2 * early + std::chrono::milliseconds(50)) {
        std::cerr << "last 1000 bars exceeded twice the first 1000 plus 50 ms\n";
        return false;
    }
    return true;
}

bool two_ranks() {
    const std::vector<std::string> ids{
        "A", "Q", "B", "C", "D", "E", "F", "G", "H", "I", "J", "q", "K", "L"};
    std::vector<std::size_t> ranks;
    Machine machine({1, 1}, [&](const std::string& id, std::size_t count, std::size_t younger) {
        const auto rank = order_words::lot_rank(id, count, younger);
        ranks.push_back(rank);
        return rank;
    });
    for (const auto& id : ids) order_words::remember(machine, id, 1);
    machine.start();
    machine.order({"Q", "Q"}, Side::Buy, 1);
    machine.order({"q", "q"}, Side::Buy, 1);
    const auto opened = machine.jump(100);
    if (opened.size() != 2 || machine.lots().size() != 2 || machine.state().seen != ids) {
        std::cerr << "NOT COMPARED: expected 2 openings, 2 lots and 14 ids in order; got "
                  << opened.size() << " openings, " << machine.lots().size() << " lots and "
                  << machine.state().seen.size() << " ids\n";
        return false;
    }
    machine.start();
    machine.exit({"exit", "exit"}, {}, QuantityIntent::all(), {{Price::Limit, 105}});

    // Q and q both land in slot 17 with the wider mask.
    const auto old_rank = [&](const std::string& id) -> std::size_t {
        const auto younger = std::find(ids.rbegin(), ids.rend(), id) - ids.rbegin();
        return 17 * 14 + younger;
    };
    if (ranks != std::vector<std::size_t>{old_rank("Q"), old_rank("q")}) {
        std::cerr << "expected one rank per lot in opening order: 250, 240\n";
        return false;
    }
    const auto fills = machine.jump(105);
    if (fills.size() != 2 || fills[0].owner != opened[1].lot || fills[1].owner != opened[0].lot) {
        std::cerr << "the younger id should trade first in the shared slot\n";
        return false;
    }
    return true;
}
} // namespace

int main() {
    return fresh_ids() && two_ranks() ? 0 : 1;
}
