// SPDX-License-Identifier: Apache-2.0
// A request with lookahead whose periods end inside the chart's bars, such as "1M" on a chart of weeks, is made of the
// rows of a finer feed (docs/pages/mtf.md). Where a chart bar has none of these rows, the run keeps a list of all of
// them together with such chart bars. It is as long as the feed. In a run with a total for its memory it lies under
// the run's limit like every other table: what finds no room there lies in the run's work file, and the request shows
// the same as without a total.
#include "../src/source/pine_host_reads.hpp"

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/memory_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using detail::LiveMemory;

constexpr int weeks = 60, minutes_in_week = 7 * 24 * 60;
constexpr std::int64_t minute = 60'000, start = 1704067200000;  // a Monday, midnight in UTC

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

struct Script final : source::PineStrategyHost {
    std::vector<double> shown;                                // by chart bar
    std::size_t listed = 0, held = 0, mapped = 0, limit = 0;  // in bytes, the most on any bar

    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1M", input_tf_, true);
    }
    void evaluate_security(int, const Bar& bar, bool) override { now_ = bar.close; }
    void on_source_bar(const Bar&) override {
        shown.push_back(now_);
        const auto* const memory = LiveMemory::current();
        require(memory != nullptr, "NOT COMPARED: the script runs outside the run's memory");
        limit = memory->limit();
        held = std::max(held, memory->held());
        mapped = std::max(mapped, memory->mapped());
        const auto* const run = source::detail::timeframe_change_state(*this);
        if (run && run->rows_ahead) listed = std::max(listed, run->rows_ahead->size() * sizeof(Bar));
    }

    double now_ = 0;
};

// The smallest total for the stores that the plan names for this run.
pf_memory_plan_v1 plan_of(BacktestEngine& host) {
    pf_memory_plan_input_v1 input{};
    input.struct_size = sizeof input;
    input.version = 1;
    input.chart_bars = weeks;
    input.input_tf = input.script_tf = "1W";
    pf_memory_plan_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    require(strategy_memory_plan_v1(&host, &input, &plan) == 0, "NOT COMPARED: no plan for the run");
    return plan;
}

void play(Script& script, bool with_total) {
    std::vector<Bar> chart, rows;
    for (int week = 0; week < weeks; ++week) {
        const auto open = start + week * minutes_in_week * minute;
        const double price = 100 + week;
        chart.push_back({price, price + 2, price - 2, price + 1, 60, open});
        if (week == 0) continue;  // the feed begins with the second week
        for (int at = 0; at < minutes_in_week; ++at) {
            const double step = price + static_cast<double>(at) / minutes_in_week;
            rows.push_back({step, step + 1, step - 1, step, 1, open + at * minute});
        }
    }
    require(script.set_aux_security_feed(rows.data(), static_cast<int>(rows.size()), "1"),
            "NOT COMPARED: the feed is refused: " + script.last_error());
    if (with_total) {
        const auto plan = plan_of(script);
        const pf_cache_policy_entry_v1 total{PF_CACHE_KIND_TOTAL_MEMORY, 0, plan.store_minimum_bytes};
        const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &total, {}};
        require(strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&script), &policy) == 0,
                "NOT COMPARED: the total is refused: " + script.last_error());
        std::cout << "the plan: at least " << plan.store_minimum_bytes << " bytes for the stores\n";
    }
    script.run(chart.data(), weeks, "1W", "1W");
    require(!script.last_run_status() && script.shown.size() == static_cast<std::size_t>(weeks),
            "FAIL: the run ends early: " + script.last_error());
}
}  // namespace

int main() try {
    Script free, limited;
    play(free, false);
    play(limited, true);
    std::cout << "list " << limited.listed << " bytes, limit " << limited.limit << ", held " << limited.held
              << ", in the file " << limited.mapped << '\n';
    require(limited.listed >= std::size_t{weeks - 1} * minutes_in_week * sizeof(Bar),
            "NOT COMPARED: the list lacks rows of the feed");
    require(limited.listed > limited.limit, "NOT COMPARED: the list finds room under the limit");
    require(limited.held + limited.mapped >= limited.listed,
            "FAIL: a list of " + std::to_string(limited.listed) + " bytes lies beside the run's memory, which knows of "
                + std::to_string(limited.held + limited.mapped));
    require(limited.held <= limited.limit, "FAIL: the run holds more than its limit");
    require(limited.shown == free.shown, "FAIL: other values under the smallest total");
    require(free.shown.back() > 100, "NOT COMPARED: the request shows nothing");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
