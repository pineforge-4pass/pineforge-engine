// SPDX-License-Identifier: Apache-2.0
#include <pineforge/order_machine.hpp>

#include <cstdint>
#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    const auto pool = storage::make_pool(64);
    storage::Index<Ticket> openings(pool);
    constexpr Ticket max_live = 4;
    for (Ticket key = 1; key < max_live; ++key) openings.set(key, key + 1);

    // Three keys survive each cycle. Consecutive tickets visit distinct
    // buckets before wrapping, so deleted slots force repeated rebuilds.
    std::uint64_t first = 0;
    for (Ticket cycle = 1; cycle <= 2000; ++cycle) {
        const Ticket newest = cycle + max_live - 1;
        if (!openings.insert(newest, newest + 1) || !openings.erase(cycle)
            || openings.count(cycle) || openings.size() != max_live - 1) {
            std::cerr << "FAIL: could not replace key " << cycle << " with " << newest << '\n';
            return 1;
        }
        for (Ticket key = cycle + 1; key <= newest; ++key) {
            if (openings.find(key) != key + 1) {
                std::cerr << "FAIL: wrong value for key " << key << " after cycle " << cycle << '\n';
                return 1;
            }
        }
        // A zero-byte allocation returns the end without advancing it.
        if (cycle == 1000) first = pool->allocate(0);
    }
    const auto last = pool->allocate(0);
    if (!pool->usage().spilled || !first || !last) {
        std::cerr << "NOT COMPARED: spilled=" << pool->usage().spilled << "/1 N=1000 bytes="
                  << first << "/>0 N=2000 bytes=" << last << "/>0\n";
        return 1;
    }
    if (first != last) {
        std::cerr << "FAIL: spilled index bytes at 1000/2000: " << first << '/' << last << '\n';
        return 1;
    }
    return 0;
}
