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
int failures = 0;
bool expect(const char* label, double want, double got) {
    if (want == got) return true;
    ++failures;
    std::cerr << label << ": expected " << want << ", got " << got << '\n';
    return false;
}

struct Script final : source::PineStrategyHost {
    OrderLink link{*this};
    Script() {
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        config_.initial_capital = initial_capital_ = 10000;
        reset_run_state();
        link.begin();
    }
    void on_source_bar(const Bar&) override { ++failures; }
    using PineStrategyHost::equity_extremes;
};

void trade(bool buy, double price, double points, bool attached, double high,
           double runup, double drawdown) {
    Script s;
    const auto trail = [&] {
        s.link.exit({"trail", "owner", none, 100, none, none, price, none, none,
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
    return failures ? 1 : 0;
}
