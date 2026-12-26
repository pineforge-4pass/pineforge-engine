#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double capital = 100'000.0;
constexpr double percent = 10.0;
constexpr double fee_percent = 0.01;
// The limit lies below every price of the bars, so the bracket sells at the next price that it sees.
constexpr double target = 19.90;
constexpr double stop = 19.00;

struct Fill {
    std::string id;
    NativePathPhase phase;
    double fraction, raw, booked, opened, closed, equity;
};

class Host final : public source::PineStrategyHost {
public:
    Host() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = percent;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = fee_percent;
        config.calc_on_order_fills = true;
        config.process_orders_on_close = false;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    std::array<std::vector<Fill>, 2> rows;

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const auto point = current_execution_point();
        if (!point) return;
        // The calculation after a fill stands at the end of a leg; the closing one at none.
        if (point->decision.coordinate.path_phase == NativePathPhase::None) {
            if (i == 0) strategy_entry("Long", true);
            // Carry the long and its marketable limit into the following open.
            if ((i == 1 || i == 2) && signed_position_size() > 0.0)
                strategy_exit("Risk", "Long", target, stop);
            return;
        }
        if (i != 2 && i != 3) return;
        if (signed_position_size() == 0.0) strategy_entry("Long", true);
        // Re-arm after the opening buy. The next buy carries through to the chart close.
        else if (trade_count() % 2 == 1) strategy_exit("Risk", "Long", target, stop);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        const int i = fill.interval_index();
        if (i != 2 && i != 3) return;
        rows[i - 2].push_back({fill.request().label, fill.cursor.point.path_phase, fill.cursor.t,
                               fill.raw_price, fill.resolved_price, fill.opened_units, fill.closed_units,
                               native_marked_equity(fill.resolved_price)});
    }
};

bool expect(const char* bar, const char* field, double actual, double wanted) {
    if (std::abs(actual - wanted) <= 1e-9) return true;
    std::fprintf(stderr, "FAIL %s %s: got %.12g, expected %.12g\n", bar, field, actual, wanted);
    return false;
}

bool check_units(const char* bar, const Fill& sale, const Fill& buy, double expected_fill) {
    if (!std::isfinite(sale.equity) || sale.equity <= 0.0) {
        std::fprintf(stderr, "NOT COMPARED %s units: expected positive flat equity, got %.12g\n", bar, sale.equity);
        return false;
    }
    // At these equity values ten-significant-digit cash rounding cannot change the whole-unit floor.
    const double budget = sale.equity * percent / 100.0;
    const double unit_cost = expected_fill * (1.0 + fee_percent / 100.0);
    return expect(bar, "re-entry units", buy.opened, std::floor(budget / unit_cost));
}

bool aligned(const char* bar, const std::vector<Fill>& fills) {
    if (fills.size() != 4) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 4 fills, got %zu\n", bar, fills.size());
        return false;
    }
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const bool buy = i % 2 == 1;
        const auto& f = fills[i];
        const bool side = buy ? f.opened > 0 && f.closed == 0 : f.closed > 0 && f.opened == 0;
        if (f.id != (buy ? "Long" : "Risk") || !side) {
            std::fprintf(stderr, "NOT COMPARED %s fill %zu: expected %s, got %s (opened %.12g, closed %.12g)\n",
                         bar, i + 1, buy ? "Long buy" : "Risk sale", f.id.c_str(), f.opened, f.closed);
            return false;
        }
    }
    return true;
}

bool check(const char* bar, const std::vector<Fill>& fills, double open_tick, double raw_low,
           double low_tick, double high) {
    if (!aligned(bar, fills)) return false;
    const auto at_open = [](const Fill& f) {
        // Derived from version 5 rule 1; the earlier phase was not measured.
        return f.phase == NativePathPhase::Open;
    };
    bool ok = expect(bar, "opening sale at open", at_open(fills[0]), true);
    ok &= expect(bar, "first buy at open", at_open(fills[1]), true);
    ok &= expect(bar, "opening sale", fills[0].booked, open_tick);
    ok &= expect(bar, "opening buy", fills[1].booked, open_tick);
    ok &= check_units(bar, fills[0], fills[1], open_tick);
    ok &= expect(bar, "limit raw print", fills[2].raw, raw_low);
    // Derived from version 5 rule 1; the earlier phase was not measured.
    ok &= expect(bar, "limit at low", fills[2].phase == NativePathPhase::Low && fills[2].fraction == 0, true);
    ok &= expect(bar, "marketable limit", fills[2].booked, low_tick);
    // Derived from version 5 rule 1; the earlier phase was not measured.
    ok &= expect(bar, "re-entry at high", fills[3].phase == NativePathPhase::High && fills[3].fraction == 0, true);
    ok &= expect(bar, "market re-entry", fills[3].booked, high);
    ok &= check_units(bar, fills[2], fills[3], high);
    return ok;
}
} // namespace

int main() {
    // Made-up prices. The last two bars open nearer to the low than to the high, so the way goes open,
    // low, high. Their opens and lows lie between two ticks, one bar's nearer to the tick below, the
    // other's nearer to the one above; the highs lie on a tick.
    const Bar bars[] = {
        {20.00,  20.02, 19.98,  20.00, 1000,   900'000}, // Signal.
        {20.01,  20.03, 19.99,  20.02, 1000, 1'800'000}, // Market entry at open; bracket at close.
        {20.013, 20.06, 19.994, 20.05, 1000, 2'700'000},
        {20.047, 20.09, 20.026, 20.08, 1000, 3'600'000},
    };
    Host host;
    host.run(bars, 4, "15", "15", false);
    if (host.last_run_status() != 0 || !host.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED A/B: expected status 0 and no error, got %d (%s)\n",
                     host.last_run_status(), host.last_error().c_str());
        return 1;
    }
    // expectation corrected: the ticks of the old bars -> those below, because the prices are made up.
    const bool a = check("A", host.rows[0], 20.01, bars[2].low, 19.99, 20.06);
    const bool b = check("B", host.rows[1], 20.05, bars[3].low, 20.03, 20.09);
    return a && b ? 0 : 1;
}
