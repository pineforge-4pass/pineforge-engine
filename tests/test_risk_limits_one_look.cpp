// Derived from a recorded reading's shape (two risk limits reached at one look; rule 22, mark "Margin call waiting"); made-up prints
// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t day1 = 2'051'222'400'000; // 2035-01-01 00:00 UTC
constexpr std::int64_t day2 = day1 + 24 * 60 * 60'000;
constexpr std::int64_t bar_ms = 15 * 60'000;
constexpr Bar bars[] = {
    { 90, 110,  80, 100, 1, day1},
    {100, 120,  90, 100, 1, day1 + bar_ms},
    {100, 130,  90, 120, 1, day1 + 2 * bar_ms},
    {120, 130, 100, 110, 1, day1 + 3 * bar_ms},
    {110, 120,  90, 100, 1, day1 + 4 * bar_ms},
    {100, 120,  90, 110, 1, day1 + 5 * bar_ms},
    {110, 140, 100, 130, 1, day2},
    {120, 120, 120, 120, 1, day2 + bar_ms}, // Final exit print.
};

struct Book final : source::PineStrategyHost {
    Book() {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000'000;
        config.margin_long = config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 1'000'000;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_pine_risk_max_intraday_filled_orders(3);
        set_pine_risk_max_intraday_loss(1'500'000, false);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_order("P1", true, 1);
        if (i == 1) strategy_order("P2", false, 1);
        // The first two fees have posted. Opening two units is fill three.
        if (i == 2) strategy_order("P3", true, 2);
        if (i == 3) {
            after_close = signed_position_size();
            fills = broker_fill_event_seq_;
        }
        if (i == 6) strategy_order("Z", true, 1);
        if (i == 7 && signed_position_size() != 0)
            strategy_order("Fl", signed_position_size() < 0, std::abs(signed_position_size()));
    }

    double after_close = 0;
    std::uint64_t fills = 0;
};

struct Expected {
    const char* entry;
    const char* exit;
    int first, last, units;
    double buy, sell;
};

// Each fill carries its bar's opening time, even when it trades at the close.
constexpr Expected trades[] = {
    // P2 sells P1's one unit at the same close price: only the two fees are lost.
    {"P1", "P2", 0, 1, 1, bars[0].close, bars[1].close},
    // P3 buys two at the close. The one compulsory sale takes both at the next open.
    {"P3", "Close Position (Max number of filled orders in one day)", 2, 3, 2, bars[2].close, bars[3].open},
    // The daily block has lifted. Z buys one at the close and Fl sells it at the final print.
    {"Z", "Fl", 6, 7, 1, bars[6].close, bars[7].close},
};

// The daily loss alone (docs/order-machine.md, "Daily loss"). All numbers are
// made up. Every order costs 10 and the tick is 1.
enum class Mode { NextOpen, OnClose, AfterFills };

struct Closed {
    const char* entry;
    const char* exit;
    int units, bar;
    double from, to;
    bool is_long = true;
};

struct LossBook;

struct Case {
    const char* name;
    double limit;
    Mode mode;
    int slippage;
    std::vector<Bar> prices;
    void (*script)(LossBook& book, int bar);
    std::vector<Closed> closed;
    std::uint64_t fills; // orders that traded
    int held; // at the end
    int losing_days = 0; // strategy.risk.max_cons_loss_days, 0 for no such limit
};

struct LossBook final : source::PineStrategyHost {
    explicit LossBook(const Case& test) : script(test.script) {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000;
        config.margin_long = config.margin_short = 0;
        config.pyramiding = 3;
        config.slippage = test.slippage;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 10;
        config.process_orders_on_close = test.mode == Mode::OnClose;
        config.calc_on_order_fills = test.mode == Mode::AfterFills;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_pine_risk_max_intraday_loss(test.limit, false);
        if (test.losing_days) set_pine_risk_max_cons_loss_days(test.losing_days);
    }

    void on_source_bar(const Bar&) override { script(*this, pine_bar_index()); }
    std::uint64_t fills() const { return broker_fill_event_seq_; }

    void (*script)(LossBook& book, int bar);
};

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr auto by_limit = source::kIntradayLossComment;
constexpr auto by_close = "Close entry(s) order A";

constexpr Bar flat(std::int64_t day, int slot, double price) {
    return {price, price, price, price, 1, day + slot * bar_ms};
}

// Buys 4 at the first bar's close and sells 2 at the second one's.
void cut_half(LossBook& book, int bar) {
    if (bar == 0) book.strategy_order("held", true, 4);
    if (bar == 1) book.strategy_order("cut", false, 2);
}

// Two entries trade at the second bar's open. Its closing calculation can send
// a sale for the next open, then closes the first entry at once.
template<int second, int older>
void close_first(LossBook& book, int bar) {
    if (bar == 0) {
        book.strategy_entry("A", true, none, none, 1);
        book.strategy_entry("B", true, none, none, second);
    }
    if (bar != 1) return;
    if (older) book.strategy_order("older", false, older);
    book.strategy_close("A", "", none, none, true);
}

// A trades at the second bar's open and B, a stop, at the third one's. The
// calculation after B's fill calls C.
template<bool is_long>
void three_entries(LossBook& book, int bar) {
    if (bar == 0) {
        book.strategy_entry("A", is_long, none, none, 1);
        book.strategy_entry("B", is_long, none, is_long ? 102 : 98, 1);
    }
    if (bar == 2 && std::abs(book.live_position_size()) == 2)
        book.strategy_entry("C", is_long, none, none, 1);
}

// A trades at the first bar's close. At the second one's strategy.close ends units of it at once.
// The entry B, called beside it, trades with the other orders of that close.
template<bool is_long, int units, bool enters>
void close_at_once(LossBook& book, int bar) {
    if (bar == 0) book.strategy_entry("A", is_long, none, none, 4);
    if (bar != 1) return;
    book.strategy_close("A", "", units, none, true);
    if (enters) book.strategy_entry("B", is_long, none, none, 1);
}

const Case cases[] = {
    // Day 2 begins with a gain of 4 * 12 = 48. The look after A's last unit no longer sees the gain
    // and not yet the result, so 48 are lost there. Nothing is held at the look that follows, so the
    // limit sends no close, and B stays. Recorded on TradingView in this shape.
    {"all closed at once, then an entry at the same close, long", 40, Mode::OnClose, 0,
     {flat(day1, 0, 100), flat(day2, 0, 112), flat(day2, 1, 112), flat(day2, 2, 111)},
     close_at_once<true, 4, true>, {{"A", by_close, 4, 1, 100, 112}}, 3, 1},
    {"all closed at once, then an entry at the same close, short", 40, Mode::OnClose, 0,
     {flat(day1, 0, 100), flat(day2, 0, 88), flat(day2, 1, 88), flat(day2, 2, 89)},
     close_at_once<false, 4, true>, {{"A", by_close, 4, 1, 100, 88, false}}, 3, -1},

    // One unit's gain of 12 is lost at the look after it, and three are still held. The limit's close
    // is made there and trades with the other orders of this close. Recorded on TradingView for the
    // drawdown and the daily loss; the limit on filled orders follows the same rule.
    {"one closed at once, the limit takes the rest at that close, long", 11, Mode::OnClose, 0,
     {flat(day1, 0, 100), flat(day2, 0, 112), flat(day2, 1, 115)}, close_at_once<true, 1, false>,
     {{"A", by_close, 1, 1, 100, 112}, {"A", by_limit, 3, 1, 100, 112}}, 3, 0},
    {"one closed at once, the limit takes the rest at that close, short", 11, Mode::OnClose, 0,
     {flat(day1, 0, 100), flat(day2, 0, 88), flat(day2, 1, 85)}, close_at_once<false, 1, false>,
     {{"A", by_close, 1, 1, 100, 88, false}, {"A", by_limit, 3, 1, 100, 88, false}}, 3, 0},

    // The look after the cut sees a loss of 10. With the cut's own costs it is 20,
    // but the cut has traded at the close, so the close is no new price.
    {"cut at a close, then a new day", 17, Mode::OnClose, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day2, 0, 100)}, cut_half,
     {{"held", "cut", 2, 1, 100, 100}}, 2, 2},

    // The cut trades at 99, so the close at 100 is a new price with a loss of 26. The
    // limit's order trades at the next open. Derived from the rule, not recorded.
    {"cut at a close with slippage, then a new day", 17, Mode::OnClose, 1,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day2, 0, 100)}, cut_half,
     {{"held", "cut", 2, 1, 101, 99}, {"held", by_limit, 2, 2, 101, 99}}, 3, 0},

    // That day is a lost one, too. Both limits' closes trade at the next open, and the second one
    // turns the position. Recorded on TradingView for the drawdown, derived for this one.
    {"cut at a close with slippage on a lost day", 17, Mode::OnClose, 1,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day2, 0, 100)}, cut_half,
     {{"held", "cut", 2, 1, 101, 99}, {"held", by_limit, 2, 2, 101, 99}}, 4, -2, 1},

    // The same two in one day. The next open repeats the close.
    {"cut at a close with slippage, then the same day", 17, Mode::OnClose, 1,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day1, 2, 100), flat(day1, 3, 98)}, cut_half,
     {{"held", "cut", 2, 1, 101, 99}, {"held", by_limit, 2, 2, 101, 99}}, 3, 0},
    {"cut at a close, then the same day", 17, Mode::OnClose, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day1, 2, 100), flat(day1, 3, 98)}, cut_half,
     {{"held", "cut", 2, 1, 100, 100}, {"held", by_limit, 2, 3, 100, 98}}, 3, 0},

    // The look after the second sale sees the first one's costs, 18 in all. Without
    // that sale the loss at 102 is only 16.
    {"cut at a close, a smaller sale at the next open", 17, Mode::OnClose, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day1, 2, 102)},
     [](LossBook& book, int bar) {
         cut_half(book, bar);
         if (bar == 1) book.strategy_order("rest", false, 1, 102);
     },
     {{"held", "cut", 2, 1, 100, 100}, {"held", "rest", 1, 2, 100, 102},
      {"held", by_limit, 1, 2, 100, 102}}, 4, 0},

    // The first look sees 30, the second one 50.
    {"two sales at one price", 40, Mode::NextOpen, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day1, 2, 90)},
     [](LossBook& book, int bar) {
         if (bar == 0) book.strategy_order("held", true, 4);
         if (bar != 1) return;
         book.strategy_order("first", false, 2);
         book.strategy_order("second", false, 1);
     },
     {{"held", "first", 2, 2, 100, 90}, {"held", "second", 1, 2, 100, 90},
      {"held", by_limit, 1, 2, 100, 90}}, 4, 0},

    // The entry's own fee is over the limit. The loss is looked at again when the price changes.
    {"an entry's fee, the same price, then another one", 8, Mode::NextOpen, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day1, 2, 100), flat(day1, 3, 99)},
     [](LossBook& book, int bar) {
         if (bar == 0) book.strategy_order("held", true, 1);
     },
     {{"held", by_limit, 1, 3, 100, 99}}, 2, 0},

    // A stop buys 2 at 110 on the way up. The close at 90 reaches the limit, then the script
    // calls strategy.close_all there. That call makes no order, not even for the unit that
    // another waiting stop buys later in the day.
    {"strategy.close_all where the limit is reached", 25, Mode::NextOpen, 0,
     {flat(day1, 0, 100), {100, 112, 90, 90, 1, day1 + bar_ms},
      {90, 120, 90, 120, 1, day1 + 2 * bar_ms}, flat(day1, 3, 120)},
     [](LossBook& book, int bar) {
         if (bar == 0) {
             book.strategy_order("held", true, 2, none, 110);
             book.strategy_order("later", true, 1, none, 115);
         }
         if (bar == 1) book.strategy_close_all();
     },
     {{"held", by_limit, 2, 1, 110, 90}}, 3, 1},

    // The look after A's close sees both entry fees, 20 in all. A's closing fee makes it 30,
    // and the older sale's look sees that. With nothing left to sell the limit sends no order,
    // but it refuses the day's next call.
    {"first entry closed, the older sale takes the rest", 25, Mode::NextOpen, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day1, 2, 100), flat(day1, 3, 100)},
     [](LossBook& book, int bar) {
         close_first<2, 2>(book, bar);
         if (bar == 2) book.strategy_order("refused", true, 1);
     },
     {{"A", by_close, 1, 1, 100, 100}, {"B", "older", 2, 2, 100, 100}}, 4, 0},
    {"first entry closed, the older sale takes a part", 25, Mode::NextOpen, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day1, 2, 100)}, close_first<4, 2>,
     {{"A", by_close, 1, 1, 100, 100}, {"B", "older", 2, 2, 100, 100},
      {"B", by_limit, 2, 2, 100, 100}}, 5, 0},
    // Without the older sale only another price of the same day brings a look.
    {"first entry closed, then a new day", 25, Mode::NextOpen, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day2, 0, 100)}, close_first<2, 0>,
     {{"A", by_close, 1, 1, 100, 100}}, 3, 2},
    {"first entry closed, then another price", 25, Mode::NextOpen, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), flat(day1, 2, 99)}, close_first<2, 0>,
     {{"A", by_close, 1, 1, 100, 100}, {"B", by_limit, 2, 2, 100, 99}}, 4, 0},

    // B's look sees a loss of 8, its own fee makes it 18. The script calls C at that price and
    // the call is taken: it is refused only while the limit is reached, not as soon as the loss
    // is there. One order then closes all three. Recorded on TradingView in this shape.
    {"an entry called at the fill that crosses the limit, long", 15, Mode::AfterFills, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), {102, 104, 101, 102, 1, day1 + 2 * bar_ms}},
     three_entries<true>,
     {{"A", by_limit, 1, 2, 100, 101}, {"B", by_limit, 1, 2, 102, 101},
      {"C", by_limit, 1, 2, 102, 101}}, 4, 0},
    {"an entry called at the fill that crosses the limit, short", 15, Mode::AfterFills, 0,
     {flat(day1, 0, 100), flat(day1, 1, 100), {98, 99, 96, 98, 1, day1 + 2 * bar_ms}},
     three_entries<false>,
     {{"A", by_limit, 1, 2, 100, 99, false}, {"B", by_limit, 1, 2, 98, 99, false},
      {"C", by_limit, 1, 2, 98, 99, false}}, 4, 0},
};

bool check(const Case& test) {
    LossBook book(test);
    const int count = static_cast<int>(test.prices.size());
    book.run(test.prices.data(), count, "15", "15");
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != count) {
        std::cerr << "FAIL " << test.name << ": status " << book.last_run_status() << "/0, error '"
                  << book.last_error() << "'/'', bars " << book.script_bars_processed() << '/' << count
                  << "; trades NOT COMPARED\n";
        return false;
    }
    bool same = book.closed_trade_count() == test.closed.size() && book.fills() == test.fills
        && book.live_position_size() == test.held;
    int next = 0;
    for (const auto& want : test.closed) {
        if (!same) break;
        const auto got = book.get_trade(next++);
        const auto& exit = got.exit_comment.empty() ? got.exit_id : got.exit_comment;
        same = got.is_long == want.is_long && got.entry_id == want.entry && exit == want.exit
            && got.qty == want.units && got.exit_bar_index == want.bar
            && got.entry_price == want.from && got.exit_price == want.to;
    }
    if (same) return true;
    const auto print = [](bool is_long, const std::string& entry, const std::string& exit,
                          double units, int bar, double from, double to) {
        std::cerr << " [" << (is_long ? "long " : "short ") << units << ' ' << entry << " -> " << exit
                  << " on bar " << bar << ", " << from << " to " << to << ']';
    };
    std::cerr << "FAIL " << test.name << ": expected";
    for (const auto& want : test.closed)
        print(want.is_long, want.entry, want.exit, want.units, want.bar, want.from, want.to);
    std::cerr << ", fills " << test.fills << ", held " << test.held << "; got";
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto got = book.get_trade(i);
        print(got.is_long, got.entry_id, got.exit_comment.empty() ? got.exit_id : got.exit_comment,
              got.qty, got.exit_bar_index, got.entry_price, got.exit_price);
    }
    std::cerr << ", fills " << book.fills() << ", held " << book.live_position_size() << '\n';
    return false;
}
} // namespace

int main() {
    Book book;
    constexpr int count = std::size(bars);
    book.run(bars, count, "15", "15");
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != count) {
        std::cerr << "NOT COMPARED: status " << book.last_run_status() << "/0, error '"
                  << book.last_error() << "'/'', bars " << book.script_bars_processed() << '/' << count << '\n';
        return 1;
    }
    if (book.fills != 4 || book.after_close != 0 || book.trade_count() != 3 || book.live_position_size() != 0) {
        std::cerr << "FAIL: fills after P3 close " << book.fills << "/4, held " << book.after_close
                  << "/0, closed trades " << book.trade_count() << "/3, final held "
                  << book.live_position_size() << "/0; individual trades NOT COMPARED\n";
        return 1;
    }
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto t = book.get_trade(i);
        const auto& w = trades[i];
        const auto& exit = t.exit_comment.empty() ? t.exit_id : t.exit_comment;
        if (t.entry_id != w.entry || exit != w.exit || !t.is_long || t.qty != w.units
            || t.entry_time != bars[w.first].timestamp || t.exit_time != bars[w.last].timestamp
            || std::abs(t.entry_price - w.buy) > 1e-8 || std::abs(t.exit_price - w.sell) > 1e-8
            || t.commission != 2'000'000) {
            std::cerr << "FAIL trade " << i + 1 << ": entry " << t.entry_id << '/' << w.entry
                      << ", exit " << exit << '/' << w.exit << ", long " << t.is_long << "/1, units "
                      << t.qty << '/' << w.units << ", times " << t.entry_time << '/' << bars[w.first].timestamp
                      << ' ' << t.exit_time << '/' << bars[w.last].timestamp << ", prices "
                      << t.entry_price << '/' << w.buy << ' ' << t.exit_price << '/' << w.sell
                      << ", fees " << t.commission << "/2000000\n";
            return 1;
        }
    }
    bool ok = true;
    for (const auto& test : cases)
        if (!check(test)) ok = false;
    return ok ? 0 : 1;
}
