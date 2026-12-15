// R4-D L1g generic sampled-point activation witness.
#include <pineforge/native_host.hpp>
#include "../src/native_execution_consumer.hpp"

#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifndef PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V22
#error "L1g sampled-point witnesses require the v17 native host surface"
#endif

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {

int checks = 0;
int failures = 0;

#define CHECK(expr) do {                                                         \
    ++checks;                                                                    \
    if (!(expr)) {                                                               \
        ++failures;                                                              \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);            \
    }                                                                            \
} while (0)

NativeRunSpec sampled_spec(const char* key) {
    NativeRunSpec spec;
    // Reads its whole event record once the run has ended (V19-B).
    spec.event_retention = NativeEventRetention::Full;
    spec.identity = {key, 1};
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.tickerid = "L1G:SAMPLED";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 10'000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0.0;
    IntrabarPath::synthesized path;
    path.samples = 4;
    path.distribution = MagnifierDistribution::ENDPOINTS;
    spec.intrabar.value = std::move(path);
    return spec;
}

std::optional<no::ExecutionAppliedEvent> applied(
        const NativeStrategyHost& host, const char* label) {
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* event = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
            if (event->request().label == label) return *event;
        }
    }
    return std::nullopt;
}

std::optional<no::ActivatedEvent> activation(
        const NativeStrategyHost& host, const char* label) {
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* event = std::get_if<no::ActivatedEvent>(&*row.command)) {
            if (event->definition->request.label == label) return *event;
        }
    }
    return std::nullopt;
}

class CrossingHost final : public NativeStrategyHost {
public:
    explicit CrossingHost(bool short_opening) : short_opening_(short_opening) {}

    void on_native_run_begin() override {
        no::Request opening;
        opening.intent = no::Transact{short_opening_ ? -1.0 : 1.0};
        opening.label = short_opening_ ? "short-opening" : "long-opening";
        const auto parent = submit(opening).handle;
        CHECK(parent.has_value());
        if (!parent) return;

        no::Request resting;
        resting.intent = no::Reduce{no::ExplicitUnits{1.0}};
        resting.owner = no::WaitForApplied{*parent};
        resting.trigger = short_opening_ ? no::Trigger{no::Limit{95.0}}
                                        : no::Trigger{no::Stop{95.0}};
        resting.label = short_opening_ ? "buy-limit-gap" : "sell-stop-gap";
        CHECK(submit(resting).handle.has_value());
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

private:
    bool short_opening_ = false;
};

void run_crossing_case(bool short_opening, const char* key, const char* label) {
    CrossingHost host(short_opening);
    CHECK(host.configure_native(sampled_spec(key)).status == NativeSetupStatus::Applied);
    // The first eligible sample beyond 95 is 94.5.
    const Bar bar{100.0, 100.5, 94.5, 96.0, 50.0, 60'000};
    host.run(&bar, 1, "1", "1", true, 4, MagnifierDistribution::ENDPOINTS);

    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    const auto filled = applied(host, label);
    CHECK(filled.has_value());
    if (filled) {
        CHECK(filled->raw_price == 94.5);
        CHECK(filled->resolved_price == 94.5);
        CHECK(filled->cursor.t == 0);
        CHECK(filled->cursor.point.path_phase == NativePathPhase::Open);
        CHECK(filled->cursor.point.provenance == NativePriceProvenance::ModeledOHLCOpen);
    }
    if (!short_opening) {
        const auto activated = activation(host, label);
        CHECK(activated.has_value());
        if (activated) CHECK(activated->reached_price == 94.5);
    }
    CHECK(host.trade_count() == 1);
}

// Recorded on TradingView (2026-12-15): an order sent at the open trades at the first owned open.
void opening_budget_uses_the_first_leg() {
    struct Opening final : NativeStrategyHost {
        void on_native_run_begin() override {
            collect_fill_stretches(NativeExecutionConsumer::bound(*this));
        }
        void on_native_bar_open(const Bar&, const NativeDecisionContext& context) override {
            if (context.coordinate.interval_index) return;
            no::Request order{no::Transact{1}, "opening", ""};
            order.capacity = no::PointBudget{1};
            CHECK(submit(order).handle.has_value());
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    auto setup = sampled_spec("opening-budget");
    setup.intrabar = {};
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.exact_waypoint_execution = false;
    CHECK(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 106, 99, 105, 1, 60'000}, {107, 107, 107, 107, 1, 120'000}};
    host.run(bars, 2);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    const auto fill = applied(host, "opening");
    CHECK(fill && fill->interval_index() == 0 && fill->resolved_price == 100);
}

// "Its point-only eligibility is inherent to this mode, so there is no separate SampleEligibility member."
void sparse_samples_miss_the_high() {
    struct AtHigh final : NativeStrategyHost {
        void on_native_run_begin() override {
            no::Request order{no::Transact{1}, "cross", "", no::Stop{109}};
            CHECK(submit(order).handle.has_value());
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    auto spec = sampled_spec("sparse-walk");
    spec.intrabar.value = IntrabarPath::synthesized{3, MagnifierDistribution::UNIFORM};
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar bar{100, 110, 99, 105, 1, 60'000};
    host.run(&bar, 1);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(!applied(host, "cross"));
}

// "the margin call before everything else, with the units counted where it was found, also if the money is enough again by then."
void smaller_close_carries_call() {
    struct Carry final : NativeStrategyHost {
        void on_native_run_begin() override {
            CHECK(submit({no::Transact{10}, "entry", "", no::Stop{110}}).handle.has_value());
            CHECK(submit({no::Transact{1}, "buy", "", no::Stop{120}}).handle.has_value());
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
        void on_native_applied(const no::ExecutionAppliedEvent& fill,
                               const NativeDecisionContext&) override {
            if (fill.request().label == "entry")
                NativeExecutionConsumer::bound(*this).set_position_margin(*this, {.5, 4}, fill);
        }
    } host;
    auto spec = sampled_spec("carry-to-opening");
    spec.input_tf = spec.script_tf = "2";
    spec.initial_capital = 550;
    spec.quantity_grid = 1;
    spec.margin.emplace().maintenance_long = .5;
    spec.margin->initial_short = .01;
    IntrabarPath::lower_tf lower;
    lower.tf = "1";
    lower.bars = {{100, 111, 99, 100, 1, 120'000}, {130, 130, 130, 130, 1, 180'000}};
    spec.intrabar.value = lower;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar bar{100, 130, 99, 130, 2, 120'000};
    host.run(&bar, 1);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    const auto buy = applied(host, "buy");
    const auto call = applied(host, "__kernel_liquidation__");
    // "If something is missing, the call is for `4 × floor(missing / (price × rate) / step)` steps; if that is zero, for one whole unit."
    // The first close leaves 450 against 500. The four waiting units
    // sell before the buy at the next opening, even after recovery.
    CHECK(buy && call && call->ordinal < buy->ordinal);
    CHECK(buy && buy->resolved_price == 130 && buy->filled_working == 1);
    CHECK(call && call->resolved_price == 130 && call->closed_units == 4);
    CHECK(host.physical_position().signed_units == 7);
}

// "A later look that finds nothing missing leaves a waiting call as it is; one that finds something missing counts it anew."
// Recorded on TradingView (2026-12-15): the start stands on the tick within the declared allowance.
void a_trail_start_takes_the_waiting_call(double arm, double start) {
    struct Start final : NativeStrategyHost {
        Start() { set_syminfo_metadata("pricescale", 1); }
        double level = 0;
        void on_native_run_begin() override {
            const auto entry = submit({no::Transact{-10}, "entry", "", no::Stop{100}}).handle;
            CHECK(entry);
            if (!entry) return;
            no::Request trail{no::Reduce{no::ExplicitUnits{1}}, "trail", "", no::Trail{20, level}};
            trail.owner = no::WaitForApplied{*entry};
            CHECK(submit(trail).handle);
        }
        void on_native_applied(const no::ExecutionAppliedEvent& fill,
                               const NativeDecisionContext&) override {
            if (fill.request().label == "entry")
                NativeExecutionConsumer::bound(*this).set_position_margin(*this, {.5, 4}, fill);
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    host.level = arm;
    auto spec = sampled_spec("call-at-start");
    spec.intrabar = {};
    spec.price_tick = 1;
    spec.initial_capital = 480;
    spec.quantity_grid = 1;
    spec.margin.emplace().maintenance_short = .5;
    spec.margin->initial_long = .01;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar bar{101, 102, 95, 97, 1, 60'000};
    host.run(&bar, 1);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    // The shortage at 100 is 20. The one-unit call survives recovery
    // at the start, before the walk continues to 95.
    const auto call = applied(host, "__kernel_liquidation__");
    CHECK(call && call->resolved_price == start && call->closed_units == 1);
    CHECK(host.physical_position().signed_units == -9);
}

// "What the script sends at a halt without a second round, and a margin call found there, trades at the next halt, an open: the margin call before everything else, with the units counted where it was found, also if the money is enough again by then."
void intermediate_close_keeps_the_fill() {
    struct Intermediate final : NativeStrategyHost {
        int replies = 0;
        int closes = 0;
        void on_native_run_begin() override {
            collect_fill_stretches(NativeExecutionConsumer::bound(*this));
            CHECK(submit({no::Transact{1}, "return", "", no::StopLimit{102, 101}}).handle.has_value());
        }
        void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                                   NativeCalculationReason reason,
                                   const no::ExecutionAppliedEvent* fill) override {
            if (reason == NativeCalculationReason::BarClose) {
                ++closes;
                CHECK(physical_position().signed_units == 2);
                return;
            }
            ++replies;
            CHECK(reason == NativeCalculationReason::OrderFill);
            CHECK(bar.close == 108 && bar.high == 110 && bar.volume == 7);
            if (replies == 2) {
                CHECK(fill && fill->resolved_price == 107);
                CHECK(context.sub_index == 1 && context.coordinate.path_phase == NativePathPhase::Open);
                CHECK(physical_position().signed_units == 2);
                return;
            }
            CHECK(fill && fill->resolved_price == 101);
            CHECK(context.sub_index == 0 && context.coordinate.path_phase == NativePathPhase::Close);
            CHECK(physical_position().signed_units == 1);
            CHECK(submit({no::Transact{1}, "next", ""}).handle.has_value());
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    auto spec = sampled_spec("intermediate-close");
    spec.input_tf = spec.script_tf = "2";
    spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
    IntrabarPath::lower_tf lower;
    lower.tf = "1";
    lower.bars = {{100, 102, 99, 100, 3, 120'000}, {107, 110, 106, 108, 4, 180'000}};
    spec.intrabar.value = lower;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar chart{100, 110, 99, 108, 7, 120'000};
    host.run(&chart, 1);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.replies == 2 && host.closes == 1);
    const auto next = applied(host, "next");
    CHECK(next && next->resolved_price == 107 && next->cursor.point.path_phase == NativePathPhase::Open);
}

// "What trades after the closing calculation brings none."
void confirmed_close_calculates_once() {
    struct Confirmed final : NativeStrategyHost {
        int closes = 0;
        int replies = 0;
        void on_native_run_begin() override {
            collect_fill_stretches(NativeExecutionConsumer::bound(*this));
            CHECK(submit({no::Transact{1}, "return", "", no::StopLimit{102, 101}}).handle.has_value());
        }
        void on_native_recalculate(const Bar&, const NativeDecisionContext&,
                                   NativeCalculationReason reason,
                                   const no::ExecutionAppliedEvent*) override {
            if (reason != NativeCalculationReason::BarClose) {
                ++replies;
                return;
            }
            ++closes;
            CHECK(physical_position().signed_units == 1);
            CHECK(submit({no::Transact{1}, "reply", ""}).handle.has_value());
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    auto spec = sampled_spec("confirmed-close");
    spec.intrabar = {};
    spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
    spec.close_execution = NativeCloseExecution::AfterCalculation;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar chart{100, 102, 99, 100, 3, 120'000};
    host.run(&chart, 1);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.closes == 1 && host.replies == 0);
    const auto reply = applied(host, "reply");
    CHECK(reply && reply->resolved_price == 100);
    CHECK(host.physical_position().signed_units == 2);
}

// "One calculation at every halt of rule 1, whether something has filled or not, and no extra one after a fill."
void distinct_open_before_flat_child() {
    struct Openings final : NativeStrategyHost {
        std::vector<double> quotes;
        void on_native_recalculate(const Bar&, const NativeDecisionContext&,
                                   NativeCalculationReason,
                                   const no::ExecutionAppliedEvent*) override {
            const auto at = current_execution_point();
            CHECK(at.has_value());
            if (at) quotes.push_back(at->price);
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    auto spec = sampled_spec("flat-child");
    spec.input_tf = spec.script_tf = "2";
    spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
    IntrabarPath::lower_tf lower;
    lower.tf = "1";
    lower.bars = {{58, 58, 58, 58, 0, 120'000}};
    spec.intrabar.value = lower;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar bar{50, 58, 50, 57, 1, 120'000};
    host.run(&bar, 1);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    // The retained feed gives one print at 58 between the chart quotes.
    CHECK(host.quotes == (std::vector<double>{50, 58, 57}));
}

// "the closing calculation, the only one here"
// The host supplies only the smaller bar. The chart owns the last jump.
void chart_close_arrival(double close, double expected, NativeCloseExecution policy) {
    struct ClosingHost final : NativeStrategyHost {
        int calculations = 0;
        int fill_calculations = 0;
        double at_close = 0;
        Bar seen{};
        std::uint64_t calculation = 0;
        void on_native_run_begin() override {
            collect_fill_stretches(NativeExecutionConsumer::bound(*this));
            CHECK(submit({no::Transact{1}, "return", "", no::StopLimit{102, 101}}).handle.has_value());
            CHECK(submit({no::Transact{1}, "up", "", no::Stop{105}}).handle.has_value());
            CHECK(submit({no::Transact{-1}, "down", "", no::Stop{95}}).handle.has_value());
        }
        void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                                   NativeCalculationReason reason,
                                   const no::ExecutionAppliedEvent*) override {
            if (reason == NativeCalculationReason::OrderFill) ++fill_calculations;
            if (reason == NativeCalculationReason::BarClose) on_native_bar(bar, context);
        }
        void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
            ++calculations;
            calculation = context.coordinate.ordinal;
            seen = bar;
            at_close = physical_position().signed_units;
            CHECK(submit({no::Transact{1}, "reply", ""}).handle.has_value());
        }
    } host;
    auto spec = sampled_spec("chart-arrival");
    spec.input_tf = spec.script_tf = "2";
    spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
    spec.close_execution = policy;
    IntrabarPath::lower_tf lower;
    lower.tf = "1";
    lower.bars = {{100, 102, 99, 100, 3, 120'000}};
    spec.intrabar.value = lower;
    const Bar chart{100, 110, 90, close, 7, 120'000};
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "chart close NOT COMPARED: setup %d/%d\n",
                     int(setup.status), int(NativeSetupStatus::Applied));
        ++failures;
        return;
    }
    host.run(&chart, 1);
    if (host.native_state().kind != NativeLifecycleKind::Completed || host.calculations != 1) {
        std::fprintf(stderr, "chart close NOT COMPARED: state %d/%d calculations %d/1: %s\n",
                     int(host.native_state().kind), int(NativeLifecycleKind::Completed),
                     host.calculations, host.last_error().c_str());
        ++failures;
        return;
    }
    CHECK(host.fill_calculations == 0);
    CHECK(host.seen.open == chart.open && host.seen.high == chart.high
          && host.seen.low == chart.low && host.seen.close == close && host.seen.volume == chart.volume);
    const auto returning = applied(host, "return");
    CHECK(returning && returning->resolved_price == 101 && returning->ordinal < host.calculation);
    CHECK(host.at_close == 1 + expected);
    const auto up = applied(host, "up");
    const auto down = applied(host, "down");
    CHECK(up.has_value() == (expected > 0));
    CHECK(down.has_value() == (expected < 0));
    for (const auto& fill : {up, down}) {
        if (!fill) continue;
        CHECK(returning && returning->ordinal < fill->ordinal);
        CHECK(fill->ordinal < host.calculation && fill->resolved_price == close);
        CHECK(fill->cursor.point.path_phase == NativePathPhase::Close);
        CHECK(fill->cursor.point.provenance == NativePriceProvenance::ModeledOHLCClose);
    }
    const auto reply = applied(host, "reply");
    CHECK(reply.has_value() == (policy == NativeCloseExecution::AfterCalculation));
    if (reply) CHECK(reply->ordinal > host.calculation && reply->resolved_price == close);
}

// "on the way; a jump, if the last smaller bar closes elsewhere"
void distinct_closes_have_separate_turns() {
    struct OneTurn final : NativeStrategyHost {
        void on_native_run_begin() override {
            no::Request order{no::Transact{2}, "return", "", no::StopLimit{102, 100}};
            order.capacity = no::PointBudget{1};
            CHECK(submit(order).handle.has_value());
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {
            CHECK(physical_position().signed_units == 2);
        }
    } host;
    auto spec = sampled_spec("two-arrivals");
    spec.input_tf = spec.script_tf = "2";
    IntrabarPath::lower_tf lower;
    lower.tf = "1";
    lower.bars = {{100, 102, 99, 100, 1, 120'000}};
    spec.intrabar.value = lower;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar chart{100, 102, 98, 98, 1, 120'000};
    host.run(&chart, 1);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.physical_position().signed_units == 2);
}

// "Absent means that side never liquidates."
// "The account looks at every halt (2d), after the calls of the close (3b, 3c), and after every single lot that a fill closes, cuts or opens;"
// Closing the first lot leaves ten at 79. Before booking its loss
// the balance is 390, below 395. The call waits for the round to end.
void cuts_precede_the_new_position(double sale) {
    struct Cuts final : NativeStrategyHost {
        double sale = 0;
        int cuts = 0;
        void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
            if (ctx.coordinate.interval_index != 0) return;
            CHECK(submit({no::Transact{1}, "first", ""}).handle.has_value());
            CHECK(submit({no::Transact{10}, "second", ""}).handle.has_value());
            CHECK(submit({no::Transact{-sale}, "cut", "", no::Stop{79}}).handle.has_value());
        }
        void on_native_applied(const no::ExecutionAppliedEvent& e, const NativeDecisionContext&) override {
            auto& consumer = NativeExecutionConsumer::bound(*this);
            if (e.request().label == "first") consumer.set_position_margin(*this, {.5, 4}, e);
            if (e.request().label != "cut") return;
            ++cuts;
            CHECK(e.closed_trade_count == 2);
            CHECK(consumer.has_position_margin());
            CHECK(physical_position().signed_units == 11 - sale);
        }
    } host;
    host.sale = sale;
    auto spec = sampled_spec("successive-cuts");
    spec.intrabar = {};
    spec.initial_capital = 600;
    spec.quantity_grid = 1;
    spec.close_execution = NativeCloseExecution::AfterCalculation;
    spec.margin.emplace().maintenance_long = .5;
    // The short side declares an opening requirement only.
    spec.margin->initial_short = .01;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 100, 100, 100, 1, 60'000}, {79, 79, 79, 79, 1, 120'000}};
    host.run(bars, 2);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.cuts == 1);
    CHECK(host.physical_position().signed_units == 11 - sale);
    CHECK(!applied(host, "__kernel_liquidation__"));
}

}  // namespace

int main() {
    opening_budget_uses_the_first_leg();
    a_trail_start_takes_the_waiting_call(98, 98);
    a_trail_start_takes_the_waiting_call(98.8, 98);
    a_trail_start_takes_the_waiting_call(98.995, 99);
    distinct_closes_have_separate_turns();
    cuts_precede_the_new_position(11);
    cuts_precede_the_new_position(12);
    cuts_precede_the_new_position(21);
    distinct_open_before_flat_child();
    intermediate_close_keeps_the_fill();
    confirmed_close_calculates_once();
    for (auto policy : {NativeCloseExecution::NextEligiblePoint, NativeCloseExecution::AfterCalculation}) {
        chart_close_arrival(110, 1, policy);
        chart_close_arrival(90, -1, policy);
        chart_close_arrival(100, 0, policy);
    }
    sparse_samples_miss_the_high();
    smaller_close_carries_call();
    run_crossing_case(false, "sampled-stop", "sell-stop-gap");
    run_crossing_case(true, "sampled-limit", "buy-limit-gap");
    std::printf("R4-D L1g sampled activation: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
