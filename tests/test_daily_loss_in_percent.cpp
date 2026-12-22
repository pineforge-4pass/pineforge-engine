// SPDX-License-Identifier: Apache-2.0
// The daily loss limit in percent is a level of the equity, the one in cash a drop from the
// baseline. The baseline is the equity at the day's first look, after the fills of its open.
// Reached in percent when the equity is not above baseline * (1 - percent / 100), in cash when
// baseline - equity >= amount, on a day whose baseline is above zero. Both are asked at the same
// looks: at the day's first one, held or not; at one at a halt with another price than the last
// look or fill had, while units are held; and after every lot of a fill, before that lot's own
// result and fee have posted.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

// Prices are ticks in favour of the first position, counted from 10,000. One tick and one unit
// are worth 1, so every sum below is whole. The capital is 1,000.
struct Ticks {
    int day;
    double open, best, worst, close;
};

constexpr Ticks day1(double price) { return {1, price, price, price, price}; }
constexpr Ticks day2(double price) { return {2, price, price, price, price}; }
constexpr Ticks day3(double price) { return {3, price, price, price, price}; }

// A market order, called at the bar's close. Units below zero are for the other side.
struct Order {
    int bar;
    const char* id;
    int units;
};

// Units below zero were held on the other side.
struct Closed {
    const char* exit;
    int units;
    int bar;
    double price;
};

struct Result {
    std::vector<Closed> trades;
    int held;            // at the end
    std::uint64_t fills; // orders that traded
};

struct Case {
    const char* name;
    double percent, cash;
    std::vector<Ticks> bars;
    std::vector<Order> orders;
    Result in_percent, in_cash; // with that limit alone
    double fee = 0;             // for each unit of a fill
    double point_value = 1;
    bool cash_first = false; // with both limits set, the one reached first acts
};

struct Book final : source::PineStrategyHost {
    Book(const Case& test, double percent, double cash, int side, bool after_fills)
        : test_(test), side_(side) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = test.fee;
        config.calc_on_order_fills = after_fills;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(test.point_value);
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("qty_step", 1);
        if (percent > 0) set_pine_risk_max_intraday_loss(percent, true);
        if (cash > 0) set_pine_risk_max_intraday_loss(cash, false);
    }

    double price(double ticks) const { return 10'000 + side_ * ticks; }
    std::uint64_t fills() const { return broker_fill_event_seq_; }

    // No order is called on a bar with a fill, so a calculation after fills calls none twice.
    void on_source_bar(const Bar&) override {
        for (const auto& order : test_.orders) {
            if (order.bar != pine_bar_index()) continue;
            strategy_order(order.id, (order.units > 0) == (side_ > 0), std::abs(order.units));
            ++calls;
        }
    }

    std::size_t calls = 0;

private:
    const Case& test_;
    const int side_;
};

enum class Limits { Percent, Cash, Both };

bool check(const Case& test, Limits limits, int side, bool after_fills) {
    constexpr std::int64_t day = 86'400'000, monday = 20'003;
    const bool by_cash = limits == Limits::Cash || (limits == Limits::Both && test.cash_first);
    const Result& want = by_cash ? test.in_cash : test.in_percent;
    Book book(test, limits == Limits::Cash ? 0 : test.percent,
              limits == Limits::Percent ? 0 : test.cash, side, after_fills);
    std::vector<Bar> bars;
    for (const auto& t : test.bars) {
        const double best = book.price(t.best), worst = book.price(t.worst);
        const auto slot = static_cast<std::int64_t>(bars.size());
        bars.push_back({book.price(t.open), std::max(best, worst), std::min(best, worst),
                        book.price(t.close), 1, (monday + t.day) * day + slot * 900'000});
    }
    const int count = static_cast<int>(bars.size());
    book.run(bars.data(), count, "15", "15");

    const auto is_long = [side](int units) { return (units > 0) == (side > 0); };
    bool same = !book.last_run_status() && book.last_error().empty()
        && book.script_bars_processed() == count && book.calls == test.orders.size()
        && book.closed_trade_count() == want.trades.size() && book.fills() == want.fills
        && book.live_position_size() == side * want.held;
    int next = 0;
    for (const auto& trade : want.trades) {
        if (!same) break;
        const auto got = book.get_trade(next++);
        same = got.exit_id == trade.exit && got.is_long == is_long(trade.units)
            && got.qty == std::abs(trade.units) && got.exit_bar_index == trade.bar
            && got.exit_price == book.price(trade.price);
    }
    if (same) return true;

    const auto print = [](const std::string& exit, bool held_long, double units, int bar,
                          double at) {
        std::cerr << " [" << (held_long ? "long " : "short ") << units << " by " << exit
                  << " on bar " << bar << " at " << at << ']';
    };
    std::cerr << "FAIL " << test.name << (side > 0 ? ", long, " : ", short, ")
              << (limits == Limits::Both ? "both limits" : by_cash ? "in cash" : "in percent")
              << (after_fills ? ", calculated after fills too" : "") << ": expected status 0, "
              << count << " bars, " << test.orders.size() << " calls, " << want.fills
              << " fills, held " << side * want.held;
    for (const auto& trade : want.trades)
        print(trade.exit, is_long(trade.units), std::abs(trade.units), trade.bar,
              book.price(trade.price));
    std::cerr << "; got status " << book.last_run_status() << ", error '" << book.last_error()
              << "', " << book.script_bars_processed() << " bars, " << book.calls << " calls, "
              << book.fills() << " fills, held " << book.live_position_size();
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto got = book.get_trade(i);
        print(got.exit_id, got.is_long, got.qty, got.exit_bar_index, got.exit_price);
    }
    std::cerr << '\n';
    return false;
}

constexpr auto by_limit = source::kIntradayLossComment;

const Case cases[] = {
    // Recorded on TradingView for days that begin at or below zero. Here 100 units lose 10 each
    // overnight, so the second day begins at 0, and 0 is not above 0 * 0.9. In cash nothing is
    // reached on such a day: two ticks more take 200, and both later orders trade.
    {"a day that begins at zero, with units held", 10, 100,
     {day1(0), day1(0), day2(-10), day2(-12), day2(-12), day3(-12), day3(-12)},
     {{0, "held", 100}, {3, "again", 1}, {5, "next", 1}},
     {{{by_limit, 100, 2, -10}}, 0, 2},
     {{}, 102, 3}},

    // The same loss, but the units have gone at the first day's end. Their last look saw 1,000,
    // not the result.
    {"a day that begins at zero, with nothing held", 10, 100,
     {day1(0), day1(0), day1(0), day1(-10), day2(-10), day2(-10)},
     {{0, "held", 100}, {2, "end", -100}, {4, "next", 1}},
     {{{"end", 100, 3, -10}}, 0, 2},
     {{{"end", 100, 3, -10}}, 1, 3}},

    // The same, below zero: 1,000 - 100 * 12 = -200 is not above -200 * 0.9 = -180. In cash the
    // day goes on, 100 * 8 = 800 down from there. With the unit bought at -20 the third day begins
    // at 1,000 + 20 = 1,020, above zero, and the next tick takes 101 from the 101 units.
    {"a day that begins below zero, then one above", 10, 100,
     {day1(0), day1(0), day2(-12), day2(-20), day2(-20), day3(0), day3(-1), day3(-1), day3(-1)},
     {{0, "held", 100}, {3, "again", 1}, {7, "next", 1}},
     {{{by_limit, 100, 2, -12}}, 0, 2},
     {{{by_limit, 100, 6, -1}, {by_limit, 1, 6, -1}}, 0, 3}},

    // Recorded on TradingView. The largest double is just below 2^1024, about 1.8e308. The two
    // fees of 1e308 and the gain of 2 * 4 * 2^1022 are above it, and infinity less infinity is
    // not a number. It is above no level, also on the next day. In cash nothing is reached.
    {"an equity that is not a number", 10, 100,
     {day1(0), day1(0), day1(4), day1(4), day1(4), day2(4), day2(4)},
     {{0, "held", 2}, {3, "again", 1}, {5, "next", 1}},
     {{{by_limit, 2, 2, 4}}, 0, 2},
     {{}, 4, 3}, 1e308, 0x1p1022},

    // Recorded on TradingView in percent. Each order costs 10. While the unit is held the equity
    // is 990, above 985, and the look after its last fill doesn't see the second fee. That leaves
    // 980, which is not above 985 and is down 20, but the next price finds nothing held, so the
    // next call trades. The look after its fill sees the 980: the limit closes the unit in the
    // same bar, and the later call is refused. The next day begins at 960.
    {"a last lot that passes the limit", 1.5, 15,
     {day1(0), day1(0), day1(0), day1(0), day1(1), day1(1), day1(1), day1(1), day2(1), day2(1)},
     {{0, "lost", 1}, {2, "end", -1}, {4, "again", 1}, {6, "other", -1}, {8, "next", 1}},
     {{{"end", 1, 3, 0}, {by_limit, 1, 5, 1}}, 1, 5},
     {{{"end", 1, 3, 0}, {by_limit, 1, 5, 1}}, 1, 5}, 10},

    // Recorded on TradingView in cash. The second day begins at 1,000 + 10 * 20 = 1,200. One fill
    // closes the 10 units and opens 10 on the other side. The look after the closed lot doesn't
    // see its 200 yet, so it finds 1,000: down 200, and not above 1,080. The limit closes the new
    // units in the same bar, and the later call is refused.
    {"a gain above the limit, turned in one fill", 10, 100,
     {day1(0), day1(0), day2(20), day2(20), day2(20), day2(20)},
     {{0, "held", 10}, {2, "turn", -20}, {4, "again", 1}},
     {{{"turn", 10, 3, 20}, {by_limit, -10, 3, 20}}, 0, 3},
     {{{"turn", 10, 3, 20}, {by_limit, -10, 3, 20}}, 0, 3}},

    // Only the worst price of the third bar takes 10 * 10 = 100. The next day begins at 900.
    {"units held, then a new day", 10, 100,
     {day1(0), day1(0), {1, 0, 5, -10, 0}, day1(0), day2(0), day2(0)},
     {{0, "held", 10}, {3, "again", 1}, {4, "next", 1}},
     {{{by_limit, 10, 2, -10}}, 1, 3},
     {{{by_limit, 10, 2, -10}}, 1, 3}},

    // 5 percent and 50 in cash are reached at 10 * 5, 10 percent and 100 in cash at 10 * 10.
    {"percent before cash", 5, 100,
     {day1(0), day1(0), day1(-4), day1(-5), day1(-10)}, {{0, "held", 10}},
     {{{by_limit, 10, 3, -5}}, 0, 2},
     {{{by_limit, 10, 4, -10}}, 0, 2}},
    {"cash before percent", 10, 50,
     {day1(0), day1(0), day1(-4), day1(-5), day1(-10)}, {{0, "held", 10}},
     {{{by_limit, 10, 4, -10}}, 0, 2},
     {{{by_limit, 10, 3, -5}}, 0, 2}, 0, 1, true},

    // The day begins at 1,000. 150 percent is a level of -500: -200 is above it, 1,000 - 100 * 15
    // is not.
    {"an equity that falls below zero", 150, 1'500,
     {day1(0), day1(0), day1(-12), day1(-15)}, {{0, "held", 100}},
     {{{by_limit, 100, 3, -15}}, 0, 2},
     {{{by_limit, 100, 3, -15}}, 0, 2}},
};
} // namespace

int main() {
    bool ok = true;
    for (const auto& test : cases) {
        for (const auto limits : {Limits::Percent, Limits::Cash, Limits::Both}) {
            for (const int side : {1, -1}) {
                for (const bool after_fills : {false, true}) {
                    try {
                        if (!check(test, limits, side, after_fills)) ok = false;
                    } catch (const std::exception& error) {
                        std::cerr << "FAIL " << test.name << (side > 0 ? ", long: " : ", short: ")
                                  << error.what() << "; trades NOT COMPARED\n";
                        ok = false;
                    }
                }
            }
        }
    }
    return ok ? 0 : 1;
}
