// SPDX-License-Identifier: Apache-2.0
// A script's account sees every price on its tick, as TradingView marks an open
// position. test_native_account_price holds the same prices for a program, whose
// account sees them as they are. The tick is 1 and nothing is charged.
#include "native_current_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

using namespace r4_test;

namespace {
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Script final : source::PineStrategyHost {
    double units;
    double daily_loss = 0;
    double equity = missing, open = missing, lot = missing;
    std::vector<no::MarginCallEvent> calls;

    Script(double held, double capital, double margin = missing) : units(held) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = margin;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    // The entry of the first bar fills at the open of the second, at 100.
    void on_source_bar(const Bar& bar) override {
        if (daily_loss > 0) set_pine_risk_max_intraday_loss(daily_loss, false);
        if (pine_bar_index() == 0)
            strategy_entry("open", units > 0, missing, missing, std::abs(units));
        if (pine_bar_index() == 2) {
            open = open_profit(bar.close);
            equity = current_equity() + open;
            lot = open_trade_profit(0);
        }
    }
    void on_native_margin_call(const no::MarginCallEvent& call) override { calls.push_back(call); }

    void play(std::initializer_list<double> prices) {
        std::vector<Bar> bars;
        for (double p : prices)
            bars.push_back({p, p, p, p, 1, T + std::int64_t(bars.size()) * 60000});
        run(bars.data(), int(bars.size()));
        CHECK(last_error().empty() && last_run_status() == 0);
    }
};

// 10 * (108 - 100) = 80, then 10 * (100 - 97) = 30 the other way.
void equity(double units, double second, double third) {
    Script s(units, 10000);
    s.play({100, 100, second, third});
    near(s.equity, 10080);
    near(s.open, 80);
    near(s.lot, 80);
    ReportC report{};
    s.fill_report(&report);
    CHECK(report.equity_curve_len == 4);
    if (report.equity_curve_len == 4) {
        near(report.equity_curve[2].equity, 10080);
        near(report.equity_curve[3].equity, 9970);
    }
    BacktestEngine::free_report(&report);
}

// A call sells four times the whole units that are missing. The notice tells what is
// left behind that sale (native_order.hpp, MarginCallEvent).
// expectation corrected: 9,000 -> 8,208 and 11,000 -> 10,208 required, because the notice
// told what the look had found before the sale.
struct Margin {
    const char* name;
    double units, price, capital;
    bool called;
    double equity, required;
};
constexpr Margin margins[] = {
    // 18,300 - 1,000 * 9 = 9,300 covers a tenth of 91,000.
    {"long, 90.6 is 91", 1000, 90.6, 18300, false, 0, 0},
    // 18,800 - 1,000 * 10 = 8,800 is short of a tenth of 90,000. 200 / 9 is 22 units and
    // some, so 88 are sold. The 912 left need 912 * 9 = 8,208.
    {"long, 90.4 is 90", 1000, 90.4, 18800, true, 8800, 8208},
    // 20,100 - 1,000 * 9 = 11,100 covers a tenth of 109,000.
    {"short, 109.4 is 109", -1000, 109.4, 20100, false, 0, 0},
    // 20,800 - 1,000 * 10 = 10,800 is short of a tenth of 110,000. 200 / 11 is 18 units
    // and some, so 72 are bought back. The 928 left need 928 * 11 = 10,208.
    {"short, 109.6 is 110", -1000, 109.6, 20800, true, 10800, 10208},
};

void margin_call(const Margin& row) {
    Script s(row.units, row.capital, 10);
    s.play({100, 100, row.price, row.price});
    CHECK(s.calls.size() == (row.called ? 1u : 0u));
    if (row.called && !s.calls.empty()) {
        near(s.calls[0].equity, row.equity);
        near(s.calls[0].required, row.required);
    }
}

struct Loss {
    const char* name;
    double units, price, limit;
    bool reached;
};
constexpr Loss losses[] = {
    // On the ticks 91 and 109 ten units lose 90, on 90 and 110 they lose 100.
    {"long, a loss of 90 stays under 92", 10, 90.6, 92, false},
    {"long, a loss of 100 reaches 98", 10, 90.4, 98, true},
    {"short, a loss of 90 stays under 92", -10, 109.4, 92, false},
    {"short, a loss of 100 reaches 98", -10, 109.6, 98, true},
};

// The limit closes what is held.
void daily_loss(const Loss& row) {
    Script s(row.units, 10000);
    s.daily_loss = row.limit;
    s.play({100, 100, row.price, row.price, row.price});
    CHECK(s.closed_trade_count() == (row.reached ? 1u : 0u));
    CHECK(s.physical_position().signed_units == (row.reached ? 0 : row.units));
}
} // namespace

int main() {
    test("equity, long", [] { equity(10, 108.4, 96.6); });
    test("equity, short", [] { equity(-10, 91.6, 103.4); });
    for (const auto& row : margins) test(row.name, [&] { margin_call(row); });
    for (const auto& row : losses) test(row.name, [&] { daily_loss(row); });
    return failures == 0 ? 0 : 1;
}
