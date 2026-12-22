// SPDX-License-Identifier: Apache-2.0
// The first time the price is at the start of a trail, the path has a halt: the account looks, and
// an order it sends then trades there. An order puts the start on a tick, and the halt stays when a
// risk limit is reached, so the limit's close trades at the start. An exit that a limit has left
// without an order keeps its start as it was called and compares it with the chart's own prices.
// The path halts at ticks only, so that start is a halt exactly if it is a tick, also after the
// limit has ended. If the lot opens under the limit, the trail first sees the price it was booked at.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr auto drawdown = source::kMaxDrawdownComment;
constexpr auto count = "Close Position (Max number of filled orders in one day)";

// A price is told by how far it lies from 100 in the direction that the bar takes. The bar opens
// at 0, goes to -1, then to 20, and closes at 10. On the way the lot "lot" opens at 5.
struct Closed {
    const char* entry;
    const char* exit;
    int units;
    double at;
};

// X takes four units of its lot by a trail at a distance of 4.
struct Row {
    const char* name;
    int held;          // units of the lot "held", opened at 0 a bar earlier; below 0 against the bar
    bool along;        // "lot" opens in the bar's direction, by a stop, or against it, by a limit
    const char* owner; // of X
    int fills;         // the filled orders that a day may have, 0 for no limit
    double loss;       // the drawdown that is the limit, 0 for none
    std::vector<Closed> trades;
    int left;          // units held at the end; below 0 against the bar
    double start = 7;  // of X's trail
};

const Row rows[] = {
    // Recorded on TradingView with other prices. The fill that opens the lot is the last of the day.
    // X has its order by then: under way from 5, its stop is at 9, beyond its start.
    {"under way since the fill", 0, false, "lot", 1, 0, {{"lot", count, 10, 7}}, 0},
    {"under way since the fill, no limit", 0, false, "lot", 0, 0, {{"lot", "X", 4, 9}}, -6},

    // Derived: a trail that has not started, on the new lot, on an older one, and on a lot that
    // turns the position. The order puts a start of 7.25 on 8.
    {"start ahead", 0, true, "lot", 1, 0, {{"lot", count, 10, 7}}, 0},
    {"start ahead, no limit", 0, true, "lot", 0, 0, {{"lot", "X", 4, 16}}, 6},
    {"start ahead, beside a tick", 0, true, "lot", 1, 0, {{"lot", count, 10, 8}}, 0, 7.25},
    {"start ahead, an older lot", 10, true, "held", 2, 0,
     {{"held", count, 10, 7}, {"lot", count, 10, 7}}, 0},
    {"start ahead, an older lot, no limit", 10, true, "held", 0, 0, {{"held", "X", 4, 16}}, 16},
    {"start ahead, a turn", -10, true, "lot", 2, 0,
     {{"held", "lot", 10, 5}, {"lot", count, 10, 7}}, 0},

    // The turn loses 50, more than the drawdown of 40. That is asked before X is made, so X has no
    // order.
    {"no order for X, its start is a tick", -10, true, "lot", 0, 40,
     {{"held", "lot", 10, 5}, {"lot", drawdown, 10, 7}}, 0},
    {"no order for X, its start is beside a tick", -10, true, "lot", 0, 40,
     {{"held", "lot", 10, 5}, {"lot", drawdown, 10, 20}}, 0, 7.25},
};

// Three orders fill on the first day, which is the limit, and then a waiting order opens ten units
// of "late" at -5. A close of four units and X for three are called after that and kept without an
// order. The next day's first bar opens at 0, goes to -1, then to its extreme, and closes at 10.
// No order of either call exists before the trail of X starts. Then both get theirs.
struct NextDay {
    const char* name;
    double start;        // of X's trail, at a distance of 3
    bool passed;         // X has a limit, too, and the price is beyond it
    double extreme;
    double closed, sold; // the prices of the close and of X
};

constexpr NextDay next_days[] = {
    // Recorded on TradingView with other prices.
    {"next day, a tick, X with a limit that is passed", 12, true, 20, 12, 12},
    {"next day, beside a tick", 11.75, false, 20, 20, 17},
    {"next day, beside a tick, the extreme short of the start", 11.75, false, 11.5, none, none},
    // Derived.
    {"next day, a tick", 12, false, 20, 12, 17},
};

// The same limit, but X for three units is called before the order at -5 opens "late". The bar falls
// to -10, and the price stays there for the rest of the day. The next day's first bar rises to its
// best price and then falls to -20. X is born without an order, and its trail with a start of -7 is
// under way from -5, the price its lot was booked at. Only a better price gives X its order.
struct Birth {
    const char* name;
    int beyond;  // the ticks by which the price has to pass the order at -5
    double best; // the next day's
    double sold; // the price of X
};

constexpr Birth births[] = {
    // Derived. The price stands at -7 or -8 when the lot is booked at -5.
    {"born without an order, back to the booked price", 0, -5, none},
    {"born without an order, two ticks beyond, back to the booked price", 2, -5, none},
    {"born without an order, three ticks beyond, past the start", 3, -6, none},
    {"born without an order, three ticks beyond, a better price", 3, -4, -7},
};

struct Book : source::PineStrategyHost {
    explicit Book(int direction) : side(direction) {}

    void settle(const source::PineStrategyConfig& config) {
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_pointvalue(1);
    }
    double price(double ahead) const { return 100 + side * ahead; }
    bool is_long(bool with_the_bar) const { return with_the_bar == (side > 0); }

    void print() const {
        for (std::size_t i = 0; i < closed_trade_count(); ++i) {
            const auto got = closed_trade(i);
            std::cerr << ' ' << got.qty << ' ' << got.entry_id << " by " << got.exit_id << " at "
                      << got.exit_price << " on bar " << got.exit_bar_index << ',';
        }
        std::cerr << " then " << live_position_size() << " held, status " << last_run_status()
                  << ", error '" << last_error() << "'\n";
    }

    const int side; // 1 if the bar rises, -1 if it falls
};

struct Strategy final : Book {
    Strategy(const Row& plan, int direction) : Book(direction), row(plan) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        settle(config);
        if (row.fills) set_pine_risk_max_intraday_filled_orders(row.fills);
        if (row.loss) set_pine_risk_max_drawdown(row.loss, false);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0 && row.held)
            strategy_entry("held", is_long(row.held > 0), none, none, std::abs(row.held));
        if (pine_bar_index() == 1) {
            strategy_entry("lot", is_long(row.along), row.along ? none : price(5),
                           row.along ? price(5) : none, 10);
            strategy_exit("X", row.owner, none, none, none, 4, price(row.start), none, "", 4);
        }
    }

    const Row& row;
};

// Nine bars at 0, six to a day. The three orders of bar 0 fill on bar 1 and are the day's limit.
struct Limited : Book {
    explicit Limited(int direction, int beyond = 0) : Book(direction) {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000;
        config.close_entries_rule_any = true;
        config.backtest_fill_limits_assumption = beyond;
        settle(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        set_pine_risk_max_intraday_filled_orders(3);
        for (int i = 0; i < n; ++i) flat(i, 0);
    }

    void order_at_first() {
        for (const char* id : {"a", "b", "c"}) strategy_order(id, is_long(true), 1);
        strategy_order("late", is_long(true), 10, price(-5));
    }
    void flat(int bar, double ahead) {
        constexpr std::int64_t four_hours = 4 * 60 * 60'000LL;
        constexpr std::int64_t first_bar = 20'000LL * 6 * four_hours;
        const double at = price(ahead);
        bars[bar] = {at, at, at, at, 1, first_bar + bar * four_hours};
    }
    void reach(int bar, double ahead) {
        bars[bar].high = std::max(bars[bar].high, price(ahead));
        bars[bar].low = std::min(bars[bar].low, price(ahead));
    }

    // Has the limit ended the three orders?
    bool limit_reached() {
        run(bars, n, "240", "240");
        bool ok = !last_run_status() && last_error().empty() && closed_trade_count() >= 3;
        for (std::size_t i = 0; ok && i < 3; ++i)
            ok = closed_trade(i).exit_id == count && closed_trade(i).exit_bar_index == 1;
        return ok;
    }

    static constexpr int n = 9;
    Bar bars[n];
};

struct Kept final : Limited {
    Kept(const NextDay& plan, int direction) : Limited(direction), row(plan) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) order_at_first();
        if (pine_bar_index() == 2) {
            strategy_close("late", "", 4);
            strategy_exit("X", "late", row.passed ? price(-8) : none, none, none, 3,
                          price(row.start), none, "", 3);
        }
    }

    const NextDay& row;
};

struct Born final : Limited {
    using Limited::Limited;

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 2) booked = open_trade_entry_price(0);
        if (pine_bar_index() != 0) return;
        order_at_first();
        strategy_exit("X", "late", none, none, none, 3, price(-7), none, "", 3);
    }

    double booked = none; // the price of "late"
};

const char* side_name(int side) { return side > 0 ? ", the bar rises: " : ", the bar falls: "; }

bool check(const Row& row, int side) {
    Strategy s(row, side);
    const double back = s.price(-1), far = s.price(20), last = s.price(10);
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 60'000},
        {100, 100, 100, 100, 1, 120'000},
        {100, std::max(back, far), std::min(back, far), last, 1, 180'000},
        {last, last, last, last, 1, 240'000},
    };
    s.run(bars, 4, "1", "1");
    bool ok = !s.last_run_status() && s.last_error().empty()
        && s.closed_trade_count() == row.trades.size() && s.live_position_size() == side * row.left;
    for (std::size_t i = 0; ok && i < row.trades.size(); ++i) {
        const auto& want = row.trades[i];
        const auto got = s.closed_trade(i);
        const bool held = want.entry == std::string("held");
        ok = got.is_long == s.is_long(held ? row.held > 0 : row.along) && got.entry_id == want.entry
            && got.exit_id == want.exit && got.qty == want.units
            && got.entry_price == s.price(held ? 0 : 5) && got.exit_price == s.price(want.at)
            && got.exit_bar_index == 2;
    }
    if (ok) return true;
    std::cerr << "FAIL " << row.name << side_name(side) << "expected";
    for (const auto& want : row.trades)
        std::cerr << ' ' << want.units << ' ' << want.entry << " by " << want.exit << " at "
                  << s.price(want.at) << ',';
    std::cerr << " then " << side * row.left << " held, got";
    s.print();
    return false;
}

bool check(const NextDay& row, int side) {
    Kept s(row, side);
    s.reach(2, -6);
    s.reach(6, -1);
    s.reach(6, row.extreme);
    s.bars[6].close = s.price(10);
    if (!s.limit_reached()) {
        std::cerr << "NOT COMPARED " << row.name << side_name(side)
                  << "the limit did not end a, b and c, got";
        s.print();
        return false;
    }
    double closed = none, sold = none;
    bool ok = true;
    for (std::size_t i = 3; i < s.closed_trade_count(); ++i) {
        const auto got = s.closed_trade(i);
        const bool by_x = got.exit_id == "X";
        double& at = by_x ? sold : closed;
        ok &= std::isnan(at) && got.entry_id == "late" && got.entry_price == s.price(-5)
            && got.qty == (by_x ? 3 : 4) && got.exit_bar_index == 6;
        at = got.exit_price;
    }
    const auto same = [](double got, double want) {
        return got == want || (std::isnan(got) && std::isnan(want));
    };
    const int left = std::isnan(row.closed) ? 10 : 10 - 4 - 3;
    if (ok && same(closed, s.price(row.closed)) && same(sold, s.price(row.sold))
        && s.live_position_size() == side * left) return true;
    std::cerr << "FAIL " << row.name << side_name(side) << "expected the close at "
              << s.price(row.closed) << ", X at " << s.price(row.sold) << ", then " << side * left
              << " held, got";
    s.print();
    return false;
}

bool check(const Birth& row, int side) {
    Born s(side, row.beyond);
    s.reach(2, -10);
    s.bars[2].close = s.price(-10);
    for (int bar = 3; bar < s.n; ++bar) s.flat(bar, bar < 7 ? -10 : -20);
    s.reach(6, row.best);
    s.reach(6, -20);
    s.bars[6].close = s.price(-20);

    const bool ready = s.limit_reached(), sold = !std::isnan(row.sold);
    const std::size_t trades = sold ? 4 : 3;
    const int left = sold ? 10 - 3 : 10;
    bool ok = ready && s.booked == s.price(-5) && s.closed_trade_count() == trades
        && s.live_position_size() == side * left;
    if (ok && sold) {
        const auto got = s.closed_trade(3);
        ok = got.entry_id == "late" && got.exit_id == "X" && got.qty == 3 && got.exit_bar_index == 6
            && got.exit_price == s.price(row.sold);
    }
    if (ok) return true;
    std::cerr << (ready ? "FAIL " : "NOT COMPARED ") << row.name << side_name(side) << "expected X at "
              << s.price(row.sold) << ", then " << side * left << " held, got";
    s.print();
    return false;
}

template<class Rows>
bool check_all(const Rows& rows) {
    bool ok = true;
    for (const auto& row : rows)
        for (int side : {1, -1}) {
            try {
                if (!check(row, side)) ok = false;
            } catch (const std::exception& error) {
                std::cerr << "FAIL " << row.name << ": " << error.what() << '\n';
                ok = false;
            }
        }
    return ok;
}
} // namespace

int main() {
    const bool block = check_all(rows);
    const bool next_day = check_all(next_days);
    const bool birth = check_all(births);
    return block && next_day && birth ? 0 : 1;
}
