// Two exits are already past their stops at one print, so the round there
// collects both. The first one's fill leaves the account short and sends a
// margin call. The call ends the exits that still wait, but not one that the
// round has collected: the second exit fills, and then the call trades.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr double print = 100;
constexpr int exit_bar = 3;

struct Row {
    const char* name;
    double capital;
    double second_stop;
};
struct Expected {
    const char* closed_by;
    double entry;
    int bar;
    double exit;
    double units;
};

// Prices are written for long lots. Short ones are mirrored at the print.
double at(int side, double price) { return side > 0 ? price : 2 * print - price; }

// Ten units open at 50 and twenty at 110. The fourth bar falls from 110 to the
// print and closes there, or it opens there already.
std::vector<Bar> bars_for(int side, bool on_close) {
    const double ohlc[][4] = {{50, 50, 50, 50},
                              {50, 110, 50, 110},
                              {110, 110, 110, 110},
                              {on_close ? 110.0 : print, on_close ? 110.0 : print, print, print},
                              {print, print, 90, 92},
                              {92, 92, 92, 92}};
    std::vector<Bar> bars;
    for (const auto& row : ohlc) {
        const double high = at(side, side > 0 ? row[1] : row[2]);
        const double low = at(side, side > 0 ? row[2] : row[1]);
        bars.push_back({at(side, row[0]), high, low, at(side, row[3]), 1,
                        static_cast<std::int64_t>(bars.size() + 1) * 60'000});
    }
    return bars;
}

class Host final : public source::PineStrategyHost {
public:
    Host(const Row& row, int side, bool on_close)
        : row_(row), side_(side), call_bar_(on_close ? exit_bar : exit_bar - 1) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = on_close;
        config.pyramiding = 2;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.margin_long = config.margin_short = 10;
        config.initial_capital = row.capital;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("first", side_ > 0, missing, missing, 10);
        if (pine_bar_index() == 1) strategy_entry("second", side_ > 0, missing, missing, 20);
        if (pine_bar_index() != call_bar_) return;
        strategy_exit("first out", "first", missing, at(side_, 101));
        strategy_exit("second out", "second", missing, at(side_, row_.second_stop), missing,
                      missing, missing, 100, "", 10);
    }

private:
    const Row& row_;
    int side_;
    int call_bar_;
};

bool check(const Row& row, int side, bool on_close, const std::vector<Expected>& expected,
           double left) {
    Host host(row, side, on_close);
    const auto bars = bars_for(side, on_close);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    const auto describe = [&](const char* what) {
        std::printf("%s %s, %s, orders on close %d\n", what, row.name,
                    side > 0 ? "long" : "short", on_close);
    };
    if (host.last_run_status() != 0 || !host.last_error().empty()) {
        describe("NOT COMPARED");
        std::printf("  status %d, error '%s'\n", host.last_run_status(), host.last_error().c_str());
        return false;
    }
    const auto closed_by = [](const auto& trade) {
        return trade.exit_comment == "Margin call" ? std::string("call") : trade.exit_id;
    };
    std::vector<int> closed;
    for (int i = 0; i < host.trade_count(); ++i)
        if (!host.get_trade(i).open_at_end) closed.push_back(i);
    bool same = closed.size() == expected.size()
        && std::abs(host.live_position_size() - side * left) < 1e-9;
    for (std::size_t i = 0; same && i < closed.size(); ++i) {
        const auto& got = host.get_trade(closed[i]);
        const auto& want = expected[i];
        same = closed_by(got) == want.closed_by && got.is_long == (side > 0)
            && got.exit_bar_index == want.bar
            && std::abs(got.entry_price - at(side, want.entry)) < 1e-9
            && std::abs(got.exit_price - at(side, want.exit)) < 1e-9
            && std::abs(got.qty - want.units) < 1e-9;
    }
    if (same) return true;
    describe("FAIL");
    for (const auto& want : expected)
        std::printf("  expected %s: from %g, bar %d @%g, units %g\n", want.closed_by,
                    at(side, want.entry), want.bar, at(side, want.exit), want.units);
    for (const int i : closed) {
        const auto& got = host.get_trade(i);
        std::printf("  engine   %s: from %g, bar %d @%g, units %g\n", closed_by(got).c_str(),
                    got.entry_price, got.exit_bar_index, got.exit_price, got.qty);
    }
    std::printf("  position %g, expected %g\n", host.live_position_size(), side * left);
    return false;
}
}  // namespace

int main() {
    // Every price and size here is derived, not measured. TradingView showed
    // the rule at an open (2026-12-12, owned scripts): it looks for a shortage
    // after each exit's fill, without the result of that fill. A call it sends
    // there trades after the other exits already passed at that open, and an
    // exit not passed yet comes back with the call's fill. A call first
    // sent in the final closing round waits for the next open.
    int failures = 0;
    for (const int side : {1, -1}) {
        for (const bool on_close : {true, false}) {
            // With the first lot gone the second needs 200. Its loss leaves
            // 185, so one unit is short and the call takes four.
            failures += !check({"both stops passed", 385, 102}, side, on_close,
                               {{"first out", 50, exit_bar, print, 10},
                                {"second out", 110, exit_bar, print, 10},
                                // Derived, not measured: the margin rule carries a call from the final round to the next open.
                                {"call", 110, on_close ? exit_bar + 1 : exit_bar, print, 4}}, 6);
            failures += !check({"second stop not reached yet", 385, 95}, side, on_close,
                               {{"first out", 50, exit_bar, print, 10},
                                // Derived, not measured: the margin rule carries the same call even when the second stop waits.
                                {"call", 110, on_close ? exit_bar + 1 : exit_bar, print, 4},
                                {"second out", 110, exit_bar + 1, 95, 10}}, 6);
            // 300 are left, so nothing is short.
            failures += !check({"both stops passed, no shortage", 500, 102}, side, on_close,
                               {{"first out", 50, exit_bar, print, 10},
                                {"second out", 110, exit_bar, print, 10}}, 10);
        }
    }
    return failures != 0;
}
