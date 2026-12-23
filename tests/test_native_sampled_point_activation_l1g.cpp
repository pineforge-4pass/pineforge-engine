// R4-D L1g generic sampled-point activation witness.
#include <pineforge/native_host.hpp>

#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifndef PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V23
#error "L1g sampled-point witnesses require the v23 native host surface"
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

// A price placed at a crossing sees only the rest of the leg. Its cover
// ends with the position even if a market order is ahead of it.
void crossing_exit_ends_at_turn() {
    struct Host final : NativeStrategyHost {
        void on_native_run_begin() override {
            CHECK(submit({no::Transact{1}, "first", "", no::Stop{102}}).handle.has_value());
        }
        void on_native_print_end(const NativeDecisionContext&) override {
            const auto point = current_execution_point();
            CHECK(point.has_value());
            if (!point) return;
            if (point->price == 102) {
                CHECK(submit({no::Transact{1}, "return", "", no::StopLimit{104, 103}}).handle.has_value());
            } else if (point->price == 103) {
                CHECK(submit({no::Transact{-3}, "turn", ""}).handle.has_value());
                no::Request exit{no::Reduce{no::ExplicitUnits{1}}, "exit", "", no::Limit{105}};
                CHECK(submit(exit).handle.has_value());
            }
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    auto spec = sampled_spec("crossing-turn");
    spec.input_tf = spec.script_tf = "2";
    IntrabarPath::lower_tf lower;
    lower.tf = "1";
    lower.bars = {{100, 106, 99, 101, 1, 120'000}, {101, 102, 100, 101, 1, 180'000}};
    spec.intrabar.value = lower;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar chart{100, 106, 99, 101, 2, 120'000};
    host.run(&chart, 1);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    const auto first = applied(host, "first");
    const auto armed = activation(host, "return");
    const auto filled = applied(host, "return");
    CHECK(first && first->resolved_price == 102);
    CHECK(armed && armed->reached_price == 104);
    CHECK(first && armed && first->cursor.point.ordinal == armed->cursor.point.ordinal
          && first->cursor.t < armed->cursor.t);
    CHECK(filled && filled->raw_price == 103 && filled->resolved_price == 103);
    const auto turn = applied(host, "turn");
    CHECK(turn && turn->closed_units == 2 && turn->opened_units == -1);
    int bound = 0;
    int expired = 0;
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* start = std::get_if<no::CloseBoundEvent>(&*row.command)) {
            CHECK(start->definition->request.label == "exit");
            CHECK(filled && start->cursor.point.ordinal == filled->cursor.point.ordinal
                  && start->cursor.t == filled->cursor.t && start->cycle == filled->cycle_after);
            ++bound;
        }
        const auto* end = std::get_if<no::CancelledEvent>(&*row.command);
        if (!end || end->definition->request.label != "exit") continue;
        CHECK(end->reason == no::CancelReason::OwnerGone);
        CHECK(turn && end->cause && end->cause->ordinal == turn->ordinal);
        ++expired;
    }
    CHECK(bound == 1 && expired == 1);
    CHECK(!applied(host, "exit"));
    CHECK(host.physical_position().signed_units == -1);
}

void stop_limit_from_crossing() {
    struct Host final : NativeStrategyHost {
        void on_native_run_begin() override {
            CHECK(submit({no::Transact{1}, "first", "", no::Stop{102}}).handle.has_value());
        }
        void on_native_print_end(const NativeDecisionContext&) override {
            if (physical_position().signed_units != 1) return;
            const auto point = current_execution_point();
            CHECK(point && point->price == 102);
            CHECK(submit({no::Transact{1}, "return", "", no::StopLimit{104, 103}}).handle.has_value());
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    auto setup = sampled_spec("crossing-birth");
    setup.intrabar = {};  // Continuous legs: 99 to 106 crosses both stops.
    CHECK(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bar{100, 106, 99, 101, 1, 60'000};
    host.run(&bar, 1);
    const auto first = applied(host, "first");
    CHECK(first && first->resolved_price == 102);
    const auto armed = activation(host, "return");
    const auto filled = applied(host, "return");
    CHECK(armed && armed->reached_price == 104);
    CHECK(filled && filled->raw_price == 103 && filled->resolved_price == 103);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
}

// Recorded on TradingView (2026-12-15): an order sent at the open trades at the first owned open.
void opening_budget_uses_the_first_leg() {
    struct Opening final : NativeStrategyHost {
        void on_native_bar_open(const Bar&, const NativeDecisionContext& context) override {
            if (context.coordinate.interval_index) return;
            no::Request order{no::Transact{1}, "opening", ""};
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

// "What the script sends at a halt without a second round, and a margin call found there, trades at the next halt, an open: the margin call before everything else, with the units counted where it was found, also if the money is enough again by then."
void intermediate_close_keeps_the_fill() {
    struct Intermediate final : NativeStrategyHost {
        int replies = 0;
        int closes = 0;
        void on_native_run_begin() override {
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

// "EachFill: once behind each fill, ... on the way, where the bar closes and
// behind the closing calculation" (native_run_spec.hpp).
// The fill at 101 is on the way there and has its own, and so has what trades
// after the closing calculation, which itself comes once.
void confirmed_close_calculates_once() {
    struct Confirmed final : NativeStrategyHost {
        int closes = 0;
        int replies = 0;
        void on_native_run_begin() override {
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
    // expectation corrected: 1 -> 2, because the fill behind the closing
    // calculation is calculated on like the one at 101.
    CHECK(host.closes == 1 && host.replies == 2);
    const auto reply = applied(host, "reply");
    CHECK(reply && reply->resolved_price == 100);
    CHECK(host.physical_position().signed_units == 2);
}

// "EachPoint: once at each point of the way, the one where the bar ends
// included" (native_run_spec.hpp). EveryModeledPoint has it.
// "The bar begins at the first sub-bar's open, also if the chart gives another
// one." (docs/pages/native-engine.md, "Sub-bars")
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
    // The smaller bar's one point, and the closing calculation at the chart's
    // close = two calls. The chart's own open, 50, is no price of the bar.
    // expectation corrected: {58, 58, 58, 58, 57} -> {58, 57}, because "a bar that
    // traded nothing at one price (volume 0) is one point, walked once"
    // (docs/pages/native-engine.md, "The intrabar path").
    CHECK(host.quotes == (std::vector<double>{58, 57}));
}

// "EachFill: once behind each fill, ... on the way, where the bar closes and
// behind the closing calculation" (native_run_spec.hpp).
// The host supplies only the smaller bar. The chart owns the last jump.
void chart_close_arrival(double close, NativeCloseExecution policy) {
    struct ClosingHost final : NativeStrategyHost {
        int calculations = 0;
        int fill_calculations = 0;
        double at_close = 0;
        Bar seen{};
        std::uint64_t calculation = 0;
        void on_native_run_begin() override {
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
    // One for the fill at 101, on the way to the last smaller close. In a run that
    // trades behind the closing calculation one more for the reply.
    // expectation corrected: 1 in every run -> 2 in those runs, because the reply's
    // fill has its own there as well; 3 -> 2 where the close reaches a stop, because
    // the stop does not trade there (see below).
    const bool after = policy == NativeCloseExecution::AfterCalculation;
    CHECK(host.fill_calculations == (after ? 2 : 1));
    CHECK(host.seen.open == chart.open && host.seen.high == chart.high
          && host.seen.low == chart.low && host.seen.close == close && host.seen.volume == chart.volume);
    const auto returning = applied(host, "return");
    CHECK(returning && returning->resolved_price == 101 && returning->ordinal < host.calculation);
    // The chart's own close "is then no price for a program's orders, whether at
    // market or at a price: what stands or is sent there has its next look at the
    // next opening, or, at market, in the round after the closing calculation in a
    // run that trades there" (native-engine.md, "Sub-bars").
    // expectation corrected: 2 at a close of 110 and 0 at 90 -> 1, because neither
    // stop has traded.
    CHECK(host.at_close == 1);
    // expectation corrected: the stop that the close reaches trades in every run, then
    // behind the calculation in the runs that trade there -> in none, because behind a
    // closing calculation only market orders trade, as in version 1.16.0. No opening
    // follows this bar.
    CHECK(!applied(host, "up"));
    CHECK(!applied(host, "down"));
    const auto reply = applied(host, "reply");
    CHECK(reply.has_value() == after);
    if (reply) {
        CHECK(reply->ordinal > host.calculation && reply->resolved_price == close);
        CHECK(reply->cursor.point.path_phase == NativePathPhase::Close);
        CHECK(reply->cursor.point.provenance == NativePriceProvenance::AfterCalculationClose);
    }
}

// The first limit trades at the last smaller close, 100. The second waits: the
// chart's own close, 98, "is then no price for a program's orders".
void distinct_closes_have_separate_turns() {
    struct OneTurn final : NativeStrategyHost {
        void on_native_run_begin() override {
            no::Request order{no::Transact{1}, "return", "", no::StopLimit{102, 100}};
            CHECK(submit(order).handle.has_value());
            order.trigger = no::StopLimit{102, 98};
            CHECK(submit(order).handle.has_value());
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {
            // expectation corrected: 2 -> 1, because "what stands or is sent
            // there has its next look at the next opening".
            CHECK(physical_position().signed_units == 1);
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
    // expectation corrected: 2 -> 1, because no opening follows this bar.
    CHECK(host.physical_position().signed_units == 1);
}

}  // namespace

int main() {
    crossing_exit_ends_at_turn();
    stop_limit_from_crossing();
    opening_budget_uses_the_first_leg();
    distinct_closes_have_separate_turns();
    distinct_open_before_flat_child();
    intermediate_close_keeps_the_fill();
    confirmed_close_calculates_once();
    for (auto policy : {NativeCloseExecution::NextEligiblePoint, NativeCloseExecution::AfterCalculation}) {
        chart_close_arrival(110, policy);
        chart_close_arrival(90, policy);
        chart_close_arrival(100, policy);
    }
    sparse_samples_miss_the_high();
    run_crossing_case(false, "sampled-stop", "sell-stop-gap");
    run_crossing_case(true, "sampled-limit", "buy-limit-gap");
    std::printf("R4-D L1g sampled activation: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
