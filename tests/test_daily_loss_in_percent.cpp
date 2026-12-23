// SPDX-License-Identifier: Apache-2.0
// The daily loss is measured from the baseline, the equity at the day's first look, after the
// fills of its open. The limit in percent is reached unless less than baseline * (percent / 100)
// is lost, the one in cash when baseline - equity >= amount, on a day whose baseline is above
// zero. Both are asked at the same looks: at the day's first one, held or not; at one at a halt
// with another price than the last look or fill had, while the position isn't zero; and after every
// lot of a fill, before that lot's own result and fee have posted.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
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
    // Recorded on TradingView in percent, for days that begin at or below zero. Here 100 units
    // lose 10 each overnight, so the second day begins at 0, and a loss of 0 is not less than
    // 0 * 0.1. What a limit in cash does on a day that begins at exactly zero is not recorded, so
    // this case and the next one set none: two ticks more take 200, and both later orders trade.
    {"a day that begins at zero, with units held", 10, 0,
     {day1(0), day1(0), day2(-10), day2(-12), day2(-12), day3(-12), day3(-12)},
     {{0, "held", 100}, {3, "again", 1}, {5, "next", 1}},
     {{{by_limit, 100, 2, -10}}, 0, 2},
     {{}, 102, 3}},

    // The same loss, but the units have gone at the first day's end. Their last look saw 1,000,
    // not the result.
    {"a day that begins at zero, with nothing held", 10, 0,
     {day1(0), day1(0), day1(0), day1(-10), day2(-10), day2(-10)},
     {{0, "held", 100}, {2, "end", -100}, {4, "next", 1}},
     {{{"end", 100, 3, -10}}, 0, 2},
     {{{"end", 100, 3, -10}}, 1, 3}},

    // The same, below zero: the day begins at 1,000 - 100 * 12 = -200, and a loss of 0 is not less
    // than -200 * 0.1 = -20. In cash, recorded as well, the day goes on, 100 * 8 = 800 down from
    // there. With the unit bought at -20 the third day begins at 1,000 + 20 = 1,020, above zero,
    // and the next tick takes 101 from the 101 units.
    {"a day that begins below zero, then one above", 10, 100,
     {day1(0), day1(0), day2(-12), day2(-20), day2(-20), day3(0), day3(-1), day3(-1), day3(-1)},
     {{0, "held", 100}, {3, "again", 1}, {7, "next", 1}},
     {{{by_limit, 100, 2, -12}}, 0, 2},
     {{{by_limit, 100, 6, -1}, {by_limit, 1, 6, -1}}, 0, 3}},

    // Recorded on TradingView. The largest double is just below 2^1024, about 1.8e308. The two
    // fees of 1e308 and the gain of 2 * 4 * 2^1022 are above it, and infinity less infinity is
    // not a number. Such a loss is not less than the share, also on the next day. In cash nothing
    // is reached.
    {"an equity that is not a number", 10, 100,
     {day1(0), day1(0), day1(4), day1(4), day1(4), day2(4), day2(4)},
     {{0, "held", 2}, {3, "again", 1}, {5, "next", 1}},
     {{{by_limit, 2, 2, 4}}, 0, 2},
     {{}, 4, 3}, 1e308, 0x1p1022},

    // Recorded on TradingView in percent. Each order costs 10. While the unit is held the equity
    // is 990, down 10 of 15, and the look after its last fill doesn't see the second fee. That
    // leaves 980, down 20, but the next price finds nothing held, so the next call trades. The look
    // after its fill sees the 980: the limit closes the unit in the same bar, and the later call is
    // refused. The next day begins at 960.
    {"a last lot that passes the limit", 1.5, 15,
     {day1(0), day1(0), day1(0), day1(0), day1(1), day1(1), day1(1), day1(1), day2(1), day2(1)},
     {{0, "lost", 1}, {2, "end", -1}, {4, "again", 1}, {6, "other", -1}, {8, "next", 1}},
     {{{"end", 1, 3, 0}, {by_limit, 1, 5, 1}}, 1, 5},
     {{{"end", 1, 3, 0}, {by_limit, 1, 5, 1}}, 1, 5}, 10},

    // Recorded on TradingView in cash. The second day begins at 1,000 + 10 * 20 = 1,200. One fill
    // closes the 10 units and opens 10 on the other side. The look after the closed lot doesn't
    // see its 200 yet, so it finds 1,000: down 200, and 10 percent are 120. The limit closes the
    // new units in the same bar, and the later call is refused.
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

    // The day begins at 1,000, and 150 percent of that are 1,500: 100 * 12 is less, 100 * 15 is
    // not.
    {"an equity that falls below zero", 150, 1'500,
     {day1(0), day1(0), day1(-12), day1(-15)}, {{0, "held", 100}},
     {{{by_limit, 100, 3, -15}}, 0, 2},
     {{{by_limit, 100, 3, -15}}, 0, 2}},
};

// Open lots that add up to nothing. An entry above the limit on the position opens units below zero,
// and one on the barred side sells just what is held then. With that sale more is lost than the
// limit takes. But no new price asks for it while the position is zero, so the next purchase trades.
// The look behind its fill finds the loss, and the limit sells these units in the same bar. Recorded
// on TradingView in three runs, from their first trade to their last. Both runs here are made up
// after them, and the first one has all settings of one of the three.
struct Recorded {
    const char* name;
    const char *type, *zone, *session;
    std::int64_t begin;
    double step, margin_long, margin_short;
    double fee; // in percent
    int slippage;
    bool on_close, after_fills;
    double loss, most; // the limits: of the day, in percent, and on the position
    std::vector<std::array<int, 4>> bars; // in ticks of 0.01
    void (*calls)(source::PineStrategyHost& book, int bar);
    const char* trades; // the closed ones with their profits, then the units of each open one
};

constexpr std::array<int, 4> flat(int ticks) { return {ticks, ticks, ticks, ticks}; }

const Recorded recorded[] = {
    // The limit is at 1,500. S books a loss of 1,719.88 at the open of bar 3. B is called behind it.
    {"at the next open", "stock", "America/New_York", "0930-1600:23456", 1'748'871'000'000, 1, 50, 40,
     0.02, 12, false, false, 0.15, 4'000,
     {flat(10'000), flat(10'000), flat(10'000), flat(9'985), flat(9'980), flat(9'980)},
     [](source::PineStrategyHost& book, int bar) {
         constexpr double none = std::numeric_limits<double>::quiet_NaN();
         if (bar == 0) book.strategy_order("P", true, 6'000);
         if (bar == 1) book.strategy_entry("A", true, none, none, 1'000);  // 4,000 - 6,000 units
         if (bar == 2) book.strategy_entry("S", false, none, none, 1'000); // sells 4,000
         if (bar == 3) book.strategy_order("B", true, 1'000);
     },
     "P 4000 in 1 at 10012, out 3 at 9973 by S: -1719.88; "
     "P 1000 in 1 at 10012, out 4 at 9968 by the limit: -479.96; open 1000 -2000 1000"},

    // The limit is at 424.90, and the two fees of T's sale are 431.46. P waits since bar 1.
    {"at the close, calculated after fills too", "crypto", "Etc/UTC", "24x7", 1'748'822'400'000, 0.0001,
     0, 0, 0.075, 0, true, true, 0.04249, 70,
     {flat(410'915), flat(410'915), flat(410'915), {410'793, 410'800, 410'719, 410'800}},
     [](source::PineStrategyHost& book, int bar) {
         constexpr double none = std::numeric_limits<double>::quiet_NaN();
         if (bar == 0) book.strategy_order("A", true, 106);
         if (bar == 1) book.strategy_order("P", true, 18, 4'107.73);
         if (bar != 2) return;
         book.strategy_entry("A", true, none, none, 44); // 70 - 106 units
         book.strategy_entry("T", false);                // sells 70
     },
     "A 70 in 0 at 410915, out 2 at 410915 by T: -431.461; "
     "A 18 in 0 at 410915, out 3 at 410719 by the limit: -146.201; open 18 -36 18"},
};

struct RecordedBook final : source::PineStrategyHost {
    explicit RecordedBook(const Recorded& run) : run_(run) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = 6;
        config.default_qty_type = static_cast<int>(QtyType::CASH);
        config.default_qty_value = 90'000;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = run.fee;
        config.slippage = run.slippage;
        config.process_orders_on_close = run.on_close;
        config.calc_on_order_fills = run.after_fills;
        config.backtest_fill_limits_assumption = 2;
        config.close_entries_rule_any = true;
        config.margin_long = run.margin_long;
        config.margin_short = run.margin_short;
        configure_pine_strategy(config);
        set_pine_risk_max_intraday_loss(run.loss, true);
        set_pine_risk_direction(source::EntryLongOnly);
        set_pine_risk_max_position_size(run.most);
    }

    // Only the first calculation of a bar calls anything.
    void on_source_bar(const Bar&) override {
        if (std::exchange(bar_, pine_bar_index()) != pine_bar_index()) run_.calls(*this, bar_);
    }

    std::string trades() const {
        std::ostringstream text;
        for (int i = 0; i < trade_count(); ++i) {
            const auto trade = get_trade(i);
            text << trade.entry_id << ' ' << trade.qty << " in " << trade.entry_bar_index << " at "
                 << std::lround(trade.entry_price * 100) << ", out " << trade.exit_bar_index << " at "
                 << std::lround(trade.exit_price * 100) << " by "
                 << (trade.exit_id == by_limit ? "the limit" : trade.exit_id) << ": " << trade.pnl << "; ";
        }
        text << "open";
        for (int i = 0; i < position_entry_count_; ++i) text << ' ' << open_trade_size(i);
        return text.str();
    }

private:
    const Recorded& run_;
    int bar_ = -1;
};

bool check(const Recorded& run) {
    SymInfo symbol; // a tick is 0.01 and a point worth 1
    symbol.type = run.type;
    symbol.timezone = run.zone;
    symbol.session = run.session;
    symbol.qty_step = run.step;
    std::vector<Bar> bars;
    for (const auto& [open, high, low, close] : run.bars)
        bars.push_back({open / 100.0, high / 100.0, low / 100.0, close / 100.0, 1,
                        run.begin + static_cast<std::int64_t>(bars.size()) * 900'000});
    RecordedBook book(run);
    book.run(bars.data(), static_cast<int>(bars.size()), "15", "15", InputsMap{}, symbol);
    const auto got = book.trades();
    if (!book.last_run_status() && book.last_error().empty() && got == run.trades) return true;
    std::cerr << "FAIL lots that add up to nothing, " << run.name << "\n  expected: " << run.trades
              << "\n  got:      " << got << "\n  status " << book.last_run_status() << "/0, error '"
              << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& run : recorded)
        if (!check(run)) ok = false;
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
