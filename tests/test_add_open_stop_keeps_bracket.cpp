// A same-side market add whose opening print already reaches the stop of the
// bracket standing on its entry leaves that bracket alone: the bracket exits
// at that open with the size it was placed for. Only this rule decides here:
// no fill in the run reverses a held position with a market entry of its own
// bracket, so the rule for a reversing entry's fill-bar leg cannot apply.
//
// The row (held long, opposite entry called before the add, the bar opening
// through the bracket's stop) and its three fills are taken from
// tests/test_issue_1228_open_fill_order.cpp, measured there on TradingView
// with owned scripts; nothing here is measured anew.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double add_na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t add_start = 90000000, add_period = 900000;

struct AddFill {
    std::string id;
    double closed, opened;
    bool at_open;
};

class AddOpenHost final : public source::PineStrategyHost {
public:
    AddOpenHost() {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 10000;
        cfg.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        cfg.default_qty_value = 5;
        cfg.pyramiding = 1;
        cfg.margin_long = cfg.margin_short = 100;
        cfg.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        cfg.commission_value = 0;
        cfg.process_orders_on_close = cfg.calc_on_order_fills = false;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1.0);
    }
    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("L", true);
        // The bracket stands from an earlier bar, far below the market.
        if (i == 1) strategy_exit("XL", "L", 250, bar.close - 50, add_na, add_na, add_na, 100, "XL");
        if (i == 2) {
            watching = true;
            // Its stop moves to one below the close; the next bar opens two below.
            strategy_exit("XL", "L", 250, bar.close - 1, add_na, add_na, add_na, 100, "XL");
            strategy_entry("S", false);
            strategy_entry("L", true);
        }
        if (i == 3) {
            watching = false;
            position = live_position_size();
            strategy_cancel_all();
            strategy_close_all();
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (!watching) return;
        fills.push_back({e.request().label, std::abs(e.closed_units), e.opened_units,
                         e.cursor.point.path_phase == NativePathPhase::Open
                         && e.interval_open_ms() == add_start + 3 * add_period});
    }
    bool watching = false;
    double position = add_na;
    std::vector<AddFill> fills;
};

int run_add_open_row() {
    AddOpenHost host;
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) {
        const double mark = i < 2 ? 100 : 150;
        const double open = i == 3 ? mark - 2 : mark;
        bars.push_back({open, open + 0.25, open - 0.25, open, 1000, add_start + i * add_period});
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    if (!host.last_error().empty()) {
        std::cerr << "add-open-stop NOT COMPARED: run error '" << host.last_error() << "' expected ''\n";
        return 2;
    }
    // Held 5; the size of one more entry at 150 is 3 (5 percent of equity 10250).
    const std::vector<AddFill> expected = {{"L", 0, 6, true}, {"S", 8, 0, true}, {"XL", 3, -2, true}};
    int failures = 0;
    for (const auto& want : expected) {
        bool found = false;
        for (const auto& got : host.fills)
            found = found || (got.id == want.id && got.closed == want.closed
                              && got.opened == want.opened && got.at_open == want.at_open);
        if (found) continue;
        std::cerr << "add-open-stop FAIL: expected fill " << want.id << " closed=" << want.closed
                  << " opened=" << want.opened << " at the open; observed";
        for (const auto& got : host.fills)
            std::cerr << ' ' << got.id << " closed=" << got.closed << " opened=" << got.opened
                      << " at_open=" << got.at_open << ';';
        std::cerr << '\n';
        ++failures;
    }
    if (host.position != -2) {
        std::cerr << "add-open-stop FAIL: position " << host.position << " expected -2\n";
        ++failures;
    }
    if (failures) return 1;
    std::cout << "add-open-stop PASS\n";
    return 0;
}
} // namespace

int main() { return run_add_open_row(); }
