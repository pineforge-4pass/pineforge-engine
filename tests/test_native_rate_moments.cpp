// An account whose rate changes while the run goes on: each price takes the rate
// in force at its own moment.
//
// Source: docs/pages/native-engine.md: "`fx` is the account rate in force at the
// price's own moment. A curve point counts from its own time on; before the first
// one the rate is `account_fx`. The open, the high and the low of a confirmed bar
// have the time of its open. The close and the closing calculation have the time
// of the next open, so a step at that time already counts at the close. Every
// price of a smaller bar has the opening time of that bar."
//
// The money is what 1.16.0 pays in the same programs, unless a row names another
// source. It is the difference to the capital of 10000. Prices are offsets from
// 100 the way the position gains, so a short has them mirrored. A bar lasts a
// minute, bar 1 begins at second 0.
//
// Red before the change: a bar kept the rate of its opening to its end.
#include "native_current_fixture.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {

struct Row { double open, best, worst, close; };
const Row still{0, 0, 0, 0}, up{0, 10, 0, 10}, high{10, 10, 10, 10}, low{-20, -20, -20, -20};

struct Program final : Host {
    std::vector<std::pair<int, no::Request>> orders;  // sent in this calculation, the first is 1
    std::vector<double> seen;                          // the account in each calculation

    void on_native_bar(const Bar& bar, const NativeDecisionContext& at) override {
        Host::on_native_bar(bar, at);
        seen.push_back(native_marked_equity(bar.close));
        for (const auto& [number, order] : orders)
            if (number == calculations) put(*this, order);
    }
};

std::vector<Bar> bars_of(double side, const std::vector<Row>& rows, int minutes = 1) {
    std::vector<Bar> bars;
    for (const auto& row : rows) {
        const double best = 100 + side * row.best, worst = 100 + side * row.worst;
        bars.push_back({100 + side * row.open, std::max(best, worst), std::min(best, worst),
                        100 + side * row.close, 1, T + int64_t(bars.size()) * minutes * 60000});
    }
    return bars;
}

// The rate from each of these seconds on.
NativeFxCurve rates(const std::vector<std::pair<int, double>>& points) {
    NativeFxCurve curve;
    for (const auto& [second, rate] : points) {
        curve.effective_from_ms.push_back(T + int64_t(second) * 1000);
        curve.account_per_quote.push_back(rate);
    }
    return curve;
}

NativeRunSpec setup() {
    auto s = spec("rate-moments");
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.report_policy = NativeReportPolicy::KernelRecorded;
    return s;
}

// Half of the position's worth is needed to hold it, nothing to open it.
NativeRunSpec half_needed() {
    auto s = setup();
    s.margin.emplace();
    s.margin->maintenance_long = s.margin->maintenance_short = .5;
    return s;
}

void play(Program& h, const NativeRunSpec& s, const NativeFxCurve& curve,
          const std::vector<Bar>& bars, bool stream = false) {
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(h.configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
    if (stream) {
        REQUIRE(h.stream_begin(bars.data(), 2, "1", "1"));
        for (std::size_t i = 2; i < bars.size(); ++i) REQUIRE(h.stream_push_bar(bars[i]));
        REQUIRE(h.stream_end(false));
    } else {
        h.run(bars.data(), int(bars.size()));
    }
    completed(h);
}

// The account in every calculation, in every point of the report, and the
// largest fall from one point to a later one.
void expect_money(const Program& h, const std::vector<double>& calculations,
                  const std::vector<double>& points, double fall) {
    REQUIRE(h.seen.size() == calculations.size());
    for (std::size_t i = 0; i < calculations.size(); ++i) near(h.seen[i], 10000 + calculations[i]);
    ReportC report{};
    h.fill_report(&report);
    std::vector<double> equity;
    for (int64_t i = 0; i < report.equity_curve_len; ++i) equity.push_back(report.equity_curve[i].equity);
    const double reported = report.metrics.equity.max_equity_drawdown;
    BacktestEngine::free_report(&report);
    REQUIRE(equity.size() == points.size());
    for (std::size_t i = 0; i < points.size(); ++i) near(equity[i], 10000 + points[i]);
    near(reported, fall);
}

// Ten bought at the opening of bar 2 and sold at the opening of bar 4. The rate
// goes from 1 to 1.5 at this second, inside bar 2 or where bar 3 opens. Bar 2
// closes 10 higher at second 120, so its calculation has 10 * 10 * 1.5.
void at_the_close_behind_a_step(double side, int second, bool stream) {
    Program h;
    h.orders = {{1, tx(10 * side, "in")}, {3, flat("out")}};
    play(h, setup(), rates({{0, 1}, {second, 1.5}}), bars_of(side, {still, up, high, high, high}), stream);
    expect_money(h, {0, 150, 150, 150, 150}, {0, 150, 150, 150, 150}, 0);
    REQUIRE(h.rows().size() == 1);
    near(h.rows()[0].pnl, 150);
}

// Ten traded behind the calculations of bars 1 and 2, for one percent each. Bar 2
// closes at second 120, where the rate goes to 1.5:
//   100 * 10 / 100 = 10 for the entry, and 10 * 10 * 1.5 = 150 with the exit
//   the exit costs 110 * 10 * 1.5 / 100 = 16.5 for a long, 13.5 for a short at 90
// Where a bar keeps the rate of its opening, 100 is earned, and the exit costs 11 or 9.
// Source of that: docs/pages/native-engine.md: "With `NativeRunSpec::account_fx_at_bar_open` a
// chart bar keeps the rate of its opening to its end, its close and its closing
// calculation included."
void trades_behind_the_calculation(double side, bool keeps) {
    Program h;
    h.orders = {{1, tx(10 * side, "in")}, {2, flat("out")}};
    auto s = setup();
    s.account_fx_at_bar_open = keeps;
    s.close_execution = NativeCloseExecution::AfterCalculation;
    s.fee_kind = NativeFeeKind::Percent;
    s.fee_value = 1;
    play(h, s, rates({{0, 1}, {120, 1.5}}), bars_of(side, {still, up, high, high, high}));
    const double gain = keeps ? 100 : 150;
    const double fees = keeps ? (side > 0 ? 21 : 19) : side > 0 ? 26.5 : 23.5;
    const double net = gain - fees;
    expect_money(h, {0, gain - 10, net, net, net}, {0, net, net, net, net}, 0);
    REQUIRE(h.rows().size() == 1);
    near(h.rows()[0].pnl, net);
    near(h.rows()[0].commission, fees);
    near(h.rows()[0].max_runup, gain - 10);
}

// The run's own rate of 2 holds until the curve begins at second 120, with 1.
// Bar 2's calculation has 10 * 10 * 1, and the account never falls.
void a_curve_that_begins_later(double side) {
    Program h;
    h.orders = {{1, tx(10 * side, "in")}, {3, flat("out")}};
    auto s = setup();
    s.account_fx = 2;
    play(h, s, rates({{120, 1}}), bars_of(side, {still, up, high, high, high}));
    expect_money(h, {0, 100, 100, 100, 100}, {0, 100, 100, 100, 100}, 0);
}

// The rate goes to 2 at second 60, where bar 1 is calculated: 1000 / (100 * 2) units.
void money_sized_at_the_call(double side) {
    Program h;
    no::Sized size;
    size.side = side > 0 ? no::Side::Long : no::Side::Short;
    size.basis = no::CashValue{1000};
    size.time = no::SizeTime::AtAcceptance;
    h.orders = {{1, no::Request{size, "in", ""}}};
    play(h, setup(), rates({{0, 1}, {60, 2}}), bars_of(side, {still, still, still}));
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].opened_units == 5 * side);
}

// 150 held at 100. At 1.4 they need 150 * 100 * 1.4 / 2 = 10500 of 10000, and
// 500 / 70 = 7.142857142... are sold, cut to whole 1e-8. 1.16.0 sold them at the
// same second, at the next opening.
// Source of the bar: docs/pages/native-engine.md: "A margin call trades at once, at the
// price at which the account's look finds the shortage: an open, a corner of the
// way, a close, a tick, the price of a fill."
void called_at_the_close(double side, int second, int bar) {
    Program h;
    h.orders = {{1, tx(150 * side, "in")}};
    play(h, half_needed(), rates({{0, 1}, {second, 1.4}}), bars_of(side, {still, still, still, still, still}));
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].interval_index() == bar - 1);
    CHECK(fills[1].resolved_price == 100);
    near(fills[1].closed_units, 7.14285714);
}

// Bars of three minutes walked in bars of one. The rate goes to 1.4 at second 240,
// where the second smaller bar of bar 2 opens at 0. It falls to -2.
//   at 0:  the 7.14285714 of the row above, and 142.85714286 stay
//   at -2: 200.000000204 are missing at 98 * .7 a unit, 600.000000212 at 102 * .7
// The smaller bar closes at -2 as well. What is still missing there is worth less than
// 1e-8 units.
// Source: docs/pages/native-engine.md: "With a multiple of 1, less than one step of the
// shortage can stay uncovered. That part makes no call of its own."
// 1.16.0 sold 7.14286 and 2.91545 or 8.40336, and had 187.755102 or 164.705882.
void inside_smaller_bars(double side) {
    Program h;
    h.orders = {{1, tx(150 * side, "in")}};
    auto s = half_needed();
    s.input_tf = s.script_tf = "3";
    IntrabarPath::lower_tf path;
    path.tf = "1";
    path.bars = bars_of(side, {still, still, still, still, {0, 0, -2, -2}, {-2, 1, -2, 1},
                               {1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}});
    s.intrabar.value = path;
    play(h, s, rates({{0, 1}, {240, 1.4}}), bars_of(side, {still, {0, 1, -2, 1}, {1, 1, 1, 1}}, 3));
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 3);
    for (const auto& fill : fills) CHECK(fill.interval_index() == 1);
    CHECK(fills[1].resolved_price == 100 && fills[2].resolved_price == 100 - 2 * side);
    near(fills[1].closed_units, 7.14285714);
    near(fills[2].closed_units, side > 0 ? 2.91545189 : 8.40336134);
    // What was sold at -2 lost 2 * 1.4 a unit, what is left gains 1.4.
    const double money = side > 0 ? 187.755102066 : 164.705882376;
    expect_money(h, {0, money, money}, {0, money, money}, 0);
}

// Ten held 20 lower. The rate goes to 2 at second 180, where bar 3 closes: 400
// of the 300 a day may lose.
void a_loss_limit_at_the_close(double side) {
    Program h;
    h.orders = {{1, tx(10 * side, "in")}};
    auto s = setup();
    s.risk.emplace().max_intraday_loss = NativeLossLimit{300, false};
    play(h, s, rates({{0, 1}, {180, 2}}), bars_of(side, {still, {0, 0, -20, -20}, low, low, low}));
    const auto reached = events<no::NativeRiskEvent>(h);
    REQUIRE(reached.size() == 1);
    CHECK(reached[0].cursor.point.interval_index == 2);
    near(reached[0].observed, 400);
    expect_money(h, {0, -200, -400, -400, -400}, {0, -200, -400, -400, -400}, 400);
}

// Ten held. Bar 3 opens 10 lower at the rate of 1, and the 100 lost reach the
// limit of 80. The rate goes to 2 inside that bar. The close that answers the
// limit stands at the end of the bar and books 10 * 10 * 2.
// Source: docs/pages/native-engine.md: "A current execution, its preview and the close of a
// loss limit take the rate at the callback's moment, or at the decision floor if
// that is later. In a run on confirmed bars without smaller ones that floor is the
// time of the next open, in a callback at the open too."
void a_loss_limit_at_the_opening(double side) {
    Program h;
    h.orders = {{1, tx(10 * side, "in")}};
    auto s = setup();
    s.risk.emplace().max_intraday_loss = NativeLossLimit{80, false};
    s.risk->action = NativeRiskAction::FlattenAndBlock;
    play(h, s, rates({{0, 1}, {150, 2}}), bars_of(side, {still, still, {-10, -10, -10, -10}, still}));
    const auto reached = events<no::NativeRiskEvent>(h);
    REQUIRE(reached.size() == 1);
    CHECK(reached[0].cursor.point.interval_index == 2);
    near(reached[0].observed, 100);
    REQUIRE(h.rows().size() == 1);
    CHECK(h.rows()[0].exit_price == 100 - 10 * side);
    near(h.rows()[0].pnl, -200);
}

// Whole units, 20 of them with 1000. Bar 3 opens 10 lower: 800 against 900 for the
// long, 1100 for the short, and 100 / 45 or 300 / 55 are sold there. The rate falls to
// a half inside that bar, behind the sale, which loses 10 a unit.
// Source: docs/pages/native-engine.md: "A margin call trades at the moment of its price."
void called_at_the_opening_before_a_step(double side) {
    Program h;
    h.orders = {{1, tx(20 * side, "in")}};
    auto s = half_needed();
    s.initial_capital = 1000;
    s.quantity_grid = 1;
    play(h, s, rates({{0, 1}, {150, .5}}), bars_of(side, {still, still, {-10, -10, -10, -10}, still}));
    REQUIRE(h.rows().size() == 1);
    CHECK(h.rows()[0].exit_price == 100 - 10 * side);
    CHECK(h.rows()[0].qty == (side > 0 ? 2 : 5));
    near(h.rows()[0].pnl, side > 0 ? -20 : -50);
}

// Ten held. Bar 3 opens 10 higher with one more unit and a sale of five behind it.
// The rate goes to 2 where that bar closes. A question in the hook of the first
// fill already has the new rate, but the sale behind it still earns 5 * 10 * 1:
//   long:  1050 + 2 * (6 * L - 610) == 6 * L, so L == 170 / 6
//   short: 1050 + 2 * (590 - 6 * L) == 6 * L, so L == 2230 / 18
// Source: docs/pages/native-engine.md: "The same rate applies to sizing, execution terms,
// settlement and risk."
void a_question_between_two_fills(double side) {
    Program h;
    h.orders = {{1, tx(10 * side, "in")}, {2, tx(side, "more")}, {2, tx(-5 * side, "less")}};
    std::optional<double> level;
    h.notification = [](Host& host, const no::ExecutionAppliedEvent&) { (void)host.native_liquidation_price(); };
    h.calculation = [&](Host& host) {
        if (host.calculations == 3) level = host.native_liquidation_price();
    };
    auto s = half_needed();
    s.initial_capital = 1000;
    play(h, s, rates({{0, 1}, {180, 2}}), bars_of(side, {still, still, high, high}));
    REQUIRE(level.has_value());
    near(*level, side > 0 ? 170. / 6 : 2230. / 18);
}

// Ten held at the end. The rate goes to 1.5 where the last bar closes 10 higher.
// The last point has it, the row of the held units has not, as in 1.16.0.
// Source: docs/pages/native-engine.md: "Its rate is the one in force when the last input
// bar opened."
void held_at_the_end(double side) {
    Program h;
    h.orders = {{1, tx(10 * side, "in")}};
    auto s = setup();
    s.report_open_position_at_end = true;
    play(h, s, rates({{0, 1}, {120, 1.5}}), bars_of(side, {still, up}));
    expect_money(h, {0, 150}, {0, 150}, 0);
    REQUIRE(h.report_trade_count() == 1);
    const auto row = h.get_report_trade(0);
    CHECK(row.open_at_end && row.exit_price == 100 + 10 * side);
    near(row.pnl, 100);
}

// Source: include/pineforge/native_run_spec.hpp: "Only false, in a run with a curve,
// affects run identity."
void the_setting_in_the_identity() {
    const auto own = setup();
    auto opening = own;
    opening.account_fx_at_bar_open = true;
    CHECK(native_run_spec_digest(own) != native_run_spec_digest(opening));
    for (const bool changes : {false, true}) {
        Host first, second;
        REQUIRE(first.configure_native(own).status == NativeSetupStatus::Applied);
        REQUIRE(second.configure_native(opening).status == NativeSetupStatus::Applied);
        if (changes)
            for (Host* host : {&first, &second})
                REQUIRE(host->configure_native_fx_curve(rates({{0, 1}, {60, 2}})).status
                        == NativeSetupStatus::Applied);
        CHECK((first.native_continuation_hash() != second.native_continuation_hash()) == changes);
    }
}

}  // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string held = side > 0 ? "long: " : "short: ";
        test((held + "a step inside the bar").c_str(), [side] { at_the_close_behind_a_step(side, 90, false); });
        test((held + "a step at the next opening").c_str(), [side] { at_the_close_behind_a_step(side, 120, false); });
        test((held + "a stream of bars").c_str(), [side] { at_the_close_behind_a_step(side, 90, true); });
        test((held + "trades behind the calculation").c_str(), [side] { trades_behind_the_calculation(side, false); });
        test((held + "a bar keeps its rate").c_str(), [side] { trades_behind_the_calculation(side, true); });
        test((held + "a curve that begins later").c_str(), [side] { a_curve_that_begins_later(side); });
        test((held + "money sized at the call").c_str(), [side] { money_sized_at_the_call(side); });
        test((held + "called at the close, a step at the next opening").c_str(), [side] { called_at_the_close(side, 120, 2); });
        test((held + "called at the close, a step inside the bar").c_str(), [side] { called_at_the_close(side, 150, 3); });
        test((held + "a step between smaller bars").c_str(), [side] { inside_smaller_bars(side); });
        test((held + "a loss limit at the close").c_str(), [side] { a_loss_limit_at_the_close(side); });
        test((held + "a loss limit at the opening").c_str(), [side] { a_loss_limit_at_the_opening(side); });
        test((held + "called at the opening before a step").c_str(), [side] { called_at_the_opening_before_a_step(side); });
        test((held + "a question between two fills").c_str(), [side] { a_question_between_two_fills(side); });
        test((held + "held at the end").c_str(), [side] { held_at_the_end(side); });
    }
    test("the setting in the identity", the_setting_in_the_identity);
    std::printf("test_native_rate_moments: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
