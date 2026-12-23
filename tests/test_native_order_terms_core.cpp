// Native execution-terms core witnesses. This intentionally exercises only
// WorkingRequestCore values: settlement/matcher behavior is owned by the
// phase-2 consumer tests.
#include <pineforge/native_order.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace no = pineforge::native_order;
namespace ex = pineforge::execution;

static_assert(std::variant_size_v<no::OrderIntent> == 6);
static_assert(std::variant_size_v<no::Remaining> == 5);
static_assert(std::variant_size_v<no::RemainingProjection> == 5);
static_assert(std::variant_size_v<no::Allowance> == 4);
static_assert(std::variant_size_v<no::CommandEvent> == 19);
static_assert(std::variant_size_v<no::ExecutionPlan> == 4);
static_assert(std::variant_size_v<no::ExecutionScope> == 3);
static_assert(std::variant_size_v<no::TriggerState> == 9);
static_assert(std::is_same_v<decltype(no::to_execution_plan(ex::Action{ex::Flatten{}})),
                             no::ExecutionPlan>);

namespace {

int checks = 0;
int failures = 0;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    } \
} while (0)

#define REQUIRE(condition) do { \
    const bool required = static_cast<bool>(condition); \
    CHECK(required); \
    if (!required) throw std::runtime_error("test prerequisite failed"); \
} while (0)

uint64_t bits(double value) {
    uint64_t result = 0;
    static_assert(sizeof result == sizeof value, "binary64 witness");
    std::memcpy(&result, &value, sizeof result);
    return result;
}

no::PositionIdentity flat_book() { return no::PositionFlat{}; }

no::PositionIdentity nonflat_book(int64_t cycle = 1,
                                  no::Side side = no::Side::Long) {
    return no::PositionNonflat{cycle, side};
}

no::EvaluationContext point(uint64_t ordinal) {
    no::EvaluationContext context;
    context.cursor.point.ordinal = ordinal;
    context.cursor.point.effective_time_ms = 1000;
    context.driver_class = no::DriverEligibilityClass::ObservedPrint;
    return context;
}

no::TermsResolvedInput terms(double price, std::optional<double> units,
                             no::OpeningShape shape = no::OpeningShape::Transact) {
    no::TermsResolvedInput input;
    input.price_kind = no::NativeCandidatePriceKind::PointPrice;
    input.raw_price = price;
    input.default_resolved_price = price;
    input.terms.resolved_price = price;
    input.terms.units = units;
    input.terms.shape = shape;
    return input;
}

struct Fixture {
    no::RunIdentity run;
    no::WorkingRequestCore core;
    uint64_t incarnation = 1;
    uint64_t ordinal = 1;

    explicit Fixture(const char* name)
        : run{std::string("native-order-terms-core-") + name, 1}, core(run) {}

    no::SubmitResult submit(no::Request request, no::CommandContext context = {}) {
        context.decision_time_ms = context.decision_time_ms == 0 ? 1000 : context.decision_time_ms;
        const auto made = core.apply_submit(request, context, incarnation, ordinal);
        ordinal += made.events.count;
        if (made.result.status == no::SubmitStatus::Accepted) {
            REQUIRE(made.result.handle.has_value());
            incarnation = made.result.handle->incarnation + 1;
        }
        return made.result;
    }

    no::EvaluationContext here() const { return point(ordinal); }

    no::Installed install(const no::Preparation<no::Installed>& step) {
        REQUIRE(std::holds_alternative<no::Installed>(step));
        const no::Installed result = std::get<no::Installed>(step);
        ordinal += result.events.count;
        return result;
    }

    no::ExecutionAppliedEvent apply(const no::RequestHandle& target,
                                    const no::ExecutionProposal& proposal,
                                    const no::PositionIdentity& after = nonflat_book()) {
        no::CommittedExecutionFacts facts;
        facts.result.status = ex::Status::Applied;
        facts.result.closed_units = proposal.inspected_closed_units;
        facts.result.opened_units = proposal.inspected_opened_units;
        facts.result.current_ticket = proposal.inspected_current_ticket;
        facts.result.first_trade_index = 7;
        facts.result.closed_trade_count = proposal.inspected_closed_units == 0.0 ? 0 : 1;
        facts.cycle_before = 1;
        facts.cycle_after = std::holds_alternative<no::PositionFlat>(after) ? 0 : 2;
        const auto installed = core.apply_execution(target, proposal, facts, ordinal);
        REQUIRE(std::holds_alternative<no::Installed>(installed));
        ordinal += std::get<no::Installed>(installed).events.count;
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(core.history().back()));
        return std::get<no::ExecutionAppliedEvent>(core.history().back());
    }
};

template <class T>
void check_error(const no::Preparation<T>& result, no::CoreFailure code) {
    REQUIRE(std::holds_alternative<no::PreparationError>(result));
    CHECK(std::get<no::PreparationError>(result).code == code);
}

no::ExecutionProposal proposal_at(const no::EvaluationContext& context,
                                  no::ExecutionPlan plan,
                                  double closed,
                                  double opened,
                                  no::PositionIdentity before = no::PositionFlat{}) {
    no::ExecutionProposal proposal;
    proposal.cursor = context.cursor;
    proposal.raw_price = 100.0;
    proposal.resolved_price = 100.0;
    proposal.physical_action = std::move(plan);
    proposal.scope = ex::Book{};
    proposal.pre_fill = std::move(before);
    proposal.inspected_closed_units = closed;
    proposal.inspected_opened_units = opened;
    proposal.inspected_current_ticket = 3.0;
    return proposal;
}

void submission_rules() {
    Fixture fixture("submission");
    no::CommandContext market_only;
    market_only.surface = no::CommandSurface::MarketOnly;

    no::Request missing_side{no::HostSized{no::HostSizedKind::Open, std::nullopt}, "", ""};
    CHECK(fixture.submit(missing_side).reason == no::RequestRejectReason::InvalidQuantity);

    no::Request close_with_side{no::HostSized{no::HostSizedKind::Close, no::Side::Long}, "", ""};
    CHECK(fixture.submit(close_with_side).reason == no::RequestRejectReason::InvalidQuantity);

    no::Request market_host{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "", ""};
    CHECK(fixture.submit(market_host, market_only).reason == no::RequestRejectReason::InvalidQuantity);

    no::Request waiting_close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "", ""};
    waiting_close.owner = no::WaitForApplied{{fixture.run, 99}};
    CHECK(fixture.submit(waiting_close).reason == no::RequestRejectReason::InvalidOwner);

    no::Request bound_open{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "", ""};
    bound_open.owner = no::BindOpening{{fixture.run, 99}, 7};
    CHECK(fixture.submit(bound_open).reason == no::RequestRejectReason::InvalidOwner);

    no::Request sized_open{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "", ""};
    sized_open.trigger = no::Stop{101.0};
    sized_open.group = no::Member{9, 1, no::GroupEffect::Reduce};
    const auto accepted_open = fixture.submit(sized_open);
    CHECK(accepted_open.status == no::SubmitStatus::Accepted);

    no::Request sized_close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "", ""};
    sized_close.trigger = no::Limit{99.0};
    sized_close.group = no::Member{9, 2, no::GroupEffect::Reduce};
    CHECK(fixture.submit(sized_close).status == no::SubmitStatus::Accepted);

    no::Request bound_close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "", ""};
    const no::RequestHandle opening{fixture.run, 777};
    bound_close.owner = no::BindOpening{opening, 7};
    no::CommandContext bound_context;
    bound_context.opening = no::OpeningObservation{
        opening, 7, no::PositionNonflat{7, no::Side::Long}, true};
    CHECK(fixture.submit(bound_close, bound_context).status == no::SubmitStatus::Accepted);

    no::Request reverse_market{no::ReverseTo{1.0}, "", ""};
    CHECK(fixture.submit(reverse_market, market_only).reason == no::RequestRejectReason::InvalidQuantity);

    no::Request replaceable{no::Transact{1.0}, "replaceable", ""};
    const auto replaceable_result = fixture.submit(replaceable);
    REQUIRE(replaceable_result.handle);
    const auto refused_replace = fixture.core.apply_replace(*replaceable_result.handle, reverse_market,
                                                             market_only, fixture.incarnation,
                                                             fixture.ordinal);
    fixture.ordinal += refused_replace.events.count;
    CHECK(refused_replace.result.status == no::ReplaceStatus::ReplaceRejected);
    CHECK(refused_replace.result.reason == no::RequestRejectReason::InvalidQuantity);

    no::Request reverse_zero{no::ReverseTo{0.0}, "", ""};
    CHECK(fixture.submit(reverse_zero).reason == no::RequestRejectReason::InvalidQuantity);

    no::CommandContext half_grid;
    half_grid.quantity_grid = 0.5;
    no::Request reverse_off_grid{no::ReverseTo{0.3}, "", ""};
    CHECK(fixture.submit(reverse_off_grid, half_grid).reason == no::RequestRejectReason::OffGrid);

    no::Request reverse_group{no::ReverseTo{1.0}, "", ""};
    reverse_group.group = no::Member{10, 1, no::GroupEffect::Reduce};
    CHECK(fixture.submit(reverse_group).reason == no::RequestRejectReason::InvalidGroup);

    no::Request reverse_bound{no::ReverseTo{1.0}, "", ""};
    reverse_bound.owner = no::BindOpening{{fixture.run, 1}, 1};
    CHECK(fixture.submit(reverse_bound).reason == no::RequestRejectReason::InvalidOwner);

    const no::OrderIntent openings[] = {
        no::ReverseTo{-1.0},
        no::Sized{no::Side::Short, no::CashValue{100.0}},
        no::HostSized{no::HostSizedKind::Open, no::Side::Short}
    };
    for (const auto& intent : openings) {
        no::Request trail{intent, "", "", no::Trail{1.0, std::nullopt}};
        const auto submitted = fixture.submit(trail);
        CHECK(submitted.status == no::SubmitStatus::Rejected);
        CHECK(submitted.reason == no::RequestRejectReason::InvalidTrigger);
        const auto replacement = fixture.core.replace(*replaceable_result.handle, trail, 0,
                                                       fixture.incarnation, fixture.ordinal);
        CHECK(replacement.status == no::ReplaceStatus::ReplaceRejected);
        CHECK(replacement.reason == no::RequestRejectReason::InvalidTrigger);
    }
    // expectation corrected: refused -> accepted, because a trail on an order that
    // names units closes and never opens (docs/pages/native-engine.md, "Brackets
    // and trailing"). Version 1.16.0 accepts it too.
    const no::Request units_trail{no::Transact{-1.0}, "", "", no::Trail{1.0, std::nullopt}};
    CHECK(fixture.submit(units_trail).status == no::SubmitStatus::Accepted);
    const auto successor = fixture.core.replace(*replaceable_result.handle, units_trail, 0,
                                                fixture.incarnation, fixture.ordinal);
    CHECK(successor.status == no::ReplaceStatus::Replaced);
}

void deferred_allowance_and_binding() {
    Fixture host("deferred-allowance");
    no::Request request{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "host", ""};
    const auto submitted = host.submit(request);
    REQUIRE(submitted.handle);
    const auto eval = host.here();
    const auto allowance_here = [&](const no::LiveRequest& live) {
        return no::WorkingRequestCore::evaluated_allowance(live, eval.cursor.point.ordinal);
    };
    const auto before_terms = allowance_here(*host.core.find_live(*submitted.handle));
    const auto* deferred = std::get_if<no::AllowanceDeferred>(&before_terms);
    REQUIRE(deferred);
    CHECK(deferred->point_ordinal == eval.cursor.point.ordinal);

    const auto history_before = host.core.history().size();
    const auto installed = host.install(
        host.core.apply_terms(*submitted.handle, eval, terms(100.0, 5.0), host.ordinal));
    CHECK(installed.events.count == 1);
    CHECK(host.core.history().size() == history_before + 1);
    const auto& receipt = std::get<no::TermsResolvedEvent>(host.core.history().back());
    CHECK(std::holds_alternative<no::RemainingProjectionDeferred>(receipt.remaining_before));
    REQUIRE(std::holds_alternative<no::RemainingProjectionUnits>(receipt.remaining_after));
    CHECK(std::get<no::RemainingProjectionUnits>(receipt.remaining_after).q == 5.0);
    const auto* bound = host.core.find_live(*submitted.handle);
    REQUIRE(bound);
    REQUIRE(std::holds_alternative<no::RemainingUnits>(bound->remaining));
    CHECK(std::get<no::RemainingUnits>(bound->remaining).q == 5.0);
    const auto behind_terms = allowance_here(*bound);
    const auto* host_allowance = std::get_if<no::AllowanceUnits>(&behind_terms);
    REQUIRE(host_allowance);
    // rules :150,152. expectation corrected: 2 -> 5, because the whole
    // resolved quantity is available at this point; there is no point cap.
    CHECK(host_allowance->initial == 5.0 && host_allowance->left == 5.0);
    const auto* granted = std::get_if<no::AllowanceUnits>(&receipt.allowance_after);
    REQUIRE(granted);
    CHECK(granted->point_ordinal == eval.cursor.point.ordinal);
    CHECK(granted->initial == host_allowance->initial && granted->left == host_allowance->left);

    Fixture explicit_request("explicit-allowance");
    no::Request explicit_open{no::Transact{5.0}, "explicit", ""};
    const auto explicit_submitted = explicit_request.submit(explicit_open);
    REQUIRE(explicit_submitted.handle);
    const auto named = allowance_here(*explicit_request.core.find_live(*explicit_submitted.handle));
    const auto* explicit_allowance = std::get_if<no::AllowanceUnits>(&named);
    REQUIRE(explicit_allowance);
    CHECK(host_allowance->point_ordinal == explicit_allowance->point_ordinal);
    CHECK(host_allowance->initial == explicit_allowance->initial);
    CHECK(host_allowance->left == explicit_allowance->left);

    const auto resized = host.core.apply_terms(*submitted.handle, eval, terms(101.0, 1.0), host.ordinal);
    check_error(resized, no::CoreFailure::InvalidProposal);
    host.install(host.core.apply_terms(*submitted.handle, eval, terms(101.0, std::nullopt),
                                       host.ordinal));
    const auto* after_price_only = host.core.find_live(*submitted.handle);
    REQUIRE(after_price_only);
    CHECK(std::get<no::RemainingUnits>(after_price_only->remaining).q == 5.0);
    // rules :150,152. expectation corrected: 2 -> 5, because repricing spends no units.
    const auto& repriced = std::get<no::TermsResolvedEvent>(host.core.history().back());
    CHECK(std::get<no::AllowanceUnits>(repriced.allowance_after).left == 5.0);
}

void zero_paths_and_rejections() {
    for (const auto grid : {std::optional<double>{}, std::optional<double>{0.25}}) {
        Fixture fixture(grid ? "zero-grid" : "zero-no-grid");
        no::Request request{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "zero", ""};
        no::CommandContext context;
        context.quantity_grid = grid;
        const auto submitted = fixture.submit(request, context);
        REQUIRE(submitted.handle);
        const auto eval = fixture.here();
        const double negative_zero = -0.0;
        const auto installed = fixture.install(fixture.core.apply_terms(
            *submitted.handle, eval, terms(100.0, negative_zero, no::OpeningShape::CloseOpposite),
            fixture.ordinal));
        CHECK(installed.events.count == 2);
        REQUIRE(std::holds_alternative<no::TermsResolvedEvent>(
            fixture.core.history()[fixture.core.history().size() - 2]));
        const auto& receipt = std::get<no::TermsResolvedEvent>(
            fixture.core.history()[fixture.core.history().size() - 2]);
        REQUIRE(receipt.input.terms.units);
        CHECK(bits(*receipt.input.terms.units) == bits(negative_zero));
        CHECK(std::holds_alternative<no::NoEffectEvent>(fixture.core.history().back()));
        CHECK(!fixture.core.find_live(*submitted.handle));
    }

    Fixture fixture("rejected-attempted-terms");
    const auto submitted = fixture.submit(no::Request{no::Transact{1.0}, "explicit", ""});
    REQUIRE(submitted.handle);
    const auto eval = fixture.here();
    const no::ExecutionTerms attempted{99.0, 1.0, no::OpeningShape::ReverseTo};
    fixture.install(fixture.core.apply_match_rejected(*submitted.handle, eval,
        no::MatchRejectReason::InvalidTerms, attempted, fixture.ordinal));
    const auto& event = std::get<no::MatchRejectedEvent>(fixture.core.history().back());
    REQUIRE(event.attempted_terms);
    CHECK(event.attempted_terms->resolved_price == attempted.resolved_price);
    REQUIRE(event.attempted_terms->units);
    CHECK(*event.attempted_terms->units == *attempted.units);
    CHECK(event.attempted_terms->shape == attempted.shape);
}

struct PendingGroup {
    Fixture fixture{"pending-group"};
    no::RequestHandle a;
    no::RequestHandle b;
    no::EvaluationContext b_context;

    PendingGroup() : a{}, b{} {
        no::Request first{no::Transact{0.1}, "a", ""};
        // The first buy fills at 100 while the second still awaits its terms.
        first.trigger = no::Limit{100.0};
        first.group = no::Member{44, 1, no::GroupEffect::Reduce};
        no::Request second{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "b", ""};
        second.trigger = no::Limit{99.0};
        second.group = no::Member{44, 2, no::GroupEffect::Reduce};
        const auto a_result = fixture.submit(first);
        const auto b_result = fixture.submit(second);
        REQUIRE(a_result.handle && b_result.handle);
        a = *a_result.handle;
        b = *b_result.handle;

        const auto a_context = fixture.here();
        auto applied_proposal = proposal_at(a_context, no::ExecutionPlan{no::Transact{0.1}}, 0.0, 0.1);
        const auto applied = fixture.apply(a, applied_proposal, nonflat_book(1, no::Side::Long));
        CHECK(applied.filled_working == 0.1);
        const auto* a_member = std::get_if<no::Member>(&applied.request().group);
        REQUIRE(a_member);
        CHECK(a_member->group == 44 && a_member->cohort == 1
              && a_member->effect == no::GroupEffect::Reduce);
        const no::EventId applied_id{fixture.run, applied.ordinal};
        fixture.install(fixture.core.apply_group_effect(applied_id, b, fixture.ordinal));

        const auto* live = fixture.core.find_live(b);
        REQUIRE(live);
        const auto* pending = std::get_if<no::PendingDeferred>(&live->pending);
        REQUIRE(pending);
        CHECK(pending->total == 0.1);
        CHECK(pending->count == 1);
        const auto* deferred_event = fixture.core.event_at(pending->tail_receipt);
        REQUIRE(deferred_event);
        REQUIRE(std::holds_alternative<no::DeferredGroupAdjustmentEvent>(*deferred_event));
        const auto& authentic = std::get<no::DeferredGroupAdjustmentEvent>(*deferred_event);
        CHECK(authentic.recipient == b);
        CHECK(authentic.effect == no::GroupEffect::Reduce);
        const auto* b_member = std::get_if<no::Member>(&live->request().group);
        REQUIRE(b_member);
        CHECK(b_member->group == 44 && b_member->cohort == 2
              && b_member->effect == no::GroupEffect::Reduce);
        b_context = fixture.here();
        REQUIRE(std::holds_alternative<no::RemainingDeferred>(live->remaining));
    }
};

void authenticated_deduction_and_terminals() {
    PendingGroup partial;
    partial.fixture.install(partial.fixture.core.apply_terms(
        partial.b, partial.b_context, terms(100.0, 0.25), partial.fixture.ordinal));
    const auto& receipt = std::get<no::TermsResolvedEvent>(partial.fixture.core.history().back());
    CHECK(receipt.pending_total == 0.1);
    CHECK(receipt.effective_deduction == 0.1);
    CHECK(receipt.prior_adjustment_ids.size() == 1);
    const auto* bound = partial.fixture.core.find_live(partial.b);
    REQUIRE(bound);
    REQUIRE(std::holds_alternative<no::RemainingUnits>(bound->remaining));
    CHECK(std::get<no::RemainingUnits>(bound->remaining).q == 0.15);
    CHECK(std::holds_alternative<no::PendingNone>(bound->pending));

    PendingGroup exhausted_group;
    const auto history_before = exhausted_group.fixture.core.history().size();
    const auto installed = exhausted_group.fixture.install(exhausted_group.fixture.core.apply_terms(
        exhausted_group.b, exhausted_group.b_context, terms(100.0, 0.1),
        exhausted_group.fixture.ordinal));
    CHECK(installed.events.count == 2);
    CHECK(exhausted_group.fixture.core.history().size() == history_before + 2);
    const auto& receipt_event = std::get<no::TermsResolvedEvent>(
        exhausted_group.fixture.core.history()[history_before]);
    const auto& cancelled = std::get<no::CancelledEvent>(
        exhausted_group.fixture.core.history()[history_before + 1]);
    CHECK(cancelled.reason == no::CancelReason::Group);
    REQUIRE(cancelled.cause);
    CHECK(cancelled.cause->ordinal == receipt_event.ordinal);
    CHECK(!exhausted_group.fixture.core.find_live(exhausted_group.b));
}

// 0.1 pending against 1e16 resolved units: fl(1e16 - 0.1) is 1e16, so the
// deduction is absorbed. The receipt spends the chain with an
// effective_deduction of 0 and the units stand.
void numeric_absorption_and_chain_authentication() {
    PendingGroup group;
    const auto history_size = group.fixture.core.history().size();
    const auto installed = group.fixture.install(group.fixture.core.apply_terms(
        group.b, group.b_context, terms(100.0, 1e16), group.fixture.ordinal));
    CHECK(installed.events.count == 1);
    CHECK(group.fixture.core.history().size() == history_size + 1);
    const auto& receipt =
        std::get<no::TermsResolvedEvent>(group.fixture.core.history().back());
    CHECK(receipt.pending_total == 0.1);
    CHECK(receipt.effective_deduction == 0.0);
    CHECK(receipt.prior_adjustment_ids.size() == 1);
    REQUIRE(std::holds_alternative<no::RemainingProjectionUnits>(receipt.remaining_after));
    CHECK(std::get<no::RemainingProjectionUnits>(receipt.remaining_after).q == 1e16);
    const auto* bound = group.fixture.core.find_live(group.b);
    REQUIRE(bound);
    REQUIRE(std::holds_alternative<no::RemainingUnits>(bound->remaining));
    CHECK(std::get<no::RemainingUnits>(bound->remaining).q == 1e16);
    CHECK(std::holds_alternative<no::PendingNone>(bound->pending));

    PendingGroup unresolved;
    const auto invalid = unresolved.fixture.core.apply_terms(
        unresolved.b, unresolved.b_context,
        terms(100.0, std::numeric_limits<double>::quiet_NaN()), unresolved.fixture.ordinal);
    check_error(invalid, no::CoreFailure::InvalidProposal);

    PendingGroup corrupt;
    auto* forged = const_cast<no::LiveRequest*>(corrupt.fixture.core.find_live(corrupt.b));
    REQUIRE(forged);
    auto& pending_deferred = std::get<no::PendingDeferred>(forged->pending);
    pending_deferred.tail_receipt.ordinal += 1000;
    const auto corrupt_history = corrupt.fixture.core.history().size();
    const auto conflict = corrupt.fixture.core.apply_terms(
        corrupt.b, corrupt.b_context, terms(100.0, 0.25), corrupt.fixture.ordinal);
    check_error(conflict, no::CoreFailure::ConflictingReceipt);
    CHECK(corrupt.fixture.core.history().size() == corrupt_history);
}

void plan_keyed_accounting_and_shape_validation() {
    Fixture reverse_fixture("reverse");
    const auto reverse = reverse_fixture.submit(no::Request{no::ReverseTo{1.0}, "reverse", ""});
    REQUIRE(reverse.handle);
    const auto reverse_context = reverse_fixture.here();
    auto reversal = proposal_at(reverse_context, no::ExecutionPlan{ex::ReverseTo{1.0}}, 10.0, 1.0,
                                no::PositionNonflat{1, no::Side::Short});
    const auto applied = reverse_fixture.apply(*reverse.handle, reversal,
                                               nonflat_book(2, no::Side::Long));
    CHECK(applied.filled_working == 11.0);
    CHECK(applied.filled_working > std::get<no::RemainingProjectionUnits>(applied.remaining_before).q);
    CHECK(applied.terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
    REQUIRE(std::holds_alternative<no::AllowanceUnits>(applied.allowance_after));
    const auto& allowance_after = std::get<no::AllowanceUnits>(applied.allowance_after);
    CHECK(allowance_after.point_ordinal == reverse_context.cursor.point.ordinal);
    CHECK(allowance_after.initial == 1.0);
    CHECK(allowance_after.left == 0.0);
    REQUIRE(std::holds_alternative<no::RemainingProjectionUnits>(applied.remaining_after));
    CHECK(std::get<no::RemainingProjectionUnits>(applied.remaining_after).q == 0.0);

    Fixture absorbed_reverse("absorbed-reverse");
    const auto tiny = absorbed_reverse.submit(no::Request{no::ReverseTo{-0.1}, "tiny", ""});
    REQUIRE(tiny.handle);
    const auto tiny_context = absorbed_reverse.here();
    auto tiny_plan = proposal_at(tiny_context, no::ExecutionPlan{ex::ReverseTo{-0.1}}, 1e16, -0.1,
                                 no::PositionNonflat{1, no::Side::Long});
    const auto tiny_applied = absorbed_reverse.apply(*tiny.handle, tiny_plan,
                                                      nonflat_book(2, no::Side::Short));
    CHECK(tiny_applied.filled_working == 1e16);
    CHECK(bits(tiny_applied.opened_units) == bits(-0.1));
    REQUIRE(std::holds_alternative<no::RemainingProjectionUnits>(tiny_applied.remaining_after));
    CHECK(std::get<no::RemainingProjectionUnits>(tiny_applied.remaining_after).q == 0.0);

    Fixture whole_close("whole-close");
    no::Request sized{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "whole", ""};
    const auto host = whole_close.submit(sized);
    REQUIRE(host.handle);
    const auto host_context = whole_close.here();
    // Derived from rule 7 (machine play); no TradingView reading
    whole_close.install(whole_close.core.apply_terms(
        *host.handle, host_context, terms(100.0, 10.0, no::OpeningShape::CloseOpposite),
        whole_close.ordinal));
    const auto* bound = whole_close.core.find_live(*host.handle);
    REQUIRE(bound);
    auto flatten = proposal_at(host_context, no::ExecutionPlan{ex::Flatten{}}, 10.0, 0.0,
                               no::PositionNonflat{1, no::Side::Short});
    const auto flattened = whole_close.apply(*host.handle, flatten, flat_book());
    // Kept at the earlier value: no TradingView reading yet.
    CHECK(flattened.filled_working == 10.0);
    // Derived from rule 13; the old value had no TradingView reading
    CHECK(flattened.filled_working
          == std::get<no::RemainingProjectionUnits>(flattened.remaining_before).q);
    CHECK(flattened.terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
    REQUIRE(std::holds_alternative<no::RemainingProjectionUnits>(flattened.remaining_after));
    CHECK(std::get<no::RemainingProjectionUnits>(flattened.remaining_after).q == 0.0);

    Fixture close_shape("close-shape");
    const auto close = close_shape.submit(
        no::Request{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""});
    REQUIRE(close.handle);
    const auto close_context = close_shape.here();
    close_shape.install(close_shape.core.apply_book_binding(
        *close.handle, close_context, nonflat_book(1, no::Side::Long), close_shape.ordinal));
    check_error(close_shape.core.apply_terms(*close.handle, close_context,
                                             terms(100.0, 1.0, no::OpeningShape::ReverseTo),
                                             close_shape.ordinal),
                no::CoreFailure::InvalidProposal);

    Fixture explicit_shape("explicit-shape");
    const auto explicit_target = explicit_shape.submit(no::Request{no::Transact{1.0}, "tx", ""});
    REQUIRE(explicit_target.handle);
    const auto explicit_context = explicit_shape.here();
    check_error(explicit_shape.core.apply_terms(*explicit_target.handle, explicit_context,
                                                terms(100.0, std::nullopt,
                                                      no::OpeningShape::CloseOpposite),
                                                explicit_shape.ordinal),
                no::CoreFailure::InvalidProposal);
}

// "The order machine has said what moves and what is left of the order, so apply_execution
// writes that down and judges neither the size nor the age of the order again"
// (include/pineforge/native_order.hpp).
void a_fill_is_written_as_it_traded() {
    Fixture fixture("as-it-traded");
    const auto order = fixture.submit(
        no::Request{no::Reduce{no::ExplicitUnits{1.0}}, "close", ""});
    REQUIRE(order.handle);
    // Two units trade of an order for one that no point has reached before.
    const auto traded = proposal_at(point(fixture.ordinal), pineforge::order_action::Reduce{2.0},
                                    2.0, 0.0, no::PositionNonflat{1, no::Side::Long});
    const auto applied = fixture.apply(*order.handle, traded, flat_book());
    CHECK(applied.closed_units == 2.0 && applied.filled_working == 2.0);
    CHECK(applied.terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
    CHECK(!fixture.core.find_live(*order.handle));
}

// Two parts of a trade are added as counts of the smallest unit. A trade that only closes or
// only opens has one part, and its receipt names it as it is: the count of this size would
// read back as 0.3.
void one_part_alone_keeps_its_size() {
    const double size = 0.1 + 0.2;
    REQUIRE(bits(size) != bits(0.3));
    const struct {
        const char* name;
        no::OrderIntent intent;
        no::ExecutionPlan plan;
        bool closes;
    } rows[] = {
        {"close-everything", no::Flatten{}, ex::Flatten{}, true},
        {"close-a-part", no::Reduce{no::ExplicitUnits{size}}, pineforge::order_action::Reduce{size}, true},
        {"open", no::Transact{size}, no::Transact{size}, false},
    };
    for (const auto& row : rows) {
        Fixture fixture(row.name);
        const auto order = fixture.submit(no::Request{row.intent, row.name, ""});
        REQUIRE(order.handle);
        const auto held = nonflat_book(1, no::Side::Long), flat = flat_book();
        const auto proposal = proposal_at(fixture.here(), row.plan, row.closes ? size : 0.0,
                                          row.closes ? 0.0 : size);
        const auto applied = fixture.apply(*order.handle, proposal, row.closes ? flat : held);
        CHECK(bits(applied.filled_working) == bits(size));
    }
}

}  // namespace

int main() {
    try {
        submission_rules();
        deferred_allowance_and_binding();
        zero_paths_and_rejections();
        authenticated_deduction_and_terminals();
        numeric_absorption_and_chain_authentication();
        plan_keyed_accounting_and_shape_validation();
        a_fill_is_written_as_it_traded();
        one_part_alone_keeps_its_size();
    } catch (const std::exception& error) {
        ++failures;
        std::printf("FAIL exception: %s\n", error.what());
    }
    std::printf("%s %d checks %d failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
