// docs/order-machine.md, "Risk limits": "A fill that ends units asks for the drawdown when all its
// lots are booked, before the exits of the lot it opens are made: a drawdown it has reached gives
// them no order. The count of filled orders is noted last, behind them: the new lot's exits have
// their orders and trade on the rest of the way." The prices, the sizes and the money are our own.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr auto drawdown = source::kMaxDrawdownComment;
constexpr auto count = "Close Position (Max number of filled orders in one day)";

// A price is told by how far it lies from 100 against the lot "first": 5 is 95 if that lot is long,
// 105 if it is short.
struct Closed {
    const char* entry;
    const char* exit;
    int units;
    double at;
};

// "first" has ten units from 100. At 5 "turn" ends them with a loss of 50 and opens five units on the
// other side, with an exit of its own, the limit "X". That bar goes from 100 to 10 and back to 8.
struct Row {
    const char* name;
    double amount; // the drawdown that is the limit, 0 for none
    int fills;     // the filled orders of a day, 0 for no limit
    int units;     // that the exit takes
    double limit;
    std::vector<Closed> trades;
};

const Row rows[] = {
    // 50 is more than 40. The exit gets no order, and the limit takes the lot at the bar's extreme.
    {"drawdown, exit on the rest of the way", 40, 0, 5, 8,
     {{"first", "turn", 10, 5}, {"turn", drawdown, 5, 10}}},
    {"drawdown, exit at the turn's own price", 40, 0, 5, 5,
     {{"first", "turn", 10, 5}, {"turn", drawdown, 5, 10}}},

    // 50 is less than 51.
    {"loss just below the drawdown", 51, 0, 5, 8,
     {{"first", "turn", 10, 5}, {"turn", "X", 5, 8}}},

    // The turn is the day's second filled order. The exit has its order already and takes three
    // units on the way, the limit the other two at the extreme.
    {"last filled order of the day", 0, 2, 3, 8,
     {{"first", "turn", 10, 5}, {"turn", "X", 3, 8}, {"turn", count, 2, 10}}},

    // The drawdown comes before the exit and leaves it without an order. The count comes last and
    // signs the close.
    {"both at one fill", 40, 2, 5, 8,
     {{"first", "turn", 10, 5}, {"turn", count, 5, 10}}},
};

struct Strategy final : source::PineStrategyHost {
    Strategy(const Row& plan, int direction) : row(plan), side(direction) {
        configure_pine_strategy({});
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_pointvalue(1);
        if (row.amount) set_pine_risk_max_drawdown(row.amount, false);
        if (row.fills) set_pine_risk_max_intraday_filled_orders(row.fills);
    }

    double price(double against) const { return 100 - side * against; }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("first", side > 0, none, none, 10);
        if (pine_bar_index() == 1) {
            strategy_entry("turn", side < 0, none, price(5), 5);
            strategy_exit("X", "turn", price(row.limit), none, none, none, none, none, "", row.units);
        }
    }

    const Row& row;
    const int side; // of "first": 1 for long, -1 for short
};

bool check(const Row& row, int side) {
    Strategy s(row, side);
    const double far = s.price(10), last = s.price(8);
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 60'000},
        {100, 100, 100, 100, 1, 120'000},
        {100, std::max(100.0, far), std::min(100.0, far), last, 1, 180'000},
        {last, last, last, last, 1, 240'000},
    };
    s.run(bars, 4, "1", "1");
    const auto label = [&]() -> std::ostream& {
        return std::cerr << row.name << (side > 0 ? ", first long" : ", first short");
    };
    const auto& wanted = row.trades;
    if (s.last_run_status() || !s.last_error().empty() || s.closed_trade_count() != wanted.size()
        || s.live_position_size()) {
        label() << " NOT COMPARED: expected status 0, no error, " << wanted.size()
                << " trades and nothing left, got " << s.last_run_status() << " '" << s.last_error()
                << "', " << s.closed_trade_count() << " and " << s.live_position_size() << '\n';
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        const auto& want = wanted[i];
        const auto got = s.closed_trade(i);
        const bool first = i == 0; // "turn" lies on the other side and entered at 5
        if (got.is_long == (first == (side > 0)) && got.entry_id == want.entry && got.exit_id == want.exit
            && got.qty == want.units && got.entry_price == s.price(first ? 0 : 5)
            && got.exit_price == s.price(want.at) && got.exit_bar_index == 2) continue;
        label() << " FAIL trade " << i << ": expected " << want.units << ' ' << want.entry << " by "
                << want.exit << " on bar 2@" << s.price(want.at) << ", got "
                << (got.is_long ? "long " : "short ") << got.qty << ' ' << got.entry_id << '@'
                << got.entry_price << " by " << got.exit_id << " on bar " << got.exit_bar_index << '@'
                << got.exit_price << '\n';
        ok = false;
    }
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (int side : {1, -1}) ok &= check(row, side);
    return ok ? 0 : 1;
}
