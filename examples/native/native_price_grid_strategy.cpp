// Pine-free native example: the instrument price grid (R5 lanes L8 and L8b).
//
// A declared 0.25 tick governs all five configurations below, including
// None. Prints count at the nearest tick (ties up); resting orders work at
// the tick toward their trigger region. Neither grid_rounding value changes
// that rule. Only None also permits a run without a tick.
//
//   c++ -std=c++17 native_price_grid_strategy.cpp -lpineforge_kernel -o price_grid
//
// Nothing here is PineScript: no codegen, no `src/source`, no `src/compat`.

#include <pineforge/native_host.hpp>

#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <variant>
#include <vector>

namespace {

namespace no = pineforge::native_order;

constexpr double kTick = 0.25;

class PriceGridExample : public pineforge::NativeStrategyHost {
private:
    int bars_ = 0;

    void on_native_run_begin() override { bars_ = 0; }

    void on_native_bar(const pineforge::Bar&,
                       const pineforge::NativeDecisionContext&) override {
        ++bars_;
        if (bars_ == 1) {
            // Two units at the market: filled at the next bar's open, 100.10 raw.
            submit({no::Transact{2.0}, "entry", "grid"});
            return;
        }
        if (bars_ == 2) {
            // Both levels are ladder prices, as a host that knows its
            // instrument spells them.
            no::Request target{no::Reduce{no::ExplicitUnits{1.0}}, "target", "grid"};
            target.trigger = no::Limit{100.75};
            submit(target);
            no::Request protect{no::Reduce{no::ExplicitUnits{1.0}}, "protect", "grid"};
            protect.trigger = no::Stop{99.50};
            submit(protect);
            return;
        }
        if (bars_ == 4) {
            // Flat again. Buy one tick above the previous high's 99.50 tick.
            no::Request breakout{no::Transact{1.0}, "breakout", "grid"};
            breakout.trigger = no::Stop{99.75};
            submit(breakout);
            return;
        }
        if (bars_ == 5 && physical_position().signed_units > 0.0) {
            submit({no::Flatten{}, "breakout-exit", "grid"});
        }
    }
};

pineforge::NativeRunSpec make_spec(const char* key, pineforge::NativePriceGrid grid,
                                   pineforge::NativeGridRounding rounding) {
    pineforge::NativeRunSpec spec;
    spec.identity.session_key = key;
    spec.identity.run_number = 1;
    // This example reads its whole event record once the run has ended, so
    // it keeps it all: the default, Window, keeps only what a host has not
    // yet acknowledged (native_acknowledge_events).
    spec.event_retention = pineforge::NativeEventRetention::Full;
    spec.input_tf = "15";
    spec.script_tf = "15";
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "futures";
    spec.currency = "USD";
    spec.basecurrency = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 10000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = kTick;
    spec.fee_kind = pineforge::NativeFeeKind::Percent;
    spec.fee_value = 0.0;
    spec.price_grid = grid;
    spec.grid_rounding = rounding;
    return spec;
}

constexpr std::int64_t kQuarter = 15LL * 60LL * 1000LL;

// open, high, low, close, volume, timestamp (Unix milliseconds). Sub-tick
// prints: 100.10 opens the entry, 100.80 reaches the target, 99.40 gaps
// under the 99.50 stop, 99.65 reaches the 99.75 breakout on the ladder,
// and 99.60 opens the breakout's exit.
const pineforge::Bar kBars[] = {
    {100.00, 100.20,  99.90, 100.10, 10.0, 0 * kQuarter},
    {100.10, 100.30, 100.05, 100.20, 10.0, 1 * kQuarter},
    {100.20, 100.80, 100.15, 100.70, 10.0, 2 * kQuarter},
    { 99.40,  99.45,  99.20,  99.30, 10.0, 3 * kQuarter},
    { 99.45,  99.65,  99.35,  99.60, 10.0, 4 * kQuarter},
    { 99.60,  99.62,  99.30,  99.40, 10.0, 5 * kQuarter},
};
constexpr int kBarCount = 6;

struct Fill {
    std::string label;
    double raw = 0.0;       // the opening print or the crossed order level
    double booked = 0.0;    // what the run settled
};

struct Mode {
    const char* name;
    pineforge::NativePriceGrid grid;
    pineforge::NativeGridRounding rounding;
};

bool on_ladder(double price) { return price == std::round(price / kTick) * kTick; }

bool run_mode(const Mode& mode, int& closed_trades) {
    PriceGridExample host;
    if (host.configure_native(make_spec(mode.name, mode.grid, mode.rounding)).status
        != pineforge::NativeSetupStatus::Applied) {
        std::cerr << mode.name << " configure: " << host.last_error() << '\n';
        return false;
    }
    host.run(kBars, kBarCount);
    if (host.native_state().kind != pineforge::NativeLifecycleKind::Completed) {
        std::cerr << mode.name << " run: " << host.last_error() << '\n';
        return false;
    }

    std::vector<Fill> fills;
    for (const auto& event : host.native_events(0)) {
        if (!event.command) continue;
        if (const auto* applied = std::get_if<no::ExecutionAppliedEvent>(&*event.command)) {
            fills.push_back({applied->request().label, applied->raw_price, applied->resolved_price});
        }
    }

    double net = 0.0;
    for (int i = 0; i < host.trade_count(); ++i) net += host.get_trade(i).pnl;

    std::printf("%-34s", mode.name);
    for (const auto& fill : fills) {
        std::printf(" %s %.2f->%.2f", fill.label.c_str(), fill.raw, fill.booked);
    }
    std::printf(" | trades=%d net=%+.2f\n", host.trade_count(), net);

    // expectation corrected: 3 or 5 fills -> 5 in every run, because the
    // declared tick counts both prints and triggers even under None.
    // 100.80 / 0.25 = 403.2 reaches tick 403; 99.65 / 0.25 = 398.6 reaches
    // tick 399. Both crossings report the level, unlike the gap at 99.40.
    static const std::vector<Fill> expected = {
        {"entry", 100.10, 100.00},         // 400.4 -> 400 ticks
        {"target", 100.75, 100.75},        // 403 ticks
        {"protect", 99.40, 99.50},         // 397.6 -> 398 ticks
        {"breakout", 99.75, 99.75},        // 399 ticks
        {"breakout-exit", 99.60, 99.50},   // 398.4 -> 398 ticks
    };
    constexpr double expected_net = (100.75 - 100.00) + (99.50 - 100.00) + (99.50 - 99.75);
    bool ok = true;
    if (std::fabs(net - expected_net) > 1e-9) {
        std::cerr << mode.name << ": expected net " << expected_net << ", got " << net << '\n';
        ok = false;
    }
    if (fills.size() != expected.size()) {
        std::cerr << mode.name << ": NOT COMPARED: expected " << expected.size() << " fills, got "
                  << fills.size() << '\n';
        return false;
    }
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const Fill& want = expected[i];
        if (fills[i].label != want.label || fills[i].raw != want.raw
            || fills[i].booked != want.booked) {
            std::cerr << mode.name << ": fill " << i << " expected " << want.label << ' '
                      << want.raw << "->" << want.booked << '\n';
            ok = false;
        }
        if (!on_ladder(fills[i].booked)) {
            std::cerr << mode.name << ": " << fills[i].label << " booked off the ladder\n";
            ok = false;
        }
    }
    closed_trades += host.trade_count();
    return ok;
}

}  // namespace

int main() {
    using pineforge::NativeGridRounding;
    using pineforge::NativePriceGrid;

    const Mode modes[] = {
        {"None", NativePriceGrid::None, NativeGridRounding::HalfUp},
        {"QuantizeFills/HalfUp", NativePriceGrid::QuantizeFills, NativeGridRounding::HalfUp},
        {"QuantizeFills/Directional", NativePriceGrid::QuantizeFills, NativeGridRounding::Directional},
        {"QuantizeFillsAndTriggers/HalfUp", NativePriceGrid::QuantizeFillsAndTriggers,
         NativeGridRounding::HalfUp},
        {"QuantizeFillsAndTriggers/Directional", NativePriceGrid::QuantizeFillsAndTriggers,
         NativeGridRounding::Directional},
    };

    // Each refusal gets a fresh host so neither can hide the other.
    const auto grid_is_refused = [](NativePriceGrid grid, double tick,
                                    pineforge::NativeRunSpecError expected) {
        PriceGridExample host;
        auto spec = make_spec("no-ladder", grid, NativeGridRounding::HalfUp);
        spec.price_tick = tick;
        const auto setup = host.configure_native(spec);
        const bool refused = setup.status == pineforge::NativeSetupStatus::Failed
            && setup.validation.error == expected
            && setup.validation.field == pineforge::NativeRunSpecField::PriceGrid;
        std::printf("grid %u with price_tick = %g: %s\n", static_cast<unsigned>(grid), tick,
                    refused ? "refused as expected" : "unexpected configure result");
        return refused;
    };
    bool ok = grid_is_refused(static_cast<NativePriceGrid>(3), kTick,
                              pineforge::NativeRunSpecError::UnknownPriceGrid);
    if (!grid_is_refused(NativePriceGrid::QuantizeFills, 0.0,
                         pineforge::NativeRunSpecError::GridRequiresPriceTick)) ok = false;
    if (!grid_is_refused(NativePriceGrid::QuantizeFillsAndTriggers, 0.0,
                         pineforge::NativeRunSpecError::GridRequiresPriceTick)) ok = false;

    int closed_trades = 0;
    for (const auto& mode : modes) {
        if (!run_mode(mode, closed_trades)) ok = false;
    }
    if (!ok) return 1;

    std::cout << "closed trades: " << closed_trades << '\n';
    return closed_trades > 0 ? 0 : 1;
}
