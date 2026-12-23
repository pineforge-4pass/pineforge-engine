// SPDX-License-Identifier: Apache-2.0
// Random programs for the words of NativeOrderRules: with every word on a C++ program has the same trades
// and the same open lots as a script that sends the same calls, to the last digit. And the calls need the
// words: with one of them off, some of the programs trade otherwise.
//
// NativeOrderRules in include/pineforge/native_run_spec.hpp
//
// There are six families: orders that come alone or in groups, one position after the other with its
// exits, the same with a trail that mostly has no distance, orders that take all the money, orders under
// limits for the risk, and both at once. The prices are made up, in ticks from 0.0001 to 0.25. Where the two
// differ, the test cuts the run down to what the difference needs and prints it as bars and calls for a row
// by hand, which then belongs into test_native_order_rules.cpp.
//
// Red before: there were no such words. Only a script's run had these values. For the trails: a stop that an
// opening had moved to itself traded there at once.
#include "order_rules_fixture.hpp"
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace order_rules_test;

namespace {

constexpr int programs = 2000; // of each family
constexpr int chart_bars = 24;

// The same numbers on every computer.
struct Dice {
    std::uint64_t state;

    int below(int bound) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<int>((state >> 33) % static_cast<std::uint64_t>(bound));
    }
    int around(int most) { return below(2 * most + 1) - most; }
    bool one_in(int count) { return below(count) == 0; }
};

struct Call {
    enum Kind { Order, Cancel, CancelAll, CloseAll, CloseNothing, Enter, Leave } kind = Order;
    // Of its calculation. With -1 an exit, and an order beside_entry(), goes out as soon as the position is seen.
    int bar = 0;
    int number = 0; // of an order, or of the entry that an exit belongs to
    double units = 0;
    double limit = none, stop = none;
    double start = none, ticks = none; // of an exit, see Exit
    int group = 0;
    bool lowers = false;
    int part = 0; // the first or the second exit of an entry

    bool market() const { return std::isnan(limit) && std::isnan(stop); }
};

std::string name_of(const Call& call) { return "o" + std::to_string(call.number); }

// The number of an order that belongs to the position of this entry. There are fewer entries than bars.
int beside_entry(int entry) { return chart_bars + entry; }

Exit exit_of(const Call& call) {
    return {name_of(call) + (call.part ? "b" : "a"), name_of(call), call.units,
            call.limit, call.stop, call.start, call.ticks};
}

// Sends the calls of a run, each of them once: at the first calculation of its bar that can use it. An entry
// needs an empty position, and where it is left out its exits are too. Both hosts ask that while they run, so
// they send the same as long as they trade alike.
struct Caller {
    explicit Caller(std::vector<Call> all) : calls(std::move(all)), gone(calls.size()) {}

    std::vector<Call> calls;
    std::vector<char> gone;
    int entry = -1, entered = -1; // the last entry that was sent, and in which bar
    bool seen = false;            // a calculation has met its position

    void operator()(Sender& to, int bar) {
        const bool holds = to.held() != 0, first = holds && !seen;
        seen = seen || holds;
        for (std::size_t i = 0; i < calls.size(); ++i) {
            const auto& call = calls[i];
            if (gone[i] || (call.bar < 0 ? !first : call.bar != bar)) continue;
            bool sent = true;
            switch (call.kind) {
            case Call::Order:
                sent = call.bar >= 0 || call.number == beside_entry(entry);
                if (sent) to.order(name_of(call), call.units, call.limit, call.stop, call.group, call.lowers);
                break;
            case Call::Cancel:
                to.cancel(name_of(call));
                break;
            case Call::CancelAll:
                to.cancel_all();
                break;
            case Call::CloseAll:
                sent = holds;
                if (sent) to.close_all();
                break;
            case Call::CloseNothing:
                to.close_nothing();
                break;
            case Call::Enter:
                sent = !holds;
                if (!sent) break;
                to.cancel_all();
                to.enter(name_of(call), call.units, call.limit, call.stop);
                entry = call.number;
                entered = bar;
                seen = false;
                break;
            case Call::Leave:
                // With its entry, as soon as that has traded, or later with another stop.
                sent = call.number == entry && (bar == entered || (holds && first == (call.bar < 0)));
                if (sent) to.exit(exit_of(call));
                break;
            }
            gone[i] = sent;
        }
    }
};

struct Plan {
    // So many bars of the input are one of the chart.
    std::size_t wide() const { return std::string(setting.chart) == "1" ? 1 : 5; }
    int tick_of(double price) const { return static_cast<int>(std::lround(price * scale / move)); }
    // The tick nearest to the close of a bar of the chart.
    int here(int bar) const {
        const auto at = static_cast<std::size_t>(bar);
        return tick_of(setting.own.empty() ? bars[(at + 1) * wide() - 1].close : setting.own[at].close);
    }

    Setting setting;
    int move = 25, scale = 100; // a tick is so many price steps, and the price 1 so many
    bool exact() const { return move == 25; } // 0.25 is a tick without a last digit to miss
    // Do the bars, or the levels of the orders, also lie between two ticks?
    bool bars_between = false, levels_between = false;
    NativePriceGrid grid = NativePriceGrid::None;
    std::vector<Bar> bars;
    std::vector<int> days; // the day of each bar of the chart
    std::vector<Call> calls;
};

// Minute after minute, and on a later day the same.
void set_times(Plan& plan) {
    const auto wide = plan.wide();
    for (std::size_t i = 0; i < plan.bars.size(); ++i)
        plan.bars[i].timestamp = T + (static_cast<std::int64_t>(i) + 1440 * plan.days[i / wide]) * minute;
    for (std::size_t i = 0; i < plan.setting.own.size(); ++i)
        plan.setting.own[i].timestamp = plan.bars[i * wide].timestamp;
}

// The market, the costs and the price grid of a run, around the price of so many ticks. `own`: a chart can open
// and close at other prices than its smaller bars. `even`: a tick is an even number of price steps.
Plan some_run(Dice& dice, int middle, bool own = false, bool even = false) {
    Plan plan;
    auto& setting = plan.setting;
    setting.config.slippage = dice.below(3);
    setting.config.commission_type = dice.below(3);
    setting.config.commission_value = 0.5;
    if (dice.one_in(4)) setting.chart = "5";
    // A price between two ticks counts as the nearest one, so the run needs the grid. In the middle of two
    // ticks below zero a script goes up and a program away from zero, so that isn't compared.
    const int grid = even ? 1 : dice.below(3);
    if (grid > 0) plan.grid = NativePriceGrid::QuantizeFillsAndTriggers;
    plan.bars_between = grid > 1 && middle > 0;
    // A tick that is no exact double. On the grid a program's price is a count of ticks times that. A script
    // counts in price steps, which gives the same number for one, two or four steps a tick. With five it can
    // end in another digit, so that isn't compared: 100.05 is 10,005 times 0.01, and 2,001 times 0.05 is the
    // next double. The bars stay on the tick: from the middle of two a script goes up, and a program goes by
    // the quotient, which can lie below the half.
    if (even || (grid == 1 && dice.one_in(2))) {
        constexpr struct { int move, scale; } ticks[]{{2, 10}, {1, 100}, {4, 100}, {1, 10000}};
        const auto& tick = ticks[even ? 0 : dice.below(4)];
        plan.move = tick.move;
        plan.scale = tick.scale;
    }
    if (plan.bars_between || !plan.exact()) setting.move = plan.move;
    setting.tick = plan.move / double(plan.scale);

    // In price steps, up to so many ticks.
    const int most = plan.wide() == 1 ? 4 : 2, step = plan.bars_between ? 1 : plan.move;
    const auto swing = [&] { return dice.around(most * plan.move / step) * step; };
    const auto beyond = [&] { return dice.below(most * plan.move / step) * step; };
    struct Steps { int open, high, low, close; };
    const auto price = [&](int steps) { return steps / double(plan.scale); };
    const auto made = [&](const Steps& bar) {
        return ohlc(price(bar.open), price(bar.high), price(bar.low), price(bar.close));
    };
    const bool apart = own && plan.wide() > 1 && dice.one_in(2);
    int last = middle * plan.move;
    for (int i = 0; i < chart_bars; ++i) {
        Steps whole{};
        for (std::size_t n = 0; n < plan.wide(); ++n) {
            // Every third bar opens away from the last close.
            const int open = dice.one_in(3) ? last + swing() : last;
            last = open + swing();
            const int above = beyond(), below = beyond();
            const Steps bar{open, std::max(open, last) + above, std::min(open, last) - below, last};
            plan.bars.push_back(made(bar));
            if (n == 0) whole = bar;
            whole = {whole.open, std::max(whole.high, bar.high), std::min(whole.low, bar.low), bar.close};
        }
        if (!apart) continue;
        if (dice.one_in(3)) whole.open += swing();
        if (dice.one_in(3)) whole.close += swing();
        whole.high = std::max({whole.high, whole.open, whole.close});
        whole.low = std::min({whole.low, whole.open, whole.close});
        setting.own.push_back(made(whole));
    }
    plan.days.assign(chart_bars, 0);
    set_times(plan);
    return plan;
}

// One run in so many calculates behind its fills, and one in as many trades on the close.
void set_moments(Dice& dice, Plan& plan, int one_in) {
    plan.setting.config.calc_on_order_fills = dice.one_in(one_in);
    plan.setting.config.process_orders_on_close = dice.one_in(one_in);
}

double level(Dice& dice, const Plan& plan, int ticks) {
    const int quarters = plan.levels_between ? dice.below(4) : 0;
    return (ticks + quarters / 4.) * plan.move / plan.scale;
}

// A limit, a stop, both, or none of them for an order at market. Three of four lie where the price has yet to
// come: a purchase below it at its limit, and above it at its stop.
void set_prices(Dice& dice, const Plan& plan, Call& call, int here, bool market) {
    const int kind = dice.below(market ? 4 : 3);
    if (kind == 3) return;
    const int away = dice.below(9);
    const bool ahead = !dice.one_in(4);
    const int way = ((call.units > 0) == (kind > 0)) == ahead ? 1 : -1;
    (kind == 0 ? call.limit : call.stop) = level(dice, plan, here + way * away);
    // A level between two ticks goes up to the next one for a rising price and down for a falling one. A
    // program's price does the same, and so it can be on both ticks at once for the two of a stop-limit.
    if (kind == 2 && !plan.levels_between) call.limit = level(dice, plan, here + way * away + dice.around(4));
}

// Orders that open and close as they come. They are sent again, changed and cancelled. `size` draws the units
// of a purchase or of a sale, and one bar in so many closes everything.
template<class Size>
void send_orders(Dice& dice, Plan& plan, const Size& size, int closing, bool grouped = false) {
    std::vector<Call> orders; // each as it was called last
    const auto shift = [&] { return dice.around(4) * plan.move / double(plan.scale); };
    for (int bar = 0; bar < chart_bars - 1; ++bar) {
        const int here = plan.here(bar);
        if (dice.one_in(20)) plan.calls.push_back({Call::CancelAll, bar});
        // A close takes what the orders at market of its own calculation leave, so it has none beside it.
        const bool closes = dice.one_in(closing);
        for (int left = dice.below(4); left > 0; --left) {
            const int old = orders.empty() ? -1 : dice.below(static_cast<int>(orders.size()));
            const int what = dice.below(10);
            if (what < 4 && old >= 0) {
                // One call for a name is enough in a calculation.
                Call& last = orders[static_cast<std::size_t>(old)];
                if (last.bar == bar || (closes && last.market())) continue;
                last.bar = bar;
                if (what == 0) {
                    plan.calls.push_back(last);
                    plan.calls.back().kind = Call::Cancel;
                    continue;
                }
                if (what > 1) {
                    last.limit += shift();
                    last.stop += shift();
                }
                if (what > 2) {
                    const bool buys = last.units > 0;
                    const int units = size(buys);
                    last.units = buys ? units : -units;
                }
                plan.calls.push_back(last);
                continue;
            }
            Call call;
            call.bar = bar;
            call.number = static_cast<int>(orders.size());
            const bool buys = dice.one_in(2);
            const int units = size(buys);
            call.units = buys ? units : -units;
            set_prices(dice, plan, call, here, !closes);
            if (grouped && !dice.one_in(4)) {
                // A script's order at market is in no group, so here it has one to itself.
                call.group = call.market() ? 10 + call.number : 1 + dice.below(2);
                call.lowers = dice.one_in(2);
            }
            plan.calls.push_back(call);
            orders.push_back(call);
        }
        if (closes) plan.calls.push_back({Call::CloseAll, bar});
    }
}

// Orders alone or in groups, without a margin.
Plan plain_orders(Dice& dice) {
    // A limit at 0 that the way has run past trades at its own level. In a program's run an order that such a
    // fill lowers goes on from there, so no group meets one here.
    const bool grouped = dice.one_in(2);
    const int middle = grouped || dice.one_in(2) ? 400 : 0;
    Plan plan = some_run(dice, middle, /*own=*/true);
    auto& config = plan.setting.config;
    config.backtest_fill_limits_assumption = dice.below(3);
    set_moments(dice, plan, 4);
    // Directional leaves a level on its tick as it is written, and 81.6 is no count of ticks times 0.2. In a
    // program's run an order at market on the way pays the level of the order before it as that is written, so
    // that isn't compared.
    plan.levels_between = plan.grid != NativePriceGrid::None && !plan.bars_between && plan.exact()
        && !config.calc_on_order_fills && dice.one_in(2);
    // Beside the orders a close waits for lots that never come.
    if (dice.one_in(8)) plan.calls.push_back({Call::CloseNothing, dice.below(chart_bars / 2)});
    send_orders(dice, plan, [&](bool) { return 1 + dice.below(3); }, 6, grouped);
    return plan;
}

// One position after the other, each with one or two exits. These go out with their entry or as soon as the
// position is seen, and some of their stops are moved later.
Plan one_position(Dice& dice) {
    Plan plan = some_run(dice, 400);
    auto& config = plan.setting.config;
    config.backtest_fill_limits_assumption = dice.below(3);
    config.calc_on_order_fills = dice.one_in(6);
    int number = 0;
    for (int bar = 0, next; bar < chart_bars - 2; bar = next) {
        next = bar + 3 + dice.below(6);
        Call entry;
        entry.kind = Call::Enter;
        entry.bar = bar;
        entry.number = number++;
        const int units = 1 + dice.below(4), side = dice.one_in(2) ? 1 : -1;
        entry.units = side * units;
        set_prices(dice, plan, entry, plan.here(bar), true);
        plan.calls.push_back(entry);

        // The exits lie around the price at which the entry is to trade.
        const double price = !std::isnan(entry.limit) ? entry.limit : entry.stop;
        const int from = std::isnan(price) ? plan.here(bar) : plan.tick_of(price);
        const bool together = dice.one_in(2);
        const int parts = units > 1 && dice.one_in(3) ? 2 : 1;
        std::vector<Call> exits;
        for (int part = 0; part < parts; ++part) {
            Call call;
            call.kind = Call::Leave;
            call.bar = together ? bar : -1;
            call.number = entry.number;
            call.part = part;
            if (parts == 2) call.units = part == 0 ? 1 : units - 1;
            const int prices = dice.below(4); // the limit alone, the stop alone, or both
            const int up = 1 + dice.below(8), down = 1 + dice.below(8);
            if (prices != 1) call.limit = level(dice, plan, from + side * up);
            if (prices != 0) call.stop = level(dice, plan, from - side * down);
            // One that is sent with its entry begins at the price of that fill, and a script's run sees the
            // slippage in it. A limit has none. The best price of a script's trail can lie between two ticks.
            const bool slips = config.slippage != 0 && std::isnan(entry.limit);
            const bool trails = parts == 1 && dice.one_in(3) && !plan.bars_between;
            if (trails && !(together && slips)) {
                if (dice.one_in(2)) call.limit = call.stop = none;
                const int ahead = dice.below(9) - 2;
                call.start = level(dice, plan, from + side * ahead);
                call.ticks = dice.below(5);
            }
            exits.push_back(call);
            plan.calls.push_back(call);
        }
        for (int later = bar + 1; later < std::min(next, chart_bars - 1); ++later) {
            Call& call = exits[static_cast<std::size_t>(dice.below(parts))];
            if (std::isnan(call.stop) || !dice.one_in(4)) continue;
            const int away = 1 + dice.below(4);
            call.stop = level(dice, plan, plan.here(later) - side * away);
            call.bar = later;
            plan.calls.push_back(call);
        }
        if (dice.one_in(3)) plan.calls.push_back({Call::CloseAll, next - 1});
    }
    return plan;
}

// One position after the other, each with a trail, and three of four trails have no distance. In some runs a
// limit for a part of the position stands beside it. Half of the runs calculate behind their fills. The next
// entry is due soon, so there it often goes out behind the fill that has closed the last position.
Plan trailed_positions(Dice& dice) {
    Plan plan;
    do plan = some_run(dice, 400, /*own=*/true);
    while (plan.bars_between); // the best price of a script's trail can lie between two ticks
    auto& config = plan.setting.config;
    config.calc_on_order_fills = dice.one_in(2);
    int number = 0;
    for (int bar = 0, next; bar < chart_bars - 2; bar = next) {
        next = bar + 1 + dice.below(3);
        const int side = dice.one_in(2) ? 1 : -1, units = 1 + dice.below(3), here = plan.here(bar);
        Call entry;
        entry.kind = Call::Enter;
        entry.bar = bar;
        entry.number = number++;
        entry.units = side * units;
        if (dice.one_in(3)) set_prices(dice, plan, entry, here, false);
        plan.calls.push_back(entry);

        Call call;
        call.kind = Call::Leave;
        // With its entry only where that has no slippage, see one_position().
        const bool slips = config.slippage != 0 && std::isnan(entry.limit);
        call.bar = !slips && dice.one_in(2) ? bar : -1;
        call.number = entry.number;
        call.start = level(dice, plan, here + side * (dice.below(9) - 2));
        call.ticks = dice.one_in(4) ? 1 + dice.below(3) : 0;
        plan.calls.push_back(call);
        if (units > 1 && dice.one_in(3)) {
            Call part;
            part.bar = -1; // ahead of the position it would open one of its own
            part.number = beside_entry(entry.number);
            part.units = -side;
            part.limit = level(dice, plan, here + side * (1 + dice.below(4)));
            plan.calls.push_back(part);
        }
        if (dice.one_in(4)) plan.calls.push_back({Call::CloseAll, next});
    }
    return plan;
}

// Orders that take a part of the money, all of it or more, with a margin on both sides or on one alone.
Plan money_orders(Dice& dice) {
    // The side without a margin is shut where the tick is an even number of price steps, and open elsewhere.
    const bool one_side = dice.one_in(2);
    Plan plan = some_run(dice, 400, /*own=*/true, /*even=*/one_side && dice.one_in(3));
    auto& config = plan.setting.config;
    const double tick = plan.setting.tick;
    config.backtest_fill_limits_assumption = dice.one_in(3) ? 1 + dice.below(2) : 0;
    set_moments(dice, plan, 6);
    // A fee is worth two ticks of a unit, as 0.5 percent of 400 are. The capital is worth so many units.
    if (config.commission_type != static_cast<int>(CommissionType::PERCENT)) config.commission_value = 2 * tick;
    const int worth = 2 + dice.below(7);
    config.initial_capital = worth * 400 * tick;
    constexpr int percents[]{100, 50, 25};
    int margins[2];
    for (int& margin : margins) margin = percents[dice.below(3)];
    // On the side without a margin an order is worth up to twenty times the capital, so that the account can lose
    // more than it has.
    const int bare = one_side ? dice.below(2) : 0;
    if (one_side) margins[bare] = 5;
    const int fit[2]{worth * 100 / margins[0], worth * 100 / margins[1]};
    if (one_side) margins[bare] = 0;
    config.margin_long = margins[0];
    config.margin_short = margins[1];
    const auto size = [&](bool buys) {
        const int whole = fit[buys ? 0 : 1];
        return dice.one_in(3) ? whole : 1 + dice.below(whole + 1);
    };
    send_orders(dice, plan, size, 12);
    return plan;
}

// Orders under limits for the risk, over some days and without a margin.
Plan limited_orders(Dice& dice) {
    Plan plan = some_run(dice, 400, /*own=*/true);
    auto& setting = plan.setting;
    const double tick = setting.tick;
    set_moments(dice, plan, 6);
    for (std::size_t i = 1; i < plan.days.size(); ++i) plan.days[i] = plan.days[i - 1] + dice.one_in(6);
    set_times(plan);
    // 0.05 percent of 400 ticks are 0.2.
    const bool percent = setting.config.commission_type == static_cast<int>(CommissionType::PERCENT);
    setting.config.commission_value = percent ? 0.05 : 0.2 * tick;
    // Ten ticks are lost soon, and then a day begins without money.
    const bool poor = dice.one_in(4);
    setting.config.initial_capital = (poor ? 10 : 4000) * tick;
    const auto loss = [&] {
        if (!poor && dice.one_in(3)) return NativeLossLimit{0.25 * (1 + dice.below(4)), true};
        return NativeLossLimit{(5 + dice.below(36)) * tick, false};
    };
    auto& risk = setting.risk.emplace();
    risk.action = NativeRiskAction::FlattenAndBlock;
    while (!risk.max_drawdown && !risk.max_intraday_loss && !risk.max_consecutive_loss_days
           && !risk.max_fills_per_day) {
        if (dice.one_in(2)) risk.max_drawdown = loss();
        if (dice.one_in(2)) risk.max_intraday_loss = loss();
        if (dice.one_in(3)) risk.max_consecutive_loss_days = 1 + dice.below(3);
        if (dice.one_in(3)) risk.max_fills_per_day = 2 + dice.below(5);
    }
    send_orders(dice, plan, [&](bool) { return 1 + dice.below(3); }, 6);
    return plan;
}

// The orders that take the money, over some days and with a limit on those that are lost. Most of these runs trade
// on the close, so that a margin call can wait where a day ends.
Plan limited_money(Dice& dice) {
    Plan plan = money_orders(dice);
    auto& setting = plan.setting;
    if (!dice.one_in(4)) setting.config.process_orders_on_close = true;
    for (std::size_t i = 1; i < plan.days.size(); ++i) plan.days[i] = plan.days[i - 1] + dice.one_in(3);
    set_times(plan);
    // A loss of so many ticks of a unit.
    const auto loss = [&] { return NativeLossLimit{(100 + dice.below(400)) * setting.tick, false}; };
    auto& risk = setting.risk.emplace();
    risk.action = NativeRiskAction::FlattenAndBlock;
    risk.max_consecutive_loss_days = 1 + dice.below(3);
    if (dice.one_in(4)) risk.max_drawdown = loss();
    if (dice.one_in(4)) risk.max_intraday_loss = loss();
    if (dice.one_in(4)) risk.max_fills_per_day = 2 + dice.below(5);
    return plan;
}

// The trades and the open lots in short, and every number of them.
struct Outcome {
    std::string trades;
    std::vector<double> numbers;
};

bool operator==(const Outcome& one, const Outcome& other) {
    return one.trades == other.trades && one.numbers == other.numbers;
}

Outcome outcome(const NativeStrategyHost& host) {
    Outcome all{text(host), {}};
    for (int i = 0; i < host.trade_count(); ++i) {
        const Trade trade = host.get_trade(i);
        for (const double number : {trade.is_long ? 1. : -1., trade.qty, double(trade.entry_bar_index),
                                    trade.entry_price, double(trade.exit_bar_index), trade.exit_price,
                                    trade.pnl, trade.commission})
            all.numbers.push_back(number);
    }
    for (const auto& lot : host.native_open_lots(none))
        for (const double number : {lot.signed_units, double(lot.entry_bar_index), lot.entry_price,
                                    lot.entry_commission})
            all.numbers.push_back(number);
    return all;
}

// What closes have done in a script's run. Each has the units of its call, that of the account as well. If another
// order has closed a part of them before its turn, it opens a lot on the other side.
struct Closes {
    bool turned = false;      // one has opened a lot
    bool sent_turned = false; // and that was one the script has sent, not the account
    bool beside_call = false; // that of the lost days has traded at one opening with a margin call
};

Closes closes_of(const NativeStrategyHost& script) {
    const std::string of_days = "Close Position (Max consecutive loss days)";
    const std::string of_script = "Close position order"; // a margin call has the same name and a comment
    const std::string a_call = order_machine::margin_call_comment;
    Closes closes;
    std::set<int> calls, days; // the bars in which they have traded
    const auto opened = [&](int bar, const std::string& id, const std::string& comment) {
        closes.turned |= id.empty() || id.front() != 'o';
        closes.sent_turned |= id == of_script && comment != a_call;
        if (id == of_days) days.insert(bar);
    };
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        opened(trade.entry_bar_index, trade.entry_id, trade.entry_comment);
        if (trade.exit_comment == a_call) calls.insert(trade.exit_bar_index);
        if (trade.exit_comment == of_days || trade.exit_id == of_days) days.insert(trade.exit_bar_index);
    }
    for (const auto& lot : script.native_open_lots(none))
        opened(lot.entry_bar_index, lot.entry_label, lot.entry_comment);
    for (const int bar : days) closes.beside_call |= calls.count(bar) != 0;
    return closes;
}

// Has a bar turned or ended exactly where more than one order had its turn? One at market doesn't count, and
// neither does what has traded at the opening.
struct Corner {
    bool two = false, stop_and_limit = false, order_and_call = false;
};

Corner corner_of(const Plan& plan, const NativeStrategyHost& script) {
    Corner corner;
    const auto& config = plan.setting.config;
    // Without slippage and extra ticks an order trades where the way stands.
    if (plan.wide() > 1 || config.slippage != 0 || config.backtest_fill_limits_assumption != 0) return corner;
    const std::string a_call = order_machine::margin_call_comment;
    std::map<std::pair<int, int>, std::set<std::string>> traded; // the names by bar and tick
    const auto add = [&](int bar, double price, const std::string& name) {
        traded[{bar, plan.tick_of(price)}].insert(name);
    };
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        add(trade.entry_bar_index, trade.entry_price, trade.entry_id);
        add(trade.exit_bar_index, trade.exit_price, trade.exit_comment == a_call ? a_call : trade.exit_id);
    }
    for (const auto& lot : script.native_open_lots(none)) add(lot.entry_bar_index, lot.entry_price, lot.entry_label);
    for (const auto& row : traded) {
        const auto& bar = plan.bars[static_cast<std::size_t>(row.first.first)];
        const int tick = row.first.second;
        if (tick == plan.tick_of(bar.open)) continue;
        if (tick != plan.tick_of(bar.high) && tick != plan.tick_of(bar.low) && tick != plan.tick_of(bar.close))
            continue;
        int stops = 0, limits = 0;
        for (const auto& name : row.second) {
            // An order keeps its kind of price when it is called again.
            const auto order = std::find_if(plan.calls.begin(), plan.calls.end(), [&](const Call& call) {
                return call.kind == Call::Order && name_of(call) == name;
            });
            if (order == plan.calls.end() || order->market()) continue;
            ++(std::isnan(order->limit) ? stops : limits);
        }
        corner.two |= stops + limits > 1;
        corner.stop_and_limit |= stops > 0 && limits > 0;
        corner.order_and_call |= stops + limits > 0 && row.second.count(a_call) != 0;
    }
    return corner;
}

// What the script does, and the spec of a program that is to do the same.
struct Played {
    Outcome outcome;
    NativeRunSpec spec;
    Closes closes;
    Corner corner;
};

Played of_script(const Plan& plan) {
    Script script(plan.setting, Caller{plan.calls});
    run_script(script, plan.setting, plan.bars);
    auto spec = taken_over(script, plan.setting, plan.bars);
    spec.price_grid = plan.grid;
    if (plan.levels_between) spec.grid_rounding = NativeGridRounding::Directional;
    return {outcome(script), std::move(spec), closes_of(script), corner_of(plan, script)};
}

// What a program has sent.
struct Sent {
    bool beside_nothing = false; // an order at market with nothing held, beside a close that has no lots
    bool poor_close = false;     // a close with an account at 0 or below
};

Outcome of_program(const Plan& plan, const NativeRunSpec& spec, Sent* sent = nullptr) {
    Program program(Caller{plan.calls});
    run_program(program, spec, plan.setting.own.empty() ? plan.bars : plan.setting.own);
    auto all = outcome(program);
    if (program.left_waiting) all.trades += ", and an order at market has been left waiting";
    if (sent) *sent = {program.beside_nothing > 0, program.poor_closes > 0};
    return all;
}

// One difference has a name. With an account at 0 or below a program can't send a close that opens the other side:
// a market order would be refused for its money, and a `Reduce` never opens. Nobody asks a script's close for money,
// so that one does open it where another order has closed its units before.
enum class Difference { None, PoorClose, Other };

Difference compare(const Played& script, const Outcome& program, const Sent& sent) {
    if (program == script.outcome) return Difference::None;
    return script.closes.sent_turned && sent.poor_close ? Difference::PoorClose : Difference::Other;
}

Difference compare(const Plan& plan) {
    const auto script = of_script(plan);
    Sent sent;
    const auto program = of_program(plan, script.spec, &sent);
    return compare(script, program, sent);
}

// Without the first or the last bar of the chart. The calls of the first one have to be gone.
Plan one_bar_less(Plan plan, bool first) {
    const auto drop = [first](auto& row, std::size_t count) {
        const auto many = static_cast<std::ptrdiff_t>(count);
        const auto from = first ? row.begin() : row.end() - many;
        row.erase(from, from + many);
    };
    drop(plan.bars, plan.wide());
    drop(plan.days, 1);
    if (!plan.setting.own.empty()) drop(plan.setting.own, 1);
    set_times(plan);
    if (!first) return plan;
    for (auto& call : plan.calls)
        if (call.bar > 0) --call.bar;
    return plan;
}

// Leaves out the calls that this difference doesn't need, and then the bars at both ends.
Plan smallest(Plan plan, Difference difference) {
    const auto take = [&plan, difference](Plan part) {
        const bool enough = compare(part) == difference;
        if (enough) plan = std::move(part);
        return enough;
    };
    for (bool less = true; less;) {
        less = false;
        for (std::size_t i = plan.calls.size(); i-- > 0;) {
            Plan part = plan;
            part.calls.erase(part.calls.begin() + static_cast<std::ptrdiff_t>(i));
            if (take(std::move(part))) less = true;
        }
    }
    while (plan.days.size() > 1 && take(one_bar_less(plan, false))) {}
    const auto starts = [&plan] {
        return std::any_of(plan.calls.begin(), plan.calls.end(), [](const Call& call) { return call.bar == 0; });
    };
    while (plan.days.size() > 1 && !starts() && take(one_bar_less(plan, true))) {}
    return plan;
}

std::string digits(double value) {
    if (std::isnan(value)) return "none";
    char all[32];
    std::snprintf(all, sizeof all, "%.17g", value);
    return all;
}

std::string line(const Bar& bar) {
    return "ohlc(" + digits(bar.open) + ", " + digits(bar.high) + ", " + digits(bar.low) + ", " + digits(bar.close)
        + ")";
}

std::string line(const Call& call) {
    const auto name = "\"" + name_of(call) + "\"";
    const auto prices = digits(call.units) + ", " + digits(call.limit) + ", " + digits(call.stop);
    switch (call.kind) {
    case Call::Order:
        return "to.order(" + name + ", " + prices
            + (call.group ? ", " + std::to_string(call.group) + (call.lowers ? ", true)" : ", false)") : ")");
    case Call::Cancel: return "to.cancel(" + name + ")";
    case Call::CancelAll: return "to.cancel_all()";
    case Call::CloseAll: return "to.close_all()";
    case Call::CloseNothing: return "to.close_nothing()";
    case Call::Enter: return "to.enter(" + name + ", " + prices + ")";
    case Call::Leave:
        return "to.exit({\"" + exit_of(call).name + "\", " + name + ", " + prices + ", " + digits(call.start) + ", "
            + digits(call.ticks) + "})";
    }
    return {};
}

void show(const Setting& setting) {
    const auto& config = setting.config;
    if (config.calc_on_order_fills) std::printf("  calculates behind its fills\n");
    if (config.process_orders_on_close) std::printf("  trades on the close\n");
    if (config.margin_long != 0 || config.margin_short != 0)
        std::printf("  a capital of %s, margins of %g and %g percent\n", digits(config.initial_capital).c_str(),
                    config.margin_long, config.margin_short);
    if (!setting.risk) return;
    const auto say = [](const char* what, const std::optional<NativeLossLimit>& limit) {
        if (limit) std::printf(", %s %s%s", what, digits(limit->value).c_str(), limit->percent ? " percent" : "");
    };
    std::printf("  a capital of %s", digits(config.initial_capital).c_str());
    say("a drawdown of", setting.risk->max_drawdown);
    say("a day's loss of", setting.risk->max_intraday_loss);
    if (const auto& days = setting.risk->max_consecutive_loss_days) std::printf(", %d lost days", int(*days));
    if (const auto& fills = setting.risk->max_fills_per_day) std::printf(", %d fills a day", int(*fills));
    std::printf("\n");
}

void show(const Plan& plan) {
    const auto& config = plan.setting.config;
    std::printf("  slippage %d, %d ticks beyond a limit, kind of fee %d of %s, chart \"%s\", tick %d / %d%s, "
                "grid %d%s\n",
                config.slippage, config.backtest_fill_limits_assumption, config.commission_type,
                digits(config.commission_value).c_str(), plan.setting.chart, plan.move, plan.scale,
                plan.bars_between ? " (bars between them)" : "", static_cast<int>(plan.grid),
                plan.levels_between ? " (levels between them)" : "");
    show(plan.setting);
    for (std::size_t i = 0; i < plan.bars.size(); ++i) {
        const auto bar = i / plan.wide();
        const bool next_day = i % plan.wide() == 0 && bar > 0 && plan.days[bar] != plan.days[bar - 1];
        std::printf("  %s,%s\n", line(plan.bars[i]).c_str(), next_day ? " // the next day" : "");
    }
    for (const auto& bar : plan.setting.own) std::printf("  the chart's own %s,\n", line(bar).c_str());
    for (const auto& call : plan.calls) {
        const auto when = call.bar < 0 ? "a position is seen" : "bar == " + std::to_string(call.bar);
        std::printf("  if (%s) %s;\n", when.c_str(), line(call).c_str());
    }
    const auto script = of_script(plan);
    const auto program = of_program(plan, script.spec);
    std::printf("  the script  \"%s\"\n  the program \"%s\"\n", script.outcome.trades.c_str(), program.trades.c_str());
    if (script.outcome.trades != program.trades) return;
    for (std::size_t i = 0; i < std::min(script.outcome.numbers.size(), program.numbers.size()); ++i)
        if (script.outcome.numbers[i] != program.numbers[i])
            std::printf("  number %d is %.17g and %.17g\n", static_cast<int>(i), script.outcome.numbers[i],
                        program.numbers[i]);
}

// The calls without their numbers. Two differences of one kind tell the same.
std::string kind_of(const Plan& plan) {
    std::string all;
    for (const auto& call : plan.calls)
        for (const char letter : line(call))
            if (letter < '0' || letter > '9') all += letter;
    return all;
}

struct Word {
    bool NativeOrderRules::*word;
    const char* name;
};

// So many programs of a family have had this among them.
struct Counts {
    int beside_nothing = 0, two = 0, stop_and_limit = 0, order_and_call = 0;
    int turned = 0, days_and_call = 0, poor_closes = 0;
};

Counts compare_all(const char* family, Plan (*make)(Dice&), const std::vector<Word>& words,
                   int many = programs) {
    constexpr int most_shown = 12, most_cut = 100;
    std::vector<int> asked(words.size()), needed(words.size());
    std::set<std::string> kinds;
    Counts counts;
    int different = 0;
    for (int seed = 1; seed <= many; ++seed) {
        Dice dice{static_cast<std::uint64_t>(seed) * 0x9E3779B97F4A7C15ULL};
        const Plan plan = make(dice);
        auto script = of_script(plan);
        counts.turned += script.closes.turned;
        counts.days_and_call += script.closes.beside_call;
        counts.two += script.corner.two;
        counts.stop_and_limit += script.corner.stop_and_limit;
        counts.order_and_call += script.corner.order_and_call;
        Sent sent;
        const auto program = of_program(plan, script.spec, &sent);
        counts.beside_nothing += sent.beside_nothing;
        const auto difference = compare(script, program, sent);
        if (difference != Difference::None) {
            // One of those with the name is enough to see.
            const bool named = difference == Difference::PoorClose;
            if (named ? counts.poor_closes++ > 0 : ++different > most_cut || kinds.size() >= most_shown) continue;
            const Plan part = smallest(plan, difference);
            if (!named && !kinds.insert(kind_of(part)).second) continue;
            std::printf(" %s, program %d%s:\n", family, seed, named ? ", a close of an account at 0 or below" : "");
            show(part);
            continue;
        }
        // One word off, each in its turn.
        const auto i = static_cast<std::size_t>(seed) % words.size();
        script.spec.order_rules.*words[i].word = false;
        ++asked[i];
        needed[i] += !(of_program(plan, script.spec) == script.outcome);
    }
    std::printf(" %s: %d of %d programs differ from the script, and %d more where a close of an account at 0 or "
                "below opens a lot. In %d a close opens a lot, and in %d a margin call trades beside the close of the "
                "lost days\n", family, different, many, counts.poor_closes, counts.turned, counts.days_and_call);
    CHECK(different == 0);
    int all = 0, part = 0;
    for (std::size_t i = 0; i < words.size(); ++i) {
        std::printf("  %d of %d need %s\n", needed[i], asked[i], words[i].name);
        CHECK(needed[i] > 0);
        all += asked[i];
        part += needed[i];
    }
    std::printf("  %d of %d trade otherwise with one word off\n", part, all);
    std::printf("  at one corner of a bar: two orders in %d, a stop and a limit in %d, an order and a margin call "
                "in %d\n", counts.two, counts.stop_and_limit, counts.order_and_call);
    return counts;
}

}  // namespace

int main() {
    using Rules = NativeOrderRules;
    test("orders alone and in groups", [] {
        const auto counts = compare_all("orders alone and in groups", plain_orders,
                    {{&Rules::zero_level_unseen, "zero_level_unseen"},
                     {&Rules::limit_without_slippage, "limit_without_slippage"},
                     {&Rules::limit_distance_at_opening, "limit_distance_at_opening"},
                     {&Rules::limit_distance_with_smaller_bars, "limit_distance_with_smaller_bars"},
                     {&Rules::limit_level_at_start, "limit_level_at_start"},
                     {&Rules::group_ends_other_side, "group_ends_other_side"},
                     {&Rules::limit_distance_behind_stop, "limit_distance_behind_stop"},
                     {&Rules::market_trades_on_the_way, "market_trades_on_the_way"},
                     {&Rules::chart_open_and_close_trade, "chart_open_and_close_trade"},
                     {&Rules::priced_orders_on_close, "priced_orders_on_close"}});
        CHECK(counts.two > 0 && counts.stop_and_limit > 0);
        std::printf("  %d send an order at market with nothing held, beside a close without lots\n",
                    counts.beside_nothing);
        CHECK(counts.beside_nothing >= programs / 50);
    });
    test("one position", [] {
        compare_all("one position", one_position,
                    {{&Rules::limit_without_slippage, "limit_without_slippage"},
                     {&Rules::trail_counts_call, "trail_counts_call"},
                     {&Rules::trail_meets_at_best, "trail_meets_at_best"},
                     {&Rules::way_on_from_distance, "way_on_from_distance"}});
    });
    test("one position under a trail", [] {
        compare_all("one position under a trail", trailed_positions,
                    {{&Rules::trail_counts_call, "trail_counts_call"},
                     {&Rules::trail_meets_at_best, "trail_meets_at_best"},
                     {&Rules::market_trades_on_the_way, "market_trades_on_the_way"}},
                    2 * programs);
    });
    test("all the money", [] {
        const auto counts = compare_all("all the money", money_orders,
                    {{&Rules::free_side_shut, "free_side_shut"},
                     {&Rules::looks_after_each_lot, "looks_after_each_lot"},
                     {&Rules::account_closes_wait, "account_closes_wait"},
                     {&Rules::margin_call_without_level, "margin_call_without_level"},
                     {&Rules::margin_call_whole_unit, "margin_call_whole_unit"},
                     {&Rules::money_at_call, "money_at_call"}});
        CHECK(counts.order_and_call > 0);
    });
    test("limits for the risk", [] {
        compare_all("limits for the risk", limited_orders,
                    {{&Rules::account_closes_wait, "account_closes_wait"},
                     {&Rules::day_loss_needs_equity, "day_loss_needs_equity"},
                     {&Rules::risk_limits_stop_calls, "risk_limits_stop_calls"},
                     {&Rules::day_loss_at_each_price, "day_loss_at_each_price"},
                     {&Rules::drawdown_behind_closes, "drawdown_behind_closes"},
                     {&Rules::loss_days_count_open, "loss_days_count_open"}});
    });
    test("all the money under limits", [] {
        const auto counts = compare_all("all the money under limits", limited_money,
                    {{&Rules::account_closes_wait, "account_closes_wait"},
                     {&Rules::looks_after_each_lot, "looks_after_each_lot"},
                     {&Rules::risk_limits_stop_calls, "risk_limits_stop_calls"},
                     {&Rules::loss_days_count_open, "loss_days_count_open"}});
        CHECK(counts.turned > 0 && counts.days_and_call > 0);
    });
    std::printf("test_native_order_rules_random: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
