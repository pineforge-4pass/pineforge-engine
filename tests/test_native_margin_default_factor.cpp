// Multiply the whole steps of the shortage, but take enough steps to cover it.
// Below one step take one whole unit. Trade at the price that revealed the
// shortage, with slippage, using the opening exchange rate for the whole bar.
#include "native_current_fixture.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

using namespace r4_test;

namespace {

constexpr std::int64_t minute = 60000;

Bar calm(int index, double price) {
    return {price, price, price, price, 1, T + index * minute};
}

template<class A, class B>
void expect(const char* field, const A& actual, const B& expected) {
    ++checks;
    if (actual == expected) return;
    ++failures;
    std::cerr << "FAIL " << scenario << ": " << field << " expected " << expected
              << ", actual " << actual << '\n';
}

struct MarginHost final : Host {
    std::vector<no::MarginCallEvent> notices;
    std::vector<double> opening_equity, closing_equity;
    std::optional<double> level;

    void on_native_bar_open(const Bar& bar, const NativeDecisionContext&) override {
        opening_equity.push_back(native_marked_equity(bar.open));
        level = native_liquidation_price();
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        closing_equity.push_back(native_marked_equity(bar.close));
    }

    void on_margin_call(const no::MarginCallEvent& event) override {
        notices.push_back(event);
    }
};

NativeRunSpec margin_spec(double maintenance) {
    auto s = spec("native-margin-default-factor");
    s.initial_capital = 1000;
    s.price_tick = 1;
    s.quantity_grid = 1;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    auto& model = s.margin.emplace();
    expect("default shortfall factor", model.shortfall_multiple, 1.0);
    model.initial_long = model.initial_short = .25;
    model.maintenance_long = model.maintenance_short = maintenance;
    return s;
}

struct Expected {
    int bar;
    NativePathPhase phase;
    double mark, price, units, left, equity, required, pnl;
};

void same_call(const no::MarginCallEvent& actual, const no::MarginCallEvent& expected) {
    expect("call id", actual.id, expected.id);
    expect("call time", actual.bar_time_ms, expected.bar_time_ms);
    expect("call units", actual.units, expected.units);
    expect("call price", actual.fill_price, expected.fill_price);
    expect("equity at decision", actual.equity, expected.equity);
    expect("required at decision", actual.required, expected.required);
    expect("call ticket", actual.ticket, expected.ticket);
}

std::optional<no::MarginCallReceipt> drive(MarginHost& host, const NativeRunSpec& s,
        double entry, const std::vector<Bar>& bars, const Expected& want,
        const std::optional<NativeFxCurve>& curve = std::nullopt) {
    host.calculation = [entry](Host& h) {
        if (h.calculations != 1) return;
        const auto order = h.submit(tx(entry, "entry"));
        expect("entry status", int(order.status), int(no::SubmitStatus::Accepted));
        expect("entry handle", order.handle.has_value(), true);
    };
    const auto setup = host.configure_native(s);
    expect("setup", int(setup.status), int(NativeSetupStatus::Applied));
    if (setup.status != NativeSetupStatus::Applied) return std::nullopt;
    if (curve) {
        const auto fx = host.configure_native_fx_curve(*curve);
        expect("FX setup", int(fx.status), int(NativeSetupStatus::Applied));
        if (fx.status != NativeSetupStatus::Applied) return std::nullopt;
    }
    host.run(bars.data(), static_cast<int>(bars.size()));
    expect("run state", int(host.native_state().kind), int(NativeLifecycleKind::Completed));
    expect("run error", host.last_error(), "");
    expect("signed units left", host.physical_position().signed_units, want.left);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto receipts = events<no::MarginCallReceipt>(host);
    expect("applied orders", fills.size(), 2u);
    expect("margin receipts", receipts.size(), 1u);
    expect("margin notices", host.notices.size(), 1u);
    expect("closed trades", host.trade_count(), 1);
    if (host.trade_count() == 1) {
        const auto trade = host.get_trade(0);
        expect("long trade", trade.is_long, entry > 0);
        expect("trade units", trade.qty, want.units);
        expect("exit price", trade.exit_price, want.price);
        expect("realized profit", trade.pnl, want.pnl);
    }
    if (!fills.empty()) {
        expect("signed entry", fills[0].opened_units, entry);
        expect("entry price", fills[0].resolved_price, 100);
    }
    if (fills.size() != 2 || receipts.size() != 1) return std::nullopt;
    const auto& fill = fills[1];
    const auto& receipt = receipts.front();
    expect("fill definition", bool(fill.definition), true);
    expect("receipt definition", bool(receipt.definition), true);
    if (!fill.definition || !receipt.definition) return std::nullopt;
    expect("origin", int(fill.definition->origin), int(no::RequestOrigin::KernelLiquidation));
    expect("order id", fill.request().label, "Margin call 0");
    expect("order units", fill.closed_units, want.units);
    expect("reopened units", fill.opened_units, 0);
    expect("mark", fill.raw_price, want.mark);
    expect("fill price", fill.resolved_price, want.price);
    expect("phase", int(fill.cursor.point.path_phase), int(want.phase));
    expect("bar", fill.interval_index(), want.bar);
    const auto time = T + want.bar * minute;
    expect("execution time", fill.effective_time_ms(), time);
    expect("receipt handle matches order", receipt.handle() == fill.handle(), true);
    expect("applied ordinal", receipt.applied.ordinal, fill.ordinal);
    expect("receipt cursor matches fill", receipt.cursor == fill.cursor, true);
    expect("nonzero ticket", receipt.call.ticket != 0, true);
    same_call(receipt.call, {"Margin call 0", time, want.units, want.price,
                             want.equity, want.required, receipt.call.ticket});
    if (host.notices.size() == 1) same_call(host.notices.front(), receipt.call);
    return receipt;
}

// A and D-A: either side opens 20 at 100. Maintenance is 20 * 100 * .6
// = 1200 against 1000. The 200 / 60 = 3 1/3 shortage takes 4, leaving 16.
std::optional<no::MarginCallReceipt> at_entry(bool buy, bool explicit_one = false) {
    auto s = margin_spec(.6);
    if (explicit_one) s.margin->shortfall_multiple = 1.0;
    MarginHost host;
    return drive(host, s, buy ? 20 : -20, {calm(0, 100), calm(1, 100)},
                 {1, NativePathPhase::Open, 100, 100, 4, buy ? 16. : -16., 1000, 1200, 0});
}

void through_level(bool buy) {
    auto s = margin_spec(.5);
    s.initial_capital = 1060;
    s.slippage_ticks = 1;
    MarginHost host;
    // B: buy at 99 + 1. The level solves 1060 + 20*(L-100) = 10*L, so L = 94.
    // At 86 equity is 780, need 860: 80/43 takes 2. Sell at 86-1, losing 30.
    if (buy) {
        drive(host, s, 20, {calm(0, 99), calm(1, 99), {100, 101, 86, 100, 1, T + 2 * minute}},
              {2, NativePathPhase::Low, 86, 85, 2, 18, 780, 860, -30});
    } else {
        // D-B: sell at 101 - 1. Now 1060 - 20*(L-100) = 10*L gives L = 102.
        // At 114 equity is 780, need 1140: 360/57 takes 7. Cover at 114+1, losing 105.
        drive(host, s, -20, {calm(0, 101), calm(1, 101), {100, 114, 99, 100, 1, T + 2 * minute}},
              {2, NativePathPhase::High, 114, 115, 7, -13, 780, 1140, -105});
    }
    expect("level present before crossing", host.level.has_value(), true);
    if (host.level) expect("level before crossing", *host.level, buy ? 94 : 102);
}

void rate_steps(bool buy) {
    // C and D-C: 10 at 100 lose 4 each before the rate changes. Price then
    // stays flat. Equity goes from 960 at rate 1 to 1000 - 40*2.5 = 900.
    // Long:  10*96*2.5/2 = 1200; 300/120 takes 3, realizing -3*4*2.5 = -30.
    // Short: 10*104*2.5/2 = 1300; 400/130 takes 4, realizing -4*4*2.5 = -40.
    const double price = buy ? 96 : 104;
    const NativeFxCurve curve{{T + 3 * minute, T + 3 * minute + minute / 2}, {2.5, 1.5}};
    MarginHost host;
    drive(host, margin_spec(.5), buy ? 10 : -10,
          {calm(0, 100), calm(1, 100), calm(2, price), calm(3, price), calm(4, price)},
          buy ? Expected{3, NativePathPhase::Open, 96, 96, 3, 7, 900, 1200, -30}
              : Expected{3, NativePathPhase::Open, 104, 104, 4, -6, 900, 1300, -40}, curve);

    // The change halfway through bar 3 first marks the survivors at open 4:
    // long 970 - 7*4*1.5 = 928; short 960 - 6*4*1.5 = 924.
    expect("opens", host.opening_equity.size(), 5u);
    expect("closes", host.closing_equity.size(), 5u);
    if (host.opening_equity.size() != 5 || host.closing_equity.size() != 5) return;
    expect("close before first step", host.closing_equity[2], 960);
    expect("open at first step", host.opening_equity[3], 900);
    expect("close after intrabar step", host.closing_equity[3], 900);
    expect("next open", host.opening_equity[4], buy ? 928 : 924);
}

} // namespace

int main() {
    std::cerr.precision(17);
    std::optional<no::MarginCallReceipt> a;
    test("A long: sell 4 at 100", [&] { a = at_entry(true); });
    test("B long: level 94, low 86, sell at 85", [] { through_level(true); });
    test("C long: sell 3 at open 3", [] { rate_steps(true); });
    test("D-A short: cover 4 at 100", [] { at_entry(false); });
    test("D-B short: level 102, high 114, cover at 115", [] { through_level(false); });
    test("D-C short: cover 4 at open 3", [] { rate_steps(false); });
    test("E explicit factor one: same receipt as A", [&] {
        // As in A, 1 * 3 falls short: 4 must trade, leaving 16.
        const auto e = at_entry(true, true);
        if (!a || !e) {
            ++failures;
            std::cerr << "FAIL E: NOT COMPARED, missing receipt; expected A=1 E=1, actual A="
                      << a.has_value() << " E=" << e.has_value() << '\n';
            return;
        }
        expect("receipt ordinal", e->ordinal, a->ordinal);
        expect("same order", e->handle() == a->handle(), true);
        expect("same applied event", e->applied == a->applied, true);
        expect("same cursor", e->cursor == a->cursor, true);
        same_call(e->call, a->call);
    });
    return failures ? 1 : 0;
}
