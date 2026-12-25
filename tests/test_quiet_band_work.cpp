// SPDX-License-Identifier: Apache-2.0
// The room between the nearest levels is worked out once after a change of the book, not
// for every bar: a closing calculation that sends nothing leaves it as it is. So the count
// is the same for a hundred bars and for four hundred. A close that is sent anew for every
// bar gets its price on the side of its lots once each time, for the question. The first price
// of the bar, where it meets them, takes the answer over, and so do the bars behind it.
// It isn't worked out where the order sent last has its turn at any price.
#include "cancel_by_number.hpp"

#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>

namespace {
namespace om = pineforge::order_machine;
using om::Price;
using pineforge::order_action::TradeWork;

int failures = 0;
void check(bool ok, const char* what, int bars, std::uint64_t times) {
    if (ok) return;
    ++failures;
    std::printf("FAIL %s, %d bars: %llu times\n", what, bars, static_cast<unsigned long long>(times));
}

// One unit is held long from 100 with a stop at 90 and a target at 110. A purchase waits at 80.
struct Book : om::Machine {
    Book() : Machine({1, 1}) {
        start_calculation(100);
        send({});
        jump(100);
        protect({{"exit", "exit"}, {}, pineforge::QuantityIntent::all(),
                 {{Price::Stop, 90}, {Price::Limit, 110}}});
        send({Price::Limit, 80});
    }
    void send(Price price) { place(quote({"order", "order"}, om::Side::Buy, 1, price)); }
};

void play(int bars) {
    Book book;
    const auto quiet = [&](const char* what, std::uint64_t drawn) {
        bool all = true;
        for (int i = 0; i < bars; ++i) {
            all &= book.quiet(95, 105);
            book.pass_print(100);
            book.start_calculation(100);
        }
        check(all && book.bands_drawn() == drawn, what, bars, book.bands_drawn());
    };
    quiet("nothing changes", 1);
    book.send({Price::Limit, 85});
    quiet("an order is sent", 2);
    cancel_by_number(book, {book.orders().back().place});
    quiet("an order is cancelled", 3);
    check(book.jump(110).size() == 1 && book.held() == 0, "the target trades", bars, book.bands_drawn());
    book.start_calculation(110);
    quiet("an order has traded", 4);
}

// An order at market has its turn at the next price, whichever that is. Where it is the one that
// was sent last, nobody looks for the room between the levels of the others.
void at_market_behind_them(int bars) {
    Book book;
    bool none = true;
    for (int i = 0; i < bars; ++i) {
        book.send({});
        none &= !book.quiet(100, 100);
        cancel_by_number(book, {book.orders().back().place});
    }
    check(none && !book.bands_drawn(), "one at market behind the others", bars, book.bands_drawn());
    check(book.quiet(95, 105) && book.bands_drawn() == 1, "the others are left", bars, book.bands_drawn());
}

// One unit is held long from 100. A stop at 90 and a target at 110 close it. Like every close
// at a price they meet it at the first price behind their call.
struct Closing : om::Machine {
    Closing() : Machine({1, 1}) {
        start_calculation(100);
        place(quote({"open", "open"}, om::Side::Buy, 1, {}));
        jump(100);
        start_calculation(100);
        send({Price::Stop, 90}, {});
        send({Price::Limit, 110}, {});
    }
    // In the place of the older one, which always stands first.
    void send(Price price, std::optional<std::size_t> old) {
        place_price({"close", "close"}, om::Side::Sell, price, 0, om::Scope{}, true, false, 0, old);
    }
    bool bar() {
        const bool yes = quiet(95, 105, true);
        pass_print(100);
        meet_lots();
        start_calculation(100);
        return yes && !unmet();
    }
};

void sent_anew(int bars) {
    TradeWork work;
    TradeWork::active = &work;
    Closing book;
    // Only a library with assertions counts its work. The purchase shows whether this one does.
    const std::uint64_t closes = work.marks ? 2 : 0;
    bool all = true;
    for (int i = 0; i < bars; ++i) {
        all &= book.bar();
        book.send({Price::Stop, 90}, 0);
        book.send({Price::Limit, 110}, 0);
    }
    check(all && book.bands_drawn() == std::uint64_t(bars), "two closes for each bar", bars, book.bands_drawn());
    check(work.close_prices == closes * bars, "each gets its price once", bars, work.close_prices);
    // The last two meet the lot at the next bar. Nothing is sent behind them.
    for (int i = 0; i < bars; ++i) all &= book.bar();
    check(all && book.bands_drawn() == std::uint64_t(bars) + 1, "none for the bars behind them", bars,
          book.bands_drawn());
    check(work.close_prices == closes * (bars + 1), "none of them gets it again", bars, work.close_prices);
    TradeWork::active = nullptr;
    check(book.jump(110).size() == 1 && book.held() == 0, "the target trades", bars, book.bands_drawn());
}
} // namespace

int main() {
    for (const int bars : {100, 400}) {
        play(bars);
        at_market_behind_them(bars);
        sent_anew(bars);
    }
    return failures ? 1 : 0;
}
