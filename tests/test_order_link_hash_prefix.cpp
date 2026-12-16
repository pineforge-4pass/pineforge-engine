// SPDX-License-Identifier: Apache-2.0
#include "../src/source/order_link_hash_prefix.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {
using pineforge::BrokerStateHashSink;
using pineforge::detail::HashPrefix;

struct Note {
    std::int64_t kind;
    std::string id, comment;
};

std::string bytes(std::mt19937_64& random, std::size_t index) {
    if (index == 0) return {};
    if (index == 1) return std::string("a\0\xffz", 4);
    std::string value(random() % 13, '\0');
    for (auto& byte : value) byte = static_cast<char>(random() & 0xff);
    return value;
}

template<class Row, class Make, class Write>
bool check(const char* name, std::mt19937_64& random, Make make, Write write) {
    // Include both the engine's initial value and the standard FNV-1a offset.
    std::vector<std::uint64_t> seeds{
        0, 255, 256, 257, UINT64_MAX, BrokerStateHashSink{}.h, 14695981039346656037ULL};
    for (int i = 0; i < 8; ++i) seeds.push_back(random());

    constexpr std::size_t limit = 5000;
    std::set<std::size_t> lengths{0, 1, 255, 256, 257, 511, 512, 513, limit};
    const auto target = lengths.size() + 8;
    while (lengths.size() < target) lengths.insert(random() % (limit + 1));

    HashPrefix prefix;
    std::vector<Row> rows;
    const auto compare = [&](std::uint64_t seed) {
        BrokerStateHashSink full;
        full.h = seed;
        auto cached = full;
        prefix.apply(cached, rows, write);
        full.u(rows.size());
        for (const auto& row : rows) write(full, row);
        if (cached.h == full.h) return true;
        std::cerr << name << " length=" << rows.size() << " seed=" << seed
                  << " cached=" << cached.h << " full=" << full.h << '\n';
        return false;
    };

    // Rewalk after every append. At the selected lengths also reread the
    // same prefix with different seeds, without appending between reads.
    for (std::size_t n = 0; n <= limit; ++n) {
        if (n) rows.push_back(make(n - 1));
        if (lengths.count(n)) {
            for (auto seed : seeds)
                if (!compare(seed)) return false;
        } else if (!compare(random())) {
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    std::mt19937_64 random(0x51a7e);
    if (!check<Note>("note", random, [&](std::size_t i) {
            return Note{static_cast<std::int64_t>(random() % 7), bytes(random, i), bytes(random, i)};
        }, [](BrokerStateHashSink& sink, const Note& note) {
            sink.i(note.kind); sink.s(note.id); sink.s(note.comment);
        })) return 1;
    if (!check<std::string>("text", random, [&](std::size_t i) {
            return bytes(random, i);
        }, [](BrokerStateHashSink& sink, const std::string& text) {
            sink.s(text);
        })) return 1;
    return 0;
}
