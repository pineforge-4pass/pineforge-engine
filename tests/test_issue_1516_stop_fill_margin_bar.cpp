// Owned-script TradingView reading measured on TradingView 2026-12-09: an
// inside-bar stop fill is called on its fill bar at the first adverse path
// point.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kPointValue = 2.0;
constexpr double kDefaultUnits = 10.0;
constexpr int kFillBar = 2;

struct Case {
    const char* name;
    bool seed_long;
    double capital;
    double seed_units;
    double stop;
    double expected_call_price;
    bool expect_call;
    const char* basis;
    double expected_turn_fee = 0.0;
};

class StopFillBook final : public source::PineStrategyHost {
public:
    StopFillBook(const Case& row, source::PineStrategyConfig config) : row_(row) {
        attach_pine_execution_adapter();
        config.initial_capital = row.capital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = kDefaultUnits;
        config.margin_long = config.margin_short = 100.0;
        config.slippage = 0;
        config.pyramiding = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(kPointValue);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0)
            strategy_entry("Seed", row_.seed_long, kNaN, kNaN, row_.seed_units);
        if (index == 1)
            strategy_entry("Turn", !row_.seed_long, kNaN, row_.stop, kDefaultUnits);
        if (index == 3) {
            strategy_close("Turn", "finish");
        }
    }

    double turn_fee = kNaN;
private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "Turn") turn_fee = event.current_ticket;
    }
    const Case& row_;
};

int check_case(const Case& row, const source::PineStrategyConfig& config) {
    StopFillBook book(row, config);
    const std::vector<Bar> bars = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 900000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 1800000},
        {100.0, 103.0, 98.0, 100.0, 1.0, 2700000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 3600000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 4500000},
    };
    book.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!book.last_error().empty()) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '' (%s)\n",
                     row.name, book.last_error().c_str(), row.basis);
        return 1;
    }

    if (book.turn_fee != row.expected_turn_fee) {
        std::fprintf(stderr, "%s: NOT COMPARED: turn fee %.17g expected %.17g (%s)\n",
                     row.name, book.turn_fee, row.expected_turn_fee, row.basis);
        return 1;
    }
    int calls = 0;
    double called_units = 0.0;
    int called_bar = -1;
    double called_price = kNaN;
    for (int index = 0; index < book.trade_count(); ++index) {
        const Trade trade = book.get_trade(index);
        if (trade.entry_id != "Turn" || trade.exit_comment != "Margin call") continue;
        ++calls;
        called_units += trade.qty;
        called_bar = trade.exit_bar_index;
        called_price = trade.exit_price;
    }
    if (row.expect_call) {
        if (calls != 1 || called_units != 1.0 || called_bar != kFillBar
            || called_price != row.expected_call_price) {
            std::fprintf(stderr,
                         "%s: FAIL %s: calls %d expected 1, units %.17g expected 1, "
                         "bar %d expected %d, price %.17g expected %.17g\n",
                         row.name, row.basis, calls, called_units, called_bar, kFillBar,
                         called_price, row.expected_call_price);
            return 1;
        }
    } else if (calls != 0) {
        std::fprintf(stderr, "%s: FAIL %s: calls %d expected 0\n",
                     row.name, row.basis, calls);
        return 1;
    }
    std::fprintf(stderr, "%s: PASS %s\n", row.name, row.basis);
    return 0;
}

}  // namespace

int main() {
    source::PineStrategyConfig per_contract;
    per_contract.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
    per_contract.commission_value = 0.02;
    // The seed pays 0.20, so the sending bar covers the stop by 14.80. The turn
    // loses 20 on the short and pays 0.40 on 20 contracts: 2014.40 remains
    // against 2020 at the fill. At the high both equity and margin rise by 40.
    // Four times trunc(5.60 / 206) is zero, raised to one unit at the high.
    const Case long_turn{"long stop reversal inside bar", false, 2035.0, 10.0, 101.0, 103.0, true,
                         "measured on TradingView with owned scripts (2026-12-09), 0.02 per contract", 0.40};
    int failures = check_case(long_turn, per_contract);

    source::PineStrategyConfig zero;
    zero.commission_type = static_cast<int>(CommissionType::PERCENT);
    zero.commission_value = 0.0;
    const Case cases[] = {
        // Owned-script TradingView reading measured on TradingView 2026-12-09.
        {"short stop reversal inside bar", true, 2000.0, 9.0, 99.0, 103.0, true,
         "owned-script TradingView reading measured on TradingView 2026-12-09"},
        // Owned-script TradingView reading measured on TradingView 2026-12-09.
        {"stop fill without later breach", false, 2060.0, 10.0, 101.0, 0.0, false,
         "owned-script TradingView reading measured on TradingView 2026-12-09"},
        {"inside stop already short at fill", false, 2030.0, 10.0, 101.0, 103.0, true,
         "measured on TradingView with owned scripts (2026-12-09), zero commission"},
    };
    for (const auto& row : cases) failures += check_case(row, zero);
    return failures == 0 ? 0 : 1;
}
