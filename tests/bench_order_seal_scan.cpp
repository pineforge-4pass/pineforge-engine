// The seal boundary needs two numbers from each visited trade and no text.
#include "../src/native_execution_consumer.hpp"
#include "global_allocation_replacement.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    static void finalize(NativeExecutionConsumer& consumer, std::size_t end) {
        consumer.closed_rows_final_ = end;
    }
};
} // namespace engine_script_run_v23
} // namespace pineforge

int main() {
    constexpr int bars = 65536;
    auto consumer = std::make_unique<pineforge::NativeExecutionConsumer>();
    pineforge::TradeLedger rows(8);
    pineforge::Trade trade{};
    trade.entry_id.assign(64, 'b');
    for (const auto time : {10, 20, 30, 40, 50, 50}) {
        trade.entry_incarnation = rows.size() + 1;
        trade.exit_time = time;
        rows.push_back(trade);
    }
    // Warm the direct slots before counting their probes.
    for (std::size_t i = 0; i < rows.size(); ++i) (void)rows.at(i);
    if (rows.cache_size() != rows.size()) {
        std::cerr << "NOT COMPARED cached=" << rows.cache_size() << " expected=" << rows.size() << '\n';
        return 1;
    }
    pineforge::NativeExecutionConsumerProbe::finalize(*consumer, rows.size());
    const auto boundary = [&](std::int64_t open, std::optional<std::uint64_t> mutable_entry) {
        return consumer->closed_rows_sealable(rows, rows.size(), rows.size(), open, mutable_entry);
    };
    const auto by_time = boundary(30, {});
    const auto by_entry = boundary(60, 2);
    const auto by_tail = boundary(60, {});
    if (by_time != 2 || by_entry != 1 || by_tail != 3) {
        std::cerr << "NOT COMPARED seal boundaries=" << by_time << ',' << by_entry << ',' << by_tail
                  << " expected=2,1,3\n";
        return 1;
    }
    const auto before = rows.read_cache_stats();
    const auto start = std::chrono::steady_clock::now();
    const auto initial = global_allocation::allocations;
    int correct = 0;
    for (int i = 0; i < bars; ++i) correct += boundary(60, {}) == 3;
    const auto allocations = global_allocation::allocations - initial;
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto after = rows.read_cache_stats();
    const auto probes = after.lookup_probe_count - before.lookup_probe_count;
    const auto hits = after.hot_hit_count - before.hot_hit_count;
    const auto misses = after.cold_miss_count - before.cold_miss_count;
    // Last row, two comparisons, three prefix reads. A descriptor probe
    // does not count as an owning read's hit or miss.
    if (correct != bars || probes != 6 * bars || hits || misses) {
        std::cerr << "NOT COMPARED seal scans=" << correct << " expected=" << bars
                  << " probes=" << probes << " expected=" << 6 * bars
                  << " hits=" << hits << " expected=0 misses=" << misses << " expected=0\n";
        return 1;
    }
    std::cout << "ORDER_SEAL scans=" << bars << " probes=" << probes
              << " allocations_per_scan=" << double(allocations) / bars << " expected=0 ns_per_scan="
              << std::chrono::duration<double, std::nano>(elapsed).count() / bars
              << (allocations ? " FAIL\n" : " PASS\n");
    return allocations ? 1 : 0;
}
