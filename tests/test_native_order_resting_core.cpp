#include <pineforge/native_order.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <variant>

using pineforge::execution::Flatten;
using pineforge::native_order::ActivateStop;
using pineforge::native_order::AppliedTerminalReason;
using pineforge::native_order::ArmedEvent;
using pineforge::native_order::BindOpening;
using pineforge::native_order::BookClose;
using pineforge::native_order::CancelledEvent;
using pineforge::native_order::CloseBoundEvent;
using pineforge::native_order::CommandContext;
using pineforge::native_order::CommandEvent;
using pineforge::native_order::CommandSurface;
using pineforge::native_order::CommittedExecutionFacts;
using pineforge::native_order::DeferredGroupAdjustmentEvent;
using pineforge::native_order::DriverEligibilityClass;
using pineforge::native_order::EvaluationContext;
using pineforge::native_order::EventId;
using pineforge::native_order::ExecutionAppliedEvent;
using pineforge::native_order::ExecutionProposal;
using pineforge::native_order::ExplicitUnits;
using pineforge::native_order::GroupEffect;
using pineforge::native_order::HostSized;
using pineforge::native_order::HostSizedKind;
using pineforge::native_order::Independent;
using pineforge::native_order::Installed;
using pineforge::native_order::Limit;
using pineforge::native_order::Market;
using pineforge::native_order::Member;
using pineforge::native_order::NoChange;
using pineforge::native_order::NoChangeReason;
using pineforge::native_order::NoEffectEvent;
using pineforge::native_order::OpeningClose;
using pineforge::native_order::OpeningObservation;
using pineforge::native_order::OwnerOpenedUnits;
using pineforge::native_order::Preparation;
using pineforge::native_order::PositionFlat;
using pineforge::native_order::PositionNonflat;
using pineforge::native_order::RejectedEvent;
using pineforge::native_order::ReplaceRejectedEvent;
using pineforge::native_order::ReplaceStatus;
using pineforge::native_order::PreparationError;
using pineforge::native_order::QuantityBoundEvent;
using pineforge::native_order::Reduce;
using pineforge::native_order::RemainingDeferred;
using pineforge::native_order::RemainingUnbound;
using pineforge::native_order::RemainingUnits;
using pineforge::native_order::Request;
using pineforge::native_order::RequestHandle;
using pineforge::native_order::RequestRejectReason;
using pineforge::native_order::ReservationReducedEvent;
using pineforge::native_order::RunIdentity;
using pineforge::native_order::Side;
using pineforge::native_order::Stop;
using pineforge::native_order::SubmitStatus;
using pineforge::native_order::TermsResolvedEvent;
using pineforge::native_order::TermsResolvedInput;
using pineforge::native_order::Transact;
using pineforge::native_order::Wait;
using pineforge::native_order::WaitForApplied;
using pineforge::native_order::WorkingRequestCore;
using pineforge::native_order::market_request;

namespace {
int checks = 0;
int failures = 0;
#define CHECK(x)                                                        \
    do {                                                                \
        ++checks;                                                       \
        if (!(x)) {                                                     \
            ++failures;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);    \
        }                                                               \
    } while (0)

const RunIdentity kRun{"resting", 1};

EvaluationContext print_ctx(uint64_t point, int64_t time_ms = 1000) {
    EvaluationContext context;
    context.cursor.point.ordinal = point;
    context.cursor.point.effective_time_ms = time_ms;
    context.cursor.point.provenance = pineforge::NativePriceProvenance::ObservedPrint;
    context.driver_class = DriverEligibilityClass::ObservedPrint;
    return context;
}

Request market_tx(double q, std::string label = {}) {
    return Request{Transact{q}, std::move(label), {}};
}

uint64_t install(const Preparation<Installed>& step, uint64_t& ordinal) {
    CHECK(std::holds_alternative<Installed>(step));
    if (!std::holds_alternative<Installed>(step)) return 0;
    const auto count = std::get<Installed>(step).events.count;
    ordinal += count;
    return count;
}

ExecutionAppliedEvent fill_transact(WorkingRequestCore& core, const RequestHandle& handle,
                                    double filled, uint64_t& ordinal, double remaining_after,
                                    bool terminal, int64_t cycle_before, int64_t cycle_after,
                                    double opened = 0.0, double price = 100.0) {
    const auto* live = core.find_live(handle);
    CHECK(live);
    ExecutionProposal proposal;
    proposal.cursor = print_ctx(ordinal++).cursor; // a print has a number of its own
    proposal.raw_price = price;
    proposal.resolved_price = price;
    const auto* tx = std::get_if<Transact>(&live->request().intent);
    const double signed_fill = (tx && tx->signed_units < 0.0) ? -filled : filled;
    proposal.physical_action = Transact{signed_fill};
    proposal.scope = pineforge::execution::Book{};
    if (cycle_before == 0) proposal.pre_fill = PositionFlat{};
    else proposal.pre_fill = PositionNonflat{cycle_before, Side::Long};
    proposal.inspected_closed_units = opened != 0.0 ? std::abs(filled - std::abs(opened)) : 0.0;
    if (opened == 0.0 && cycle_after == 0 && cycle_before != 0) {
        proposal.inspected_closed_units = filled;
    } else if (opened != 0.0) {
        proposal.inspected_closed_units = std::max(0.0, filled - std::abs(opened));
        proposal.inspected_opened_units = opened;
    } else {
        proposal.inspected_opened_units = filled;
        proposal.inspected_closed_units = 0.0;
    }
    proposal.inspected_current_ticket = 1;
    CommittedExecutionFacts facts;
    facts.result.status = pineforge::execution::Status::Applied;
    facts.result.closed_units = proposal.inspected_closed_units;
    facts.result.opened_units = proposal.inspected_opened_units;
    facts.result.current_ticket = 1;
    facts.cycle_before = cycle_before;
    facts.cycle_after = cycle_after;
    const auto installed = core.apply_execution(handle, proposal, facts, ordinal);
    CHECK(std::holds_alternative<Installed>(installed));
    ordinal += std::get<Installed>(installed).events.count;
    CHECK(std::holds_alternative<ExecutionAppliedEvent>(core.history().back()));
    const auto& applied = std::get<ExecutionAppliedEvent>(core.history().back());
    CHECK(applied.terminal == terminal);
    const auto* remaining_units =
            std::get_if<pineforge::native_order::RemainingProjectionUnits>(&applied.remaining_after);
    CHECK(remaining_units);
    CHECK(remaining_units->q == remaining_after);
    if (!terminal) {
        const auto* live_now = core.find_live(handle);
        CHECK(live_now);
        CHECK(std::get<RemainingUnits>(live_now->remaining).q == remaining_after);
    } else {
        CHECK(!core.find_live(handle));
    }
    return applied;
}

// The parent's fill arms its child, which closes as many units as it opened.
void arm_child(WorkingRequestCore& core, const ExecutionAppliedEvent& fill,
               const RequestHandle& child, uint64_t& ordinal) {
    const auto armed = core.arm_child(fill, child, std::abs(fill.opened_units), std::nullopt, ordinal);
    CHECK(std::holds_alternative<Installed>(armed));
    if (const auto* done = std::get_if<Installed>(&armed)) ordinal += done->events.count;
}

void validation_matrix() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1;
    uint64_t ord = 1;
    CHECK(core.submit(market_request(pineforge::order_action::Transact{2.0}, "phys"), 1, inc, ord)
                  .status
          == SubmitStatus::Accepted);

    Request bad_basis{Reduce{OwnerOpenedUnits{}}, "oo", "", Market{},
                      pineforge::native_order::ImmediateRemaining{}, Independent{}};
    const auto rejected = core.submit(bad_basis, 1, inc, ord);
    CHECK(rejected.status == SubmitStatus::Rejected);
    CHECK(rejected.reason == RequestRejectReason::InvalidQuantityBasis);

    Request wait_oo{Reduce{OwnerOpenedUnits{}}, "waiting-close", ""};
    wait_oo.owner = WaitForApplied{core.live().front().handle()};
    const auto child = core.submit(wait_oo, 1, inc, ord);
    CHECK(child.status == SubmitStatus::Accepted);
    CHECK(std::holds_alternative<RemainingUnbound>(core.find_live(*child.handle)->remaining));
    CHECK(std::holds_alternative<Wait>(core.find_live(*child.handle)->authority));

    Request wait_tx_oo{Transact{1.0}, "bad", ""};
    wait_tx_oo.owner = WaitForApplied{*child.handle};
    CHECK(core.submit(wait_tx_oo, 1, inc, ord).reason == RequestRejectReason::InvalidOwner);

    Request zero_trig{Transact{1.0}, "bt0", ""};
    zero_trig.trigger = Stop{0.0};
    CHECK(core.submit(zero_trig, 1, inc, ord).status == SubmitStatus::Accepted);

    // Below zero a stop is a price like any other. At no finite number it is none.
    Request bad_trig{Transact{1.0}, "bt", ""};
    bad_trig.trigger = Stop{std::numeric_limits<double>::infinity()};
    CHECK(core.submit(bad_trig, 1, inc, ord).reason == RequestRejectReason::InvalidTrigger);

    Request bad_group{Transact{1.0}, "bg", ""};
    bad_group.group = Member{0, 1, GroupEffect::Cancel};
    CHECK(core.submit(bad_group, 1, inc, ord).reason == RequestRejectReason::InvalidGroup);

    Request bind_tx{Transact{1.0}, "bx", ""};
    bind_tx.owner = BindOpening{core.live().front().handle(), 7};
    CHECK(core.submit(bind_tx, 1, inc, ord).reason == RequestRejectReason::InvalidOwner);
}

void bind_opening_and_replace_predecessor_wait() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1;
    uint64_t ord = 1;
    const auto parent = core.submit(market_tx(1.0, "p"), 1, inc, ord);
    OpeningObservation opening;
    opening.queried_opening = *parent.handle;
    opening.queried_cycle = 7;
    opening.current_position = PositionNonflat{7, Side::Long};
    opening.has_live_matching_lot = true;
    Request child{Reduce{ExplicitUnits{1.0}}, "c", ""};
    child.owner = BindOpening{*parent.handle, 7};
    const auto made = core.apply_submit(child, CommandContext{10, std::nullopt, opening}, inc, ord);
    CHECK(made.result.status == SubmitStatus::Accepted);
    ++ord;
    ++inc;
    CHECK(std::holds_alternative<OpeningClose>(core.live().back().authority));

    Request wait_on_self{Transact{-1.0}, "ws", ""};
    wait_on_self.owner = WaitForApplied{*parent.handle};
    const auto replaced = core.replace(*parent.handle, wait_on_self, 20, inc, ord);
    CHECK(replaced.status == pineforge::native_order::ReplaceStatus::ReplaceRejected);
    CHECK(replaced.reason == RequestRejectReason::InvalidOwner);
    CHECK(core.find_live(*parent.handle));
}

void flat_close_noeffect_and_bind() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1;
    uint64_t ord = 1;
    const auto close = core.submit(Request{Reduce{ExplicitUnits{1.0}}, "c", ""}, 1, inc, ord);
    // The order machine finds that nothing is held, and the journal writes down the end.
    install(core.apply_no_effect(*close.handle, print_ctx(2), ord), ord);
    CHECK(core.live().empty());
    CHECK(std::holds_alternative<NoEffectEvent>(core.history().back()));

    const auto close2 = core.submit(Request{Reduce{ExplicitUnits{2.0}}, "c2", ""}, 1, inc, ord);
    install(core.apply_book_binding(*close2.handle, print_ctx(ord + 1),
                                    PositionNonflat{7, Side::Long}, ord), ord);
    CHECK(std::holds_alternative<CloseBoundEvent>(core.history().back()));
    CHECK(std::holds_alternative<BookClose>(core.find_live(*close2.handle)->authority));
}

void partial_retain_and_target_exhaust() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1;
    uint64_t ord = 1;
    Request reduce{Reduce{ExplicitUnits{5.0}}, "red", ""};
    const auto closer = core.submit(reduce, 1, inc, ord);
    const auto at = print_ctx(ord++);
    install(core.apply_book_binding(*closer.handle, at, PositionNonflat{7, Side::Long}, ord), ord);
    ExecutionProposal proposal;
    proposal.cursor = at.cursor;
    proposal.raw_price = 100;
    proposal.resolved_price = 100;
    proposal.physical_action = pineforge::order_action::Reduce{5.0};
    proposal.scope = pineforge::execution::Book{};
    proposal.pre_fill = PositionNonflat{7, Side::Long};
    proposal.inspected_closed_units = 1.0;
    proposal.inspected_opened_units = 0.0;
    proposal.inspected_current_ticket = 2;
    CommittedExecutionFacts facts;
    facts.result.status = pineforge::execution::Status::Applied;
    facts.result.closed_units = 1.0;
    facts.result.current_ticket = 2;
    facts.cycle_before = 7;
    facts.cycle_after = 0;
    CHECK(std::holds_alternative<Installed>(
            core.apply_execution(*closer.handle, proposal, facts, ord)));
    CHECK(!core.find_live(*closer.handle));
    const auto& applied = std::get<ExecutionAppliedEvent>(core.history().back());
    CHECK(applied.terminal);
    CHECK(applied.terminal_reason == AppliedTerminalReason::TargetExhausted);
}

// A waiting child has no price in the group until it arms (rules :179-180).
// A standing buy whose host supplies the size at match can accrue deductions.
Request deferred_buy(Member group) {
    Request request{HostSized{HostSizedKind::Open, Side::Long}, "deferred", ""};
    request.trigger = Limit{50.0};
    request.group = group;
    return request;
}

void resolve_buy(WorkingRequestCore& core, const RequestHandle& handle,
                 double units, uint64_t& ord) {
    const auto at = print_ctx(ord++);
    TermsResolvedInput input;
    input.raw_price = input.default_resolved_price = input.terms.resolved_price = 50.0;
    input.terms.units = units;
    install(core.apply_terms(handle, at, input, ord), ord);
}

void group_reduce_defer_and_quantity_bound() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1;
    uint64_t ord = 1;
    Request filler{Transact{2.0}, "f", ""};
    filler.trigger = Limit{100.0};
    filler.group = Member{7, 1, GroupEffect::Reduce};
    const auto parent = core.submit(filler, 1, inc, ord);
    Request child{Reduce{OwnerOpenedUnits{}}, "ch", ""};
    child.owner = WaitForApplied{*parent.handle};
    child.trigger = Limit{110.0};
    child.group = Member{7, 2, GroupEffect::Reduce};
    const auto waiting = core.submit(child, 1, inc, ord);
    const auto peer = core.submit(deferred_buy({7, 3, GroupEffect::Reduce}), 1, inc, ord);
    CHECK(std::holds_alternative<RemainingUnbound>(core.find_live(*waiting.handle)->remaining));

    const auto applied = fill_transact(core, *parent.handle, 2.0, ord, 0.0, true, 0, 8, 2.0);
    CHECK(applied.terminal);
    const EventId cause{kRun, applied.ordinal};
    install(core.apply_group_effect(cause, *peer.handle, ord), ord);
    CHECK(std::holds_alternative<DeferredGroupAdjustmentEvent>(core.history().back()));
    if (!std::holds_alternative<DeferredGroupAdjustmentEvent>(core.history().back())) return;
    CHECK(core.find_live(*waiting.handle));
    if (!core.find_live(*waiting.handle)) return;
    CHECK(std::holds_alternative<RemainingUnbound>(core.find_live(*waiting.handle)->remaining));
    CHECK(std::holds_alternative<RemainingDeferred>(core.find_live(*peer.handle)->remaining));

    arm_child(core, applied, *waiting.handle, ord);
    CHECK(std::holds_alternative<QuantityBoundEvent>(core.history()[core.history().size() - 2]));
    const auto& bound = std::get<QuantityBoundEvent>(core.history()[core.history().size() - 2]);
    CHECK(bound.source_units == 2.0);
    // rules :180. expectation corrected: 2 -> 0 on the child, because
    // only the priced peer was standing when the parent filled.
    CHECK(bound.effective_deduction == 0.0);
    CHECK(std::holds_alternative<ArmedEvent>(core.history().back()));
    CHECK(std::get<RemainingUnits>(core.find_live(*waiting.handle)->remaining).q == 2.0);

    resolve_buy(core, *peer.handle, bound.source_units, ord);
    const auto* terms = std::get_if<TermsResolvedEvent>(&core.history()[core.history().size() - 2]);
    CHECK(terms && terms->effective_deduction == 2.0);
    CHECK(std::holds_alternative<CancelledEvent>(core.history().back()));
    CHECK(!core.find_live(*peer.handle));
}

EventId fill_group_source(WorkingRequestCore& core, RequestHandle handle, double opened,
                          uint64_t& inc, uint64_t& ord) {
    (void)inc;
    ExecutionProposal proposal;
    proposal.cursor = print_ctx(ord++).cursor;
    proposal.raw_price = 100;
    proposal.resolved_price = 100;
    proposal.physical_action = Transact{opened};
    proposal.scope = pineforge::execution::Book{};
    proposal.inspected_closed_units = 0.0;
    proposal.inspected_opened_units = opened;
    proposal.inspected_current_ticket = 1;
    CommittedExecutionFacts facts;
    facts.result.status = pineforge::execution::Status::Applied;
    facts.result.opened_units = opened;
    facts.result.current_ticket = 1;
    facts.cycle_after = 1;
    const auto installed = core.apply_execution(handle, proposal, facts, ord);
    CHECK(std::holds_alternative<Installed>(installed));
    ord += std::get<Installed>(installed).events.count;
    return EventId{kRun, std::get<ExecutionAppliedEvent>(core.history().back()).ordinal};
}

// "A fill in a reduce group takes its units off every other order of the group,
// whatever its side" (docs/pages/native-engine.md).
void reduce_group_lowers_both_sides() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1, ord = 1;
    const auto member = [&](double units, int64_t cohort) {
        auto order = market_tx(units);
        order.trigger = Limit{100.0};
        order.group = Member{12, cohort, GroupEffect::Reduce};
        return core.submit(order, 1, inc, ord).handle.value();
    };
    const auto buy = member(13, 1);
    const auto sell = member(-17, 2);
    const auto source = member(4, 3);
    const auto cause = fill_group_source(core, source, 4, inc, ord);
    for (const auto& target : {buy, sell}) {
        const auto outcome = ord;
        install(core.apply_group_effect(cause, target, ord), ord);
        CHECK(ord == outcome + 1);
        const auto receipt = core.group_effect_receipt(target == buy ? 0 : 1);
        CHECK(receipt.cause == cause && receipt.recipient == target);
        CHECK(receipt.effect == GroupEffect::Reduce && receipt.outcome_ordinal == outcome);
        // expectation corrected: the sale ended whole -> 17 - 4 = 13 units left,
        // because the cut does not ask for a side, as in version 1.16.0.
        const auto* reduced = std::get_if<ReservationReducedEvent>(&core.history().back());
        CHECK(reduced && reduced->recipient == target && reduced->cause == cause
              && reduced->actual_deduction == 4);
        const auto* live = core.find_live(target);
        CHECK(live && std::get<RemainingUnits>(live->remaining).q == (target == buy ? 9 : 13));
    }
}

// "Only a fill ends the other orders of a cancel group. A refusal, a cancel and
// a replacement concern the one order" (docs/pages/native-engine.md).
void only_a_fill_ends_a_cancel_group() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1, ord = 1;
    const auto member = [&](int64_t cohort) {
        auto order = market_tx(1);
        order.trigger = Limit{100.0};
        order.group = Member{12, cohort, GroupEffect::Cancel};
        return core.submit(order, 1, inc, ord).handle.value();
    };
    const auto refused = member(1);
    const auto peer = member(2);
    const auto at = print_ctx(ord++);
    install(core.apply_match_rejected(
            refused, at, pineforge::native_order::MatchRejectReason::InitialMargin,
            std::nullopt, ord), ord);
    const EventId cause{kRun, core.last_ordinal()};
    const auto step = core.apply_group_effect(cause, peer, ord);
    const auto* error = std::get_if<PreparationError>(&step);
    CHECK(error && error->code == pineforge::native_order::CoreFailure::InvalidCause);
    CHECK(core.find_live(peer));
}

// A group deduction's arithmetic. DBL_MAX pending plus DBL_MAX overflows
// binary64 and is still refused with UnrepresentableReservation: no sub-ulp
// deduction, which R5 lane K-ULP5's ruling does not absorb. The two sub-ulp
// deductions -- 1 into a 2^60 pending total, 1 off 2^60 remaining units --
// were refused the same way before K-ULP5; now each is absorbed: one event that
// deducts 0, the recipient as it was, and a receipt.
void checked_reservation_arithmetic() {
    const double maxv = std::numeric_limits<double>::max();
    const double p60 = 0x1p60;
    {
        WorkingRequestCore core(kRun);
        uint64_t inc = 1;
        uint64_t ord = 1;
        Request filler{Transact{maxv}, "f", ""};
        filler.trigger = Limit{100.0};
        filler.group = Member{3, 1, GroupEffect::Reduce};
        const auto parent = core.submit(filler, 1, inc, ord);
        auto child = deferred_buy({3, 2, GroupEffect::Reduce});
        const auto waiting = core.submit(child, 1, inc, ord);
        const EventId cause = fill_group_source(core, *parent.handle, maxv, inc, ord);
        install(core.apply_group_effect(cause, *waiting.handle, ord), ord);
        CHECK(std::holds_alternative<RemainingDeferred>(core.find_live(*waiting.handle)->remaining));
        const auto* pending =
                std::get_if<pineforge::native_order::PendingDeferred>(&core.find_live(*waiting.handle)->pending);
        CHECK(pending);
        CHECK(pending->total == maxv);
        const std::size_t hist = core.history().size();
        Request filler2{Transact{maxv}, "f2", ""};
        filler2.trigger = Limit{100.0};
        filler2.group = Member{3, 1, GroupEffect::Reduce};
        const auto parent2 = core.submit(filler2, 1, inc, ord);
        const EventId cause2 = fill_group_source(core, *parent2.handle, maxv, inc, ord);
        const auto second = core.apply_group_effect(cause2, *waiting.handle, ord);
        CHECK(std::holds_alternative<PreparationError>(second));
        CHECK(std::get<PreparationError>(second).code
              == pineforge::native_order::CoreFailure::UnrepresentableReservation);
        CHECK(core.history().size() == hist + 2);
        CHECK(std::get<pineforge::native_order::PendingDeferred>(
                      core.find_live(*waiting.handle)->pending)
                      .total
              == maxv);
    }
    {
        WorkingRequestCore core(kRun);
        uint64_t inc = 1;
        uint64_t ord = 1;
        Request filler{Transact{p60}, "f", ""};
        filler.trigger = Limit{100.0};
        filler.group = Member{4, 1, GroupEffect::Reduce};
        const auto parent = core.submit(filler, 1, inc, ord);
        auto child = deferred_buy({4, 2, GroupEffect::Reduce});
        const auto waiting = core.submit(child, 1, inc, ord);
        const EventId cause = fill_group_source(core, *parent.handle, p60, inc, ord);
        install(core.apply_group_effect(cause, *waiting.handle, ord), ord);
        const auto chain = std::get<pineforge::native_order::PendingDeferred>(
                core.find_live(*waiting.handle)->pending);
        Request filler2{Transact{1.0}, "f2", ""};
        filler2.trigger = Limit{100.0};
        filler2.group = Member{4, 1, GroupEffect::Reduce};
        const auto parent2 = core.submit(filler2, 1, inc, ord);
        const EventId cause2 = fill_group_source(core, *parent2.handle, 1.0, inc, ord);
        const std::size_t hist = core.history().size();
        CHECK(install(core.apply_group_effect(cause2, *waiting.handle, ord), ord) == 1);
        // fl(2^60 + 1) is 2^60: the fill joins no chain and defers nothing.
        CHECK(core.history().size() == hist + 1);
        const auto& absorbed = std::get<DeferredGroupAdjustmentEvent>(core.history().back());
        CHECK(absorbed.cause == cause2 && absorbed.recipient == *waiting.handle);
        CHECK(absorbed.deferred_delta == 0.0);
        const auto* before =
                std::get_if<pineforge::native_order::PendingDeferred>(&absorbed.pending_before);
        CHECK(before && before->total == p60 && before->count == 1
              && before->tail_receipt == chain.tail_receipt);
        CHECK(absorbed.pending_after.total == p60 && absorbed.pending_after.count == 1
              && absorbed.pending_after.tail_receipt == chain.tail_receipt);
        CHECK(!absorbed.previous_pending_receipt);
        const auto after = std::get<pineforge::native_order::PendingDeferred>(
                core.find_live(*waiting.handle)->pending);
        CHECK(after.total == p60 && after.count == 1 && after.tail_receipt == chain.tail_receipt);
        CHECK(core.group_effect_receipt_count() == 2);
    }
    {
        WorkingRequestCore core(kRun);
        uint64_t inc = 1;
        uint64_t ord = 1;
        Request recipient{Reduce{ExplicitUnits{p60}}, "r", ""};
        recipient.trigger = Limit{50.0};
        recipient.group = Member{5, 2, GroupEffect::Reduce};
        const auto dest = core.submit(recipient, 1, inc, ord);
        // Bind the close to a short position. It buys, as the fill below does.
        install(core.apply_book_binding(*dest.handle, print_ctx(ord + 1),
                                        PositionNonflat{1, Side::Short}, ord), ord);
        CHECK(std::get<RemainingUnits>(core.find_live(*dest.handle)->remaining).q == p60);
        Request filler{Transact{1.0}, "f", ""};
        filler.trigger = Limit{100.0};
        filler.group = Member{5, 1, GroupEffect::Reduce};
        const auto parent = core.submit(filler, 1, inc, ord);
        const EventId cause = fill_group_source(core, *parent.handle, 1.0, inc, ord);
        const std::size_t hist = core.history().size();
        CHECK(install(core.apply_group_effect(cause, *dest.handle, ord), ord) == 1);
        // fl(2^60 - 1) is 2^60: requested 1, deducted 0, the units stand.
        CHECK(core.history().size() == hist + 1);
        const auto& reduced = std::get<ReservationReducedEvent>(core.history().back());
        CHECK(reduced.cause == cause && reduced.recipient == *dest.handle);
        CHECK(reduced.requested_delta == 1.0 && reduced.actual_deduction == 0.0);
        CHECK(reduced.before.q == p60);
        CHECK(std::get<pineforge::native_order::RemainingProjectionUnits>(reduced.after).q == p60);
        CHECK(std::get<RemainingUnits>(core.find_live(*dest.handle)->remaining).q == p60);
        CHECK(core.group_effect_receipt_count() == 1);
    }
}

void stop_activation_and_receipt_dedup() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1;
    uint64_t ord = 1;
    Request req{Transact{1.0}, "s", ""};
    req.trigger = Stop{101.0};
    const auto accepted = core.submit(req, 1, inc, ord);
    ActivateStop hit;
    hit.cursor = print_ctx(ord).cursor;
    hit.reached_price = 101;
    install(core.apply_trigger(*accepted.handle, hit, ord), ord);
    CHECK(std::holds_alternative<pineforge::native_order::StopActive>(
            core.find_live(*accepted.handle)->trigger_state));
    const auto again = core.apply_trigger(*accepted.handle, hit, ord);
    CHECK(std::holds_alternative<NoChange>(again));
}

void market_only_committed_rejection() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1;
    uint64_t ord = 1;
    const auto live = core.submit(market_tx(1.0, "keep"), 1, inc, ord);
    Request extra{Transact{1.0}, "x", ""};
    extra.trigger = Limit{100.0};
    extra.owner = WaitForApplied{*live.handle};
    CommandContext market;
    market.surface = CommandSurface::MarketOnly;
    const auto refused = core.apply_submit(extra, market, inc, ord);
    CHECK(refused.result.status == SubmitStatus::Rejected);
    CHECK(refused.result.reason == RequestRejectReason::InvalidTrigger);
    CHECK(refused.result.event_ordinal != 0);
    ++ord;
    const auto* rejected = std::get_if<RejectedEvent>(&core.history().back());
    CHECK(rejected);
    CHECK(rejected->reason == RequestRejectReason::InvalidTrigger);
    CHECK(rejected->surface == CommandSurface::MarketOnly);
    CHECK(rejected->ordinal != 0);
    CHECK(std::holds_alternative<Limit>(rejected->request.trigger));
    CHECK(std::holds_alternative<WaitForApplied>(rejected->request.owner));

    Request group_extra{Transact{1.0}, "g", ""};
    group_extra.group = Member{3, 1, GroupEffect::Cancel};
    const auto refused_group = core.apply_submit(group_extra, market, inc, ord);
    CHECK(refused_group.result.reason == RequestRejectReason::InvalidGroup);
    ++ord;

    Request own_extra{Transact{1.0}, "o", ""};
    own_extra.owner = WaitForApplied{*live.handle};
    const auto refused_owner = core.apply_submit(own_extra, market, inc, ord);
    CHECK(refused_owner.result.reason == RequestRejectReason::InvalidOwner);
    ++ord;

    Request ghost{Transact{1.0}, "ghost", ""};
    ghost.trigger = Stop{50.0};
    RequestHandle absent{kRun, 99};
    CHECK(core.apply_replace(absent, ghost, market, inc, ord).result.status
          == ReplaceStatus::NotWorking);
    ++ord;
    CHECK(std::holds_alternative<pineforge::native_order::NotWorkingEvent>(core.history().back()));

    const auto live_replace = core.apply_replace(*live.handle, ghost, market, inc, ord);
    CHECK(live_replace.result.status == ReplaceStatus::ReplaceRejected);
    CHECK(live_replace.result.reason == RequestRejectReason::InvalidTrigger);
    ++ord;
    const auto* rr = std::get_if<ReplaceRejectedEvent>(&core.history().back());
    CHECK(rr);
    CHECK(rr->surface == CommandSurface::MarketOnly);
    CHECK(rr->reason == RequestRejectReason::InvalidTrigger);
    CHECK(core.find_live(*live.handle));
}

void long_key_is_kept() {
    const RunIdentity long_run{std::string(80, 'K'), 1};
    WorkingRequestCore core(long_run);
    uint64_t inc = 1;
    uint64_t ord = 1;
    const auto made = core.apply_submit(
            Request{Transact{1.0}, "long", ""}, CommandContext{}, inc, ord);
    CHECK(made.result.handle->run.session_key.size() == 80);
    ++inc;
    ++ord;

    const auto conv = core.submit(Request{Transact{2.0}, "conv", ""}, 1, inc, ord);
    CHECK(conv.status == SubmitStatus::Accepted);
    CHECK(conv.handle->run.session_key.size() == 80);
}

void review_failure_before_witnesses() {
    {
        WorkingRequestCore core(kRun);
        uint64_t inc = 1;
        uint64_t ord = 1;
        const auto parent = core.submit(market_tx(2.0, "p"), 1, inc, ord);
        Request child{Reduce{OwnerOpenedUnits{}}, "c", ""};
        child.owner = WaitForApplied{*parent.handle};
        const auto accepted = core.submit(child, 1, inc, ord);
        CHECK(accepted.status == SubmitStatus::Accepted);
        CHECK(std::holds_alternative<RemainingUnbound>(core.find_live(*accepted.handle)->remaining));
    }
    {
        WorkingRequestCore core(kRun);
        uint64_t inc = 1;
        uint64_t ord = 1;
        Request r{Transact{1.0}, "bad-group", ""};
        r.group = Member{1, 0, static_cast<GroupEffect>(9)};
        const auto rejected = core.submit(r, 1, inc, ord);
        CHECK(rejected.status == SubmitStatus::Rejected);
        CHECK(rejected.reason == RequestRejectReason::InvalidGroup);
        CHECK(rejected.event_ordinal != 0);
    }
    {
        WorkingRequestCore core(kRun);
        uint64_t inc = 1;
        uint64_t ord = 1;
        RequestHandle owner{kRun, 44};
        Request r{Reduce{ExplicitUnits{1}}, "bind", ""};
        r.owner = BindOpening{owner, 7};
        CommandContext ctx;
        ctx.opening = OpeningObservation{owner, 7, PositionNonflat{8, Side::Long}, true};
        const auto refused = core.apply_submit(r, ctx, inc, ord);
        CHECK(refused.result.status == SubmitStatus::Rejected);
        CHECK(refused.result.reason == RequestRejectReason::InvalidOwner);
        CHECK(core.live().empty());
    }
}
void chronological_pending_receipts() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1, ord = 1;
    Request parent_request{Transact{1.0}, "late-opening", ""};
    parent_request.trigger = Limit{50.0};
    const auto parent = core.submit(parent_request, 0, inc, ord);
    Request child_request{Reduce{OwnerOpenedUnits{}}, "decimal-pending", ""};
    child_request.owner = WaitForApplied{*parent.handle};
    child_request.trigger = Limit{110.0};
    child_request.group = Member{7, 2, GroupEffect::Reduce};
    const auto child = core.submit(child_request, 0, inc, ord);
    const auto peer = core.submit(deferred_buy({7, 3, GroupEffect::Reduce}), 0, inc, ord);
    std::vector<EventId> expected_receipts;
    for (double quantity : {0.1, 0.2, 0.3}) {
        Request source_request{Transact{quantity}, "adjustment", ""};
        source_request.trigger = Limit{100.0};
        source_request.group = Member{7, 1, GroupEffect::Reduce};
        const auto source = core.submit(source_request, 0, inc, ord);
        const auto applied = fill_transact(core, *source.handle, quantity, ord, 0.0,
                                           true, 7, 7, quantity);
        const EventId cause{kRun, applied.ordinal};
        install(core.apply_group_effect(cause, *peer.handle, ord), ord);
        const auto& receipt = std::get<DeferredGroupAdjustmentEvent>(core.history().back());
        CHECK(receipt.cause == cause);
        CHECK(receipt.deferred_delta == quantity);
        expected_receipts.push_back(EventId{kRun, receipt.ordinal});
    }
    const auto& pending = std::get<pineforge::native_order::PendingDeferred>(
            core.find_live(*peer.handle)->pending);
    // expectation corrected: 0.6000000000000001 -> 0.6, because cuts add up in
    // whole units of 0.00000001, as the book counts (docs/pages/native-engine.md):
    // 10,000,000 + 20,000,000 + 30,000,000 = 60,000,000.
    CHECK(pending.total == 60'000'000 * 1e-8);
    CHECK(pending.count == 3);
    const auto applied = fill_transact(core, *parent.handle, 1.0, ord, 0.0, true, 7, 7, 1.0, 50.0);
    arm_child(core, applied, *child.handle, ord);
    const auto& bound = std::get<QuantityBoundEvent>(core.history()[core.history().size() - 2]);
    CHECK(bound.source_units == 1.0);
    CHECK(bound.prior_adjustment_ids.empty());
    CHECK(std::get<RemainingUnits>(core.find_live(*child.handle)->remaining).q == 1.0);
    // The standing peer resolves the chain, independently of owner enrollment.
    resolve_buy(core, *peer.handle, bound.source_units, ord);
    const auto* terms = std::get_if<TermsResolvedEvent>(&core.history().back());
    CHECK(terms && terms->prior_adjustment_ids == expected_receipts);
    CHECK(terms && terms->pending_total == 60'000'000 * 1e-8);
    CHECK(terms && terms->effective_deduction == 60'000'000 * 1e-8);
    const auto* live = core.find_live(*peer.handle);
    const auto* units = live ? std::get_if<RemainingUnits>(&live->remaining) : nullptr;
    // expectation corrected: 0.3999999999999999 -> 0.4, for the same reason:
    // 100,000,000 - 60,000,000 = 40,000,000.
    CHECK(units && units->q == 40'000'000 * 1e-8);
}

void reduce_leaves_everything_alone() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1, ord = 1;
    Request source_request{Transact{1.0}, "reduce-source", ""};
    source_request.trigger = Limit{100.0};
    source_request.group = Member{7, 1, GroupEffect::Reduce};
    const auto source = core.submit(source_request, 0, inc, ord);
    Request target_request{Flatten{}, "all-scope", ""};
    target_request.trigger = Limit{110.0};
    target_request.group = Member{7, 2, GroupEffect::Reduce};
    const auto target = core.submit(target_request, 0, inc, ord);
    const auto applied = fill_transact(core, *source.handle, 1.0, ord, 0.0, true, 7, 7, 1.0);
    const EventId cause{kRun, applied.ordinal};
    // expectation corrected: cancelled by the group -> untouched, because "an
    // order for everything has no units to lose and stays"
    // (docs/pages/native-engine.md). The fill records nothing about it.
    const std::size_t history_size = core.history().size();
    const uint64_t next = ord;
    const auto step = core.apply_group_effect(cause, *target.handle, ord);
    const auto* none = std::get_if<NoChange>(&step);
    CHECK(none && none->reason == NoChangeReason::NoTransition);
    CHECK(core.find_live(*target.handle));
    CHECK(core.history().size() == history_size && ord == next);
    CHECK(core.group_effect_receipt_count() == 0);
}

void trigger_takes_the_told_point() {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1, ord = 1;
    Request request{Transact{1.0}, "stop", ""};
    request.trigger = Stop{100.0};
    const auto accepted = core.submit(request, 1000, inc, ord);
    const auto context = print_ctx(ord++);
    // The order machine has asked for the time. The journal writes what it is told.
    ActivateStop hit{context.cursor, 101.0};
    hit.cursor.point.effective_time_ms = 999;
    install(core.apply_trigger(*accepted.handle, hit, ord), ord);
    CHECK(std::holds_alternative<pineforge::native_order::StopActive>(
        core.find_live(*accepted.handle)->trigger_state));
}

void trigger_at_a_close_and_told_arm() {
    using pineforge::NativeCompletionKind;
    using pineforge::NativePriceProvenance;
    using pineforge::NativePathPhase;
    // A stop at 100 that stands at its close; each accepted hit meets one of its own.
    struct StandingStop {
        WorkingRequestCore core{kRun};
        uint64_t inc = 1, ord = 1;
        pineforge::native_order::SubmitResult accepted;
        ActivateStop hit;

        explicit StandingStop(NativeCompletionKind completion) {
            Request request{Transact{1.0}, "tick-aftercalc", ""};
            request.trigger = Stop{100.0};
            accepted = core.submit(request, 0, inc, ord);
            hit = ActivateStop{print_ctx(ord++).cursor, 101.0};
            hit.cursor.point.provenance = NativePriceProvenance::AfterCalculationClose;
            hit.cursor.point.path_phase = NativePathPhase::Close;
            hit.cursor.point.completion = completion;
        }

        Preparation<Installed> meet(const ActivateStop& at) {
            return core.apply_trigger(*accepted.handle, at, ord);
        }
    };
    for (auto completion : {NativeCompletionKind::Confirmed, NativeCompletionKind::PartialFinalized}) {
        StandingStop at_close(completion);
        // docs/order-machine.md: "Fill the orders reached here" and "With
        // `process_orders_on_close`, run a second round at the close."
        // expectation corrected: NoChange (NotEligible) -> Installed,
        // because the round at a confirmed close fills a reached stop too.
        install(at_close.meet(at_close.hit), at_close.ord);
        CHECK(std::holds_alternative<pineforge::native_order::StopActive>(
                at_close.core.find_live(*at_close.accepted.handle)->trigger_state));

        StandingStop at_open(completion);
        auto carried_hit = at_open.hit;
        carried_hit.cursor.point.provenance = NativePriceProvenance::CarriedOpen;
        // Source: the header of the order machine, at carried_open: "Stops and
        // trails wait for a real price." expectation corrected: NoChange ->
        // Installed, because that is the machine's rule and it brings no such
        // hit. The journal writes what it is told.
        CHECK(std::holds_alternative<Installed>(at_open.meet(carried_hit)));

        StandingStop below(completion);
        auto below_stop = below.hit;
        below_stop.reached_price = 99.0;
        // expectation corrected: PreparationError -> Installed, because "Whether a level is
        // reached is asked once, by the order machine" (docs/pages/native-engine.md). The
        // journal writes what it is told.
        CHECK(std::holds_alternative<Installed>(below.meet(below_stop)));
    }
    for (double sign : {-1.0, 1.0}) {
        // expectation corrected: PreparationError -> Installed at a price before the start,
        // because "Whether a level is reached is asked once, by the order machine"
        // (docs/pages/native-engine.md). The best is the price that the journal is told. The
        // machine can also say a better one, from before the start. Then the row has that one,
        // and the event has the price of the start.
        for (double told : {sign < 0.0 ? 104.0 : 96.0, sign < 0.0 ? 106.0 : 94.0}) for (bool better : {false, true}) {
            pineforge::native_order::BeginTrailTracking begin{{}, told};
            if (better) begin.best = sign < 0.0 ? 109.0 : 91.0;
            WorkingRequestCore core(kRun);
            uint64_t inc = 1, ord = 1;
            Request request{Reduce{ExplicitUnits{1.0}}, "trail-arm", ""};
            request.trigger = pineforge::native_order::Trail{2.0, sign < 0.0 ? 105.0 : 95.0};
            const auto accepted = core.submit(request, 0, inc, ord);
            const auto context = print_ctx(ord++);
            const PositionNonflat held{7, sign < 0.0 ? Side::Long : Side::Short};
            install(core.apply_book_binding(*accepted.handle, context, held, ord), ord);
            begin.cursor = context.cursor;
            install(core.apply_trigger(*accepted.handle, begin, ord), ord);
            CHECK(std::get<pineforge::native_order::TrailTrack>(
                    core.find_live(*accepted.handle)->trigger_state).best == begin.best.value_or(told));
            CHECK(std::get<pineforge::native_order::ActivatedEvent>(
                    core.history().back()).reached_price == told);
        }
    }
}

// The best price of a trail that starts at `told`, when nobody names one.
double best_at_start(double told, const pineforge::native_order::Trail& trail, Side held) {
    WorkingRequestCore core(kRun);
    uint64_t inc = 1, ord = 1;
    Request request{Reduce{ExplicitUnits{1.0}}, "trail", ""};
    request.trigger = trail;
    const auto accepted = core.submit(request, 0, inc, ord);
    const auto context = print_ctx(ord++);
    install(core.apply_book_binding(*accepted.handle, context, PositionNonflat{7, held}, ord), ord);
    install(core.apply_trigger(*accepted.handle,
            pineforge::native_order::BeginTrailTracking{context.cursor, told}, ord), ord);
    return std::get<pineforge::native_order::TrailTrack>(
            core.find_live(*accepted.handle)->trigger_state).best;
}

// A core that is called by hand has no order machine to ask. It answers as a run does.
void a_core_on_its_own() {
    // include/pineforge/native_order.hpp, at Trail: "at the arm the best becomes the favourable
    // one of the seed and the arm print (the higher for a sell trail, the lower for a buy trail)".
    CHECK(best_at_start(106.0, {2.0, 105.0, std::nullopt, 109.0}, Side::Long) == 109.0);
    CHECK(best_at_start(106.0, {2.0, 105.0, std::nullopt, 103.0}, Side::Long) == 106.0);
    CHECK(best_at_start(94.0, {2.0, 95.0, std::nullopt, 91.0}, Side::Short) == 91.0);
    CHECK(best_at_start(94.0, {2.0, 95.0, std::nullopt, 97.0}, Side::Short) == 94.0);

    // A run refuses an order that waits for one which does not stand
    // (tests/test_native_child_ends.cpp), at a submit and at a replace.
    WorkingRequestCore core(kRun);
    uint64_t inc = 1, ord = 1;
    const auto standing = core.submit(market_tx(1.0, "standing"), 1, inc, ord);
    const auto cancelled = core.submit(market_tx(1.0, "cancelled"), 1, inc, ord);
    core.cancel(*cancelled.handle, ord);
    const auto child = [](const RequestHandle& parent) {
        Request request{Reduce{OwnerOpenedUnits{}}, "child", ""};
        request.owner = WaitForApplied{parent};
        return request;
    };
    const auto waiting = core.submit(child(*standing.handle), 1, inc, ord);
    CHECK(waiting.status == SubmitStatus::Accepted);
    const RequestHandle unknown{kRun, 99}, other_run{RunIdentity{"resting", 2}, 1};
    for (const auto& gone : {*cancelled.handle, unknown, other_run}) {
        CHECK(core.submit(child(gone), 1, inc, ord).reason == RequestRejectReason::InvalidOwner);
        const auto moved = core.replace(*waiting.handle, child(gone), 1, inc, ord);
        CHECK(moved.status == ReplaceStatus::ReplaceRejected
              && moved.reason == RequestRejectReason::InvalidOwner);
    }
    CHECK(core.replace(*waiting.handle, child(*standing.handle), 1, inc, ord).status
          == ReplaceStatus::Replaced);
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    validation_matrix();
    bind_opening_and_replace_predecessor_wait();
    flat_close_noeffect_and_bind();
    partial_retain_and_target_exhaust();
    group_reduce_defer_and_quantity_bound();
    reduce_group_lowers_both_sides();
    only_a_fill_ends_a_cancel_group();
    checked_reservation_arithmetic();
    stop_activation_and_receipt_dedup();
    market_only_committed_rejection();
    long_key_is_kept();
    review_failure_before_witnesses();
    chronological_pending_receipts();
    reduce_leaves_everything_alone();
    trigger_takes_the_told_point();
    trigger_at_a_close_and_told_arm();
    a_core_on_its_own();
    std::printf("native order resting core: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
