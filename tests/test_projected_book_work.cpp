// SPDX-License-Identifier: Apache-2.0
// A calculation starts with a projected book of the lots held. What has changed
// is written there. The rows of the other lots stay, however many there are.
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>

namespace {
using namespace pineforge::order_machine;
using pineforge::order_action::TradeWork;

struct Book : Machine {
    Book() : Machine({1, 1}) { start_calculation(100); }

    // The order of a program leaves the projection alone until it trades.
    void trade(const std::string& id, Side side, Steps units, Order::Target target = {}) {
        place_price({id, id}, side, {}, units, std::move(target));
        jump(100);
    }
    // The order of a script changes it at its call.
    void call(const std::string& id, Side side, Steps units) {
        place(quote({id, id}, side, units, {}));
    }
    // The lots without the oldest units, which a call sells, and then what one buys.
    bool shows(Steps sold = 0, Steps bought = 0) const {
        if (projected() != held() - sold + bought) return false;
        std::size_t row = 0;
        for (const auto& lot : lots()) {
            const Steps cut = std::min(sold, lot.steps);
            sold -= cut;
            if (cut == lot.steps) continue;
            if (row == book().size()) return false;
            const auto shown = book()[row++];
            if (shown.id != lot.id || shown.steps != lot.steps - cut || shown.lot != lot.number) return false;
        }
        if (bought) {
            if (row == book().size()) return false;
            const auto shown = book()[row++];
            if (shown.steps != bought || shown.lot) return false;
        }
        return row == book().size();
    }
};

// The oldest lot closes in two halves and a new one opens, 1,000 times. Then the
// 26th lot closes whole, 20 times. A calculation follows each fill.
bool work(int held) {
    Book book;
    for (int i = 0; i < held; ++i) book.trade(std::to_string(i), Side::Buy, 2);
    book.start();
    TradeWork oldest, inner;
    TradeWork::active = &oldest;
    for (int i = 0; i < 1000; ++i) {
        for (int half = 0; half < 2; ++half) {
            book.trade("half", Side::Sell, 1);
            book.start();
        }
        book.trade("new" + std::to_string(i), Side::Buy, 2);
        book.start();
    }
    TradeWork::active = &inner;
    for (int i = 0; i < 20; ++i) {
        const auto id = book.lots().at(25).id;
        book.trade("whole", Side::Sell, 2, Scope{id});
        book.start();
    }
    TradeWork::active = nullptr;
    if (book.held() != 2 * (held - 20)) {
        std::cerr << "NOT COMPARED: units " << book.held() << '/' << 2 * (held - 20) << '\n';
        return false;
    }
    // The row of a cut lot is read and written, that of one that leaves read, and
    // that of a new one written. A full table moves at most one row more for each
    // that has left. For the 26th lot 26 rows are read, and 25 of them written.
    constexpr std::uint64_t renewed = 1000 * (2 + 1 + 1 + 1), closed = 20 * (26 + 25);
    if (oldest.played_rows <= renewed && inner.played_rows <= closed && book.shows()) return true;
    std::cerr << "FAIL: " << held << " lots, rows touched for new lots " << oldest.played_rows
              << ", at most " << renewed << "; for the closed ones " << inner.played_rows << ", at most "
              << closed << "; shows its lots " << book.shows() << '\n';
    return false;
}

// Openings with names of all lengths, cuts of the oldest lots, closes of one lot
// anywhere, and calls that wait and are withdrawn or trade, in any order.
bool rows() {
    Book book;
    std::uint32_t seed = 1;
    const auto below = [&](std::size_t n) {
        seed = seed * 1103515245u + 12345u;
        return static_cast<Steps>((seed >> 16) % n);
    };
    for (int i = 0; i < 3000; ++i) {
        const auto held = book.lots().size();
        const Steps next = held < 5 ? 0 : below(8);
        const Steps sold = 1 + below(4); // five lots or more have more units than that
        bool shown = true;
        if (next < 3) {
            const std::string name = std::string(below(40), 'x') + std::to_string(i);
            book.trade(name, Side::Buy, 1 + below(3));
        } else if (next == 3) {
            book.trade("cut", Side::Sell, sold);
        } else if (next == 4) {
            const auto lot = book.lots().at(below(held));
            book.trade("close", Side::Sell, lot.steps, Scope{lot.id});
        } else {
            // A sale waits, alone or with a purchase behind it.
            const Steps bought = next == 5 ? 0 : 1 + below(3);
            book.call("sale", Side::Sell, sold);
            if (bought) book.call("purchase", Side::Buy, bought);
            shown = book.shows(sold, bought);
            if (next == 7) {
                book.jump(100);
            } else {
                if (below(2)) book.start(); // the calls still wait
                book.cancel_all();
            }
        }
        book.start();
        if (!shown || !book.shows()) {
            std::cerr << "FAIL: the book does not show its " << book.lots().size() << " lots, step "
                      << i << " kind " << next << ", calls shown " << shown << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    const bool few = work(100), many = work(400), shown = rows();
    return few && many && shown ? 0 : 1;
}
