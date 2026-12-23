// SPDX-License-Identifier: Apache-2.0
// One or two rows of an order stand in the order itself, more in a list that its
// copies share. In both places, and on the way from one to the other, a copy shows
// what it showed before while the other order is written over.
#include <pineforge/order_machine.hpp>

#include <iostream>
#include <string>
#include <vector>

namespace {
using Rows = pineforge::order_machine::storage::Held<int>;

int failures = 0;

void shows(const Rows& rows, const std::vector<int>& expected, const std::string& what) {
    if (std::vector<int>(rows.begin(), rows.end()) == expected && rows.size() == expected.size()) return;
    std::cerr << "FAIL " << what << ":";
    for (int row : rows) std::cerr << ' ' << row;
    std::cerr << ", expected";
    for (int row : expected) std::cerr << ' ' << row;
    std::cerr << '\n';
    ++failures;
}
} // namespace

int main() {
    Rows rows;
    std::vector<int> expected;
    for (int count = 0; count <= 4; ++count) {
        const auto name = std::to_string(count) + " rows, ";
        shows(rows, expected, name + "one after the other");
        shows(Rows(expected), expected, name + "at once");

        auto changed = rows;
        auto twice = expected;
        for (int& row : changed.edit()) row *= 2;
        for (int& row : twice) row *= 2;
        shows(changed, twice, name + "written over");

        auto longer = rows;
        auto more = expected;
        longer.push_back(50);
        more.push_back(50);
        shows(longer, more, name + "and one more");

        for (const std::vector<int>& next : {std::vector<int>{}, {60}, {60, 61, 62}}) {
            auto other = rows;
            other.assign(next.data(), next.data() + next.size());
            shows(other, next, name + "then " + std::to_string(next.size()) + " others");
        }
        shows(rows, expected, name + "beside those copies");

        rows.push_back(10 + count);
        expected.push_back(10 + count);
    }
    return failures ? 1 : 0;
}
