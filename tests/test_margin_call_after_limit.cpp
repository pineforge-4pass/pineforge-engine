// SPDX-License-Identifier: Apache-2.0
#include "order_link_replay.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t midnight = 86'400'000;
constexpr auto margin = "Margin call 0";
constexpr auto limit = "Close Position (Max number of filled orders in one day)";

// A margin call already in the round still trades its full size after J
// reaches the daily limit. It counts once, then the limit closes what is left.
struct Row {
    const char* name;
    int units;
    std::size_t j_fill;
    int after_call; // relative to the original side
};

constexpr Row rows[] = {
    {"A half", 5, 3, 1},
    {"B whole", 10, 3, -4},
    {"C half", 5, 2, 1},
    {"C whole", 10, 2, -4},
};

struct Book : source::PineStrategyHost {
    int side;

    Book(int direction, int capital, int fee, int daily_limit, bool any = false,
         CommissionType fees = CommissionType::CASH_PER_ORDER) : side(direction) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.pyramiding = 2;
        config.close_entries_rule_any = any;
        config.margin_long = config.margin_short = 50;
        config.commission_type = static_cast<int>(fees);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_pine_risk_max_intraday_filled_orders(daily_limit);
    }

    std::size_t fills() const {
        return source::OrderLinkTest::active(link_).risk.fills();
    }

    // "Every look at which money is missing, or at which a call found after a lot still waits, takes
    // the next number, made or not" (docs/order-machine.md, rule 21; recorded on TradingView under
    // both close rules). Each of these books has one such look, with the limit and without it.
    // expectation corrected: 0 -> 1 with the limit, because the look that sends its close is one too.
    bool finished(bool capped) const {
        const auto& run = source::OrderLinkTest::active(link_);
        const auto numbers = run.machine.state().margin_calls;
        const int pending = link_.pending_orders({});
        const bool ok = numbers == 1 && !pending && run.risk.fills_reached() == capped;
        std::cerr << (ok ? "  " : "FAIL: ") << "numbers of calls " << numbers << "/1, pending " << pending
                  << "/0, limit reached " << run.risk.fills_reached() << '/' << capped << '\n';
        return ok;
    }
};

struct CollectedBook final : Book {
    const Row& row;

    CollectedBook(const Row& r, int direction) : Book(direction, 670, 120, 3), row(r) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("lot", side > 0, none, none, 11);
        if (pine_bar_index() == 2) {
            // The immediate cut leaves ten units needing 500. Two fees leave
            // 430, so the account queues 4 * floor(70 / 50) units behind J.
            strategy_close("lot", "seed", 1, none, true);
            strategy_order("J", side < 0, row.units, none, none);
        }
    }

    bool ready() const {
        double j = 0, call = 0;
        const int count = link_.pending_orders([&](const source::OrderLink::StandingOrder& order) {
            const double units = order.buy ? order.market_units : -order.market_units;
            if (order.id == "J") j = units;
            if (order.id == margin) call = units;
            return true;
        });
        const bool ok = count == 2 && j == -side * row.units && call == -side * 4
            && live_position_size() == side * 10 && fills() == row.j_fill - 1;
        std::cerr << (ok ? "  waiting: " : "NOT COMPARED: ") << "queued " << count
                  << "/2, J " << j << '/' << -side * row.units << ", " << margin << ' '
                  << call << '/' << -side * 4 << ", held " << live_position_size() << '/'
                  << side * 10 << ", daily fills " << fills() << '/' << row.j_fill - 1 << '\n';
        return ok;
    }
};

// The limit is checked when a round is collected. If B reaches it, a call
// still waiting for the next round goes away with its number. The limit closes
// both lots and the account makes no new call while the limit holds.
struct PairBook final : Book {
    const bool stops;
    const bool capped;

    PairBook(int direction, bool use_stops, bool hit_limit, bool any)
        : Book(direction, 530, 0, hit_limit ? 2 : 4, any), stops(use_stops), capped(hit_limit) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        // Each order fits alone. At 100, A needs 10 * 50 = 500; with B
        // the 12 held need 600 against 530. The call is 4 * floor(70 / 50).
        const double stop = stops ? 100 : none;
        strategy_order("A", side > 0, 10, none, stop);
        strategy_order("B", side > 0, 2, none, stop);
    }

    bool ready() const {
        double a = 0, b = 0;
        const int count = link_.pending_orders([&](const source::OrderLink::StandingOrder& order) {
            if (stops && order.stop != 100) return true;
            const double units = (order.buy ? 1 : -1) * (stops ? order.units : order.market_units);
            if (order.id == "A") a = units;
            if (order.id == "B") b = units;
            return true;
        });
        const bool ok = count == 2 && a == 10 * side && b == 2 * side;
        if (!ok)
            std::cerr << "NOT COMPARED: queued " << count << "/2 " << (stops ? "stops at 100" : "markets")
                      << ", A " << a << '/' << 10 * side << ", B " << b << '/' << 2 * side << '\n';
        return ok;
    }

    bool waiting() const {
        const auto id = capped ? limit : margin;
        const int wanted = -side * (capped ? 12 : 4);
        double units = 0;
        const int count = link_.pending_orders([&](const source::OrderLink::StandingOrder& order) {
            if (order.id == id) units = order.buy ? order.market_units : -order.market_units;
            return true;
        });
        const bool ok = count == 1 && units == wanted;
        std::cerr << (ok ? "  " : "FAIL: ") << "queued " << count << "/1, " << id
                  << " units " << units << '/' << wanted << '\n';
        return ok;
    }
};

// J is the third order of the day and takes D first. Behind that lot the ten of
// N need 400 at 80 and have 350 (short at 120: 600 and 350), so a call is found.
// Behind the whole of J five are left. They need 200 and have 330 (300 and 330):
// nothing is missing any more at the look that sends the limit's close, but the
// call that was found still waits there. Without the limit it sells its units.
struct CutBook final : Book {
    CutBook(int direction, bool capped, bool any) : Book(direction, 550, 0, capped ? 3 : 9, any) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_order("D", side > 0, 1);
            strategy_order("N", side > 0, 10);
        }
        if (pine_bar_index() == 1) strategy_order("J", side < 0, 6);
    }
};

// The limit on the position leaves "less" 10 - 12 = -2 units, so ten are held and need 500. The fee of "many" leaves
// 440, and the look behind the lot of "less" finds a call. The same fill is the second of the day and reaches the
// limit. The limit's order takes the ten, all of "many", and 2 and -2 units stay. With close_entries_rule = "ANY" the
// call has kept its units there, and it goes on for later lots: on the next day it takes "next" as that opens
// (recorded). Red before: the limit's close took the call away, and "next" stayed open.
struct BesideBook final : Book {
    explicit BesideBook(int direction)
        : Book(direction, 620, 15, 2, /*any=*/true, CommissionType::CASH_PER_CONTRACT) {
        set_pine_risk_max_position_size(10);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_order("many", side > 0, 12);
            strategy_entry("less", side > 0, none, none, 1);
        }
        if (pine_bar_index() == 2) strategy_order("next", side > 0, 1);
    }
};

struct Action {
    std::string_view id;
    int bar;
    bool opening;
    int position; // signed units of the lot opened or cut
    int price;
};

template<std::size_t N>
bool actions(const Book& book, const Action (&expected)[N]) {
    const int count = book.stream_order_actions_len();
    constexpr int wanted = N;
    bool ok = count == wanted;
    for (int i = 0; i < count; ++i) {
        const auto& a = book.stream_order_action_at(i);
        std::cerr << "  " << i + 1 << " bar " << a.bar_index << ' ' << a.timestamp_ms
                  << ' ' << a.order_id << (a.is_entry ? " open " : " close ")
                  << (a.is_long ? "long " : "short ") << a.quantity << " at " << a.price
                  << ' ' << a.comment << '\n';
        if (count != wanted) continue;
        const auto& w = expected[i];
        if (a.order_id != w.id || a.bar_index != w.bar || a.is_entry != w.opening
            || (a.is_long ? a.quantity : -a.quantity) != w.position || a.price != w.price) {
            std::cerr << "FAIL: action " << i + 1 << " expected bar " << w.bar << ' ' << w.id
                      << (w.opening ? " open " : " close ") << w.position << " at " << w.price << '\n';
            ok = false;
        }
    }
    if (count != wanted)
        std::cerr << "FAIL: actions " << count << '/' << wanted
                  << "; NOT COMPARED: individual actions, counts differ\n";
    return ok;
}

bool balance(const Book& book, const char* when, std::size_t fills, int held) {
    const auto actual = book.fills();
    const auto position = book.live_position_size();
    const bool ok = actual == fills && position == held;
    std::cerr << (ok ? "  " : "FAIL: ") << when << ": daily fills " << actual << '/'
              << fills << ", held " << position << '/' << held << '\n';
    return ok;
}

bool run(const Row& row, int side, bool live) {
    std::cerr << row.name << (side > 0 ? " long" : " short") << (live ? " live" : " confirmed")
              << ", J fill " << row.j_fill << " of 3\n";
    CollectedBook book(row, side);
    // In C the lot opens yesterday. Only the seed counts today before J.
    const auto start = row.j_fill == 2 ? midnight - 2 * minute : midnight;
    const Bar warm{100, 100, 100, 100, 1, start};
    const auto seed_bar = [&](unsigned index) {
        const auto at = start + index * minute;
        if (!live) return book.stream_push_bar({100, 100, 100, 100, 1, at});
        return book.stream_push_tick({at + 1, index, 100, 1})
            && book.stream_advance_time(at + minute);
    };
    const bool began = book.stream_begin(&warm, 1, "1", "1");
    const bool seeded = began && seed_bar(1) && seed_bar(2);
    const bool ready = seeded && book.ready();
    const auto next = start + 3 * minute;
    bool fed = false;
    bool ok = true;
    if (ready && live) {
        // The limit's order waits for the next print, even on the same bar.
        if (book.stream_push_tick({next + 1, 3, 100, 1})) {
            ok = balance(book, "opening print", row.j_fill + 1, row.after_call * side);
            fed = book.stream_push_tick({next + 2, 4, 101, 1});
            if (fed) ok &= balance(book, "next print", row.j_fill + 2, 0);
        }
    } else if (ready) {
        // Only the opening halt pays 100, including its second round.
        fed = book.stream_push_bar({100, 102, 99, 101, 1, next});
    }
    const bool ended = fed && book.stream_end();
    if (!ended || !book.last_error().empty()) {
        std::cerr << "NOT COMPARED: begin " << began << "/1 seed " << seeded << "/1 ready "
                  << ready << "/1 feed " << fed << "/1 end " << ended << "/1 error '"
                  << book.last_error() << "'/''\n";
        return false;
    }
    const bool from_flat = row.units == 10;
    const Action expected[] = {
        {"lot", 1, true, 11 * side, 100},
        {"Close entry(s) order strategy.close_0", 2, false, side, 100},
        {"J", 3, false, row.units * side, 100},
        {margin, 3, from_flat, from_flat ? -4 * side : 4 * side, 100},
        {limit, 3, false, row.after_call * side, live ? 101 : 100},
    };
    ok &= actions(book, expected);
    ok &= balance(book, "end", row.j_fill + 2, 0);
    return ok;
}

bool run_pair(bool stops, bool capped, int side, bool live, bool any = false) {
    std::cerr << (stops ? "stops" : "markets") << (capped ? " capped" : " control")
              << (side > 0 ? " long" : " short") << (live ? " live" : " confirmed") << (any ? " ANY" : "") << '\n';
    PairBook book(side, stops, capped, any);
    // Buy stops wait above 99, sell stops below 101. Both meet the open.
    const double before = 100.0 - side;
    const Bar warm{before, before, before, before, 1, midnight};
    const auto at = midnight + minute;
    const bool began = book.stream_begin(&warm, 1, "1", "1");
    const bool ready = began && book.ready();
    bool fed = false;
    bool ok = true;
    const int left = capped ? 0 : 8 * side;
    if (ready && live) {
        if (book.stream_push_tick({at + 1, 1, 100, 1})) {
            ok &= balance(book, "opening print", 2, 12 * side);
            ok &= book.waiting();
            // The next print repeats the price. The balance must change here.
            fed = book.stream_push_tick({at + 2, 2, 100, 1});
            if (fed) ok &= balance(book, "next print", 3, left);
        }
    } else if (ready) {
        // Only the opening halt has a round at 100.
        fed = book.stream_push_bar({100, 102, 99, 101, 1, at});
    }
    const bool ended = fed && book.stream_end();
    if (!ended || !book.last_error().empty()) {
        std::cerr << "NOT COMPARED: begin " << began << "/1 ready " << ready << "/1 feed "
                  << fed << "/1 end " << ended << "/1 error '" << book.last_error() << "'/''\n";
        return false;
    }
    const Action a{"A", 1, true, 10 * side, 100};
    const Action b{"B", 1, true, 2 * side, 100};
    if (capped) {
        // One order, one action for each lot it takes.
        const Action expected[] = {
            a, b, {limit, 1, false, 10 * side, 100}, {limit, 1, false, 2 * side, 100},
        };
        ok &= actions(book, expected);
    } else {
        const Action expected[] = {a, b, {margin, 1, false, 4 * side, 100}};
        ok &= actions(book, expected);
    }
    ok &= balance(book, "end", 3, left);
    ok &= book.finished(capped);
    return ok;
}

bool run_cut(bool capped, int side, bool any) {
    std::cerr << "a call found behind the first lot" << (capped ? " capped" : " control")
              << (side > 0 ? " long" : " short") << (any ? " ANY" : " FIFO") << '\n';
    CutBook book(side, capped, any);
    const double last = 100 - 20 * side;
    const Bar warm{100, 100, 100, 100, 1, midnight};
    const bool fed = book.stream_begin(&warm, 1, "1", "1")
        && book.stream_push_bar({100, 100, 100, 100, 1, midnight + minute})
        && book.stream_push_bar({last, last, last, last, 1, midnight + 2 * minute}) && book.stream_end();
    if (!fed || !book.last_error().empty()) {
        std::cerr << "NOT COMPARED: feed " << fed << "/1 error '" << book.last_error() << "'/''\n";
        return false;
    }
    // Four times the 50 / 40 units that were missing, or all five that are held for 250 / 60.
    const int sold = capped || side < 0 ? 5 : 4;
    const int price = static_cast<int>(last);
    const Action expected[] = {
        {"D", 1, true, side, 100},
        {"N", 1, true, 10 * side, 100},
        {"J", 2, false, side, price},
        {"J", 2, false, 5 * side, price},
        {capped ? limit : margin, 2, false, sold * side, price},
    };
    bool ok = actions(book, expected);
    ok &= balance(book, "end", 4, (5 - sold) * side);
    ok &= book.finished(capped);
    return ok;
}

bool run_beside(int side) {
    std::cerr << "a call beside the limit's close and a lot below zero" << (side > 0 ? " long" : " short") << '\n';
    BesideBook book(side);
    Bar bars[4]; // two on each day
    for (int i = 0; i < 4; ++i) bars[i] = {100, 100, 100, 100, 1, midnight + (i - 2) * minute};
    book.run(bars, 4, "1", "1");
    const int count = book.trade_count();
    const auto first = count ? book.get_trade(0) : Trade{};
    if (book.last_run_status() || !book.last_error().empty() || first.entry_id != "many" || first.qty != 10
        || first.exit_id != limit || first.exit_bar_index != 1) {
        std::cerr << "NOT COMPARED: status " << book.last_run_status() << "/0 error '" << book.last_error()
                  << "'/'', trades " << count << ", the first is " << first.qty << "/10 of '" << first.entry_id
                  << "'/'many' closed by '" << first.exit_id << "' on bar " << first.exit_bar_index << "/1\n";
        return false;
    }
    const auto last = book.get_trade(count - 1);
    const bool ok = count == 2 && last.entry_id == "next" && last.qty == 1 && last.exit_bar_index == 3
        && last.exit_price == 100 && book.live_position_size() == 0;
    std::cerr << (ok ? "  " : "FAIL: ") << "trades " << count << "/2, the last is " << last.qty << "/1 of '"
              << last.entry_id << "'/'next' closed on bar " << last.exit_bar_index << "/3, held "
              << book.live_position_size() << "/0\n";
    return ok;
}
} // namespace

int main() {
    bool good = true;
    for (const auto& row : rows)
        for (int side : {1, -1})
            for (bool live : {false, true})
                good &= run(row, side, live);
    for (bool capped : {true, false})
        for (bool stops : {false, true})
            for (int side : {1, -1})
                for (bool live : {false, true})
                    good &= run_pair(stops, capped, side, live);
    for (int side : {1, -1}) {
        for (bool stops : {false, true}) good &= run_pair(stops, true, side, false, /*any=*/true);
        for (bool capped : {true, false})
            for (bool any : {false, true}) good &= run_cut(capped, side, any);
        good &= run_beside(side);
    }
    return good ? 0 : 1;
}
