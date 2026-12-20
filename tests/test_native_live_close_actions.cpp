#include <pineforge/source/pine_strategy_host.hpp>

#include "json.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

extern "C" int equivalence_export_actions(void* state, const char* path);

namespace {
class SplitClose final : public pineforge::source::PineStrategyHost {
public:
    SplitClose() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 100000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const pineforge::Bar&) override {
        constexpr double missing = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("B", true, missing, missing, 5);
        if (pine_bar_index() == 1) {
            // Both fills close the same lot at the same price on the same bar.
            strategy_close("B", "", 2, missing, false, 1);
            strategy_close("B", "", 3, missing, false, 2);
        }
    }
};
}

int main() {
    SplitClose host;
    const pineforge::Bar bars[] = {
        {100, 101, 99, 100, 1000, 60'000},
        {100, 101, 99, 100, 1000, 120'000},
        {100, 101, 99, 100, 1000, 180'000},
    };
    host.run(bars, 3, "1", "1", false);
    if (!host.last_error().empty() || host.closed_trade_count() != 2) {
        std::cerr << "NOT COMPARED error '" << host.last_error() << "'/'', closed trades "
                  << host.closed_trade_count() << "/2\n";
        return 1;
    }

    const char* path = "test_native_live_close_actions.jsonl";
    const int result = equivalence_export_actions(static_cast<pineforge::BacktestEngine*>(&host), path);
    if (result != 0) {
        std::cerr << "FAIL close action export: result " << result << "/0\n";
        return 1;
    }
    std::ifstream input(path);
    std::vector<pineforge::live::Json> orders;
    std::string line;
    while (std::getline(input, line))
        orders.push_back(pineforge::live::parse_json(line).at("order"));
    if (!input.eof() || orders.size() != 3) {
        std::cerr << "NOT COMPARED end of file " << input.eof() << "/1, actions "
                  << orders.size() << "/3\n";
        return 1;
    }
    // Both trades name the same target (include/pineforge/pineforge.h:1580,1585).
    constexpr auto target = "Close entry(s) order B";
    // Each action names the order that filled (docs/order-machine.md:90).
    constexpr const char* order_ids[] = {
        "Close entry(s) order strategy.close_0", "Close entry(s) order strategy.close_1"};
    for (std::size_t i = 0; i < 2; ++i) {
        const auto trade = host.closed_trade(i);
        const auto& order = orders[i + 1];
        if (trade.exit_id != target || trade.exit_comment != target || order.at("leg").text() != "exit"
            || order.at("id").text() != order_ids[i] || order.at("contracts").real() != trade.qty
            || order.at("entry_incarnation").integer<std::uint64_t>() != trade.entry_incarnation) {
            std::cerr << "FAIL " << order.dump() << " expected order '" << order_ids[i]
                      << "', contracts " << trade.qty << ", lot " << trade.entry_incarnation
                      << ", trade id '" << trade.exit_id << "', comment '" << trade.exit_comment
                      << "', expected both '" << target << "'\n";
            return 1;
        }
    }
}
