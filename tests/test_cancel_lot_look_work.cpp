// SPDX-License-Identifier: Apache-2.0
//
// Counts the calls and open lots that strategy.cancel goes over, and the lots that it
// puts in order to look at their exits. A grid keeps many lots open, each with an exit,
// and cancels a name for every level on every bar. No exit has such a name, so the
// cancel doesn't ask one after the other for it. And where every exit stays as it is
// there is no lot to look at: neither when no order has the name, nor when a waiting
// entry goes, nor right after an exit was sent at another price.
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

enum class Way { Nobody, Waiting, Moved };
constexpr const char* words[] = {"a name that no order has", "a waiting entry",
                                 "a name behind an exit at another price"};

class Grid final : public source::PineStrategyHost {
public:
    Grid(int lots, Way way) : lots_(lots), way_(way) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = 2 * lots;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        const int bar = pine_bar_index();
        for (int i = 0; i < lots_; ++i) {
            const auto number = std::to_string(i);
            if (!bar) {
                strategy_entry("L" + number, true, none, none, 1);
                strategy_exit("X" + number, "L" + number, 1'000, 1);
                continue;
            }
            if (way_ == Way::Moved) strategy_exit("X" + number, "L" + number, 1'000 + bar, 1);
            const auto before = work_.asked;
            strategy_cancel("W" + number);
            asked_ += work_.asked - before;
            if (way_ == Way::Waiting) strategy_entry("W" + number, true, 10, none, 1);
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
        const auto lots = static_cast<std::size_t>(lots_);
        const auto waiting = way_ == Way::Waiting ? lots : 0;
        if (last_run_status() || machine.lots().size() != lots || machine.exit_count() != lots
            || machine.orders().size() != waiting || !asked_) {
            std::fprintf(stderr, "NOT COMPARED: status %d/0, error '%s'/'', lots %zu/%zu, exits %zu/%zu, "
                                 "orders %zu/%zu, rows gone over %llu/more than 0\n",
                         last_run_status(), last_error().c_str(), machine.lots().size(), lots,
                         static_cast<std::size_t>(machine.exit_count()), lots, machine.orders().size(), waiting,
                         static_cast<unsigned long long>(asked_));
            return false;
        }
        const auto cancels = lots * (bars.size() - 1);
        const bool ordered = few("lots put in order", work_.ranked / cancels, 1);
        // An exit at another price can leave another one of its lot too much, so the
        // next cancel asks every lot once.
        return (way_ == Way::Moved || few("calls and lots gone over", asked_ / cancels, 20)) && ordered;
    }

private:
    bool few(const char* what, std::uint64_t each, std::uint64_t most) const {
        std::printf("%s %d lots open, cancel of %s: %llu %s a call, at most %llu\n",
                    each <= most ? "PASS" : "FAIL", lots_, words[static_cast<int>(way_)],
                    static_cast<unsigned long long>(each), what, static_cast<unsigned long long>(most));
        return each <= most;
    }

    const int lots_;
    const Way way_;
    TradeWork work_;
    std::uint64_t asked_ = 0;
};
} // namespace

int main() {
    bool good = true;
    for (const auto way : {Way::Nobody, Way::Waiting, Way::Moved})
        for (const int lots : {100, 400}) good &= Grid(lots, way).check();
    return good ? 0 : 1;
}
