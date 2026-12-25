// SPDX-License-Identifier: Apache-2.0
// Entry calls under a limit on the position. A call gets at most the limit less how far
// the position and the order it corrects are apart. That order counts with the units of its
// call: what it closes, its sign, and what its group has taken since. A call that corrects
// none counts 0 for it. Units below zero open a lot below zero, at market or at the call's
// price. An entry on a barred side only ends the other side, and the limit is not asked.
// All prices are made up.
#include <orders/entries.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double near = 5, far = 7;
constexpr double at_market = 0;
constexpr double passed = -1; // the price is beyond this level: the order fills at the next open
constexpr double never = 20; // the price does not come to this level
// Asks for 0; its own side or the other one is barred; a plain order instead of an entry.
enum Own { as_asked, zero, barred, other_barred, by_order };
struct Group {
    const char* name = "";
    int kind = 0; // when a member fills: 1 cancels the others, 2 takes its units from them
};
constexpr Group reducing{"G", 2}, other_reducing{"H", 2}, cancelling{"G", 1};
int failures = 0;

Bar bar(int index, double open, double close) {
    return {open, std::fmax(open, close), std::fmin(open, close), close, 1,
            1'704'067'200'000LL + index * 60'000LL};
}

struct Call {
    int bar;
    const char* id; // "A", "B" and "C" wait at the level, any other id goes at market;
                    // "plain" is a plain order, which the limit does not cut
    double units;   // below zero: a call on the other side; zero closes the id
    double away = near; // from the price to the level
    bool other_kind = false; // a stop in the run with limits, a limit in the run with stops
    Own own = as_asked;
    Group group = {};
};

struct RepeatCase {
    const char* name;
    std::vector<Call> calls;
    double position; // at the end, in units on the side of A
    double held = 0; // before the last level, all traded at 100; the rest trades at that level
    double most = 10, step = 1;
    int pyramiding = 2;
    double capital = 1'000'000;
};

struct Repeated final : source::PineStrategyHost {
    const RepeatCase& row;
    const bool buy;
    const bool at_stop;

    Repeated(const RepeatCase& row, bool buy, bool at_stop) : row(row), buy(buy), at_stop(at_stop) {
        source::PineStrategyConfig config;
        config.pyramiding = row.pyramiding;
        config.initial_capital = row.capital;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_position_size(row.most);
        for (const Call& call : row.calls) {
            if (call.bar != pine_bar_index()) continue;
            const std::string id = call.id;
            if (call.units == 0) {
                strategy_close(id);
                continue;
            }
            const bool buys = buy == (call.units > 0);
            if (id == "plain") {
                strategy_order(id, buys, std::abs(call.units));
                continue;
            }
            const bool waits = (id == "A" || id == "B" || id == "C") && call.away != at_market;
            const bool stop = at_stop != call.other_kind;
            const double level = buy == stop ? 100 + call.away : 100 - call.away;
            const double limit = waits && !stop ? level : none, trigger = waits && stop ? level : none;
            if (call.own == barred) set_pine_risk_direction(buys ? -1 : 1);
            if (call.own == other_barred) set_pine_risk_direction(buys ? 1 : -1);
            if (call.own == by_order)
                strategy_order(id, buys, std::abs(call.units), limit, trigger,
                               call.group.name, call.group.kind);
            else
                strategy_entry(id, buys, limit, trigger, call.own == zero ? 0 : std::abs(call.units),
                               "", call.group.name, call.group.kind);
        }
    }

    // Units times price over all fills, sold units below zero.
    double paid() const {
        double sum = 0;
        for (int i = 0; i < static_cast<int>(physical_position().lot_count); ++i)
            sum += open_trade_size(i) * open_trade_entry_price(i);
        for (int i = 0; i < trade_count(); ++i)
            sum += closed_trade_size(i)
                * (closed_trade_entry_price(i) - closed_trade_exit_price(i));
        return sum;
    }
};

// The price stands at 100 on the bars with calls. Then it runs through every level of the
// run's kind, and at last through those of the other kind.
void repeated(const RepeatCase& row, bool buy, bool at_stop) {
    const double sign = buy ? 1 : -1;
    const double way = at_stop ? sign : -sign;
    const double last = 100 + 8 * way;
    const double level = 100 + way * row.calls.back().away;
    const double paid = sign * (row.held * 100 + (row.position - row.held) * level);
    const int standing = row.calls.back().bar + 1;
    std::vector<Bar> bars;
    for (int i = 0; i < standing; ++i) bars.push_back(bar(i, 100, 100));
    bars.push_back(bar(standing, 100, last));
    bars.push_back(bar(standing + 1, last, 200 - last));
    SymInfo symbol;
    symbol.qty_step = row.step;
    Repeated host(row, buy, at_stop);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", InputsMap{}, symbol);
    const char* const side = buy ? "long" : "short";
    const char* const kind = at_stop ? "stop" : "limit";
    if (!host.last_error().empty()) {
        ++failures;
        std::fprintf(stderr, "%s, %s %s: the run stopped: %s\n", row.name, side, kind,
                     host.last_error().c_str());
    } else if (host.live_position_size() != sign * row.position) {
        ++failures;
        std::fprintf(stderr, "%s, %s %s: expected position %g, got %g\n", row.name, side, kind,
                     sign * row.position, host.live_position_size());
    } else if (host.paid() != paid) {
        ++failures;
        std::fprintf(stderr, "%s, %s %s: expected units times price %.17g, got %.17g\n",
                     row.name, side, kind, paid, host.paid());
    }
}

// The book can count both orders on this grid, but not the whole limit. No step is declared,
// so the limit stays the number it is.
void fine_grid() {
    namespace orders = pine::orders;
    orders::Settings settings{0, 1, 1};
    settings.most_units = 1e11;
    orders::Desk book({1e-8, 1});
    book.jump(100);
    book.start();
    for (const double units : {6e10, 9e10})
        orders::entry(book, settings, {100, 1e15},
                      {"A", order_machine::Side::Buy, units, none, 100 + near});
    const order_machine::Steps expected = 4'000'000'000'000'000'000;
    const order_machine::Steps waiting = book.orders().empty() ? 0 : book.orders().front().steps;
    if (waiting == expected) return;
    ++failures;
    std::fprintf(stderr, "a limit too large to count: expected an order of %lld steps, got %lld\n",
                 static_cast<long long>(expected), static_cast<long long>(waiting));
}
} // namespace

int main() {
    const RepeatCase rows[] = {
        // Recorded on TradingView with owned scripts (2026-12-22), the short side for most
        // rows. The other short sides mirror the long side.
        {"15 once", {{0, "A", 15}}, 10},
        {"15 on two bars", {{0, "A", 15}, {1, "A", 15}}, 0},
        {"15 on three bars", {{0, "A", 15}, {1, "A", 15}, {2, "A", 15}}, 10},
        {"15 on four bars", {{0, "A", 15}, {1, "A", 15}, {2, "A", 15}, {3, "A", 15}}, 0},
        {"10 far, 10 near", {{0, "A", 10, far}, {1, "A", 10}}, 0},
        {"10 far, 10 near twice", {{0, "A", 10, far}, {1, "A", 10}, {2, "A", 10}}, 10},
        {"10 far, 10 near three times",
         {{0, "A", 10, far}, {1, "A", 10}, {2, "A", 10}, {3, "A", 10}}, 0},
        // expectation corrected: 10 -> none, because the recording shows that the second
        // call finds the whole limit used by the first one, which is then gone.
        {"10 near, 10 far", {{0, "A", 10}, {1, "A", 10, far}}, 0},
        {"5 far, 5 near", {{0, "A", 5, far}, {1, "A", 5}}, 5},
        {"6, 9", {{0, "A", 6}, {1, "A", 9}}, 4},
        {"6 twice", {{0, "A", 6}, {1, "A", 6}}, 4},
        {"6 three times", {{0, "A", 6}, {1, "A", 6}, {2, "A", 6}}, 6},
        {"6, 9, 9", {{0, "A", 6}, {1, "A", 9}, {2, "A", 9}}, 6},
        {"3, 9", {{0, "A", 3}, {1, "A", 9}}, 7},
        {"6 under two ids, both twice", {{0, "A", 6}, {0, "B", 6}, {1, "A", 6}, {1, "B", 6}}, 8},
        {"5 held, then 6, 9", {{0, "held", 5}, {1, "A", 6}, {2, "A", 9}}, 14, 5},
        {"5 held, then 3, 9", {{0, "held", 5}, {1, "A", 3}, {2, "A", 9}}, 13, 5},
        {"2 held, then 8, 9", {{0, "held", 2}, {1, "A", 8}, {2, "A", 9}}, 6, 2},
        {"4, market 10, 4", {{0, "A", 4}, {1, "taken", 10}, {2, "A", 4}}, 14, 10},
        {"4, market 10, 6", {{0, "A", 4}, {1, "taken", 10}, {2, "A", 6}}, 14, 10},
        {"4, market 10, 2", {{0, "A", 4}, {1, "taken", 10}, {2, "A", 2}}, 12, 10},
        {"15, market 10, 15 twice",
         {{0, "A", 15}, {1, "taken", 10}, {2, "A", 15}, {3, "A", 15}}, 20, 10},
        {"6, market 8, 9", {{0, "A", 6}, {1, "taken", 8}, {2, "A", 9}}, 16, 8},
        {"6, market 8, 3", {{0, "A", 6}, {1, "taken", 8}, {2, "A", 3}}, 11, 8},
        {"5 opposite, 15 on every bar",
         {{0, "other", -5}, {1, "A", 15}, {2, "A", 15}, {3, "A", 15}}, 10, -5},
        {"5 opposite, then 6, 15", {{0, "other", -5}, {1, "A", 6}, {2, "A", 15}}, 10, -5},
        {"5 opposite, then 15", {{0, "other", -5}, {1, "A", 15}}, 10, -5},
        {"5 opposite, then 6, 9", {{0, "other", -5}, {1, "A", 6}, {2, "A", 9}}, 9, -5},
        {"3 opposite, then 4, 9", {{0, "other", -3}, {1, "A", 4}, {2, "A", 9}}, 9, -3},
        {"6, opposite market 3 before 9", {{0, "A", 6}, {1, "other", -3}, {1, "A", 9}}, 9, -3},
        {"6, opposite market 3 after 9", {{0, "A", 6}, {1, "A", 9}, {1, "other", -3}}, 1, -3},
        {"3 held, 7, opposite market 5 before 9",
         {{0, "held", 3}, {1, "A", 7}, {2, "other", -5}, {2, "A", 9}}, 9, -5},
        {"limit 0.3: 0.1, 0.3, 0.3", {{0, "A", 0.1}, {1, "A", 0.3}, {2, "A", 0.3}}, 0.1, 0, 0.3, 0.1},
        {"market 8, then 9 in one calculation", {{0, "M", 8}, {0, "M", 9}}, 9, 9},
        {"market 9, then 8 in one calculation", {{0, "M", 9}, {0, "M", 8}}, 8, 8},
        {"5 opposite, market 15 twice in one calculation",
         {{0, "other", -5}, {1, "M", 15}, {1, "M", 15}}, 0},
        {"5 opposite, market 6, then 9 in one calculation",
         {{0, "other", -5}, {1, "M", 6}, {1, "M", 9}}, 0},
        // The opposite position is closed on its own while the order waits.
        {"5 opposite, 6, closed", {{0, "other", -5}, {1, "A", 6}, {2, "other", 0}}, 11},
        {"5 opposite, 6, closed, 6", {{0, "other", -5}, {1, "A", 6}, {2, "other", 0}, {3, "A", 6}}, -1},
        {"5 opposite, 6, closed, 6 twice",
         {{0, "other", -5}, {1, "A", 6}, {2, "other", 0}, {3, "A", 6}, {4, "A", 6}}, 6},
        {"5 opposite, 6, closed, 6 three times",
         {{0, "other", -5}, {1, "A", 6}, {2, "other", 0}, {3, "A", 6}, {4, "A", 6}, {5, "A", 6}}, 4},
        {"5 opposite, 9, closed", {{0, "other", -5}, {1, "A", 9}, {2, "other", 0}}, 14},
        {"5 opposite, 9, closed, 9", {{0, "other", -5}, {1, "A", 9}, {2, "other", 0}, {3, "A", 9}}, -4},
        {"5 opposite, 9, closed, 9 twice",
         {{0, "other", -5}, {1, "A", 9}, {2, "other", 0}, {3, "A", 9}, {4, "A", 9}}, 6},
        {"5 opposite, 9, closed, 9 three times",
         {{0, "other", -5}, {1, "A", 9}, {2, "other", 0}, {3, "A", 9}, {4, "A", 9}, {5, "A", 9}}, 4},
        {"2 opposite, 6, closed", {{0, "other", -2}, {1, "A", 6}, {2, "other", 0}}, 8},
        {"2 opposite, 6, closed, 6", {{0, "other", -2}, {1, "A", 6}, {2, "other", 0}, {3, "A", 6}}, 2},
        {"10 opposite, 10, closed", {{0, "other", -10}, {1, "A", 10}, {2, "other", 0}}, 20},
        {"10 opposite, 10, closed, 10",
         {{0, "other", -10}, {1, "A", 10}, {2, "other", 0}, {3, "A", 10}}, -10},
        {"10 opposite, 10, closed, 10 twice",
         {{0, "other", -10}, {1, "A", 10}, {2, "other", 0}, {3, "A", 10}, {4, "A", 10}}, 0},
        {"10 opposite, 10, closed, 10 three times",
         {{0, "other", -10}, {1, "A", 10}, {2, "other", 0}, {3, "A", 10}, {4, "A", 10}, {5, "A", 10}}, 10},
        // No order of the same kind waits under the id. Above the limit the units are below zero.
        {"12 by a plain order, 5 at market", {{0, "plain", 12}, {1, "A", 5, at_market}}, 10, 12},
        {"12 by a plain order, then 5", {{0, "plain", 12}, {1, "A", 5}}, 10, 12},
        {"10 by a plain order, 5 at market", {{0, "plain", 10}, {1, "A", 5, at_market}}, 10, 10},
        {"8 by a plain order, 5 at market", {{0, "plain", 8}, {1, "A", 5, at_market}}, 10, 8},
        // Two entries of 6 are recorded with limit entries, and derived for stop entries.
        {"6 and 6 filled, 6 at market",
         {{0, "A", 6, passed}, {0, "B", 6, passed}, {1, "A", 6, at_market}}, 10, 12, 10, 1, 3},
        {"6 and 6 filled, then 6",
         {{0, "A", 6, passed}, {0, "B", 6, passed}, {1, "A", 6}}, 10, 12, 10, 1, 3},
        // With pyramiding full an entry does nothing, also above the limit. Plain orders
        // count as entries there.
        {"6 and 6 filled, pyramiding full, 6 at market",
         {{0, "A", 6, passed}, {0, "B", 6, passed}, {1, "A", 6, at_market}}, 12, 12},
        {"6 and 6 filled, pyramiding full, another 5 at market",
         {{0, "A", 6, passed}, {0, "B", 6, passed}, {1, "C", 5, at_market}}, 12, 12},
        {"6 and 6 filled, pyramiding full, then another 5",
         {{0, "A", 6, passed}, {0, "B", 6, passed}, {1, "C", 5}}, 12, 12},
        {"6 and 6 by plain orders, pyramiding full, 5 at market",
         {{0, "plain", 6}, {1, "plain", 6}, {2, "A", 5, at_market}}, 12, 12},
        {"4 and 4 held, pyramiding full, 5 at market",
         {{0, "held", 4}, {0, "taken", 4}, {1, "A", 5, at_market}}, 8, 8},
        // An order with the other kind of price takes no room, and it goes.
        {"10 far with the other kind of price, then 10",
         {{0, "A", 10, far, true}, {2, "A", 10}}, 10},
        // A fill in its group takes 4 of the first call's 10 units. They still count as 10, so
        // the second call gets 4. Recorded with limit entries, and derived for stop entries.
        {"10 far, 4 of them taken by its group, then 10",
         {{0, "A", 10, far, false, as_asked, reducing}, {0, "B", 4, passed, false, by_order, reducing},
          {1, "A", 10, near, false, as_asked, reducing}}, 8, 4},
        // An older order in another group, or a plain one, counts 0: the entry gets its 10.
        // Recorded and derived in the same way. The older one goes, because an id has at most
        // one working order (docs/order-machine.md).
        {"10 far in a cancel group, then 10 in none",
         {{0, "A", 10, far, false, as_asked, cancelling}, {1, "A", 10}}, 10},
        {"10 far by a plain order, then 10", {{0, "A", 10, far, false, by_order}, {1, "A", 10}}, 10},
        {"10 far in a reduce group, then 10 in another",
         {{0, "A", 10, far, false, as_asked, reducing},
          {1, "A", 10, near, false, as_asked, other_reducing}}, 10},
        // Above the limit the waiting order counts with its sign too, so every further call
        // takes it farther below zero. The seventh one turns the position. Recorded with limit
        // entries, and with stop entries for the first three calls with 12 held.
        {"12 by a plain order, then 5 on two bars",
         {{0, "plain", 12}, {1, "A", 5}, {2, "A", 5}}, 8, 12},
        {"12 by a plain order, then 5 on three bars",
         {{0, "plain", 12}, {1, "A", 5}, {2, "A", 5}, {3, "A", 5}}, 6, 12},
        {"12 by a plain order, then 5 on four bars",
         {{0, "plain", 12}, {1, "A", 5}, {2, "A", 5}, {3, "A", 5}, {4, "A", 5}}, 4, 12},
        {"12 by a plain order, then 5 on five bars",
         {{0, "plain", 12}, {1, "A", 5}, {2, "A", 5}, {3, "A", 5}, {4, "A", 5}, {5, "A", 5}}, 2, 12},
        {"12 by a plain order, then 5 on seven bars",
         {{0, "plain", 12}, {1, "A", 5}, {2, "A", 5}, {3, "A", 5}, {4, "A", 5}, {5, "A", 5},
          {6, "A", 5}, {7, "A", 5}}, -2, 12},
        {"8 by a plain order, then 5", {{0, "plain", 8}, {1, "A", 5}}, 10, 8},
        {"8 by a plain order, then 5 on two bars",
         {{0, "plain", 8}, {1, "A", 5}, {2, "A", 5}}, 12, 8},
        {"8 by a plain order, then 5 on three bars",
         {{0, "plain", 8}, {1, "A", 5}, {2, "A", 5}, {3, "A", 5}}, 13, 8},
        {"12 by a plain order, then 5 under two ids",
         {{0, "plain", 12}, {1, "A", 5}, {1, "C", 5}}, 8, 12},
        {"12 by a plain order, then 5 at a price that never comes",
         {{0, "plain", 12}, {1, "A", 5, never}}, 12, 12},
        // A call for 0 units asks the limit too.
        {"12 by a plain order, 0 at market",
         {{0, "plain", 12}, {1, "A", 5, at_market, false, zero}}, 10, 12},
        // An entry on a barred side only ends the other side. The limit is not asked.
        {"12 by a plain order, 5 at market on the barred side",
         {{0, "plain", 12}, {1, "A", 5, at_market, false, barred}}, 12, 12},
        {"12 by a plain order, then 5 on the barred side",
         {{0, "plain", 12}, {1, "A", 5, near, false, barred}}, 12, 12},
        {"5 by a plain order, 5 at market on the barred side",
         {{0, "plain", 5}, {1, "A", 5, at_market, false, barred}}, 5, 5},
        {"12 by a plain order, 5 at market with the other side barred",
         {{0, "plain", 12}, {1, "A", 5, at_market, false, other_barred}}, 10, 12},
        {"5 opposite by a plain order, 9 at market on the barred side",
         {{0, "plain", -5}, {1, "A", 9, at_market, false, barred}}, 0, -5},
        // Recorded on TradingView: a plain order asks neither for the side nor for the limit.
        {"5 at market, then 12 by a plain order on the barred side",
         {{0, "A", 5, at_market, false, barred}, {0, "plain", 12}}, 12, 12},
        // Derived, not recorded: 3 held and an older order of -4 are 7 apart.
        {"5 opposite, 9, closed, 9, 3 held, 9",
         {{0, "other", -5}, {1, "A", 9}, {2, "other", 0}, {3, "A", 9}, {4, "held", 3}, {5, "A", 9}}, 6, 3},
        // The steps of a limit are counted in 64 bits with a sign. That rule was recorded on
        // TradingView, the limits here are made up. On steps of 0.01 the count of 2^64 units
        // comes back as a limit of 384 units, because their shortest decimal is
        // 18446744073709552000, and that of 2^64 - 2048 units as one of -1616. 1e62 units are a
        // limit of 0, and so are 1e200: no entry opens anything.
        {"limit 2^64: 1000", {{0, "A", 1000}}, 384, 0, 0x1p64, 0.01},
        {"limit 2^64 - 2048: 5", {{0, "A", 5}}, -1616, 0, 0x1p64 - 2048, 0.01},
        {"limit 1e62: 5", {{0, "A", 5}}, 0, 0, 1e62, 0.01},
        {"limit 1e200: 5", {{0, "A", 5}}, 0, 0, 1e200, 0.01},
        // Derived from these limits. Against an opposite position the closing part comes on top.
        // A plain order opens that position: the limit cuts an entry on either side.
        {"limit 2^64 - 2048: 5 opposite by a plain order, 15",
         {{0, "plain", -5}, {1, "A", 15}}, -1616, -5, 0x1p64 - 2048, 0.01},
        // 1616 units cost 161,600. The call is refused whole and the position stays.
        {"limit 2^64 - 2048: 5 opposite by a plain order, 15 with too little money",
         {{0, "plain", -5}, {1, "A", 15}}, -5, -5, 0x1p64 - 2048, 0.01, 2, 100'000},
        // 1e61 units are -2^63 steps, the lowest count there is. Nobody can pay for them.
        {"limit 1e61: 12 by a plain order, 5",
         {{0, "plain", 12}, {1, "A", 5}}, 12, 12, 1e61, 0.01},
        // On steps of 1 nothing comes back, so this limit is above every size.
        {"limit 1e100 on whole units: 5", {{0, "A", 5}}, 5, 0, 1e100},
    };
    for (const RepeatCase& row : rows) {
        for (const bool at_stop : {false, true}) {
            for (const bool buy : {true, false}) repeated(row, buy, at_stop);
        }
    }
    fine_grid(); // Derived, not recorded: 6 then 9 under a limit of 10, times ten billion.
    if (!failures) std::puts("PASS");
    return failures ? 1 : 0;
}
