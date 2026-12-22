// SPDX-License-Identifier: Apache-2.0
// An entry called again under its id, under a position limit. An order at a price
// opens at most the whole limit, and it waits at the price of the last call. All
// prices are made up.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

Bar bar(int index, double open, double close) {
    return {open, std::fmax(open, close), std::fmin(open, close), close, 1,
            1'704'067'200'000LL + index * 60'000LL};
}

struct Call {
    int bar;
    const char* id; // "A" and "B" wait at the level, any other id goes at market
    double units;   // below zero: a call on the other side; zero closes the id
    double away = 5; // from the price to the level
};

struct RepeatCase {
    const char* name;
    std::vector<Call> calls;
    double position; // at the end, in units on the side of A
    bool mirrored = false; // run on the short side too
    double most = 10, step = 1;
};

struct Repeated final : source::PineStrategyHost {
    const RepeatCase& row;
    const bool buy;
    const bool at_stop;

    Repeated(const RepeatCase& row, bool buy, bool at_stop) : row(row), buy(buy), at_stop(at_stop) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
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
            const bool waits = id == "A" || id == "B";
            const double level = buy == at_stop ? 100 + call.away : 100 - call.away;
            strategy_entry(id, buy == (call.units > 0), waits && !at_stop ? level : none,
                           waits && at_stop ? level : none, std::abs(call.units));
        }
    }
};

// The price stands at 100 on the bars with calls, then runs through every level.
void repeated(const RepeatCase& row, bool buy, bool at_stop, bool check_price = false) {
    const double sign = buy ? 1 : -1;
    const double way = at_stop ? sign : -sign;
    const double last = 100 + 8 * way;
    const int standing = row.calls.back().bar + 1;
    std::vector<Bar> bars;
    for (int i = 0; i < standing; ++i) bars.push_back(bar(i, 100, 100));
    bars.push_back(bar(standing, 100, last));
    bars.push_back(bar(standing + 1, last, last));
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
    } else if (const double level = 100 + way * row.calls.back().away;
               check_price && host.position_avg_price() != level) {
        ++failures;
        std::fprintf(stderr, "%s, %s %s: expected price %g, got %g\n", row.name, side, kind, level,
                     host.position_avg_price());
    }
}
} // namespace

int main() {
    // Not measured: the order waits at the last price.
    const RepeatCase moving[] = {
        {"10 twice, the price moves", {{0, "A", 10, 5}, {1, "A", 10, 6}}, 10, true},
        {"10 three times, the price moves", {{0, "A", 10, 5}, {1, "A", 10, 6}, {2, "A", 10, 7}}, 10, true},
    };
    const RepeatCase waiting[] = {
        // Measured on TradingView with owned scripts (2026-12-22).
        {"15 again on every bar", {{0, "A", 15}, {1, "A", 15}, {2, "A", 15}}, 10, true},
        {"5 held, then 6, 9", {{0, "held", 5}, {1, "A", 6}, {2, "A", 9}}, 14, true},
        {"5 held, then 3, 9", {{0, "held", 5}, {1, "A", 3}, {2, "A", 9}}, 13, true},
        {"4, market 10, 4", {{0, "A", 4}, {1, "taken", 10}, {2, "A", 4}}, 14},
        {"4, market 10, 6", {{0, "A", 4}, {1, "taken", 10}, {2, "A", 6}}, 14},
        {"4, market 10, 2", {{0, "A", 4}, {1, "taken", 10}, {2, "A", 2}}, 12},
        {"15, market 10, 15 on every bar",
         {{0, "A", 15}, {1, "taken", 10}, {2, "A", 15}, {3, "A", 15}}, 20},
        {"6, market 8, 9", {{0, "A", 6}, {1, "taken", 8}, {2, "A", 9}}, 16},
        {"6, market 8, 3", {{0, "A", 6}, {1, "taken", 8}, {2, "A", 3}}, 11},
        {"5 opposite, 15 again on every bar", {{0, "other", -5}, {1, "A", 15}, {2, "A", 15}, {3, "A", 15}}, 10},
        {"5 opposite, then 6, 15", {{0, "other", -5}, {1, "A", 6}, {2, "A", 15}}, 10},
        {"5 opposite, then 15", {{0, "other", -5}, {1, "A", 15}}, 10},
        {"5 opposite, then 6, 9", {{0, "other", -5}, {1, "A", 6}, {2, "A", 9}}, 9},
        {"3 opposite, then 4, 9", {{0, "other", -3}, {1, "A", 4}, {2, "A", 9}}, 9},
        {"6, opposite market 3 before 9", {{0, "A", 6}, {1, "other", -3}, {1, "A", 9}}, 9},
        {"3 held, 7, opposite market 5 before 9",
         {{0, "held", 3}, {1, "A", 7}, {2, "other", -5}, {2, "A", 9}}, 9},
        // The opposite position ends on its own while the order waits.
        {"5 opposite, 6, closed, 6 twice",
         {{0, "other", -5}, {1, "A", 6}, {2, "other", 0}, {3, "A", 6}, {4, "A", 6}}, 6},
        {"10 opposite, 10, closed, 10 three times",
         {{0, "other", -10}, {1, "A", 10}, {2, "other", 0}, {3, "A", 10}, {4, "A", 10}, {5, "A", 10}}, 10, true},
    };
    for (const RepeatCase& row : moving) {
        for (const bool at_stop : {false, true}) {
            for (const bool buy : {false, true}) repeated(row, buy, at_stop, true);
        }
    }
    for (const RepeatCase& row : waiting) {
        for (const bool at_stop : {false, true}) {
            repeated(row, true, at_stop);
            if (row.mirrored) repeated(row, false, at_stop);
        }
    }
    const RepeatCase at_market[] = {
        // Measured on TradingView with owned scripts (2026-12-22).
        {"market 8, then 9 in one calculation", {{0, "M", 8}, {0, "M", 9}}, 9},
        {"market 9, then 8 in one calculation", {{0, "M", 9}, {0, "M", 8}}, 8},
    };
    for (const RepeatCase& row : at_market) repeated(row, true, false);
    // Derived from the long side, not measured.
    const RepeatCase opposite{"5 opposite, 15 twice", {{0, "other", -5}, {1, "A", 15}, {2, "A", 15}}, 10};
    for (const bool at_stop : {false, true}) repeated(opposite, false, at_stop);
    if (!failures) std::puts("PASS");
    return failures ? 1 : 0;
}
