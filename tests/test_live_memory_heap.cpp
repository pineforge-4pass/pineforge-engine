// SPDX-License-Identifier: Apache-2.0
// Finds a table that has a row for each waiting order, open lot or exit and does not count
// under the run's limit for them. With the smallest total the stores keep next to nothing in
// memory. So beside the counted tables the heap holds as much with 12,000 rows as with 3,000.
// The ids that the engine makes for closes are long. The run counts them with its names when a
// bar is over, and one that it leaves out counts here as well.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include "../src/source/order_link_run.hpp"
#include <orders/closes.hpp>
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/memory_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    static const auto& machine(const OrderLink& link) { return link.run_->machine; }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
using detail::LiveMemory;

constexpr int length = 6;
constexpr std::array<const char*, length + 1> stages{
    "before the first bar", "orders wait", "all orders are withdrawn", "lots open",
    "every lot gets an exit", "every lot is closed", "after that"};
using Sums = std::array<std::size_t, length + 1>;

// The id of a close, and what the letters of all its copies hold on the heap. No other block of
// this run has the size of one. A name of the order machine has a string of its own beside them.
const std::string long_id = pine::orders::close_id(0);
const std::size_t id_bytes = detail::string_bytes(long_id);
std::size_t ids = 0, strings = 0;

std::size_t long_ids() { return ids + std::min(strings, ids / id_bytes * sizeof(std::string)); }

// The most that the heap held beside all that counts, for each stage of the run.
Sums beside{};
int stage = 0;

// Called in each allocation: the heap's sum has the new block already, the run's has it not yet.
void look(std::size_t size) {
    if (const auto* run = LiveMemory::current())
        beside[stage] = std::max(beside[stage], global_allocation::live_bytes - size - run->held() - long_ids());
    if (size == id_bytes) ids += size;
    if (size == sizeof(std::string)) strings += size;
}

void released(std::size_t size) {
    if (size == id_bytes) ids -= size;
    if (size == sizeof(std::string)) strings -= size;
}

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

struct Book final : source::PineStrategyHost {
    const int rows;
    std::size_t left = 0; // in ids when the last calculation was over

    explicit Book(int count) : rows(count) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.close_entries_rule_any = true; // a close for each lot; with the oldest first they are one order
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(.25);
    }

    // The names have no more than 15 characters, so none of them has a block of its own. A fill
    // opens or closes one lot, because its event names every lot that it closes.
    void on_source_bar(const Bar&) override {
        // The bar before is over, so the run has counted the ids that its calculation left.
        constexpr auto string_block = sizeof(std::string);
        const auto counted = LiveMemory::current()->names() / order_machine::Name(long_id).heap_bytes()
                           * (id_bytes + string_block);
        beside[stage] += left - std::min(left, counted);
        const auto& machine = source::OrderLinkTest::machine(link_);
        const std::size_t waiting = machine.orders().size(), open = machine.lots().size(), all = rows;
        std::size_t exits = 0;
        for (const auto& lot : machine.lots()) exits += lot.exits.size();
        require(waiting == (stage == 1 ? all : 0) && open == (stage == 3 || stage == 4 ? all : 0)
                    && exits == (stage == 4 ? all : 0),
                "NOT COMPARED: before bar " + std::to_string(stage) + " there are " + std::to_string(waiting)
                    + " orders, " + std::to_string(open) + " lots, " + std::to_string(exits) + " exits");
        const int now = stage++;
        if (now == 1) strategy_cancel_all();
        for (int i = 0; i < rows; ++i) {
            const auto name = std::to_string(i);
            if (now == 0) strategy_order("W" + name, true, 1, 50);
            if (now == 2) strategy_order("L" + name, true, 10);
            if (now == 3) strategy_exit("X" + name, "L" + name, 200, 10);
            if (now == 4) strategy_close("L" + name);
        }
        left = long_ids();
        // Twice with the call of a close, and twice with the exit that it puts on its lot.
        require(now != 4 || left >= 4 * all * (id_bytes + string_block),
                "NOT COMPARED: the ids of the closes take " + std::to_string(left) + " bytes");
    }
};

Sums measure(int rows) {
    Book host(rows);
    pf_memory_plan_input_v1 input{};
    input.struct_size = sizeof input;
    input.version = 1;
    input.chart_bars = length;
    input.input_tf = input.script_tf = "1";
    pf_memory_plan_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    require(strategy_memory_plan_v1(&host, &input, &plan) == 0, "NOT COMPARED: no plan for the run");
    const pf_cache_policy_entry_v1 total{PF_CACHE_KIND_TOTAL_MEMORY, 0, plan.store_minimum_bytes};
    const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &total, {}};
    require(strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&host), &policy) == 0,
            "NOT COMPARED: the total is refused: " + host.last_error());
    std::vector<Bar> bars;
    for (int i = 0; i < length; ++i)
        bars.push_back({100, 101, 99, 100, 1, INT64_C(1704067200000) + i * INT64_C(60000)});

    beside = {};
    stage = 0;
    ids = strings = 0;
    global_allocation::live_bytes = 0;
    global_allocation::recording = true;
    host.run(bars.data(), length, "1", "1");
    global_allocation::recording = false;
    require(!host.last_run_status() && stage == length, "FAIL: the run ends early: " + host.last_error());
    return beside;
}
} // namespace

int main() try {
    constexpr int few = 3000, many = 12000;
    global_allocation::on_recorded = look;
    global_allocation::on_released = released;
    measure(10); // what a process makes only once
    const auto small = measure(few), large = measure(many);
    std::size_t most = 0;
    for (std::size_t i = 0; i < stages.size(); ++i) {
        const auto more = large[i] - std::min(large[i], small[i]);
        std::cout << stages[i] << ": beside the counted tables " << small[i] << " bytes with " << few << " rows, "
                  << large[i] << " with " << many << ", " << more / (many - few) << " for each\n";
        most = std::max(most, more);
    }
    require(most < 64 * 1024, "FAIL: a table with a row for each of them does not count under the limit");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
