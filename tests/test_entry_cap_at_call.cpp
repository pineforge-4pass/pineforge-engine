#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

enum Start { Flat, OppositeEntry, OppositeOrder, Held };
enum Calls { MarketFirst, StopFirst, Stop, Limit };
enum Later { Hold, Turn, Close };
enum Option { Normal, NoExit, NextOpen, Magnified };

struct Row {
    Start start;
    Calls calls;
    Later later;
    int cap;
    // Expected priced fill (zeroes mean none) and final position, buy side.
    double closed, opened, position;
    double units = 1;
    Option option = Normal;
    double margin = 100;
};

const Row rows[] = {
    // Measured on TradingView: the cap is judged at the call, not at the fill.
    {Flat,          MarketFirst, Hold,  1, 0, 0,  1},
    {Flat,          MarketFirst, Turn,  1, 0, 0, -1},
    {Flat,          MarketFirst, Close, 1, 0, 0,  0},
    {OppositeEntry, MarketFirst, Hold,  1, 0, 0,  1},
    {OppositeEntry, MarketFirst, Turn,  1, 0, 0, -1},
    {OppositeEntry, MarketFirst, Close, 1, 0, 0,  0},
    {OppositeOrder, MarketFirst, Hold,  1, 0, 0,  1},
    {OppositeOrder, MarketFirst, Turn,  1, 0, 0, -1},
    {OppositeOrder, MarketFirst, Close, 1, 0, 0,  0},
    {Flat,          MarketFirst, Turn,  1, 0, 0, -1, 1, NoExit},

    // Measured on TradingView: the cap is judged at the call, not at the fill.
    {Flat,          StopFirst, Hold,  1, 0, 1, 2},
    {Flat,          StopFirst, Turn,  1, 1, 0, 0},
    {Flat,          StopFirst, Close, 1, 0, 1, 1},
    {OppositeEntry, StopFirst, Hold,  1, 0, 2, 3},
    {OppositeEntry, StopFirst, Turn,  1, 1, 1, 1},
    {OppositeEntry, StopFirst, Close, 1, 0, 2, 2},
    {OppositeOrder, StopFirst, Hold,  1, 0, 2, 3},
    {OppositeOrder, StopFirst, Turn,  1, 1, 1, 1},
    {OppositeOrder, StopFirst, Close, 1, 0, 2, 2},
    {Flat,          StopFirst, Turn,  1, 1, 0, 0, 1, NoExit},

    // Measured on TradingView: the cap is judged at the call, not at the fill.
    {Held, Stop,  Hold,  1, 0, 0,  1},
    {Held, Stop,  Turn,  1, 0, 0, -1},
    {Held, Stop,  Close, 1, 0, 0,  0, 1, Normal, 0},
    {Held, Limit, Hold,  1, 0, 0,  1},
    {Held, Limit, Turn,  1, 0, 0, -1},
    {Held, Limit, Close, 1, 0, 0,  0, 1, Normal, 0},

    // Measured on TradingView: the cap is judged at the call, not at the fill.
    {Flat, MarketFirst, Hold,  2, 0, 1, 2},
    {Flat, MarketFirst, Turn,  2, 1, 0, 0},
    {Flat, MarketFirst, Close, 2, 0, 1, 1},
    {Held, Stop,        Hold,  2, 0, 1, 2},
    {Held, Stop,        Turn,  2, 1, 0, 0},
    {Held, Stop,        Close, 2, 0, 1, 1, 1, Normal, 0},
    {Held, Limit,       Hold,  2, 0, 1, 2},
    {Held, Limit,       Turn,  2, 1, 0, 0},
    {Held, Limit,       Close, 2, 0, 1, 1, 1, Normal, 0},

    // Derived from the order model, not measured.
    {Flat, MarketFirst, Turn, 1, 0, 0, -1, 1, NextOpen},
    {Flat, StopFirst,   Turn, 1, 1, 0,  0, 1, NextOpen},

    // Derived from the order model, not measured.
    {Held, Stop,  Hold,  1, 0, 0,  2, 2},
    {Held, Stop,  Turn,  1, 0, 0, -2, 2},
    {Held, Stop,  Close, 1, 0, 0,  0, 2},
    {Held, Limit, Hold,  1, 0, 0,  2, 2},
    {Held, Limit, Turn,  1, 0, 0, -2, 2},
    {Held, Limit, Close, 1, 0, 0,  0, 2},
    {Held, Stop,  Hold,  1, 0, 0,  1, 1, Magnified},
    {Held, Stop,  Turn,  1, 0, 0, -1, 1, Magnified},
    {Held, Stop,  Close, 1, 0, 0,  0, 1, Magnified},
    {Held, Limit, Hold,  1, 0, 0,  1, 1, Magnified},
    {Held, Limit, Turn,  1, 0, 0, -1, 1, Magnified},
    {Held, Limit, Close, 1, 0, 0,  0, 1, Magnified},
};

struct Fill {
    std::string id;
    int bar;
    double closed, opened;
    bool operator==(const Fill& rhs) const {
        return id == rhs.id && bar == rhs.bar && closed == rhs.closed && opened == rhs.opened;
    }
};

class Host final : public source::PineStrategyHost {
public:
    Host(const Row& row, bool buy) : row_(row), buy_(buy) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.pyramiding = row.cap;
        config.margin_long = config.margin_short = row.margin;
        config.process_orders_on_close = row.option != NextOpen;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        last = pine_bar_index();
        const double units = row_.units;
        if (last == 0) {
            if (row_.start == OppositeOrder) strategy_order("seed", !buy_, units);
            if (row_.start == OppositeEntry) strategy_entry("seed", !buy_, omitted, omitted, units);
            if (row_.start == Held) strategy_entry("market", buy_, omitted, omitted, units);
        } else if (last == 1) {
            const auto market = [&] { strategy_entry("market", buy_, omitted, omitted, units); };
            if (row_.calls == MarketFirst) market();
            const double distance = buy_ ? 5 : -5;
            if (row_.calls == Limit) strategy_entry("priced", buy_, 100 - distance, omitted, units);
            else strategy_entry("priced", buy_, omitted, 100 + distance, units);
            if (row_.calls == StopFirst) market();
            if (row_.option != NoExit)
                strategy_exit("exit", "priced", omitted, omitted, omitted, omitted, omitted,
                              100, {}, omitted, {}, omitted, 30);
        } else if (last == 2) {
            if (row_.later == Turn) strategy_entry("turn", !buy_, omitted, omitted, units);
            if (row_.later == Close) strategy_close("market");
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back({fill.request().label, fill.interval_index(), fill.closed_units, fill.opened_units});
    }

    int last = -1;
    std::vector<Fill> fills;

private:
    const Row& row_;
    bool buy_;
};

void print(const std::vector<Fill>& fills, double position) {
    for (const auto& f : fills)
        std::cerr << ' ' << f.id << " bar=" << f.bar << " closed=" << f.closed << " opened=" << f.opened;
    std::cerr << " position=" << position;
}

int check(const Row& r, bool buy) {
    // Only bar four reaches the order, after even a next-open turn.
    const bool up = buy != (r.calls == Limit);
    const Bar bars[] = {{100, 101, 99, 100, 10, 60000},
                        {100, 101, 99, 100, 10, 120000},
                        {100, 101, 99, 100, 10, 180000},
                        {100, 101, 99, 100, 10, 240000},
                        {100, up ? 107.0 : 101.0, up ? 99.0 : 93.0, 100, 10, 300000},
                        {100, 101, 99, 100, 10, 360000}};
    Host host(r, buy);
    host.run(bars, 6, "1", "1", r.option == Magnified);
    const double sign = buy ? 1 : -1;
    const int delay = r.option == NextOpen ? 1 : 0;
    const bool seeded = r.start == OppositeEntry || r.start == OppositeOrder;
    std::vector<Fill> expected;
    if (seeded) expected.push_back({"seed", delay, 0, -sign * r.units});
    expected.push_back({"market", (r.start == Held ? 0 : 1) + delay, seeded ? r.units : 0, sign * r.units});
    if (r.later == Turn) expected.push_back({"turn", 2 + delay, r.units, -sign * r.units});
    if (r.later == Close) expected.push_back({"Close entry(s) order strategy.close_0", 2 + delay, r.units, 0});
    if (r.closed || r.opened) expected.push_back({"priced", 4, r.closed, sign * r.opened});
    const bool ran = host.last_run_status() == 0 && host.last_error().empty() && host.last == 5;
    if (ran && host.fills == expected && host.live_position_size() == sign * r.position) return 0;
    std::cerr << (ran ? "FAIL" : "NOT COMPARED") << " buy=" << buy << " start=" << r.start
              << " calls=" << r.calls << " later=" << r.later << " cap=" << r.cap
              << " units=" << r.units << " option=" << r.option << " margin=" << r.margin
              << " expected status=0 error='' last=5";
    print(expected, sign * r.position);
    std::cerr << "; actual status=" << host.last_run_status() << " error='" << host.last_error()
              << "' last=" << host.last;
    print(host.fills, host.live_position_size());
    std::cerr << '\n';
    return ran ? 1 : 2;
}
} // namespace

int main() {
    int result = 0;
    for (const auto& row : rows) {
        for (bool buy : {true, false}) {
            const int rc = check(row, buy);
            if (rc == 2) return rc;
            result |= rc;
        }
    }
    return result;
}
