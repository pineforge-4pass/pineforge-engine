// SPDX-License-Identifier: Apache-2.0
#include <orders/call.hpp>
#include <pineforge/order_run.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace om = pineforge::order_machine;

struct Walk {
    const char* name;
    bool is_long;
    double tick, open, stop, end;
    int stop_ticks;
    double scale = 100;
    const char* metadata = "pricescale";
    double value = 100;
    int machine_stop_ticks = stop_ticks;
};

// The way compares a level as its number of ticks times the tick. What is paid there is the number
// of price units times one unit, recorded on TradingView for a price scale of 100 and a minimum
// move of 5: 1.20 is 120 times 0.01, and 24 times 0.05 is the next number above.
double paid(double level, double unit) { return std::round(level / unit) * unit; }

struct Host final : om::Host {
    std::vector<om::Fill> fills;

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const om::Fill& fill) override { fills.push_back(fill); }
};

void machine(const Walk& w) {
    const om::Market market{1, w.tick, 0, 0, 1 / w.scale};
    pine::orders::Desk book(market);
    Host host;
    om::Run run(book, {}, host);
    book.start();
    book.entry({"lot", "lot"}, w.is_long ? om::Side::Buy : om::Side::Sell, 1, 1);
    run.open(w.open);
    book.start();
    book.exit({"out", "out"}, {"lot"}, pineforge::QuantityIntent::all(),
              {{om::Price::Stop, w.stop}});
    run.move(w.end);

    if (host.fills.size() != 2)
        throw std::runtime_error("NOT COMPARED: expected 2 fills, got " +
                                 std::to_string(host.fills.size()));
    if (book.state().here != w.end || book.held() != 0)
        throw std::runtime_error("expected to finish the move flat");
    const auto& exit = host.fills.back();
    const double level = w.machine_stop_ticks * w.tick;
    if (exit.terms.key != "out" || exit.price_order.kind != om::Price::Stop ||
        exit.price_order.level != level || exit.price != paid(level, 1 / w.scale))
        throw std::runtime_error("stop and fill must have the same tick");
}

struct Script final : pineforge::source::PineStrategyHost {
    const Walk& walk;

    explicit Script(const Walk& w) : walk(w) {
        attach_pine_execution_adapter();
        configure_pine_strategy({});
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(w.tick);
        set_syminfo_metadata(w.metadata, w.value);
    }

    void on_source_bar(const pineforge::Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("lot", walk.is_long);
        if (pine_bar_index() == 1)
            strategy_exit("out", "lot", std::numeric_limits<double>::quiet_NaN(), walk.stop);
    }
};

void script(const Walk& w) {
    const pineforge::Bar bars[] = {
        {w.open, w.open, w.open, w.open, 1, 60'000},
        {w.open, w.open, w.open, w.open, 1, 120'000},
        {w.open, std::max(w.open, w.end), std::min(w.open, w.end), w.end, 1, 180'000},
    };
    Script host(w);
    host.run(bars, 3, "1", "1");
    if (!host.last_error().empty())
        throw std::runtime_error("NOT COMPARED: expected a completed run, got " + host.last_error());
    if (host.closed_trade_count() != 1)
        throw std::runtime_error("NOT COMPARED: expected 1 closed trade, got " +
                                 std::to_string(host.closed_trade_count()));
    const auto trade = host.closed_trade(0);
    // A minimum move alone tells the scale through the tick.
    const double scale = w.metadata == std::string("pricescale") ? w.value : w.value / w.tick;
    if (trade.is_long != w.is_long || trade.exit_id != "out" || trade.exit_bar_index != 2 ||
        trade.exit_price != paid(w.stop_ticks * w.tick, 1 / scale))
        throw std::runtime_error("expected the stop's tick on the crossing bar");
}

void declared_stop(const Walk& w) {
    Script host(w);
    host.set_syminfo_metadata("pricescale", w.scale);
    const pineforge::Bar bars[] = {
        {w.open, w.open, w.open, w.open, 1, 60'000},
        {w.open, w.open, w.open, w.open, 1, 120'000},
        {w.open, w.end, w.open, w.end, 1, 180'000},
        {w.end, 2 * w.end, w.end, w.end, 1, 240'000},
    };
    host.run(bars, 4, "1", "1");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.closed_trade_count() != 1)
        throw std::runtime_error("NOT COMPARED: expected status 0 and one closed trade, got " +
                                 std::to_string(host.last_run_status()) + " and " +
                                 std::to_string(host.closed_trade_count()) + " " + host.last_error());
    const auto trade = host.closed_trade(0);
    const double expected = paid(w.stop_ticks * (w.value / w.scale), 1 / w.scale);
    if (trade.exit_bar_index != 2 || trade.exit_price != expected)
        throw std::runtime_error("expected stop on bar 2 at " + std::to_string(expected) +
                                 ", got bar " + std::to_string(trade.exit_bar_index) +
                                 " at " + std::to_string(trade.exit_price));
}

bool check(const char* part, void (*run)(const Walk&), const Walk& w) {
    try {
        run(w);
        std::cout << "PASS " << part << ' ' << w.name << std::endl;
        return true;
    } catch (const std::exception& error) {
        std::cout << "FAIL " << part << ' ' << w.name << ": " << error.what() << std::endl;
        return false;
    }
}
} // namespace

int main() {
    const Walk walks[] = {
        {"one step", true, 0.01, 1.25, 1.20, 1.10, 120},
        {"short", false, 0.05, 1.15, 1.20, 1.30, 24},
        {"long", true, 0.05, 1.25, 1.20, 1.10, 24},
        // Here the tick product rounds below the step product, missing a buy stop.
        {"short below stop", false, 0.15, 1.65, 1.80, 2.10, 12},
        // 125 / 0.125 = 1000, also the decimal estimate. The machine supplies a step of 1/8.
        {"declared move", true, 0.125, 1.50, 1.25 - 1e-6, 1.00, 9, 8, "minmove", 125, 10},
        // Rule 12a: 1 / 0.03125 = 32. The gap of 1e-6 is inside 0.01/32²,
        // but outside 0.01/100000². Both paths must sell at tick 40, not 39.
        {"move without scale", true, 0.03125, 1.50, 1.25 - 1e-6, 1.00, 40, 32, "minmove", 1},
    };
    bool ok = true;
    for (const auto& walk : walks) {
        ok &= check("machine", machine, walk);
        ok &= check("script", script, walk);
    }
    // The high is exactly halfway to the second tick of 3 / 10.
    ok &= check("script", declared_stop,
                {"stop and fill share a tick", false, 3 * 0.1, 0.3, 0.6, 0.45, 2, 10, "minmove", 3});
    // The excess is outside the band for 30 but inside the band for 10.
    ok &= check("script", declared_stop,
                {"declared band", false, 0.1 + 0.2, 0.9, 1.20005, 1.8, 5, 30, "minmove", 9});
    return ok ? 0 : 1;
}
