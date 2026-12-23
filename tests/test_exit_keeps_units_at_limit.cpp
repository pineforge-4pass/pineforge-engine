// SPDX-License-Identifier: Apache-2.0
// "An exit that has its order when a limit is reached keeps it as it was made, even when another
// fill has cut its lot, so it can close the lot and open the other side" (docs/order-machine.md).
// Here the day's loss limit is reached by the very fill that cuts the lot. After the limit the next
// look at the lot gives the exit its units anew. Made-up prices.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t bar_ms = 15 * 60'000;
constexpr std::int64_t day_ms = 96 * bar_ms;
constexpr std::int64_t start = 20'000 * day_ms;

// One lot of 5 units from 100. X covers all of it, and "cut" takes 3. The last open passes the
// limit price of both. The one of "cut" is farther away, so "cut" fills first.
struct Book : source::PineStrategyHost {
    explicit Book(int side) : side(side) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.pyramiding = 2;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        set_pine_risk_max_intraday_loss(20, false);
    }

    // Ticks in favour of the lot.
    double price(int ticks) const { return 100 + side * ticks; }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_order("lot", side > 0, 5);
        if (pine_bar_index() != 2) return;
        held = live_position_size();
        strategy_exit("X", "lot", price(11), price(-10));
        strategy_order("cut", side < 0, 3, price(12));
    }

    int side; // of the lot, 1 for a long
    double held = 0;
};

struct Closed {
    const char* entry;
    const char* exit;
    int units; // below zero for a short
    double from;
};

bool check(int side) {
    const char* name = side > 0 ? "long" : "short";
    Book book(side);
    const auto flat = [&](int ticks, std::int64_t time) {
        const double at = book.price(ticks);
        return Bar{at, at, at, at, 1, start + time};
    };
    // The second day begins with 5 * 10 = 50 of open profit, and may lose 20. At the last open
    // "cut" leaves 2 units. The look behind it doesn't see the result of the other 3 yet, so it
    // finds 2 * 13 = 26, which is 24 less.
    const Bar bars[] = {flat(0, 0), flat(0, bar_ms), flat(10, day_ms), flat(13, day_ms + bar_ms)};
    book.run(bars, 4, "15", "15");
    if (book.last_run_status() || !book.last_error().empty() || book.held != 5 * side) {
        std::cerr << "NOT COMPARED " << name << ": status " << book.last_run_status() << ", error '"
                  << book.last_error() << "', held before the last open " << book.held << '/'
                  << 5 * side << '\n';
        return false;
    }
    // X still has its 5 units. It closes the 2 and opens 3. The order of the loss limit ends those.
    const Closed expected[] = {
        {"lot", "cut", 3 * side, book.price(0)},
        {"lot", "X", 2 * side, book.price(0)},
        {"X", source::kIntradayLossComment, -3 * side, book.price(13)},
    };
    bool ok = book.trade_count() == 3 && book.live_position_size() == 0;
    if (!ok)
        std::cerr << "FAIL " << name << ": expected 3 closed trades and 0 held, got "
                  << book.trade_count() << " and " << book.live_position_size() << '\n';
    for (int i = 0; i < std::min(book.trade_count(), 3); ++i) {
        const auto& want = expected[i];
        const auto got = book.get_trade(i);
        const double units = got.is_long ? got.qty : -got.qty;
        if (got.entry_id == want.entry && got.exit_id == want.exit && units == want.units
            && got.entry_price == want.from && got.exit_price == book.price(13)
            && got.exit_bar_index == 3) continue;
        std::cerr << "FAIL " << name << " trade " << i + 1 << ": expected " << want.units << " of '"
                  << want.entry << "' from " << want.from << " closed by '" << want.exit
                  << "' on bar 3 at " << book.price(13) << ", got " << units << " of '"
                  << got.entry_id << "' from " << got.entry_price << " closed by '" << got.exit_id
                  << "' on bar " << got.exit_bar_index << " at " << got.exit_price << '\n';
        ok = false;
    }
    return ok;
}

// Above a position limit of 5 the second entry gets 5 - 10 = -5 units. So "cut", which reaches the
// loss limit, leaves lots of 5 and -5: with nothing held the limit makes no close, and X stays awake.
// "cut" has a price because a sale at market puts X to sleep at its call. "more" opens 5 units on
// the way. Then two calculations each cancel an unknown order, which looks at the exits of every lot.
struct NothingHeld final : Book {
    using Book::Book;

    void on_source_bar(const Bar&) override {
        const bool buy = side > 0;
        switch (pine_bar_index()) {
        case 0:
            strategy_order("lot", buy, 10);
            break;
        case 1:
            strategy_exit("X", "lot", price(20), none);
            set_pine_risk_max_position_size(5);
            strategy_entry("less", buy, none, none, 5);
            break;
        case 2:
            strategy_order("cut", !buy, 5, price(12));
            strategy_order("more", buy, 5, price(5));
            break;
        case 3:
        case 4:
            held = live_position_size();
            strategy_cancel("unknown");
            break;
        }
    }
};

// On the day of the limit X still sells the 10 units it was made with, and opens 5 on the other side.
// On the next day it sells the 5 that its lot has left (rule 10 in docs/order-machine.md; derived).
bool check_look(int side, bool next_day) {
    NothingHeld book(side);
    const auto bar = [&](int open, int reached, int close, std::int64_t time) {
        const double from = book.price(open), to = book.price(reached);
        return Bar{from, std::max(from, to), std::min(from, to), book.price(close), 1, start + time};
    };
    // The second day begins with 10 * 10 = 100 of open profit. The look behind "cut" doesn't see
    // its result yet, and the lots that are left show at most 5 * 13 - 5 * 3 = 50.
    const auto last = next_day ? 2 * day_ms : day_ms + 2 * bar_ms;
    const Bar bars[] = {bar(0, 0, 0, 0), bar(0, 0, 0, bar_ms), bar(10, 10, 10, day_ms),
                        bar(13, 5, 10, day_ms + bar_ms), bar(10, 10, 10, last),
                        bar(10, 20, 10, last + bar_ms)};
    book.run(bars, 6, "15", "15");
    const char* name = side > 0 ? "long" : "short";
    const char* day = next_day ? "on the next day" : "on the day of the limit";
    if (book.last_run_status() || !book.last_error().empty() || book.held != 5 * side) {
        std::cerr << "NOT COMPARED " << name << ", X " << day << ": status " << book.last_run_status()
                  << ", error '" << book.last_error() << "', held before X " << book.held << '/'
                  << 5 * side << '\n';
        return false;
    }
    const int left = next_day ? 0 : -5 * side;
    if (book.live_position_size() == left) return true;
    std::cerr << "FAIL " << name << ", X " << day << ": expected " << left << " held behind it, got "
              << book.live_position_size() << '\n';
    return false;
}
} // namespace

int main() {
    // Run every case even if the first one fails.
    bool ok = true;
    for (const int side : {1, -1}) {
        ok &= check(side);
        for (const bool next_day : {false, true}) ok &= check_look(side, next_day);
    }
    return ok ? 0 : 1;
}
