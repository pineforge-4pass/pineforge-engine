// SPDX-License-Identifier: Apache-2.0
// The store numbers of the memory plan are the setting's own: the smallest
// total that it accepts, and the total or the sum of the sizes in force.
#include <pineforge/memory_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

struct Host final : source::PineStrategyHost {
    void on_source_bar(const Bar&) override {}
    int set(std::vector<pf_cache_policy_entry_v1> entries) {
        const pf_cache_policy_v1 policy{sizeof policy, 1, entries.size(), entries.data(), {}};
        return strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(this), &policy);
    }
    pf_memory_plan_v1 plan() {
        pf_memory_plan_input_v1 input{};
        input.struct_size = sizeof input;
        input.version = 1;
        pf_memory_plan_v1 result{};
        result.struct_size = sizeof result;
        result.version = 1;
        require(strategy_memory_plan_v1(static_cast<BacktestEngine*>(this), &input, &result) == 0,
                "NOT COMPARED plan refused");
        return result;
    }
};

pf_cache_policy_entry_v1 total(std::uint64_t bytes) { return {PF_CACHE_KIND_TOTAL_MEMORY, 0, bytes}; }
pf_cache_policy_entry_v1 receipts(std::uint64_t bytes) {
    return {PF_CACHE_KIND_RECEIPT_TAIL_PAGES, 0, bytes};
}
} // namespace

int main() try {
    Host host;
    const auto smallest = host.plan().store_minimum_bytes;
    require(smallest && host.set({total(smallest - 1)}) == -1, "a smaller total is accepted");
    require(host.set({total(smallest)}) == 0, "the smallest total is refused");
    require(host.plan().store_bytes == smallest && host.plan().store_minimum_bytes == smallest,
            "the total in force is not the plan's");

    // A named size is not shared out: the other stores still need theirs.
    require(host.set({total(2 * smallest), receipts(8192)}) == 0, "NOT COMPARED named size refused");
    require(host.plan().store_bytes == 2 * smallest
            && host.plan().store_minimum_bytes == smallest + 8192, "a named size is not counted");

    // "A kind whose cache a later release deletes remains accepted as a documented
    // retired no-op" (pineforge.h). So it takes nothing from the total.
    for (const std::uint32_t kind : {PF_CACHE_KIND_TRADE_PAGES, PF_CACHE_KIND_DEPENDENCY_PAGES,
                                     PF_CACHE_KIND_EXIT_PAGES, PF_CACHE_KIND_BOOK_PAGES,
                                     PF_CACHE_KIND_RETAINED_SEQUENCE_PAGES,
                                     PF_CACHE_KIND_COHORT_ID_PAGES, PF_CACHE_KIND_EXIT_RANK_PAGES,
                                     PF_CACHE_KIND_ERASED_MINIMA_PAGES, PF_CACHE_KIND_CONSUMED_CYCLE_PAGES,
                                     PF_CACHE_KIND_POSITION_TAIL_PAGES, PF_CACHE_KIND_PROJECTION_EXIT_PAGES}) {
        require(host.set({total(smallest), {kind, 0, 8192}}) == 0, "a retired kind takes from the total");
        require(host.plan().store_minimum_bytes == smallest, "a retired kind is counted");
    }

    // Without a total the plan names the sum of the sizes in force.
    require(host.set({receipts(8192)}) == 0, "NOT COMPARED size refused");
    const auto sum = host.plan().store_bytes;
    require(host.set({receipts(16384)}) == 0, "NOT COMPARED size refused");
    require(host.plan().store_bytes == sum + 8192, "the sum misses a store");
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
