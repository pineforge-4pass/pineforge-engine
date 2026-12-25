// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;
using source::OrderLink;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double endless = std::numeric_limits<double>::infinity();
int failures = 0;
bool expect(const char* label, double want, double got) {
    if (want == got) return true;
    ++failures;
    std::cerr << label << ": expected " << want << ", got " << got << '\n';
    return false;
}

struct Script final : source::PineStrategyHost {
    OrderLink link{*this};
    explicit Script(double tick, int slippage = 0) {
        config_.slippage = slippage;
        syminfo_.mintick = syminfo_mintick_ = tick;
        set_syminfo_metadata("pricescale", 1); // so a tick of 10 is ten price steps
        set_syminfo_metadata("minmove", tick);
        syminfo_.qty_step = qty_step_ = 1;
        config_.initial_capital = initial_capital_ = 10000;
        reset_run_state();
        link.begin();
    }
    void on_source_bar(const Bar&) override { ++failures; }
    using PineStrategyHost::equity_extremes;
};

void trade(bool buy, double price, double points, bool attached, double high,
           double runup, double drawdown, double stop = none, double tick = 1) {
    Script s(tick);
    const auto trail = [&] {
        s.link.exit({"trail", "owner", none, 100, none, stop, price, none, none,
                     points, 200, {}, {}, {}, {}, {}});
    };
    s.link.bar({100, 100, 100, 100, 86'400'000, 0, 0}, [&](const auto&, bool) {
        s.link.order("owner", buy, none, none, 1, {}, {}, 0);
        if (attached) trail();
        s.link.order("neighbor", buy, none, none, 1, {}, {}, 0);
    });
    s.link.bar({100, 100, 100, 100, 86'460'000, 1, 0}, [&](const auto&, bool) {
        if (!attached) trail();
        if (high > 100) {
            expect("waiting trail", 1, s.link.standing_orders([](const auto&) { return true; }));
        }
    });
    s.link.bar({100, high, 100, 100, 86'520'000, 2, 0}, [&](const auto&, bool) {
        if (high > 100) {
            expect("started trail", 1, s.link.standing_orders([](const auto&) { return true; }));
        }
        s.link.close_all();
    });
    s.link.bar({100, 100, 100, 100, 86'580'000, 3, 0}, [](const auto&, bool) {});
    s.link.end();
    if (!expect("NOT COMPARED: settled lots", 2, s.closed_trade_count())) return;
    for (int i : {0, 1}) {
        const auto row = s.closed_trade(i);
        const bool owner = row.entry_id == "owner";
        expect("run-up", owner ? runup : high - 100, row.max_runup);
        expect("drawdown magnitude", owner ? drawdown : 0, row.max_drawdown);
    }
    expect("account run-up", 2 * (high - 100), s.equity_extremes().runup);
    expect("account drawdown", 0, s.equity_extremes().drawdown);
}

// A lot from 100 and an exit whose trail starts at its call. The next bar opens 5 on and ends the lot there, both fills
// with a slippage of 1. The run-up says whether the lot has seen that opening, or only the price that it has got.
void left_at_opening(bool buy, double offset, double runup) {
    Script s(1, /*slippage=*/1);
    const double side = buy ? 1 : -1, on = 100 + side * 5;
    s.link.bar({100, 100, 100, 100, 86'400'000, 0, 0}, [&](const auto&, bool) {
        s.link.order("owner", buy, none, none, 1, {}, {}, 0);
    });
    s.link.bar({100, 100, 100, 100, 86'460'000, 1, 0}, [&](const auto&, bool) {
        s.link.exit({"trail", "owner", none, 100, none, none, 100 - side * 5, none, none,
                     none, offset, {}, {}, {}, {}, {}});
    });
    s.link.bar({on, on, on, on, 86'520'000, 2, 0}, [](const auto&, bool) {});
    s.link.end();
    if (!expect("NOT COMPARED: lots that left", 1, s.closed_trade_count())) return;
    const auto row = s.closed_trade(0);
    expect("left at", on - side, row.exit_price);
    expect("run-up of the lot that left", runup, row.max_runup);
}

// One unit bought at 100, with a fee of 3 an order. Its exit has a limit and, unless `start` is
// none, a trail that has started already where the lot opens.
struct WithFees final : source::PineStrategyHost {
    double limit, start;

    WithFees(double limit_price, double trail_price) : limit(limit_price), start(trail_price) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.margin_long = config.margin_short = 0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 3;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("owner", true);
        strategy_exit("exit", "owner", limit, none, none, std::isnan(start) ? none : 200, start);
    }
};

void sold(double limit, double start, double runup, double drawdown) {
    WithFees s(limit, start);
    // The last bar stands at the limit if the second one has not reached it.
    const double last = std::max(limit, 100.0);
    const Bar bars[] = {{100, 100, 100, 100, 1, 60'000}, {100, 100, 100, 100, 1, 120'000},
                        {last, last, last, last, 1, 180'000}};
    s.run(bars, 3, "1", "1");
    if (s.last_run_status() || !s.last_error().empty()) {
        ++failures;
        std::cerr << "NOT COMPARED: " << s.last_error() << '\n';
        return;
    }
    if (!expect("NOT COMPARED: sold lots", 1, s.closed_trade_count())) return;
    const auto row = s.closed_trade(0);
    expect("sold at", last, row.exit_price);
    expect("run-up with fees", runup, row.max_runup);
    expect("drawdown with fees", drawdown, row.max_drawdown);
}
} // namespace

int main() {
    // The limit of 95 is met where the lot opens, so one round opens and sells it at 100. Nobody
    // has looked in between: the trade has no fall, and the fee is none (recorded). It makes no
    // difference that its trail has started there.
    sold(95, none, 0, 0);
    sold(95, 90, 0, 0);
    // A lot that stays is looked at, first at 100: there it lacks its fee.
    sold(105, none, 2, 3);
    sold(105, 90, 2, 3);
    for (bool attached : {false, true}) {
        trade(true, 0, none, attached, 100, 0, 100);
        trade(false, 0, none, attached, 100, 100, 0);
        trade(true, -1, none, attached, 100, 0, 0);
        trade(false, -1, none, attached, 100, 0, 0);
    }
    trade(true, 105, none, false, 108, 8, 0);
    trade(true, none, 5, true, 108, 8, 0);
    // A distance without an end counts to zero as well. It gives no start, but beside a stop far away the lot sees
    // the zero, long or short (recorded).
    for (double points : {endless, -endless}) {
        for (bool attached : {false, true}) {
            trade(true, none, points, attached, 100, 0, 100, /*stop=*/50);
            trade(false, none, points, attached, 100, 100, 0, /*stop=*/150);
        }
        // This stop is met at the call already, so the lot leaves at the next opening and sees none (recorded).
        trade(true, none, points, false, 100, 0, 0, /*stop=*/100);
        trade(false, none, points, false, 100, 0, 0, /*stop=*/100);
    }
    // `na` is no distance without an end: neither price nor distance makes a leg of its own (exit_legs()), and what
    // stands beside it counts alone.
    for (bool attached : {false, true}) {
        for (int side : {1, -1}) {
            const bool buy = side > 0;
            const double stop = 100 - side * 50, start = 100 + side * 5;
            trade(buy, none, none, attached, 100, 0, 0, stop);
            trade(buy, none, 5, attached, 100, 0, 0, stop);
            trade(buy, start, none, attached, 100, 0, 0, stop);
        }
    }
    // An infinite price counts to an end of the range, and that is no zero (recorded).
    for (double price : {endless, -endless}) {
        trade(true, price, none, false, 100, 0, 0, /*stop=*/50);
        trade(false, price, none, false, 100, 0, 0, /*stop=*/150);
    }
    // With ten price steps in a tick a huge start wraps to zero, one below zero to the tick below for a long lot. Its
    // trail starts there at once, but the lot sees the zero only behind the orders of the next price: one that leaves
    // there has not seen it. The trail of a short lot waits for ever and shows nothing (recorded).
    for (double huge : {7e300, -7e300}) {
        trade(true, huge, none, false, 100, 0, 100, none, /*tick=*/10);
        trade(true, none, huge, true, 100, 0, 100, none, /*tick=*/10);
        trade(true, huge, none, false, 100, 0, 0, /*stop=*/100, /*tick=*/10);
        trade(false, huge, none, false, 100, 0, 0, none, /*tick=*/10);
    }
    // A start of zero runs from the call and shows its zero there, so a lot that leaves at the next opening has seen it
    // (recorded, on shorts).
    trade(false, 0, none, false, 100, 100, 0, /*stop=*/100);
    // With an offset of zero the stop stands at the best price. An opening beyond that is looked at first, and the lot
    // leaves behind the look. An offset below zero puts the stop beyond the market: where the opening has not come that
    // far, the lot leaves in its first round and has not seen it (recorded).
    for (bool buy : {true, false}) {
        left_at_opening(buy, 0, 4);
        left_at_opening(buy, -4, 4);
        left_at_opening(buy, -5, 3);
        left_at_opening(buy, -endless, 3);
    }
    return failures ? 1 : 0;
}
