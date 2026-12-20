// Group-effect keys leave RAM with their cause's journal window.
// The red checkpoint uses only the base API: a retired receipt is still
// readable there, and live heap grows with the number of completed drains.
// No compile/run result is claimed here; CORE-TOP executes both checkpoints.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include "../src/native_execution_consumer.hpp"
#include "native_match_book_fixture.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PINEFORGE_LIBRARY_DEBUG_CHECKS
#error "tests/CMakeLists.txt must describe the library's Debug checks"
#endif

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {
int checks = 0;
int failures = 0;
#define CHECK(condition) do {                                                 \
    ++checks;                                                                 \
    if (!(condition)) {                                                       \
        ++failures;                                                           \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    }                                                                         \
} while (0)
#define REQUIRE(condition) do {                                               \
    const bool requirement = static_cast<bool>(condition);                     \
    CHECK(requirement);                                                       \
    if (!requirement) throw std::runtime_error(#condition);                    \
} while (0)

struct Fixture {
    no::RunIdentity run{"l19b", 1};
    no::WorkingRequestCore core{run};
    std::uint64_t inc = 1;
    std::uint64_t ord = 1;
    std::uint64_t point = 1;
    std::uint64_t group = 0;
    bool nonflat = false;

    no::RequestHandle submit(no::Request request) {
        const auto result = core.submit(request, 0, inc, ord);
        REQUIRE(result.status == no::SubmitStatus::Accepted);
        REQUIRE(result.handle.has_value());
        return *result.handle;
    }

    void install(no::Preparation<no::PreparedMutation>&& preparation) {
        REQUIRE(std::holds_alternative<no::PreparedMutation>(preparation));
        const auto result = core.install_mutation(
            std::get<no::PreparedMutation>(std::move(preparation)));
        REQUIRE(std::holds_alternative<no::Installed>(result));
        ord += std::get<no::Installed>(result).events.count;
    }

    no::EventId fill(const no::RequestHandle& handle, double units) {
        const no::PositionIdentity before = nonflat
            ? no::PositionIdentity{no::PositionNonflat{1, no::Side::Long}}
            : no::PositionIdentity{no::PositionFlat{}};
        no::EvaluationContext evaluation;
        evaluation.cursor.point.ordinal = point = std::max(point, ord) + 1;
        evaluation.cursor.point.effective_time_ms = 1000;
        evaluation.cursor.point.provenance = NativePriceProvenance::ObservedPrint;
        evaluation.driver_class = no::DriverEligibilityClass::ObservedPrint;
        evaluation.existing_matching_bit = true;
        no::TargetObservation observation;
        observation.current_position = before;
        auto evaluated = core.prepare_evaluation(handle, evaluation, observation, ord);
        if (std::holds_alternative<no::PreparedMutation>(evaluated)) {
            install(std::move(evaluated));
        } else {
            REQUIRE(std::holds_alternative<no::NoChange>(evaluated));
        }
        no::ExecutionProposal proposal;
        proposal.cursor = evaluation.cursor;
        proposal.raw_price = 100;
        proposal.resolved_price = 100;
        proposal.physical_action = no::Transact{units};
        proposal.pre_fill = before;
        proposal.pre_target.current_position = before;
        proposal.inspected_opened_units = units;
        proposal.inspected_current_ticket = 1;
        auto prepared = core.prepare_execution(handle, proposal, ord);
        REQUIRE(std::holds_alternative<no::PreparedExecution>(prepared));
        no::CommittedExecutionFacts facts;
        facts.result.status = execution::Status::Applied;
        facts.result.opened_units = units;
        facts.result.current_ticket = 1;
        facts.cycle_before = nonflat ? 1 : 0;
        facts.cycle_after = 1;
        facts.post_target.current_position = no::PositionNonflat{1, no::Side::Long};
        facts.committed_action = no::Transact{units};
        const auto installed = core.install_execution(
            std::get<no::PreparedExecution>(std::move(prepared)), facts);
        REQUIRE(std::holds_alternative<no::Installed>(installed));
        ord += std::get<no::Installed>(installed).events.count;
        nonflat = true;
        const auto* event = std::get_if<no::ExecutionAppliedEvent>(&core.history().back());
        REQUIRE(event != nullptr);
        return no::EventId{run, event->ordinal};
    }

    bool already_applied(no::EventId cause, no::RequestHandle recipient, bool direct) {
        if (direct) {
            const auto result = core.apply_group_effect(cause, recipient, ord);
            const auto* unchanged = std::get_if<no::NoChange>(&result);
            return unchanged && unchanged->reason == no::NoChangeReason::AlreadyApplied;
        }
        const auto result = core.prepare_group_effect(cause, recipient, ord);
        const auto* unchanged = std::get_if<no::NoChange>(&result);
        return unchanged && unchanged->reason == no::NoChangeReason::AlreadyApplied;
    }

    void effect(no::EventId cause, no::RequestHandle recipient, bool direct) {
        if (direct) {
            const auto result = core.apply_group_effect(cause, recipient, ord);
            REQUIRE(std::holds_alternative<no::Installed>(result));
            ord += std::get<no::Installed>(result).events.count;
        } else {
            install(core.prepare_group_effect(cause, recipient, ord));
        }
    }

    struct Drain {
        no::EventId cause;
        std::vector<no::RequestHandle> recipients;
        std::size_t first = 0;
    };

    Drain drain(no::GroupEffect effect_kind, bool direct, bool apply = true) {
        Drain result;
        result.first = core.group_effect_receipt_count();
        ++group;
        for (std::int64_t cohort : {2, 3}) {
            no::Request request{no::Transact{10}, "sibling", ""};
            request.trigger = no::Limit{80};
            request.group = no::Member{group, cohort, effect_kind};
            result.recipients.push_back(submit(std::move(request)));
        }
        no::Request request{no::Transact{1}, "filler", ""};
        request.trigger = no::Limit{100};
        request.group = no::Member{group, 1, effect_kind};
        result.cause = fill(submit(std::move(request)), 1);
        REQUIRE(core.group_recipients(result.cause) == result.recipients);
        if (apply) {
            for (const auto& recipient : result.recipients) {
                effect(result.cause, recipient, direct);
            }
        }
        return result;
    }
};

bool same(const no::GroupEffectReceipt& a, const no::GroupEffectReceipt& b) {
    return a.cause == b.cause && a.recipient == b.recipient
        && a.effect == b.effect && a.outcome_ordinal == b.outcome_ordinal;
}

// Exercise the actual library, whose NDEBUG differs from this test's -UNDEBUG.
// Release must throw, Debug must abort at the below-base assertion. The base
// returns the retired key, so this child exits 2 in either profile (red).
void retired_index_is_rejected(const no::WorkingRequestCore& core, std::size_t index) {
    std::fflush(nullptr);
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        const rlimit no_core{0, 0};
        (void)::setrlimit(RLIMIT_CORE, &no_core);
        try {
            (void)core.group_effect_receipt(index);
        } catch (const std::out_of_range&) {
            ::_exit(0);
        } catch (...) {
            ::_exit(3);
        }
        ::_exit(2);
    }
    int status = 0;
    pid_t waited;
    do {
        waited = ::waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    REQUIRE(waited == child);
    if (PINEFORGE_LIBRARY_DEBUG_CHECKS) {
        CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    } else {
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
}

void receipt_window(no::GroupEffect effect, bool direct) {
    Fixture f;
    const auto first = f.drain(effect, direct);
    const auto second = f.drain(effect, direct);
    CHECK(f.core.group_effect_receipt_count() == 4);
    const auto retained = f.core.group_effect_receipt(second.first);
    REQUIRE(f.core.retire_history(first.cause.ordinal - 1) > 0);
    CHECK(f.core.group_effect_receipt_base() == 0);
    for (const auto& recipient : first.recipients) {
        CHECK(f.already_applied(first.cause, recipient, direct));
    }
    // Retire the cause, even though its outcomes are still in the journal.
    REQUIRE(f.core.retire_history(first.cause.ordinal) > 0);
    CHECK(f.core.retired_through() == first.cause.ordinal);
    CHECK(f.core.group_effect_receipt_count() == 4);
    CHECK(f.core.group_effect_receipt_base() == 2);
    retired_index_is_rejected(f.core, first.first);
    CHECK(same(f.core.group_effect_receipt(second.first), retained));
    for (const auto& recipient : second.recipients) {
        CHECK(f.already_applied(second.cause, recipient, direct));
    }
    const auto invalid = f.core.prepare_group_effect(first.cause, first.recipients[0], f.ord);
    REQUIRE(std::holds_alternative<no::PreparationError>(invalid));
    CHECK(std::get<no::PreparationError>(invalid).code == no::CoreFailure::InvalidCause);
    CHECK(f.core.retire_history(first.cause.ordinal) == 0);
    bool past_end = false;
    try { (void)f.core.group_effect_receipt(4); }
    catch (const std::out_of_range&) { past_end = true; }
    CHECK(past_end);
    REQUIRE(f.core.retire_history(f.core.last_ordinal()) > 0);
    CHECK(f.core.group_effect_receipt_count() == 4);
    CHECK(f.core.group_effect_receipt_base() == 4);
    retired_index_is_rejected(f.core, second.first);
    const auto third = f.drain(effect, direct);
    CHECK(third.first == 4);
    CHECK(f.core.group_effect_receipt_count() == 6);
    CHECK(f.core.group_effect_receipt_base() == 4);
    CHECK(f.core.group_effect_receipt(4).cause == third.cause);
    CHECK(f.core.group_effect_receipt(5).recipient == third.recipients[1]);

    no::WorkingRequestCore moved(std::move(f.core));
    CHECK(moved.group_effect_receipt_count() == 6);
    CHECK(moved.group_effect_receipt_base() == 4);
    CHECK(moved.group_effect_receipt(4).cause == third.cause);
    CHECK(moved.group_effect_receipt(4).recipient == third.recipients[0]);
    CHECK(f.core.group_effect_receipt_count() == 0);
    CHECK(f.core.group_effect_receipt_base() == 0);
    no::WorkingRequestCore assigned({"discarded", 1});
    assigned = std::move(moved);
    CHECK(assigned.group_effect_receipt_count() == 6);
    CHECK(assigned.group_effect_receipt_base() == 4);
    CHECK(assigned.group_effect_receipt(4).cause == third.cause);
    CHECK(moved.group_effect_receipt_count() == 0);
    CHECK(moved.group_effect_receipt_base() == 0);
    assigned.reset({"l19b", 2});
    CHECK(assigned.group_effect_receipt_count() == 0);
    CHECK(assigned.group_effect_receipt_base() == 0);
}

void a_retained_prepared_cause_survives_an_older_retirement() {
    Fixture f;
    const auto first = f.drain(no::GroupEffect::Cancel, false);
    const auto next = f.drain(no::GroupEffect::Cancel, false, false);
    auto prepared = f.core.prepare_group_effect(next.cause, next.recipients[0], f.ord);
    REQUIRE(std::holds_alternative<no::PreparedMutation>(prepared));
    REQUIRE(f.core.retire_history(first.cause.ordinal) > 0);
    f.install(std::move(prepared));
    CHECK(f.core.group_effect_receipt_base() == 2);
    CHECK(f.core.group_effect_receipt_count() == 3);
    CHECK(f.core.group_effect_receipt(2).cause == next.cause);
    CHECK(f.already_applied(next.cause, next.recipients[0], false));
}

void a_prepared_effect_cannot_restore_a_retired_cause() {
    Fixture f;
    const auto drain = f.drain(no::GroupEffect::Cancel, false, false);
    auto prepared = f.core.prepare_group_effect(drain.cause, drain.recipients[0], f.ord);
    REQUIRE(std::holds_alternative<no::PreparedMutation>(prepared));
    REQUIRE(f.core.retire_history(f.core.last_ordinal()) > 0);
    const auto result = f.core.install_mutation(
        std::get<no::PreparedMutation>(std::move(prepared)));
    REQUIRE(std::holds_alternative<no::InstallError>(result));
    CHECK(std::get<no::InstallError>(result) == no::InstallError::StalePreparation);
    CHECK(f.core.group_effect_receipt_count() == 0);
    CHECK(f.core.find_live(drain.recipients[0]) != nullptr);
}

// Exercise pending addition after the first cause retires. These quantities
// belong to the request journal; they exceed the physical book's step count.
void pending_addition(bool direct, bool overflow) {
    Fixture f;
    no::Request order{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "priced", ""};
    order.trigger = no::Limit{50};
    order.group = no::Member{1, 2, no::GroupEffect::Reduce};
    const auto recipient = f.submit(order);
    const auto fill = [&](double units) {
        no::Request peer{no::Transact{units}, "peer", ""};
        peer.trigger = no::Limit{100};
        peer.group = no::Member{1, 1, no::GroupEffect::Reduce};
        const auto cause = f.fill(f.submit(peer), units);
        REQUIRE(f.core.group_recipients(cause) == std::vector<no::RequestHandle>{recipient});
        return cause;
    };
    const double first = overflow ? std::numeric_limits<double>::max() : 0x1p60;
    const auto cause = fill(first);
    f.effect(cause, recipient, direct);
    const auto head = std::get<no::DeferredGroupAdjustmentEvent>(f.core.history().back());
    CHECK(head.cause == cause && head.deferred_delta == first);
    CHECK(head.pending_after.total == first && head.pending_after.count == 1);
    REQUIRE(f.core.retire_history(std::numeric_limits<std::uint64_t>::max()) > 0);
    CHECK(f.core.retired_through() == head.ordinal - 1);
    const auto next = fill(overflow ? first : 1.0);
    if (overflow) {
        const auto check_error = [&](const auto& result) {
            const auto* error = std::get_if<no::PreparationError>(&result);
            REQUIRE(error);
            CHECK(error->code == no::CoreFailure::UnrepresentableReservation);
            CHECK(error->cause == next && error->target == recipient);
        };
        if (direct) check_error(f.core.apply_group_effect(next, recipient, f.ord));
        else check_error(f.core.prepare_group_effect(next, recipient, f.ord));
        CHECK(f.core.group_effect_receipt_count() == 1);
        CHECK(f.core.last_ordinal() == next.ordinal);
        return;
    }
    f.effect(next, recipient, direct);
    const auto delta = std::get<no::DeferredGroupAdjustmentEvent>(f.core.history().back());
    CHECK(delta.cause == next && delta.deferred_delta == 0 && !delta.previous_pending_receipt);
    const auto& before = std::get<no::PendingDeferred>(delta.pending_before);
    CHECK(before.total == first && before.count == 1 && before.tail_receipt.ordinal == head.ordinal);
    CHECK(delta.pending_after.total == first && delta.pending_after.count == 1);
    CHECK(delta.pending_after.tail_receipt == before.tail_receipt);
    no::EvaluationContext evaluation;
    evaluation.cursor.point.ordinal = f.ord + 1;
    no::TermsResolvedInput input;
    input.raw_price = input.default_resolved_price = input.terms.resolved_price = 50;
    input.terms.units = 1;
    const auto start = f.core.history_end();
    f.install(f.core.prepare_terms(recipient, evaluation, input, f.ord));
    const auto terms = std::get<no::TermsResolvedEvent>(f.core.history_at(start));
    CHECK(terms.pending_total == first && terms.effective_deduction == 1);
    CHECK(terms.prior_adjustment_ids == std::vector<no::EventId>{before.tail_receipt});
    CHECK(std::get<no::CancelledEvent>(f.core.history().back()).reason == no::CancelReason::Group);
}

std::vector<double> deferred_chain(bool retire, bool direct) {
    Fixture f;
    no::Request parent_request{no::Transact{4}, "parent", ""};
    parent_request.trigger = no::Limit{50};
    const auto parent = f.submit(std::move(parent_request));
    std::vector<no::RequestHandle> children;
    // Waiting children are not group members. Keep the recipients priced
    // and working, and resolve their size from the parent's later fill.
    for (std::int64_t cohort : {2, 3}) {
        no::Request request{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "child", ""};
        request.trigger = no::Limit{50};
        request.group = no::Member{1, cohort, no::GroupEffect::Reduce};
        children.push_back(f.submit(std::move(request)));
    }
    no::Request filler{no::Transact{1}, "filler", ""};
    filler.trigger = no::Limit{100};
    filler.group = no::Member{1, 1, no::GroupEffect::Reduce};
    const auto cause = f.fill(f.submit(std::move(filler)), 1);
    REQUIRE(f.core.group_recipients(cause) == children);
    for (const auto& child : children) f.effect(cause, child, direct);
    std::uint64_t head = 0;
    for (const auto& event : f.core.history()) {
        if (const auto* pending = std::get_if<no::DeferredGroupAdjustmentEvent>(&event)) {
            head = pending->ordinal;
            break;
        }
    }
    REQUIRE(head != 0);
    if (retire) {
        REQUIRE(f.core.retire_history(std::numeric_limits<std::uint64_t>::max()) > 0);
        CHECK(f.core.retired_through() == head - 1);
        CHECK(f.core.event_at(no::EventId{f.run, head}) != nullptr);
        CHECK(f.core.group_effect_receipt_count() == 2);
        CHECK(f.core.group_effect_receipt_base() == 2);
        retired_index_is_rejected(f.core, 0);
    }
    const auto applied = f.fill(parent, 4);
    const auto* opening = std::get_if<no::ExecutionAppliedEvent>(f.core.event_at(applied));
    REQUIRE(opening != nullptr);
    no::EvaluationContext evaluation;
    evaluation.cursor = opening->cursor;
    no::TermsResolvedInput input;
    input.raw_price = input.default_resolved_price = input.terms.resolved_price = 50;
    input.terms.units = opening->opened_units;
    std::vector<double> answer;
    for (const auto& child : children) {
        const auto start = f.core.history_end();
        f.install(f.core.prepare_terms(child, evaluation, input, f.ord));
        for (auto index = start; index < f.core.history_end(); ++index) {
            if (const auto* bound = std::get_if<no::TermsResolvedEvent>(&f.core.history_at(index))) {
                CHECK(bound->prior_adjustment_ids.size() == 1);
                answer.push_back(bound->pending_total);
                answer.push_back(bound->effective_deduction);
            }
        }
        const auto* live = f.core.find_live(child);
        REQUIRE(live != nullptr);
        REQUIRE(std::holds_alternative<no::RemainingUnits>(live->remaining));
        answer.push_back(std::get<no::RemainingUnits>(live->remaining).q);
    }
    REQUIRE(answer.size() == 6);
    return answer;
}

std::size_t live_heap_after_drains(int drains) {
    REQUIRE(global_allocation::live_bytes == 0);
    global_allocation::recording = true;
    std::size_t bytes = 0;
    {
        Fixture f;
        for (int index = 0; index < drains; ++index) {
            (void)f.drain(no::GroupEffect::Cancel, index % 2 == 0);
            REQUIRE(f.core.retire_history(f.core.last_ordinal()) > 0);
        }
        CHECK(f.core.group_effect_receipt_count() == static_cast<std::size_t>(drains) * 2);
        CHECK(f.core.group_effect_receipt_base() == f.core.group_effect_receipt_count());
        CHECK(f.core.history().empty());
        CHECK(f.core.live().empty());
        bytes = global_allocation::live_bytes;
    }
    CHECK(global_allocation::live_bytes == 0);
    global_allocation::recording = false;
    return bytes;
}

struct ConsumerRun {
    k3_book::Outcome outcome;
    std::size_t receipts = 0;
    std::size_t base = 0;
};

ConsumerRun consumer_run(const k3_book::BookConfig& config, bool window,
                         bool direct, bool every_point) {
    struct ReceiptBook : k3_book::BookHost {
        using k3_book::BookHost::BookHost;
        using k3_book::BookHost::execution_consumer;

        void on_native_run_begin() override {
            k3_book::BookHost::on_native_run_begin();
            // The shared random book leaves every member in cohort 0. Seed
            // real cross-cohort effects before its first calculation instead.
            for (const auto effect : {no::GroupEffect::Cancel, no::GroupEffect::Reduce}) {
                const std::uint64_t group = 0x4c31394200000000ULL
                    + static_cast<std::uint64_t>(effect);
                for (std::int64_t cohort : {1, 2}) {
                    no::Request sibling{no::Transact{10}, "l19b-sibling", ""};
                    sibling.trigger = no::Limit{1.0};
                    sibling.group = no::Member{group, cohort, effect};
                    REQUIRE(submit(sibling).status == no::SubmitStatus::Accepted);
                }
                no::Request filler{no::Transact{1}, "l19b-filler", ""};
                filler.trigger = no::Stop{1.0};
                filler.group = no::Member{group, 3, effect};
                REQUIRE(submit(filler).status == no::SubmitStatus::Accepted);
            }
        }
    } host(config);
    auto& consumer = as_native_consumer(host.execution_consumer());
    consumer.set_retention_override(window ? NativeEventRetention::Window
                                          : NativeEventRetention::Commands);
    consumer.set_retire_every_point(every_point);
    consumer.set_direct_mutation(direct);
    const auto tape = k3_book::make_tape(config);
    const auto spec = k3_book::make_spec(config, tape);
    REQUIRE(host.configure_native(spec).status == NativeSetupStatus::Applied);
    host.run(tape.bars.data(), static_cast<int>(tape.bars.size()));
    host.finish();
    // A run that stops early must name its error before the check fails.
    if (!host.outcome.completed || !host.outcome.error.empty())
        std::fprintf(stderr, "stopped run: window=%d direct=%d every_point=%d bars=%zu failure=%d error=%s\n",
                     window, direct, every_point, host.outcome.trace.size(),
                     static_cast<int>(host.native_state().failure.code), host.outcome.error.c_str());
    REQUIRE(host.outcome.completed);
    REQUIRE(host.outcome.error.empty());
    const auto& core = consumer.request_core();
    return {host.outcome, core.group_effect_receipt_count(), core.group_effect_receipt_base()};
}

void consumer_digests_survive_retirement() {
    for (const auto path : {k3_book::Path::None, k3_book::Path::Synthesized,
                            k3_book::Path::Lower}) {
        k3_book::BookConfig config;
        config.seed = 303;
        config.live = 20;
        config.bars = 60;
        config.calc_on_fills = true;
        config.path = path;
        const auto retained = consumer_run(config, false, false, false);
        REQUIRE(retained.receipts > 0);
        CHECK(retained.base == 0);
        for (bool direct : {false, true}) {
            for (bool stress : {false, true}) {
                const auto window = consumer_run(config, true, direct, stress);
                CHECK(window.receipts == retained.receipts);
                CHECK(window.base > 0 && window.base <= window.receipts);
                CHECK(window.outcome.trace == retained.outcome.trace);
                CHECK(window.outcome.continuation == retained.outcome.continuation);
                CHECK(window.outcome.broker == retained.outcome.broker);
                CHECK(window.outcome.trades == retained.outcome.trades);
                CHECK(window.outcome.trades_digest == retained.outcome.trades_digest);
                CHECK(window.outcome.position == retained.outcome.position);
            }
        }
    }
}
}  // namespace

int main() {
    try {
        for (bool direct : {false, true}) {
            for (auto effect : {no::GroupEffect::Cancel, no::GroupEffect::Reduce}) {
                receipt_window(effect, direct);
            }
            CHECK(deferred_chain(true, direct) == deferred_chain(false, direct));
            pending_addition(direct, false);
            pending_addition(direct, true);
        }
        a_retained_prepared_cause_survives_an_older_retirement();
        const auto small = live_heap_after_drains(64);
        const auto large = live_heap_after_drains(4096);
        CHECK(large <= small + 4096);
        std::printf("L19B receipt heap: 64 -> 4096 drains, %zu -> %zu live bytes\n", small, large);
        consumer_digests_survive_retirement();
        a_prepared_effect_cannot_restore_a_retired_cause();
    } catch (const std::exception& error) {
        ++failures;
        std::fprintf(stderr, "L19B fixture stopped: %s\n", error.what());
    }
    std::printf("test_group_receipt_retirement: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
