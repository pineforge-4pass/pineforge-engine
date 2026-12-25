// SPDX-License-Identifier: Apache-2.0
// The queue of the working orders holds after each step what a plain list of them holds: when
// orders come, leave or go behind the others, and when it is copied or handed on. An order
// has one row for as long as it is there.
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cstdio>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge::order_machine;

namespace {

using Plain = std::vector<std::pair<Ticket, std::string>>;

bool same(const OrderQueue& queue, const Plain& plain) {
    if (queue.size() != plain.size() || queue.empty() != plain.empty()
        || queue.end() - queue.begin() != std::ptrdiff_t(plain.size())) return false;
    auto row = queue.begin();
    for (std::size_t slot = 0; slot < plain.size(); ++slot, ++row) {
        const auto& order = queue[slot];
        if (&*row != &order || order.place != plain[slot].first || order.terms.key != plain[slot].second)
            return false;
    }
    return row == queue.end();
}

} // namespace

int main() {
    std::mt19937 dice(1);
    OrderQueue queue;
    Plain plain;
    Ticket last = 0;
    std::size_t most = 0;
    for (int step = 0; step < 20000; ++step) {
        const auto act = dice() % 32;
        const auto slot = plain.empty() ? 0 : dice() % plain.size();
        if (plain.empty() || act < 14) {
            // Longer than a name holds in its own bytes.
            const auto key = "the order with the number " + std::to_string(++last);
            Order order;
            order.place = last;
            order.terms.key = key;
            if (queue.emplace_back(std::move(order)).place != last) return 1;
            plain.emplace_back(last, key);
        } else if (act < 22) {
            const auto* order = &queue[slot];
            queue.to_back(slot);
            if (&queue.back() != order) return 1;
            std::rotate(plain.begin() + slot, plain.begin() + slot + 1, plain.end());
        } else if (act < 29) {
            queue.erase(queue.begin() + slot);
            plain.erase(plain.begin() + slot);
        } else if (act == 29) {
            // Each from this slot on is asked about once, with its slot and in its order, and none
            // has gone before the last answer.
            const auto rest = dice() % 3;
            Plain asked(plain.begin(), plain.begin() + slot);
            const bool any = queue.erase_if(slot, [&](const Order& order, std::size_t at) {
                if (queue.size() == plain.size() && at == asked.size())
                    asked.emplace_back(order.place, order.terms.key.text());
                return order.place % 3 == rest;
            });
            if (asked != plain) return 1;
            const auto kept = std::remove_if(plain.begin() + slot, plain.end(),
                                             [&](const auto& row) { return row.first % 3 == rest; });
            if (any != (kept != plain.end())) return 1;
            plain.erase(kept, plain.end());
        } else if (act == 30) {
            const auto copy = queue;
            if (!same(copy, plain)) return 1;
            queue = copy;
        } else {
            auto taken = std::move(queue);
            if (!same(queue, {}) || !same(taken, plain)) return 1;
            queue.emplace_back();
            queue = std::move(taken);
        }
        most = std::max(most, plain.size());
        if (!same(queue, plain)) {
            std::printf("step %d, act %u: the queue differs from the list\n", step, unsigned(act));
            return 1;
        }
    }
    std::printf("%llu orders, up to %zu at once\n", static_cast<unsigned long long>(last), most);
    return most > 20 ? 0 : 1;
}
