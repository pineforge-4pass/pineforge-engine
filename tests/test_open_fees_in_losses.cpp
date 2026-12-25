// SPDX-License-Identifier: Apache-2.0
// What a script's open lots have paid at their entries stands among its losses, as one
// running sum. An entry adds its fee, and each trade takes its own ten digits out again.
// Nobody adds the lots up anew, so a last digit, or what the shares leave over, stays.
//     net profit = won - (lost + paid)
//     equity = (capital + net profit) + open profit
// The script, the account that sizes its orders and the report give the same numbers.
//
// Red before: the fees of the lots still open, added up at every question, came off last.
#include "../src/source/order_link_run.hpp"
#include "native_current_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/str_utils.hpp>

#include <string>
#include <utility>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    static const order_machine::Account& account(const OrderLink& link) { return link.run_->account; }
};
} // namespace pineforge::source

using namespace r4_test;

namespace {
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr double capital = .125;

struct Reading {
    int bar;
    double loss, net, open;
};

void same(const char* what, double actual, double expected) {
    if (actual != expected) std::printf(" %s: actual=%.17g expected=%.17g\n", what, actual, expected);
    CHECK(actual == expected);
}

// Without a margin nothing is refused and nothing is sold. A call fills at the next open.
struct Strategy : source::PineStrategyHost {
    Strategy(double money, CommissionType kind, double fee, double tick = 1, double step = 1,
             double point_value = 1) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = money;
        config.pyramiding = 2;
        config.commission_type = static_cast<int>(kind);
        config.commission_value = fee;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(point_value);
        set_syminfo_metadata("qty_step", step);
    }

    void play(const std::vector<Bar>& bars) {
        run(bars.data(), int(bars.size()));
        REQUIRE(last_error().empty() && last_run_status() == 0);
    }
};

struct Script : Strategy {
    std::vector<Reading> expected;
    std::size_t next = 0;

    Script(CommissionType kind, double fee, std::vector<Reading> rows)
        : Strategy(capital, kind, fee), expected(std::move(rows)) {}

    virtual void call(int bar) = 0;

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (next < expected.size() && expected[next].bar == i) {
            const auto& row = expected[next++];
            const double equity = (capital + row.net) + row.open;
            same("gross loss", gross_loss(), row.loss);
            same("net profit", net_profit(), row.net);
            same("equity", current_equity() + open_profit(bar.close), equity);
            same("equity of the account", source::OrderLinkTest::account(link_).equity(bar.close), equity);
        }
        call(i);
    }

    // The last reading is the report's as well.
    void play(const std::vector<Bar>& bars) {
        Strategy::play(bars);
        REQUIRE(next == expected.size() && expected.back().bar + 1 == int(bars.size()));
        const auto& row = expected.back();
        ReportC report{};
        fill_report(&report);
        same("gross loss of the report", report.metrics.all.gross_loss, row.loss);
        same("net profit of the report", report.net_profit, row.net);
        CHECK(report.equity_curve_len == std::int64_t(bars.size()));
        if (report.equity_curve_len == std::int64_t(bars.size()))
            same("last point of the report", report.equity_curve[report.equity_curve_len - 1].equity,
                 (capital + row.net) + row.open);
        BacktestEngine::free_report(&report);
    }
};

std::vector<Bar> at(const std::vector<double>& prices) {
    std::vector<Bar> bars;
    for (double p : prices) bars.push_back({p, p, p, p, 1, T + std::int64_t(bars.size()) * 60000});
    return bars;
}

// One unit and two at a fee of 0.1 each. 0.1 + 0.2 is the double above 0.3, and less 0.1
// the one above 0.2. The first unit has won 0.8, so 0.6 is left and not the double above
// it. Once nothing is held, the last digit is all that stays of the fees.
struct Running final : Script {
    Running() : Script(CommissionType::CASH_PER_CONTRACT, .1,
                       {{3, .20000000000000004, .6, 0}, {4, 0x1p-55, 2.4000000000000004, 0}}) {}
    void call(int bar) override {
        if (bar == 0) strategy_entry("one", true, missing, missing, 1);
        if (bar == 1) strategy_entry("two", true, missing, missing, 2);
        if (bar == 2) strategy_close("one");
        if (bar == 3) strategy_close("two");
    }
    void play() {
        auto bars = at({100, 100, 100, 101, 101});
        bars[3].low = bars[3].close = 100;
        Script::play(bars);
    }
};

// One unit wins 0.8, one loses 0.2, and the third has paid 0.1. The loss and the fee are
// added first: 0.8 - 0.30000000000000004 is 0.5. One after the other they would leave the
// double above it.
struct OneSide final : Script {
    OneSide() : Script(CommissionType::CASH_PER_CONTRACT, .1, {{5, .30000000000000004, .5, 0}}) {}
    void call(int bar) override {
        if (bar == 0 || bar == 2 || bar == 4) strategy_entry("one", true, missing, missing, 1);
        if (bar == 1 || bar == 3) strategy_close("one");
    }
    void play() { Script::play(at({100, 100, 101, 101, 101, 101})); }
};

// Three units have paid one order's fee of 1 and close one by one, 10 higher. Each trade
// takes the ten digits of its own third. What they leave over stays among the losses.
constexpr double third = .3333333333, won = 10 - third - 1;
constexpr double paid[]{1 - third, 1 - third - third, 1 - third - third - third};

struct Shares final : Script {
    Shares() : Script(CommissionType::CASH_PER_ORDER, 1,
                      {{2, paid[0], won - paid[0], 20},
                       {3, paid[1], won + won - paid[1], 10},
                       {4, paid[2], won + won + won - paid[2], 0}}) {}
    void call(int bar) override {
        if (bar == 0) strategy_entry("all", true, missing, missing, 3);
        if (bar > 0 && bar < 4) strategy_close("all", {}, 1);
    }
    void play() { Script::play(at({100, 100, 110, 110, 110})); }
};

// An order costs 1.0000000004. One lot or one close that takes all of it pays ten digits, 1.
// That is a loss from the entry on, and two closes of the lot bear two thirds and one third
// of what it has paid. A close of two lots shares its fee as it was declared, so these thirds
// end in other digits. The numbers are derived from docs/order-machine.md, Equity.
// Red before: the account kept every digit of a fee that one lot or one close took whole.
struct OwnFee {
    const char* name;
    std::vector<double> orders; // units, below zero sold
    std::vector<std::pair<double, double>> fees; // of each trade, at its entry and at its exit
};

const OwnFee own_fees[]{
    {"a whole fee and one exit", {3, -3}, {{1, 1}}},
    {"a whole fee and two exits", {3, -2, -1}, {{.6666666667, 1}, {.3333333333, 1}}},
    {"two lots share a fee as declared", {1, 2, -3}, {{1, .3333333335}, {1, .6666666669}}},
};

struct WholeFee final : Strategy {
    const OwnFee& row;

    explicit WholeFee(const OwnFee& r)
        : Strategy(1000, CommissionType::CASH_PER_ORDER, 1.0000000004), row(r) {}

    void on_source_bar(const Bar& bar) override {
        const auto i = std::size_t(pine_bar_index());
        if (i == 1) {
            same("gross loss", gross_loss(), 1);
            same("equity of the account", source::OrderLinkTest::account(link_).equity(bar.close), 999);
        }
        if (i < row.orders.size()) strategy_order("order", row.orders[i] > 0, std::abs(row.orders[i]));
    }

    void play() {
        Strategy::play(at(std::vector<double>(row.orders.size() + 1, 100.)));
        REQUIRE(closed_trade_count() == row.fees.size());
        for (std::size_t i = 0; i < row.fees.size(); ++i) {
            const auto trade = closed_trade(i);
            same("entry fee", trade.entry_commission, row.fees[i].first);
            same("exit fee", trade.exit_commission, row.fees[i].second);
        }
    }
};

// These units fill at these prices, units below zero sold, all of them so many times over.
// Then the script prints its equity at the mark. The numbers are made up, the texts are
// derived from docs/order-machine.md, Equity. With the fees of the open lots added up anew,
// every text ends in other digits.
struct Printed {
    const char* name;
    double money;
    CommissionType kind;
    double fee, tick, step, point_value;
    std::vector<std::pair<double, double>> fills;
    std::size_t times;
    double mark;
    const char* equity;
};

constexpr auto percent = CommissionType::PERCENT, per_unit = CommissionType::CASH_PER_CONTRACT,
               per_order = CommissionType::CASH_PER_ORDER;

const Printed printed[]{
    {"three equal parts", 1000, per_order, 1, .01, 1, 1,
     {{3, 100}, {-1, 100}, {-1, 100}, {-1, 100}}, 1, 100, "996.0000000000"},
    {"the last part still held", 1000, per_order, 1, .01, 1, 1,
     {{3, 100}, {-1, 100}, {-1, 100}}, 1, 100, "997.0000000000"},
    {"the same sold", 1000, per_order, 1, .01, 1, 1,
     {{-3, 100}, {1, 100}, {1, 100}}, 1, 100, "997.0000000000"},
    {"a fee in percent", 5000000, percent, .0123, .01, 1, 1,
     {{1234, 1234.56}, {-411, 1240.31}, {-411, 1230.88}, {-412, 1236.5}}, 1, 1236.5,
     "5001275.0790720300"},
    {"tenths of a unit", 1000000, per_unit, .123457, .01, .1, 1,
     {{123456.7, 5}, {-41152.3, 5}, {-41152.1, 5}, {-41152.3, 5}}, 1, 5, "969516.8123780000"},
    {"a turn", 1000, per_order, 1, .01, 1, 1,
     {{3, 100}, {-1, 100}, {-1, 100}, {-5, 100}, {4, 100}}, 1, 100, "995.0000000000"},
    {"two lots", 5000, per_order, 2, .01, 1, 1,
     {{3, 100}, {7, 101}, {-2, 102}, {-3, 102}, {-1, 102}}, 1, 102, "5003.0000000003"},
    {"three equal parts, ten times", 1000, per_order, 1, .01, 1, 1,
     {{3, 100}, {-1, 100}, {-1, 100}, {-1, 100}}, 10, 100, "960.0000000000"},
    {"a point worth 50", 100000, per_order, 1, .25, 1, 50,
     {{3, 4000.25}, {-1, 4010.5}, {-1, 3990}}, 1, 4021.75, "101072.0000000000"},
};

struct Printer final : Strategy {
    const Printed& row;
    std::string text;

    explicit Printer(const Printed& r)
        : Strategy(r.money, r.kind, r.fee, r.tick, r.step, r.point_value), row(r) {}

    void on_source_bar(const Bar& bar) override {
        const auto i = std::size_t(pine_bar_index());
        if (i < row.fills.size() * row.times) {
            const double units = row.fills[i % row.fills.size()].first;
            strategy_order("order", units > 0, std::abs(units));
        } else {
            text = pine_str_tostring(current_equity() + open_profit(bar.close), "0.0000000000");
        }
    }

    void play() {
        std::vector<double> opens{row.fills.front().second};
        for (std::size_t i = 0; i < row.times; ++i)
            for (const auto& fill : row.fills) opens.push_back(fill.second);
        auto bars = at(opens);
        auto& last = bars.back();
        last.close = row.mark;
        last.high = std::max(last.open, row.mark);
        last.low = std::min(last.open, row.mark);
        Strategy::play(bars);
        if (text != row.equity) std::printf(" actual=%s expected=%s\n", text.c_str(), row.equity);
        CHECK(text == row.equity);
    }
};

// Two trades lose 4 and 6 with their fees, one wins 8, and a unit still held has paid 1.
// The average loss is the whole gross loss over the trades that lost, 11 / 2. The ratio and
// the expectancy are made from it, so the expectancy is the average trade, -3 / 3
// (docs/pages/metrics.md). While the last bar still forms, the held unit has no row in the
// list, and its fee counts all the same.
// Red before: the average left out what the held unit has paid, 10 / 2.
struct AverageLoss final : Strategy {
    const bool buy;

    explicit AverageLoss(bool b) : Strategy(1000, per_unit, 1), buy(b) {}

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i > 6) return;
        if (i % 2 == 0) strategy_entry("unit", buy, missing, missing, 1);
        else strategy_close("unit");
    }

    void play(bool forming) {
        std::vector<double> prices;
        for (const double move : {0., 0., -2., -2., -6., -6., 4., 4., 4.})
            prices.push_back(buy ? 100 + move : 100 - move);
        REQUIRE(set_realtime_tail(forming, int(prices.size())));
        Strategy::play(at(prices));
        ReportC report{};
        fill_report(&report);
        CHECK(report.trades_len == (forming ? 3 : 4));
        const auto& metrics = report.metrics;
        for (const auto* block : {&metrics.all, buy ? &metrics.longs : &metrics.shorts}) {
            CHECK(block->num_trades == 3 && block->num_losses == 2);
            same("gross loss", block->gross_loss, 11);
            same("average loss", block->avg_loss, 5.5);
            same("ratio of the averages", block->ratio_avg_win_avg_loss, 8 / 5.5);
            same("expectancy", block->expectancy, -1);
            same("average trade", block->avg_trade, -1);
        }
        BacktestEngine::free_report(&report);
    }
};
} // namespace

int main() {
    test("one running sum", [] { Running().play(); });
    test("the losses and the open fees first", [] { OneSide().play(); });
    test("each trade's own share", [] { Shares().play(); });
    for (const auto& row : own_fees) test(row.name, [&] { WholeFee(row).play(); });
    for (const auto& row : printed) test(row.name, [&] { Printer(row).play(); });
    for (const bool buy : {true, false}) {
        test("the average loss", [=] { AverageLoss(buy).play(false); });
        test("the average loss while the last bar forms", [=] { AverageLoss(buy).play(true); });
    }
    return failures == 0 ? 0 : 1;
}
