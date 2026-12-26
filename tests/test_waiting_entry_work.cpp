// SPDX-License-Identifier: Apache-2.0
//
// Counts the waiting orders that an entry goes over to find the one it corrects. A
// grid lets many entries wait and sends all of them again on every bar. Such an entry
// has one order to look at, and it costs no more when many others wait: neither where
// the prices move, nor where some orders have passed their stop and took a new turn,
// nor where the calls come in another order, nor where all wait in one cancel group.
// An entry at another price goes behind all others, and none of them moves for that.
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

enum class Way { Same, Moved, Armed, Backwards, Group };
constexpr const char* words[] = {"as they are", "at other prices", "with every second one past its stop",
                                 "from the last to the first", "at other prices in one cancel group"};

class Grid final : public source::PineStrategyHost {
public:
    Grid(int entries, Way way) : entries_(entries), way_(way) {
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
        const int bar = pine_bar_index();
        for (int i = 0; i < entries_; ++i) {
            const int number = way_ == Way::Backwards && bar ? entries_ - 1 - i : i;
            // The price passes the near stops on the second bar and never comes to a limit.
            const double stop = way_ != Way::Armed ? none : number % 2 ? 1'000 : 100.5;
            const bool group = way_ == Way::Group;
            strategy_entry("L" + std::to_string(number), true, limit(bar), stop, 1, {},
                           group ? "G" : "", group ? 1 : 0);
        }
    }

    bool check() {
        const std::vector<Bar> bars{
            {100, 101, 99, 100, 1, 60'000},  {100, 101, 99, 100, 1, 120'000},
            {100, 101, 99, 100, 1, 180'000}, {100, 101, 99, 100, 1, 240'000},
        };
        const auto later = bars.size() - 1;
        TradeWork::active = &work_;
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        TradeWork::active = nullptr;
        const auto& orders = source::OrderLinkTest::active(link_).machine.orders();
        const auto entries = static_cast<std::size_t>(entries_);
        std::size_t placed = 0, armed = 0;
        for (const auto& order : orders) {
            const auto& price = order.price;
            placed += (way_ == Way::Armed ? price.limit : price.level) == limit(static_cast<int>(later));
            armed += order.armed;
        }
        const auto past = way_ == Way::Armed ? entries / 2 : 0;
        if (last_run_status() || orders.size() != entries || placed != entries || armed != past) {
            std::fprintf(stderr, "NOT COMPARED: status %d/0, error '%s'/'', orders %zu/%zu, at their limit %zu/%zu, "
                                 "past their stop %zu/%zu\n",
                         last_run_status(), last_error().c_str(), orders.size(), entries, placed, entries,
                         armed, past);
            return false;
        }
        // A call asks for its order a few times, and at worst the first question halves
        // the queue.
        constexpr std::uint64_t most = 20;
        const auto each = (work_.queued + work_.asked) / (entries * later);
        // Sent again in the same sequence, the first of the queue is always the next to go behind the others.
        const auto moved = work_.queue_moves;
        const bool good = each <= most && !(moves() && moved);
        std::printf("%s %d entries sent again %s: %llu orders a call, at most %llu; %llu rows moved in all%s\n",
                    good ? "PASS" : "FAIL", entries_, words[static_cast<int>(way_)],
                    static_cast<unsigned long long>(each), static_cast<unsigned long long>(most),
                    static_cast<unsigned long long>(moved), moves() ? ", expected none" : "");
        return good;
    }

private:
    bool moves() const { return way_ == Way::Moved || way_ == Way::Group; }
    double limit(int bar) const { return 10 + (moves() ? bar : 0); }

    const int entries_;
    const Way way_;
    TradeWork work_;
};
} // namespace

int main() {
    bool good = true;
    for (const auto way : {Way::Same, Way::Moved, Way::Armed, Way::Backwards, Way::Group})
        for (const int entries : {100, 400}) good &= Grid(entries, way).check();
    return good ? 0 : 1;
}
