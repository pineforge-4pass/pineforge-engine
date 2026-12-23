// SPDX-License-Identifier: Apache-2.0
#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "json.hpp"

#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

extern "C" int equivalence_export_actions(void* state, const char* path);

namespace {
using namespace pineforge;

using Host = source::PineStrategyHost;
using Submit = void (*)(Host&);
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
// Trade names and default comments: include/pineforge/pineforge.h:1578-1586.
constexpr auto position = "Close position order";
constexpr auto target = "Close entry(s) order B";
constexpr Bar bars[] = {
    {100, 100, 100, 100, 1, 60'000},
    {100, 100, 100, 100, 1, 120'000},
    {100, 105, 99, 104, 1, 180'000},
    {110, 110, 110, 110, 1, 240'000},
};

struct CloseOrders final : Host {
    CloseOrders(Submit submit, const char* cancel) : submit(submit), cancel(cancel) {
        configure_pine_strategy({});
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("B", true, missing, missing, 2);
        if (pine_bar_index() == 2) {
            submit(*this);
            if (cancel) strategy_cancel(cancel);
        }
    }

    Submit submit;
    const char* cancel;
};

struct Exit {
    const char* order_id;
    const char* exit_id;
    const char* comment;
    int units;
    int bar;
};

bool check(Submit submit, const char* cancel_id, std::initializer_list<Exit> expected) {
    CloseOrders host(submit, cancel_id);
    const char* cancel = cancel_id ? cancel_id : "none";
    if (!host.stream_begin(bars, 2, "1", "1") || host.live_position_size() != 2) {
        std::cerr << "NOT COMPARED cancel '" << cancel << "': initial position "
                  << host.live_position_size() << "/2, error '" << host.last_error() << "'/''\n";
        return false;
    }
    int immediate = 0, left = 2;
    for (const auto& exit : expected) {
        immediate += exit.bar == 2;
        left -= exit.units;
    }
    if (!host.stream_push_bar(bars[2]) || host.stream_order_actions_len() != immediate) {
        std::cerr << "NOT COMPARED cancel '" << cancel << "': same-bar exits "
                  << host.stream_order_actions_len() << '/' << immediate
                  << ", error '" << host.last_error() << "'/''\n";
        return false;
    }
    const int exits = static_cast<int>(expected.size());
    if (!host.stream_push_bar(bars[3]) || !host.stream_end() || !host.last_error().empty()
        || host.live_position_size() != left || host.stream_order_actions_len() != exits
        || host.closed_trade_count() != expected.size()) {
        std::cerr << "NOT COMPARED cancel '" << cancel << "': error '" << host.last_error()
                  << "'/'', position " << host.live_position_size() << '/' << left
                  << ", stream exits " << host.stream_order_actions_len() << '/' << exits
                  << ", trades " << host.closed_trade_count() << '/' << exits << '\n';
        return false;
    }
    const char* path = "test_empty_close_actions.jsonl";
    const int result = equivalence_export_actions(static_cast<BacktestEngine*>(&host), path);
    if (result != 0) {
        std::cerr << "NOT COMPARED cancel '" << cancel << "': export " << result << "/0\n";
        return false;
    }
    std::ifstream input(path);
    std::vector<live::Json> orders;
    std::string line;
    while (std::getline(input, line))
        orders.push_back(live::parse_json(line).at("order"));
    if (!input.eof() || orders.size() != static_cast<std::size_t>(1 + exits)) {
        std::cerr << "NOT COMPARED cancel '" << cancel << "': end of file " << input.eof()
                  << "/1, batch actions " << orders.size() << '/' << 1 + exits << '\n';
        return false;
    }
    if (orders.front().at("leg").text() != "entry" || orders.front().at("id").text() != "B") {
        std::cerr << "FAIL expected entry B, got " << orders.front().dump() << '\n';
        return false;
    }
    int i = 0;
    for (const auto& want : expected) {
        const auto& stream = host.stream_order_action_at(i);
        const auto& batch = orders[i + 1];
        const auto trade = host.closed_trade(i);
        const auto& report = host.materialize_report_trade(i);
        const double price = want.bar == 2 ? 104 : 110;
        // Both actions name the order, even for an empty target (docs/order-machine.md:90-91).
        if (stream.is_entry || stream.order_id != want.order_id || stream.bar_index != want.bar
            || stream.price != price || stream.quantity != want.units
            || stream.comment != want.comment || batch.at("leg").text() != "exit"
            || batch.at("id").text() != want.order_id || batch.at("price").real() != price
            || batch.at("contracts").real() != want.units || trade.exit_id != want.exit_id
            || trade.exit_comment != want.comment || trade.exit_bar_index != want.bar
            || report.exit_id != want.exit_id || report.exit_comment != want.comment) {
            std::cerr << "FAIL cancel '" << cancel << "': expected order '" << want.order_id
                      << "', stream '" << stream.order_id << "', batch " << batch.dump()
                      << ", bar " << stream.bar_index << '/' << want.bar << ", price "
                      << stream.price << '/' << price << ", trade '" << trade.exit_id
                      << "', report '" << report.exit_id << "', expected '" << want.exit_id
                      << "', comments: stream '" << stream.comment << "', trade '" << trade.exit_comment
                      << "', report '" << report.exit_comment << "', expected '" << want.comment << "'\n";
            return false;
        }
        ++i;
    }
    return true;
}

// Pause on the last bar before trading starts, while the call is still pending.
bool before_start(Submit submit, std::uint64_t& digest) {
    CloseOrders host(submit, nullptr);
    // docs/order-machine.md, rule 25 (recorded on TradingView): put the three warmup bars before UTC midnight.
    auto input = std::vector<Bar>(bars, bars + 4);
    for (auto& bar : input) bar.timestamp += 86'400'000 - bars[3].timestamp;
    const pf_selected_window_config_v1 window{sizeof(window), 1, input[3].timestamp, input[3].timestamp + 60'000};
    const int result = strategy_set_selected_window_v1(static_cast<BacktestEngine*>(&host), &window);
    if (result != 0 || !host.stream_begin(input.data(), 3, "1", "1") || host.live_position_size() != 0) {
        std::cerr << "NOT COMPARED before start: selection " << result << "/0, position "
                  << host.live_position_size() << "/0, error '" << host.last_error() << "'/''\n";
        return false;
    }
    digest = host.stream_state_hash();
    if (!host.stream_push_bar(input[3]) || !host.stream_end() || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED selected stream: error '" << host.last_error() << "'/''\n";
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Written closes are counted from zero; a position close keeps its own id (docs/order-machine.md:90-91).
    const auto empty = [](Host& h) { h.strategy_close("", "", missing, missing, false, 3); };
    const Exit third{"Close entry(s) order strategy.close_2", position, position, 2, 3};
    bool ok = check(empty, third.order_id, {});
    ok &= check(empty, position, {third});
    ok &= check(empty, "strategy.close_2", {third});
    ok &= check(empty, target, {third});

    const auto split = [](Host& h) {
        h.strategy_close("B", "first", 1, missing, false, 1);
        h.strategy_close("B", "second", 1, missing, false, 2);
    };
    const Exit first{"Close entry(s) order strategy.close_0", target, "first", 1, 3};
    const Exit second{"Close entry(s) order strategy.close_1", target, "second", 1, 3};
    ok &= check(split, nullptr, {first, second});
    ok &= check(split, first.order_id, {second});
    ok &= check(split, second.order_id, {first});

    const auto waiting = [](Host& h) { h.strategy_close_all("flat", false); };
    const Exit next{position, position, "flat", 2, 3};
    ok &= check(waiting, nullptr, {next});
    ok &= check(waiting, position, {});
    const auto by_default = [](Host& h) { h.strategy_close_all("flat"); };
    ok &= check(by_default, nullptr, {next});
    ok &= check([](Host& h) { h.strategy_close_all("now", true); }, nullptr,
                {{position, position, "now", 2, 2}});

    std::uint64_t deferred, implicit, renamed, immediate;
    if (!before_start(waiting, deferred) || !before_start(by_default, implicit)
        || !before_start([](Host& h) { h.strategy_close_all("other", false); }, renamed)
        || !before_start([](Host& h) { h.strategy_close_all("flat", true); }, immediate))
        return 1;
    if (deferred != implicit || deferred == renamed || deferred == immediate) {
        std::cerr << "FAIL before-start hashes: false/default " << deferred << '/' << implicit
                  << ", expected different comment " << renamed << " and timing " << immediate << '\n';
        return 1;
    }
    return ok ? 0 : 1;
}
