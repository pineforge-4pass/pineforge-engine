// SPDX-License-Identifier: Apache-2.0
// A small table in memory loses only the key that goes. Whoever stood behind it in the same
// chain of slots is still found, whatever the slot of the lost key becomes.
#include <pineforge/order_machine.hpp>

#include <cstdint>
#include <iostream>
#include <map>
#include <optional>

int main() {
    using namespace pineforge::order_machine;
    constexpr Ticket keys = 23; // more than a few share a slot at every size of the table
    storage::Index<Ticket> table(storage::make_pool());
    std::map<Ticket, Ticket> plain;
    std::uint64_t dice = 1;
    for (Ticket step = 1; step <= 20'000; ++step) {
        dice = dice * 6364136223846793005ULL + 1442695040888963407ULL;
        const Ticket key = (dice >> 33) % keys;
        // Mostly few stand, at times nearly all of them.
        const bool comes = (dice >> 50) % 8 < (step / 500 % 4 == 3 ? 6U : 3U);
        if (comes) {
            table.set(key, step);
            plain[key] = step;
        } else if (table.erase(key) != (plain.erase(key) == 1)) {
            std::cerr << "FAIL: step " << step << ": the table and the map differ about key " << key << '\n';
            return 1;
        }
        if (table.size() != plain.size()) {
            std::cerr << "FAIL: step " << step << ": " << table.size() << " keys, not " << plain.size() << '\n';
            return 1;
        }
        for (Ticket other = 0; other < keys; ++other) {
            const auto found = table.find(other);
            const auto held = plain.find(other);
            if (found == (held == plain.end() ? std::nullopt : std::optional{held->second})) continue;
            std::cerr << "FAIL: step " << step << ": wrong answer for key " << other << '\n';
            return 1;
        }
    }
    return 0;
}
