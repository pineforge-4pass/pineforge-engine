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

int check_market_turn(const source::PineStrategyConfig& config) {
    // No stop: the ten-unit buy turns the short at the next open.
    // The seed needs 10 * 100 * 2 = 2000. At the open even 11 units cost
    // only 11 * 115 * 2 = 2530 against the 2550 at placement, so an early
    // call on the short would not price the turn out. The short loses
    // 10 * (115 - 100) * 2 = 300, leaving 2250 against 2300 on the new
    // long. Four times trunc(50 / 230) is zero, raised to one unit.
    // The remaining nine units need only 2070.
    const Case row{"market turn at the open", false, 2550.0, kDefaultUnits, kNaN, 115.0, true,
                   "turn-bar margin call shape read on a TradingView trade list (issue comment, "
                   "2026-12-09); bars invented, call size derived from the rule"};
    StopFillBook book(row, config);
    const Bar bars[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 900000},
        {100.0, 100.0, 100.0, 100.0, 1.0, 1800000},
        {115.0, 116.0, 113.0, 114.0, 1.0, 2700000},
    };
    book.run(bars, 3, "15", "15");
    const double position = book.live_position_size();
    if (!book.last_error().empty() || book.trade_count() != 2) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', closed trades %d expected 2, "
                     "position %.17g expected %.17g (%s)\n", row.name, book.last_error().c_str(),
                     book.trade_count(), position, kDefaultUnits - 1.0, row.basis);
        return 1;
    }

    const Trade seed = book.get_trade(0);
    const Trade call = book.get_trade(1);
    const double open = bars[kFillBar].open;
    const bool turned = !seed.is_long && seed.entry_id == "Seed" && seed.entry_bar_index == 1
        && seed.qty == row.seed_units && seed.exit_id == "Turn" && seed.exit_comment != "Margin call"
        && seed.exit_bar_index == kFillBar && seed.exit_price == open;
    const bool called = call.is_long && call.entry_id == "Turn" && call.entry_bar_index == kFillBar
        && call.entry_price == open && call.exit_comment == "Margin call" && call.qty == 1.0
        && call.exit_bar_index == kFillBar && call.exit_price == row.expected_call_price;
    if (!turned || !called || position != kDefaultUnits - 1.0) {
        std::fprintf(stderr,
                     "%s: FAIL %s: %s %s %.17g from bar %d -> %s '%s' on %d@%.17g, "
                     "expected short Seed %.17g from bar 1 -> Turn on %d@%.17g; "
                     "%s %s %.17g from %d@%.17g -> '%s' on %d@%.17g, "
                     "expected long Turn 1 from %d@%.17g -> 'Margin call' on %d@%.17g; "
                     "position %.17g expected %.17g\n",
                     row.name, row.basis, seed.is_long ? "long" : "short", seed.entry_id.c_str(),
                     seed.qty, seed.entry_bar_index, seed.exit_id.c_str(), seed.exit_comment.c_str(),
                     seed.exit_bar_index, seed.exit_price, row.seed_units, kFillBar, open,
                     call.is_long ? "long" : "short", call.entry_id.c_str(), call.qty,
                     call.entry_bar_index, call.entry_price, call.exit_comment.c_str(),
                     call.exit_bar_index, call.exit_price, kFillBar, open, kFillBar,
                     row.expected_call_price, position, kDefaultUnits - 1.0);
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
    failures += check_market_turn(zero);
    return failures == 0 ? 0 : 1;
}
