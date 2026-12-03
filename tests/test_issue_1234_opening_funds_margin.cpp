#include "l8d_twin_support.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace pineforge;
using l8d_test::missing;

namespace {
constexpr double signal_price = 20.0;

struct Order {
    double capital;
    double prior;  // Negative for a short.
    bool buy;
    double quantity;  // Omitted for 100 percent of equity.
    double next_open;
    CommissionType fee_type = CommissionType::PERCENT;
    double fee = 0.0;
    double prior_price = signal_price;
};

struct Outcome {
    double position;
    bool prior_exit = false;
    double called = 0.0;
};

class EntrySequence final : public source::PineStrategyHost {
public:
    explicit EntrySequence(const Order& order) : order_(order) {
        auto config = l8d_test::fixed_config(order.capital, 1.0, 1);
        if (std::isnan(order.quantity)) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = 100.0;
        }
        config.commission_type = static_cast<int>(order.fee_type);
        config.commission_value = order.fee;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        positions.push_back(live_position_size());
        if (pine_bar_index() == 0 && order_.prior != 0.0)
            strategy_entry("First", order_.prior > 0.0, missing, missing, std::abs(order_.prior));
        if (pine_bar_index() == 2)
            strategy_entry("Entry", order_.buy, missing, missing, order_.quantity);
    }

    std::vector<double> positions;
    int entry_fills = 0;
    double entry_opened = 0.0;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "Entry") {
            ++entry_fills;
            entry_opened = std::abs(event.opened_units);
        }
    }
    const Order& order_;
};

int failures = 0;

void check(const char* row, const Order& order, const Outcome& want) {
    const int before = failures;
    EntrySequence strategy(order);
    SymInfo symbol{};
    symbol.type = "futures";
    symbol.pointvalue = 50.0;
    symbol.mintick = 1.0;
    symbol.qty_step = 1.0;
    const Bar bars[] = {
        l8d_test::point(order.prior_price, 60'000),
        l8d_test::point(order.prior_price, 120'000),
        l8d_test::point(signal_price, 180'000),
        l8d_test::point(order.next_open, 240'000),
        l8d_test::point(order.next_open, 300'000),
    };
    strategy.run(bars, 5, "1", "1", {}, symbol);
    if (!strategy.last_error().empty() || strategy.positions.size() != 5) {
        std::fprintf(stderr, "%s: NOT COMPARED: bars %zu expected 5, error '%s' expected ''\n",
                     row, strategy.positions.size(), strategy.last_error().c_str());
        ++failures;
        return;
    }
    const auto expect = [&](const char* field, double actual, double expected) {
        if (actual != expected) {
            std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", row, field, actual, expected);
            ++failures;
        }
    };
    expect("before first order", strategy.positions[0], 0);
    expect("first fill bar", strategy.positions[1], order.prior);
    expect("order bar", strategy.positions[2], order.prior);
    expect("fill bar", strategy.positions[3], want.position);
    expect("last bar", strategy.positions[4], want.position);
    const double opened = want.prior_exit || order.prior == 0.0
        ? std::abs(want.position) + want.called : 0.0;
    expect("entry fills", strategy.entry_fills, want.prior_exit || opened > 0.0);
    expect("whole opening", strategy.entry_opened, opened);

    const int trades = static_cast<int>(want.prior_exit) + static_cast<int>(want.called > 0.0);
    if (strategy.trade_count() != trades) {
        std::fprintf(stderr, "%s: FAIL trades %d expected %d; trade details NOT COMPARED\n",
                     row, strategy.trade_count(), trades);
        ++failures;
        return;
    }
    if (want.prior_exit) {
        const auto& prior = strategy.get_trade(0);
        expect("first entry id", prior.entry_id == "First", true);
        expect("reversal exit id", prior.exit_id == "Entry", true);
        expect("reversal exit", prior.exit_comment != "Margin call", true);
        expect("first side", prior.is_long, order.prior > 0.0);
        expect("first size", prior.qty, std::abs(order.prior));
        expect("first entry bar", prior.entry_bar_index, 1);
        expect("first exit bar", prior.exit_bar_index, 3);
        expect("reversal price", prior.exit_price, order.next_open);
    }
    if (want.called > 0.0) {
        const auto& call = strategy.get_trade(trades - 1);
        expect("called entry id", call.entry_id == "Entry", true);
        expect("call reason", call.exit_comment == "Margin call", true);
        expect("called side", call.is_long, order.buy);
        expect("call size", call.qty, want.called);
        expect("entry bar", call.entry_bar_index, 3);
        expect("call bar", call.exit_bar_index, 3);
        expect("entry price", call.entry_price, order.next_open);
        expect("call price", call.exit_price, order.next_open);
    }
    if (failures == before) std::printf("%s: PASS\n", row);
}
}  // namespace

int main() {
    for (const bool buy : {true, false}) {
        // Measured on TradingView with owned scripts (2026-12-03)
        check(buy ? "O1 order time long" : "O1 order time short",
              {1500, 0, buy, 2, 14}, {0});
        // Measured on TradingView with owned scripts (2026-12-03)
        check(buy ? "O2 order time into long" : "O2 order time into short",
              {1500, buy ? -1.0 : 1.0, buy, 2, 14}, {0, true});
        // Measured on TradingView with owned scripts (2026-12-03)
        check(buy ? "O3 funded order long" : "O3 funded order short",
              {3000, 0, buy, 2, 14}, {buy ? 2.0 : -2.0});
    }
    // Four contracts at the signal; at 21 they cost 100 more than these funds.
    const double funds = 4100.0;
    // Measured on TradingView with owned scripts (2026-12-03)
    check("D1 fill time long over budget", {funds, 0, true, missing, 21}, {0});
    // Measured on TradingView with owned scripts (2026-12-03)
    check("D2 fill time long covered", {funds, 0, true, missing, 16}, {4});
    // Measured on TradingView with owned scripts (2026-12-03)
    check("D3 fill time reversal keeps short",
          {funds - 200, -1, true, missing, 21, CommissionType::PERCENT, 0, 24}, {-1});
    // Measured on TradingView with owned scripts (2026-12-03)
    check("D4 fill time short over budget", {4000, 0, false, missing, 21}, {0});

    // #1234: the opening fee moves the reversal across a whole contract.
    check("F1 entry bar into long",
          {14700, -5, true, 12, 24, CommissionType::PERCENT, 3}, {8, true, 4});
    // #1234: one fee crosses a whole contract; the other needs the minimum call.
    check("F2 entry bar percent fee",
          {12000, 0, true, 12, 20, CommissionType::PERCENT, 10}, {8, false, 4});
    // #1234
    check("F2 entry bar cash per contract",
          {12000, 0, true, 12, 20, CommissionType::CASH_PER_CONTRACT, 75}, {11, false, 1});
    // #1234: one order fee is shared by the closing and opening sides.
    check("F3 entry bar into short",
          {13050, 12, false, 12, 18, CommissionType::CASH_PER_ORDER, 1000}, {-8, true, 4});
    // #1234: the smaller opening is covered after its fee.
    check("G1 entry bar covered reversal",
          {14700, -5, true, 10, 24, CommissionType::PERCENT, 3}, {10, true});
    // not measured on TradingView; both the reversal rule and the contract rule call here
    check("ovl1 entry bar one contract into long",
          {1500, -1, true, 1, 24, CommissionType::PERCENT, 10}, {0, true, 1});
    return failures == 0 ? 0 : 1;
}
