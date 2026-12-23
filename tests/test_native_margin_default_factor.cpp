// Take the shortage times the multiple, cut to whole steps. Less than one step
// is left short and makes no second call. Trade at the price that revealed the
// shortage, with slippage. Where the exchange rate steps, every bar keeps the
// rate of its opening (NativeRunSpec::account_fx_at_bar_open).
//
// Source: docs/pages/native-engine.md: "A margin call sells the shortage times
// `margin_call_multiple`, cut to whole steps and at most what is held. If that
// leaves none, there is no call."
// expectation corrected: every call takes one unit less than before, because it
// no longer covers the last part of a step.
//
// Source: native_order.hpp, MarginCallEvent: "`equity` and `required` are the marked
// equity and the maintenance requirement of what is left behind the sale at that price".
// expectation corrected, in the order of the rows: 1000/1200 -> 1000/1020, 780/860 ->
// 760/807.5, 780/1140 -> 760/805, 900/1200 -> 900/960 and 900/1300 -> 900/910, because
// the event no longer tells what the look found before the sale.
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

    void on_native_margin_call(const no::MarginCallEvent& event) override {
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
    expect("default shortfall factor", model.margin_call_multiple, 1.0);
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
    expect("call mark", actual.mark, expected.mark);
    expect("equity behind the call", actual.equity, expected.equity);
    expect("required behind the call", actual.required, expected.required);
    expect("side called", int(actual.side), int(expected.side));
    expect("position before the call", actual.position_before, expected.position_before);
    expect("position behind the call", actual.position_after, expected.position_after);
    expect("call ticket", actual.ticket, expected.ticket);
}

std::optional<no::MarginCallEvent> drive(MarginHost& host, const NativeRunSpec& s,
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
    const auto receipts = events<no::MarginCallEvent>(host);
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
    expect("nonzero ticket", receipt.ticket != 0, true);
    no::MarginCallEvent expected;
    expected.id = "Margin call 0";
    expected.bar_time_ms = time;
    expected.units = want.units;
    expected.fill_price = expected.mark = want.price;
    expected.equity = want.equity;
    expected.required = want.required;
    expected.side = entry > 0 ? no::Side::Long : no::Side::Short;
    expected.position_before = entry;
    expected.position_after = want.left;
    expected.ticket = receipt.ticket;
    same_call(receipt, expected);
    if (host.notices.size() == 1) same_call(host.notices.front(), receipt);
    return receipt;
}

// A and D-A: either side opens 20 at 100. Maintenance is 20 * 100 * .6
// = 1200 against 1000. The 200 / 60 = 3 1/3 shortage takes 3, leaving 17, which
// need 17 * 60 = 1020.
std::optional<no::MarginCallEvent> at_entry(bool buy, bool explicit_one = false) {
    auto s = margin_spec(.6);
    if (explicit_one) s.margin->margin_call_multiple = 1.0;
    MarginHost host;
    return drive(host, s, buy ? 20 : -20, {calm(0, 100), calm(1, 100)},
                 {1, NativePathPhase::Open, 100, 100, 3, buy ? 17. : -17., 1000, 1020, 0});
}

void through_level(bool buy) {
    auto s = margin_spec(.5);
    s.initial_capital = 1060;
    s.slippage_ticks = 1;
    MarginHost host;
    // B: buy at 99 + 1. The level solves 1060 + 20*(L-100) = 10*L, so L = 94.
    // At 86 equity is 780, need 860: 80/(43-1) takes 1. Sell at 86-1, losing 15.
    // Behind the sale, at 85: 1060 - 15 - 19*15 = 760, need 19*85/2 = 807.5.
    if (buy) {
        drive(host, s, 20, {calm(0, 99), calm(1, 99), {100, 101, 86, 100, 1, T + 2 * minute}},
              {2, NativePathPhase::Low, 86, 85, 1, 19, 760, 807.5, -15});
    } else {
        // D-B: sell at 101 - 1. Now 1060 - 20*(L-100) = 10*L gives L = 102.
        // At 114 equity is 780, need 1140: 360/(57-1) takes 6. Cover at 114+1, losing 90.
        // Behind the cover, at 115: 1060 - 90 - 14*15 = 760, need 14*115/2 = 805.
        drive(host, s, -20, {calm(0, 101), calm(1, 101), {100, 114, 99, 100, 1, T + 2 * minute}},
              {2, NativePathPhase::High, 114, 115, 6, -14, 760, 805, -90});
    }
    expect("level present before crossing", host.level.has_value(), true);
    if (host.level) expect("level before crossing", *host.level, buy ? 94 : 102);
}

void rate_steps(bool buy) {
    // C and D-C: 10 at 100 lose 4 each before the rate changes. Price then
    // stays flat. Equity goes from 960 at rate 1 to 1000 - 40*2.5 = 900.
    // Long:  10*96*2.5/2 = 1200; 300/120 takes 2, realizing -2*4*2.5 = -20.
    // Short: 10*104*2.5/2 = 1300; 400/130 takes 3, realizing -3*4*2.5 = -30.
    // The 8 left need 8*120 = 960, the 7 left 7*130 = 910.
    const double price = buy ? 96 : 104;
    const NativeFxCurve curve{{T + 3 * minute, T + 3 * minute + minute / 2}, {2.5, 1.5}};
    auto s = margin_spec(.5);
    s.account_fx_at_bar_open = true;
    MarginHost host;
    drive(host, s, buy ? 10 : -10,
          {calm(0, 100), calm(1, 100), calm(2, price), calm(3, price), calm(4, price)},
          buy ? Expected{3, NativePathPhase::Open, 96, 96, 2, 8, 900, 960, -20}
              : Expected{3, NativePathPhase::Open, 104, 104, 3, -7, 900, 910, -30}, curve);

    // The change halfway through bar 3 first marks the survivors at open 4:
    // long 980 - 8*4*1.5 = 932; short 970 - 7*4*1.5 = 928.
    expect("opens", host.opening_equity.size(), 5u);
    expect("closes", host.closing_equity.size(), 5u);
    if (host.opening_equity.size() != 5 || host.closing_equity.size() != 5) return;
    expect("close before first step", host.closing_equity[2], 960);
    expect("open at first step", host.opening_equity[3], 900);
    expect("close after intrabar step", host.closing_equity[3], 900);
    expect("next open", host.opening_equity[4], buy ? 932 : 928);
}

} // namespace

int main() {
    std::cerr.precision(17);
    std::optional<no::MarginCallEvent> a;
    test("A long: sell 3 at 100", [&] { a = at_entry(true); });
    test("B long: level 94, low 86, sell at 85", [] { through_level(true); });
    test("C long: sell 2 at open 3", [] { rate_steps(true); });
    test("D-A short: cover 3 at 100", [] { at_entry(false); });
    test("D-B short: level 102, high 114, cover at 115", [] { through_level(false); });
    test("D-C short: cover 3 at open 3", [] { rate_steps(false); });
    test("E explicit factor one: same receipt as A", [&] {
        // As in A, 3 trade, leaving 17.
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
        same_call(*e, *a);
    });
    return failures ? 1 : 0;
}
