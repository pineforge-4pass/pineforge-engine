// Pine-free native example: an account-currency FX curve and a margin call.
//
// A JPY account (3,000,000 JPY) holds 750 shares of a USD-quoted stock on a
// maintenance-only margin model: no opening requirement on the long side,
// a 10 % maintenance requirement.
// Every money figure converts quote -> account at the rate in force, and the
// run declares that rate as a curve rather than one scalar:
//
//   before the first point   150 JPY/USD   (NativeRunSpec::account_fx)
//   at bar 2's open          150           restates the rate: NOT a step
//   at bar 4's open          160           a step: the yen weakens
//
// The requirement carries the rate -- required(P) = Q * P * fx * 10 % -- so the
// step moves the account toward its maintenance line while no price moves.
// Each bar keeps the rate at its open. Bar 3 still uses 150 at its close,
// even though that instant is also bar 4's open. The roll belongs to bar 4.
//
// The liquidation level is the price where the marked equity meets the
// requirement. With K = 3,000,000 - 20,250 (the entry fee, paid at 150):
//
//   L(fx) = (180.00 * 750 * fx - K) / (750 * fx * 0.9)
//   L(150) = 170.5703...     L(160) = 172.4097...
//
// Bar 5 crashes to 171.50: through L(160), not through L(150). With the step
// the machine sells 140 shares; the same run with a curve that never steps
// liquidates nothing. The rate moved the line, not the price.
//
//   c++ -std=c++17 native_fx_roll_strategy.cpp -lpineforge_kernel -o fx_roll
//
// Nothing here is PineScript: no codegen, no `src/source`, no `src/compat`.

#include <pineforge/native_host.hpp>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <optional>

namespace {

namespace no = pineforge::native_order;

constexpr std::int64_t kQuarter = 15LL * 60LL * 1000LL;
constexpr double kUnits = 750.0;
constexpr double kEntryPrice = 180.00;
constexpr double kFeePercent = 0.1;          // 0.1 % of the account notional
constexpr double kCapital = 3000000.0;       // JPY
constexpr double kMaintenance = 0.10;
constexpr int kRollBar = 4;

// The account after the entry: the capital less the entry fee, paid at 150.
constexpr double kBase = kCapital - kUnits * kEntryPrice * 150.0 * kFeePercent / 100.0;

// The hand-solved liquidation level at an account rate.
double level(double fx) {
    return (kEntryPrice * kUnits * fx - kBase) / (kUnits * fx * (1.0 - kMaintenance));
}

bool near(double value, double expected, double tolerance) {
    return std::isfinite(value) && std::fabs(value - expected) <= tolerance;
}

class FxRollExample : public pineforge::NativeStrategyHost {
public:
    std::optional<double> level_bar2;      // native_liquidation_price() at bar 2
    std::optional<double> level_bar4;      // ... and at bar 4, after the step
    std::optional<no::MarginCallEvent> margin_call;

private:
    int bar_ = -1;

    void on_native_run_begin() override { bar_ = -1; }

    void on_native_bar(const pineforge::Bar&,
                       const pineforge::NativeDecisionContext&) override {
        ++bar_;
        if (bar_ == 0) submit({no::Transact{kUnits}, "entry", "fx-roll"});
        if (bar_ == 2) level_bar2 = native_liquidation_price();
        if (bar_ == 3) assert(native_liquidation_price() == level_bar2);
        if (bar_ == kRollBar) {
            assert(physical_position().signed_units == kUnits);
            level_bar4 = native_liquidation_price();
        }
    }

    void on_margin_call(const no::MarginCallEvent& event) override {
        if (!margin_call) margin_call = event;
    }
};

pineforge::NativeRunSpec make_spec() {
    pineforge::NativeRunSpec spec;
    spec.identity.session_key = "native-fx-roll-example";
    spec.identity.run_number = 1;
    spec.input_tf = "15";
    spec.script_tf = "15";
    spec.ticker = "ACME";
    spec.tickerid = "TEST:ACME";
    spec.type = "stock";
    spec.currency = "USD";            // the instrument's quote currency
    spec.basecurrency = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = kCapital;  // the account, in JPY
    spec.point_value = 1.0;
    spec.account_fx = 150.0;          // JPY per USD before the curve's first point
    spec.price_tick = 0.05;
    spec.fee_kind = pineforge::NativeFeeKind::Percent;
    spec.fee_value = kFeePercent;     // a percent: 0.1 %
    spec.quantity_grid = 1.0;

    // Maintenance-only on the long side: initial_long 0.0 leaves opening
    // admission to the host. Each side must declare a requirement, so the
    // short side keeps an ordinary one.
    pineforge::NativeMarginModel margin;
    margin.initial_long = 0.0;
    margin.initial_short = 0.5;
    margin.maintenance_long = kMaintenance;
    // At 171.50 the shortfall is 98,250 JPY. Cutting just 35 whole
    // shares would leave the account short (rules :220, :223).
    // At 2,744 JPY per share, selling 4 * 35 leaves 610 shares covered.
    margin.shortfall_multiple = 4.0;
    spec.margin = margin;
    return spec;
}

// open, high, low, close, volume, timestamp (Unix milliseconds).
const pineforge::Bar kBars[] = {
    {179.85, 180.10, 179.70, 179.95,  900.0, 0 * kQuarter},   // submit 750 shares
    {180.00, 180.20, 179.80, 180.10, 1200.0, 1 * kQuarter},   // filled at 180.00
    {180.10, 180.30, 179.85, 180.15,  900.0, 2 * kQuarter},   // the restating point
    {180.15, 180.35, 179.80, 179.90,  900.0, 3 * kQuarter},   // 150 through the close
    {179.90, 180.05, 179.65, 179.70, 1200.0, 4 * kQuarter},   // 160 from this open
    {179.40, 179.45, 171.50, 172.00, 3000.0, 5 * kQuarter},   // the crash
    {172.00, 172.35, 171.70, 172.15,  900.0, 6 * kQuarter},
};
constexpr int kBarCount = 7;

pineforge::NativeFxCurve curve(bool step) {
    pineforge::NativeFxCurve fx;
    fx.effective_from_ms.push_back(2 * kQuarter);
    fx.account_per_quote.push_back(150.0);
    if (step) {
        fx.effective_from_ms.push_back(4 * kQuarter);
        fx.account_per_quote.push_back(160.0);
    }
    return fx;
}

// Configure, stage the curve while the host is Ready, run.
void run(FxRollExample& host, bool step) {
    const auto setup = host.configure_native(make_spec());
    assert(setup.status == pineforge::NativeSetupStatus::Applied);
    const auto staged = host.configure_native_fx_curve(curve(step));
    assert(staged.status == pineforge::NativeSetupStatus::Applied);
    host.run(kBars, kBarCount);
    assert(host.native_state().kind == pineforge::NativeLifecycleKind::Completed);
}

}  // namespace

int main() {
    // --- the curve steps 150 -> 160 ------------------------------------------
    FxRollExample stepped;
    run(stepped, true);

    // The level moved with the rate.
    std::printf("liquidation level: bar 2 %.6f (hand %.6f at 150), bar 4 %.6f (hand %.6f at 160)\n",
                stepped.level_bar2.value_or(-1.0), level(150.0),
                stepped.level_bar4.value_or(-1.0), level(160.0));
    assert(stepped.level_bar2 && near(*stepped.level_bar2, level(150.0), 1e-9));
    assert(stepped.level_bar4 && near(*stepped.level_bar4, level(160.0), 1e-9));

    // Bar 5 crosses L(160). Match the first notice to its closed row.
    assert(stepped.margin_call.has_value());
    const auto& call = *stepped.margin_call;
    std::printf("%s: %g units at %.6f, equity %.4f, required %.4f\n", call.id.c_str(),
                call.units, call.fill_price, call.equity, call.required);
    assert(call.id == "Margin call 0" && call.units == 140.0);
    assert(call.required > call.equity && stepped.trade_count() >= 1);
    const auto& trade = stepped.get_trade(0);
    const double entry_fee = call.units * kEntryPrice * 150.0 * kFeePercent / 100.0;
    const double exit_fee = call.units * call.fill_price * 160.0 * kFeePercent / 100.0;
    std::printf("  row: %s -> %s, commission %.4f, pnl %.4f\n", trade.entry_id.c_str(),
                trade.exit_id.c_str(), trade.commission, trade.pnl);
    assert(trade.exit_id == call.id && trade.exit_price == call.fill_price && trade.qty == call.units);
    assert(near(trade.commission, entry_fee + exit_fee, 1e-6));
    assert(near(trade.pnl, (call.fill_price - kEntryPrice) * call.units * 160.0 - entry_fee - exit_fee,
                1e-6));

    // --- the same run, the curve never steps ---------------------------------
    FxRollExample flat;
    run(flat, false);
    std::printf("no step: level at bar 4 %.6f, margin call %s, closed trades %d\n",
                flat.level_bar4.value_or(-1.0), flat.margin_call ? "yes" : "none", flat.trade_count());
    assert(flat.level_bar4 && near(*flat.level_bar4, level(150.0), 1e-9));
    assert(!flat.margin_call.has_value() && flat.trade_count() == 0);
    assert(flat.physical_position().signed_units == kUnits);

    // Observe the rate change through the account's levels. A restatement
    // of the rate leaves the level at the same price.
    assert(flat.level_bar2 == flat.level_bar4);
    std::printf("FxRoll units=%g bar=%d  no-step FxRoll points: %d, margin calls: %d  closed trades: %d\n",
                kUnits, kRollBar, flat.level_bar2 != flat.level_bar4,
                flat.margin_call ? 1 : 0, stepped.trade_count());
    return 0;
}
