// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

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
} // namespace

int main() {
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
