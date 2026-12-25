// SPDX-License-Identifier: Apache-2.0
//
// The rows of a name are the ones that a walk over the whole list finds, in the
// same order, while new rows come at its end and others leave.
#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {
using pineforge::order_action::TradeWork;
using pineforge::order_machine::Lot;
using pineforge::order_machine::Lots;
using pineforge::order_machine::RowsByName;

struct Played {
    int questions = 0;
    int shorter = 0; // went over fewer rows than the walk
    bool good = true;
};

Played play(unsigned seed, std::size_t names) {
    std::mt19937 random(seed);
    const auto under = [&](std::size_t n) { return random() % n; };
    const auto name = [&] { return "L" + std::to_string(under(names)); };
    Lots lots;
    RowsByName<Lot> rows;
    Played played;
    for (int step = 0; step < 3000 && played.good; ++step) {
        const auto what = under(100);
        if (what < 30) {
            Lot lot;
            lot.id = name();
            lots.push_back(std::move(lot));
        } else if (what < 31) {
            Lots left;
            for (auto& lot : lots)
                if (under(3)) left.push_back(std::move(lot));
            lots = std::move(left);
            rows.clear();
        } else if (what < 40 && !lots.empty()) { // the first rows leave, and the table stays
            const auto count = 1 + under(std::min<std::size_t>(lots.size(), 3));
            rows.first_leave(lots, count);
            lots.erase(lots.begin(), lots.begin() + static_cast<std::ptrdiff_t>(count));
        } else {
            const auto wanted = name();
            const auto most = under(2) ? lots.size() + 1 : 1 + under(4); // whoever asks wants all or stops early
            std::vector<std::size_t> expected, found;
            std::uint64_t walked = 0;
            for (std::size_t i = 0; i < lots.size() && expected.size() < most; ++i, ++walked)
                if (lots[i].id == wanted) expected.push_back(i);
            TradeWork work;
            TradeWork::active = &work;
            rows.each(lots, wanted, [&](std::size_t place) {
                found.push_back(place);
                return found.size() < most;
            });
            TradeWork::active = nullptr;
            ++played.questions;
            played.shorter += work.asked < walked;
            played.good = found == expected;
        }
    }
    return played;
}
} // namespace

int main() {
    for (std::size_t names : {1, 2, 7, 60}) {
        Played all;
        for (unsigned seed = 1; seed <= 20 && all.good; ++seed) {
            const auto one = play(seed, names);
            all.questions += one.questions;
            all.shorter += one.shorter;
            all.good = one.good;
            if (!one.good) std::fprintf(stderr, "FAIL game %u: other rows than the walk\n", seed);
        }
        // Rows of one name need no table.
        if (names > 1 && !all.shorter) {
            std::fprintf(stderr, "NOT COMPARED: no question was answered by a table\n");
            return 1;
        }
        std::printf("%s %zu names: %d questions, %d went over fewer rows than a walk\n",
                    all.good ? "PASS" : "FAIL", names, all.questions, all.shorter);
        if (!all.good) return 1;
    }
    return 0;
}
