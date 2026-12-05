// A same-side market add whose opening print already reaches the stop of the
// bracket standing on its entry leaves that bracket alone: the bracket exits
// at that open with the size it was placed for. Only this rule decides here:
// no fill in the run reverses a held position with a market entry of its own
// bracket, so the rule for a reversing entry's fill-bar leg cannot apply.
//
// The row (held long, opposite entry called before the add, the bar opening
// through the bracket's stop), its expected fills and trades, and the
// comparison itself (the held size before the calls, the row counts, each fill
// in execution order, each trade, the position) are taken from
// tests/test_issue_1228_open_fill_order.cpp, measured there on TradingView
// with owned scripts; nothing here is measured anew.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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
    std::uint64_t ordinal = 0;
};
struct AddPortion { std::string entry, exit; bool was_long; double units; int born; };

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
            before = live_position_size();
            watching = true;
            // Its stop moves to one below the close; the next bar opens two below.
            strategy_exit("XL", "L", 250, bar.close - 1, add_na, add_na, add_na, 100, "XL");
            strategy_entry("S", false);
            strategy_entry("L", true);
        }
        if (i == 3) {
            watching = false;
            position = live_position_size();
            for (std::size_t j = 0; j < closed_trade_count(); ++j) {
                const auto t = get_trade(static_cast<int>(j));
                portions.push_back({t.entry_id, t.exit_id, t.is_long, t.qty, t.entry_bar_index});
                if (t.exit_bar_index != i) other_bar = true;
            }
            strategy_cancel_all();
            strategy_close_all();
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (!watching) return;
        auto id = e.request().label;
        if (id == "XL" && e.request().comment != id) id += ":wrong comment";
        fills.push_back({id, std::abs(e.closed_units), e.opened_units,
                         e.cursor.point.path_phase == NativePathPhase::Open
                         && e.interval_open_ms() == add_start + 3 * add_period, e.ordinal});
    }
    bool watching = false, other_bar = false;
    double before = add_na, position = add_na;
    std::vector<AddFill> fills;
    std::vector<AddPortion> portions;
};

int run_add_open_row() {
    const char* name = "add-open-stop";
    AddOpenHost read;
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) {
        const double mark = i < 2 ? 100 : 150;
        const double open = i == 3 ? mark - 2 : mark;
        bars.push_back({open, open + 0.25, open - 0.25, open, 1000, add_start + i * add_period});
    }
    read.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    // Held 5; one more entry at 150 is 3 units (5 percent of equity 10250).
    const double seed = 5, own = 3;
    const std::vector<AddFill> fills = {{"L", 0, own * 2, true}, {"S", seed + own, 0, true},
                                        {"XL", own, own - seed, true}};
    const std::vector<AddPortion> portions = {{"L", "S", true, seed, 1}, {"L", "S", true, own, 3},
                                              {"L", "XL", true, own, 3}};
    const double position = own - seed;
    if (!read.last_error().empty() || read.before != seed || std::isnan(read.position)) {
        std::fprintf(stderr, "NOT COMPARED %s: seed %g expected %g, position %g expected %g, error %s\n",
                     name, read.before, seed, read.position, position, read.last_error().c_str());
        return 1;
    }
    if (read.fills.size() != fills.size() || read.portions.size() != portions.size()) {
        std::fprintf(stderr, "FAIL %s: fills %zu expected %zu, trades %zu expected %zu; "
                     "NOT COMPARED: row counts differ\n", name, read.fills.size(),
                     fills.size(), read.portions.size(), portions.size());
        return 1;
    }
    // A close can notify its child during its own callback. The broker
    // ordinal names the execution order even for nested notifications.
    std::sort(read.fills.begin(), read.fills.end(),
              [](const AddFill& a, const AddFill& b) { return a.ordinal < b.ordinal; });
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const auto& a = read.fills[i]; const auto& b = fills[i];
        if (a.id != b.id || a.closed != b.closed || a.opened != b.opened || a.at_open != b.at_open) {
            std::fprintf(stderr, "FAIL %s fill %zu: %s %g/%g open=%d expected %s %g/%g open=%d\n",
                         name, i, a.id.c_str(), a.closed, a.opened, a.at_open,
                         b.id.c_str(), b.closed, b.opened, b.at_open);
            return 1;
        }
    }
    for (std::size_t i = 0; i < portions.size(); ++i) {
        const auto& a = read.portions[i]; const auto& b = portions[i];
        if (a.entry != b.entry || a.exit != b.exit || a.was_long != b.was_long
            || a.units != b.units || a.born != b.born || read.other_bar) {
            std::fprintf(stderr, "FAIL %s trade %zu: %s/%s long=%d qty=%g bar=%d "
                         "expected %s/%s long=%d qty=%g bar=%d\n", name, i,
                         a.entry.c_str(), a.exit.c_str(), a.was_long, a.units, a.born,
                         b.entry.c_str(), b.exit.c_str(), b.was_long, b.units, b.born);
            return 1;
        }
    }
    if (read.position != position) {
        std::fprintf(stderr, "FAIL %s: position %g expected %g\n", name, read.position, position);
        return 1;
    }
    std::cout << "add-open-stop PASS\n";
    return 0;
}
} // namespace

int main() { return run_add_open_row(); }
