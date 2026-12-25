#include "native_terms_fixture.hpp"
#include "../src/native_matching.hpp"

#include <algorithm>
#include <cstdio>
#include <type_traits>
#include <variant>
#include <vector>

using namespace r4_test;
using namespace r4_terms;

static_assert(std::variant_size_v<NativeCurrentExecutionResult> == 5);
static_assert(std::is_same_v<std::variant_alternative_t<4, NativeCurrentExecutionResult>,
                             no::CancelledEvent>);

namespace {

// Test-only oracle seam: a free function receives only the facts the native
// host surface exposes. It models no adapter policy and is not product code.
no::ExecutionTerms oracle_terms_from_facts(const NativeExecutionTermsFacts& facts) {
    const double units = facts.price_kind == no::NativeCandidatePriceKind::CurrentQuote
        ? 2.0 : 1.0;
    return {facts.default_resolved_price, units, no::OpeningShape::Transact};
}

class OracleHost final : public TermsHost {
public:
    no::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        ++oracle_calls;
        last = facts;
        return oracle_terms_from_facts(facts);
    }

    mutable int oracle_calls = 0;
    mutable NativeExecutionTermsFacts last{};
};

void bit_helper_controls() {
    const double nan_a = from_bits(0x7ff8000000000001ULL);
    const double nan_b = from_bits(0x7ff8000000000002ULL);
    CHECK(native_matching::double_bits(nan_a) == 0x7ff8000000000001ULL);
    CHECK(native_matching::double_bits(nan_a) == native_matching::double_bits(nan_a));
    CHECK(native_matching::double_bits(nan_a) != native_matching::double_bits(nan_b));
    CHECK(native_matching::double_bits(0.0) == 0x0000000000000000ULL);
    CHECK(native_matching::double_bits(-0.0) == 0x8000000000000000ULL);
}

bool same_coordinate_bits(const NativeCoordinate& a, const NativeCoordinate& b) {
    return a.ordinal == b.ordinal
        && a.interval_index == b.interval_index
        && a.input_interval_index == b.input_interval_index
        && a.open_ms == b.open_ms
        && a.eligible_open_ms == b.eligible_open_ms
        && a.last_traded_close_ms == b.last_traded_close_ms
        && a.next_period_open_ms == b.next_period_open_ms
        && a.next_input_open_ms == b.next_input_open_ms
        && a.effective_time_ms == b.effective_time_ms
        && a.source_price_time_ms == b.source_price_time_ms
        && a.provenance == b.provenance
        && a.path_phase == b.path_phase
        && a.completion == b.completion;
}

bool same_trigger_state_bits(const no::TriggerState& a, const no::TriggerState& b) {
    if (a.index() != b.index()) return false;
    if (const auto* left = std::get_if<no::TrailTrack>(&a)) {
        return bits(left->best) == bits(std::get<no::TrailTrack>(b).best);
    }
    if (const auto* left = std::get_if<no::TrailActive>(&a)) {
        return bits(left->best_at_trigger) == bits(std::get<no::TrailActive>(b).best_at_trigger);
    }
    return true;
}

bool same_remaining_bits(const no::Remaining& a, const no::Remaining& b) {
    if (a.index() != b.index()) return false;
    if (const auto* left = std::get_if<no::RemainingUnits>(&a)) {
        return bits(left->q) == bits(std::get<no::RemainingUnits>(b).q);
    }
    return true;
}

bool same_allowance_bits(const no::Allowance& a, const no::Allowance& b) {
    if (a.index() != b.index()) return false;
    if (const auto* left = std::get_if<no::AllowanceUnits>(&a)) {
        const auto& right = std::get<no::AllowanceUnits>(b);
        return left->point_ordinal == right.point_ordinal
            && bits(left->initial) == bits(right.initial)
            && bits(left->left) == bits(right.left);
    }
    if (const auto* left = std::get_if<no::AllowanceAllScope>(&a)) {
        return left->point_ordinal == std::get<no::AllowanceAllScope>(b).point_ordinal;
    }
    if (const auto* left = std::get_if<no::AllowanceDeferred>(&a)) {
        return left->point_ordinal == std::get<no::AllowanceDeferred>(b).point_ordinal;
    }
    return true;
}

bool same_scope_bits(const no::ExecutionScope& a, const no::ExecutionScope& b) {
    if (a.index() != b.index()) return false;
    if (const auto* left = std::get_if<execution::OpeningExposure>(&a)) {
        const auto& right = std::get<execution::OpeningExposure>(b);
        return left->incarnation == right.incarnation && left->cycle == right.cycle;
    }
    if (const auto* left = std::get_if<no::SelectedExposure>(&a)) {
        const auto& right = std::get<no::SelectedExposure>(b);
        return left->cycle == right.cycle && left->incarnations == right.incarnations;
    }
    return true;
}

bool same_optional_double_bits(const std::optional<double>& a, const std::optional<double>& b) {
    return a.has_value() == b.has_value() && (!a || bits(*a) == bits(*b));
}

bool same_terms_facts_bits(const NativeExecutionTermsFacts& a,
                           const NativeExecutionTermsFacts& b) {
    return a.target == b.target
        && a.definition == b.definition
        && same_coordinate_bits(a.cursor.point, b.cursor.point)
        && bits(a.cursor.t) == bits(b.cursor.t)
        && a.driver_class == b.driver_class
        && same_trigger_state_bits(a.trigger_state, b.trigger_state)
        && same_remaining_bits(a.remaining, b.remaining)
        && same_allowance_bits(a.allowance, b.allowance)
        && same_scope_bits(a.scope, b.scope)
        && bits(a.scope_exposure_units) == bits(b.scope_exposure_units)
        && bits(a.position.signed_units) == bits(b.position.signed_units)
        && bits(a.position.average_price) == bits(b.position.average_price)
        && a.position.lot_count == b.position.lot_count
        && bits(a.opposite_book_units) == bits(b.opposite_book_units)
        && a.is_buy == b.is_buy
        && a.price_kind == b.price_kind
        && a.shared_cursor_collision == b.shared_cursor_collision
        && bits(a.raw_price) == bits(b.raw_price)
        && same_optional_double_bits(a.trigger_level, b.trigger_level)
        && a.quote_kind == b.quote_kind
        && a.price_rule == b.price_rule
        && bits(a.default_resolved_price) == bits(b.default_resolved_price)
        && a.fx_effective_time_ms == b.fx_effective_time_ms
        && bits(a.active_fx) == bits(b.active_fx)
        && bits(a.pending_group_deduction) == bits(b.pending_group_deduction);
}

const NativeExecutionTermsFacts* facts_for(const TermsHost& host, const char* label) {
    const auto found = std::find_if(host.resolved_facts.begin(), host.resolved_facts.end(),
        [label](const NativeExecutionTermsFacts& facts) {
            return facts.definition && facts.definition->request.label == label;
        });
    return found == host.resolved_facts.end() ? nullptr : &*found;
}

void check_trigger_origin(const NativeExecutionTermsFacts& facts,
                          no::NativeCandidatePriceKind kind, double raw, double level,
                          double t) {
    CHECK(facts.price_kind == kind);
    REQUIRE(facts.trigger_level);
    CHECK(bits(facts.raw_price) == bits(raw));
    CHECK(bits(*facts.trigger_level) == bits(level));
    CHECK(bits(facts.cursor.t) == bits(t));
}

void test_only_oracle_host_uses_facts() {
    OracleHost host;
    host.beginning = [](Host& base) { put(static_cast<OracleHost&>(base), host_open()); };
    run(host, spec("terms-oracle"), {100});
    completed(host);
    CHECK(host.oracle_calls == 1);
    CHECK(host.last.price_kind == no::NativeCandidatePriceKind::PointPrice);
    CHECK(host.physical_position().signed_units == 1.0);
}

void queued_host_sized_open() {
    TermsHost host;
    no::RequestHandle target;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 2.0,
                                   no::OpeningShape::Transact};
    };
    host.beginning = [&](Host& base) { target = put(static_cast<TermsHost&>(base), host_open()); };
    run(host, spec("terms-queued-open"), {100});
    completed(host);
    const auto receipt = last_event<no::TermsResolvedEvent>(host);
    const auto applied = last_event<no::ExecutionAppliedEvent>(host);
    REQUIRE(receipt && applied);
    CHECK(receipt->handle() == target);
    CHECK(receipt->input.terms.units == 2.0);
    CHECK(receipt->input.terms.shape == no::OpeningShape::Transact);
    CHECK(!receipt->input.shared_cursor_collision);
    CHECK(receipt->ordinal < applied->ordinal);
    CHECK(applied->opened_units == 2.0);
    CHECK(host.resolver_calls == 1);
    CHECK(host.validator_calls == 1);
    REQUIRE(!host.resolved_facts.empty());
    CHECK(std::holds_alternative<no::RemainingDeferred>(host.resolved_facts.front().remaining));
    CHECK(std::holds_alternative<no::AllowanceDeferred>(host.resolved_facts.front().allowance));
}

void zero_terms_are_a_receipt_then_no_effect() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price,
                                   from_bits(0x8000000000000000ULL),
                                   no::OpeningShape::Transact};
    };
    host.beginning = [](Host& base) { put(static_cast<TermsHost&>(base), host_open()); };
    run(host, spec("terms-zero"), {100});
    completed(host);
    const auto receipt = last_event<no::TermsResolvedEvent>(host);
    const auto no_effect = last_event<no::NoEffectEvent>(host);
    REQUIRE(receipt && no_effect);
    REQUIRE(receipt->input.terms.units);
    CHECK(bits(*receipt->input.terms.units) == 0x8000000000000000ULL);
    CHECK(receipt->ordinal + 1 == no_effect->ordinal);
    CHECK(host.rows().empty());
    CHECK(accounts(host) == 0);
    CHECK(host.validator_calls == 0);
}

void zero_units_ignore_nonpositive_price_on_both_paths() {
    auto configure = [](TermsHost& host) {
        host.resolver = [](const NativeExecutionTermsFacts&) {
            return no::ExecutionTerms{0.0, from_bits(0x8000000000000000ULL),
                                       no::OpeningShape::Transact};
        };
    };
    TermsHost queued;
    configure(queued);
    queued.beginning = [](Host& base) {
        put(static_cast<TermsHost&>(base), host_open(no::Side::Long, "queued-zero-price"));
    };
    run(queued, spec("zero-nonpositive-queued"), {100});
    completed(queued);
    const auto queued_receipt = last_event<no::TermsResolvedEvent>(queued);
    const auto queued_terminal = last_event<no::NoEffectEvent>(queued);
    REQUIRE(queued_receipt && queued_terminal);
    REQUIRE(queued_receipt->input.terms.units);
    CHECK(bits(*queued_receipt->input.terms.units) == 0x8000000000000000ULL);
    CHECK(queued_terminal->ordinal == queued_receipt->ordinal + 1);
    CHECK(queued.lots().empty() && queued.rows().empty() && accounts(queued) == 0);
    const auto queued_hash = queued.native_continuation_hash();
    CHECK(queued.native_continuation_hash() == queued_hash);

    TermsHost queued_limit;
    configure(queued_limit);
    queued_limit.beginning = [](Host& base) {
        auto request = host_open(no::Side::Short, "queued-zero-limit");
        request.trigger = no::Limit{100.0};
        put(static_cast<TermsHost&>(base), request);
    };
    run(queued_limit, spec("zero-nonpositive-limit"), {100});
    completed(queued_limit);
    CHECK(last_event<no::TermsResolvedEvent>(queued_limit).has_value());
    CHECK(last_event<no::NoEffectEvent>(queued_limit).has_value());
    CHECK(events<no::MatchRejectedEvent>(queued_limit).empty());

    TermsHost current;
    configure(current);
    bool reached = false;
    current.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        const auto target = put(h, host_open(no::Side::Long, "current-zero-price"));
        const auto result = h.execute_current(command(target));
        REQUIRE(std::holds_alternative<no::NoEffectEvent>(result));
        const auto receipt = last_event<no::TermsResolvedEvent>(h);
        const auto terminal = last_event<no::NoEffectEvent>(h);
        REQUIRE(receipt && terminal && receipt->input.terms.units);
        CHECK(bits(*receipt->input.terms.units) == 0x8000000000000000ULL);
        CHECK(terminal->ordinal == receipt->ordinal + 1);
        CHECK(h.lots().empty() && h.rows().empty() && accounts(h) == 0);
        const auto hash = h.native_continuation_hash();
        CHECK(h.native_continuation_hash() == hash);
        reached = true;
    };
    run(current, spec("zero-nonpositive-current"), {100});
    completed(current);
    CHECK(reached);
}

void overridden_price_is_durable_before_settlement() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price + 1.0, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    host.beginning = [](Host& base) { put(static_cast<TermsHost&>(base), tx(1)); };
    run(host, spec("terms-price"), {100});
    completed(host);
    const auto receipt = last_event<no::TermsResolvedEvent>(host);
    const auto applied = last_event<no::ExecutionAppliedEvent>(host);
    REQUIRE(receipt && applied);
    CHECK(receipt->input.raw_price == 100.0);
    CHECK(receipt->input.default_resolved_price == 100.0);
    CHECK(receipt->input.terms.resolved_price == 101.0);
    CHECK(applied->resolved_price == 101.0);
}

void current_preview_has_typed_terms_outcomes_without_writes() {
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        const auto unresolved = put(h, host_open());
        const auto before = h.native_continuation_hash();
        const auto preview = h.inspect_current_execution(command(unresolved));
        CHECK(!preview.refusal);
        CHECK(preview.terms_rejection == no::MatchRejectReason::TermsUnresolved);
        CHECK(!preview.terms_cancellation);
        CHECK(!preview.settlement_readiness);
        CHECK(h.native_continuation_hash() == before);
        h.cancel(unresolved);

        h.resolver = [](const NativeExecutionTermsFacts& facts) {
            return no::ExecutionTerms{facts.default_resolved_price, 0.0,
                                       no::OpeningShape::Transact};
        };
        const auto zero = put(h, host_open());
        const auto zero_before = h.native_continuation_hash();
        const auto zero_preview = h.inspect_current_execution(command(zero));
        CHECK(!zero_preview.refusal);
        CHECK(zero_preview.settlement_readiness == execution::Status::NoEffect);
        CHECK(!zero_preview.terms_rejection && !zero_preview.terms_cancellation);
        CHECK(h.native_continuation_hash() == zero_before);
        const auto outcome = h.execute_current(command(zero));
        CHECK(std::holds_alternative<no::NoEffectEvent>(outcome));
        reached = true;
    };
    run(host, spec("terms-preview"), {100});
    completed(host);
    CHECK(reached);
}

// "A market order is a member of its group like any other order"
// (include/pineforge/native_order.hpp, Member). The first fill takes its unit
// off the second order, which has one: 1 - 1 = 0.
void current_group_deduction_returns_cancelled() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::Transact};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto first = tx(1, "group-first");
        first.group = no::Member{7, 1, no::GroupEffect::Reduce};
        auto second = host_open(no::Side::Long, "group-second");
        second.group = no::Member{7, 2, no::GroupEffect::Reduce};
        const auto first_target = put(h, first);
        const auto second_target = put(h, second);
        // expectation corrected: two independent fills -> one fill and a group
        // cancellation, because market orders are members of their group, as in
        // version 1.16.0.
        const auto first_fill = apply(h, first_target);
        CHECK(first_fill.handle() == first_target);
        CHECK(first_fill.opened_units == 1.0);
        const auto deferred = last_event<no::DeferredGroupAdjustmentEvent>(h);
        REQUIRE(deferred);
        CHECK(deferred->recipient == second_target);
        CHECK(deferred->pending_after.total == 1.0);
        const auto before = h.native_continuation_hash();
        const auto preview = h.inspect_current_execution(command(second_target));
        CHECK(!preview.refusal);
        CHECK(preview.terms_cancellation == no::CancelReason::Group);
        CHECK(!preview.settlement_readiness);
        CHECK(h.native_continuation_hash() == before);
        const auto result = h.execute_current(command(second_target));
        REQUIRE(std::holds_alternative<no::CancelledEvent>(result));
        const auto& cancelled = std::get<no::CancelledEvent>(result);
        CHECK(cancelled.reason == no::CancelReason::Group);
        const auto receipt = last_event<no::TermsResolvedEvent>(h);
        REQUIRE(receipt && cancelled.cause);
        CHECK(receipt->ordinal + 1 == cancelled.ordinal);
        CHECK(cancelled.cause->ordinal == receipt->ordinal);
        CHECK(h.physical_position().signed_units == 1.0);
        // The order machine has let go of it in the same step.
        const auto* book = NativeExecutionConsumer::settlement_book(h);
        CHECK(book && !book->holds(second_target.incarnation));
        reached = true;
    };
    run(host, spec("terms-group-cancel"), {100});
    completed(host);
    CHECK(reached);
}

void a_t4c_nonpositive_group_terminal_matches_preview() {
    auto configure = [](TermsHost& host) {
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
                return no::ExecutionTerms{-1.0, 1.0, no::OpeningShape::Transact};
            }
            return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                       no::OpeningShape::Transact};
        };
    };

    TermsHost current;
    configure(current);
    bool current_reached = false;
    current.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto first = tx(1.0, "current-nonpositive-group-a");
        first.group = no::Member{62, 1, no::GroupEffect::Reduce};
        auto second = host_open(no::Side::Long, "current-nonpositive-group-b");
        second.group = no::Member{62, 2, no::GroupEffect::Reduce};
        const auto first_target = put(h, first);
        const auto second_target = put(h, second);
        // expectation corrected: NonpositivePrice -> group cancellation, because
        // the first fill takes the second one's only unit, as in version 1.16.0.
        // Nothing is left to open, so its price is not asked.
        const auto first_fill = apply(h, first_target);
        CHECK(first_fill.handle() == first_target);
        CHECK(bits(first_fill.opened_units) == bits(1.0));
        const auto deferred = last_event<no::DeferredGroupAdjustmentEvent>(h);
        REQUIRE(deferred);
        CHECK(deferred->recipient == second_target);
        CHECK(bits(deferred->pending_after.total) == bits(1.0));

        const auto before = h.native_continuation_hash();
        const auto preview = h.inspect_current_execution(command(second_target));
        CHECK(!preview.refusal);
        CHECK(preview.terms_cancellation == no::CancelReason::Group);
        CHECK(!preview.settlement_readiness);
        CHECK(h.native_continuation_hash() == before);

        const auto result = h.execute_current(command(second_target));
        REQUIRE(std::holds_alternative<no::CancelledEvent>(result));
        const auto& cancelled = std::get<no::CancelledEvent>(result);
        CHECK(cancelled.reason == no::CancelReason::Group);
        const auto receipt = last_event<no::TermsResolvedEvent>(h);
        REQUIRE(receipt && receipt->input.terms.units);
        CHECK(bits(receipt->input.terms.resolved_price) == bits(-1.0));
        CHECK(bits(*receipt->input.terms.units) == bits(1.0));
        CHECK(cancelled.cause && cancelled.cause->ordinal == receipt->ordinal);
        CHECK(cancelled.ordinal == receipt->ordinal + 1);
        CHECK(h.physical_position().signed_units == 1.0);
        CHECK(h.native_state().kind == NativeLifecycleKind::Running);
        (void)put(h, tx(1.0, "current-nonpositive-group-after"));
        current_reached = true;
    };
    run(current, spec("current-nonpositive-group"), {100.0});
    completed(current);
    CHECK(current_reached);

    TermsHost queued;
    configure(queued);
    queued.beginning = [](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto first = tx(1.0, "queued-nonpositive-group-a");
        first.group = no::Member{63, 1, no::GroupEffect::Reduce};
        auto second = host_open(no::Side::Long, "queued-nonpositive-group-b");
        second.group = no::Member{63, 2, no::GroupEffect::Reduce};
        put(h, first);
        put(h, second);
    };
    run(queued, spec("queued-nonpositive-group"), {100.0});
    completed(queued);
    // expectation corrected: NonpositivePrice -> the same group cancellation as
    // at once, because "when its group has taken all of it, the request ends
    // with CancelReason::Group" (docs/pages/native-engine.md).
    CHECK(events<no::MatchRejectedEvent>(queued).empty());
    const auto receipt = last_event<no::TermsResolvedEvent>(queued);
    const auto cancelled = last_event<no::CancelledEvent>(queued);
    REQUIRE(receipt && receipt->input.terms.units && cancelled && cancelled->cause);
    CHECK(receipt->request().label == "queued-nonpositive-group-b");
    CHECK(bits(receipt->input.terms.resolved_price) == bits(-1.0));
    CHECK(bits(*receipt->input.terms.units) == bits(1.0));
    CHECK(cancelled->handle() == receipt->handle() && cancelled->reason == no::CancelReason::Group);
    CHECK(cancelled->cause->ordinal == receipt->ordinal);
    CHECK(queued.physical_position().signed_units == 1.0);
}

void a_t4b_queued_group_cancellation_is_typed_terminal() {
    TermsHost host;
    no::RequestHandle second;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::Transact};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    host.beginning = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto first = tx(1, "queued-group-a");
        first.group = no::Member{51, 1, no::GroupEffect::Reduce};
        auto deferred = host_open(no::Side::Long, "queued-group-b");
        deferred.group = no::Member{51, 2, no::GroupEffect::Reduce};
        put(h, first);
        second = put(h, deferred);
    };
    run(host, spec("terms-queued-group"), {100});
    completed(host);
    // expectation corrected: two fills -> one fill and a group cancellation,
    // because the first market order takes its unit off the second one of its
    // group (include/pineforge/native_order.hpp, Member), as in
    // version 1.16.0.
    const auto adjustment = last_event<no::DeferredGroupAdjustmentEvent>(host);
    const auto receipt = last_event<no::TermsResolvedEvent>(host);
    const auto cancelled = last_event<no::CancelledEvent>(host);
    REQUIRE(adjustment && receipt && cancelled);
    CHECK(adjustment->recipient == second);
    CHECK(bits(adjustment->pending_after.total) == bits(1.0));
    CHECK(receipt->handle() == second);
    CHECK(cancelled->handle() == second);
    CHECK(cancelled->reason == no::CancelReason::Group);
    REQUIRE(cancelled->cause);
    CHECK(cancelled->cause->ordinal == receipt->ordinal);
    CHECK(cancelled->ordinal == receipt->ordinal + 1);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 1);
    CHECK(accounts(host) == 1);
    CHECK(host.physical_position().signed_units == 1.0);
}

void host_nan_price_is_rejected_without_a_receipt() {
    TermsHost host;
    const double payload = from_bits(0x7ff8000000000001ULL);
    host.resolver = [payload](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{payload, std::nullopt, no::OpeningShape::Transact};
    };
    host.beginning = [](Host& base) { put(static_cast<TermsHost&>(base), tx(1)); };
    run(host, spec("terms-nan"), {100});
    completed(host);
    const auto rejected = last_event<no::MatchRejectedEvent>(host);
    REQUIRE(rejected && rejected->attempted_terms);
    CHECK(rejected->reason == no::MatchRejectReason::NonpositivePrice);
    CHECK(bits(rejected->attempted_terms->resolved_price) == 0x7ff8000000000001ULL);
    CHECK(events<no::TermsResolvedEvent>(host).empty());
    CHECK(host.lots().empty());
}

void a_t11d_host_sized_nan_rows() {
    constexpr std::uint64_t payload_bits = 0x7ff8000000000002ULL;
    const double payload = from_bits(payload_bits);

    TermsHost queued;
    queued.resolver = [payload](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{payload, 1.0, no::OpeningShape::Transact};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    queued.beginning = [](Host& base) {
        put(static_cast<TermsHost&>(base), host_open(no::Side::Long, "nan-host-queued"));
    };
    run(queued, spec("nan-host-queued"), {100.0});
    completed(queued);
    const auto rejected = last_event<no::MatchRejectedEvent>(queued);
    REQUIRE(rejected && rejected->attempted_terms);
    CHECK(rejected->reason == no::MatchRejectReason::NonpositivePrice);
    CHECK(bits(rejected->attempted_terms->resolved_price) == payload_bits);
    REQUIRE(rejected->attempted_terms->units);
    CHECK(bits(*rejected->attempted_terms->units) == bits(1.0));
    CHECK(rejected->attempted_terms->shape == no::OpeningShape::Transact);
    CHECK(events<no::TermsResolvedEvent>(queued).empty());
    CHECK(queued.lots().empty() && queued.rows().empty());

    TermsHost current;
    current.resolver = [payload](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{payload, 1.0, no::OpeningShape::Transact};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool current_reached = false;
    current.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        const auto target = put(h, host_open(no::Side::Long, "nan-host-current"));
        const auto history = h.native_events(0).size();
        const auto preview = h.inspect_current_execution(command(target));
        CHECK(!preview.refusal);
        CHECK(preview.settlement_readiness == execution::Status::InvalidPrice);
        CHECK(h.native_events(0).size() == history);
        CHECK(events<no::TermsResolvedEvent>(h).empty());
        bool threw = false;
        try {
            (void)h.execute_current(command(target));
        } catch (const std::runtime_error& error) {
            threw = std::string(error.what()) == "native current execution failed";
        }
        CHECK(threw);
        CHECK(h.native_state().kind == NativeLifecycleKind::Failed);
        CHECK(h.native_state().failure.code == NativeFailureCode::SettlementFailure);
        CHECK(events<no::TermsResolvedEvent>(h).empty());
        CHECK(h.lots().empty() && h.rows().empty());
        current_reached = true;
    };
    run(current, spec("nan-host-current"), {100.0});
    CHECK(current_reached);
}

void host_price_cannot_breach_active_limit() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price + 1.0, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    host.beginning = [](Host& base) {
        auto request = tx(1);
        request.trigger = no::Limit{100.0};
        put(static_cast<TermsHost&>(base), request);
    };
    run(host, spec("terms-limit-fence"), {100});
    completed(host);
    const auto rejected = last_event<no::MatchRejectedEvent>(host);
    REQUIRE(rejected && rejected->attempted_terms);
    CHECK(rejected->reason == no::MatchRejectReason::InvalidTerms);
    CHECK(rejected->attempted_terms->resolved_price == 101.0);
    CHECK(events<no::TermsResolvedEvent>(host).empty());
}

// The first fill takes one step off the second opening. That one fits the step
// counter but still absorbs the step, as it absorbs the first lot when the
// balance is reported.
void a_t4d_authenticated_absorbed_deduction() {
    // expectation corrected: 0.1 and 1e16 -> one step and 2^28, because
    // 1e16 exceeds the count before binding. At 2^28 half an ulp is 2^-25,
    // and below it 2^-26, so 2^28 - 1e-8 is 2^28 again.
    constexpr double first = 1e-8;
    constexpr double large = 0x1p28;
    static_assert(large + first == large && large - first == large);
    auto configure_terms = [large](TermsHost& host) {
        host.resolver = [large](const NativeExecutionTermsFacts& facts) {
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
                return no::ExecutionTerms{facts.default_resolved_price, large,
                                           no::OpeningShape::Transact};
            }
            return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                       no::OpeningShape::Transact};
        };
    };

    TermsHost queued;
    configure_terms(queued);
    no::RequestHandle queued_b;
    queued.beginning = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto a = tx(first, "queued-a");
        a.group = no::Member{41, 1, no::GroupEffect::Reduce};
        auto b = host_open(no::Side::Long, "queued-b");
        b.group = no::Member{41, 2, no::GroupEffect::Reduce};
        put(h, a);
        queued_b = put(h, b);
    };
    run(queued, spec("terms-numeric-queued"), {100});
    completed(queued);
    // expectation corrected: nothing pending -> one step pending, because the
    // first market order lowers the second one of its group
    // (include/pineforge/native_order.hpp, Member), as in
    // version 1.16.0.
    const auto deferred = last_event<no::DeferredGroupAdjustmentEvent>(queued);
    REQUIRE(deferred);
    CHECK(deferred->recipient == queued_b);
    CHECK(bits(deferred->pending_after.total) == bits(first));
    CHECK(events<no::CancelledEvent>(queued).empty());
    // expectation corrected: the second order refused -> traded, here and below, because the
    // lots are added up as counts, which have room for both (docs/native-settlement.md,
    // "Physical lots and quantities").
    CHECK(events<no::MatchRejectedEvent>(queued).empty());
    CHECK(queued.lots().size() == 2);
    CHECK(bits(queued.physical_position().signed_units) == bits(large));
    const auto resolved = last_event<no::TermsResolvedEvent>(queued);
    REQUIRE(resolved);
    CHECK(resolved->definition && resolved->definition->handle == queued_b);
    CHECK(bits(resolved->pending_total) == bits(first));
    CHECK(resolved->prior_adjustment_ids.size() == 1);
    CHECK(resolved->effective_deduction == 0.0);
    CHECK(std::get<no::RemainingProjectionUnits>(resolved->remaining_after).q == large);
    CHECK(events<no::ExecutionAppliedEvent>(queued).size() == 2);
    CHECK(accounts(queued) == 2);

    // The current preview answers without throwing, and execution follows the
    // same absorption.
    TermsHost current;
    configure_terms(current);
    bool reached = false;
    current.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto a = tx(first, "current-a");
        a.group = no::Member{42, 1, no::GroupEffect::Reduce};
        auto b = host_open(no::Side::Long, "current-b");
        b.group = no::Member{42, 2, no::GroupEffect::Reduce};
        const auto a_target = put(h, a);
        const auto b_target = put(h, b);
        const auto first_fill = apply(h, a_target);
        CHECK(bits(first_fill.opened_units) == bits(first));
        // expectation corrected: nothing pending -> one step pending, for the
        // same reason as in the queued run.
        const auto pending = last_event<no::DeferredGroupAdjustmentEvent>(h);
        REQUIRE(pending);
        CHECK(pending->recipient == b_target);
        CHECK(bits(pending->pending_after.total) == bits(first));
        const auto hash = h.native_continuation_hash();
        bool preview_threw = false;
        try {
            (void)h.inspect_current_execution(command(b_target));
        } catch (const std::exception&) {
            preview_threw = true;
        }
        CHECK(!preview_threw);
        CHECK(h.native_state().kind == NativeLifecycleKind::Running);
        CHECK(h.native_continuation_hash() == hash);
        CHECK(h.validator_calls == 1);
        bool execute_threw = false;
        bool traded = false;
        try {
            const auto result = h.execute_current(command(b_target));
            const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&result);
            traded = fill && bits(fill->opened_units) == bits(large);
        } catch (const std::exception&) {
            execute_threw = true;
        }
        CHECK(!execute_threw);
        CHECK(traded);
        CHECK(h.native_state().kind == NativeLifecycleKind::Running);
        const auto terms = last_event<no::TermsResolvedEvent>(h);
        REQUIRE(terms);
        CHECK(terms->handle() == b_target);
        CHECK(terms->prior_adjustment_ids.size() == 1);
        CHECK(bits(terms->pending_total) == bits(first) && terms->effective_deduction == 0.0);
        CHECK(events<no::CancelledEvent>(h).empty());
        CHECK(h.lots().size() == 2);
        CHECK(bits(h.physical_position().signed_units) == bits(large));
        CHECK(std::get<no::RemainingProjectionUnits>(terms->remaining_after).q == large);
        CHECK(h.validator_calls == 2);
        reached = true;
    };
    run(current, spec("terms-numeric-current"), {100});
    CHECK(reached);
    completed(current);
}

void a_t5_terms_rejections_retain_attempted_terms() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        const auto& label = facts.definition->request.label;
        if (label == "unresolved") return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                                                no::OpeningShape::Transact};
        if (label == "negative") return no::ExecutionTerms{facts.default_resolved_price, -1.0,
                                                              no::OpeningShape::Transact};
        if (label == "nan-units") return no::ExecutionTerms{facts.default_resolved_price,
            from_bits(0x7ff8000000000002ULL), no::OpeningShape::Transact};
        if (label == "off-grid") return no::ExecutionTerms{facts.default_resolved_price, 0.3,
                                                              no::OpeningShape::Transact};
        if (label == "explicit-units") return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                                                    no::OpeningShape::Transact};
        if (label == "explicit-shape") return no::ExecutionTerms{facts.default_resolved_price,
                                                                    std::nullopt,
                                                                    no::OpeningShape::ReverseTo};
        if (label == "limit-breach") return no::ExecutionTerms{101.0, std::nullopt,
                                                                  no::OpeningShape::Transact};
        if (label == "no-opposite") return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                                                 no::OpeningShape::ReverseTo};
        if (label == "bad-close-shape") return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                                                     no::OpeningShape::CloseOpposite};
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    host.beginning = [](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        put(h, host_open(no::Side::Long, "unresolved"));
        put(h, host_open(no::Side::Long, "negative"));
        put(h, host_open(no::Side::Long, "nan-units"));
        put(h, host_open(no::Side::Long, "off-grid"));
        put(h, tx(1, "explicit-units"));
        put(h, tx(1, "explicit-shape"));
        auto limit = tx(1, "limit-breach");
        limit.trigger = no::Limit{100};
        put(h, limit);
        put(h, host_open(no::Side::Long, "no-opposite"));
    };
    auto configuration = spec("terms-rejections");
    configuration.quantity_grid = 0.5;
    run(host, configuration, {100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    CHECK(rejected.size() == 8);
    for (const auto& event : rejected) {
        CHECK(event.attempted_terms.has_value());
        REQUIRE(event.attempted_terms);
        if (event.request().label == "unresolved") {
            CHECK(event.reason == no::MatchRejectReason::TermsUnresolved);
        } else if (event.request().label == "no-opposite") {
            CHECK(event.reason == no::MatchRejectReason::NoOppositeExposure);
        } else {
            CHECK(event.reason == no::MatchRejectReason::InvalidTerms);
        }
    }
    CHECK(host.lots().empty());
    CHECK(events<no::TermsResolvedEvent>(host).empty());

    TermsHost close_shape;
    close_shape.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (facts.definition->request.label == "bad-close-shape") {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::CloseOpposite};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    close_shape.beginning = [](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        put(h, tx(1, "seed"));
        put(h, host_close("bad-close-shape"));
    };
    run(close_shape, spec("terms-close-shape"), {100});
    completed(close_shape);
    const auto close_rejected = last_event<no::MatchRejectedEvent>(close_shape);
    REQUIRE(close_rejected && close_rejected->attempted_terms);
    CHECK(close_rejected->request().label == "bad-close-shape");
    CHECK(close_rejected->reason == no::MatchRejectReason::InvalidTerms);
}

void explicit_reduction_grid_policy_both_ways() {
    struct Summary {
        double position = 0.0;
        std::vector<no::ExecutionAppliedEvent> applied;
        std::vector<no::MatchRejectedEvent> rejected;
    };
    const auto run_case = [](no::ExecutionGridPolicy policy, double units,
                             const char* key) {
        TermsHost host;
        host.resolver = [policy, units](const NativeExecutionTermsFacts& facts) {
            if (facts.definition->request.label == "half-close") {
                no::ExecutionTerms terms{facts.default_resolved_price, units,
                                         no::OpeningShape::Transact};
                terms.grid_policy = policy;
                return terms;
            }
            return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                      no::OpeningShape::Transact};
        };
        host.beginning = [](Host& base) {
            auto& current = static_cast<TermsHost&>(base);
            put(current, tx(1.0, "seed"));
            put(current, host_close("half-close"));
        };
        auto configuration = spec(key);
        configuration.quantity_grid = 1.0;
        run(host, configuration, {100.0});
        completed(host);
        return Summary{host.physical_position().signed_units,
                       events<no::ExecutionAppliedEvent>(host),
                       events<no::MatchRejectedEvent>(host)};
    };

    const auto explicit_units = run_case(
        no::ExecutionGridPolicy::ExplicitUnits, 0.5, "terms-explicit-units-grid");
    CHECK(bits(explicit_units.position) == bits(0.5));
    REQUIRE(explicit_units.applied.size() == 2);
    CHECK(explicit_units.applied.back().request().label == "half-close");
    CHECK(bits(explicit_units.applied.back().closed_units) == bits(0.5));
    CHECK(explicit_units.rejected.empty());

    const auto snap_to_grid = run_case(
        no::ExecutionGridPolicy::SnapToGrid, 0.5, "terms-snap-to-grid");
    CHECK(bits(snap_to_grid.position) == bits(1.0));
    REQUIRE(snap_to_grid.rejected.size() == 1);
    CHECK(snap_to_grid.rejected.front().request().label == "half-close");
    CHECK(snap_to_grid.rejected.front().reason == no::MatchRejectReason::InvalidTerms);
    REQUIRE(snap_to_grid.rejected.front().attempted_terms);
    CHECK(snap_to_grid.rejected.front().attempted_terms->grid_policy
          == no::ExecutionGridPolicy::SnapToGrid);

    const auto over_exposure = run_case(
        no::ExecutionGridPolicy::ExplicitUnits, 1.5, "terms-explicit-over-exposure");
    CHECK(bits(over_exposure.position) == bits(1.0));
    REQUIRE(over_exposure.rejected.size() == 1);
    CHECK(over_exposure.rejected.front().reason == no::MatchRejectReason::InvalidTerms);
}

void whole_book_with_tiny_first_lot() {
    // One book unit, then 2^28 + 1/2. At 2^28 half an ulp is 2^-25,
    // so adding or subtracting 1e-8 leaves either request unchanged.
    constexpr double first = 1e-8;
    constexpr double second = 0x1p28 + 0.5;
    for (const bool all : {false, true}) {
        TermsHost host;
        host.resolver = [all](const NativeExecutionTermsFacts& facts) {
            no::ExecutionTerms terms{facts.default_resolved_price, all ? first + second : second - 0.25};
            terms.grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
            return terms;
        };
        host.calculation = [&](Host& h) {
            h.seed(first, 100, 41);
            host.append_absorbed_lot(second, 100, 42);
            const auto close = put(h, host_close(all ? "whole" : "part"));
            const auto preview = h.inspect_current_execution(command(close));
            CHECK(preview.settlement_readiness == execution::Status::Applied);
            const double closed = apply(h, close).closed_units;
            REQUIRE(h.rows().size() == 2);
            CHECK(h.rows()[0].qty == first && h.rows()[1].qty == closed);
            if (all) {
                // The reported total ends in 1/2 but covers both FIFO lots:
                // take 1 + 26,843,545,650,000,000 book units, leaving zero.
                CHECK(closed == second);
                CHECK(h.lots().empty());
                return;
            }
            // A quarter short of the total, between unit steps.
            // expectation corrected: refused -> 1 + 26,843,545,624,999,999 book units closed, because
            // the lots are added up as counts, and a close that ends with no lot "ends inside the
            // lot, at a whole unit" (docs/native-settlement.md, "Physical lots and quantities").
            CHECK(closed == second - 0.25);
            REQUIRE(h.lots().size() == 1);
            CHECK(h.lots().front().qty == 0.25000001);
        };
        auto setup = spec(all ? "tiny-first-lot" : "tiny-first-lot-part");
        setup.quantity_grid = 1;
        run(host, setup, {100});
        completed(host);
    }
}

void a_t10_callback_exception_mapping() {
    TermsHost queued;
    queued.resolver = [](const NativeExecutionTermsFacts&) -> no::ExecutionTerms {
        throw std::runtime_error("queued resolver exception");
    };
    queued.beginning = [](Host& base) { put(static_cast<TermsHost&>(base), tx(1)); };
    run(queued, spec("terms-callback-queued"), {100});
    CHECK(queued.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(queued.native_state().failure.code == NativeFailureCode::CallbackException);
    CHECK(queued.rows().empty() && queued.lots().empty());

    TermsHost current;
    current.resolver = [](const NativeExecutionTermsFacts&) -> no::ExecutionTerms {
        throw std::runtime_error("current resolver exception");
    };
    bool reached = false;
    current.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        const auto target = put(h, tx(1));
        bool threw = false;
        try {
            (void)h.execute_current(command(target));
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw);
        CHECK(h.native_state().failure.code == NativeFailureCode::CallbackException);
        CHECK(h.rows().empty() && h.lots().empty());
        reached = true;
    };
    run(current, spec("terms-callback-current"), {100});
    CHECK(reached);
}

void a_t7_scope_facts_and_flat_close_shortcut() {
    TermsHost host;
    std::vector<NativeExecutionTermsFacts> close_facts;
    host.resolver = [&](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            close_facts.push_back(facts);
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::Transact};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        const auto opening = put(h, tx(3, "scope-opening"));
        (void)apply(h, opening);
        const auto book = put(h, host_close("book-close"));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(h.execute_current(command(book))));
        REQUIRE(!close_facts.empty());
        CHECK(std::holds_alternative<execution::Book>(close_facts.back().scope));
        CHECK(close_facts.back().scope_exposure_units == 3.0);
        CHECK(close_facts.back().opposite_book_units == 3.0);

        auto child = host_close("opening-close");
        child.owner = no::BindOpening{opening, h.cycle()};
        const auto child_handle = put(h, child);
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(
            h.execute_current(command(child_handle))));
        REQUIRE(close_facts.size() >= 2);
        CHECK(std::holds_alternative<execution::OpeningExposure>(close_facts.back().scope));
        CHECK(close_facts.back().scope_exposure_units == 2.0);
        reached = true;
    };
    run(host, spec("terms-scope"), {100});
    completed(host);
    CHECK(reached);

    TermsHost selected;
    std::optional<NativeExecutionTermsFacts> selected_facts;
    no::RequestHandle selected_opening_b;
    selected.resolver = [&](const NativeExecutionTermsFacts& facts) {
        if (facts.definition->request.label == "selected-host-close") {
            selected_facts = facts;
            return no::ExecutionTerms{facts.default_resolved_price, facts.scope_exposure_units,
                                       no::OpeningShape::Transact};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool selected_reached = false;
    selected.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        const auto opening_a = put(h, tx(1.0, "selected-opening-a"));
        (void)apply(h, opening_a);
        selected_opening_b = put(h, tx(1.0, "selected-opening-b"));
        (void)apply(h, selected_opening_b);
        auto request = host_close("selected-host-close");
        request.owner = no::BindOpenings{{opening_a, selected_opening_b}, h.cycle()};
        const auto target = put(h, request);
        // Bind while both members are live, then externally retire the first
        // one before the selected HostSized close observes its cohort.
        (void)apply(h, put(h, reduce(1.0, "selected-retire-a")));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(
            h.execute_current(command(target))));
        selected_reached = true;
    };
    run(selected, spec("terms-selected-scope"), {100.0});
    completed(selected);
    CHECK(selected_reached);
    REQUIRE(selected_facts);
    REQUIRE(std::holds_alternative<no::SelectedExposure>(selected_facts->scope));
    const auto& scope = std::get<no::SelectedExposure>(selected_facts->scope);
    REQUIRE(scope.incarnations.size() == 1);
    CHECK(scope.incarnations.front() == selected_opening_b.incarnation);
    CHECK(bits(selected_facts->scope_exposure_units) == bits(1.0));
    CHECK(bits(selected_facts->position.signed_units) == bits(1.0));
    CHECK(selected.physical_position().signed_units == 0.0);

    TermsHost flat;
    bool resolver_called = false;
    flat.resolver = [&](const NativeExecutionTermsFacts& facts) {
        resolver_called = true;
        return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                   no::OpeningShape::Transact};
    };
    bool flat_reached = false;
    flat.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        const auto target = put(h, host_close("flat-close"));
        const auto preview = h.inspect_current_execution(command(target));
        CHECK(!preview.refusal && preview.settlement_readiness == execution::Status::NoEffect);
        CHECK(!resolver_called);
        const auto result = h.execute_current(command(target));
        CHECK(std::holds_alternative<no::NoEffectEvent>(result));
        CHECK(!resolver_called);
        flat_reached = true;
    };
    run(flat, spec("terms-flat-close"), {100});
    completed(flat);
    CHECK(flat_reached);
}

void a_t8b_explicit_equivalent_allowance_and_t8c_identity_control() {
    auto run_one = [](bool host_sized) {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
                const auto units = std::holds_alternative<no::RemainingDeferred>(facts.remaining)
                    ? std::optional<double>{1.0} : std::optional<double>{};
                return no::ExecutionTerms{facts.default_resolved_price, units,
                                           no::OpeningShape::Transact};
            }
            return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                       no::OpeningShape::Transact};
        };
        host.beginning = [host_sized](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            auto request = host_sized ? host_open(no::Side::Long, "host") : tx(1, "explicit");
            put(h, request);
            put(h, request);
        };
        run(host, spec(host_sized ? "terms-allowance-host" : "terms-allowance-explicit"),
            {100, 100});
        completed(host);
        return events<no::ExecutionAppliedEvent>(host);
    };
    const auto explicit_rows = run_one(false);
    const auto host_rows = run_one(true);
    REQUIRE(explicit_rows.size() == 2 && host_rows.size() == 2);
    for (std::size_t i = 0; i < 2; ++i) {
        CHECK(explicit_rows[i].allowance_before.index() == host_rows[i].allowance_before.index());
        CHECK(explicit_rows[i].allowance_after.index() == host_rows[i].allowance_after.index());
        CHECK(explicit_rows[i].filled_working == host_rows[i].filled_working);
    }
}

void a_t11b_queued_notification_uses_final_terms_price() {
    TermsHost host;
    auto configuration = spec("terms-anchor");
    configuration.price_tick = 0.1;
    configuration.slippage_ticks = 1;
    bool observed = false;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (facts.definition->request.label == "anchor") {
            return no::ExecutionTerms{101.0, std::nullopt, no::OpeningShape::Transact};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    host.beginning = [](Host& base) {
        auto request = tx(-1, "anchor");
        request.trigger = no::Limit{100.0};
        put(static_cast<TermsHost&>(base), request);
    };
    host.notification = [&](Host& base, const no::ExecutionAppliedEvent& event) {
        auto& h = static_cast<TermsHost&>(base);
        if (event.request().label != "anchor") return;
        const auto point = h.current_execution_point();
        REQUIRE(point);
        CHECK(point->quote_kind == NativeCurrentQuoteKind::ExecutionAnchor);
        CHECK(point->price == 101.0);
        CHECK(point->quote_origin_ordinal == event.ordinal);
        const auto close = put(h, reduce(1, "anchor-close"));
        const auto result = h.execute_current(command(close));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(result));
        const auto& applied = std::get<no::ExecutionAppliedEvent>(result);
        CHECK(applied.raw_price == 101.0);
        // expectation corrected: 1011 * 0.1 -> 101.1, because without a grid the tick of slippage comes on top of
        // the price, 101 + 0.1 (docs/pages/native-engine.md, "Price grid"), as in 1.16.0.
        CHECK(applied.resolved_price == 101.1);
        observed = true;
    };
    run(host, configuration, {100});
    completed(host);
    CHECK(observed);
    CHECK(host.physical_position().signed_units == 0.0);
}

void a_t11_identity_infinity_and_nan_attempts() {
    for (const double sign : {1.0, -1.0}) {
        TermsHost host;
        auto configuration = spec(sign > 0 ? "terms-inf-buy" : "terms-inf-sell");
        configuration.price_tick = std::numeric_limits<double>::max();
        configuration.slippage_ticks = 2;
        host.beginning = [sign](Host& base) {
            auto request = tx(sign, sign > 0 ? "inf-buy" : "inf-sell");
            request.trigger = no::Limit{100.0};
            put(static_cast<TermsHost&>(base), request);
        };
        run(host, configuration, {100});
        completed(host);
        const auto rejected = last_event<no::MatchRejectedEvent>(host);
        REQUIRE(rejected);
        CHECK(rejected->reason == no::MatchRejectReason::NonpositivePrice);
        CHECK(!rejected->attempted_terms);
        CHECK(events<no::TermsResolvedEvent>(host).empty());
    }
}

// Enter through the same book as the close. Only the host-sized orders
// supply terms to the price and trigger comparisons.
struct CandidateHost final : TermsHost {
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        if (std::holds_alternative<no::Transact>(facts.definition->request.intent))
            return {facts.default_resolved_price, std::nullopt, no::OpeningShape::Transact};
        return TermsHost::resolve_execution_terms(facts);
    }
};

void a_t6_matcher_price_kind_all_ten_cases() {
    auto collect = [](const char* key, no::Request request, std::vector<Bar> bars) {
        CandidateHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::Transact};
        };
        host.beginning = [request = std::move(request)](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (std::get<no::HostSized>(request.intent).kind == no::HostSizedKind::Close)
                put(h, tx(1, "entry"));
            put(h, request);
        };
        REQUIRE(host.configure_native(spec(key)).status == NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()));
        completed(host);
        return host.resolved_facts;
    };

    auto limit = host_open(no::Side::Short, "limit-cross");
    limit.trigger = no::Limit{100.0};
    const auto crossed_limit = collect("terms-limit-cross", limit,
        {Bar{99, 101, 99, 101, 1, T}});
    REQUIRE(crossed_limit.size() == 1);
    CHECK(crossed_limit[0].price_kind == no::NativeCandidatePriceKind::TriggerLevel);
    REQUIRE(crossed_limit[0].trigger_level);
    CHECK(bits(crossed_limit[0].raw_price) == bits(100.0));
    CHECK(bits(*crossed_limit[0].trigger_level) == bits(100.0));

    auto gap_limit = host_open(no::Side::Short, "limit-gap");
    gap_limit.trigger = no::Limit{100.0};
    const auto gap = collect("terms-limit-gap", gap_limit,
        {Bar{101, 101, 101, 101, 1, T}});
    REQUIRE(gap.size() == 1);
    CHECK(gap[0].price_kind == no::NativeCandidatePriceKind::PointPrice);
    CHECK(bits(gap[0].raw_price) == bits(101.0));
    REQUIRE(gap[0].trigger_level);
    CHECK(bits(*gap[0].trigger_level) == bits(100.0));

    auto exact_gap = host_open(no::Side::Short, "limit-exact-gap");
    exact_gap.trigger = no::Limit{100.0};
    const auto exact = collect("terms-limit-exact-gap", exact_gap,
        {Bar{100, 100, 100, 100, 1, T}});
    REQUIRE(exact.size() == 1);
    CHECK(exact[0].price_kind == no::NativeCandidatePriceKind::PointPrice);
    CHECK(bits(exact[0].raw_price) == bits(100.0));
    REQUIRE(exact[0].trigger_level);
    CHECK(bits(*exact[0].trigger_level) == bits(100.0));

    auto stop = host_open(no::Side::Long, "stop-cross");
    stop.trigger = no::Stop{100.0};
    const auto crossed_stop = collect("terms-stop-cross", stop,
        {Bar{99, 101, 99, 101, 1, T}});
    REQUIRE(crossed_stop.size() == 1);
    CHECK(crossed_stop[0].price_kind == no::NativeCandidatePriceKind::TriggerLevel);
    REQUIRE(crossed_stop[0].trigger_level);
    CHECK(bits(crossed_stop[0].raw_price) == bits(100.0));
    CHECK(bits(*crossed_stop[0].trigger_level) == bits(100.0));

    auto stop_gap = host_open(no::Side::Long, "stop-gap");
    stop_gap.trigger = no::Stop{100.0};
    const auto gap_stop = collect("terms-stop-gap", stop_gap,
        {Bar{101, 101, 101, 101, 1, T}});
    REQUIRE(gap_stop.size() == 1);
    CHECK(gap_stop[0].price_kind == no::NativeCandidatePriceKind::PointPrice);
    CHECK(bits(gap_stop[0].raw_price) == bits(101.0));
    REQUIRE(gap_stop[0].trigger_level);
    CHECK(bits(*gap_stop[0].trigger_level) == bits(100.0));

    auto trail = host_close("trail-cross");
    trail.trigger = no::Trail{1.0, std::nullopt};
    const auto crossed_trail = collect("terms-trail-cross", trail,
        {Bar{101, 101, 99, 99, 1, T}});
    REQUIRE(crossed_trail.size() == 1);
    CHECK(crossed_trail[0].price_kind == no::NativeCandidatePriceKind::TriggerLevel);
    REQUIRE(crossed_trail[0].trigger_level);
    CHECK(bits(crossed_trail[0].raw_price) == bits(100.0));
    CHECK(bits(*crossed_trail[0].trigger_level) == bits(100.0));

    auto gap_trail = host_close("trail-gap");
    gap_trail.trigger = no::Trail{1.0, std::nullopt};
    const auto trailed_gap = collect("terms-trail-gap", gap_trail,
        {Bar{101, 101, 101, 101, 1, T}, Bar{99, 99, 99, 99, 1, T + 60000}});
    REQUIRE(trailed_gap.size() == 1);
    CHECK(trailed_gap[0].price_kind == no::NativeCandidatePriceKind::PointPrice);
    REQUIRE(trailed_gap[0].trigger_level);
    CHECK(bits(trailed_gap[0].raw_price) == bits(99.0));
    CHECK(bits(*trailed_gap[0].trigger_level) == bits(100.0));

    auto stop_limit = host_open(no::Side::Long, "stop-limit-inside");
    stop_limit.trigger = no::StopLimit{100.0, 101.0};
    const auto inside_stop_limit = collect("terms-stop-limit-inside", stop_limit,
        {Bar{100, 100, 100, 100, 1, T}});
    REQUIRE(inside_stop_limit.size() == 1);
    CHECK(inside_stop_limit[0].price_kind == no::NativeCandidatePriceKind::PointPrice);
    REQUIRE(inside_stop_limit[0].trigger_level);
    CHECK(bits(inside_stop_limit[0].raw_price) == bits(100.0));
    CHECK(bits(*inside_stop_limit[0].trigger_level) == bits(101.0));

    const auto market = collect("terms-market", host_open(no::Side::Long, "market"),
        {Bar{100, 100, 100, 100, 1, T}});
    REQUIRE(market.size() == 1);
    CHECK(market[0].price_kind == no::NativeCandidatePriceKind::PointPrice);
    CHECK(!market[0].trigger_level);
}

void a_t6c_stop_trail_and_stop_limit_sibling_origins() {
    auto identity_terms = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                   no::OpeningShape::Transact};
    };

    TermsHost stops;
    stops.resolver = identity_terms;
    stops.beginning = [](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto first = host_open(no::Side::Long, "stop-sibling-first");
        first.trigger = no::Stop{100.0};
        auto second = host_open(no::Side::Long, "stop-sibling-second");
        second.trigger = no::Stop{100.0};
        put(h, first);
        put(h, second);
    };
    const Bar stop_bar{99.0, 101.0, 99.0, 101.0, 1.0, T};
    REQUIRE(stops.configure_native(spec("terms-stop-siblings")).status == NativeSetupStatus::Applied);
    stops.run(&stop_bar, 1);
    completed(stops);
    const auto* stop_first = facts_for(stops, "stop-sibling-first");
    const auto* stop_second = facts_for(stops, "stop-sibling-second");
    REQUIRE(stop_first && stop_second);
    CHECK(std::holds_alternative<no::StopActive>(stop_first->trigger_state));
    CHECK(std::holds_alternative<no::StopActive>(stop_second->trigger_state));
    check_trigger_origin(*stop_first, no::NativeCandidatePriceKind::TriggerLevel,
                         100.0, 100.0, 0.5);
    check_trigger_origin(*stop_second, no::NativeCandidatePriceKind::TriggerLevel,
                         100.0, 100.0, 0.5);
    const auto stop_receipts = events<no::TermsResolvedEvent>(stops);
    REQUIRE(stop_receipts.size() == 2);
    CHECK(stop_receipts[0].request().label == "stop-sibling-first");
    CHECK(stop_receipts[1].request().label == "stop-sibling-second");
    for (const auto& receipt : stop_receipts) {
        CHECK(receipt.input.price_kind == no::NativeCandidatePriceKind::TriggerLevel);
        CHECK(bits(receipt.input.raw_price) == bits(100.0));
        CHECK(bits(receipt.cursor.t) == bits(0.5));
    }
    std::vector<no::ActivatedEvent> stop_activations;
    for (const auto& event : events<no::ActivatedEvent>(stops)) {
        if (event.kind == no::ActivationKind::Stop) stop_activations.push_back(event);
    }
    REQUIRE(stop_activations.size() == 2);
    CHECK(stop_activations[0].definition->request.label == "stop-sibling-first");
    CHECK(stop_activations[1].definition->request.label == "stop-sibling-second");
    CHECK(stop_activations[0].ordinal < stop_receipts[0].ordinal);
    CHECK(stop_receipts[0].ordinal < stop_activations[1].ordinal);
    CHECK(stop_activations[1].ordinal < stop_receipts[1].ordinal);

    CandidateHost trails;
    trails.resolver = identity_terms;
    trails.beginning = [](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        put(h, tx(2, "entry"));
        auto first = host_close("trail-sibling-first");
        first.trigger = no::Trail{1.0, std::nullopt};
        auto second = host_close("trail-sibling-second");
        second.trigger = no::Trail{1.0, std::nullopt};
        put(h, first);
        put(h, second);
    };
    const Bar trail_bar{101.0, 101.0, 99.0, 99.0, 1.0, T};
    REQUIRE(trails.configure_native(spec("terms-trail-siblings")).status == NativeSetupStatus::Applied);
    trails.run(&trail_bar, 1);
    completed(trails);
    const auto* trail_first = facts_for(trails, "trail-sibling-first");
    const auto* trail_second = facts_for(trails, "trail-sibling-second");
    REQUIRE(trail_first && trail_second);
    CHECK(std::holds_alternative<no::TrailActive>(trail_first->trigger_state));
    CHECK(std::holds_alternative<no::TrailActive>(trail_second->trigger_state));
    check_trigger_origin(*trail_first, no::NativeCandidatePriceKind::TriggerLevel,
                         100.0, 100.0, 0.5);
    check_trigger_origin(*trail_second, no::NativeCandidatePriceKind::TriggerLevel,
                         100.0, 100.0, 0.5);
    const auto trail_receipts = events<no::TermsResolvedEvent>(trails);
    REQUIRE(trail_receipts.size() == 2);
    CHECK(trail_receipts[0].request().label == "trail-sibling-first");
    CHECK(trail_receipts[1].request().label == "trail-sibling-second");
    std::vector<no::ActivatedEvent> trail_activations;
    for (const auto& event : events<no::ActivatedEvent>(trails)) {
        if (event.kind == no::ActivationKind::TrailTrigger) trail_activations.push_back(event);
    }
    REQUIRE(trail_activations.size() == 2);
    CHECK(trail_activations[0].definition->request.label == "trail-sibling-first");
    CHECK(trail_activations[1].definition->request.label == "trail-sibling-second");
    CHECK(trail_activations[0].ordinal < trail_receipts[0].ordinal);
    CHECK(trail_receipts[0].ordinal < trail_activations[1].ordinal);
    CHECK(trail_activations[1].ordinal < trail_receipts[1].ordinal);
    for (const auto& receipt : trail_receipts) {
        CHECK(receipt.input.price_kind == no::NativeCandidatePriceKind::TriggerLevel);
        CHECK(bits(receipt.input.raw_price) == bits(100.0));
        CHECK(bits(receipt.cursor.t) == bits(0.5));
    }

    TermsHost stop_limits;
    stop_limits.resolver = identity_terms;
    stop_limits.beginning = [](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto first = host_open(no::Side::Long, "stop-limit-sibling-first");
        first.trigger = no::StopLimit{100.0, 99.0};
        auto second = host_open(no::Side::Long, "stop-limit-sibling-second");
        second.trigger = no::StopLimit{100.0, 99.0};
        put(h, first);
        put(h, second);
    };
    const std::vector<Bar> stop_limit_bars{
        Bar{99.0, 101.0, 99.0, 101.0, 1.0, T},
        Bar{101.0, 101.0, 98.0, 98.0, 1.0, T + 60000},
    };
    REQUIRE(stop_limits.configure_native(spec("terms-stop-limit-siblings")).status
            == NativeSetupStatus::Applied);
    stop_limits.run(stop_limit_bars.data(), static_cast<int>(stop_limit_bars.size()));
    completed(stop_limits);
    const auto* stop_limit_first = facts_for(stop_limits, "stop-limit-sibling-first");
    const auto* stop_limit_second = facts_for(stop_limits, "stop-limit-sibling-second");
    REQUIRE(stop_limit_first && stop_limit_second);
    CHECK(std::holds_alternative<no::StopLimitLive>(stop_limit_first->trigger_state));
    CHECK(std::holds_alternative<no::StopLimitLive>(stop_limit_second->trigger_state));
    CHECK(stop_limit_first->price_kind == no::NativeCandidatePriceKind::TriggerLevel);
    CHECK(stop_limit_second->price_kind == no::NativeCandidatePriceKind::TriggerLevel);
    REQUIRE(stop_limit_first->trigger_level && stop_limit_second->trigger_level);
    CHECK(bits(stop_limit_first->raw_price) == bits(99.0));
    CHECK(bits(stop_limit_second->raw_price) == bits(99.0));
    CHECK(bits(*stop_limit_first->trigger_level) == bits(99.0));
    CHECK(bits(*stop_limit_second->trigger_level) == bits(99.0));
    CHECK(bits(stop_limit_first->cursor.t) == bits(stop_limit_second->cursor.t));
    CHECK(bits(stop_limit_first->cursor.t) == bits(2.0 / 3.0));
    const auto stop_limit_receipts = events<no::TermsResolvedEvent>(stop_limits);
    REQUIRE(stop_limit_receipts.size() == 2);
    CHECK(stop_limit_receipts[0].request().label == "stop-limit-sibling-first");
    CHECK(stop_limit_receipts[1].request().label == "stop-limit-sibling-second");
    for (const auto& receipt : stop_limit_receipts) {
        CHECK(receipt.input.price_kind == no::NativeCandidatePriceKind::TriggerLevel);
        CHECK(bits(receipt.input.raw_price) == bits(99.0));
        CHECK(bits(receipt.cursor.t) == bits(stop_limit_first->cursor.t));
    }
    std::vector<no::ActivatedEvent> stop_limit_activations;
    for (const auto& event : events<no::ActivatedEvent>(stop_limits)) {
        if (event.kind == no::ActivationKind::StopLimit) stop_limit_activations.push_back(event);
    }
    REQUIRE(stop_limit_activations.size() == 2);
    CHECK(stop_limit_activations[0].definition->request.label == "stop-limit-sibling-first");
    CHECK(stop_limit_activations[1].definition->request.label == "stop-limit-sibling-second");
    CHECK(stop_limit_activations[1].ordinal < stop_limit_receipts[0].ordinal);
    CHECK(stop_limit_receipts[0].ordinal < stop_limit_receipts[1].ordinal);
}

void a_t15_price_boundary_and_a_t16_flat_preview() {
    TermsHost current;
    current.resolver = [](const NativeExecutionTermsFacts& facts) {
        const auto& label = facts.definition->request.label;
        if (label == "pure-close" || label == "would-open") {
            return no::ExecutionTerms{0.0, std::nullopt, no::OpeningShape::Transact};
        }
        if (label == "host-pure-close") {
            return no::ExecutionTerms{0.0, facts.opposite_book_units,
                                       no::OpeningShape::CloseOpposite};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool reached = false;
    current.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        (void)apply(h, put(h, tx(1, "seed-close")));
        const auto pure = put(h, reduce(1, "pure-close"));
        const auto pure_result = h.execute_current(command(pure));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(pure_result));
        CHECK(std::get<no::ExecutionAppliedEvent>(pure_result).resolved_price == 0.0);
        CHECK(h.physical_position().signed_units == 0.0);

        (void)apply(h, put(h, tx(1, "seed-host-close")));
        const auto host_close = put(h, host_open(no::Side::Short, "host-pure-close"));
        const auto host_result = h.execute_current(command(host_close));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(host_result));
        CHECK(std::get<no::ExecutionAppliedEvent>(host_result).resolved_price == 0.0);
        CHECK(h.physical_position().signed_units == 0.0);

        const auto open = put(h, tx(1, "would-open"));
        const auto before_terms = events<no::TermsResolvedEvent>(h).size();
        const auto open_result = h.execute_current(command(open));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(open_result));
        const auto& fill = std::get<no::ExecutionAppliedEvent>(open_result);
        CHECK(fill.resolved_price == 0 && fill.opened_units == 1);
        CHECK(events<no::TermsResolvedEvent>(h).size() == before_terms + 1);
        reached = true;
    };
    run(current, spec("terms-current-price-boundary"), {100});
    completed(current);
    CHECK(reached);

    TermsHost queued;
    queued.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{0.0, std::nullopt, no::OpeningShape::Transact};
    };
    queued.beginning = [](Host& base) { put(static_cast<TermsHost&>(base), tx(1, "queued-zero")); };
    queued.calculation = [](Host& h) { put(h, flat("queued-pure-close")); };
    run(queued, spec("terms-queued-price-boundary"), {100});
    completed(queued);
    const auto queued_fills = events<no::ExecutionAppliedEvent>(queued);
    REQUIRE(queued_fills.size() == 2);
    CHECK(queued_fills.front().resolved_price == 0 && queued_fills.front().opened_units == 1);
    CHECK(queued_fills.back().resolved_price == 0 && queued_fills.back().closed_units == 1);
    CHECK(queued.physical_position().signed_units == 0);
    // expectation corrected: 1 -> 2 receipts, because the host now quotes both fills at zero.
    CHECK(events<no::TermsResolvedEvent>(queued).size() == 2);
    CHECK(events<no::MatchRejectedEvent>(queued).empty());

    TermsHost flat;
    bool called = false;
    flat.resolver = [&](const NativeExecutionTermsFacts& facts) {
        called = true;
        return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                   no::OpeningShape::Transact};
    };
    bool flat_reached = false;
    flat.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        const auto target = put(h, host_close("flat-preview"));
        const auto hash = h.native_continuation_hash();
        const auto preview = h.inspect_current_execution(command(target));
        CHECK(!preview.refusal && preview.settlement_readiness == execution::Status::NoEffect);
        CHECK(!called && h.native_continuation_hash() == hash);
        flat_reached = true;
    };
    run(flat, spec("terms-flat-preview"), {100});
    completed(flat);
    CHECK(flat_reached);
}

void a_t14_preview_outcome_table_without_mutation() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        const auto& label = facts.definition->request.label;
        if (label == "negative") return no::ExecutionTerms{facts.default_resolved_price, -1.0,
                                                              no::OpeningShape::Transact};
        if (label == "zero") return no::ExecutionTerms{facts.default_resolved_price, 0.0,
                                                          no::OpeningShape::Transact};
        if (label == "reverse-flat") return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                                                  no::OpeningShape::ReverseTo};
        if (label == "explicit-units-preview") {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::Transact};
        }
        if (label == "positive") return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                                              no::OpeningShape::Transact};
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto inspect = [&](const no::RequestHandle& target) {
            const auto hash = h.native_continuation_hash();
            const auto history = h.native_events(0).size();
            const auto preview = h.inspect_current_execution(command(target));
            CHECK(h.native_continuation_hash() == hash);
            CHECK(h.native_events(0).size() == history);
            CHECK(h.validator_calls == 0);
            return preview;
        };
        const auto unresolved = put(h, host_open(no::Side::Long, "unresolved"));
        CHECK(inspect(unresolved).terms_rejection == no::MatchRejectReason::TermsUnresolved);
        h.cancel(unresolved);
        const auto negative = put(h, host_open(no::Side::Long, "negative"));
        CHECK(inspect(negative).terms_rejection == no::MatchRejectReason::InvalidTerms);
        h.cancel(negative);
        const auto reverse = put(h, host_open(no::Side::Long, "reverse-flat"));
        CHECK(inspect(reverse).terms_rejection == no::MatchRejectReason::NoOppositeExposure);
        h.cancel(reverse);
        const auto zero = put(h, host_open(no::Side::Long, "zero"));
        const auto zero_preview = inspect(zero);
        CHECK(zero_preview.settlement_readiness == execution::Status::NoEffect);
        h.cancel(zero);
        const auto positive = put(h, host_open(no::Side::Long, "positive"));
        const auto positive_preview = inspect(positive);
        CHECK(positive_preview.settlement_readiness == execution::Status::Applied);
        CHECK(positive_preview.account.status == execution::Status::Applied);
        h.cancel(positive);
        const auto explicit_units = put(h, tx(1.0, "explicit-units-preview"));
        const auto explicit_preview = inspect(explicit_units);
        CHECK(explicit_preview.terms_rejection == no::MatchRejectReason::InvalidTerms);
        CHECK(!explicit_preview.settlement_readiness && !explicit_preview.terms_cancellation);
        h.cancel(explicit_units);
        reached = true;
    };
    run(host, spec("terms-preview-table"), {100});
    completed(host);
    CHECK(reached);
}

void current_preview_and_execute_see_same_terms_facts() {
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        const auto target = put(h, tx(1));
        const auto preview = h.inspect_current_execution(command(target, NativeCurrentPriceRule::NearestTick));
        CHECK(!preview.refusal);
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(
            h.execute_current(command(target, NativeCurrentPriceRule::NearestTick))));
        REQUIRE(h.resolved_facts.size() == 2);
        const auto& preview_facts = h.resolved_facts[0];
        const auto& execute_facts = h.resolved_facts[1];
        CHECK(preview_facts.target == execute_facts.target);
        CHECK(preview_facts.definition == execute_facts.definition);
        CHECK(bits(preview_facts.cursor.t) == bits(execute_facts.cursor.t));
        CHECK(preview_facts.cursor.point.ordinal == execute_facts.cursor.point.ordinal);
        CHECK(preview_facts.price_kind == execute_facts.price_kind);
        CHECK(preview_facts.quote_kind == execute_facts.quote_kind);
        CHECK(preview_facts.price_rule == NativeCurrentPriceRule::NearestTick);
        CHECK(execute_facts.price_rule == NativeCurrentPriceRule::NearestTick);
        CHECK(bits(preview_facts.raw_price) == bits(execute_facts.raw_price));
        CHECK(bits(preview_facts.default_resolved_price) == bits(execute_facts.default_resolved_price));
        CHECK(preview_facts.allowance.index() == execute_facts.allowance.index());
        reached = true;
    };
    run(host, spec("terms-current-facts"), {100.04});
    completed(host);
    CHECK(reached);
}

// The smallest size that a book counts is 0.00000001 units, also where the host
// names the size at the fill. The preview says what the execution then does.
void preview_refuses_a_size_below_the_unit() {
    for (const bool opens : {true, false}) {
        TermsHost host;
        double size = 0.0;
        host.resolver = [&](const NativeExecutionTermsFacts& facts) {
            no::ExecutionTerms terms{facts.default_resolved_price, std::nullopt, no::OpeningShape::Transact};
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) terms.units = size;
            return terms;
        };
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            apply(h, put(h, tx(2)));

            size = 0.000000004;
            const auto below = put(h, opens ? host_open() : host_close());
            const auto preview = h.inspect_current_execution(command(below));
            CHECK(!preview.refusal && !preview.terms_rejection);
            CHECK(preview.settlement_readiness == execution::Status::UnrepresentableQuantity);
            const auto outcome = h.execute_current(command(below));
            const auto* refused = std::get_if<no::MatchRejectedEvent>(&outcome);
            REQUIRE(refused);
            CHECK(refused->reason == no::MatchRejectReason::UnrepresentableQuantity);
            CHECK(h.physical_position().signed_units == 2);

            size = 0.00000001;
            const auto smallest = put(h, opens ? host_open() : host_close());
            CHECK(h.inspect_current_execution(command(smallest)).settlement_readiness
                  == execution::Status::Applied);
            const auto fill = apply(h, smallest);
            CHECK((opens ? fill.opened_units : fill.closed_units) == size);
            reached = true;
        };
        run(host, spec("terms-below-the-unit"), {100});
        completed(host);
        CHECK(reached);
    }
}

void a_t9_all_current_fact_shapes_are_bitwise_identical() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)
            && std::holds_alternative<no::RemainingDeferred>(facts.remaining)) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::Transact};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto compare = [&](const no::RequestHandle& target, NativeCurrentPriceRule rule) {
            std::optional<double> as_presented_default;
            if (rule == NativeCurrentPriceRule::NearestTick) {
                h.resolved_facts.clear();
                const auto as_presented = h.inspect_current_execution(
                    command(target, NativeCurrentPriceRule::AsPresented));
                REQUIRE(!as_presented.refusal);
                REQUIRE(h.resolved_facts.size() == 1);
                as_presented_default = h.resolved_facts.front().default_resolved_price;
            }
            h.resolved_facts.clear();
            const auto preview = h.inspect_current_execution(command(target, rule));
            REQUIRE(!preview.refusal);
            const auto result = h.execute_current(command(target, rule));
            REQUIRE(!std::holds_alternative<NativeCurrentRefusal>(result));
            REQUIRE(h.resolved_facts.size() == 2);
            const auto& a = h.resolved_facts[0];
            const auto& b = h.resolved_facts[1];
            CHECK(same_terms_facts_bits(a, b));
            CHECK(a.definition == b.definition);
            CHECK(a.price_rule == rule && b.price_rule == rule);
            if (as_presented_default) {
                CHECK(bits(a.default_resolved_price) == bits(*as_presented_default));
                CHECK(bits(b.default_resolved_price) == bits(*as_presented_default));
            }
        };

        h.seed(3.0, 100, 171);
        compare(put(h, reduce(1, "facts-reduce")), NativeCurrentPriceRule::AsPresented);
        compare(put(h, host_close("facts-host-close")), NativeCurrentPriceRule::AsPresented);
        compare(put(h, host_open(no::Side::Long, "facts-host-open")),
                NativeCurrentPriceRule::AsPresented);
        compare(put(h, flat("facts-flatten")), NativeCurrentPriceRule::AsPresented);
        compare(put(h, tx(1, "facts-nearest")), NativeCurrentPriceRule::NearestTick);
        reached = true;
    };
    auto configuration = spec("terms-fact-shapes");
    configuration.price_tick = 0.1;
    run(host, configuration, {100.0});
    completed(host);
    CHECK(reached);
}

void rounded_crossing_collision_keeps_request_origin() {
    auto execute = [](TermsHost& host, const NativeRunSpec& configuration, double older_level,
                      double younger_level) {
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            const bool older = facts.definition && facts.definition->request.label == "older";
            return no::ExecutionTerms{facts.default_resolved_price, older ? 0.0 : 1.0,
                                       no::OpeningShape::Transact};
        };
        host.beginning = [=](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            auto older = host_open(no::Side::Short, "older");
            older.trigger = no::Limit{older_level};
            auto younger = host_open(no::Side::Short, "younger");
            younger.trigger = no::Limit{younger_level};
            put(h, older);
            put(h, younger);
        };
        REQUIRE(host.configure_native(configuration).status == NativeSetupStatus::Applied);
        const Bar bar{0.25, 3.5, 0.25, 3.5, 1.0, T};
        host.run(&bar, 1);
        completed(host);
    };
    const auto check = [](const TermsHost& host, std::size_t nth, const char* label, double raw,
                          double level, double paid, bool shared) {
        const auto receipts = events<no::TermsResolvedEvent>(host);
        REQUIRE(receipts.size() == 2);
        const auto& input = receipts[nth].input;
        CHECK(receipts[nth].request().label == label);
        CHECK(input.price_kind == no::NativeCandidatePriceKind::TriggerLevel);
        CHECK(input.shared_cursor_collision == shared);
        CHECK(bits(input.raw_price) == bits(raw));
        CHECK(bits(input.terms.resolved_price) == bits(paid));
        const auto* facts = facts_for(host, label);
        REQUIRE(facts);
        CHECK(facts->price_kind == no::NativeCandidatePriceKind::TriggerLevel);
        CHECK(facts->shared_cursor_collision == shared);
        REQUIRE(facts->trigger_level);
        CHECK(bits(*facts->trigger_level) == bits(level));
        CHECK(bits(facts->raw_price) == bits(raw));
    };
    TermsHost first;
    TermsHost second;
    execute(first, spec("terms-collision"), 2.0, 1.9999999999999998);
    execute(second, spec("terms-collision"), 2.0, 1.9999999999999998);
    // expectation corrected: the older order first, 2.0 for both and the younger one's quote
    // shared -> each at its own level, the lower one first, and nothing shared, because the
    // way stops at each level: "the raw print has to reach the level itself"
    // (docs/pages/native-engine.md, "Price grid").
    check(first, 0, "younger", 1.9999999999999998, 1.9999999999999998, 1.9999999999999998, false);
    check(first, 1, "older", 2.0, 2.0, 2.0, false);
    CHECK(first.native_continuation_hash() != 0);
    CHECK(first.native_continuation_hash() == second.native_continuation_hash());

    // On one tick the way stops once for both, at the level that it met first. The second
    // order hears that its quote is shared "with another request's level" (native_host.hpp).
    auto one_tick = spec("terms-collision-tick");
    one_tick.price_tick = 0.25;
    one_tick.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    TermsHost third;
    execute(third, one_tick, 2.2, 2.15);
    check(third, 0, "older", 2.2, 2.2, 2.25, false);
    check(third, 1, "younger", 2.2, 2.15, 2.25, true);
}

void a_t6b_c_t6e_sibling_control_and_gap_provenance() {
    auto run_limits = [](const char* key, double open, double high, double level_a,
                         double level_b) {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::Transact};
        };
        host.beginning = [=](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            auto a = host_open(no::Side::Short, "sibling-a");
            a.trigger = no::Limit{level_a};
            auto b = host_open(no::Side::Short, "sibling-b");
            b.trigger = no::Limit{level_b};
            put(h, a); put(h, b);
        };
        REQUIRE(host.configure_native(spec(key)).status == NativeSetupStatus::Applied);
        const Bar bar{open, high, open, high, 1, T};
        host.run(&bar, 1);
        completed(host);
        return host.resolved_facts;
    };

    const auto control = run_limits("terms-control-one", 0.25, 3.5,
                                    1.9999999999999998, 4.0);
    REQUIRE(control.size() == 1);
    CHECK(control.front().price_kind == no::NativeCandidatePriceKind::TriggerLevel);
    CHECK(!control.front().shared_cursor_collision);
    REQUIRE(control.front().trigger_level);
    CHECK(bits(control.front().raw_price) == bits(*control.front().trigger_level));

    const auto siblings = run_limits("terms-sibling-cross", 99, 101, 100, 100);
    REQUIRE(siblings.size() == 2);
    for (const auto& facts : siblings) {
        CHECK(facts.price_kind == no::NativeCandidatePriceKind::TriggerLevel);
        REQUIRE(facts.trigger_level);
        CHECK(bits(facts.raw_price) == bits(100.0));
        CHECK(bits(*facts.trigger_level) == bits(100.0));
    }

    const auto gaps = run_limits("terms-sibling-gap", 101, 101, 100, 100);
    REQUIRE(gaps.size() == 2);
    for (const auto& facts : gaps) {
        CHECK(facts.price_kind == no::NativeCandidatePriceKind::PointPrice);
        CHECK(bits(facts.raw_price) == bits(101.0));
    }
}

void callback_opening_uses_remaining_segment() {
    struct Book final : TermsHost {
        void on_native_print_end(const NativeDecisionContext&) override {
            const auto point = current_execution_point();
            REQUIRE(point);
            if (point->price == 102)
                put(*this, {no::Transact{1}, "wait-child", "", no::Stop{104}});
        }
    } host;
    std::optional<NativeExecutionTermsFacts> child_facts;
    host.resolver = [&](const NativeExecutionTermsFacts& facts) {
        if (facts.definition->request.label == "wait-child") child_facts = facts;
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    host.beginning = [](Host& h) {
        auto parent = tx(1, "wait-parent");
        parent.trigger = no::Stop{102};
        put(h, parent);
    };
    REQUIRE(host.configure_native(spec("callback-opening")).status == NativeSetupStatus::Applied);
    const Bar bar{100, 105, 99, 103, 1, T};
    host.run(&bar, 1);
    completed(host);
    const auto rows = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(rows.size() == 2);
    CHECK(rows[1].birth().acceptance_ordinal > rows[0].ordinal);
    CHECK(rows[1].cursor.point.ordinal == rows[0].cursor.point.ordinal);
    CHECK(rows[1].cursor.t > rows[0].cursor.t);
    REQUIRE(child_facts);
    CHECK(child_facts->price_kind == no::NativeCandidatePriceKind::TriggerLevel);
    CHECK(bits(child_facts->raw_price) == bits(104.0));
}

void a_t6d_replacement_stop_limit_and_trail_invalidation() {
    TermsHost replacement;
    no::RequestHandle stale;
    no::RequestHandle predecessor;
    bool replaced = false;
    replacement.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                   no::OpeningShape::Transact};
    };
    replacement.beginning = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        auto first = host_open(no::Side::Short, "replacement-first");
        first.trigger = no::Limit{100.0};
        auto second = host_open(no::Side::Short, "replacement-stale");
        // The bar reaches 101. Leave the predecessor working through
        // that halt so the reply can replace it on either schedule.
        second.trigger = no::Limit{102.0};
        put(h, first);
        stale = put(h, second);
        predecessor = stale;
    };
    replacement.notification = [&](Host& base, const no::ExecutionAppliedEvent& event) {
        if (event.request().label != "replacement-first") return;
        auto& h = static_cast<TermsHost&>(base);
        auto successor = host_open(no::Side::Short, "replacement-successor");
        successor.trigger = no::Limit{100.0};
        const auto result = h.replace(stale, successor);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        stale = *result.successor;
        replaced = true;
    };
    const std::vector<Bar> replacement_bars{
        Bar{99.0, 101.0, 99.0, 101.0, 1.0, T},
        Bar{100.0, 100.0, 100.0, 100.0, 1.0, T + 60000},
    };
    REQUIRE(replacement.configure_native(spec("terms-replacement-origin")).status
            == NativeSetupStatus::Applied);
    replacement.run(replacement_bars.data(), static_cast<int>(replacement_bars.size()));
    completed(replacement);
    CHECK(replaced);
    const auto* successor_facts = facts_for(replacement, "replacement-successor");
    REQUIRE(successor_facts);
    CHECK(successor_facts->target == stale);
    CHECK(successor_facts->target.incarnation != predecessor.incarnation);
    // The new limit is good at 100, where the sibling's fill sends it on the way to
    // 101: "An order at a price that is sent inside a stretch of the way, at a price
    // already beyond its level, is not traded there; it is met on the rest of that
    // stretch at exactly its level, or from the next corner on"
    // (docs/pages/native-engine.md). It trades at the corner and quotes its price.
    // expectation corrected: its own level 100 -> the point's quote 101, because it
    // traded where it was sent before. Version 1.16.0 has the same row.
    CHECK(successor_facts->price_kind == no::NativeCandidatePriceKind::PointPrice);
    REQUIRE(successor_facts->trigger_level);
    CHECK(bits(successor_facts->raw_price) == bits(101.0));
    CHECK(bits(*successor_facts->trigger_level) == bits(100.0));
    CHECK(!facts_for(replacement, "replacement-stale"));

    TermsHost stop_limit;
    stop_limit.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                   no::OpeningShape::Transact};
    };
    stop_limit.beginning = [](Host& base) {
        auto request = host_open(no::Side::Long, "stop-limit-no-transfer");
        request.trigger = no::StopLimit{100.0, 101.0};
        put(static_cast<TermsHost&>(base), request);
    };
    run(stop_limit, spec("terms-stop-limit-no-transfer"), {100.0});
    completed(stop_limit);
    const auto* stop_limit_facts = facts_for(stop_limit, "stop-limit-no-transfer");
    REQUIRE(stop_limit_facts);
    CHECK(stop_limit_facts->price_kind == no::NativeCandidatePriceKind::PointPrice);
    REQUIRE(stop_limit_facts->trigger_level);
    CHECK(bits(stop_limit_facts->raw_price) == bits(100.0));
    CHECK(bits(*stop_limit_facts->trigger_level) == bits(101.0));
    const auto stop_limit_activations = events<no::ActivatedEvent>(stop_limit);
    REQUIRE(stop_limit_activations.size() == 1);
    CHECK(stop_limit_activations.front().kind == no::ActivationKind::StopLimit);

    CandidateHost armed_trail;
    armed_trail.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                   no::OpeningShape::Transact};
    };
    armed_trail.beginning = [](Host& base) {
        put(base, tx(1, "entry"));
        auto request = host_close("trail-arm-no-transfer");
        request.trigger = no::Trail{1.0, 101.0};
        put(static_cast<TermsHost&>(base), request);
    };
    const std::vector<Bar> trail_bars{
        Bar{100.0, 101.0, 100.0, 101.0, 1.0, T},
        Bar{99.0, 99.0, 99.0, 99.0, 1.0, T + 60000},
    };
    REQUIRE(armed_trail.configure_native(spec("terms-trail-arm-no-transfer")).status
            == NativeSetupStatus::Applied);
    armed_trail.run(trail_bars.data(), static_cast<int>(trail_bars.size()));
    completed(armed_trail);
    const auto* trail_facts = facts_for(armed_trail, "trail-arm-no-transfer");
    REQUIRE(trail_facts);
    CHECK(trail_facts->price_kind == no::NativeCandidatePriceKind::PointPrice);
    REQUIRE(trail_facts->trigger_level);
    CHECK(bits(trail_facts->raw_price) == bits(99.0));
    CHECK(bits(*trail_facts->trigger_level) == bits(100.0));
    std::vector<no::ActivatedEvent> trail_activations;
    for (const auto& event : events<no::ActivatedEvent>(armed_trail)) {
        if (event.kind == no::ActivationKind::TrailArm
            || event.kind == no::ActivationKind::TrailTrigger) {
            trail_activations.push_back(event);
        }
    }
    REQUIRE(trail_activations.size() == 2);
    CHECK(trail_activations[0].kind == no::ActivationKind::TrailArm);
    CHECK(trail_activations[1].kind == no::ActivationKind::TrailTrigger);
    CHECK(trail_activations[0].cursor.point.ordinal < trail_activations[1].cursor.point.ordinal);
}

void a_t6e_stop_and_trail_gap_siblings_replay() {
    struct GapSummary {
        std::vector<NativeExecutionTermsFacts> facts;
        std::vector<no::TermsResolvedEvent> receipts;
        std::uint64_t hash = 0;
    };
    auto run_stop_gap = [](const char* key, double price) {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::Transact};
        };
        host.beginning = [](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            auto first = host_open(no::Side::Long, "stop-gap-first");
            first.trigger = no::Stop{100.0};
            auto second = host_open(no::Side::Long, "stop-gap-second");
            second.trigger = no::Stop{100.0};
            put(h, first);
            put(h, second);
        };
        run(host, spec(key), {price});
        completed(host);
        return GapSummary{host.resolved_facts, events<no::TermsResolvedEvent>(host),
                          host.native_continuation_hash()};
    };
    auto check_stop_gap = [](const GapSummary& summary, double expected) {
        REQUIRE(summary.facts.size() == 2);
        REQUIRE(summary.receipts.size() == 2);
        for (std::size_t i = 0; i < summary.facts.size(); ++i) {
            const auto& facts = summary.facts[i];
            CHECK(facts.definition->request.label
                  == (i == 0 ? "stop-gap-first" : "stop-gap-second"));
            CHECK(std::holds_alternative<no::StopActive>(facts.trigger_state));
            CHECK(facts.price_kind == no::NativeCandidatePriceKind::PointPrice);
            REQUIRE(facts.trigger_level);
            CHECK(bits(facts.raw_price) == bits(expected));
            CHECK(bits(*facts.trigger_level) == bits(100.0));
            const auto& receipt = summary.receipts[i];
            CHECK(receipt.request().label == facts.definition->request.label);
            CHECK(receipt.input.price_kind == no::NativeCandidatePriceKind::PointPrice);
            CHECK(bits(receipt.input.raw_price) == bits(expected));
            CHECK(bits(receipt.cursor.t) == bits(facts.cursor.t));
        }
    };
    const auto stop_gap = run_stop_gap("terms-stop-gap-siblings", 101.0);
    const auto stop_gap_replay = run_stop_gap("terms-stop-gap-siblings", 101.0);
    check_stop_gap(stop_gap, 101.0);
    CHECK(stop_gap.hash == stop_gap_replay.hash);
    const auto stop_exact_gap = run_stop_gap("terms-stop-exact-gap-siblings", 100.0);
    check_stop_gap(stop_exact_gap, 100.0);

    auto run_trail_gap = [](const char* key, double final_price) {
        CandidateHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::Transact};
        };
        host.beginning = [](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            put(h, tx(2, "entry"));
            auto first = host_close("trail-gap-first");
            first.trigger = no::Trail{1.0, std::nullopt};
            auto second = host_close("trail-gap-second");
            second.trigger = no::Trail{1.0, std::nullopt};
            put(h, first);
            put(h, second);
        };
        run(host, spec(key), {101.0, final_price});
        completed(host);
        return GapSummary{host.resolved_facts, events<no::TermsResolvedEvent>(host),
                          host.native_continuation_hash()};
    };
    auto check_trail_gap = [](const GapSummary& summary, double expected) {
        REQUIRE(summary.facts.size() == 2);
        REQUIRE(summary.receipts.size() == 2);
        for (std::size_t i = 0; i < summary.facts.size(); ++i) {
            const auto& facts = summary.facts[i];
            CHECK(facts.definition->request.label
                  == (i == 0 ? "trail-gap-first" : "trail-gap-second"));
            CHECK(std::holds_alternative<no::TrailActive>(facts.trigger_state));
            CHECK(facts.price_kind == no::NativeCandidatePriceKind::PointPrice);
            REQUIRE(facts.trigger_level);
            CHECK(bits(facts.raw_price) == bits(expected));
            CHECK(bits(*facts.trigger_level) == bits(100.0));
            const auto& receipt = summary.receipts[i];
            CHECK(receipt.request().label == facts.definition->request.label);
            CHECK(receipt.input.price_kind == no::NativeCandidatePriceKind::PointPrice);
            CHECK(bits(receipt.input.raw_price) == bits(expected));
            CHECK(bits(receipt.cursor.t) == bits(facts.cursor.t));
        }
    };
    const auto trail_gap = run_trail_gap("terms-trail-gap-siblings", 99.0);
    const auto trail_gap_replay = run_trail_gap("terms-trail-gap-siblings", 99.0);
    check_trail_gap(trail_gap, 99.0);
    CHECK(trail_gap.hash == trail_gap_replay.hash);
    const auto trail_exact_gap = run_trail_gap("terms-trail-exact-gap-siblings", 100.0);
    check_trail_gap(trail_exact_gap, 100.0);
}

void limits_take_the_balance_in_price_order() {
    Host host;
    host.beginning = [](Host& h) { put(h, tx(3)); };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        // Place the farther limit first so call order and price order disagree.
        auto far = reduce(2, "far");
        far.trigger = no::Limit{105};
        put(h, far);
        auto near = reduce(2, "near");
        near.trigger = no::Limit{104};
        put(h, near);
    };
    const Bar bars[]{{100, 100, 100, 100, 1, T}, {100, 106, 100, 106, 1, T + 60000}};
    REQUIRE(host.configure_native(spec("limit-balance")).status == NativeSetupStatus::Applied);
    host.run(bars, 2);
    completed(host);
    REQUIRE(host.rows().size() == 2);
    CHECK(host.rows()[0].exit_price == 104 && host.rows()[0].qty == 2);
    CHECK(host.rows()[1].exit_price == 105 && host.rows()[1].qty == 1);
    CHECK(host.lots().empty());
}

}  // namespace

int main() {
    test("independent limits take the balance in price order", limits_take_the_balance_in_price_order);
    test("private binary64 helper", bit_helper_controls);
    test("test-only facts oracle", test_only_oracle_host_uses_facts);
    test("queued host-sized opening", queued_host_sized_open);
    test("zero host-sized receipt", zero_terms_are_a_receipt_then_no_effect);
    test("zero units with nonpositive price", zero_units_ignore_nonpositive_price_on_both_paths);
    test("queued price receipt", overridden_price_is_durable_before_settlement);
    test("current typed preview outcomes", current_preview_has_typed_terms_outcomes_without_writes);
    test("current deferred group cancellation", current_group_deduction_returns_cancelled);
    test("A-T4c nonpositive group terminal", a_t4c_nonpositive_group_terminal_matches_preview);
    test("A-T4b queued deferred cancellation", a_t4b_queued_group_cancellation_is_typed_terminal);
    test("host NaN attempted terms", host_nan_price_is_rejected_without_a_receipt);
    test("A-T11d host-sized NaN rows", a_t11d_host_sized_nan_rows);
    test("host price limit fence", host_price_cannot_breach_active_limit);
    test("A-T4d authenticated absorbed deduction", a_t4d_authenticated_absorbed_deduction);
    test("A-T5 terms rejections retain attempts", a_t5_terms_rejections_retain_attempted_terms);
    test("explicit reduction grid policy both ways", explicit_reduction_grid_policy_both_ways);
    test("whole book with a tiny first lot", whole_book_with_tiny_first_lot);
    test("A-T10 resolver callback exception mapping", a_t10_callback_exception_mapping);
    test("A-T7 scoped facts and flat close", a_t7_scope_facts_and_flat_close_shortcut);
    test("A-T8b explicit allowance equivalence", a_t8b_explicit_equivalent_allowance_and_t8c_identity_control);
    test("A-T11b queued notification anchor price", a_t11b_queued_notification_uses_final_terms_price);
    test("A-T11 identity infinity rows", a_t11_identity_infinity_and_nan_attempts);
    test("A-T6 matcher price-kind cases", a_t6_matcher_price_kind_all_ten_cases);
    test("A-T6c stop/trail/stop-limit sibling origins",
         a_t6c_stop_trail_and_stop_limit_sibling_origins);
    test("A-T15 price boundary and A-T16 flat preview", a_t15_price_boundary_and_a_t16_flat_preview);
    test("A-T14 preview outcome table", a_t14_preview_outcome_table_without_mutation);
    test("current preview/execute terms facts", current_preview_and_execute_see_same_terms_facts);
    test("preview refuses a size below the unit", preview_refuses_a_size_below_the_unit);
    test("A-T9 all current fact shapes", a_t9_all_current_fact_shapes_are_bitwise_identical);
    test("rounded crossing provenance collision", rounded_crossing_collision_keeps_request_origin);
    test("A-T6b/c/e sibling provenance controls", a_t6b_c_t6e_sibling_control_and_gap_provenance);
    test("callback opening uses the remaining segment", callback_opening_uses_remaining_segment);
    test("A-T6d replacement and transfer invalidation",
         a_t6d_replacement_stop_limit_and_trail_invalidation);
    test("A-T6e stop/trail gap sibling replay", a_t6e_stop_and_trail_gap_siblings_replay);
    std::printf("R4-B terms: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
