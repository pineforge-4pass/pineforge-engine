// WorkingRequestCore selected authorization tests. Physical observations and
// commit receipts are literal inputs; real lot/fee/hash witnesses live in the
// companion host tests. This core owns no physical roster or hash implementation.
#include <pineforge/native_order.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <stdexcept>

using namespace pineforge::native_order;
namespace ex = pineforge::execution;

namespace {
int checks = 0;
int failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define REQUIRE(x) do { const bool ok = bool(x); CHECK(ok); \
    if (!ok) throw std::runtime_error("test prerequisite failed"); } while (0)
const RunIdentity run{"selected-core-provenance-with-a-non-small-session-key", 1};
RequestHandle handle(uint64_t incarnation) { return {run, incarnation}; }

// The rows that a call brings along.
struct Observed {
    PositionIdentity current_position;
    std::vector<OpeningObservation> openings;
};
Observed observed(std::initializer_list<uint64_t> live,
                  std::initializer_list<uint64_t> cohort = {10, 20},
                  PositionIdentity position = PositionNonflat{7, Side::Long},
                  int64_t queried_cycle = 7) {
    Observed result;
    result.current_position = position;
    for (const auto member : cohort) {
        const bool alive = std::find(live.begin(), live.end(), member) != live.end();
        result.openings.push_back({handle(member), queried_cycle, position, alive});
    }
    return result;
}
CommandContext command(const Observed& target) {
    CommandContext context;
    context.decision_time_ms = 1000;
    context.openings = target.openings;
    return context;
}
Request selected(double units = 9, std::vector<RequestHandle> cohort = {handle(20), handle(10)}) {
    Request request{Reduce{ExplicitUnits{units}}, "same-label", "fixed cohort"};
    request.owner = BindOpenings{std::move(cohort), 7};
    return request;
}
EvaluationContext point(uint64_t ordinal, bool current = false) {
    EvaluationContext context;
    context.cursor.point.ordinal = ordinal;
    context.cursor.point.effective_time_ms = 1000;
    context.cursor.point.provenance = current ? pineforge::NativePriceProvenance::CurrentExecution
                                            : pineforge::NativePriceProvenance::ObservedPrint;
    context.driver_class = current ? DriverEligibilityClass::CurrentExecution
                                   : DriverEligibilityClass::ObservedPrint;
    return context;
}

struct Fixture {
    WorkingRequestCore core{run};
    uint64_t incarnation = 100;
    uint64_t ordinal = 1;

    SubmitResult submit(const Request& request, const CommandContext& context) {
        const auto made = core.apply_submit(request, context, incarnation, ordinal);
        ordinal += made.events.count;
        if (made.result.handle) incarnation = made.result.handle->incarnation + 1;
        return made.result;
    }
    RequestHandle put(const Request& request, const Observed& target = observed({10, 20})) {
        auto result = submit(request, command(target));
        REQUIRE(result.status == SubmitStatus::Accepted);
        REQUIRE(result.handle);
        return *result.handle;
    }
    void mutation(const Preparation<Installed>& step) {
        REQUIRE(std::holds_alternative<Installed>(step));
        ordinal += std::get<Installed>(step).events.count;
    }
    // The next price. A close that names its lots is bound to them from its call on.
    EvaluationContext turn(bool current = false) { return point(ordinal++, current); }
    ExecutionProposal proposal(const EvaluationContext& context, const Observed& before,
                               double closed, std::vector<uint64_t> scope = {10, 20},
                               bool flatten = false) {
        ExecutionProposal result;
        result.cursor = context.cursor;
        result.raw_price = 110;
        result.resolved_price = 110;
        result.physical_action = flatten
            ? pineforge::native_order::ExecutionPlan{ex::Flatten{}}
            : pineforge::native_order::ExecutionPlan{pineforge::order_action::Reduce{closed}};
        result.scope = SelectedExposure{7, std::move(scope)};
        result.pre_fill = before.current_position;
        result.inspected_closed_units = closed;
        result.inspected_current_ticket = 6;
        return result;
    }
    ExecutionAppliedEvent fill(const RequestHandle& target, const ExecutionProposal& proposal,
                               const Observed& after, std::size_t rows = 1) {
        CommittedExecutionFacts facts;
        facts.result.status = ex::Status::Applied;
        facts.result.closed_units = proposal.inspected_closed_units;
        facts.result.opened_units = proposal.inspected_opened_units;
        facts.result.current_ticket = proposal.inspected_current_ticket;
        facts.result.first_trade_index = 5;
        facts.result.closed_trade_count = rows;
        facts.cycle_before = 7;
        const auto* position = std::get_if<PositionNonflat>(&after.current_position);
        facts.cycle_after = position ? position->cycle : 0;
        const auto installed = core.apply_execution(target, proposal, facts, ordinal);
        REQUIRE(std::holds_alternative<Installed>(installed));
        CHECK(std::get<Installed>(installed).events.count == 1);
        ordinal += std::get<Installed>(installed).events.count;
        REQUIRE(std::holds_alternative<ExecutionAppliedEvent>(core.history().back()));
        return std::get<ExecutionAppliedEvent>(core.history().back());
    }
};

void canonical_admission_and_invalid_attempts() {
    Fixture fixture;
    auto request = selected();
    auto context = command(observed({10, 20}, {20, 10}));
    auto accepted = fixture.submit(request, context);
    REQUIRE(accepted.handle);
    const auto* live = fixture.core.find_live(*accepted.handle);
    REQUIRE(live);
    CHECK(std::get<BindOpenings>(request.owner).openings.front() == handle(20));
    const std::vector<RequestHandle> canonical{handle(10), handle(20)};
    CHECK(std::get<BindOpenings>(live->request().owner).openings == canonical);
    CHECK(std::get<OpeningsClose>(live->authority).openings == canonical);
    CHECK(std::get<OpeningsClose>(live->authority).side == Side::Long);
    CHECK(std::get<EnrollmentFromCommand>(std::get<OpeningsClose>(live->authority).enrollment)
              .accepted.ordinal == accepted.event_ordinal);
    // Neither opening request is working. Physical provenance, not parent status,
    // is the authority supplied by these observations.
    CHECK(!fixture.core.find_live(handle(10)));
    CHECK(!fixture.core.find_live(handle(20)));

    auto reject = [&](Request attempt, CommandContext observations, RequestRejectReason reason) {
        const auto before_incarnation = fixture.incarnation;
        const auto before_history = fixture.core.history().size();
        const auto before_live = fixture.core.live().size();
        auto result = fixture.submit(attempt, observations);
        CHECK(result.status == SubmitStatus::Rejected);
        CHECK(result.reason == reason);
        CHECK(!result.handle);
        CHECK(fixture.incarnation == before_incarnation);
        CHECK(fixture.core.live().size() == before_live);
        CHECK(fixture.core.history().size() == before_history + 1);
        const auto& rejected = std::get<RejectedEvent>(fixture.core.history().back());
        if (const auto* attempted = std::get_if<BindOpenings>(&attempt.owner)) {
            const auto& retained = std::get<BindOpenings>(rejected.request.owner);
            CHECK(retained.openings == attempted->openings);
            CHECK(retained.cycle == attempted->cycle);
        }
    };
    reject(selected(9, {}), context, RequestRejectReason::InvalidOwner);
    reject(selected(9, {handle(20), handle(20)}), context, RequestRejectReason::InvalidOwner);
    reject(selected(9, {handle(20), handle(0)}), context, RequestRejectReason::InvalidOwner);
    auto foreign = handle(10); foreign.run.run_number++;
    reject(selected(9, {handle(20), foreign}), context, RequestRejectReason::InvalidOwner);
    foreign = handle(10); foreign.run.session_key += "foreign";
    reject(selected(9, {handle(20), foreign}), context, RequestRejectReason::InvalidOwner);
    auto invalid = request; std::get<BindOpenings>(invalid.owner).cycle = 0;
    reject(invalid, context, RequestRejectReason::InvalidOwner);
    std::get<BindOpenings>(invalid.owner).cycle = 8;
    reject(invalid, context, RequestRejectReason::InvalidOwner);
    reject(request, command(observed({10})), RequestRejectReason::InvalidOwner);
    reject(request, command(observed({10}, {10})), RequestRejectReason::InvalidOwner);
    auto malformed = context; malformed.openings[1] = malformed.openings[0];
    reject(request, malformed, RequestRejectReason::InvalidOwner);
    malformed = context; malformed.openings[1].queried_cycle = 8;
    reject(request, malformed, RequestRejectReason::InvalidOwner);
    malformed = context; malformed.openings[1].current_position = PositionNonflat{7, Side::Short};
    reject(request, malformed, RequestRejectReason::InvalidOwner);
    reject(request, command(observed({}, {10, 20}, PositionFlat{})), RequestRejectReason::InvalidOwner);
    invalid = request; invalid.intent = Transact{3};
    reject(invalid, context, RequestRejectReason::InvalidOwner);
    invalid.intent = Reduce{OwnerOpenedUnits{}};
    reject(invalid, context, RequestRejectReason::InvalidQuantityBasis);
    malformed = context; malformed.surface = CommandSurface::MarketOnly;
    reject(request, malformed, RequestRejectReason::InvalidOwner);

    Fixture singleton;
    auto single = singleton.put(selected(2, {handle(10)}), observed({10}, {10}));
    CHECK(std::get<OpeningsClose>(singleton.core.find_live(single)->authority).openings.size() == 1);
    Fixture short_side;
    auto short_handle = short_side.put(selected(), observed({10, 20}, {10, 20},
                                                           PositionNonflat{7, Side::Short}));
    CHECK(WorkingRequestCore::known_side(*short_side.core.find_live(short_handle)) == Side::Long);
}

void exact_scope() {
    Fixture fixture;
    const auto target = fixture.put(selected());
    const auto context = fixture.turn();
    const auto retired = observed({20});
    const auto fresh = fixture.proposal(context, retired, 1, {20});
    const auto* live = fixture.core.find_live(target);
    REQUIRE(live);
    CHECK(std::get<OpeningsClose>(live->authority).openings.size() == 2);
    const auto applied = fixture.fill(target, fresh, retired);
    CHECK(std::get<SelectedExposure>(applied.scope).incarnations == std::vector<uint64_t>{20});
    CHECK(std::get<BindOpenings>(applied.request().owner).openings.size() == 2);
    // "A close consumes its order even when the selected lots supply less than requested."
    CHECK(!fixture.core.find_live(target));
}

void partial_budgets_fragments_and_exhaustion() {
    Fixture fixture;
    // Separate cuts reduce the outstanding selection without retiring it.
    auto request = selected();
    request.trigger = Limit{110};
    request.group = Member{1, 1, GroupEffect::Reduce};
    const auto target = fixture.put(request);
    auto before = observed({10, 20});
    auto cut = selected(2);
    cut.trigger = Limit{110};
    cut.group = Member{1, 2, GroupEffect::Reduce};
    const auto take = [&](const Observed& after, std::size_t rows) {
        const auto order = fixture.put(cut);
        const auto context = fixture.turn();
        const auto event = fixture.fill(order, fixture.proposal(context, before, 2, {20, 10}), after, rows);
        fixture.mutation(fixture.core.apply_group_effect({run, event.ordinal}, target, fixture.ordinal));
        CHECK(event.terminal);
        CHECK(std::get<AllowanceUnits>(event.allowance_after).left == 0);
        CHECK(!fixture.core.find_live(order));
        return event;
    };
    auto applied = take(before, 2);
    CHECK(applied.closed_units == 2 && applied.filled_working == 2);
    CHECK(applied.current_ticket == 6 && applied.closed_trade_count == 2);
    CHECK(std::get<SelectedExposure>(applied.scope).incarnations == (std::vector<uint64_t>{10, 20}));
    CHECK(std::get<RemainingUnits>(fixture.core.find_live(target)->remaining).q == 7);

    // All fragments of 10 retire, while 20 keeps the cohort alive.
    auto only20 = observed({20});
    applied = take(only20, 1);
    CHECK(std::get<RemainingUnits>(fixture.core.find_live(target)->remaining).q == 5);

    // A continued fragment under the original 10 provenance is authorized
    // again; no permanent per-member tombstone is introduced.
    applied = take(only20, 1);
    CHECK(std::get<RemainingUnits>(fixture.core.find_live(target)->remaining).q == 3);
    auto context = fixture.turn();
    applied = fixture.fill(target, fixture.proposal(context, only20, 1, {20}), observed({}));
    CHECK(applied.terminal);
    CHECK(applied.terminal_reason == AppliedTerminalReason::TargetExhausted);
    // expectation corrected: 0 -> 2, because the last lot supplied only one
    // of the three outstanding units. Only the allowance is exhausted.
    CHECK(std::get<RemainingProjectionUnits>(applied.remaining_after).q == 2);
    CHECK(std::get<AllowanceUnits>(applied.allowance_after).left == 0);
    CHECK(!fixture.core.find_live(target));

    Fixture flatten;
    auto all = selected(); all.intent = Flatten{};
    const auto flat_target = flatten.put(all);
    context = flatten.turn();
    applied = flatten.fill(flat_target, flatten.proposal(context, before, 3, {10, 20}, true), observed({}), 3);
    CHECK(applied.terminal_reason == AppliedTerminalReason::Flattened);
    CHECK(applied.cycle_after == 7);  // Unrelated book exposure remains.
    CHECK(applied.closed_trade_count == 3);  // Several fragments, one event/ticket.
    CHECK(applied.filled_working == 3 && applied.current_ticket == 6);

    Fixture satisfied;
    auto cap = satisfied.put(selected(1));
    context = satisfied.turn();
    applied = satisfied.fill(cap, satisfied.proposal(context, before, 1), before);
    CHECK(applied.terminal_reason == AppliedTerminalReason::WorkingUnitsSatisfied);
}

void replacement_and_parent_lifetime() {
    Fixture fixture;
    auto request = selected(7); request.trigger = Stop{105};
    request.group = Member{9, 2, GroupEffect::Reduce};
    const auto target = fixture.put(request);
    const auto before = observed({10, 20});
    const auto context = fixture.turn();
    fixture.mutation(fixture.core.apply_trigger(target, ActivateStop{context.cursor, 104},
                                                fixture.ordinal));
    const auto definition = fixture.core.find_live(target)->definition;
    const auto predecessor_incarnation = fixture.incarnation;
    auto invalid = selected(5, {handle(20), handle(30)});
    const auto refused = fixture.core.apply_replace(target, invalid, command(observed({10, 20})),
                                                    fixture.incarnation, fixture.ordinal);
    CHECK(refused.result.status == ReplaceStatus::ReplaceRejected);
    fixture.ordinal += refused.events.count;
    CHECK(fixture.incarnation == predecessor_incarnation);
    CHECK(fixture.core.find_live(target)->definition == definition);
    CHECK(std::holds_alternative<StopActive>(fixture.core.find_live(target)->trigger_state));
    CHECK(std::get<RemainingUnits>(fixture.core.find_live(target)->remaining).q == 7);
    CHECK(std::get<Member>(fixture.core.find_live(target)->request().group).group == 9);
    CHECK(std::get<BindOpenings>(std::get<ReplaceRejectedEvent>(fixture.core.history().back())
                                  .attempted.owner).openings == std::get<BindOpenings>(invalid.owner).openings);

    auto successor_request = selected(5);
    auto successor_context = command(before);
    const auto replaced = fixture.core.apply_replace(target, successor_request, successor_context,
                                                     fixture.incarnation, fixture.ordinal);
    REQUIRE(replaced.result.successor);
    const auto successor = *replaced.result.successor;
    fixture.ordinal += replaced.events.count;
    fixture.incarnation = successor.incarnation + 1;
    CHECK(!fixture.core.find_live(target));
    const auto* live = fixture.core.find_live(successor);
    REQUIRE(live);
    CHECK(live->predecessor() == target);
    CHECK(live->birth().acceptance_ordinal > definition->birth.acceptance_ordinal);
    CHECK(std::holds_alternative<MarketReady>(live->trigger_state));
    CHECK(std::get<RemainingUnits>(live->remaining).q == 5);
    CHECK(std::get<OpeningsClose>(live->authority).openings ==
          (std::vector<RequestHandle>{handle(10), handle(20)}));
    CHECK(std::holds_alternative<NoGroup>(live->request().group));

    // A replacement may select the exposure of an earlier entry with the same label.
    Fixture parent;
    Request opening{Transact{2}, "same-label", ""};
    const auto parent_handle = parent.put(opening);
    const auto parent_context = parent.turn();
    auto parent_proposal = parent.proposal(parent_context, before, 0);
    parent_proposal.physical_action = Transact{2};
    parent_proposal.scope = ex::Book{};
    parent_proposal.inspected_opened_units = 2;
    parent.fill(parent_handle, parent_proposal, before, 0);
    const auto pending = parent.put(opening);
    auto bound_parent = selected(5, {parent_handle, handle(10)});
    const auto parent_observation = observed({10, parent_handle.incarnation}, {parent_handle.incarnation, 10});
    const auto replacement = parent.core.apply_replace(
        pending, bound_parent, command(parent_observation), parent.incarnation, parent.ordinal);
    REQUIRE(replacement.result.successor);
    const auto replacement_handle = *replacement.result.successor;
    CHECK(!parent.core.find_live(parent_handle));
    CHECK(!parent.core.find_live(pending));
    CHECK(std::get<OpeningsClose>(parent.core.find_live(replacement_handle)->authority).openings ==
          (std::vector<RequestHandle>{handle(10), parent_handle}));
}

void aggregate_groups() {
    for (const auto effect : {GroupEffect::Reduce, GroupEffect::Cancel}) {
        Fixture fixture;
        auto filler_request = selected(10);
        filler_request.trigger = Limit{110};
        filler_request.group = Member{1, 1, effect};
        const auto filler = fixture.put(filler_request);
        auto recipient_request = selected(8); recipient_request.group = Member{1, 2, effect};
        recipient_request.trigger = Limit{120};
        const auto recipient = fixture.put(recipient_request);
        auto flatten_request = recipient_request; flatten_request.intent = Flatten{};
        const auto flatten = fixture.put(flatten_request);
        auto wait_request = Request{Reduce{OwnerOpenedUnits{}}, "wait", ""};
        wait_request.owner = WaitForApplied{filler};
        const auto waiting = fixture.put(wait_request);
        const auto before = observed({10, 20});
        const auto context = fixture.turn();
        auto event = fixture.fill(filler, fixture.proposal(context, before, 3), observed({}), 3);
        const EventId cause{run, event.ordinal};
        CHECK(event.filled_working == 3);
        if (effect == GroupEffect::Reduce) {
            fixture.mutation(fixture.core.apply_group_effect(cause, recipient, fixture.ordinal));
            CHECK(std::get<RemainingUnits>(fixture.core.find_live(recipient)->remaining).q == 5);
            const auto& reduction = std::get<ReservationReducedEvent>(fixture.core.history().back());
            CHECK(reduction.requested_delta == 3 && reduction.actual_deduction == 3);
            // expectation corrected: ended -> untouched, because "an order for everything
            // has no units to lose and stays" (docs/pages/native-engine.md).
            CHECK(std::get<NoChange>(fixture.core.apply_group_effect(cause, flatten, fixture.ordinal))
                      .reason == NoChangeReason::NoTransition);
            CHECK(fixture.core.find_live(flatten));
        }
        CHECK(std::holds_alternative<Wait>(fixture.core.find_live(waiting)->authority));
        CHECK(event.terminal_reason == AppliedTerminalReason::TargetExhausted);
        if (effect == GroupEffect::Cancel) {
            for (const auto& member : {recipient, flatten}) {
                fixture.mutation(fixture.core.apply_group_effect(cause, member, fixture.ordinal));
            }
            CHECK(!fixture.core.find_live(recipient));
        }
        // It waits for the filler and is in no group: neither the fill nor the group ends it.
        CHECK(fixture.core.find_live(waiting));
    }

    Fixture fixture;
    auto source = selected(3); source.group = Member{2, 1, GroupEffect::Reduce};
    source.trigger = Limit{110};
    const auto filler = fixture.put(source);
    auto small = selected(2); small.group = Member{2, 2, GroupEffect::Reduce};
    small.trigger = Limit{120};
    const auto recipient = fixture.put(small);
    const auto before = observed({10, 20});
    const auto context = fixture.turn();
    const auto event = fixture.fill(filler, fixture.proposal(context, before, 3), before, 3);
    const EventId cause{run, event.ordinal};
    const auto history_before = fixture.core.history().size();
    fixture.mutation(fixture.core.apply_group_effect(cause, recipient, fixture.ordinal));
    CHECK(fixture.core.history().size() == history_before + 2);
    const auto& reduction = std::get<ReservationReducedEvent>(fixture.core.history()[history_before]);
    CHECK(reduction.requested_delta == 3 && reduction.actual_deduction == 2);
    CHECK(!fixture.core.find_live(recipient));
}

// Three units of ten close, and the order waits with the other seven. In a reduce group the
// part lowers the others.
void a_part_lowers_the_others() {
    Fixture fixture;
    auto request = selected(10);
    request.trigger = Limit{110};
    request.group = Member{1, 1, GroupEffect::Reduce};
    const auto filler = fixture.put(request);
    request.trigger = Limit{120};
    request.group = Member{1, 2, GroupEffect::Reduce};
    const auto other = fixture.put(request);
    const auto before = observed({10, 20});
    auto part = fixture.proposal(fixture.turn(), before, 3);
    part.request_left = 7; // 10 - 3
    const auto event = fixture.fill(filler, part, observed({20}));
    REQUIRE(!event.terminal && fixture.core.find_live(filler));
    const auto left = [&](const RequestHandle& target) {
        return std::get<RemainingUnits>(fixture.core.find_live(target)->remaining).q;
    };
    CHECK(left(filler) == 7); // 10 - 3
    fixture.mutation(fixture.core.apply_group_effect({run, event.ordinal}, other, fixture.ordinal));
    REQUIRE(fixture.core.find_live(other));
    CHECK(left(other) == 7); // 10 - 3
}

void current_price_domain() {
    Fixture fixture;
    const auto target = fixture.put(selected());
    const auto before = observed({10, 20});
    const auto context = fixture.turn(true);
    auto proposal = fixture.proposal(context, before, 1);
    const double infinity = std::numeric_limits<double>::infinity();
    // Fill it in an independent book so the negative price below still has
    // its original target and observations.
    Fixture overflow;
    const auto owner = overflow.put(selected());
    const auto at = overflow.turn(true);
    auto quoted = overflow.proposal(at, before, 1);
    quoted.resolved_price = infinity;
    const auto booked = overflow.fill(owner, quoted, observed({})); // moved: an overflow carries on and prints absent
    CHECK(booked.resolved_price == infinity); // moved: an overflow carries on and prints absent
    CHECK(booked.closed_units == 1 && booked.opened_units == 0);
    proposal.resolved_price = -1;
    const auto event = fixture.fill(target, proposal, observed({}));
    CHECK(event.resolved_price == -1);
    CHECK(event.provenance() == static_cast<uint8_t>(pineforge::NativePriceProvenance::CurrentExecution));
    CHECK(event.terminal_reason == AppliedTerminalReason::TargetExhausted);
}

void permutations_and_immutable_receipts() {
    std::vector<uint64_t> order{10, 20, 30};
    do {
        Fixture fixture;
        std::vector<RequestHandle> members;
        for (auto member : order) members.push_back(handle(member));
        const auto request = selected(9, members);
        auto target_observation = observed({10, 20, 30}, {30, 10, 20});
        const auto target = fixture.put(request, target_observation);
        const auto& accepted = std::get<AcceptedEvent>(fixture.core.history().front());
        const auto definition = accepted.definition;
        CHECK(std::get<BindOpenings>(definition->request.owner).openings ==
              (std::vector<RequestHandle>{handle(10), handle(20), handle(30)}));
        const auto context = fixture.turn();
        // Every authorized live member is represented even when only the first
        // physical contributor produces a quantity-limited row.
        const auto applied = fixture.fill(target, fixture.proposal(context, target_observation, 1, order),
                                          target_observation, 1);
        CHECK(std::get<SelectedExposure>(applied.scope).incarnations == (std::vector<uint64_t>{10, 20, 30}));
        CHECK(applied.closed_trade_count == 1);
        CHECK(applied.definition == definition);
        CHECK(std::get<BindOpenings>(request.owner).openings == members);
        const auto pending = fixture.put(request, target_observation);
        const auto cancellation = fixture.core.cancel(pending, fixture.ordinal);
        CHECK(cancellation.status == CancelStatus::Cancelled);
        CHECK(std::get<BindOpenings>(applied.request().owner).openings.size() == 3);
        CHECK(std::get<OpeningsClose>(std::get<CancelledEvent>(fixture.core.history().back())
                                      .prior_authority).openings.size() == 3);
    } while (std::next_permutation(order.begin(), order.end()));

    // Cohort cardinality is determined by supplied provenance, with no 64 cap.
    Fixture large;
    std::vector<RequestHandle> members;
    std::vector<uint64_t> incarnations;
    auto observation = observed({}, {});
    for (uint64_t i = 1000; i < 1129; ++i) {
        members.push_back(handle(i));
        incarnations.push_back(i);
        observation.openings.push_back({handle(i), 7, observation.current_position, true});
    }
    std::reverse(members.begin(), members.end());
    const auto target = large.put(selected(1, members), observation);
    const auto context = large.turn();
    const auto event = large.fill(target, large.proposal(context, observation, 1, incarnations), observation);
    CHECK(std::get<SelectedExposure>(event.scope).incarnations == incarnations);
    CHECK(std::get<BindOpenings>(event.request().owner).openings.size() == 129);
}
}  // namespace

int main() {
    static_assert(std::variant_size_v<Owner> == 5);
    static_assert(std::variant_size_v<Authority> == 8);
    static_assert(std::variant_size_v<ExecutionScope> == 3);
    static_assert(std::variant_size_v<ex::Action> == 3);
    static_assert(std::variant_size_v<ex::CloseScope> == 2);
    static_assert(static_cast<uint8_t>(DriverEligibilityClass::CurrentExecution) == 6);
    try {
        canonical_admission_and_invalid_attempts();
        exact_scope();
        partial_budgets_fragments_and_exhaustion();
        replacement_and_parent_lifetime();
        aggregate_groups();
        a_part_lowers_the_others();
        current_price_domain();
        permutations_and_immutable_receipts();
    } catch (const std::exception& error) {
        ++failures;
        std::printf("FAIL exception: %s\n", error.what());
    }
    std::printf("native selected core: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
