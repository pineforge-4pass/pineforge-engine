// SPDX-License-Identifier: Apache-2.0
// With close_entries_rule = "ANY", a margin call that falls due while a risk limit holds takes its
// number and its units of the lot, but makes no order. Nothing is made up for when the limit ends:
// an order comes with a new call, and of the market exits on the lot the last one with units sells.
// The units asked and kept and the sales by the calls 4 and 3 are recorded on TradingView. The
// prices and the money are made up to give the same units.
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <exception>
#include <iostream>
#include <iterator>
#include <limits>
#include <string_view>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t four_hours = 4 * 60 * 60'000LL;
constexpr std::int64_t first_bar = 20'000LL * 6 * four_hours; // six bars make a day

// A unit pays 2.50 when it is bought and when it is sold. Three single units are bought and sold at
// 99, which leaves 1,515 - 15 = 1,500. Then the lot of 30 opens at 100 and pays 75. At a price p
// the equity is 1,425 + 30 * (p - 100), and half of the value, 15 * p, is required. Missing are
// 1,575 - 15 * p, or 3,150 / p - 30 units at p / 2 each. A call asks for four times the whole
// units of that. While the limit holds:
//   100 on bar 2                               1.50 ->  4, call 0 keeps 4
//    97 on bar 2, low, close and after it      2.47 ->  8, the calls 1, 2 and 3 keep 8 each
//    89 on bar 3                               5.39 -> 20, call 4 keeps 2, all that is left
// strategy.close_all on bar 3 has no unit left to keep. At 109 and at 110 nothing is missing.
//
// After the limit, call 4 sells 2 at 110. The equity is then 1,440 + 28 * (p - 100), and 14 * p is
// required. At 93 on bar 8, 58 are missing, 1.25 units. The new call finds all units kept, and
// call 3 sells its 8. The 20 units left need 930 at 93 and have 1,224.
//
// In one row a close of the script for all 30 comes on bar 2, behind the calls 0 to 2. It takes the ten units that they
// have left, so the calls 3 and 4 find none. They stay on the lot without a unit, and when the script lowers its close
// to 3 on the next bar, call 3 gets the other 7 (recorded). After the limit the script's look at the lot gives them all
// their orders, and the last one with units, call 3, sells its 7 at 110. The 23 left need 1,069.50 at 93 and have more.
// Red before: the two calls were forgotten, and the script's close sold its 3.
//
// Without a limit, call 0 sells 4 at 100. The equity is then 1,415 + 26 * (p - 100), and 13 * p is
// required: at 97 nothing is missing, at 89 28 are. That is less than a unit, so call 1 sells one.
//
// With "FIFO" no unit is kept for a call. But "every look at which money is missing ... takes the
// next number, made or not" (docs/order-machine.md, rule 21), so the calls 0 to 4 are the same five
// looks. If the script leaves the lot open after the limit, 180 are missing at 93 on bar 8, 3.87
// units, and call 5 sells 12.
struct Prices { double open, high, low, close; };
constexpr Prices prices[] = {
    {99, 99, 99, 99},
    {99, 99, 99, 99},
    {99, 100, 97, 97},
    {110, 110, 89, 110},
    {110, 110, 110, 110},
    {110, 110, 110, 110},
    {110, 110, 109, 110}, // the first bar of the next day
    {110, 110, 110, 110},
    {110, 110, 93, 110},
    {110, 110, 110, 110},
};

enum class Limit { None, FillsPerDay, LossPerDay, Drawdown };

struct Sale {
    std::string_view id;
    int units = 0, price = 0;
};

struct Row {
    const char* name;
    bool any; // close_entries_rule = "ANY", otherwise "FIFO"
    Limit limit;
    int held;      // at the end
    Sale sales[3]; // from the lot of 30, in order
    bool left = false; // open by the script on the second day
    bool lowers = false; // the script closes the lot in front of the later calls and lowers that close
};

constexpr std::string_view close_all = "Close position order";
constexpr Row rows[] = {
    // The three single units reach the limit, and its order sells them.
    {"three orders a day", true, Limit::FillsPerDay, 20,
     {{"Margin call 4", 2, 110}, {"Margin call 3", 8, 93}}},
    {"three orders a day, a close that the script lowers", true, Limit::FillsPerDay, 23,
     {{"Margin call 3", 7, 110}}, false, true},
    // The same. On the next day the loss at 109 reaches the limit again, for the lot.
    {"loss of the day", true, Limit::LossPerDay, 0, {{source::kIntradayLossComment, 30, 109}}},
    // The sale of the three units reaches the limit, which holds to the end.
    {"drawdown", true, Limit::Drawdown, 30, {}},
    {"no limit", true, Limit::None, 0,
     {{"Margin call 0", 4, 100}, {"Margin call 1", 1, 89}, {close_all, 25, 110}}},
    // Under FIFO the account makes no call while the limit holds, so nothing is kept for one.
    {"three orders a day, FIFO", false, Limit::FillsPerDay, 0, {{close_all, 30, 110}}},
    // Red before the change: that call had the number 0.
    {"three orders a day, FIFO, left open", false, Limit::FillsPerDay, 18, {{"Margin call 5", 12, 93}}, true},
    {"loss of the day, FIFO", false, Limit::LossPerDay, 0, {{source::kIntradayLossComment, 30, 109}}},
    {"drawdown, FIFO", false, Limit::Drawdown, 30, {}},
};

struct Book final : source::PineStrategyHost {
    const bool left, lowers;

    explicit Book(const Row& row) : left(row.left), lowers(row.lowers) {
        source::PineStrategyConfig config;
        config.initial_capital = 1515;
        config.margin_long = 50;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 2.5;
        config.close_entries_rule_any = row.any;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        if (row.limit == Limit::FillsPerDay) set_pine_risk_max_intraday_filled_orders(3);
        // The third unit is bought with the fees of the first two, 5, paid.
        if (row.limit == Limit::LossPerDay) set_pine_risk_max_intraday_loss(4, false);
        if (row.limit == Limit::Drawdown) set_pine_risk_max_drawdown(10, false);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            // First, while all the money is free: 1,515 pay for 30 units up to 101.
            strategy_order("lot", true, 30, none, 100);
            for (const char* id : {"first", "second", "third"}) strategy_order(id, true, 1);
        }
        if (lowers) {
            // One written close, called twice.
            if (bar == 2 || bar == 3) strategy_close("lot", "", bar == 2 ? 30 : 3, none, false, /*callsite_token=*/1);
            if (bar == 7) strategy_cancel("unknown"); // brings a look at the lot
            return;
        }
        if (bar == 1 || bar == 3 || (bar == 7 && !left)) strategy_close_all();
    }
};

void print(const Book& book) {
    for (int i = 0; i < book.stream_order_actions_len(); ++i) {
        const auto a = book.stream_order_action_at(i);
        std::cerr << "  bar " << a.bar_index << (a.is_entry ? " opens " : " closes ") << a.quantity
                  << " at " << a.price << ", " << a.order_id << '\n';
    }
}

bool check(const Row& row) {
    Book book(row);
    constexpr int count = std::size(prices);
    Bar bars[count];
    for (int i = 0; i < count; ++i)
        bars[i] = {prices[i].open, prices[i].high, prices[i].low, prices[i].close, 1,
                   first_bar + i * four_hours};
    // Only a stream names the order of a sale.
    bool fed = book.stream_begin(bars, 1, "240", "240");
    for (int i = 1; fed && i < count; ++i) fed = book.stream_push_bar(bars[i]);
    fed = fed && book.stream_end();

    const int actions = book.stream_order_actions_len();
    constexpr int opening = 6; // after the three single units are bought and sold
    const auto lot = actions > opening ? book.stream_order_action_at(opening) : StreamOrderAction{};
    if (!fed || !book.last_error().empty() || !lot.is_entry || lot.order_id != "lot"
        || lot.quantity != 30 || lot.price != 100) {
        std::cerr << "NOT COMPARED " << row.name << ": fed " << fed << ", error '"
                  << book.last_error() << "', no lot of 30 bought at 100 as action "
                  << opening + 1 << " of " << actions << '\n';
        print(book);
        return false;
    }
    int next = opening + 1;
    bool ok = book.live_position_size() == row.held;
    for (const auto& sale : row.sales) {
        if (sale.id.empty()) break;
        const auto a = next < actions ? book.stream_order_action_at(next) : StreamOrderAction{};
        ok &= !a.is_entry && a.order_id == sale.id && a.quantity == sale.units
            && a.price == sale.price;
        ++next;
    }
    if (ok && next == actions) return true;
    std::cerr << "FAIL " << row.name << ": expected of the lot";
    for (const auto& sale : row.sales)
        if (!sale.id.empty())
            std::cerr << ' ' << sale.units << " sold at " << sale.price << " by " << sale.id << ',';
    std::cerr << ' ' << row.held << " held, got " << book.live_position_size() << " held after\n";
    print(book);
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        try {
            if (!check(row)) ok = false;
        } catch (const std::exception& error) {
            std::cerr << "NOT COMPARED " << row.name << ": " << error.what() << '\n';
            ok = false;
        }
    }
    return ok ? 0 : 1;
}
