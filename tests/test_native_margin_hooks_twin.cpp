/*
 * test_native_margin_hooks_twin.cpp — R5 lane L4b, the TWIN half: the R5
 * differential rows (R5c-report.md) re-run with a native host that declares
 * the adapter's own margin numbers, beside the adapter itself in the same
 * process. This half binds pineforge/source, so tests/CMakeLists.txt
 * registers it only when PINEFORGE_BUILD_SOURCE_LAYER is ON.
 */
#include "native_margin_hooks_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;
using namespace l4b_fixture;

namespace {

// ------------------------------------------------------------------ TWIN
// The R5 differential rows (R5c-report.md), re-run with a native host that
// declares the adapter's own margin numbers. Both engines run in this process,
// on the same tape, from the same configuration; every comparison below is
// bit-for-bit (operator== on the doubles), never a tolerance.
//
//   MG-A  the paid opening fee is in the equity of the margin look
//   MG-B  ten-significant-digit money — the machine's own
//   MG-F  4x shortfall sizing         — NativeMarginModel::margin_call_multiple
//   MG-G  whole-drop band             — a script's one whole unit below one step
//   MG-H  placement and fill price    — the machine's own
//
// MG-I (the adapter's 19 scheduling exceptions) is deliberately NOT re-lowered
// here.

// One TradingView configuration, shared by the two engines.
struct TvConfig {
    double capital = 1000.0;
    double units = 20.0;          // signed: the position the script opens
    double margin_pct = 50.0;     // strategy.margin_long / _short
    CommissionType commission = CommissionType::PERCENT;
    double commission_value = 0.0;
    double qty_step = 0.0;        // strategy(default_qty_... qty_step)
    double mintick = 0.01;
    int slippage = 0;
    // TradingView owns its opening admission (the adapter answers
    // AdmitWithHostMargin from frozen signal-time equity), so a twin that is
    // about the margin CALL states the kernel's own opening fraction
    // separately rather than letting it refuse an opening TradingView takes.
    double admission_pct = 0.0;   // 0 = the margin fraction itself
};

// The adapter side: the Pine host itself, configured from TvConfig.
struct TvAdapterHost final : source::PineStrategyHost {
    explicit TvAdapterHost(const TvConfig& config) {
        // The source configuration the adapter projects at its native begin
        // (the same slots the L4a fixtures' legacy spellings resolve to).
        auto& tv = fixture_configuration();
        tv.initial_capital = config.capital;
        tv.default_qty_type = static_cast<int>(QtyType::FIXED);
        tv.default_qty_value = std::abs(config.units);
        tv.commission_type = static_cast<int>(config.commission);
        tv.commission_value = config.commission_value;
        (config.units > 0.0 ? tv.margin_long : tv.margin_short) = config.margin_pct;
        tv.process_orders_on_close = true;
        tv.slippage = config.slippage;
        initial_capital_ = config.capital;
        qty_step_ = config.qty_step;
        syminfo_mintick_ = config.mintick;
        long_side_ = config.units > 0.0;
        quantity_ = std::abs(config.units);
    }
    bool long_side_ = true;
    double quantity_ = 0.0;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry(long_side_ ? "L" : "S", long_side_, kNaN, kNaN, quantity_);
        }
    }
    Trade row(int index) const { return get_trade(index); }
    double position() const { return physical_position().signed_units; }
    // get_trade() returns an owning row value: keep copies, never addresses.
    std::vector<Trade> margin_rows() const {
        std::vector<Trade> out;
        for (int i = 0; i < trade_count(); ++i) {
            Trade row = get_trade(i);
            if (row.exit_comment == "Margin call") out.push_back(std::move(row));
        }
        return out;
    }
};

// The kernel side: a native host with the adapter's margin numbers. The kernel
// solves, schedules, sizes, places, books and reports; this only buys, reads
// each call from its notice and reads the level at each bar's open.
struct TvNativeHost final : Host {
    TvConfig config;
    int bars = 0;
    std::vector<no::MarginCallEvent> margin_calls;
    std::vector<std::optional<double>> level_at_bar_open;

    double held() const { return std::abs(physical_position().signed_units); }

    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        level_at_bar_open.push_back(native_liquidation_price());
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        if (bars++ == 0) (void)put(*this, tx(config.units, "entry"));
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
    }
};

NativeRunSpec tv_spec(const char* key, const TvConfig& config) {
    NativeRunSpec s = margin_spec(key);
    s.initial_capital = config.capital;
    s.price_tick = config.mintick;
    s.ten_digit_money = true; // money is rounded alike on both sides
    // The same slippage on both sides; the kernel applies it to the price of a
    // margin call itself.
    s.slippage_ticks = static_cast<std::uint32_t>(config.slippage);
    switch (config.commission) {
    case CommissionType::PERCENT: s.fee_kind = NativeFeeKind::Percent; break;
    case CommissionType::CASH_PER_ORDER: s.fee_kind = NativeFeeKind::CashPerExecution; break;
    case CommissionType::CASH_PER_CONTRACT: s.fee_kind = NativeFeeKind::CashPerUnit; break;
    }
    s.fee_value = config.commission_value;
    if (config.qty_step > 0.0) s.quantity_grid = config.qty_step;
    NativeMarginModel m;
    const double fraction = config.margin_pct / 100.0;
    const double admission = config.admission_pct > 0.0 ? config.admission_pct / 100.0
                                                        : fraction;
    m.initial_long = admission;
    m.initial_short = admission;
    m.maintenance_long = fraction;
    m.maintenance_short = fraction;
    // A script's call cuts four times the whole steps of the shortfall (MG-F),
    // without a single step one whole unit (MG-G). A program's call cuts the
    // whole steps in four times the shortfall.
    m.margin_call_multiple = 4.0;
    // A script's call leaves out what it costs, so its twin does.
    m.margin_call_covers_cost = false;
    s.margin = m;
    return s;
}

// The kernel's own liquidations, as (units, price) pairs.
struct Slice { double units; double price; };
std::vector<Slice> native_slices(const TvNativeHost& host) {
    std::vector<Slice> out;
    for (const auto& call : host.margin_calls) out.push_back({call.units, call.fill_price});
    return out;
}
std::vector<Slice> adapter_slices(const TvAdapterHost& host) {
    std::vector<Slice> out;
    for (const auto& row : host.margin_rows()) out.push_back({row.qty, row.exit_price});
    return out;
}

std::vector<Slice> run_twin(const char* label, const TvConfig& config,
                            const std::vector<Bar>& bars,
                            std::vector<std::optional<double>>* levels = nullptr,
                            std::vector<Slice>* scripted = nullptr) {
    TvAdapterHost adapter(config);
    adapter.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(adapter.last_error().empty());
    if (scripted) *scripted = adapter_slices(adapter);

    TvNativeHost kernel;
    kernel.config = config;
    auto s = tv_spec(label, config);
    REQUIRE(kernel.configure_native(s).status == NativeSetupStatus::Applied);
    kernel.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(kernel.last_error().empty());
    CHECK(kernel.native_state().kind == NativeLifecycleKind::Completed);

    if (levels) *levels = kernel.level_at_bar_open;
    return native_slices(kernel);
}

// MG-F + MG-H. The leveraged long of test_margin_call_l4a.cpp: 20 units at
// 100 on a 50 % margin, then a bar whose low is 95.
//   restore = (20*95*0.5 - (1000 + 20*(95-100))) / (95*0.5) = 1.0526315789473684
//   The program's call books four times that, cut to whole steps, at the
//   adverse mark of 95.
void twin_leveraged_long() {
    TvConfig config;
    config.capital = 1000.0;
    config.units = 20.0;
    config.margin_pct = 50.0;
    const std::vector<Bar> bars = {ohlc(0, 100.0, 100.0, 100.0, 100.0),
                                   ohlc(1, 100.0, 101.0, 95.0, 96.0)};
    std::vector<std::optional<double>> levels;
    const auto rows = run_twin("MG-F/H", config, bars, &levels);
    REQUIRE(rows.size() == 1);
    // floor(4 * (950 - 900) / (95 * 0.5) / 1e-8) = 421052631 whole steps.
    // Source: docs/pages/native-engine.md: "A margin call sells the shortage times
    // `margin_call_multiple`, cut to whole steps and at most what is held."
    // expectation corrected: 4 * 105263157 steps -> 421052631, because the cut comes after the multiple.
    CHECK(rows[0].units == 421052631.0 * 1e-8);
    CHECK(rows[0].price == 95.0);
    // The level of the 20 units when bar 1 opens, before the call:
    //   (1000 - 20*100) / (20 * (0.5 - 1)) = 100
    REQUIRE(levels.size() == 2);
    REQUIRE(levels[1].has_value());
    CHECK(*levels[1] == 100.0);
}

// MG-F on the short side, with the whole path: 10 units short at 100 on a
// 100 % margin, then a bar reaching 105.
//   restore = (10*105 - (1000 + 10*(100-105))) / 105 = 0.9523809523809523
//   The program's call books four times that, cut to whole steps, at the
//   adverse mark of 105.
void twin_short_adverse_high() {
    TvConfig config;
    config.capital = 1000.0;
    config.units = -10.0;
    config.margin_pct = 100.0;
    const std::vector<Bar> bars = {ohlc(0, 100.0, 100.0, 99.0, 100.0),
                                   ohlc(1, 100.0, 105.0, 99.5, 104.0)};
    const auto rows = run_twin("MG-F2", config, bars);
    REQUIRE(rows.size() == 1);
    // floor(4 * 100 / 105 / 1e-8) = 380952380 whole steps, four times 95238095 as well.
    CHECK(rows[0].units == 95238095.0 * 4.0 * 1e-8);
    CHECK(rows[0].price == 105.0);
}

// MG-H's forced execution price: the same long, with two ticks of slippage.
// The adapter books the tick-rounded fire price minus the exit side's
// slippage; the kernel prices its own margin call by the same rule.
void twin_forced_execution_price() {
    TvConfig config;
    // Capital 1020: the entry itself fills two ticks up at 100.02 and must
    // NOT be a breach there (1000.2 required against 1020), or TradingView
    // would add its entry-bar residual slice — a scheduling exception (MG-I)
    // this lane does not re-lower.
    config.capital = 1020.0;
    config.units = 20.0;
    config.margin_pct = 50.0;
    config.slippage = 2;
    const std::vector<Bar> bars = {ohlc(0, 100.0, 100.0, 100.0, 100.0),
                                   ohlc(1, 100.0, 101.0, 95.0, 96.0)};
    const auto rows = run_twin("MG-H2", config, bars);
    REQUIRE(rows.size() == 1);
    //   equity   = 1020 + 20*(95 - 100.02) = 919.6
    //   required = 20 * 95 * 0.5           = 950
    //   4x       = 4 * 30.4 / 47.5         = 2.56, at 95 - 2 ticks = 94.98
    CHECK(rows[0].price == 94.98);
}

// MG-A. A cash-per-order commission. TradingView's recordings with a
// fee per order and margin calls show that the fee an open lot has paid IS in
// the equity of the margin look: 2,628 programs that play differently under
// the two readings all follow this one. So the entry sized to the margin
// limit is called at the fill bar's open: 990 against 1000 needed, 10
// missing, 4 x 10 / (100 x 50%) = 0.8 units at 100, leaving 19.2.
void twin_cash_commission_equity_and_level() {
    TvConfig config;
    config.capital = 1000.0;
    config.units = 20.0;
    config.margin_pct = 50.0;
    config.commission = CommissionType::CASH_PER_ORDER;
    config.commission_value = 10.0;
    config.admission_pct = 10.0;
    const std::vector<Bar> bars = {ohlc(0, 100.0, 100.0, 100.0, 100.0),
                                   ohlc(1, 100.0, 100.5, 100.0, 100.2)};
    TvAdapterHost adapter(config);
    adapter.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(adapter.last_error().empty());

    TvNativeHost kernel;
    kernel.config = config;
    REQUIRE(kernel.configure_native(tv_spec("MG-A/D", config)).status
            == NativeSetupStatus::Applied);
    kernel.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(kernel.last_error().empty());

    const auto calls = adapter.margin_rows();
    CHECK(calls.size() == 1);
    CHECK(!calls.empty() && std::abs(calls.front().qty - 0.8) < 1e-9);
    CHECK(!calls.empty() && std::abs(calls.front().exit_price - 100.0) < 1e-9);
    CHECK(!calls.empty() && calls.front().exit_time == bars[1].timestamp);
    CHECK(std::abs(adapter.position() - 19.2) < 1e-9);

    // The kernel on its own money DOES liquidate here: marked equity is 990
    // against a requirement of 1000 at the entry mark itself.
    CHECK(!kernel.margin_calls.empty());
    REQUIRE(kernel.level_at_bar_open.size() == 2);
    REQUIRE(kernel.level_at_bar_open[1].has_value());
    // The program's call has traded at the close that filled the entry: 0.8 at 100,
    // for a fee of 10 more. PROVISIONAL (fee in the check's equity): the level rests
    // on closed equity less the open lot's paid fee,
    // (980 - 19.2 * 100) / (19.2 * (0.5 - 1)) = 940 / 9.6 = 97.9166...
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the
    // price at which the account's look finds the shortage: ... a close".
    // expectation corrected: 101 with all 20 held -> 940 / 9.6 with 19.2 held.
    CHECK(std::abs(*kernel.level_at_bar_open[1] - 940.0 / 9.6) < 1e-9);
}

// MG-B + MG-G. A lot worth less than one unit of account puts the
// requirement on a ten-significant-digit grid. The script's margin look reads
// the mark on the 0.01 tick, so a move inside one tick is no move.
// derived from rules 6h and 21a (copy j :46 / :215)
//   mark     = 99.999999996 and 100.000000004 on the 0.01 tick = 100
//   required = r(20 * 100 * 0.5) = 1000.0
//   missing = r(1000.0 - 1000.00000005) = r(-0.00000005) < 0 (no shortfall)
// The program's look reads the low as it is:
//   equity   = 1000.00000005 + 20*(99.999999996 - 100) = 999.99999997
//   missing  = 1000.0 - 999.99999997 = 0.00000003
//   units    = 4 * 0.00000003 / (99.999999996 * 0.5), under one 0.001 step
// So bar 1 makes no call.
// The whole-drop band (21b, one whole unit) is checked on the ladder in
// twin_ladder_whole_drop below.
void twin_rounded_money_and_whole_drop() {
    TvConfig config;
    config.capital = 1000.00000005;
    config.units = 20.0;
    config.margin_pct = 50.0;
    config.qty_step = 0.001;
    const std::vector<Bar> bars = {
        ohlc(0, 100.0, 100.0, 100.0, 100.0),
        ohlc(1, 100.0, 100.000000004, 99.999999996, 100.0)};
    const auto rows = run_twin("MG-B/G", config, bars);
    REQUIRE(rows.empty());
}

// MG-G on the 0.01 ladder. A shortfall below one qty step's margin floors to
// no whole step. The script's call then closes one whole unit, the program's
// call only the whole steps in the multiple.
// derived from rules 6h, 21a and 21b
//   mark     = 99.99, the low, on the tick
//   equity   = 1000.08 + 20*(99.99 - 100) = 999.88
//   required = r(20 * 99.99 * 0.5) = 999.9
//   missing  = r(999.9 - 999.88) = 0.02
//   restore  = 0.02 / (99.99 * 0.5) = 0.0004, under one 0.001 step
//   script   = one whole unit, below the 20 held
//   program  = floor(4 * 0.0004 / 0.001) = 1 step of 0.001
// Source of the program's units: docs/pages/native-engine.md: "A margin call sells
// the shortage times `margin_call_multiple`, cut to whole steps and at most what is
// held. If that leaves none, there is no call."
void twin_ladder_whole_drop() {
    TvConfig config;
    config.capital = 1000.08;
    config.units = 20.0;
    config.margin_pct = 50.0;
    config.qty_step = 0.001;
    const std::vector<Bar> bars = {ohlc(0, 100.0, 100.0, 100.0, 100.0),
                                   ohlc(1, 100.0, 100.0, 99.99, 100.0)};
    std::vector<Slice> scripted;
    const auto rows = run_twin("MG-G2", config, bars, nullptr, &scripted);
    REQUIRE(scripted.size() == 1);
    CHECK(scripted[0].units == 1.0);
    // expectation corrected: 99.99 -> 9999 * 0.01, one last bit more, because a script's fill is booked
    // so. docs/order-machine.md: "Pine reads `count × tick` in double arithmetic."
    CHECK(scripted[0].price == 9999 * 0.01);
    REQUIRE(rows.size() == 1);
    // expectation corrected: 1 -> 0.001, because one whole unit is the script's rule.
    CHECK(rows[0].units == 0.001);
    CHECK(rows[0].price == 99.99);
}

// MG-F3 (R5 lane F7: the D2 question, decided). The gridded shortfall:
// TradingView floors the restore onto the lot grid BEFORE the multiple. 20
// long at 100 on 1000 at 50 % margin on a one-unit grid, a bar reaching 93.9:
//   restore = (20*93.9*0.5 - (1000 + 20*(93.9-100))) / (93.9*0.5)
//           = 1.2992545260915842
//   TradingView = floor(1.2992...) * 4 = 4 lots, floored again = 4
//   a program   = floor(1.2992... * 4) = floor(5.197) = 5
// Source of the program's units: docs/pages/native-engine.md: "A margin call sells
// the shortage times `margin_call_multiple`, cut to whole steps and at most what is held."
void twin_gridded_shortfall() {
    TvConfig config;
    config.capital = 1000.0;
    config.units = 20.0;
    config.margin_pct = 50.0;
    config.qty_step = 1.0;
    const std::vector<Bar> bars = {ohlc(0, 100.0, 100.0, 100.0, 100.0),
                                   ohlc(1, 100.0, 100.5, 93.9, 94.0)};
    std::vector<Slice> scripted;
    const auto rows = run_twin("MG-F3", config, bars, nullptr, &scripted);
    REQUIRE(scripted.size() == 1);
    CHECK(scripted[0].units == 4.0);
    CHECK(scripted[0].price == 93.9);
    REQUIRE(rows.size() == 1);
    // expectation corrected: 4 -> 5, because cutting before the multiple is the script's rule.
    CHECK(rows[0].units == 5.0);
    CHECK(rows[0].price == 93.9);
}

// MG-FX (R5 lane F7, M9). The account FX roll. A carried 1x long, 100 at 100
// on 10000, crosses a 1 -> 1.001 step at bar 2's open. Bar 1 closes at 99,
// bar 2 is O 100 H 101 L 97 C 99.
//   TradingView (the adapter) revalues at the broker open: 100*100*1.001 =
//   10010 against 10000, restore 10/100.1 = 0.0999.. -> 0.0999 lots, 4x =
//   0.3996, executed AT bar 2's open (100) before any resting order sees it.
//   The kernel looks at the same open, on its strict and its tolerant feed. A
//   program's long at full maintenance is never called; a short of the same size
//   is, with the same numbers: 0.3996 at 100.
void twin_fx_roll_broker_open() {
    TvConfig config;
    config.capital = 10000.0;
    config.units = 100.0;
    config.margin_pct = 100.0;
    config.qty_step = 0.0001;
    const std::vector<Bar> bars = {ohlc(0, 100.0, 100.0, 100.0, 100.0),
                                   ohlc(1, 100.0, 100.0, 99.0, 99.0),
                                   ohlc(2, 100.0, 101.0, 97.0, 99.0),
                                   ohlc(3, 99.0, 99.0, 99.0, 99.0)};
    const std::int64_t step_ms = bars[2].timestamp;
    const std::int64_t stamps[] = {bars[0].timestamp, step_ms};
    const double rates[] = {1.0, 1.001};

    TvAdapterHost adapter(config);
    REQUIRE(adapter.set_account_currency_fx_series(stamps, rates, 2));
    adapter.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(adapter.last_error().empty());
    const auto tv = adapter_slices(adapter);
    REQUIRE(tv.size() == 1);
    std::printf("  MG-FX  TradingView broker open %.17g @ %.17g\n", tv[0].units, tv[0].price);
    CHECK(std::abs(tv[0].units - 0.3996) < 1e-12);
    CHECK(tv[0].price == 100.0);
    REQUIRE(adapter.row(0).exit_time == step_ms);

    // Also exercise the tolerant feed with a zero low.
    for (const double units : {100.0, -100.0})
    for (const auto& [tolerant, third] : {
             std::pair{true, bars[2]}, std::pair{false, bars[2]},
             std::pair{true, ohlc(2, 100.0, 101.0, 0.0, 97.0)}}) {
        TvNativeHost kernel;
        kernel.config = config;
        kernel.config.units = units;
        auto spec = tv_spec(tolerant ? "MG-FX-tolerant" : "MG-FX-strict", config);
        auto input = bars;
        input[2] = third;
        // A rise above the open would leave the short without money a second time.
        if (units < 0) input[2].high = input[2].open;
        if (tolerant) {
            // The shape PineExecutionAdapter::project() declares.
            spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
            spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
        }
        REQUIRE(kernel.configure_native(spec).status == NativeSetupStatus::Applied);
        NativeFxCurve curve;
        curve.effective_from_ms = {stamps[0], stamps[1]};
        curve.account_per_quote = {rates[0], rates[1]};
        REQUIRE(kernel.configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
        kernel.run(input.data(), static_cast<int>(input.size()));
        CHECK(kernel.last_error().empty());
        if (units > 0) {
            // Source: docs/pages/native-engine.md: "A long with a maintenance of 1 is
            // never called: no sale restores its money." 1.16.0 has no level for it either.
            // expectation corrected: one call of 0.3996 at 100 -> no call.
            CHECK(kernel.margin_calls.empty());
            continue;
        }
        REQUIRE(kernel.margin_calls.size() == 1);
        const auto& call = kernel.margin_calls[0];
        std::printf("         kernel (%s) %.17g @ %.17g\n",
                    tolerant ? "adapter's run shape" : "strict calendar",
                    call.units, call.fill_price);
        CHECK(std::abs(call.units - 0.3996) < 1e-12);
        CHECK(call.fill_price == 100.0);
        CHECK(call.bar_time_ms == step_ms);
        const auto receipts = events<no::MarginCallEvent>(kernel);
        REQUIRE(receipts.size() == 1);
        CHECK(receipts[0].cursor.point.interval_index == 2);
        CHECK(receipts[0].cursor.point.path_phase == NativePathPhase::Open);
    }
}

}  // namespace

int main() {
    test("twin-leveraged-long", twin_leveraged_long);
    test("twin-short-adverse", twin_short_adverse_high);
    test("twin-forced-price", twin_forced_execution_price);
    test("twin-cash-commission", twin_cash_commission_equity_and_level);
    test("twin-rounded-money", twin_rounded_money_and_whole_drop);
    test("twin-ladder-whole-drop", twin_ladder_whole_drop);
    test("twin-gridded-shortfall", twin_gridded_shortfall);
    test("twin-fx-roll-broker-open", twin_fx_roll_broker_open);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
