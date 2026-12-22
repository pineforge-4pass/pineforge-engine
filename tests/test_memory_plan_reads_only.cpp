// SPDX-License-Identifier: Apache-2.0
// Asking for the memory plan changes no hash and no field of the report. A
// malformed question, or one asked once the run has begun, answers -1.
#include <pineforge/memory_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr int kBars = 64;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

struct Question {
    pf_memory_plan_input_v1 input{};
    pf_memory_plan_v1 plan{};
    Question() {
        input.struct_size = sizeof input;
        plan.struct_size = sizeof plan;
        input.version = plan.version = 1;
        input.chart_bars = kBars;
        input.input_tf = input.script_tf = "1";
    }
    int ask(BacktestEngine& host) { return strategy_memory_plan_v1(&host, &input, &plan); }
};

struct Trader final : source::PineStrategyHost {
    int bar = 0, during = 0;
    Trader() {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_broker_state_hash_recording(true);
        set_trace_enabled(true);
    }
    void on_source_bar(const Bar& row) override {
        constexpr auto none = std::numeric_limits<double>::quiet_NaN();
        during = Question().ask(*this);
        trace("close", row.close);
        const bool buy = bar++ % 2 == 0;
        strategy_entry(buy ? "buy" : "sell", buy, none, none, 1);
    }
};

struct Report {
    ReportC value{};
    explicit Report(Trader& host) {
        std::vector<Bar> bars;
        for (int i = 0; i < kBars; ++i) {
            const double price = 100 + i % 7;
            bars.push_back({price, price + 1, price - 1, price, 1, 1704067200000LL + i * 60000LL});
        }
        host.run(bars.data(), kBars, "1", "1");
        require(!host.last_run_status(), "NOT COMPARED run failed: " + host.last_error());
        host.fill_report(&value);
    }
    ~Report() { BacktestEngine::free_report(&value); }
};

void compare(const ReportC& a, const ReportC& b) {
    require(a.trades_len > 1 && a.equity_curve_len > 1 && a.trace_len > 1
            && a.broker_state_hash_len == kBars, "NOT COMPARED empty report");
#define SAME(field) require(std::memcmp(&a.field, &b.field, sizeof a.field) == 0, #field " changed")
    SAME(trades_len); SAME(equity_curve_len); SAME(trace_len); SAME(broker_state_hash_len);
    SAME(total_trades); SAME(net_profit); SAME(metrics);
    SAME(input_bars_processed); SAME(script_bars_processed);
    for (int i = 0; i < kBars; ++i) SAME(broker_state_hash[i]);
    for (std::int64_t i = 0; i < a.equity_curve_len; ++i) SAME(equity_curve[i]);
    for (int i = 0; i < a.trace_len; ++i) SAME(trace[i]);
    // A trade row has alignment padding, so compare its fields.
    for (int i = 0; i < a.trades_len; ++i) {
        SAME(trades[i].entry_time); SAME(trades[i].exit_time);
        SAME(trades[i].entry_price); SAME(trades[i].exit_price);
        SAME(trades[i].pnl); SAME(trades[i].pnl_pct); SAME(trades[i].is_long);
        SAME(trades[i].max_runup); SAME(trades[i].max_drawdown);
        SAME(trades[i].qty); SAME(trades[i].commission);
        SAME(trades[i].entry_bar_index); SAME(trades[i].exit_bar_index);
        SAME(trades[i].open_at_end); SAME(trades[i].entry_commission);
    }
#undef SAME
}

template<class Change>
void refused(BacktestEngine& host, const char* what, Change change) {
    Question question;
    change(question);
    const auto before = question.plan;
    require(question.ask(host) == -1, std::string(what) + " accepted");
    require(std::memcmp(&before, &question.plan, sizeof before) == 0,
            std::string(what) + " wrote the plan");
}
} // namespace

int main() try {
    Trader alone, asked;
    refused(asked, "input size", [](Question& q) { --q.input.struct_size; });
    refused(asked, "input version", [](Question& q) { ++q.input.version; });
    refused(asked, "plan size", [](Question& q) { --q.plan.struct_size; });
    refused(asked, "plan version", [](Question& q) { ++q.plan.version; });
    refused(asked, "reserved word", [](Question& q) { q.input.reserved[3] = 1; });
    refused(asked, "negative rows", [](Question& q) { q.input.chart_bars = -1; });
    Question question;
    require(strategy_memory_plan_v1(nullptr, &question.input, &question.plan) == -1
            && strategy_memory_plan_v1(static_cast<BacktestEngine*>(&asked), nullptr, &question.plan) == -1
            && strategy_memory_plan_v1(static_cast<BacktestEngine*>(&asked), &question.input, nullptr) == -1,
            "null argument accepted");
    require(question.ask(asked) == 0, "plan refused before the run");

    const Report left(alone), right(asked);
    compare(left.value, right.value);
    require(asked.during == -1, "plan accepted during the run");
    require(question.ask(asked) == -1, "plan accepted after the run");
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
