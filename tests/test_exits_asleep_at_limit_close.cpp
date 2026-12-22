// SPDX-License-Identifier: Apache-2.0
// The order of a risk limit is made at the look at which the limit is reached. Like every close it
// puts the exits of all lots to sleep. So an older exit whose price is reached where this order
// trades doesn't trade, whatever the script calls in between.
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;
using source::OrderLink;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t day = 24 * 60 * 60'000LL;

enum class Call { None, Close, SameExit, FarExit, OtherExit };

// L holds 100 units. Its exit X has a stop for 30 of them, 5 ticks against L. Eight market orders
// of 1 unit fill at the next open, and the script calculates there.
struct Row {
    const char* name;
    Call call; // in the calculation at the open
    int fills; // filled orders allowed per day, 0 for no limit
};

constexpr Row rows[] = {
    // Recorded on TradingView, long and short, under both closing rules, with the path's next halt
    // at the price of X.
    {"nothing", Call::None, 8},
    {"strategy.close of L", Call::Close, 8},
    {"X again, the same stop", Call::SameExit, 8},
    {"X again, a stop far away", Call::FarExit, 8},
    {"another exit, its stop far away", Call::OtherExit, 8},
    // Derived: without a limit X trades its 30 units.
    {"no limit", Call::None, 0},
};

struct Case {
    const Row& row;
    bool is_long, any; // close_entries_rule = "ANY"
    bool apart;        // the chart opens at another price than its first smaller bar
};

std::ostream& operator<<(std::ostream& out, const Case& test) {
    return out << test.row.name << (test.is_long ? ", long" : ", short")
               << (test.any ? ", ANY" : ", FIFO") << (test.apart ? ", two opens" : ", one open");
}

struct Strategy final : source::PineStrategyHost {
    OrderLink link{*this};

    explicit Strategy(const Case& test) {
        syminfo_.tickerid = "paper:spindle";
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        config_.initial_capital = initial_capital_ = 1'000'000;
        reset_run_state();
        NativeBeginArgs args{};
        args.bar_magnifier = true;
        scheduler_.capture_begin(args);
        config_.calc_on_order_fills = true;
        config_.close_entries_rule_any = test.any;
        link.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    using PineStrategyHost::signed_position_size;
};

bool check(const Case& test) {
    Strategy s(test);
    const int side = test.is_long ? 1 : -1;
    // Ticks in favour of L, counted from 100.
    const auto price = [side](int ticks) { return 100.0 + side * ticks; };
    const auto piece = [&](int open, int best, int worst, int close) {
        return OrderLink::Piece{price(open), std::max(price(best), price(worst)),
                                std::min(price(best), price(worst)), price(close)};
    };
    const auto call_exit = [&](const char* id, int units, int stop) {
        OrderLink::Exit exit{};
        exit.id = id;
        exit.from_entry = "L";
        exit.percent = 100;
        exit.qty = units;
        exit.stop = price(stop);
        exit.limit = exit.profit = exit.loss = none;
        exit.trail_price = exit.trail_points = exit.trail_offset = none;
        s.link.exit(exit);
    };

    s.link.bar({100, 100, 100, 100, day, 0, 0}, [&](const OrderLink::Piece&, bool closing) {
        if (!closing) return;
        if (test.row.fills) s.link.most_fills_per_day(test.row.fills);
        s.link.order("L", test.is_long, none, none, 100, {}, {}, 0);
    });
    s.link.bar({100, 100, 100, 100, 2 * day, 1, 1}, [&](const OrderLink::Piece&, bool closing) {
        if (!closing) return;
        call_exit("X", 30, -5);
        for (int i = 1; i <= 8; ++i)
            s.link.order("N" + std::to_string(i), test.is_long, none, none, 1, {}, {}, 0);
    });

    // The chart opens at 0. The path's next halt is at the price of X: the first smaller bar's
    // open, or its nearer extreme if both open together.
    OrderLink::ChartBar bar{price(0), price(0), price(0), price(-3), 3 * day, 2, 2,
        {test.apart ? piece(-5, 1, -7, -3) : piece(0, 8, -5, -3), piece(-3, -2, -4, -3)}};
    for (const auto& part : bar.pieces) {
        bar.high = std::max(bar.high, part.high);
        bar.low = std::min(bar.low, part.low);
    }
    int calculations = 0;
    bool ready = false;
    s.link.bar(bar, [&](const OrderLink::Piece& so_far, bool closing) {
        if (closing || ++calculations > 1) return;
        ready = so_far.close == price(0) && s.signed_position_size() == side * 108
            && !s.closed_trade_count();
        switch (test.row.call) {
        case Call::None: break;
        case Call::Close: s.link.close("L", {}, none, none, false, 1); break;
        case Call::SameExit: call_exit("X", 30, -5); break;
        case Call::FarExit: call_exit("X", 30, -20); break;
        case Call::OtherExit: call_exit("Y", 10, -20); break;
        }
    });
    s.link.end();
    if (!ready) {
        std::cerr << "NOT COMPARED " << test << ": calculations before the close " << calculations
                  << ", the first one did not see 108 units at the chart's open\n";
        return false;
    }

    // The limit's order takes all 108. Derived from docs/order-machine.md, rule 22: with one open
    // it trades in the second round there, before the price of X is reached.
    const bool limited = test.row.fills != 0;
    const double at = price(limited && !test.apart ? 0 : -5);
    double by_limit = 0, by_exit = 0;
    bool same_price = true;
    for (std::size_t i = 0; i < s.closed_trade_count(); ++i) {
        const auto trade = s.closed_trade(i);
        const bool limit = trade.exit_comment
            == "Close Position (Max number of filled orders in one day)";
        (limit ? by_limit : by_exit) += trade.qty;
        same_price &= trade.exit_price == at;
    }
    const double expected_limit = limited ? 108 : 0, expected_exit = limited ? 0 : 30;
    const double held = side * (108 - expected_limit - expected_exit);
    if (by_limit == expected_limit && by_exit == expected_exit && same_price
        && s.signed_position_size() == held) return true;
    std::cerr << "FAIL " << test << ": expected at " << at << " " << expected_limit
              << " by the limit and " << expected_exit << " by an exit, " << held << " held; got "
              << by_limit << " and " << by_exit << (same_price ? "" : ", not all at that price")
              << ", " << s.signed_position_size() << " held\n";
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const bool is_long : {true, false})
            for (const bool any : {false, true})
                for (const bool apart : {true, false}) {
                    const Case test{row, is_long, any, apart};
                    try {
                        if (!check(test)) ok = false;
                    } catch (const std::exception& error) {
                        std::cerr << "NOT COMPARED " << test << ": " << error.what() << '\n';
                        ok = false;
                    }
                }
    return ok ? 0 : 1;
}
