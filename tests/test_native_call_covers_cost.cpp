// A program's margin call also covers what it costs itself: its fee, and what its own price
// loses by the slippage and the price grid of the run, or as the program names it.
//
// Source: docs/pages/native-engine.md, "When equity falls short": "A call also covers what it
// costs itself", "A fee per order is added to the missing money. What each unit costs is
// taken off the margin that the unit requires.", "The cost makes a call larger, but it
// makes none" and "The host is asked for that price once for each call, before its units are
// fixed".
//
// A hundred units trade at 100, and half of their worth is required. Then one price comes
// twenty times, and 60 of money are missing there. All prices are the long's, a short has
// them mirrored at 100.
//
// Red before the change: a call left its own cost uncovered. The next look at the same price
// found that and made another call, twenty in all.
//
// A script's call leaves its cost out. That is recorded, and test_issue_1394_cash_order_margin
// has it.
#include "native_current_fixture.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

constexpr int looks = 20;
constexpr double unit = 1e-8;  // the step of a size when the run declares none

double at(double side, double price) { return side > 0 ? price : 200 - price; }

NativeRunSpec setup(double capital, NativeFeeKind kind, double fee, std::uint32_t slippage = 0) {
    auto s = spec("call-covers-cost", fee);
    s.fee_kind = kind;
    s.slippage_ticks = slippage;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.initial_capital = capital;
    s.margin = NativeMarginModel{.5, .5, .5, .5, 1};
    return s;
}

// The entry trades at the opening of the second bar. The prints of the third are one of 100
// and then twenty at `price`. Gives the units of every call.
std::vector<double> stand_still(Host& h, const NativeRunSpec& s, double side, double price) {
    h.calculation = [side](Host& host) {
        if (host.calculations == 1) put(host, tx(100 * side, "entry"));
    };
    const Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 100, 100, 100, 1, T + 60000}};
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    REQUIRE(h.stream_begin(bars, 2, "1", "1"));
    for (int i = 0; i <= looks; ++i)
        REQUIRE(h.stream_push_tick(TradeTick{T + 121000 + i * 1000, std::uint64_t(i + 1), i ? at(side, price) : 100, 1}));
    REQUIRE(h.stream_end(false));
    completed(h);
    std::vector<double> units;
    for (const auto& call : events<no::MarginCallEvent>(h)) units.push_back(call.units);
    CHECK(events<no::ExecutionAppliedEvent>(h).size() == units.size() + 1);
    return units;
}

struct Cost {
    const char* name;
    NativeFeeKind kind;
    double fee;
    bool grid;               // fills on a grid of .1, instead of one tick of slippage
    double price;
    double capital[2];       // the long's and the short's
    double units[2];
};

// Every capital leaves 60 missing at the price: 100 units take their entry's fee, 1 by the
// slippage or nothing on the grid, and 300 by the way (296 where the price is 97.04).
// What a unit gives back is its margin, .5 * 97 or .5 * 103, less what it costs.
//   fee of 10 per order:  70 / (48.5 - .01)          and 70 / (51.5 - .01)
//   2 percent:            60 / (48.5 - 1.9398 - .01) and 60 / (51.5 - 2.0602 - .01)
//   2 per unit:           60 / (48.5 - 2.01)         and 60 / (51.5 - 2.01)
//   97.04 sells at 97:    70 / (48.52 - .04), and 102.96 buys at 103: 70 / (51.48 - .04)
const Cost costs[] = {
    {"a fee per order", NativeFeeKind::CashPerExecution, 10, false, 97, {5101, 5401}, {1.44359661, 1.35948727}},
    {"a percent", NativeFeeKind::Percent, 2, false, 97, {5291.02, 5590.98}, {1.28893108, 1.21384266}},
    {"a fee per unit", NativeFeeKind::CashPerUnit, 2, false, 97, {5291, 5591}, {1.29060012, 1.21236613}},
    {"a price grid", NativeFeeKind::CashPerExecution, 10, true, 97.04, {5098, 5394}, {1.44389438, 1.36080870}},
};

// One call at the price for all twenty looks, and behind it less than one step is missing.
// A declared step of .5 cuts every size of the table to 1.
void one_call(const Cost& cost, double side, double step) {
    auto s = setup(cost.capital[side < 0], cost.kind, cost.fee, cost.grid ? 0 : 1);
    if (cost.grid) {
        s.price_tick = .1;
        s.price_grid = NativePriceGrid::QuantizeFills;
    }
    if (step > unit) s.quantity_grid = step;
    Host h;
    const auto units = stand_still(h, s, side, cost.price);
    REQUIRE(units.size() == 1);
    near(units[0], step > unit ? 1 : cost.units[side < 0]);
    const double price = at(side, cost.price);
    const double held = 100 - units[0];
    near(h.physical_position().signed_units, side * held);
    CHECK(held * price * .5 - h.native_marked_equity(price) < step * price * .5);
}

// A fee of 50 percent is as large as the margin of a unit. No sale restores money, so the
// call sells everything. The entry's fee is 5000.
void nothing_left_of_a_unit(double side) {
    Host h;
    const auto units = stand_still(h, setup(side > 0 ? 10090 : 10390, NativeFeeKind::Percent, 50), side, 97);
    REQUIRE(units.size() == 1);
    CHECK(units[0] == 100 && h.physical_position().signed_units == 0);
}

// 40 of money are missing, and a whole unit gives back 48.5 or 51.5. That leaves no whole
// step, so there is no call. With its fee of 100 a call would have sold two.
void the_cost_makes_no_call(double side) {
    auto s = setup(side > 0 ? 5210 : 5510, NativeFeeKind::CashPerExecution, 100);
    s.quantity_grid = 1;
    Host h;
    CHECK(stand_still(h, s, side, 97).empty());
    CHECK(h.physical_position().signed_units == 100 * side);
}

// With the value false a call leaves its cost to the next look. The first sells for 60, the
// next for the fee of 10 and one tick of each unit just sold, and so on at every print.
void the_value_is_false(double side) {
    auto s = setup(side > 0 ? 5101 : 5401, NativeFeeKind::CashPerExecution, 10, 1);
    s.margin->margin_call_covers_cost = false;
    const std::vector<double> expected = side > 0
        ? std::vector<double>{1.23711340, .20644064, .20622813, .20622809, .20622809, .20622809, .20622808,
                              .20622809, .20622809, .20622809, .20622809, .20622809, .20622808, .20622809,
                              .20622809, .20622809, .20622809, .20622809, .20622808, .20622809}
        : std::vector<double>{1.16504854, .19440098, .19421250, .19421247, .19421247, .19421247, .19421247,
                              .19421247, .19421246, .19421247, .19421247, .19421247, .19421247, .19421247,
                              .19421247, .19421246, .19421247, .19421247, .19421247, .19421247};
    Host h;
    const auto units = stand_still(h, s, side, 97);
    REQUIRE(int(units.size()) == looks);
    for (int i = 0; i < looks; ++i) near(units[i], expected[i]);
    near(h.physical_position().signed_units, side > 0 ? 94.84434033 : -95.14472601);
}

// A program with a price of its own for every order: that much worse than the run's, or better
// where the number is below zero.
struct Priced final : Host {
    struct Question {
        no::RequestHandle order;
        std::string label;
        no::MatchCursor place;
        double units;
    };
    double worse;
    mutable std::vector<Question> asked;  // about calls
    explicit Priced(double by) : worse(by) {}

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        terms.resolved_price += facts.is_buy ? worse : -worse;
        const auto* some = std::get_if<no::RemainingUnits>(&facts.remaining);  // or all that is held
        if (facts.definition->origin == no::RequestOrigin::KernelLiquidation)
            asked.push_back({facts.target, facts.definition->request.label, facts.cursor,
                             some ? some->q : facts.scope_exposure_units});
        return terms;
    }
};

// The price, the closed and the opened units of every fill.
std::vector<double> trades(const Host& h) {
    std::vector<double> out;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(h))
        out.insert(out.end(), {fill.resolved_price, fill.closed_units, fill.opened_units});
    return out;
}

// Here a twentieth of the position's worth is required, every order pays 10, and 75 of money
// are missing at 93, or for the short at 107. A unit gives back 4.65 or 5.35 there, less what
// the program's price loses. The program is asked once about each call, and sees the units
// that the call would sell at the run's own price: 85 / 4.65 or 85 / 5.35.
//
// The run's own slippage of the same size trades the same, to the last digit.
//
// Red before the change: the loss was not counted. The next look at the same price found it and
// made another call with a fee of its own, up to twenty in all. A better price sold too much.
//
// With a better price the part of a step that is cut off can be a whole one for the next look,
// which counts 4.65 or 5.35 for a unit again. The call sells that step as well. The source is the
// same page: "If the part of a step that is cut off then makes a whole step at the price of the
// look, the call sells one step more" and "less than one step is missing behind it at that price".
//   0.5 better:                85 / 5.15 = 16.504854368 leaves 0.99 steps of the look, so none more
//                              85 / 5.85 = 14.529914529 leaves 1.08, so the short sells one more
//   6 better in whole units:   85 / 10.65 = 7.98 leaves 10.45 of money behind 7 units, so 8
//                              85 / 11.35 = 7.49 leaves  5.55 of money behind 7 units, so 8
// Red before the change: the next look sold that step, and the fee of its own call. In whole units
// the long sold 7 and then nine times one, the short 7 and then one.
void own_price(double side, double worse, double units, double step = unit) {
    auto s = setup((side > 0 ? 1100 : 1170) + 100 * worse, NativeFeeKind::CashPerExecution, 10);
    s.margin = NativeMarginModel{.05, .05, .05, .05, 1};
    s.margin->liquidation_label = "sold";
    if (step > unit) s.quantity_grid = step;
    Priced h(worse);
    const auto calls = stand_still(h, s, side, 93);
    REQUIRE(calls.size() == 1);
    near(calls[0], units);
    near(h.physical_position().signed_units, side * (100 - units));

    REQUIRE(h.asked.size() == 1);
    const auto& asked = h.asked[0];
    const auto sale = events<no::ExecutionAppliedEvent>(h).back();
    if (step > unit) near(asked.units, side > 0 ? 18 : 15);
    else near(asked.units, side > 0 ? 18.27956989 : 15.88785046);
    CHECK(asked.order == sale.handle() && asked.place == sale.cursor);
    CHECK(asked.label == "sold" && sale.request().label == "sold");

    if (worse < 0) return;
    Host slipped;
    s.slippage_ticks = std::uint32_t(100 * worse);
    CHECK(stand_still(slipped, s, side, 93) == calls);
    CHECK(trades(slipped) == trades(h));
}

// A program that fails in this question ends the run. Its call was no order yet.
//
// Red before the change: the order was accepted, and then the program was asked.
void no_answer() {
    struct Failing final : Host {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            if (facts.definition->origin == no::RequestOrigin::KernelLiquidation) throw std::runtime_error("no price");
            return Host::resolve_execution_terms(facts);
        }
    } h;
    h.calculation = [](Host& host) {
        if (host.calculations == 1) put(host, tx(100, "entry"));
    };
    run(h, setup(5100, NativeFeeKind::CashPerExecution, 10), {100, 100, 97});
    CHECK(h.native_state().kind == NativeLifecycleKind::Failed && h.last_error() == "no price");
    CHECK(events<no::AcceptedEvent>(h).size() == 1 && events<no::ExecutionAppliedEvent>(h).size() == 1);
}

constexpr double infinite = std::numeric_limits<double>::infinity();

// A program whose price is no finite number, for every order but its entry. A call ends as an order
// of the program's own does. In the queue both are refused, and the run goes on: the next look makes
// a new call. Behind a trade at once a call has the place of that trade, and there both end the run.
//
// Source: docs/pages/native-engine.md: "A nonfinite resolved price rejects a queued match with
// `NonpositivePrice`; for a current execution it fails the run."
//
// Red before the change: a call with an endlessly good price was not made, so nobody heard of it.
// The other rows were so before.
struct Priceless final : Host {
    double price;
    explicit Priceless(double of = std::numeric_limits<double>::quiet_NaN()) : price(of) {}

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (facts.definition->request.label != "entry") terms.resolved_price = price;
        return terms;
    }
};

void no_number(double side, double price) {
    Priceless h(price);
    h.notification = [](Host& host, const no::ExecutionAppliedEvent&) { put(host, reduce(20, "own")); };
    const auto s = setup(side > 0 ? 5100 : 5400, NativeFeeKind::CashPerExecution, 10);
    CHECK(stand_still(h, s, side, 97).empty());
    CHECK(h.physical_position().signed_units == 100 * side);
    const auto refused = events<no::MatchRejectedEvent>(h);
    REQUIRE(int(refused.size()) == 1 + looks);
    for (int i = 0; i <= looks; ++i) {
        CHECK(refused[i].reason == no::MatchRejectReason::NonpositivePrice);
        CHECK((refused[i].definition->origin == no::RequestOrigin::KernelLiquidation) == (i > 0));
    }
}

// The entry trades on the way of the second bar. In its reply the program trades at once: 20 of
// these units, or a hundred more. Those trade, but the money doesn't carry them.
void no_number_at_once(double side, bool own) {
    Priceless h;
    h.calculation = [side](Host& host) {
        if (host.calculations != 1) return;
        auto entry = tx(100 * side, "entry");
        entry.trigger = no::Stop{at(side, 101)};
        put(host, entry);
    };
    h.notification = [side, own](Host& host, const no::ExecutionAppliedEvent&) {
        if (host.notified.size() == 1) apply(host, put(host, own ? reduce(20, "own") : tx(100 * side, "entry")));
    };
    auto s = setup(5200, NativeFeeKind::CashPerExecution, 10);
    s.margin->initial_long = s.margin->initial_short = 0;
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, side > 0 ? 102. : 100., side > 0 ? 100. : 98., 100, 1, T + 60000}};
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    h.run(bars, 2);
    CHECK(h.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(h.native_state().failure.code == NativeFailureCode::SettlementFailure);
    CHECK(int(events<no::ExecutionAppliedEvent>(h).size()) == (own ? 1 : 2));
}

struct Report : ReportC {
    explicit Report(const Host& run) : ReportC{} { run.fill_report(this); }
    ~Report() { BacktestEngine::free_report(this); }
    Report(const Report&) = delete;
};

template<class Row, class... Field>
bool same(const Row& a, const Row& b, Field Row::*... field) {
    return (... && !std::memcmp(&(a.*field), &(b.*field), sizeof(a.*field)));
}

// Without a fee, slippage and a price grid a call costs nothing, so the value changes no
// bit of the report. This holds below zero too, where the sizes count without their sign:
// 990 of money and 100 units from 10 give -410 at -4, and -360 are required there.
void costs_nothing() {
    const auto run_with = [](Host& h, bool covers) {
        auto s = spec("call-costs-nothing");
        s.close_execution = NativeCloseExecution::NextEligiblePoint;
        s.report_policy = NativeReportPolicy::KernelRecorded;  // a point of the curve for each bar
        s.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
        s.initial_capital = 990;
        s.margin = NativeMarginModel{.9, .9, .9, .9, 1, covers};
        h.calculation = [](Host& host) {
            if (host.calculations == 1) put(host, tx(100, "entry"));
        };
        run(h, s, {10, 10, 5, -4, 6, 7});
        completed(h);
    };
    Host covering, plain;
    run_with(covering, true);
    run_with(plain, false);
    const auto calls = events<no::MarginCallEvent>(plain);
    REQUIRE(!calls.empty());
    near(calls[0].units, 13.88888888);  // 50 / 3.6
    CHECK(calls[0].fill_price == -4);
    CHECK(events<no::MarginCallEvent>(covering).size() == calls.size());

    const Report a(covering), b(plain);
    REQUIRE(a.trades_len == b.trades_len && a.equity_curve_len == b.equity_curve_len);
    CHECK(a.trades_len > 0 && a.equity_curve_len == 6);
    CHECK(same<ReportC>(a, b, &ReportC::total_trades, &ReportC::net_profit, &ReportC::input_bars_processed,
                        &ReportC::script_bars_processed, &ReportC::metrics));
    CHECK(!std::memcmp(a.equity_curve, b.equity_curve, a.equity_curve_len * sizeof(*a.equity_curve)));
    for (int i = 0; i < a.trades_len; ++i)
        CHECK(same(a.trades[i], b.trades[i], &TradeC::entry_time, &TradeC::exit_time, &TradeC::entry_price,
                   &TradeC::exit_price, &TradeC::pnl, &TradeC::pnl_pct, &TradeC::is_long, &TradeC::max_runup,
                   &TradeC::max_drawdown, &TradeC::qty, &TradeC::commission, &TradeC::entry_bar_index,
                   &TradeC::exit_bar_index, &TradeC::open_at_end, &TradeC::entry_commission));
}

}  // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string held = side > 0 ? "long: " : "short: ";
        for (const auto& cost : costs)
            for (const double step : {unit, .5})
                test((held + cost.name + (step > unit ? ", declared step" : "")).c_str(),
                     [&] { one_call(cost, side, step); });
        test((held + "nothing is left of a unit").c_str(), [side] { nothing_left_of_a_unit(side); });
        test((held + "the cost makes no call").c_str(), [side] { the_cost_makes_no_call(side); });
        test((held + "the value is false").c_str(), [side] { the_value_is_false(side); });
        // 85 / (4.65 - .5) and 85 / (5.35 - .5). Where a unit loses 6, nothing is left of it, and
        // all is sold.
        test((held + "the program's price is worse").c_str(),
             [side] { own_price(side, .5, side > 0 ? 20.48192771 : 17.52577319); });
        test((held + "the program's price is better").c_str(),
             [side] { own_price(side, -.5, side > 0 ? 16.50485436 : 14.52991453); });
        test((held + "the program's price is much better").c_str(), [side] { own_price(side, -6, 8, 1); });
        test((held + "the program's price takes all of a unit").c_str(), [side] { own_price(side, 6, 100); });
        test((held + "the program's price is no number").c_str(),
             [side] { no_number(side, std::numeric_limits<double>::quiet_NaN()); });
        test((held + "the program's price is endlessly good").c_str(), [side] { no_number(side, side * infinite); });
        test((held + "the program's price is endlessly bad").c_str(), [side] { no_number(side, -side * infinite); });
        test((held + "no number, a sale at once").c_str(), [side] { no_number_at_once(side, true); });
        test((held + "no number, a call behind a trade at once").c_str(), [side] { no_number_at_once(side, false); });
    }
    test("the program gives no price", no_answer);
    test("a call that costs nothing", costs_nothing);
    std::printf("test_native_call_covers_cost: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
