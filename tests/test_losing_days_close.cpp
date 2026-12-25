// SPDX-License-Identifier: Apache-2.0
// The end of the last losing day closes the position the way every other risk limit does: with one
// order for all that is held, which puts the exits of all lots to sleep, trades at the next opening
// and keeps margin calls out from then on (docs/order-machine.md, rule 22). All prices are made up.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t first_day = 2'051'222'400'000; // 2035-01-01 00:00 UTC
constexpr std::int64_t day = 24 * 60 * 60'000LL;
constexpr std::int64_t quarter = 15 * 60'000LL;

constexpr auto by_limit = "Close Position (Max consecutive loss days)";
constexpr auto by_drawdown = "Close Position (Max Drawdown)";
constexpr auto by_all = "Close position order";
constexpr auto by_margin = "Margin call";

// Every price is a number of ticks in favour of the first order, counted from 100: up for a long
// and down for a short.
struct Prices {
    int day, slot, open, best, worst, close;
};

struct Closed {
    const char* entry;
    const char* exit;
    int units, bar, price;
};

struct Book;

struct Row {
    const char* name;
    bool any; // close_entries_rule = "ANY", otherwise "FIFO"
    double capital, margin, fee;
    bool on_close;   // process_orders_on_close
    int losing_days; // 0 for no such limit
    std::vector<Prices> prices;
    void (*script)(Book& book, int bar);
    std::vector<Closed> closed;
    std::uint64_t fills; // orders that traded
    int held;            // at the end, below zero on the other side
    double drawdown = 0; // the most that may be lost, 0 for no such limit
};

struct Book final : source::PineStrategyHost {
    Book(const Row& row, int direction) : side(direction), script(row.script) {
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.margin_long = config.margin_short = row.margin;
        config.pyramiding = 2;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = row.fee;
        config.process_orders_on_close = row.on_close;
        config.close_entries_rule_any = row.any;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("qty_step", 1);
        if (row.losing_days) set_pine_risk_max_cons_loss_days(row.losing_days);
        if (row.drawdown > 0) set_pine_risk_max_drawdown(row.drawdown, false);
    }

    double price(int ticks) const { return 100 + side * ticks; }
    void enter(const char* id, int units) { strategy_entry(id, side > 0, none, none, units); }
    void order(const char* id, int units, double stop = none) {
        strategy_order(id, side > 0, units, none, stop);
    }
    void on_source_bar(const Bar&) override { script(*this, pine_bar_index()); }
    std::uint64_t fills() const { return broker_fill_event_seq_; }

    const int side;
    void (*script)(Book& book, int bar);
};

// A and B, or A alone, trade at the open of the first day's last bar, which ends 10 ticks lower.
// There the script closes them.
template<bool all, bool alone = false>
void close_on_the_lost_day(Book& book, int bar) {
    if (bar == 0) {
        book.enter("A", 3);
        if (!alone) book.enter("B", 2);
    }
    if (bar != 1) return;
    if (all) book.strategy_close_all();
    else book.strategy_close("A");
}
const std::vector<Prices> lost_day = {
    {0, 0, 0, 0, 0, 0}, {0, 1, 0, 0, -10, -10}, {1, 0, -10, -10, -10, -10}, {1, 1, -10, -10, -10, -10}};

// Orders trade at the close here. The last fill of the lost day ends a unit, so it asks for the
// drawdown and finds it.
void cut_at_the_last_close(Book& book, int bar) {
    if (bar == 0) {
        book.order("A", 3);
        book.order("B", 2);
    }
    if (bar == 1) book.strategy_order("cut", book.side < 0, 1);
}

// A unit at each close of the first day. The fees of 5 and 5 leave 198 for a value of 200, so the
// look behind the second one calls a unit of every lot.
void one_unit_at_each_close(Book& book, int bar) {
    if (bar == 0) book.enter("A", 1);
    if (bar == 1) book.enter("B", 1);
}
const std::vector<Prices> flat_days = {
    {0, 0, 0, 0, 0, 0}, {0, 1, 0, 0, 0, 0}, {1, 0, 0, 0, 0, 0}, {1, 1, 0, 0, 0, 0}};

// A loses a tick on the first day. W waits since then and buys 20 units on the second one, at 5.
// At -30 they have lost 700 of 1,199. The 499 left are less than half of their value.
void waits_behind_the_limit(Book& book, int bar) {
    if (bar != 0) return;
    book.order("A", 1);
    book.order("W", 20, book.price(5));
}
const std::vector<Prices> fall_behind_the_limit = {
    {0, 0, 0, 0, 0, 0}, {0, 1, 0, 0, -1, -1}, {1, 0, -1, 6, -1, 6}, {1, 1, 6, 6, -30, -30},
    {1, 2, -30, -30, -30, -30}};

// Two days are lost when a call lowers the limit from three to two. That day itself ends higher.
void lowered_to_the_count(Book& book, int bar) {
    if (bar == 0) book.order("A", 1);
    if (bar != 3) return;
    book.set_pine_risk_max_cons_loss_days(2);
    book.order("refused", 1);
}
const std::vector<Prices> two_lost_days = {
    {0, 0, 0, 0, 0, 0}, {0, 1, 0, 0, -1, -1}, {1, 0, -2, -2, -2, -2}, {2, 0, -2, 1, -2, 1},
    {3, 0, 1, 1, 1, 1}, {3, 1, 1, 1, 1, 1}};

const Row rows[] = {
    // Recorded on TradingView in these three shapes. Under "ANY" a close of the script is an exit
    // on each lot and sleeps: one order takes all. Under "FIFO" it is an order of its own that
    // trades first. The limit's order keeps its size and turns the position.
    {"strategy.close_all on the lost day, ANY", true, 100'000, 0, 0, false, 1, lost_day,
     close_on_the_lost_day<true>, {{"A", by_limit, 3, 2, -10}, {"B", by_limit, 2, 2, -10}}, 3, 0},
    {"strategy.close on the lost day, ANY", true, 100'000, 0, 0, false, 1, lost_day,
     close_on_the_lost_day<false>, {{"A", by_limit, 3, 2, -10}, {"B", by_limit, 2, 2, -10}}, 3, 0},
    {"strategy.close_all on the lost day, FIFO", false, 100'000, 0, 0, false, 1, lost_day,
     close_on_the_lost_day<true>, {{"A", by_all, 3, 2, -10}, {"B", by_all, 2, 2, -10}}, 4, -5},

    // Derived from the first two. The script's close takes the only lot whole, so its calls leave
    // nothing for the limit's order to close. That one takes the lot all the same, and the exit on
    // it sleeps. Version 1.16.0 was flat behind that opening, too.
    {"strategy.close_all of the only lot on the lost day, ANY", true, 100'000, 0, 0, false, 1, lost_day,
     close_on_the_lost_day<true, true>, {{"A", by_limit, 3, 2, -10}}, 2, 0},
    {"strategy.close of the only lot on the lost day, ANY", true, 100'000, 0, 0, false, 1, lost_day,
     close_on_the_lost_day<false, true>, {{"A", by_limit, 3, 2, -10}}, 2, 0},

    // Recorded on TradingView in this shape. The drawdown's close still waits when the day ends as
    // the last losing one. Under both rules the two trade at one opening, each for the 4 units held
    // when it was made. The second one turns the position.
    {"the drawdown's close waits at the end of the lost day, FIFO", false, 100'000, 0, 0, true, 1,
     lost_day, cut_at_the_last_close,
     {{"A", "cut", 1, 1, -10}, {"A", by_drawdown, 2, 2, -10}, {"B", by_drawdown, 2, 2, -10}}, 5, -4, 1},
    {"the drawdown's close waits at the end of the lost day, ANY", true, 100'000, 0, 0, true, 1,
     lost_day, cut_at_the_last_close,
     {{"A", "cut", 1, 1, -10}, {"A", by_drawdown, 2, 2, -10}, {"B", by_drawdown, 2, 2, -10}}, 5, -4, 1},

    // A margin call that waits at the end of that day is such an exit, too. Derived from the page,
    // not recorded. Without the limit it trades at the same opening.
    {"a waiting margin call on the lost day, ANY", true, 208, 100, 5, true, 1, flat_days,
     one_unit_at_each_close, {{"A", by_limit, 1, 2, 0}, {"B", by_limit, 1, 2, 0}}, 3, 0},
    {"a waiting margin call and no limit, ANY", true, 208, 100, 5, true, 0, flat_days,
     one_unit_at_each_close, {{"A", by_margin, 1, 2, 0}, {"B", by_margin, 1, 2, 0}}, 4, 0},

    // Recorded on TradingView in this shape: no margin call trades behind the limit, however
    // little money is left. What a waiting order opens there stays.
    {"too little money behind the limit, FIFO", false, 1'200, 50, 0, false, 1, fall_behind_the_limit,
     waits_behind_the_limit, {{"A", by_limit, 1, 2, -1}}, 3, 20},
    {"too little money behind the limit, ANY", true, 1'200, 50, 0, false, 1, fall_behind_the_limit,
     waits_behind_the_limit, {{"A", by_limit, 1, 2, -1}}, 3, 20},

    // Derived: the lowered limit refuses calls at once. The end of the day finds it reached, though
    // that day has won, and closes what is held.
    {"a limit lowered to the days lost", false, 100'000, 0, 0, false, 3, two_lost_days,
     lowered_to_the_count, {{"A", by_limit, 1, 4, 1}}, 2, 0},
};

const std::string& exit_of(const Trade& trade) {
    return trade.exit_comment.empty() ? trade.exit_id : trade.exit_comment;
}

bool check(const Row& row, int side) {
    Book book(row, side);
    std::vector<Bar> bars;
    for (const auto& p : row.prices)
        bars.push_back({book.price(p.open), std::max(book.price(p.best), book.price(p.worst)),
                        std::min(book.price(p.best), book.price(p.worst)), book.price(p.close), 1,
                        first_day + p.day * day + p.slot * quarter});
    const int count = static_cast<int>(bars.size());
    book.run(bars.data(), count, "15", "15");
    const std::string name = std::string(row.name) + (side > 0 ? ", long" : ", short");
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != count) {
        std::cerr << "NOT COMPARED " << name << ": status " << book.last_run_status() << "/0, error '"
                  << book.last_error() << "'/'', bars " << book.script_bars_processed() << '/' << count << '\n';
        return false;
    }
    bool same = book.closed_trade_count() == row.closed.size() && book.fills() == row.fills
        && book.live_position_size() == side * row.held;
    for (std::size_t i = 0; same && i < row.closed.size(); ++i) {
        const auto& want = row.closed[i];
        const auto got = book.get_trade(static_cast<int>(i));
        same = got.is_long == (side > 0) && got.entry_id == want.entry && exit_of(got) == want.exit
            && got.qty == want.units && got.exit_bar_index == want.bar
            && got.exit_price == book.price(want.price);
    }
    if (same) return true;
    std::cerr << "FAIL " << name << ": expected";
    for (const auto& want : row.closed)
        std::cerr << " [" << want.units << ' ' << want.entry << " -> " << want.exit << " on bar "
                  << want.bar << " at " << book.price(want.price) << ']';
    std::cerr << ", fills " << row.fills << ", held " << side * row.held << "; got";
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto got = book.get_trade(i);
        std::cerr << " [" << (got.is_long ? "long " : "short ") << got.qty << ' ' << got.entry_id
                  << " -> " << exit_of(got) << " on bar " << got.exit_bar_index << " at "
                  << got.exit_price << ']';
    }
    std::cerr << ", fills " << book.fills() << ", held " << book.live_position_size() << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        for (const int side : {1, -1}) {
            try {
                if (!check(row, side)) ok = false;
            } catch (const std::exception& error) {
                std::cerr << "NOT COMPARED " << row.name << ": " << error.what() << '\n';
                ok = false;
            }
        }
    }
    return ok ? 0 : 1;
}
