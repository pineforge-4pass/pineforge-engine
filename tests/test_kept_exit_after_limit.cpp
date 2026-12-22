// SPDX-License-Identifier: Apache-2.0
// While a risk limit holds, strategy.exit takes its units of the lot but gets no order. After the
// limit the exit gets its order at the next look at its lot, whatever brings the look: a call of
// any exit on the lot, a cancel or a cut. A fill that leaves the lot alone brings none.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t four_hours = 4 * 60 * 60'000LL;
constexpr std::int64_t first_bar = 20'000LL * 6 * four_hours; // six bars make a day

enum class Limit { LossPerDay, Drawdown, FillsPerDay };
enum class Action { None, SameExit, OtherExit, Cancel, Cut, Close, Entry };

// The limit is reached on day 1, and its order ends the first position. Then a waiting entry opens
// the lot of 5 units, and the exit X is called for 2 of them. Its price is already passed, so it
// trades as soon as it has an order. The action comes at the end of the first bar of day 2.
struct Row {
    const char* name;
    Limit limit;
    Action action;
    bool early; // X is called before the limit is reached, while the entry still waits
    int held;   // two bars after the action
    int sold;   // by X
};

constexpr Row rows[] = {
    // Recorded on TradingView, long and short, under both closing rules, with X as a limit and as
    // a stop.
    {"nothing", Limit::LossPerDay, Action::None, false, 5, 0},
    {"X again", Limit::LossPerDay, Action::SameExit, false, 5 - 2, 2},
    {"another exit, its price far away", Limit::LossPerDay, Action::OtherExit, false, 5 - 2, 2},
    {"a cancel of an unknown id", Limit::LossPerDay, Action::Cancel, false, 5 - 2, 2},
    {"an order cuts one unit", Limit::LossPerDay, Action::Cut, false, 5 - 1 - 2, 2},
    {"strategy.close of one unit", Limit::LossPerDay, Action::Close, false, 5 - 1 - 2, 2},
    {"a cancel of an unknown id, X called before the limit", Limit::LossPerDay, Action::Cancel,
     true, 5 - 2, 2},
    {"an entry of one unit beside the lot", Limit::LossPerDay, Action::Entry, false, 5 + 1, 0},

    // Derived: a drawdown blocks to the end of the run, so no look gives X an order.
    {"drawdown, X again", Limit::Drawdown, Action::SameExit, false, 5, 0},
    {"drawdown, another exit", Limit::Drawdown, Action::OtherExit, false, 5, 0},
    {"drawdown, a cancel of an unknown id", Limit::Drawdown, Action::Cancel, false, 5, 0},
    {"drawdown, strategy.close of one unit", Limit::Drawdown, Action::Close, false, 5, 0},

    // Derived: the count starts anew on day 2. The order of X is the first there, and two are
    // allowed.
    {"filled orders, X again", Limit::FillsPerDay, Action::SameExit, false, 5 - 2, 2},
    {"filled orders, a cancel of an unknown id", Limit::FillsPerDay, Action::Cancel, false, 5 - 2,
     2},
};

struct Case {
    const Row& row;
    bool is_long, any, stop; // close_entries_rule = "ANY", X as a stop
};

std::ostream& operator<<(std::ostream& out, const Case& test) {
    return out << test.row.name << (test.is_long ? ", long" : ", short")
               << (test.any ? ", ANY" : ", FIFO") << (test.stop ? ", stop" : ", limit");
}

class Book final : public source::PineStrategyHost {
public:
    explicit Book(const Case& test) : test_(test) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = 2;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 10; // the 100 units pay 1,000 when they are opened
        config.close_entries_rule_any = test.any;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        switch (test.row.limit) {
        case Limit::LossPerDay: set_pine_risk_max_intraday_loss(500, false); break;
        case Limit::Drawdown: set_pine_risk_max_drawdown(500, false); break;
        case Limit::FillsPerDay: set_pine_risk_max_intraday_filled_orders(2); break;
        }
    }

    // Ticks in favour of the lot, counted from 100.
    double price(int ticks) const { return 100 + (test_.is_long ? ticks : -ticks); }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        const auto& row = test_.row;
        if (bar == 0) {
            strategy_order("large", test_.is_long, 100);
            strategy_entry("lot", test_.is_long, price(-5), none, 5);
        }
        // The drawdown is counted when units end. For the count this is the second order.
        if (bar == 1 && row.limit != Limit::LossPerDay) strategy_order("part", !test_.is_long, 1);
        if (bar == (row.early ? 0 : 2)) call_x();
        if (bar != 6) return;
        before = live_position_size();
        switch (row.action) {
        case Action::None: break;
        case Action::SameExit: call_x(); break;
        case Action::OtherExit: call_exit("Y", price(50), none, 1); break;
        case Action::Cancel: strategy_cancel("unknown"); break;
        case Action::Cut: strategy_order("cut", !test_.is_long, 1); break;
        case Action::Close: strategy_close("lot", "", 1); break;
        case Action::Entry: strategy_entry("next", test_.is_long, none, none, 1); break;
        }
    }

    double before = 0; // held when the action comes

private:
    void call_exit(const char* id, double limit, double stop, double units) {
        strategy_exit(id, "lot", limit, stop, none, none, none, none, "", units);
    }
    void call_x() {
        if (test_.stop) call_exit("X", none, price(10), 2);
        else call_exit("X", price(-10), none, 2);
    }

    const Case& test_;
};

const char* order_of(Limit limit) {
    switch (limit) {
    case Limit::LossPerDay: return source::kIntradayLossComment;
    case Limit::Drawdown: return source::kMaxDrawdownComment;
    case Limit::FillsPerDay: break;
    }
    return "Close Position (Max number of filled orders in one day)";
}

bool check(const Case& test) {
    Book book(test);
    constexpr int count = 9; // day 2 begins with bar 6
    Bar bars[count];
    for (int i = 0; i < count; ++i)
        bars[i] = {100, 100, 100, 100, 1, first_bar + i * four_hours};
    const auto reach = [&](Bar& bar, int ticks) {
        bar.high = std::max(bar.high, book.price(ticks));
        bar.low = std::min(bar.low, book.price(ticks));
    };
    reach(bars[1], -2); // the loss of the day is looked at when the price changes
    reach(bars[2], -6); // the waiting entry opens the lot at -5

    book.run(bars, count, "240", "240");
    const bool ran = !book.last_run_status() && book.last_error().empty()
        && book.script_bars_processed() == count;
    const int side = test.is_long ? 1 : -1;
    // The loss of the day needs no second order. The others end one of the 100 units first.
    const int part = test.row.limit == Limit::LossPerDay ? 0 : 1;
    const auto ended = ran && book.trade_count() > part ? book.get_trade(part) : Trade{};
    if (ended.entry_id != "large" || ended.exit_id != order_of(test.row.limit)
        || ended.qty != 100 - part || ended.exit_bar_index != 1 + part
        || book.before != side * 5) {
        std::cerr << "NOT COMPARED " << test << ": status " << book.last_run_status()
                  << ", error '" << book.last_error() << "', bars "
                  << book.script_bars_processed() << '/' << count << ", trade " << part + 1
                  << " of " << book.trade_count() << ": " << ended.qty << " of '"
                  << ended.entry_id << "' closed by '" << ended.exit_id << "' on "
                  << ended.exit_bar_index << ", held before the action " << book.before << '\n';
        return false;
    }
    double sold = 0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto trade = book.get_trade(i);
        if (trade.exit_id == "X") sold += trade.qty;
    }
    if (book.live_position_size() == side * test.row.held && sold == test.row.sold) return true;
    std::cerr << "FAIL " << test << ": expected " << side * test.row.held << " held and "
              << test.row.sold << " closed by X, got " << book.live_position_size() << " held and "
              << sold << " closed\n";
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const bool is_long : {true, false})
            for (const bool any : {false, true})
                for (const bool stop : {false, true}) {
                    const Case test{row, is_long, any, stop};
                    try {
                        if (!check(test)) ok = false;
                    } catch (const std::exception& error) {
                        std::cerr << "NOT COMPARED " << test << ": " << error.what() << '\n';
                        ok = false;
                    }
                }
    return ok ? 0 : 1;
}
