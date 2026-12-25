// SPDX-License-Identifier: Apache-2.0
//
// Counts how many accepted orders of exits a script's calculations look up again in the
// book. The strategy opens one more lot with an exit of its own on every bar. While no
// exit leaves, none is looked up, however many stand. Once one was moved, was cancelled
// or has traded, its orders are taken off at the end of that calculation, and all others
// stay. The order that it has from then on was never told, so when that one moves again on
// later bars, nothing is looked up.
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

enum class Last { Stands, Moves, GoesOn, Cancels, Trades };
constexpr const char* names[] = {"no exit leaves", "one exit is moved", "one exit is moved on every later bar",
                                 "one exit is cancelled", "one exit trades"};

class Ladder final : public source::PineStrategyHost {
public:
    Ladder(int lots, Last last) : lots_(lots), last_(last) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = lots + 1;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        const auto number = std::to_string(bar);
        if (bar < lots_ || last_ != Last::GoesOn) {
            strategy_entry("L" + number, true);
            strategy_exit("X" + number, "L" + number, 1'000, bar ? 1 : 50);
        }
        if (bar < lots_) return;
        if (last_ == Last::Moves || last_ == Last::GoesOn) strategy_exit("X0", "L0", 900 + bar, 50);
        if (last_ == Last::Cancels) strategy_cancel("X0");
    }

    bool check() {
        // Bar number lots_ opens the last lot. Only where one exit trades does it reach the first stop.
        std::vector<Bar> bars;
        const int last_bar = last_ == Last::GoesOn ? 2 * lots_ : lots_;
        for (int i = 0; i <= last_bar; ++i)
            bars.push_back({100, 101, i == lots_ && last_ == Last::Trades ? 40. : 99., 100, 1, 60'000LL * (i + 1)});
        TradeWork work;
        TradeWork::active = &work;
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        TradeWork::active = nullptr;
        const auto& machine = source::OrderLinkTest::active(link_).machine;
        const std::size_t lots = lots_ - (last_ == Last::Trades);
        if (last_run_status() || machine.lots().size() != lots) {
            std::fprintf(stderr, "NOT COMPARED: %s: status %d/0, error '%s'/'', lots %zu/%zu\n",
                         names[static_cast<int>(last_)], last_run_status(), last_error().c_str(),
                         machine.lots().size(), lots);
            return false;
        }
        std::size_t rows = 0, standing = 0;
        machine.accepted_orders.each([&](const auto& row) { rows += row.parent != 0; });
        for (const auto& lot : machine.lots())
            for (const auto& exit : lot.exits)
                for (const auto& leg : exit.work) standing += machine.accepted_orders.count(leg.place);
        // An exit has two orders here. A moved one has no row for the order at its new price.
        const bool leaves = last_ == Last::Moves || last_ == Last::GoesOn || last_ == Last::Cancels;
        const std::size_t least = 2 * (lots - leaves);
        const std::uint64_t most = last_ == Last::Stands ? 0 : 2 * lots_;
        const bool good = rows == standing && standing >= least && work.leg_looks <= most;
        std::printf("%s %d lots, %s: %llu orders of exits looked up, at most %llu; %zu rows for them, "
                    "%zu stand, at least %zu\n", good ? "PASS" : "FAIL", lots_, names[static_cast<int>(last_)],
                    static_cast<unsigned long long>(work.leg_looks), static_cast<unsigned long long>(most),
                    rows, standing, least);
        return good;
    }

private:
    const int lots_;
    const Last last_;
};
} // namespace

int main() {
    bool good = true;
    for (const auto last : {Last::Stands, Last::Moves, Last::GoesOn, Last::Cancels, Last::Trades})
        good &= Ladder(40, last).check();
    return good ? 0 : 1;
}
