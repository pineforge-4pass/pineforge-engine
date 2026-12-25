#include "native_terms_fixture.hpp"

#include <cstdio>
#include <variant>

using namespace r4_test;
using namespace r4_terms;

static_assert(std::variant_size_v<no::ExecutionPlan> == 4);
static_assert(std::variant_size_v<NativeCurrentExecutionResult> == 5);
// The order machine knows units alone. A target reaches it as a close and an opening.
static_assert(std::variant_size_v<order_machine::Machine::Action> == 3);

namespace {

void queued_explicit_reverse() {
    TermsHost host;
    host.beginning = [](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        put(h, tx(2, "opening"));
        put(h, reverse(-1, "queued-reverse"));
    };
    run(host, spec("queued-reverse"), {100});
    completed(host);
    const auto applied = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(applied.size() == 2);
    CHECK(applied[1].request().label == "queued-reverse");
    CHECK(applied[1].opened_units == -1.0);
    CHECK(applied[1].closed_units == 2.0);
    CHECK(applied[1].filled_working == 3.0);
    CHECK(std::holds_alternative<execution::Book>(applied[1].scope));
    CHECK(host.physical_position().signed_units == -1.0);
    CHECK(host.validator_calls == 2);
    REQUIRE(host.precommit_views.size() == 2);
    CHECK(std::holds_alternative<execution::ReverseTo>(host.precommit_views[1].plan));
}

void current_reverse_preview_and_execute() {
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        apply(h, put(h, tx(2)));
        const auto target = put(h, reverse(-1));
        const auto before = h.native_continuation_hash();
        const auto preview = h.inspect_current_execution(command(target));
        CHECK(!preview.refusal);
        CHECK(preview.settlement_readiness == execution::Status::Applied);
        CHECK(preview.closed_row_pnl.size() == 1);
        CHECK(h.validator_calls == 1);
        CHECK(h.native_continuation_hash() == before);
        const auto result = h.execute_current(command(target));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(result));
        const auto& applied = std::get<no::ExecutionAppliedEvent>(result);
        CHECK(applied.opened_units == -1.0);
        CHECK(applied.closed_units == 2.0);
        CHECK(h.physical_position().signed_units == -1.0);
        CHECK(h.validator_calls == 2);
        reached = true;
    };
    run(host, spec("current-reverse"), {100});
    completed(host);
    CHECK(reached);
}

void host_sized_reverse_shape() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::ReverseTo};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        apply(h, put(h, tx(2)));
        const auto target = put(h, host_open(no::Side::Short));
        const auto result = h.execute_current(command(target));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(result));
        const auto& applied = std::get<no::ExecutionAppliedEvent>(result);
        CHECK(applied.opened_units == -1.0);
        CHECK(applied.closed_units == 2.0);
        CHECK(h.physical_position().signed_units == -1.0);
        const auto receipt = last_event<no::TermsResolvedEvent>(h);
        REQUIRE(receipt);
        CHECK(receipt->input.terms.shape == no::OpeningShape::ReverseTo);
        reached = true;
    };
    run(host, spec("host-reverse"), {100});
    completed(host);
    CHECK(reached);
}

void host_sized_close_opposite_uses_flatten() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{facts.default_resolved_price, facts.opposite_book_units,
                                       no::OpeningShape::CloseOpposite};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        apply(h, put(h, tx(2)));
        const auto target = put(h, host_open(no::Side::Short));
        const auto result = h.execute_current(command(target));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(result));
        const auto& applied = std::get<no::ExecutionAppliedEvent>(result);
        CHECK(applied.closed_units == 2.0);
        CHECK(applied.opened_units == 0.0);
        CHECK(applied.terminal);
        CHECK(applied.terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
        CHECK(h.physical_position().signed_units == 0.0);
        REQUIRE(!h.precommit_views.empty());
        CHECK(std::holds_alternative<execution::Flatten>(h.precommit_views.back().plan));
        reached = true;
    };
    run(host, spec("host-close-opposite"), {100});
    completed(host);
    CHECK(reached);
}

void explicit_reverse_rejection_records_only_nonidentity_terms() {
    TermsHost identity;
    identity.beginning = [](Host& base) {
        put(static_cast<TermsHost&>(base), reverse(1.0, "identity-flat-reverse"));
    };
    run(identity, spec("identity-flat-reverse"), {100});
    completed(identity);
    const auto identity_rejection = last_event<no::MatchRejectedEvent>(identity);
    REQUIRE(identity_rejection);
    CHECK(identity_rejection->reason == no::MatchRejectReason::NoOppositeExposure);
    CHECK(!identity_rejection->attempted_terms);

    TermsHost overridden;
    constexpr double overridden_price = 101.0;
    overridden.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price + 1.0, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    overridden.beginning = [](Host& base) {
        put(static_cast<TermsHost&>(base), reverse(1.0, "overridden-flat-reverse"));
    };
    run(overridden, spec("overridden-flat-reverse"), {100});
    completed(overridden);
    const auto overridden_rejection = last_event<no::MatchRejectedEvent>(overridden);
    REQUIRE(overridden_rejection && overridden_rejection->attempted_terms);
    CHECK(overridden_rejection->reason == no::MatchRejectReason::NoOppositeExposure);
    CHECK(bits(overridden_rejection->attempted_terms->resolved_price) == bits(overridden_price));
    CHECK(!overridden_rejection->attempted_terms->units);
    CHECK(overridden_rejection->attempted_terms->shape == no::OpeningShape::Transact);

    TermsHost host_sized;
    host_sized.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0,
                                       no::OpeningShape::ReverseTo};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    host_sized.beginning = [](Host& base) {
        put(static_cast<TermsHost&>(base), host_open(no::Side::Long, "host-flat-reverse"));
    };
    run(host_sized, spec("host-flat-reverse"), {100});
    completed(host_sized);
    const auto host_sized_rejection = last_event<no::MatchRejectedEvent>(host_sized);
    REQUIRE(host_sized_rejection && host_sized_rejection->attempted_terms);
    CHECK(host_sized_rejection->reason == no::MatchRejectReason::NoOppositeExposure);
    REQUIRE(host_sized_rejection->attempted_terms->units);
    CHECK(bits(*host_sized_rejection->attempted_terms->units) == bits(1.0));
    CHECK(host_sized_rejection->attempted_terms->shape == no::OpeningShape::ReverseTo);
}

void a_s2_absorbed_close_opposite_flattens_entire_roster() {
    // The first lot is 9e18 steps of 0.00000001. The second adds 100 steps,
    // which a double this large cannot show.
    constexpr double large = 9e10;
    constexpr double tiny = 0.000001;
    CHECK(bits(large + tiny) == bits(large));
    auto setup = spec("absorbed-whole-close");
    TermsHost whole;
    whole.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{facts.default_resolved_price, facts.opposite_book_units,
                                       no::OpeningShape::CloseOpposite};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool whole_reached = false;
    whole.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        h.seed(large, 100.0, 211);
        h.append_absorbed_lot(tiny, 100.0, 212);
        const auto target = put(h, host_open(no::Side::Short, "absorbed-whole-close"));
        const auto result = h.execute_current(command(target));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(result));
        const auto& applied = std::get<no::ExecutionAppliedEvent>(result);
        CHECK(bits(applied.closed_units) == bits(large));
        CHECK(bits(applied.filled_working) == bits(large));
        CHECK(applied.terminal);
        CHECK(applied.terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
        REQUIRE(h.rows().size() == 2);
        CHECK(bits(h.rows()[0].qty) == bits(large));
        CHECK(bits(h.rows()[1].qty) == bits(tiny));
        CHECK(h.lots().empty());
        CHECK(h.physical_position().signed_units == 0.0);
        REQUIRE(!h.precommit_views.empty());
        CHECK(std::holds_alternative<execution::Flatten>(h.precommit_views.back().plan));
        whole_reached = true;
    };
    run(whole, setup, {100});
    completed(whole);
    CHECK(whole_reached);

    TermsHost reduced;
    bool reduce_reached = false;
    reduced.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        h.seed(large, 100.0, 221);
        h.append_absorbed_lot(tiny, 100.0, 222);
        const auto target = put(h, reduce(large, "absorbed-explicit-reduce"));
        const auto result = h.execute_current(command(target));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(result));
        const auto& applied = std::get<no::ExecutionAppliedEvent>(result);
        CHECK(bits(applied.closed_units) == bits(large));
        CHECK(bits(applied.filled_working) == bits(large));
        REQUIRE(h.rows().size() == 1);
        CHECK(bits(h.rows()[h.rows().base()].qty) == bits(large));
        REQUIRE(h.lots().size() == 1);
        CHECK(h.lots().front().entry_incarnation == 222);
        CHECK(bits(h.lots().front().qty) == bits(tiny));
        CHECK(bits(h.physical_position().signed_units) == bits(tiny));
        reduce_reached = true;
    };
    setup.identity.session_key = "absorbed-explicit-reduce";
    run(reduced, setup, {100});
    completed(reduced);
    CHECK(reduce_reached);
}

void a_s2_partial_and_oversized_close_opposite_terms() {
    TermsHost partial;
    partial.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{facts.default_resolved_price,
                                       facts.opposite_book_units - 1.0,
                                       no::OpeningShape::CloseOpposite};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool partial_reached = false;
    partial.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        h.seed(3.0, 100.0, 231);
        const auto target = put(h, host_open(no::Side::Short, "partial-close-opposite"));
        const auto result = h.execute_current(command(target));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(result));
        const auto& applied = std::get<no::ExecutionAppliedEvent>(result);
        CHECK(bits(applied.closed_units) == bits(2.0));
        CHECK(bits(applied.opened_units) == bits(0.0));
        REQUIRE(!h.precommit_views.empty());
        const auto* plan = std::get_if<order_action::Reduce>(&h.precommit_views.back().plan);
        REQUIRE(plan);
        CHECK(bits(plan->units) == bits(2.0));
        CHECK(bits(h.physical_position().signed_units) == bits(1.0));
        partial_reached = true;
    };
    run(partial, spec("partial-close-opposite"), {100.0});
    completed(partial);
    CHECK(partial_reached);

    TermsHost oversized;
    oversized.resolver = [](const NativeExecutionTermsFacts& facts) {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
            return no::ExecutionTerms{facts.default_resolved_price,
                                       facts.opposite_book_units + 1.0,
                                       no::OpeningShape::CloseOpposite};
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    bool oversized_reached = false;
    oversized.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        h.seed(3.0, 100.0, 241);
        const auto target = put(h, host_open(no::Side::Short, "oversized-close-opposite"));
        const auto result = h.execute_current(command(target));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        const auto& rejected = std::get<no::MatchRejectedEvent>(result);
        CHECK(rejected.reason == no::MatchRejectReason::InvalidTerms);
        REQUIRE(rejected.attempted_terms && rejected.attempted_terms->units);
        CHECK(bits(*rejected.attempted_terms->units) == bits(4.0));
        CHECK(rejected.attempted_terms->shape == no::OpeningShape::CloseOpposite);
        CHECK(bits(h.physical_position().signed_units) == bits(3.0));
        CHECK(h.rows().empty() && h.precommit_views.empty());
        oversized_reached = true;
    };
    run(oversized, spec("oversized-close-opposite"), {100.0});
    completed(oversized);
    CHECK(oversized_reached);
}

void a_r1_exact_queued_reverse_both_signs() {
    const double target = from_bits(0x3fb999999999999aULL);
    for (const double sign : {1.0, -1.0}) {
        TermsHost host;
        no::RequestHandle reverse_target;
        bool submitted = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (submitted) return;
            submitted = true;
            // Two lots make the closing leg FIFO-visible; the requested
            // target is the exact binary64 opening magnitude.
            h.seed(-sign * 0.7, 99.7, 71);
            h.seed(-sign * 0.6, 100.3, 72);
            reverse_target = put(h, reverse(sign * target, sign > 0 ? "r-long" : "r-short"));
        };
        run(host, spec(sign > 0 ? "reverse-exact-long" : "reverse-exact-short"), {100});
        completed(host);
        const auto rows = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(rows.size() == 1);
        const auto& applied = rows.front();
        CHECK(applied.handle() == reverse_target);
        CHECK(bits(applied.opened_units) == bits(sign * target));
        near(applied.closed_units, 1.3);
        // expectation corrected: 1.3 + 0.1, which is 1.4000000000000001 -> 1.4, because a size
        // "reads as the `double` next to its decimal" (docs/pages/native-engine.md, "How the
        // account reckons").
        CHECK(applied.filled_working == 1.4);
        CHECK(host.physical_position().signed_units == sign * target);
        CHECK(host.validator_calls == 1);
        REQUIRE(!host.precommit_views.empty());
        CHECK(std::holds_alternative<execution::ReverseTo>(host.precommit_views.front().plan));
    }
}

void a_r2_priced_stop_reverse_and_r4_no_opposite() {
    TermsHost host;
    host.beginning = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        h.seed(-1.0, 100, 91);
        auto request = reverse(0.5, "stop-reverse");
        request.trigger = no::Stop{101};
        put(h, request);
    };
    REQUIRE(host.configure_native(spec("reverse-stop")).status == NativeSetupStatus::Applied);
    const Bar bar{100, 102, 100, 102, 1, T};
    host.run(&bar, 1);
    completed(host);
    const auto applied = last_event<no::ExecutionAppliedEvent>(host);
    REQUIRE(applied);
    CHECK(applied->request().label == "stop-reverse");
    CHECK(applied->raw_price == 101.0);
    CHECK(bits(applied->opened_units) == bits(0.5));

    TermsHost flat;
    flat.beginning = [](Host& base) { put(static_cast<TermsHost&>(base), reverse(1.0, "flat")); };
    run(flat, spec("reverse-flat"), {100});
    completed(flat);
    const auto rejected = last_event<no::MatchRejectedEvent>(flat);
    REQUIRE(rejected);
    CHECK(rejected->reason == no::MatchRejectReason::NoOppositeExposure);
    CHECK(flat.lots().empty() && flat.rows().empty());
}

void a_r3_preview_rows_match_current_reverse() {
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        h.seed(1.0, 100, 111);
        const auto target = put(h, reverse(-0.5, "preview-reverse"));
        const auto preview = h.inspect_current_execution(command(target));
        REQUIRE(preview.settlement_readiness == execution::Status::Applied);
        REQUIRE(preview.closed_row_pnl.size() == 1);
        const auto result = h.execute_current(command(target));
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(result));
        CHECK(h.rows().size() == 1);
        CHECK(h.rows().back().pnl == preview.closed_row_pnl.front());
        reached = true;
    };
    run(host, spec("reverse-preview"), {100});
    completed(host);
    CHECK(reached);
}

// The third bar opens behind the stop of the long position. The stop was sent before the turn,
// so it trades first.
void a_turn_at_an_opening_behind_the_old_stop() {
    for (const bool taken_back : {false, true}) {
        TermsHost host;
        no::RequestHandle old_stop;
        host.beginning = [](Host& h) { put(h, tx(1, "opening")); };
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) {
                auto stop = reduce(1, "old-stop");
                stop.trigger = no::Stop{95};
                old_stop = put(h, stop);
            }
            if (h.calculations != 2) return;
            if (taken_back) CHECK(h.cancel(old_stop).status == no::CancelStatus::Cancelled);
            CHECK(h.physical_position().signed_units == 1.0);
            put(h, reverse(-1, "turn"));
        };
        auto setup = spec(taken_back ? "old-stop-taken-back" : "old-stop-left");
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        run(host, setup, {100, 100, 90});
        completed(host);
        const auto applied = events<no::ExecutionAppliedEvent>(host);
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(applied.size() == 2);
        if (taken_back) {
            CHECK(applied[1].request().label == "turn");
            CHECK(applied[1].closed_units == 1.0 && applied[1].opened_units == -1.0);
            CHECK(refused.empty());
        } else {
            CHECK(applied[1].request().label == "old-stop");
            CHECK(host.physical_position().signed_units == 0.0);
            REQUIRE(refused.size() == 1);
            CHECK(refused[0].request().label == "turn");
            CHECK(refused[0].reason == no::MatchRejectReason::NoOppositeExposure);
        }
    }
}

}  // namespace

int main() {
    test("queued explicit ReverseTo", queued_explicit_reverse);
    test("current ReverseTo preview/execute", current_reverse_preview_and_execute);
    test("host-sized ReverseTo", host_sized_reverse_shape);
    test("host-sized CloseOpposite Flatten", host_sized_close_opposite_uses_flatten);
    test("identity ReverseTo rejection terms", explicit_reverse_rejection_records_only_nonidentity_terms);
    test("A-S2 absorbed CloseOpposite Flatten", a_s2_absorbed_close_opposite_flattens_entire_roster);
    test("A-S2 partial and oversized CloseOpposite", a_s2_partial_and_oversized_close_opposite_terms);
    test("A-R1 exact queued reverse both signs", a_r1_exact_queued_reverse_both_signs);
    test("A-R2/A-R4 priced and flat reverse", a_r2_priced_stop_reverse_and_r4_no_opposite);
    test("A-R3 current reversal preview", a_r3_preview_rows_match_current_reverse);
    test("ReverseTo at an opening behind the old stop", a_turn_at_an_opening_behind_the_old_stop);
    std::printf("R4-B reverse: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
