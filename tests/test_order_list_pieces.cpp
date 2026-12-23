// SPDX-License-Identifier: Apache-2.0
// A list of the order tables takes less than twice what it holds in its file. Its rows
// stay what they were when it grows, is copied, sorted and filled again.
#include <pineforge/order_machine.hpp>

#include <cstdint>
#include <iostream>

namespace {

namespace storage = pineforge::order_machine::storage;

struct Row {
    std::uint64_t key, order;
};
using List = storage::Rows<Row>;

int failures = 0;

void check(bool right, const char* what, std::uint64_t rows) {
    if (right) return;
    std::cerr << "FAIL: " << what << ", " << rows << " rows\n";
    ++failures;
}

Row row(std::uint64_t i) { return {i % 3, i}; }

bool holds(const List& list, std::uint64_t rows) {
    if (list.size() != rows) return false;
    for (std::uint64_t i = 0; i < rows; ++i)
        if (list[i].key != i % 3 || list[i].order != i) return false;
    return true;
}

} // namespace

int main() {
    for (const std::uint64_t rows : {1, 2, 3, 5, 1024, 1025}) {
        // Three rows have room in memory. An allocation of no bytes tells where the next one starts.
        const auto pool = storage::make_pool(64);
        List list(pool);
        for (std::uint64_t i = 0; i < rows; ++i) list.push_back(row(i));
        const auto grown = pool->allocate(0);
        check(grown < 2 * rows * sizeof(Row), "a list left old places behind", rows);
        check(holds(list, rows), "a row changed while its list grew", rows);

        List other(list);
        check(pool->allocate(0) - grown == rows * sizeof(Row), "a copy took more than its rows", rows);
        other.push_back(row(rows));
        check(holds(other, rows + 1), "a row changed while a copy grew", rows);

        // The largest key first, and rows of one key as they came.
        other.stable_sort([](const Row& a, const Row& b) { return a.key > b.key; });
        bool sorted = other.size() == rows + 1;
        for (std::uint64_t i = 0; i < other.size(); ++i) {
            const auto now = other[i];
            sorted = sorted && now.order <= rows && now.key == now.order % 3;
            if (!i) continue;
            const auto before = other[i - 1];
            sorted = sorted && (before.key > now.key || (before.key == now.key && before.order < now.order));
        }
        check(sorted, "a sorted list lost a row or its order", rows);
        check(holds(list, rows), "a row changed in the list that was copied", rows);

        // A popped row can be read again. A full list gives an empty one.
        list.pop_back();
        check(list.recycled_slot().order == rows - 1, "a popped row was lost", rows);
        for (auto i = rows - 1; i < list.capacity(); ++i) list.push_back(row(i));
        const auto full = list.size();
        const auto empty = list.recycled_slot();
        check(!empty.key && !empty.order && list.capacity() > full, "a full list gave no empty row", full);
        list.push_back(row(full));
        check(holds(list, full + 1), "a row changed after an empty one", full);
    }
    return failures != 0;
}
