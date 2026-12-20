// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/order_link_run.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>

namespace pineforge::source {
struct OrderLinkTest {
    static auto admit(const OrderLink& link, const pine::orders::CloseCall& call) {
        return link.run_->admit_close(call);
    }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();

struct Script : source::PineStrategyHost {
    Script() {
        attach_pine_execution_adapter();
        configure_pine_strategy({});
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("E", true, 100, na, 2);
            // Rule 7: a flat close leaves the pending entry alone.
            at = "close_all";
            strategy_close_all();
            at = "withdraw";
            strategy_exit_cancel_bracket("old", "absent");
            at = "exit";
            strategy_exit("target", "E", 120, na);
            at = {};
        }
        if (pine_bar_index() == 1) {
            // E is held. Reusing the working target takes no third slot.
            at = "replace";
            strategy_exit("target", "E", 120, na);
            working = pending_order_count();
            at = "close";
            strategy_close("E");
            at = {};
        }
    }

    std::string_view at;
    int working = -1;
};

struct CloseAdmission final : Script {
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        constexpr auto shared = "Close entry(s) order strategy.close_7";
        strategy_entry(shared, true, 100, na, 2);
        const auto pending = pending_order_count();
        if (pending != 1) {
            std::cerr << "Close admission NOT COMPARED: pending " << pending << "/1\n";
            return;
        }
        at = "shared key";
        const auto event = source::OrderLinkTest::admit(link_, {"", 7});
        if (event.key != shared) {
            std::cerr << "FAIL admitted key '" << event.key << "'/'" << shared << "'\n";
            return;
        }
        at = "numbered key";
        source::OrderLinkTest::admit(link_, {"", 8, 1});
        at = {};
    }
};

template<class Host = Script>
int check(std::uint64_t slots, std::string_view refused = {}) {
    Host script;
    auto* host = static_cast<BacktestEngine*>(&script);
    pf_scratch_tables_v1 config{};
    config.struct_size = sizeof config;
    config.version = 1;
    config.backend = PF_SCRATCH_TABLE_BOUNDED_MEMORY;
    const int tables = strategy_set_scratch_tables_v1(host, &config);
    const int limit = strategy_set_scratch_live_order_ids_limit_v1(host, slots);
    if (tables || limit) {
        std::cerr << "Live ids NOT COMPARED: scratch " << tables << "/0 limit " << limit << "/0\n";
        return 1;
    }
    const Bar bars[] = {
        {110, 110, 110, 110, 1, 60000},
        {100, 104, 100, 104, 1, 120000},
        {106, 120, 106, 120, 1, 180000},
    };
    script.run(bars, 3, "1", "1", false);
    if (!refused.empty()) {
        const std::string_view code = strategy_get_last_error_code(host);
        const std::string_view args = strategy_get_last_error_args(host);
        constexpr std::string_view expected = R"({"resource":"cohort_orders_live"})";
        if (script.at == refused && script.last_run_status() == 1
            && code == "scratch_capacity_exceeded" && args == expected)
            return 0;
        std::cerr << "Live ids FAIL: slots " << slots << " call " << script.at << '/' << refused
                  << " status " << script.last_run_status() << "/1 code " << code
                  << "/scratch_capacity_exceeded args " << args << '/' << expected << '\n';
        return 1;
    }
    if (script.last_run_status() != 0 || !script.last_error().empty()
        || script.script_bars_processed() != 3 || script.working != 1
        || script.report_trade_count() != 1) {
        std::cerr << "Live ids NOT COMPARED: status " << script.last_run_status()
                  << "/0 error '" << script.last_error() << "'/'' bars "
                  << script.script_bars_processed() << "/3 working " << script.working << "/1 trades "
                  << script.report_trade_count() << "/1\n";
        return 1;
    }
    const auto trade = script.get_report_trade(0);
    if (trade.is_long && trade.qty == 2 && trade.entry_id == "E"
        && trade.entry_bar_index == 1 && trade.entry_price == 100
        && trade.exit_id == "Close entry(s) order E" && trade.exit_bar_index == 2 && trade.exit_price == 106 // Named entry close.
        && !trade.open_at_end && script.live_position_size() == 0)
        return 0;
    std::cerr << "Live ids FAIL: long " << trade.is_long << "/1 units " << trade.qty
              << "/2 entry " << trade.entry_id << "/E bar " << trade.entry_bar_index
              << "/1 price " << trade.entry_price << "/100 exit " << trade.exit_id
              << "/Close entry(s) order E bar " << trade.exit_bar_index << "/2 price " << trade.exit_price // Named entry close.
              << "/106 open " << trade.open_at_end << "/0 position "
              << script.live_position_size() << "/0\n";
    return 1;
}
} // namespace

int main() {
    const int pending = check(1, "close_all");
    const int shared = check<CloseAdmission>(1, "numbered key");
    const int held = check(2, "close");
    const int enough = check(3);
    return pending || shared || held || enough;
}
