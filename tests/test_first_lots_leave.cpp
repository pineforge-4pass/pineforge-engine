// SPDX-License-Identifier: Apache-2.0
//
// Counts the rows that are gone over or moved while all lots of a script close in one
// bar, each by an exit of its own, the oldest first. The lots that stay are left alone,
// so such a fill costs no more when more of them are open.
#include <pineforge/bar.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "order_link_replay.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

namespace {
using namespace pineforge;
using order_action::TradeWork;

class Book final : public source::PineStrategyHost {
public:
    Book(int lots, bool by_name) : lots_(lots), by_name_(by_name) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = lots;
        config.close_entries_rule_any = by_name;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    // The first bar sends the entries and the second one the exits. The third bar reaches
    // all of them, and only its fills are counted.
    void on_source_bar(const Bar&) override {
        TradeWork::active = nullptr;
        for (int i = 0; i < lots_; ++i) {
            const auto number = std::to_string(i);
            if (pine_bar_index() == 0) strategy_entry("L" + number, true);
            if (pine_bar_index() == 1)
                strategy_exit("X" + number, "L" + number, 110, std::numeric_limits<double>::quiet_NaN());
        }
        if (pine_bar_index() == 1) TradeWork::active = &work_;
    }

    bool check() {
        const Bar bars[] = {{100, 101, 99, 100, 1, 60'000}, {100, 101, 99, 100, 1, 120'000},
                            {100, 120, 99, 100, 1, 180'000}};
        run(bars, 3, "1", "1");
        TradeWork::active = nullptr;
        const auto& book = source::OrderLinkTest::active(link_);
        const auto lots = static_cast<std::size_t>(lots_);
        if (last_run_status() || book.closed != lots || !book.machine.lots().empty()
            || !book.machine.cover().empty() || !book.entry_lots.empty()) {
            std::fprintf(stderr, "NOT COMPARED: status %d/0, error '%s'/'', closed %zu/%zu, left %zu lots, %zu calls, "
                         "%zu rows\n", last_run_status(), last_error().c_str(), book.closed, lots,
                         book.machine.lots().size(), book.machine.cover().size(), book.entry_lots.size());
            return false;
        }
        const auto asked = work_.asked / lots;
        const bool good = asked <= most && !work_.moved_rows;
        std::printf("%s %d lots, %s: %llu rows gone over for each fill, at most %llu; %llu rows moved in all, "
                    "expected none\n", good ? "PASS" : "FAIL", lots_, by_name_ ? "closed by name" : "the oldest first",
                    static_cast<unsigned long long>(asked), static_cast<unsigned long long>(most),
                    static_cast<unsigned long long>(work_.moved_rows));
        return good;
    }

private:
    // A few questions go over all rows before a table of names is made for the rest.
    static constexpr std::uint64_t most = 40;

    const int lots_;
    const bool by_name_;
    TradeWork work_;
};
} // namespace

int main() {
    bool good = true;
    for (const bool by_name : {false, true})
        for (const int lots : {100, 400}) good &= Book(lots, by_name).check();
    return good ? 0 : 1;
}
