// SPDX-License-Identifier: Apache-2.0
// Above the limit on the position an entry has units below zero. They are no sale: the order
// keeps its side and its name and opens a lot of that size, below zero, and the older lots stay
// as they are. An order of the other side ends such a lot in its turn and has more left after it.
// An exit makes its order with the units that opened the lot, sign and all, so on such a lot the
// position grows, also when a later order has turned the lot above zero.
// Sizes and trades are recorded on TradingView where no comment says derived. All prices are
// made up, and the short side mirrors the long side. Nowhere does the list of trades say "-0.0".
#include <pineforge/order_machine.hpp>
#include <pineforge/report_sink_writer.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using order_machine::Side;
using order_machine::Steps;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

void expect(const std::string& where, const std::string& expected, const std::string& got) {
    if (got == expected) return;
    ++failures;
    std::fprintf(stderr, "%s\n  expected: %s\n  got:      %s\n", where.c_str(), expected.c_str(),
                 got.c_str());
}

std::string number_text(double value) {
    char text[32];
    std::snprintf(text, sizeof text, "%g", value + 0.0); // a zero has no sign
    return text;
}

template<class Numbers>
std::string list_text(const Numbers& numbers) {
    std::string text;
    for (const auto value : numbers) text += ' ' + number_text(static_cast<double>(value));
    return text.empty() ? " none" : text;
}

const char* side_text(bool buy) { return buy ? ", long" : ", short"; }

// One order that meets lots of one side. All units count on that side.
struct Loop {
    const char* name;
    std::vector<Steps> lots;
    bool other_side; // the order's
    Steps units;     // on the order's own side
    std::vector<Steps> taken; // from each lot, in turn
    std::vector<Steps> left;  // every lot after the fill
};

void loop(const Loop& row, bool buy) {
    order_machine::Machine book({1, 1});
    book.jump(100);
    const auto trade = [&](bool buys, Steps units) {
        book.start();
        auto order = book.quote({"order", "lot"}, buys ? Side::Buy : Side::Sell, 1, {});
        order.order.steps = units; // quote() itself takes no units below zero
        book.place(std::move(order));
        const auto fills = book.jump(100);
        return fills.empty() ? order_machine::Fill{} : fills.front();
    };
    for (const Steps units : row.lots) trade(buy, units);
    const auto fill = trade(buy != row.other_side, row.units);
    std::vector<Steps> taken, left;
    for (const auto& cut : fill.taken) taken.push_back(cut.steps);
    for (const auto& lot : book.lots()) left.push_back(buy ? lot.steps : -lot.steps);
    const std::string where = std::string(row.name) + side_text(buy);
    expect(where + ": units taken", list_text(row.taken), list_text(taken));
    expect(where + ": lots left", list_text(row.left), list_text(left));
}

// What the script reads at a bar's close. Units count on the side of the first order.
struct Reading {
    double position;
    int closed;               // trades
    std::vector<double> open; // the size of each open trade; a sign below zero is derived
    double net, equity;       // equity less the capital at the start
};

std::string held_text(double position, const std::vector<double>& open) {
    return "position " + number_text(position) + ", open" + list_text(open);
}

std::string reading_text(const Reading& at) {
    return held_text(at.position, at.open) + ", closed trades " + number_text(at.closed)
        + ", net profit " + number_text(at.net) + ", equity " + number_text(at.equity);
}

// The open trades' result as one number, and the result of each.
std::string money_text(double open_profit, double equity, const std::vector<double>& each) {
    return "open profit " + number_text(open_profit) + ", equity " + number_text(equity)
        + ", each" + list_text(each);
}

// A trade's percent, its run-up and its drawdown.
std::string measure_text(double percent, double run_up, double drawdown) {
    return number_text(percent) + " %, " + number_text(run_up) + ", " + number_text(drawdown) + "; ";
}

struct Script final : source::PineStrategyHost {
    using Calls = std::function<void(Script&, int bar)>;
    const bool buy;
    const Calls calls;                          // at each bar's close
    const double most = 10;                     // the limit on the position
    std::vector<std::string> seen, held, money, measured; // just before them

    Script(bool by_id, bool buy, Calls calls, CommissionType fee = CommissionType::PERCENT,
           double fee_value = 0)
        : buy(buy), calls(std::move(calls)) {
        source::PineStrategyConfig config;
        config.pyramiding = 5;
        config.close_entries_rule_any = by_id;
        config.commission_type = static_cast<int>(fee);
        config.commission_value = fee_value;
        configure_pine_strategy(config);
    }

    Script(const source::PineStrategyConfig& settings, double most, Calls calls)
        : buy(true), calls(std::move(calls)), most(most) {
        configure_pine_strategy(settings);
    }

    double mirrored(double price) const { return buy ? price : 200 - price; }

    void on_source_bar(const Bar& bar) override {
        set_pine_risk_max_position_size(most);
        const double sign = buy ? 1 : -1;
        const double together = open_profit(bar.close);
        Reading now{sign * signed_position_size(), trade_count(), {}, net_profit(),
                    current_equity() + together - 1'000'000};
        std::vector<double> each;
        for (int i = 0; i < position_entry_count_; ++i) {
            now.open.push_back(sign * open_trade_size(i));
            each.push_back(open_trade_profit(i));
        }
        seen.push_back(reading_text(now));
        held.push_back(held_text(now.position, now.open));
        money.push_back(money_text(together, now.equity, each));
        std::string trades;
        for (int i = 0; i < trade_count(); ++i)
            trades += measure_text(closed_trade_profit_percent(i), closed_trade_max_runup(i), closed_trade_max_drawdown(i))
                + number_text(closed_trade_max_runup_percent(i)) + " %, "
                + number_text(closed_trade_max_drawdown_percent(i)) + " %; ";
        for (int i = 0; i < position_entry_count_; ++i)
            trades += measure_text(open_trade_profit_percent(i), open_trade_max_runup(i), open_trade_max_drawdown(i))
                + number_text(open_trade_max_runup_percent(i)) + " %, "
                + number_text(open_trade_max_drawdown_percent(i)) + " %; ";
        measured.push_back(trades);
        // A sum of zero has no average, even with lots still open.
        if (std::isnan(position_avg_price()) != (now.position == 0))
            for (auto* texts : {&seen, &held, &money}) texts->back() += ", wrong average";
        calls(*this, pine_bar_index());
    }

    // An exit on A with a profit and a loss, both in ticks of 0.01.
    void exit_a(double profit, double loss) {
        strategy_exit("X", "A", none, none, none, none, none, none, {}, none, {}, profit, loss);
    }

    double most_held() const { return max_contracts_held_all(); }

    std::string closed_trades() const {
        std::string text;
        for (int i = 0; i < trade_count(); ++i) {
            const Trade trade = get_trade(i);
            text += trade.entry_id + (trade.is_long == buy ? " " : " on the other side ")
                + number_text(trade.qty) + " from " + number_text(mirrored(trade.entry_price))
                + " to " + number_text(mirrored(trade.exit_price)) + ": " + number_text(trade.pnl)
                + "; ";
        }
        return text;
    }

    std::vector<double> closed_sizes() const {
        std::vector<double> sizes;
        for (int i = 0; i < trade_count(); ++i)
            sizes.push_back(buy ? closed_trade_size(i) : -closed_trade_size(i));
        return sizes;
    }

    std::vector<double> closed_fees() const {
        std::vector<double> fees;
        for (int i = 0; i < trade_count(); ++i) fees.push_back(closed_trade_commission(i));
        return fees;
    }

    std::vector<double> open_sizes() const {
        std::vector<double> sizes;
        for (int i = 0; i < position_entry_count_; ++i) sizes.push_back(open_trade_size(i));
        return sizes;
    }

    // What the list of trades would write as minus zero. The open ones stand at its end. A
    // program also reads the fee of the close, for an open trade the one to come.
    std::string minus_zeros() const {
        ReportC report{};
        fill_report(&report);
        std::string text;
        for (int i = 0; i < report.trades_len; ++i) {
            const TradeC& row = report.trades[i];
            const std::pair<const char*, double> numbers[] = {
                {"pnl", row.pnl}, {"pnl_pct", row.pnl_pct}, {"max_runup", row.max_runup},
                {"max_drawdown", row.max_drawdown}, {"commission", row.commission},
                {"entry_commission", row.entry_commission},
                {"exit_commission", get_report_trade(i).exit_commission}};
            for (const auto& [name, value] : numbers)
                if (report_sink::f64(value) == "-0.0")
                    text += "trade " + std::to_string(i + 1) + ": " + name + "; ";
        }
        free_report(&report);
        return text;
    }

    // The same in the list of trades, by name.
    std::string listed() const {
        ReportC report{};
        fill_report(&report);
        std::string text;
        for (int i = 0; i < report.trades_len; ++i) {
            const TradeC& row = report.trades[i];
            text += get_report_trade(i).entry_id + ' ' + measure_text(row.pnl_pct, row.max_runup, row.max_drawdown);
        }
        free_report(&report);
        return text;
    }

    // What the report has paid in fees and lost, on the side of the lots and on the other one.
    std::string paid_and_lost() const {
        ReportC report{};
        fill_report(&report);
        const auto& longs = report.metrics.longs;
        const auto& shorts = report.metrics.shorts;
        std::string text;
        for (const pf_trade_stats_t* side : {buy ? &longs : &shorts, buy ? &shorts : &longs})
            text += number_text(side->commission_paid) + " and " + number_text(side->gross_loss) + "; ";
        free_report(&report);
        return text;
    }

    // The size and the run-up of the trades of one entry there.
    std::string listed_run_ups(const std::string& entry) const {
        ReportC report{};
        fill_report(&report);
        std::string text;
        for (int i = 0; i < report.trades_len; ++i)
            if (get_report_trade(i).entry_id == entry)
                text += number_text(report.trades[i].qty) + " units, run-up "
                    + number_text(report.trades[i].max_runup) + "; ";
        free_report(&report);
        return text;
    }
};

struct Move {
    double open, other, close; // other: the farthest price between them
};

std::string at_bar(const std::vector<std::string>& texts, std::size_t bar) {
    return bar < texts.size() ? texts[bar] : std::string("nothing");
}

void play(Script& script, const std::vector<Move>& moves, const std::vector<Reading>& expected,
          const std::string& where) {
    std::vector<Bar> bars;
    for (const Move& move : moves) {
        const double open = script.mirrored(move.open), other = script.mirrored(move.other),
                     close = script.mirrored(move.close);
        bars.push_back({open, std::max({open, other, close}), std::min({open, other, close}), close,
                        1, 1'704'067'200'000LL + static_cast<long long>(bars.size()) * 60'000LL});
    }
    SymInfo symbol;
    symbol.qty_step = 1;
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1", InputsMap{}, symbol);
    expect(where + ": error", "", script.last_error());
    expect(where + ": minus zeros", "", script.minus_zeros());
    for (std::size_t i = 0; i < expected.size(); ++i)
        expect(where + ": bar " + std::to_string(i), reading_text(expected[i]),
               at_bar(script.seen, i));
}

enum class Act {
    close_a, close_b, close_all, exit_a, half_a, one_a, half_and_rest, exit_b, exit_all, sale, open_c,
    close_c_and_sale
};

void act(Script& s, Act what) {
    const double passed = s.mirrored(90); // the price is beyond this level: an exit fills at once
    switch (what) {
    case Act::close_a: return s.strategy_close("A");
    case Act::close_b: return s.strategy_close("B");
    case Act::close_all: return s.strategy_close_all();
    case Act::exit_a: return s.strategy_exit("X", "A", passed, none);
    case Act::half_a: return s.strategy_exit("X", "A", passed, none, none, none, none, 50);
    case Act::one_a: return s.strategy_exit("X", "A", passed, none, none, none, none, none, {}, 1);
    case Act::half_and_rest:
        s.strategy_exit("X", "A", passed, none, none, none, none, 50);
        return s.strategy_exit("Y", "A", passed, none);
    case Act::exit_b: return s.strategy_exit("X", "B", passed, none);
    case Act::exit_all: return s.strategy_exit("X", "", passed, none);
    case Act::sale: return s.strategy_order("OUT", !s.buy, 12);
    case Act::open_c: return s.strategy_order("C", s.buy, 12);
    case Act::close_c_and_sale:
        s.strategy_close("C");
        return s.strategy_order("OUT", !s.buy, 5);
    }
}

// 12 of B and -2 of A are open, so 10 are held. Then the calls, one on each bar.
struct Ending {
    const char* name;
    bool by_id; // the rule for closes: ANY, or FIFO
    std::vector<Act> acts;
    // Two bars after the last call. The sizes follow from the recorded position and count of
    // open trades. Under FIFO this list ends its oldest lot first, whatever lot an exit is for.
    double position;
    std::vector<double> open;
};

void ending(const Ending& row, bool buy) {
    Script script(row.by_id, buy, [&row](Script& s, int bar) {
        if (bar == 0) s.strategy_order("B", s.buy, 12);
        if (bar == 1) s.strategy_entry("A", s.buy, none, none, 5);
        if (bar >= 2 && bar < 2 + static_cast<int>(row.acts.size())) act(s, row.acts[bar - 2]);
    });
    const std::string where = std::string(row.by_id ? "ANY" : "FIFO") + side_text(buy) + ", " + row.name;
    const std::size_t last = row.acts.size() + 3;
    play(script, std::vector<Move>(last + 1, {100, 100, 100}), {}, where);
    expect(where, held_text(row.position, row.open), at_bar(script.held, last));
}

// With 10 held the open profit and the equity show the sum of the open lots. At a sum of zero they
// show nothing of the lots still open, while each lot keeps its own result. The price moves on for
// two closes there.
void open_result(bool buy) {
    Script script(false, buy, [](Script& s, int bar) {
        if (bar == 0) s.strategy_order("B", s.buy, 12);
        if (bar == 1) s.strategy_entry("A", s.buy, none, none, 5);
        if (bar == 2) s.strategy_close_all();
    });
    const std::string where = std::string("open result") + side_text(buy);
    // B opens at 100 and A at 98. At 103 a gain of 30 is booked on 10 of B.
    play(script, {{100, 100, 100}, {100, 100, 98}, {98, 98, 101}, {103, 103, 104}, {104, 104, 96}},
         {}, where);
    expect(where + ", 12 and -2", money_text(6, 6, {12, -6}), at_bar(script.money, 2));
    expect(where + ", 2 and -2", money_text(0, 30, {8, -12}), at_bar(script.money, 3));
    expect(where + ", 2 and -2 a bar later", money_text(0, 30, {-8, 4}), at_bar(script.money, 4));
}

// 12 of B and -2 of A open at 100. The price goes 10 up and 5 down and ends 4 up, and each unit
// pays 1 at its entry and 1 at its exit. So a unit gains 9 at best and loses 6 at worst, on a cost
// of 101, and a trade takes both with the sign of its units. The percent goes by the value of the
// entry without that sign and by the fee: B has won 24 on 1212, A has lost 4 on 200 - 2. Recorded in
// the list of trades. The script reads the same (derived), and an open trade shows what it would
// close with.
// Red before: A had 1.9802 % with 12 and 18, and the script read 8.91089 % and 5.94059 %.
void measures(bool buy, bool closed) {
    Script script(true, buy, [closed](Script& s, int bar) {
        if (bar == 0) s.strategy_order("B", s.buy, 12);
        if (bar == 1) s.strategy_entry("A", s.buy, none, none, 5);
        if (bar == 3 && closed) s.strategy_close_all();
    }, CommissionType::CASH_PER_CONTRACT, 1);
    const std::string where = std::string(closed ? "closed" : "open") + " trades" + side_text(buy);
    play(script, {{100, 100, 100}, {100, 100, 100}, {100, 110, 100}, {100, 95, 100}, {104, 104, 104}}, {}, where);
    const std::string b = "1.9802 %, 108, 72; ", a = "-2.0202 %, -18, -12; ";
    const std::string of_b = b + "8.91089 %, 5.94059 %; ", of_a = a + "-8.91089 %, -5.94059 %; ";
    expect(where + ", listed", closed ? "A " + a + "B " + b : "B " + b + "A " + a, script.listed());
    expect(where + ", as the script reads them", closed ? of_a + of_b : of_b + of_a, at_bar(script.measured, 4));
}

// The report books the entry fees of all open lots on one side, the position's: with the longs above
// zero, else with the shorts, whichever way each lot was opened (recorded below zero and at zero).
// The fee is 1 percent. First 12 of B and -2 of A stand at 100 and nothing has closed. Then B closes
// where it opened and has paid 12 twice. A alone has -2 units at 95. A close that buys 2 at 96 leaves
// both lots open, at a size of zero.
// Red before: each fee stood on the side on which its lot was opened, 22.1 and 24.02 for the longs.
void open_fees(bool buy) {
    const std::string where = std::string("fees of open lots") + side_text(buy);
    Script above(false, buy, [](Script& s, int bar) {
        if (bar == 0) s.strategy_order("B", s.buy, 12);
        if (bar == 1) s.strategy_entry("A", s.buy, none, none, 5);
    }, CommissionType::PERCENT, 1);
    play(above, std::vector<Move>(3, {100, 100, 100}), {}, where + ", 12 and -2");
    expect(where + ", 12 and -2", "10 and 10; 0 and 0; ", above.paid_and_lost());
    for (const bool closes : {false, true}) {
        Script script(false, buy, [=](Script& s, int bar) {
            if (bar == 0) s.strategy_order("B", buy, 12);
            if (bar == 1) s.strategy_entry("A", buy, s.mirrored(95), none, 5);
            if (bar == 1) s.strategy_order("OUT", !buy, 12);
            if (bar == 3 && closes) s.strategy_close("A");
        }, CommissionType::PERCENT, 1);
        const std::string name = where + (closes ? ", -2 and 2" : ", -2 alone");
        play(script, {{100, 100, 100}, {100, 100, 100}, {100, 100, 100}, {100, 100, 95}, {96, 96, 96}}, {}, name);
        // On the short side the prices are 105 and 104.
        const char* const expected[2][2] = {{"24 and 24; -2.1 and -2.1; ", "23.98 and 23.98; 0 and 0; "},
                                            {"24 and 24; -1.9 and -1.9; ", "24 and 24; 0.02 and 0.02; "}};
        expect(name, expected[buy][closes], script.paid_and_lost());
    }
}

// A fill lowers the others of its reduce group by its units, with their sign. 12 of B are held.
// A gets -2 units, fills first and leaves 10. That makes 7 of the 5 units of Z.
void reduce_group(bool buy) {
    Script script(false, buy, [](Script& s, int bar) {
        if (bar == 0) s.strategy_order("B", s.buy, 12);
        if (bar != 1) return;
        const int reduce = 2; // the kind of the group
        s.strategy_order("Z", s.buy, 5, s.mirrored(91), none, "G", reduce);
        s.strategy_entry("A", s.buy, s.mirrored(97), none, 5, "", "G", reduce);
    });
    play(script, {{100, 100, 100}, {100, 100, 100}, {100, 100, 97}, {97, 97, 91}},
         {{0, 0, {}, 0, 0}, {12, 0, {12}, 0, 0}, {10, 0, {12, -2}, 0, -36},
          {17, 0, {12, -2, 7}, 0, -96}},
         std::string("reduce group") + side_text(buy));
}

enum class Kind { market, limit, stop };
enum class Also { nothing, exit, close, close_all };

std::string name(bool by_id, bool buy, Also also) {
    const char* const calls[] = {"", ", an exit on A", ", a close of A", ", a close of all lots"};
    return std::string(by_id ? "ANY" : "FIFO") + side_text(buy) + calls[static_cast<int>(also)];
}

struct Rest {
    std::vector<Reading> bars; // from bar 3 on
    const char* closed;        // trades
    std::vector<double> sizes; // derived: a script reads the sign that the list of trades has
};

// 12 are held under a limit of 10, so the entry's 5 units come out as -2.
// Recorded under FIFO without an exit. The rest is derived from the endings in main(): an exit on
// A sells its -2 units, and so does a close of A under ANY. Under FIFO a close of A does nothing.
void cycle(bool by_id, bool buy, Kind kind, Also also) {
    // At the call the price stands at 98, above it for the limit, below it for the stop.
    const double before = kind == Kind::market ? 98 : kind == Kind::limit ? 100 : 96;
    Script script(by_id, buy, [=](Script& s, int bar) {
        const double level = s.mirrored(98);
        if (bar >= 2 && also == Also::close) s.strategy_close("A");
        if (bar == 0) s.strategy_order("B", buy, 12);
        if (bar == 1) {
            s.strategy_entry("A", buy, kind == Kind::limit ? level : none,
                             kind == Kind::stop ? level : none, 5);
            if (also == Also::exit) s.exit_a(200, 100); // its profit is passed at the open of bar 3
        }
        if (bar == 2) s.strategy_order("LOG", buy, 1);
        if (bar == 3) s.strategy_close_all();
        if (bar == 4) s.strategy_order("B", !buy, 12);
    });
    const bool a_ends = also == Also::exit || (by_id && also == Also::close);
    const Rest fifo{{{11, 0, {12, -2, 1}, 0, 6}, {0, 1, {1, -2, 1}, 33, 33}, {-12, 4, {-12}, 28, 28}},
                    "B 11 from 100 to 103: 33; B 1 from 100 to 105: 5; A -2 from 98 to 105: -14; "
                    "LOG 1 from 101 to 105: 4; ",
                    {11, 1, -2, 1}};
    // The sale of -2 meets B first and makes 14 of its 12.
    const Rest fifo_exit{{{13, 1, {14, -2, 1}, -2, 6}, {0, 2, {1, -2, 1}, 37, 37},
                          {-12, 5, {-12}, 32, 32}},
                         "B -2 from 100 to 101: -2; B 13 from 100 to 103: 39; B 1 from 100 to 105: 5; "
                         "A -2 from 98 to 105: -14; LOG 1 from 101 to 105: 4; ",
                         {-2, 13, 1, -2, 1}};
    // The close of all lots has an order for each, and nothing is left open.
    const Rest any{{{11, 0, {12, -2, 1}, 0, 6}, {0, 3, {}, 28, 28}, {-12, 3, {-12}, 28, 28}},
                   "A -2 from 98 to 103: -10; B 12 from 100 to 103: 36; LOG 1 from 101 to 103: 2; ",
                   {-2, 12, 1}};
    const Rest any_ended{{{13, 1, {12, 1}, -6, 6}, {0, 3, {}, 32, 32}, {-12, 3, {-12}, 32, 32}},
                         "A -2 from 98 to 101: -6; B 12 from 100 to 103: 36; LOG 1 from 101 to 103: 2; ",
                         {-2, 12, 1}};
    const Rest& rest = by_id ? (a_ends ? any_ended : any) : (a_ends ? fifo_exit : fifo);
    std::vector<Reading> expected{{0, 0, {}, 0, 0},
                                  {12, 0, {12}, 0, 12 * (before - 100)},
                                  {10, 0, {12, -2}, 0, -24}};
    expected.insert(expected.end(), rest.bars.begin(), rest.bars.end());
    const char* const kinds[] = {", at market", ", as a limit", ", as a stop"};
    const std::string where = name(by_id, buy, also) + kinds[static_cast<int>(kind)];
    play(script,
         {{100, 100, 100}, {100, 100, before}, {before, before, 98}, {101, 96, 101},
          {103, 103, 103}, {105, 105, 105}},
         expected, where);
    expect(where + ": closed trades", rest.closed, script.closed_trades());
    expect(where + ": closed sizes", list_text(rest.sizes), list_text(script.closed_sizes()));
    // The largest position is the one after the end of A, not the 12 of the first order.
    if (a_ends) expect(where + ": most held", "13", number_text(script.most_held()));
}

struct Fee {
    const char* name;
    CommissionType kind;
    double value;
    double first, both, all; // paid for B, then with A, then with their closes
    std::vector<double> trades; // A, then B
};

// 12 of B and -2 of A at a price of 100. An order of units below zero gets a fee by units back.
// Recorded for a fee per contract. In percent it follows from the same sum. A fee per order has no
// units, so A pays it (derived).
void fees(const Fee& row, bool buy) {
    Script script(true, buy, [](Script& s, int bar) {
        if (bar == 0) s.strategy_order("B", s.buy, 12);
        if (bar == 1) s.strategy_entry("A", s.buy, none, none, 5);
        if (bar == 2) s.strategy_close_all();
    }, row.kind, row.value);
    const std::string where = std::string("fees") + side_text(buy) + row.name;
    play(script, std::vector<Move>(4, {100, 100, 100}),
         {{0, 0, {}, 0, 0},
          {12, 0, {12}, -row.first, -row.first},
          {10, 0, {12, -2}, -row.both, -row.both},
          {0, 2, {}, -row.all, -row.all}},
         where);
    expect(where + ": of each trade", list_text(row.trades), list_text(script.closed_fees()));
}

// The 12 are gone when the price comes to A, so its lot of -2 is alone.
// Recorded under FIFO: a close buys 2, and both lots stay open at 0. From docs/order-machine.md:
// under ANY no close trades there, and under either rule no exit does, with both of its prices
// reached on bar 4.
void alone(bool by_id, bool buy, Also also) {
    Script script(by_id, buy, [=](Script& s, int bar) {
        if (bar == 0) s.strategy_order("B", buy, 12);
        if (bar == 1) {
            s.strategy_entry("A", buy, s.mirrored(95), none, 5);
            if (also == Also::exit) s.exit_a(100, 100);
            s.strategy_order("OUT", !buy, 12);
        }
        if (bar >= 3 && also == Also::close) s.strategy_close("A");
        if (bar >= 3 && also == Also::close_all) s.strategy_close_all();
    });
    const bool bought = !by_id && also != Also::exit;
    const double position = bought ? 0 : -2;
    const std::vector<double> open = bought ? std::vector<double>{-2, 2} : std::vector<double>{-2};
    play(script,
         {{100, 100, 100}, {100, 100, 100}, {100, 100, 100}, {100, 100, 95}, {96, 94, 96},
          {99, 99, 99}},
         {{0, 0, {}, 0, 0},
          {12, 0, {12}, 0, 0},
          {0, 1, {}, 0, 0},
          {-2, 1, {-2}, 0, 0},
          {position, 1, open, 0, bought ? 0.0 : -2.0},
          {position, 1, open, 0, bought ? 0.0 : -8.0}},
         name(by_id, buy, also) + ", A alone");
}

// All settings of a recorded run. The capital is 1,000,000.
source::PineStrategyConfig settings(bool by_id, bool on_close, bool after_fills, int pyramiding,
                                    QtyType size, double size_value, CommissionType fee, double fee_value,
                                    int slippage, int ticks_past_limit, double margin_long,
                                    double margin_short) {
    source::PineStrategyConfig config;
    config.close_entries_rule_any = by_id;
    config.process_orders_on_close = on_close;
    config.calc_on_order_fills = after_fills;
    config.pyramiding = pyramiding;
    config.default_qty_type = static_cast<int>(size);
    config.default_qty_value = size_value;
    config.commission_type = static_cast<int>(fee);
    config.commission_value = fee_value;
    config.slippage = slippage;
    config.backtest_fill_limits_assumption = ticks_past_limit;
    config.margin_long = margin_long;
    config.margin_short = margin_short;
    return config;
}

// -2 of A with a slippage of one tick, at a price that stays at 100. Units below zero turn the fee of an order, so with
// it even a price of no gain is a run-up. That takes a price which the lot has seen, and this one never sees one as
// good as its own: the nearest is a tick worse. A run-up of 0 is recorded for longs and shorts, the other for a long.
void unseen_opening(bool buy, double fee, double run_up) {
    Script script(settings(true, false, false, 5, QtyType::FIXED, 1, CommissionType::CASH_PER_ORDER, fee, 1, 0, 0, 0),
                  10, [buy](Script& s, int bar) {
                      if (bar == 0) s.strategy_order("B", buy, 12);
                      if (bar == 1) s.strategy_entry("A", buy, none, none, 5);
                      if (bar == 2) s.strategy_close_all();
                  });
    std::vector<Bar> bars;
    for (int bar = 0; bar < 4; ++bar) bars.push_back({100, 100, 100, 100, 1, 1'704'067'200'000LL + bar * 60'000LL});
    SymInfo symbol;
    symbol.qty_step = 1;
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1", InputsMap{}, symbol);
    const std::string where = std::string("an opening price not seen") + side_text(buy) + ", a fee of "
        + number_text(fee);
    expect(where + ": error", "", script.last_error());
    expect(where, "-2 units, run-up " + number_text(run_up) + "; ", script.listed_run_ups("A"));
}

// Made up after runs recorded on TradingView from the first trade to the last, and cut down to the
// few bars and calls that ask one question.
struct Recorded {
    const char* name;
    source::PineStrategyConfig settings;
    double most; // the limit on the position
    std::vector<std::array<int, 4>> bars; // open, high, low and close in ticks of 0.01
    Script::Calls calls; // only in the first calculation of each bar
    const char* closed; // trades
    std::vector<double> open;
    bool stock = false; // its hours, and whole units
};

constexpr std::array<int, 4> flat(int ticks) { return {ticks, ticks, ticks, ticks}; }

void recorded(const Recorded& row) {
    int last = -1;
    Script script(row.settings, row.most, [&](Script& s, int bar) {
        if (std::exchange(last, bar) != bar) row.calls(s, bar);
    });
    SymInfo symbol;
    symbol.qty_step = 0.0001;
    long long time = 1'748'822'400'000;
    if (row.stock) {
        symbol.type = "stock";
        symbol.timezone = "America/New_York";
        symbol.session = "0930-1600:23456";
        symbol.qty_step = 1;
        time = 1'748'871'000'000;
    }
    std::vector<Bar> bars;
    for (const auto& [open, high, low, close] : row.bars) {
        bars.push_back({open / 100.0, high / 100.0, low / 100.0, close / 100.0, 1, time});
        time += 900'000;
    }
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15", InputsMap{}, symbol);
    const std::string where = row.name;
    expect(where + ": error", "", script.last_error());
    expect(where + ": minus zeros", "", script.minus_zeros());
    expect(where + ": closed trades", row.closed, script.closed_trades());
    expect(where + ": open", list_text(row.open), list_text(script.open_sizes()));
}

// Made up after more runs of that kind, in all their settings. An entry is called twice in one
// calculation, against the position and under a limit of 1,000. Its second call has 1,000 units less
// those held, so they are below zero and the position would grow by them. The account is asked for
// all that would stay held. Too dear at the margin of the entry's own side, the call has no units,
// and the order of the first call goes as well. Too dear at the larger margin of the two sides, the
// call is refused, and the order of the first call stays. The highest price is that of the free money
// for the new units alone.
struct Twice {
    const char* name;
    double margin_long, margin_short; // in percent
    double held;   // below zero for a short position
    int next_open; // in ticks
    const char* closed;
    std::vector<double> open;
};

void twice(const Twice& row) {
    const bool buys = row.held < 0;
    recorded({row.name,
              settings(true, false, false, 5, QtyType::FIXED, 1, CommissionType::PERCENT, 0, 0, 0,
                       row.margin_long, row.margin_short),
              1'000,
              {flat(10'000), flat(10'000), flat(row.next_open), flat(row.next_open)},
              [&](Script& s, int bar) {
                  if (bar == 0) s.strategy_order("T", !buys, std::abs(row.held));
                  if (bar == 1) s.strategy_entry("Q", buys, none, none, 500);
                  if (bar == 1) s.strategy_entry("Q", buys, none, none, 800);
              },
              row.closed, row.open, true});
}

// Recorded with other numbers: a share of a lot counts from the units that opened it, sign and all,
// also when the lot has turned since, and is cut towards zero to whole units.
struct Share {
    const char* name;
    double percent;
    const char* closed; // by the exit
    double open;
};

// -21 units opened A, and S has turned it: it stands at 9.
void share_of_turned(const Share& row) {
    const std::string closed = std::string("P 27 from 100 to 100: 0; A -30 from 100 to 99: 30; ") + row.closed;
    recorded({row.name,
              settings(true, false, false, 2, QtyType::FIXED, 1, CommissionType::PERCENT, 0, 0, 0, 100, 100),
              6,
              {flat(10'000), flat(10'000), flat(10'000), flat(10'000), {10'000, 10'000, 9'800, 9'800},
               flat(9'800)},
              [&](Script& s, int bar) {
                  if (bar == 0) s.strategy_order("P", true, 27);
                  if (bar == 0) s.strategy_entry("A", true, none, none, 5); // 6 - 27 units
                  if (bar == 1) s.strategy_order("P", false, 27);
                  if (bar == 2) s.strategy_entry("S", false, none, 99, 5); // 6 - 21
                  if (bar == 3) s.strategy_entry("S", false, none, 99, 5); // 6 - (21 + 15)
                  if (bar == 4) s.strategy_exit("Z", "A", 97, none, none, none, none, row.percent);
              },
              closed.c_str(), {row.open}, true});
}

// Recorded with other numbers: under FIFO the list of trades has lots of its own. Beside units below
// zero it can open one where the order has found all its units among the lots of the orders. Once
// that lot is closed, its trade shows the name of the close that has opened it, like any other.
struct Named {
    const char* name;
    std::function<void(Script&)> close;
    const char* shown;
};

// Behind C's close the orders' lots are A 30 and B -20, and the list has A 5, B -20 and C 25. J has
// played 8 units into the book and waits far away now. So the last close asks for the 10 that the
// book still shows, but behind X only 2 are held. A has 22 units for that close. The list has 2 of C
// left, and the other 8 open a lot there.
void opened_in_the_list(const Named& row) {
    const std::string closed = std::string("A 25 from 100 to 100: 0; A 5 from 100 to 99: -5; "
                                           "B -20 from 100 to 99: 20; C 23 from 100 to 99: -23; "
                                           "C 2 from 100 to 99: -2; ")
        + row.shown + " on the other side 8 from 99 to 98: 8; ";
    recorded({row.name,
              settings(false, false, false, 5, QtyType::FIXED, 1, CommissionType::PERCENT, 0, 0, 0, 0, 0),
              10,
              {flat(10'000), flat(10'000), flat(10'000), flat(10'000), flat(10'000), flat(9'900),
               flat(9'800)},
              [&](Script& s, int bar) {
                  if (bar == 0) s.strategy_order("A", true, 30);
                  if (bar == 1) s.strategy_entry("B", true, none, none, 5); // 10 - 30 units
                  if (bar == 2) s.strategy_order("C", true, 25);
                  if (bar == 3) s.strategy_close("C");
                  if (bar == 4) s.strategy_order("J", true, 8);
                  if (bar == 4) s.strategy_order("J", true, 1, 50);
                  if (bar == 4) s.strategy_order("X", false, 8);
                  if (bar == 4) row.close(s);
                  if (bar == 5) s.strategy_order("D", true, 8);
              },
              closed.c_str(), {}});
}
} // namespace

int main() {
    const Loop loops[] = {
        {"-2 on the side of a lot of 12", {12}, false, -2, {}, {12, -2}},
        {"-14 on the other side of a lot of -14", {-14}, true, -14, {-14}, {}},
        {"5 on the other side of lots of -1 and 1", {-1, 1}, true, 5, {-1, 1}, {-5}},
    };
    const Ending endings[] = {
        // As the position sees them, the units of A are not above zero. Nothing is sold.
        {"a close of A", false, {Act::close_a}, 10, {12, -2}},
        // A sale of -2 that meets B first.
        {"an exit on A", false, {Act::exit_a}, 12, {14, -2}},
        // A sale of 10, which is all that is held.
        {"a close of B", false, {Act::close_b}, 0, {2, -2}},
        {"a close of all lots", false, {Act::close_all}, 0, {2, -2}},
        {"an exit on B", false, {Act::exit_b}, 0, {2, -2}},
        // A sale of 10 for B and one of -2 for A.
        {"an exit on every lot", false, {Act::exit_all}, 2, {4, -2}},
        // The position is -2 after the sale, so the close buys 2.
        {"a sale of 12, then a close of A", false, {Act::sale, Act::close_a}, 0, {-2, 2}},
        {"a sale of 12, then a close of all lots", false, {Act::sale, Act::close_all}, 0, {-2, 2}},
        // Derived. After the sale -2 of A and 12 of C are open, so the close of C sells 10. The list
        // ends A and C with it, while the exits still count -2 of A and 2 of C. The next sale at
        // the same price ends these two there, and in the list it only opens a lot.
        {"a close of C and a sale at one price", false, {Act::sale, Act::open_c, Act::close_c_and_sale},
         -5, {-5}},
        // Each lot gets an order of its own. The one of A sells -2 and ends it.
        {"a close of A", true, {Act::close_a}, 12, {12}},
        {"an exit on A", true, {Act::exit_a}, 12, {12}},
        {"a close of B", true, {Act::close_b}, 0, {2, -2}},
        // Derived: the same order for each lot.
        {"an exit on B", true, {Act::exit_b}, 0, {2, -2}},
        {"an exit on every lot", true, {Act::exit_all}, 2, {2}},
        {"a close of all lots", true, {Act::close_all}, 0, {}},
        // Recorded for ANY: the smaller of what an exit asks and what the lot has, both with their
        // sign. Half of A and one unit ask for 1, and A has -2, so A goes whole. The exit for the
        // rest finds nothing left. FIFO is derived.
        {"an exit on half of A", true, {Act::half_a}, 12, {12}},
        {"an exit on one unit of A", true, {Act::one_a}, 12, {12}},
        {"an exit on half of A and one on the rest", true, {Act::half_and_rest}, 12, {12}},
        {"an exit on half of A", false, {Act::half_a}, 12, {14, -2}},
        {"an exit on one unit of A", false, {Act::one_a}, 12, {14, -2}},
        {"an exit on half of A and one on the rest", false, {Act::half_and_rest}, 12, {14, -2}},
    };
    const Fee fee_rows[] = {
        {", per contract", CommissionType::CASH_PER_CONTRACT, 0.5, 6, 5, 10, {-2, 12}},
        {", in percent", CommissionType::PERCENT, 0.5, 6, 5, 10, {-2, 12}},
        {", per order", CommissionType::CASH_PER_ORDER, 0.5, 0.5, 1, 2, {1, 1}},
        {", none", CommissionType::PERCENT, 0, 0, 0, 0, {0, 0}},
    };
    const Recorded runs[] = {
        // -140 units opened A, and S has turned it: it stands at 20. The exit sells -140 all the same.
        {"an exit called after the lot has turned",
         settings(true, true, false, 2, QtyType::PERCENT_OF_EQUITY, 30, CommissionType::PERCENT, 0.02, 1, 0,
                  100, 100),
         60,
         {flat(100'000), flat(100'000), flat(100'000), flat(100'000),
          {100'000, 100'000, 98'500, 98'500}, {98'500, 101'500, 98'500, 101'500}, flat(101'500)},
         [](Script& s, int bar) {
             if (bar == 0) s.strategy_order("P", true, 200);
             if (bar == 0) s.strategy_entry("A", true, none, none, 10); // 60 - 200 units
             if (bar == 1) s.strategy_order("P", false, 200);
             if (bar == 2) s.strategy_entry("S", false, none, 990, 10); // 60 - 140
             if (bar == 3) s.strategy_entry("S", false, none, 990, 10); // 60 - (140 + 80)
             if (bar == 4) s.strategy_exit("Z", "A", 1010, none);
         },
         "P 200 from 1000.01 to 999.99: -84; A -160 from 1000.01 to 989.99: 1666.88; "
         "A -140 from 1000.01 to 1010: -1342.32; ",
         {160}},
        // The same with -86.5 units, a lot at 23.5 and an exit that is older than the lot.
        {"an exit called before the lot has turned",
         settings(true, false, true, 2, QtyType::FIXED, 16, CommissionType::CASH_PER_CONTRACT, 0.4, 12, 25,
                  0, 0),
         31.5,
         {flat(598'963), flat(598'963), flat(598'963), flat(599'331),
          {599'331, 599'348, 599'331, 599'348}, {599'160, 599'425, 599'160, 599'425}},
         [](Script& s, int bar) {
             if (bar == 0) s.strategy_entry("S", false, 5'990.40, 5'987.94);
             if (bar == 1) s.strategy_exit("Z", "", 5'991.78, none, none, 111, 5'990, none, {}, none, "H");
             if (bar == 2) s.strategy_order("P", true, 118);
             if (bar == 2) s.strategy_entry("A", true, none, none, 90);            // 31.5 - 118 units
             if (bar == 3) s.strategy_entry("S", false, none, 5'992.26, 120);      // 31.5 - 86.5
             if (bar == 4) s.strategy_entry("S", false, none, 5'992.96, 36);       // 31.5 - (86.5 + 55)
         },
         "P 118 from 5993.43 to 5993.31: -108.56; A -110 from 5993.43 to 5991.48: 302.5; "
         "A -86.5 from 5993.43 to 5994.25: -1.73; ",
         {110}},
        // Two calls of A, the second one in cash. It gets 1,890 - 8,314 units, and the 14,738 that would
        // stay short cost more than the account has. So nothing is left of either call.
        {"an entry called twice, the second time in cash",
         settings(false, true, false, 2, QtyType::CASH, 90'000, CommissionType::CASH_PER_CONTRACT, 0.007, 0,
                  0, 100, 100),
         1'890.5,
         {flat(6'880), flat(6'880), flat(6'880)},
         [](Script& s, int bar) {
             if (bar == 0) s.strategy_order("Q", false, 5'061);
             if (bar == 1) s.strategy_order("Q", false, 3'253);
             if (bar == 2) s.strategy_entry("A", true, none, none, 1'687);
             if (bar == 2) s.strategy_entry("A", true);
         },
         "",
         {-5'061, -3'253},
         true},
    };
    const Twice calls[] = {
        {"both margins too dear", 100, 100, 7'500, 10'000, "", {7'500}},
        {"both margins met", 100, 100, 4'000, 10'000, "T -3000 from 100 to 100: 0; ", {7'000}},
        {"the entry's own margin too dear", 100, 0, -7'500, 10'000, "", {-7'500}},
        {"the entry's own margin met", 100, 0, -4'000, 10'000,
         "T on the other side -3000 from 100 to 100: 0; ", {-7'000}},
        {"no margin for the entry, the other one too dear", 100, 0, 7'500, 10'000,
         "T 7500 from 100 to 100: 0; ", {-500}},
        {"no margin for the entry, the other one met", 100, 0, 4'000, 10'000,
         "T -3000 from 100 to 100: 0; ", {7'000}},
        // T's margin leaves 460,000. That carries 4,400 units more up to 104.54.
        {"the next open met", 100, 0, 5'400, 10'300, "T -4400 from 100 to 103: -13200; ", {9'800}},
        {"the next open too dear", 100, 0, 5'400, 10'600, "", {5'400}},
        // The larger margin alone doesn't tell the last two of these apart.
        {"the entry's own margin the larger one, too dear", 60, 40, -10'000, 10'000, "", {-10'000}},
        {"the entry's smaller margin met, the other one too dear", 60, 40, 10'000, 10'000,
         "T 10000 from 100 to 100: 0; ", {-500}},
        {"the entry's smaller margin too dear as well", 60, 40, 14'000, 10'000, "", {14'000}},
        // T's margin leaves 478,000. At 60 percent that carries 7,700 units more up to 103.46.
        {"the next open met at 60 percent", 60, 40, 8'700, 10'250, "T -7700 from 100 to 102.5: -19250; ",
         {16'400}},
        {"the next open too dear at 60 percent", 60, 40, 8'700, 10'400, "", {8'700}},
    };
    const Share shares[] = {
        {"half of a turned lot", 50, "A -10 from 100 to 98: 20; ", 19},
        {"all of a turned lot in percent", 100, "A -21 from 100 to 98: 42; ", 30},
        // Less than one unit. The least is one above zero.
        {"a small share of a turned lot", 4, "A 1 from 100 to 98: -2; ", 8},
    };
    const Named named[] = {
        {"a close of A opens a lot in the list alone",
         [](Script& s) { s.strategy_close("A"); }, "Close entry(s) order A"},
        {"a close without a name opens a lot in the list alone",
         [](Script& s) { s.strategy_close(""); }, "Close position order"},
        {"a close of all lots opens a lot in the list alone",
         [](Script& s) { s.strategy_close_all(); }, "Close position order"},
    };
    for (const Recorded& row : runs) recorded(row);
    for (const Twice& row : calls) twice(row);
    for (const Share& row : shares) share_of_turned(row);
    for (const Named& row : named) opened_in_the_list(row);
    for (const bool buy : {true, false}) {
        for (const Loop& row : loops) loop(row, buy);
        for (const Ending& row : endings) ending(row, buy);
        for (const Fee& row : fee_rows) fees(row, buy);
        open_result(buy);
        for (const bool closed : {true, false}) measures(buy, closed);
        open_fees(buy);
        reduce_group(buy);
        for (const bool by_id : {false, true}) {
            for (const Kind kind : {Kind::market, Kind::limit, Kind::stop})
                for (const Also also : {Also::nothing, Also::exit, Also::close})
                    cycle(by_id, buy, kind, also);
            for (const Also also : {Also::exit, Also::close, Also::close_all})
                alone(by_id, buy, also);
        }
    }
    // Half a tick of fee a unit is less than the tick lost, three ticks are more.
    for (const bool buy : {true, false}) {
        unseen_opening(buy, 0.01, 0);
        unseen_opening(buy, 0.06, -0.04);
    }
    if (!failures) std::puts("PASS");
    return failures ? 1 : 0;
}
