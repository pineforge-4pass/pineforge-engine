// SPDX-License-Identifier: Apache-2.0
//
// A list whose first rows can leave alone holds the same rows as a vector that everything
// is done to as well, and never more memory.
#include <pineforge/detail/row_list.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {
using List = pineforge::detail::RowList<std::string>;
using Rows = std::vector<std::string>;

bool same(const List& list, const Rows& rows) {
    if (list.size() != rows.size() || list.empty() != rows.empty() || list.capacity() > rows.capacity()) return false;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (list[i] != rows[i] || list.at(i) != rows[i] || list.data()[i] != rows[i]) return false;
    return std::equal(list.begin(), list.end(), rows.begin(), rows.end())
        && std::equal(list.rbegin(), list.rend(), rows.rbegin(), rows.rend())
        && (rows.empty() || (list.front() == rows.front() && list.back() == rows.back()))
        && static_cast<Rows>(list) == rows;
}

bool play(unsigned seed, std::size_t most) {
    std::mt19937 random(seed);
    const auto under = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
    List list;
    Rows rows;
    for (int step = 0; step < 4000; ++step) {
        const auto what = under(100);
        if (what < 50) {
            // The text is long enough to have memory of its own.
            auto row = std::to_string(step) + " is the number of this row, which is new";
            if (what < 10 && !rows.empty()) { // it comes from the list itself
                const auto from = under(rows.size());
                list.push_back(list[from]);
                rows.push_back(rows[from]);
            } else {
                list.emplace_back(row);
                rows.push_back(std::move(row));
            }
        } else if (what < 97) {
            // Mostly the first rows leave, else some from anywhere.
            const auto at = what < 85 || rows.empty() ? 0 : under(rows.size());
            const auto count = std::min(under(4), rows.size() - at);
            const auto next = list.erase(list.begin() + static_cast<std::ptrdiff_t>(at),
                                         list.begin() + static_cast<std::ptrdiff_t>(at + count));
            rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(at),
                       rows.begin() + static_cast<std::ptrdiff_t>(at + count));
            if (next != list.begin() + static_cast<std::ptrdiff_t>(at)) return false;
        } else if (what < 98) {
            const auto count = under(rows.size() + 3);
            if (count % 2 && !rows.empty()) {
                const auto at = static_cast<std::ptrdiff_t>(under(rows.size()));
                list.erase(list.begin() + at);
                rows.erase(rows.begin() + at);
            } else if (count % 4) {
                list.reserve(count);
                rows.reserve(count);
                if (list.vector() != rows) return false;
            } else {
                list.resize(count);
                rows.resize(count);
            }
        } else if (what < 99) {
            list = List(list);
            rows = Rows(rows);
        } else {
            List other(std::move(list));
            if (!list.empty()) return false;
            list = std::move(other);
        }
        if (rows.size() > most) {
            list.clear();
            rows.clear();
        }
        if (!same(list, rows)) return false;
    }
    return true;
}
} // namespace

int main() {
    for (const std::size_t most : {3, 20, 300})
        for (unsigned seed = 1; seed <= 20; ++seed)
            if (!play(seed, most)) {
                std::fprintf(stderr, "FAIL game %u, at most %zu rows: other rows than the vector\n", seed, most);
                return 1;
            }
    std::puts("PASS the same rows as the vector in every game");
    return 0;
}
