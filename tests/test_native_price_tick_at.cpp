// SPDX-License-Identifier: Apache-2.0
#include <pineforge/native_host.hpp>

#include <iomanip>
#include <iostream>
#include <variant>

namespace {
using namespace pineforge;

struct Host final : NativeStrategyHost {
    bool current = false;
    bool accepted = false;

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index != (current ? 1 : 0)) return;
        const auto order = submit({native_order::Transact{1}, "entry", ""});
        accepted = order.status == native_order::SubmitStatus::Accepted && order.handle;
        if (accepted && current) {
            const auto result = execute_current({*order.handle, NativeCurrentPriceRule::NearestTick});
            accepted = std::holds_alternative<native_order::ExecutionAppliedEvent>(result);
        }
    }

    bool check(double price, double tick, double mark) const {
        const double actual = price_tick_at(price);
        const double rounded = round_to_mintick(price);
        const double grid = tick_grid_price(price);
        if (actual == tick && rounded == mark && grid == mark) return true;
        std::cerr << "FAIL native price " << price << ": expected tick " << tick
                  << ", rounded and grid prices " << mark << "; got " << actual
                  << ", " << rounded << " and " << grid << '\n';
        return false;
    }
};

bool host_prices() {
    Host host;
    host.set_syminfo_mintick(0.1);
    const double thresholds[] = {1, 2};
    const double ticks[] = {0.125, 0.25, 0.5};
    host.set_price_tick_table(thresholds, ticks, 2);
    // expectation corrected: 0.1 -> 0.125/0.25/0.5, because of the
    // host tick table restore (issue 1189, release 1.16.0 behaviour); no TradingView reading applies to a native host
    return host.check(0.3, 0.125, 0.25) && host.check(1, 0.25, 1)
        && host.check(1.25, 0.25, 1.25) && host.check(2.14, 0.5, 2);
}

bool fill_and_mark(bool rich) {
    Host host;
    host.current = rich;
    NativeRunSpec spec;
    spec.identity = {"tick-bands", 1};
    spec.input_tf = spec.script_tf = "15";
    spec.tickerid = "TEST:BANDS";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 10000;
    spec.point_value = spec.account_fx = spec.price_tick = 1;
    if (!rich) spec.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.report_open_position_at_end = true;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "NOT COMPARED native: expected setup Applied, got status "
                  << static_cast<int>(setup.status) << " error "
                  << static_cast<int>(setup.validation.error) << '\n';
        return false;
    }
    SymInfo symbol;
    symbol.mintick = spec.price_tick;
    const Bar chart[] = {
        {99, 99, 99, 99, 1000, 1704067200000LL},
        {102.75, 103, 102, 102.75, 1000, 1704068100000LL},
        {99, 99, 98, 98.5, 1000, 1704069000000LL},
    };
    const double thresholds[] = {100};
    const double ticks[] = {0.5, 5};
    host.set_price_tick_table(thresholds, ticks, 1);
    if (rich) {
        // The facts of this call are shown to prepare_native_begin and change
        // nothing by themselves, so the host keeps the table it was given.
        host.run(chart, 3, "15", "15", InputsMap{}, symbol);
    } else {
        host.run(chart, 3);
    }
    const char* path = rich ? "rich" : "setter";
    const bool completed = host.native_state().kind == NativeLifecycleKind::Completed;
    if (!completed || !host.accepted || host.last_run_status() || !host.last_error().empty()
        || host.report_trade_count() != 1 || host.live_position_size() != 1) {
        std::cerr << "NOT COMPARED native " << path << ": expected completed, accepted, status 0, "
                     "no error, one report row and one unit; got "
                  << completed << ' ' << host.accepted << ' ' << host.last_run_status() << " '"
                  << host.last_error() << "' " << host.report_trade_count() << ' '
                  << host.live_position_size() << '\n';
        return false;
    }
    const auto row = host.get_report_trade(0);
    const bool below = host.check(98.625, 0.5, 98.5);
    const bool above = host.check(102.75, 5, 105);
    // The run's own grid has the unit tick. The order that trades at once asks
    // for the quote "on the instrument's nearest tick" (native_host.hpp,
    // NativeCurrentPriceRule), and at 102.75 that tick is 5. The mark of the
    // position still open takes the instrument's tick as well: 0.5 at 98.5.
    // expectation corrected: 103 -> 105 for it, because the rule reads the
    // instrument's own tick again, as in 1.16.0, and not the run's.
    // expectation corrected: 99 -> 98.5 for the mark, because "a price is
    // rounded with the tick of the band that holds it" (pineforge.h of 1.16.0,
    // strategy_set_syminfo_tick_table).
    const double entry = rich ? 105 : 103;
    if (!row.open_at_end || row.entry_price != entry || row.exit_price != 98.5) {
        std::cerr << "FAIL native " << path << ": expected open row, fill " << entry << ", mark 98.5; got "
                  << row.open_at_end << ' ' << row.entry_price << ' ' << row.exit_price << '\n';
        return false;
    }
    return below && above;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    const bool prices = host_prices();
    const bool setter = fill_and_mark(false);
    const bool rich = fill_and_mark(true);
    return prices && setter && rich ? 0 : 1;
}
