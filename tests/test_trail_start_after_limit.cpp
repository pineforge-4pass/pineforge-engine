// SPDX-License-Identifier: Apache-2.0
// The first time the price is at the start of a trail, the path has a halt: the account looks, and
// an order it sends then trades there. The halt is at the tick of the start, and there the trail
// sees the tick, everywhere else the chart's own price. An exit that a risk limit has left without
// an order is no different, so the limit's close trades at its start, too. Called under the limit,
// it takes the price there as a tick. If its lot opens under the limit, it first sees the price the
// lot was booked at. Each place has one halt. When an older lot of the same call leaves, the exit
// moves up into its place and finds the halt used if the price has been at the start while the older
// lot was there. Then a tick starts it nowhere, not at a later call either.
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
    // expectation corrected: 20 -> 8, because the path halts at the start of an exit without an order,
    // too, at the tick of a start beside one. Recorded on TradingView with other prices for the close
    // of the filled orders behind another limit, as in the row below.
    {"no order for X, its start is beside a tick", -10, true, "lot", 0, 40,
     {{"held", "lot", 10, 5}, {"lot", drawdown, 10, 8}}, 0, 7.25},
    {"no order for X, its start is beside a tick, two limits", -10, true, "lot", 2, 40,
     {{"held", "lot", 10, 5}, {"lot", count, 10, 8}}, 0, 7.25},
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
    double closed, sold; // the prices of the close and of X, 0 for the open of the bar after
    bool older = false;  // X was called for an older lot, too, which has used the halt and left
    bool rising = false; // these trades come only if the bar rises, there are none if it falls
};

constexpr NextDay next_days[] = {
    // Recorded on TradingView with other prices. The start of the trail brings a look at its own lot
    // alone, and there the kept close trades in front of X. Behind the older lot that look comes at
    // the extreme, by the chart's own price.
    {"next day, a tick, X with a limit that is passed", 12, true, 20, 12, 12},
    {"next day, beside a tick, an older lot has left", 11.75, false, 20, 20, 17, true},
    {"next day, beside a tick, an older lot has left, the extreme short of the start", 11.75, false, 11.5,
     none, none, true},
    // Derived: a lot that is alone still has its halt.
    {"next day, a tick", 12, false, 20, 12, 17},
    // expectation corrected: 20 -> 12 for a lot that is alone, because the path halts at the start of
    // an exit without an order, too, as recorded on TradingView. The 20 was recorded behind an older
    // lot, which the row above has now.
    {"next day, beside a tick", 11.75, false, 20, 12, 17},
    // expectation corrected: none -> 12 and the next open if the bar rises, because the halt of a lot
    // that is alone is still ahead, and there the tick counts, as recorded on TradingView: 111.5 is at
    // 112. 88.5 is at 89, which is short of the start.
    {"next day, beside a tick, the extreme half a tick short of it", 11.75, false, 11.5, 12, 0, false,
     true},
};

// The same first day, with three units of "old" at -2 in front of "late". X is for both. The next day
// three sales at 9 end "old" and are the limit of that day. X on "late" has no order and has moved up,
// so the close of the limit trades at the tick of its start.
struct NextLimit {
    const char* name;
    double start;  // of X's trail
    double closed; // the price of "late"
};

constexpr NextLimit next_limits[] = {
    // Derived.
    {"the limit of the next day, X has moved up, its start is beside a tick", 11.75, 12},
};

// The limit of the first day again, but X for three units is called before the order at -5 opens
// "late". The bar falls to -10, and the price stays there for the rest of the day. The next day's
// first bar rises to its best price and then falls to -20. X is born without an order, and its trail
// with a start of -7 is under way from -5, the price its lot was booked at. Only a better price gives
// X its order.
struct Birth {
    const char* name;
    int beyond;        // the ticks by which the price has to pass the order at -5
    double best;       // the next day's
    double sold;       // the price of X
    bool stop = false; // a stop at 5 opens "late" instead, and X's trail starts at 6
};

constexpr Birth births[] = {
    // Recorded on TradingView on 23 December 2026 with other prices. The price stands at -7 or -8
    // when the lot is booked at -5.
    {"born without an order, back to the booked price", 0, -5, none},
    {"born without an order, two ticks beyond, back to the booked price", 2, -5, none},
    {"born without an order, three ticks beyond, past the start", 3, -6, none},
    {"born without an order, three ticks beyond, a better price", 3, -4, -7},
    // Recorded, too: the limit has ended, no look has given X its order yet, and the better price
    // counts as the chart gives it. The stop at -7.4 goes to the next tick away. By the tick it would
    // be at -7.
    {"born without an order, a better price beside a tick", 0, -4.4, -8},
    // With two ticks of slippage the price stands at 5, short of the start, when the lot is booked at
    // 7, beyond it.
    {"born without an order by a stop with slippage, back to the booked price", 0, 7, none, true},
};

// The limit is reached on bar 1 and holds to the end of bar 5. X is for every lot and trails at a
// distance of 3. "late" opens on bar 3 with two units. On bar 5 the price goes to an extreme. Bar 6
// is the next day's first: there X is called again and gets its order, and on bar 7 the price is
// back at 0. X sells there if its trail has started before it had an order.
enum Event : unsigned {
    older_lot = 1 << 0,    // "old" opens on bar 2, and X is called there
    younger_lot = 1 << 1,  // "young" opens on bar 4
    sold_first = 1 << 2,   // "old" is closed before "late" opens
    unit_sold = 1 << 3,    // the oldest lot loses one unit on bar 4, behind the opening of "young"
    beside_x = 1 << 4,     // another order is called together with X
    each_close = 1 << 5,   // another order is called at the close of the bars 3 to 5
    cancels = 1 << 6,      // an id that nothing has is cancelled there
    x_again = 1 << 7,      // X is called again there
    other_start = 1 << 8,  // until the close of bar 4 X has another start
    units_back = 1 << 9,   // an older exit has all units of "late" until it is cancelled on bar 4
    unit_back = 1 << 10,   // or until it is called with one unit fewer there
    closes_there = 1 << 11, // bar 5 closes at its extreme
    called_there = 1 << 12, // X is called for the first time at the close of bar 5
    start_met = 1 << 13,   // bar 3 rises to 14, past the start, and then falls beyond bar 4's prices
};

// What can start the trail of X on the lots that are left. Once under way, it sees the chart's own
// prices.
enum Counts {
    the_tick,   // the halt at its start is ahead, and there the tick counts
    own_price,  // an older lot has used the halt: only the chart's own price, at a later call, too
    first_call, // X is called for the first time at the extreme: its best price is the tick there, too
};

struct Way {
    const char* name;
    unsigned events;
    Counts counts = the_tick;
};

constexpr Way ways[] = {
    // Recorded on TradingView with other prices.
    {"alone", 0},
    {"an order at each close", each_close},
    {"a cancel of nothing at each close", cancels},
    {"X again at each close", x_again},
    {"an order beside X", beside_x},
    {"an older lot that stays", older_lot},
    {"an older lot, closed before the lot opened", older_lot | sold_first},
    {"a cut of the lot itself", unit_sold},
    {"a younger lot", younger_lot},
    {"an older lot that stays and a younger one", older_lot | younger_lot},
    {"units come free, the older exit is cancelled", units_back},
    {"units come free, the older exit takes fewer", unit_back},
    {"an older lot left, its halt was used", older_lot | unit_sold | start_met, own_price},
    {"an older lot left, its halt was used, X again at the extreme",
     older_lot | unit_sold | start_met | x_again | closes_there, own_price},
    {"called at the extreme", closes_there | called_there, first_call},
    // Derived: only a lot that leaves gives its place away, and at a halt every trail sees the tick.
    {"older and younger lots, X with another start", older_lot | younger_lot | other_start},
    {"an older lot left, the halt is ahead", older_lot | unit_sold},
    {"an older lot left, the halt is ahead, two move up", older_lot | younger_lot | unit_sold},
    {"an older lot left, its halt was used, two move up",
     older_lot | younger_lot | unit_sold | start_met},
    {"an older lot left, X with another start", older_lot | unit_sold | other_start},
};

// Where X sells. A half counts on the tick above it. So an extreme of 11.5 is the tick 12 if the bar
// rises, and only the tick 11 if it falls.
struct Prices {
    double start, extreme;
    double after;      // the price of bar 6
    double sold[3][2]; // by what starts the trail, if the bar rises and if it falls
};

constexpr Prices prices[] = {
    // Recorded on TradingView with other prices.
    {11.75, 11.5, 0, {{0, none}, {none, none}, {0, none}}},
    {11.5, 11.5, 0, {{0, none}, {none, none}, {0, none}}},
    // Derived. In the second row the extreme is nearer to the tick, so it counts there both ways.
    {12, 11.5, 0, {{0, none}, {none, none}, {0, none}}},
    {11.75, 11.6, 0, {{0, 0}, {none, none}, {0, 0}}},
    // Recorded on TradingView with other prices. The best price found without an order stays when the
    // order comes. A trail under way before sees 14.6, and its stop at 11.6 goes to the next tick
    // away. Called at the extreme, X has the tick there, 15, and its stop is at 12.
    {11.75, 14.6, 13, {{11, 11}, {11, 11}, {12, 12}}},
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
    explicit Limited(int direction, int beyond = 0, int slippage = 0) : Book(direction) {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000;
        config.close_entries_rule_any = true;
        config.backtest_fill_limits_assumption = beyond;
        config.slippage = slippage;
        settle(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        set_pine_risk_max_intraday_filled_orders(3);
        for (int i = 0; i < n; ++i) flat(i, 0);
    }

    // An order for one unit under each id.
    void order(std::initializer_list<const char*> ids, bool with_the_bar, double limit = none) {
        for (const char* id : ids) strategy_order(id, is_long(with_the_bar), 1, limit);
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
    // Is this the trade behind those three, or the one at place i?
    bool closed(const char* lot, const char* by, int units, int bar, double ahead,
                std::size_t i = 3) const {
        if (closed_trade_count() <= i) return false;
        const auto got = closed_trade(i);
        return got.entry_id == lot && got.exit_id == by && got.qty == units && got.exit_bar_index == bar
            && got.exit_price == price(ahead);
    }

    static constexpr int n = 9;
    Bar bars[n];
};

struct Kept final : Limited {
    Kept(const NextDay& plan, int direction) : Limited(direction), row(plan) {}

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            order({"a", "b", "c"}, true);
            strategy_order("late", is_long(true), 10, price(-5));
            if (row.older) {
                strategy_order("old", is_long(true), 1, price(-2));
                strategy_order("drop", is_long(false), 1, none, price(-9));
            }
        }
        const int opened = row.older ? 3 : 2; // the bar of "late"
        if (bar == opened) strategy_close("late", "", 4);
        if (bar == 2 || bar == opened)
            strategy_exit("X", row.older ? "" : "late", row.passed ? price(-8) : none, none, none, 3,
                          price(row.start), none, "", 3);
    }

    const NextDay& row;
};

struct SecondLimit final : Limited {
    SecondLimit(const NextLimit& plan, int direction) : Limited(direction), start(plan.start) {}

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            order({"a", "b", "c"}, true);
            strategy_order("old", is_long(true), 3, price(-2));
            strategy_order("late", is_long(true), 10, price(-5));
            order({"d", "e", "f"}, false, price(9));
        }
        if (bar == 2 || bar == 3) strategy_exit("X", "", none, none, none, 3, price(start));
    }

    const double start; // of X's trail
};

struct Born final : Limited {
    Born(const Birth& plan, int direction)
        : Limited(direction, plan.beyond, plan.stop ? 2 : 0), stop(plan.stop) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 2) booked = open_trade_entry_price(0);
        if (pine_bar_index() != 0) return;
        order({"a", "b", "c"}, true);
        strategy_order("late", is_long(true), 10, stop ? none : price(-5), stop ? price(5) : none);
        strategy_exit("X", "late", none, none, none, 3, price(stop ? 6 : -7), none, "", 3);
    }

    const bool stop;
    double booked = none; // the price of "late"
};

struct Ways final : Limited {
    Ways(const Way& plan, double trail_start, int direction)
        : Limited(direction), way(plan), start(trail_start) {}

    bool with(unsigned events) const { return (way.events & events) != 0; }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            order({"a", "b", "c"}, true);
            strategy_order("late", is_long(true), 2, price(-5));
            if (with(older_lot)) strategy_order("old", is_long(true), 1, price(-2));
            if (with(younger_lot)) strategy_order("young", is_long(true), 1, price(-7));
            if (with(sold_first)) strategy_order("early", is_long(false), 1, none, price(-4));
            if (with(unit_sold)) strategy_order("drop", is_long(false), 1, none, price(-9));
        }
        if (bar == 3 && with(units_back | unit_back)) strategy_exit("all", "late", none, price(-60));

        const bool call = bar == 6 || (bar == 2 && with(older_lot)) || (bar == 3 && !with(called_there))
            || (bar == 4 && with(x_again | other_start)) || (bar == 5 && with(x_again | called_there));
        if (call)
            strategy_exit("X", "", none, none, none, 3,
                          price(bar < 4 && with(other_start) ? 13.75 : start));

        const bool day_goes_on = bar >= 3 && bar <= 5;
        if ((bar == 3 && with(beside_x)) || (day_goes_on && with(each_close)))
            strategy_order("other", is_long(true), 1, price(-50));
        if (day_goes_on && with(cancels)) strategy_cancel("nothing");
        if (bar == 4 && with(units_back)) strategy_cancel("all");
        if (bar == 4 && with(unit_back))
            strategy_exit("all", "late", none, price(-60), none, none, none, none, "", 1);
    }

    const Way& way;
    const double start; // of X's trail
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
    s.reach(2, row.older ? -3 : -6);
    if (row.older) {
        s.reach(3, 14);
        s.reach(3, -15);
    }
    s.reach(6, -1);
    s.reach(6, row.extreme);
    s.bars[6].close = s.price(10);
    if (!s.limit_reached() || (row.older && !s.closed("old", "drop", 1, 3, -9))) {
        std::cerr << "NOT COMPARED " << row.name << side_name(side)
                  << "a, b, c or the older lot did not end as expected, got";
        s.print();
        return false;
    }
    const bool none_here = row.rising && side < 0;
    const double close_at = none_here ? none : row.closed, x_at = none_here ? none : row.sold;
    double closed = none, sold = none;
    bool ok = true;
    for (std::size_t i = row.older ? 4 : 3; i < s.closed_trade_count(); ++i) {
        const auto got = s.closed_trade(i);
        const bool by_x = got.exit_id == "X";
        double& at = by_x ? sold : closed;
        ok &= std::isnan(at) && got.entry_id == "late" && got.entry_price == s.price(-5)
            && got.qty == (by_x ? 3 : 4) && got.exit_bar_index == (by_x && x_at == 0 ? 7 : 6);
        at = got.exit_price;
    }
    const auto same = [](double got, double want) {
        return got == want || (std::isnan(got) && std::isnan(want));
    };
    const int left = std::isnan(close_at) ? 10 : 10 - 4 - 3;
    if (ok && same(closed, s.price(close_at)) && same(sold, s.price(x_at))
        && s.live_position_size() == side * left) return true;
    std::cerr << "FAIL " << row.name << side_name(side) << "expected the close at " << s.price(close_at)
              << ", X at " << s.price(x_at) << ", then " << side * left << " held, got";
    s.print();
    return false;
}

bool check(const NextLimit& row, int side) {
    SecondLimit s(row, side);
    s.reach(2, -3);
    s.reach(3, -6);
    s.reach(6, -1);
    s.reach(6, 20);
    s.bars[6].close = s.price(10);
    if (!s.limit_reached() || !s.closed("old", "d", 1, 6, 9) || !s.closed("old", "e", 1, 6, 9, 4)
        || !s.closed("old", "f", 1, 6, 9, 5)) {
        std::cerr << "NOT COMPARED " << row.name << side_name(side)
                  << "a, b, c or the older lot did not end as expected, got";
        s.print();
        return false;
    }
    if (s.closed("late", count, 10, 6, row.closed, 6) && s.closed_trade_count() == 7
        && s.live_position_size() == 0) return true;
    std::cerr << "FAIL " << row.name << side_name(side) << "expected 10 late by " << count << " at "
              << s.price(row.closed) << " on bar 6, then 0 held, got";
    s.print();
    return false;
}

bool check(const Birth& row, int side) {
    Born s(row, side);
    if (row.stop) s.reach(2, 5);
    s.reach(2, -10);
    s.bars[2].close = s.price(-10);
    for (int bar = 3; bar < s.n; ++bar) s.flat(bar, bar < 7 ? -10 : -20);
    s.reach(6, row.best);
    s.reach(6, -20);
    s.bars[6].close = s.price(-20);

    const bool ready = s.limit_reached(), sold = !std::isnan(row.sold);
    const std::size_t trades = sold ? 4 : 3;
    const int left = sold ? 10 - 3 : 10;
    if (ready && s.booked == s.price(row.stop ? 7 : -5) && s.closed_trade_count() == trades
        && s.live_position_size() == side * left && (!sold || s.closed("late", "X", 3, 6, row.sold)))
        return true;
    std::cerr << (ready ? "FAIL " : "NOT COMPARED ") << row.name << side_name(side) << "expected X at "
              << s.price(row.sold) << ", then " << side * left << " held, got";
    s.print();
    return false;
}

bool check(const Way& way, const Prices& row, int side) {
    Ways s(way, row.start, side);
    s.reach(2, -3);
    if (s.with(start_met)) {
        s.reach(3, 14);
        s.reach(3, -15);
    }
    s.reach(3, -6);
    s.reach(4, -10);
    s.reach(5, row.extreme);
    s.bars[5].close = s.price(s.with(closes_there) ? row.extreme : row.after);
    s.flat(6, row.after);
    s.flat(7, row.after);
    s.reach(7, 0);
    s.bars[7].close = s.price(0);

    const bool older = s.with(older_lot), unit = s.with(sold_first | unit_sold);
    const auto told = [&](const char* what) -> std::ostream& {
        return std::cerr << what << ' ' << way.name << ", start " << row.start << ", extreme "
                         << row.extreme << side_name(side);
    };
    const int drop_bar = s.with(start_met) ? 3 : 4;
    bool ready = s.limit_reached();
    if (ready && unit)
        ready = s.with(sold_first) ? s.closed("old", "early", 1, 3, -4)
                                   : s.closed(older ? "old" : "late", "drop", 1, drop_bar, -9);
    if (!ready) {
        told("NOT COMPARED") << "a, b, c or the unit did not end as expected, got";
        s.print();
        return false;
    }
    const double at = row.sold[way.counts][side > 0 ? 0 : 1];
    const bool sold = !std::isnan(at);
    const int lots = 1 + (older && !unit) + s.with(younger_lot);
    const int units = lots + 1 - (unit && !older); // "late" has two
    const int left = !sold ? units : s.with(unit_back) ? 1 : 0;
    const std::size_t before = unit ? 4 : 3;
    const std::size_t trades = before + static_cast<std::size_t>(sold ? lots : 0);
    bool ok = s.closed_trade_count() == trades && s.live_position_size() == side * left;
    for (std::size_t i = before; ok && i < trades; ++i) {
        const auto got = s.closed_trade(i);
        ok = got.exit_id == "X" && got.exit_bar_index == 7 && got.exit_price == s.price(at);
    }
    if (ok) return true;
    told("FAIL") << "expected ";
    if (sold) std::cerr << lots << " lots sold by X at " << s.price(at) << " on bar 7, ";
    std::cerr << side * left << " held, got";
    s.print();
    return false;
}

// Each row in both directions, with what else a check takes.
template<class Rows, class... With>
bool check_all(const Rows& rows, const With&... with) {
    bool ok = true;
    for (const auto& row : rows)
        for (int side : {1, -1}) {
            try {
                if (!check(row, with..., side)) ok = false;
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
    const bool next_limit = check_all(next_limits);
    const bool birth = check_all(births);
    bool each_way = true;
    for (const auto& row : prices) each_way &= check_all(ways, row);
    return block && next_day && next_limit && birth && each_way ? 0 : 1;
}
