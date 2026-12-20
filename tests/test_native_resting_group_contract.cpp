// Bounded R2 group/validity acceptance. Real host commands and observations.
// Core section is only internal duplicate delivery, which is not a public host
// operation. No injected lots, history mutation, or test-only production hooks.
#include <pineforge/native_host.hpp>

#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {
int checks = 0, failures = 0, cases = 0;
const char* scenario = "setup";
struct StopCase {};
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(x)) {                                                                                \
            ++failures;                                                                            \
            std::printf("FAIL %s:%d %s\n", scenario, __LINE__, #x);                                \
        }                                                                                          \
    } while (0)
#define REQUIRE(x)                                                                                 \
    do {                                                                                           \
        const bool ok_ = bool(x);                                                                  \
        CHECK(ok_);                                                                                \
        if (!ok_) throw StopCase{};                                                                \
    } while (0)

constexpr int64_t T = 1736121600000LL;

void near(double actual, double expected) {
    const bool ok = std::isfinite(actual) && std::isfinite(expected)
        && std::abs(actual - expected) <= 1e-12 * std::max(1.0, std::abs(expected));
    if (!ok) std::printf("  actual=%.17g expected=%.17g\n", actual, expected);
    CHECK(ok);
}

struct Host final : NativeStrategyHost {
    std::function<void(Host&)> beginning;
    std::function<void(Host&)> calculation;
    uint64_t sequence = 0;
    void on_native_run_begin() override {
        if (beginning) beginning(*this);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (calculation) calculation(*this);
    }
    void tick(int64_t offset, double price) {
        REQUIRE(stream_push_tick(TradeTick{T + offset + 1, ++sequence, price, 1}));
        REQUIRE(native_state().kind == NativeLifecycleKind::Running);
    }
};

NativeRunSpec configuration(const char* key, uint64_t run = 1, double fee = 0) {
    NativeRunSpec s;
    // Reads its whole event record once the run has ended (V19-B).
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, run};
    s.input_tf = "1";
    s.script_tf = "1";
    s.ticker = "N";
    s.tickerid = "TEST:N";
    s.type = "crypto";
    s.currency = "USD";
    s.basecurrency = "USD";
    s.description = "R2 group acceptance";
    s.volumetype = "base";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 10000;
    s.point_value = 1;
    s.account_fx = 1;
    s.price_tick = .01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = fee;
    return s;
}

void start(Host& h, const char* key, uint64_t run = 1, double fee = 0, double first = 100) {
    REQUIRE(h.configure_native(configuration(key, run, fee)).status == NativeSetupStatus::Applied);
    auto beginning = std::exchange(h.beginning, {});
    const Bar warmup{first, first, first, first, 1, T - 60000};
    h.sequence = 0;
    REQUIRE(h.stream_begin(&warmup, 1, "1", "1"));
    REQUIRE(h.stream_push_tick(TradeTick{T, ++h.sequence, first, 0}));
    h.beginning = std::move(beginning);
    if (h.beginning) h.beginning(h);
    REQUIRE(h.native_state().kind == NativeLifecycleKind::Running);
}

void finish(Host& h) {
    REQUIRE(h.stream_end(false));
    CHECK(h.native_state().kind == NativeLifecycleKind::Completed);
}

no::Request tx(double q, const char* label = "") { return {no::Transact{q}, label, ""}; }
no::Request reduce(double q, const char* label = "") {
    return {no::Reduce{no::ExplicitUnits{q}}, label, ""};
}
no::Request event_reduce(const no::RequestHandle& parent, const char* label = "child") {
    no::Request r{no::Reduce{no::OwnerOpenedUnits{}}, label, ""};
    r.owner = no::WaitForApplied{parent};
    return r;
}
double far_open(double sign) { return sign > 0 ? 1.0 : 200.0; }
double far_close(double sign) { return sign > 0 ? 200.0 : 1.0; }

no::RequestHandle put(Host& h, const no::Request& request) {
    auto result = h.submit(request);
    REQUIRE(result.status == no::SubmitStatus::Accepted);
    REQUIRE(result.handle.has_value());
    return *result.handle;
}

template <class Event>
std::vector<Event> events(const Host& h) {
    std::vector<Event> out;
    for (const auto& row : h.native_events(0)) {
        if (row.command) {
            if (const auto* value = std::get_if<Event>(&*row.command)) out.push_back(*value);
        }
    }
    return out;
}

template <class Event>
std::vector<Event> events(const Host& h, const no::RequestHandle& handle) {
    std::vector<Event> out;
    for (const auto& event : events<Event>(h)) {
        REQUIRE(event.definition);
        if (event.definition->handle == handle) out.push_back(event);
    }
    return out;
}

std::vector<no::ExecutionAppliedEvent> fills(const Host& h, const no::RequestHandle& handle) {
    return events<no::ExecutionAppliedEvent>(h, handle);
}
std::vector<no::CancelledEvent> cancellations(const Host& h, const no::RequestHandle& handle) {
    return events<no::CancelledEvent>(h, handle);
}

void expect_reject(Host& h, const no::Request& request, no::RequestRejectReason reason) {
    const auto result = h.submit(request);
    CHECK(result.status == no::SubmitStatus::Rejected && !result.handle);
    CHECK(result.reason == reason);
    CHECK(result.event_ordinal > 0);
    const auto rejected = events<no::RejectedEvent>(h);
    REQUIRE(!rejected.empty());
    CHECK(rejected.back().reason == reason);
    CHECK(rejected.back().ordinal == result.event_ordinal);
}

static_assert(std::is_constructible_v<no::ReductionSize, no::ExplicitUnits>);
static_assert(std::is_constructible_v<no::ReductionSize, no::OwnerOpenedUnits>);
static_assert(!std::is_constructible_v<no::Transact, no::OwnerOpenedUnits>);
static_assert(!std::is_constructible_v<no::Flatten, no::OwnerOpenedUnits>);
static_assert(std::variant_size_v<no::ReductionSize> == 3);
static_assert(std::is_same_v<decltype(no::Transact::signed_units), double>);
static_assert(std::is_same_v<decltype(no::Reduce::size), no::ReductionSize>);
static_assert(std::is_empty_v<no::OwnerOpenedUnits>);
static_assert(std::is_empty_v<no::Flatten>);

// Only the member's fill cancels the other cohort. A matching label alone
// does not make a request a member.
void g1_partial_cancel_until_terminal(double sign) {
    Host h;
    start(h, sign > 0 ? "G1-partial-L" : "G1-partial-S");
    auto same = tx(sign, "alpha");
    same.comment = "same-cohort";
    same.trigger = no::Limit{far_open(sign)};
    same.group = no::Member{7, 1, no::GroupEffect::Cancel};
    const auto same_cohort = put(h, same);
    auto other = tx(sign, "alpha");
    other.comment = "other-cohort-zero";
    other.trigger = no::Limit{far_open(sign)};
    other.group = no::Member{7, 0, no::GroupEffect::Cancel};
    const auto other_cohort = put(h, other);
    auto filler = tx(sign, "alpha");
    filler.comment = "emitter";
    put(h, filler);
    h.tick(0, 100);
    REQUIRE(events<no::ExecutionAppliedEvent>(h).size() == 1);
    CHECK(cancellations(h, same_cohort).empty());
    CHECK(cancellations(h, other_cohort).empty());
    CHECK(fills(h, same_cohort).empty() && fills(h, other_cohort).empty());

    put(h, filler);
    h.tick(1, 100);
    REQUIRE(events<no::ExecutionAppliedEvent>(h).size() == 2);
    CHECK(cancellations(h, same_cohort).empty());
    CHECK(cancellations(h, other_cohort).empty());

    filler.group = no::Member{7, 1, no::GroupEffect::Cancel};
    const auto emit = put(h, filler);
    h.tick(2, 100);
    const auto ff = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(ff.size() == 3);
    CHECK(ff[2].handle() == emit);
    CHECK(ff[2].terminal);
    CHECK(ff[2].terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
    CHECK(cancellations(h, same_cohort).empty());
    // rules :87,177,179-182. expectation corrected: one group cancel -> none, because a market order is in no group.
    CHECK(cancellations(h, other_cohort).empty());

    h.tick(3, far_open(sign));
    CHECK(fills(h, same_cohort).size() == 1);
    CHECK(fills(h, other_cohort).empty());
    CHECK(cancellations(h, same_cohort).empty());
    near(h.physical_position().signed_units, sign * 4);
    finish(h);
}

// After a group deduction and two cuts the remaining order still opens
// the fractional lot specified at submission.
void compensated_group_remainder(double sign) {
    Host h;
    start(h, "group-remainder");
    put(h, tx(-sign * 2.0, "old"));
    h.tick(0, 100);
    auto target = tx(sign, "turn");
    target.intent = no::Transact::sum(sign, sign * 0.1);
    target.trigger = no::Limit{far_open(sign)};
    target.group = no::Member{3, 2, no::GroupEffect::Reduce};
    const auto handle = put(h, target);
    auto debit = tx(sign, "debit");
    debit.group = no::Member{3, 1, no::GroupEffect::Reduce};
    put(h, debit);
    h.tick(1, 100);
    const auto reductions = events<no::ReservationReducedEvent>(h, handle);
    // rules :87,177,179-182. expectation corrected: 1 -> 0, because a market debit belongs to no group.
    CHECK(reductions.empty());
    double deducted = 0.0;
    for (const auto& reduction : reductions) deducted += reduction.actual_deduction;
    // rules :87,177,179-182. expectation corrected: 1 -> 0, because no member filled.
    CHECK(deducted == 0.0);
    for (int i = 2; i <= 3; ++i) {
        put(h, reduce(0.5, "cut"));
        h.tick(i, 100);
    }
    h.tick(4, far_open(sign));
    std::vector<no::ExecutionAppliedEvent> applied;
    for (const auto& row : events<no::ExecutionAppliedEvent>(h))
        if (row.request().label == "cut" || row.handle() == handle) applied.push_back(row);
    REQUIRE(applied.size() == 3);
    CHECK(applied[0].closed_units == 0.5 && applied[0].opened_units == 0.0);
    CHECK(applied[1].closed_units == 0.5 && applied[1].opened_units == 0.0);
    // rules :87,148,177,179-182,189,192. expectation corrected: 0.1 -> 1.1, because both cuts leave the book flat.
    CHECK(applied[2].closed_units == 0.0 && applied[2].opened_units == sign * 1.1);
    // rules :87,177,179-182,189,192. expectation corrected: 0.1 -> 1.1, because the full limit opens.
    CHECK(applied[2].terminal && h.physical_position().signed_units == sign * 1.1);
    finish(h);
}

void fill_priority_uses_queue_sequence() {
    Host h;
    start(h, "fill-priority");
    auto request = tx(1.0);
    // Market before limits, then queue order at one limit (rules :150).
    request.trigger = no::Limit{100.0};
    const auto first = put(h, request);
    const auto second = put(h, request);
    const auto ahead = put(h, tx(1.0));
    h.tick(0, 100);
    const auto applied = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(applied.size() == 3);
    CHECK(applied[0].handle() == ahead && applied[1].handle() == first && applied[2].handle() == second);
    finish(h);
}

// A clipped cancel order leaves the other group's resting order live.
void clipped_cancel_leaves_reduce(double sign) {
    Host h;
    start(h, sign > 0 ? "G1-exhausted-L" : "G1-exhausted-S", 1, 2);
    put(h, tx(sign, "seed"));
    h.tick(0, 100);
    auto recipient = tx(sign, "resting");
    recipient.trigger = no::Limit{far_open(sign)};
    recipient.group = no::Member{7, 2, no::GroupEffect::Reduce};
    const auto other = put(h, recipient);
    auto closer = reduce(5, "clip");
    closer.group = no::Member{7, 1, no::GroupEffect::Cancel};
    const auto emit = put(h, closer);
    const int trades_before = h.trade_count();
    h.tick(1, 100);
    const auto ff = fills(h, emit);
    REQUIRE(ff.size() == 1);
    CHECK(ff[0].closed_units == 1 && ff[0].opened_units == 0 && ff[0].terminal);
    CHECK(ff[0].terminal_reason == no::AppliedTerminalReason::TargetExhausted);
    const auto* unused = std::get_if<no::RemainingProjectionUnits>(&ff[0].remaining_after);
    REQUIRE(unused);
    CHECK(unused->q == 4);
    CHECK(ff[0].current_ticket == 2);
    CHECK(h.trade_count() == trades_before + 1);
    CHECK(cancellations(h, other).empty());
    CHECK(events<no::ReservationReducedEvent>(h).empty());
    CHECK(fills(h, other).empty());
    CHECK(h.cancel(other).status == no::CancelStatus::Cancelled);
    near(h.physical_position().signed_units, 0);
    finish(h);
}

// The parent supplies the child's quantity without a group deduction.
void parent_binds_full_child_quantity(double sign) {
    Host h;
    start(h, sign > 0 ? "G3-L" : "G3-S", 1, 2);
    auto parent_req = tx(sign * 2, "parent");
    parent_req.group = no::Member{7, 1, no::GroupEffect::Reduce};
    const auto parent = put(h, parent_req);
    auto child_req = event_reduce(parent);
    child_req.trigger = no::Limit{far_close(sign)};
    child_req.group = no::Member{7, 2, no::GroupEffect::Cancel};
    const auto child = put(h, child_req);
    h.tick(0, 100);
    const auto pf = fills(h, parent);
    REQUIRE(pf.size() == 1);
    CHECK(pf[0].opened_units == sign * 2 && pf[0].closed_units == 0 && pf[0].terminal);
    CHECK(pf[0].filled_working == 2);
    CHECK(fills(h, child).empty());
    CHECK(events<no::ReservationReducedEvent>(h).empty());
    CHECK(events<no::DeferredGroupAdjustmentEvent>(h).empty());
    const auto bound = events<no::QuantityBoundEvent>(h, child);
    REQUIRE(bound.size() == 1);
    CHECK(bound[0].source.ordinal == pf[0].ordinal);
    CHECK(bound[0].source_units == 2);
    CHECK(bound[0].pending_total == 0 && bound[0].effective_deduction == 0);
    CHECK(bound[0].prior_adjustment_ids.empty());
    const auto* remaining = std::get_if<no::RemainingProjectionUnits>(&bound[0].remaining);
    REQUIRE(remaining);
    CHECK(remaining->q == 2);
    const auto armed = events<no::ArmedEvent>(h, child);
    REQUIRE(armed.size() == 1);
    REQUIRE(armed[0].quantity_resolution);
    CHECK(armed[0].quantity_resolution->ordinal == bound[0].ordinal);
    CHECK(armed[0].ordinal == bound[0].ordinal + 1);
    CHECK(cancellations(h, child).empty());
    CHECK(h.trade_count() == 0);
    CHECK(fills(h, child).empty());
    near(h.physical_position().signed_units, sign * 2);
    near(h.native_marked_equity(100), 9998);
    finish(h);
}

// A larger fill in a reduce group cannot consume a cancel group's units.
void larger_reduce_leaves_cancel(double sign) {
    Host h;
    start(h, sign > 0 ? "G4-L" : "G4-S", 1, 2);
    auto waiting = tx(sign * 2, "units2");
    waiting.trigger = no::Limit{far_open(sign)};
    waiting.group = no::Member{7, 2, no::GroupEffect::Cancel};
    const auto recipient = put(h, waiting);
    auto emit = tx(sign * 5, "delta5");
    emit.group = no::Member{7, 1, no::GroupEffect::Reduce};
    const auto filler = put(h, emit);
    h.tick(0, 100);
    const auto ff = fills(h, filler);
    REQUIRE(ff.size() == 1);
    CHECK(ff[0].filled_working == 5 && ff[0].opened_units == sign * 5);
    CHECK(ff[0].current_ticket == 2);
    CHECK(fills(h, recipient).empty());
    CHECK(events<no::ReservationReducedEvent>(h).empty());
    CHECK(cancellations(h, recipient).empty());
    const auto cancel = h.cancel(recipient);
    CHECK(cancel.status == no::CancelStatus::Cancelled);
    const auto ce = cancellations(h, recipient);
    REQUIRE(ce.size() == 1);
    CHECK(ce[0].reason == no::CancelReason::User);
    // derived from rule 14: the other kind's fill did not cancel this order.
    // Rule 8 leaves cancellation to the user. The native receipt names
    // that command as its own cause.
    REQUIRE(ce[0].cause);
    CHECK(ce[0].cause->run == recipient.run);
    CHECK(ce[0].cause->ordinal == cancel.event_ordinal);
    const auto* unexecuted = std::get_if<no::RemainingProjectionUnits>(&ce[0].unexecuted);
    REQUIRE(unexecuted);
    CHECK(unexecuted->q == 2);
    CHECK(h.trade_count() == 0);
    h.tick(1, far_open(sign));
    CHECK(fills(h, recipient).empty());
    CHECK(events<no::ReservationReducedEvent>(h).empty());
    CHECK(cancellations(h, recipient).size() == 1);
    near(h.physical_position().signed_units, sign * 5);
    near(h.native_marked_equity(100), 9998);
    finish(h);
}

// Rules :179-180. Only a priced fill affects standing peers. Neither
// fill can deduct from waiting children or their later successors.
void g7_two_recipients_and_later_successor(double sign, no::Trigger trigger) {
    Host h;
    start(h, sign > 0 ? "G7-L" : "G7-S");
    auto parent_req = tx(sign * 5, "parent");
    parent_req.trigger = no::Stop{100 + sign * 5};
    const auto parent = put(h, parent_req);
    auto c1 = event_reduce(parent, "first");
    c1.trigger = no::Limit{far_close(sign)};
    c1.group = no::Member{7, 2, no::GroupEffect::Reduce};
    const auto first = put(h, c1);
    auto c2 = event_reduce(parent, "second");
    c2.trigger = no::Limit{far_close(sign)};
    c2.group = no::Member{7, 3, no::GroupEffect::Reduce};
    const auto second = put(h, c2);
    // Only standing prices participate (rules :179-180). The two waiting
    // children have the same group and cohorts but no live prices yet.
    const bool priced = std::holds_alternative<no::Limit>(trigger);
    std::vector<no::RequestHandle> peers;
    if (priced) {
        auto peer = tx(sign * 5, "peer");
        peer.trigger = no::Limit{far_open(sign)};
        peer.group = c1.group;
        peers.push_back(put(h, peer));
        peer.group = c2.group;
        peers.push_back(put(h, peer));
    }
    auto f10 = tx(sign * 2, "F10");
    f10.trigger = trigger;
    f10.group = no::Member{7, 1, no::GroupEffect::Reduce};
    const auto filler = put(h, f10);

    h.tick(0, 100);
    const auto ff = fills(h, filler);
    REQUIRE(ff.size() == 1);
    CHECK(fills(h, parent).empty());
    const auto reduced = events<no::ReservationReducedEvent>(h);
    if (priced) {
        REQUIRE(reduced.size() == 2);
        CHECK(reduced[0].cause.ordinal == ff[0].ordinal && reduced[1].cause.ordinal == ff[0].ordinal);
        CHECK(reduced[0].recipient == peers[0] && reduced[1].recipient == peers[1]);
        CHECK(reduced[0].actual_deduction == 2 && reduced[1].actual_deduction == 2);
        CHECK(reduced[0].ordinal != reduced[1].ordinal);
        for (const auto& row : reduced) {
            CHECK(row.before.q == 5);
            const auto* remaining = std::get_if<no::RemainingProjectionUnits>(&row.after);
            REQUIRE(remaining);
            CHECK(remaining->q == 3);
        }
    }
    auto deferred = events<no::DeferredGroupAdjustmentEvent>(h);
    // rules :179-180. expectation corrected: 2 -> 0, because neither child is standing.
    REQUIRE(deferred.size() == 0);

    auto successor_req = event_reduce(parent, "second");
    successor_req.comment = "reused-text";
    successor_req.trigger = no::Limit{far_close(sign)};
    successor_req.group = no::Member{7, 3, no::GroupEffect::Reduce};
    const auto replaced = h.replace(second, successor_req);
    REQUIRE(replaced.status == no::ReplaceStatus::Replaced);
    REQUIRE(replaced.successor);
    const auto successor = *replaced.successor;
    CHECK(successor.incarnation != second.incarnation);
    if (priced) CHECK(events<no::ReservationReducedEvent>(h).size() == 2);
    REQUIRE(events<no::DeferredGroupAdjustmentEvent>(h).size() == 0);
    CHECK(cancellations(h, first).empty());

    h.tick(1, 100 + sign * 5);
    const auto pf = fills(h, parent);
    REQUIRE(pf.size() == 1);
    CHECK(pf[0].opened_units == sign * 5);
    if (priced) CHECK(events<no::ReservationReducedEvent>(h).size() == 2);
    REQUIRE(events<no::DeferredGroupAdjustmentEvent>(h).size() == 0);
    const auto first_bound = events<no::QuantityBoundEvent>(h, first);
    const auto successor_bound = events<no::QuantityBoundEvent>(h, successor);
    REQUIRE(first_bound.size() == 1);
    REQUIRE(successor_bound.size() == 1);
    CHECK(first_bound[0].source.ordinal == pf[0].ordinal);
    CHECK(first_bound[0].source_units == 5);
    // rules :179-180. expectation corrected: 2/2/1/3 -> 0/0/0/5, because the child joins at the parent fill.
    CHECK(first_bound[0].pending_total == 0 && first_bound[0].effective_deduction == 0);
    REQUIRE(first_bound[0].prior_adjustment_ids.size() == 0);
    const auto* first_left = std::get_if<no::RemainingProjectionUnits>(&first_bound[0].remaining);
    REQUIRE(first_left);
    CHECK(first_left->q == 5);
    CHECK(successor_bound[0].source.ordinal == pf[0].ordinal);
    CHECK(successor_bound[0].source_units == 5);
    CHECK(successor_bound[0].pending_total == 0 && successor_bound[0].effective_deduction == 0);
    CHECK(successor_bound[0].prior_adjustment_ids.empty());
    const auto* successor_left =
            std::get_if<no::RemainingProjectionUnits>(&successor_bound[0].remaining);
    REQUIRE(successor_left);
    CHECK(successor_left->q == 5);
    CHECK(events<no::QuantityBoundEvent>(h, second).empty());
    CHECK(fills(h, first).empty() && fills(h, successor).empty());
    CHECK(cancellations(h, first).empty() && cancellations(h, successor).empty());
    near(h.physical_position().signed_units, sign * 7);
    finish(h);
}

void v1_representable_owner_action_size() {
    Host h;
    start(h, "V1-matrix");
    auto independent_tx = tx(1, "I-Tx");
    independent_tx.trigger = no::Limit{far_open(1)};
    CHECK(put(h, independent_tx).incarnation != 0);
    auto independent_rd = reduce(1, "I-Rd");
    independent_rd.trigger = no::Limit{far_close(1)};
    CHECK(put(h, independent_rd).incarnation != 0);
    auto independent_fl = no::Request{no::Flatten{}, "I-Fl", ""};
    independent_fl.trigger = no::Limit{far_close(1)};
    CHECK(put(h, independent_fl).incarnation != 0);
    no::Request independent_oo{no::Reduce{no::OwnerOpenedUnits{}}, "I-Rd-OO", ""};
    expect_reject(h, independent_oo, no::RequestRejectReason::InvalidQuantityBasis);

    auto live_parent = tx(1, "wait-parent");
    live_parent.trigger = no::Limit{far_open(1)};
    const auto parent = put(h, live_parent);
    auto wait_tx = tx(1, "W-Tx");
    wait_tx.owner = no::WaitForApplied{parent};
    expect_reject(h, wait_tx, no::RequestRejectReason::InvalidOwner);
    auto wait_rd = reduce(1, "W-Rd");
    wait_rd.owner = no::WaitForApplied{parent};
    CHECK(put(h, wait_rd).incarnation != 0);
    CHECK(put(h, event_reduce(parent, "W-Rd-OO")).incarnation != 0);
    auto wait_fl = no::Request{no::Flatten{}, "W-Fl", ""};
    wait_fl.owner = no::WaitForApplied{parent};
    CHECK(put(h, wait_fl).incarnation != 0);

    auto bad_group = tx(1, "g0");
    bad_group.group = no::Member{0, 1, no::GroupEffect::Cancel};
    expect_reject(h, bad_group, no::RequestRejectReason::InvalidGroup);
    auto bad_effect = tx(1, "ge");
    bad_effect.group = no::Member{3, 0, static_cast<no::GroupEffect>(9)};
    expect_reject(h, bad_effect, no::RequestRejectReason::InvalidGroup);
    auto zero_rd = reduce(0, "zero");
    expect_reject(h, zero_rd, no::RequestRejectReason::InvalidQuantity);
    auto zero_tx = tx(0, "zero-tx");
    expect_reject(h, zero_tx, no::RequestRejectReason::InvalidQuantity);
    finish(h);

    Host bind_host;
    start(bind_host, "V1-bind");
    const auto opener = put(bind_host, tx(1, "opener"));
    bind_host.tick(0, 100);
    const auto opened = fills(bind_host, opener);
    REQUIRE(opened.size() == 1);
    const int64_t cycle = opened[0].cycle_after;
    REQUIRE(cycle > 0);
    auto bind_rd = reduce(1, "B-Rd");
    bind_rd.owner = no::BindOpening{opener, cycle};
    CHECK(put(bind_host, bind_rd).incarnation != 0);
    auto bind_fl = no::Request{no::Flatten{}, "B-Fl", ""};
    bind_fl.owner = no::BindOpening{opener, cycle};
    CHECK(put(bind_host, bind_fl).incarnation != 0);
    auto bind_oo = no::Request{no::Reduce{no::OwnerOpenedUnits{}}, "B-Rd-OO", ""};
    bind_oo.owner = no::BindOpening{opener, cycle};
    expect_reject(bind_host, bind_oo, no::RequestRejectReason::InvalidQuantityBasis);
    auto bind_tx = tx(1, "B-Tx");
    bind_tx.owner = no::BindOpening{opener, cycle};
    expect_reject(bind_host, bind_tx, no::RequestRejectReason::InvalidOwner);
    finish(bind_host);

    Host grid;
    auto spec = configuration("V1-grid");
    spec.quantity_grid = 1.0;
    REQUIRE(grid.configure_native(spec).status == NativeSetupStatus::Applied);
    const Bar warmup{100, 100, 100, 100, 1, T - 60000};
    REQUIRE(grid.stream_begin(&warmup, 1, "1", "1"));
    REQUIRE(grid.stream_push_tick(TradeTick{T, ++grid.sequence, 100, 0}));
    expect_reject(grid, tx(1.5, "off-grid"), no::RequestRejectReason::OffGrid);
    finish(grid);
}

void v3_rejection_precedence() {
    Host h;
    start(h, "V3-precedence");
    const auto opener = put(h, tx(1, "lot"));
    h.tick(0, 100);
    const auto opened = fills(h, opener);
    REQUIRE(opened.size() == 1);
    const int64_t cycle = opened[0].cycle_after;

    auto qty_then_trig = reduce(0, "qty-first");
    qty_then_trig.trigger = no::Stop{0};
    expect_reject(h, qty_then_trig, no::RequestRejectReason::InvalidQuantity);

    auto trig_then_owner = tx(1, "trig-first");
    trig_then_owner.trigger = no::Stop{-1.0};
    trig_then_owner.owner = no::WaitForApplied{no::RequestHandle{{"V3-precedence", 1}, 0}};
    expect_reject(h, trig_then_owner, no::RequestRejectReason::InvalidTrigger);

    auto owner_then_group = tx(1, "owner-first");
    owner_then_group.owner = no::WaitForApplied{no::RequestHandle{{"V3-precedence", 1}, 99}};
    owner_then_group.group = no::Member{0, 0, no::GroupEffect::Cancel};
    expect_reject(h, owner_then_group, no::RequestRejectReason::InvalidOwner);

    auto bind_tx = tx(1, "bind-tx");
    bind_tx.owner = no::BindOpening{opener, cycle};
    expect_reject(h, bind_tx, no::RequestRejectReason::InvalidOwner);

    auto bad_owner_oo = no::Request{no::Reduce{no::OwnerOpenedUnits{}}, "bind-oo-dead", ""};
    bad_owner_oo.owner = no::BindOpening{opener, 0};
    expect_reject(h, bad_owner_oo, no::RequestRejectReason::InvalidOwner);

    auto valid_owner_oo = no::Request{no::Reduce{no::OwnerOpenedUnits{}}, "bind-oo-live", ""};
    valid_owner_oo.owner = no::BindOpening{opener, cycle};
    expect_reject(h, valid_owner_oo, no::RequestRejectReason::InvalidQuantityBasis);

    auto nan_stop = tx(1, "nan");
    nan_stop.trigger = no::Stop{std::numeric_limits<double>::quiet_NaN()};
    expect_reject(h, nan_stop, no::RequestRejectReason::InvalidTrigger);
    const auto rejected = events<no::RejectedEvent>(h);
    REQUIRE(!rejected.empty());
    const auto* stop = std::get_if<no::Stop>(&rejected.back().request.trigger);
    REQUIRE(stop);
    CHECK(std::isnan(stop->price));
    finish(h);
}

void v4_self_wait_and_invalid_trigger_preserve_dependents() {
    Host h;
    start(h, "V4-self-wait");
    auto parent_req = tx(1, "parent");
    parent_req.trigger = no::Limit{far_open(1)};
    const auto parent = put(h, parent_req);
    auto child_req = reduce(1, "child");
    child_req.owner = no::WaitForApplied{parent};
    child_req.trigger = no::Limit{far_close(1)};
    const auto child = put(h, child_req);
    auto grandchild_req = reduce(1, "grandchild");
    grandchild_req.owner = no::WaitForApplied{child};
    const auto grandchild = put(h, grandchild_req);

    auto self_wait = reduce(1, "self");
    self_wait.owner = no::WaitForApplied{parent};
    const auto self = h.replace(parent, self_wait);
    CHECK(self.status == no::ReplaceStatus::ReplaceRejected);
    CHECK(self.reason == no::RequestRejectReason::InvalidOwner);
    CHECK(!self.successor);
    const auto owner_reject = events<no::ReplaceRejectedEvent>(h);
    REQUIRE(!owner_reject.empty());
    CHECK(owner_reject.back().reason == no::RequestRejectReason::InvalidOwner);
    CHECK(owner_reject.back().target() == parent);

    auto bad_trig = tx(1, "bad-stop");
    bad_trig.trigger = no::Stop{-1.0};
    const auto trig = h.replace(parent, bad_trig);
    CHECK(trig.status == no::ReplaceStatus::ReplaceRejected);
    CHECK(trig.reason == no::RequestRejectReason::InvalidTrigger);
    CHECK(!trig.successor);

    auto still_parent = tx(1, "still-live");
    still_parent.trigger = no::Stop{-1.0};
    const auto parent_probe = h.replace(parent, still_parent);
    CHECK(parent_probe.status == no::ReplaceStatus::ReplaceRejected);
    CHECK(parent_probe.reason == no::RequestRejectReason::InvalidTrigger);
    auto still_child = reduce(1, "child-live");
    still_child.trigger = no::Stop{-1.0};
    const auto child_probe = h.replace(child, still_child);
    CHECK(child_probe.status == no::ReplaceStatus::ReplaceRejected);
    CHECK(child_probe.reason == no::RequestRejectReason::InvalidTrigger);
    auto still_grand = reduce(1, "grand-live");
    still_grand.trigger = no::Stop{-1.0};
    const auto grand_probe = h.replace(grandchild, still_grand);
    CHECK(grand_probe.status == no::ReplaceStatus::ReplaceRejected);
    CHECK(grand_probe.reason == no::RequestRejectReason::InvalidTrigger);
    CHECK(events<no::ReplacedEvent>(h).empty());
    CHECK(cancellations(h, parent).empty());
    CHECK(cancellations(h, child).empty());
    CHECK(cancellations(h, grandchild).empty());
    finish(h);
}

void v4_foreign_invalid_nonworking_beat_candidate() {
    Host h;
    start(h, "V4-target-first");
    auto live_req = tx(1, "live");
    live_req.trigger = no::Limit{far_open(1)};
    const auto live = put(h, live_req);
    auto bad = tx(1, "candidate");
    bad.trigger = no::Stop{-1.0};

    no::RequestHandle foreign{{"other-run", 1}, live.incarnation};
    const auto foreign_result = h.replace(foreign, bad);
    CHECK(foreign_result.status == no::ReplaceStatus::InvalidHandle);
    CHECK(!foreign_result.reason);
    const auto invalid = events<no::InvalidHandleEvent>(h);
    REQUIRE(!invalid.empty());
    CHECK(invalid.back().target.run.session_key == "other-run");
    REQUIRE(invalid.back().attempted);
    CHECK(std::holds_alternative<no::Stop>(invalid.back().attempted->trigger));

    no::RequestHandle zero{{"V4-target-first", 1}, 0};
    const auto zero_result = h.replace(zero, bad);
    CHECK(zero_result.status == no::ReplaceStatus::InvalidHandle);

    const auto filled = put(h, tx(1, "fill-me"));
    h.tick(0, 100);
    REQUIRE(fills(h, filled).size() == 1);
    const auto dead = h.replace(filled, bad);
    CHECK(dead.status == no::ReplaceStatus::NotWorking);
    CHECK(!dead.reason);
    const auto not_working = events<no::NotWorkingEvent>(h);
    REQUIRE(!not_working.empty());
    CHECK(not_working.back().target == filled);
    REQUIRE(not_working.back().attempted);
    CHECK(std::holds_alternative<no::Stop>(not_working.back().attempted->trigger));

    const auto live_probe = h.replace(live, bad);
    CHECK(live_probe.status == no::ReplaceStatus::ReplaceRejected);
    CHECK(live_probe.reason == no::RequestRejectReason::InvalidTrigger);
    CHECK(events<no::ReplacedEvent>(h).empty());
    finish(h);
}

// Internal duplicate delivery is not a public host operation.
void core_duplicate_delivery_and_successor_exclusion(no::Trigger trigger) {
    const no::RunIdentity run{"group-core", 1};
    no::WorkingRequestCore core(run);
    uint64_t inc = 1;
    uint64_t ord = 1;
    auto parent_req = tx(5, "parent");
    parent_req.trigger = no::Limit{50};
    const auto parent = core.submit(parent_req, 0, inc, ord);
    REQUIRE(parent.status == no::SubmitStatus::Accepted);
    const bool priced = std::holds_alternative<no::Limit>(trigger);
    const auto member = [&](const char* label) {
        auto request = event_reduce(*parent.handle, label);
        if (priced) {
            request = no::Request{no::HostSized{no::HostSizedKind::Open, no::Side::Long}, label, ""};
            request.trigger = no::Limit{50};
        }
        return request;
    };
    auto first_req = member("first");
    first_req.group = no::Member{7, 2, no::GroupEffect::Reduce};
    const auto first = core.submit(first_req, 0, inc, ord);
    REQUIRE(first.status == no::SubmitStatus::Accepted);
    auto second_req = member("second");
    second_req.group = no::Member{7, 3, no::GroupEffect::Reduce};
    const auto second = core.submit(second_req, 0, inc, ord);
    REQUIRE(second.status == no::SubmitStatus::Accepted);
    auto filler_req = tx(2, "F10");
    filler_req.trigger = trigger;
    filler_req.group = no::Member{7, 1, no::GroupEffect::Reduce};
    const auto filler = core.submit(filler_req, 0, inc, ord);
    REQUIRE(filler.status == no::SubmitStatus::Accepted);

    auto eval = core.prepare_evaluation(*filler.handle,
                                        [] {
                                            no::EvaluationContext ctx;
                                            ctx.cursor.point.ordinal = 20;
                                            ctx.cursor.point.effective_time_ms = 1000;
                                            ctx.cursor.point.provenance =
                                                    NativePriceProvenance::ObservedPrint;
                                            ctx.driver_class = no::DriverEligibilityClass::ObservedPrint;
                                            ctx.existing_matching_bit = true;
                                            return ctx;
                                        }(),
                                        [] {
                                            no::TargetObservation obs;
                                            obs.current_position = no::PositionFlat{};
                                            return obs;
                                        }(),
                                        ord);
    REQUIRE(std::holds_alternative<no::PreparedMutation>(eval));
    auto eval_installed = core.install_mutation(std::get<no::PreparedMutation>(std::move(eval)));
    REQUIRE(std::holds_alternative<no::Installed>(eval_installed));
    ord += std::get<no::Installed>(eval_installed).events.count;

    no::ExecutionProposal proposal;
    const auto* live = core.find_live(*filler.handle);
    REQUIRE(live);
    proposal.cursor.point.ordinal = std::get<no::AllowanceUnits>(live->allowance).point_ordinal;
    proposal.cursor.point.effective_time_ms = 1000;
    proposal.raw_price = 100;
    proposal.resolved_price = 100;
    proposal.physical_action = no::Transact{2};
    proposal.inspected_opened_units = 2;
    proposal.inspected_current_ticket = 1;
    auto prep = core.prepare_execution(*filler.handle, proposal, ord);
    REQUIRE(std::holds_alternative<no::PreparedExecution>(prep));
    no::CommittedExecutionFacts facts;
    facts.result.status = execution::Status::Applied;
    facts.result.opened_units = 2;
    facts.result.current_ticket = 1;
    facts.cycle_after = 1;
    facts.post_target.current_position = no::PositionNonflat{1, no::Side::Long};
    facts.committed_action = no::Transact{2};
    auto installed = core.install_execution(std::get<no::PreparedExecution>(std::move(prep)), facts);
    REQUIRE(std::holds_alternative<no::Installed>(installed));
    ord += std::get<no::Installed>(installed).events.count;
    const auto* applied = std::get_if<no::ExecutionAppliedEvent>(&core.history().back());
    REQUIRE(applied);
    const no::EventId cause{run, applied->ordinal};

    auto recipients = core.group_recipients(cause);
    if (!priced) {
        // rules :179 (here :514). expectation corrected: 2 -> 0 recipients, because a market transaction joins no reduce group.
        REQUIRE(recipients.size() == 0);

        // rules :179 (here :514). expectation corrected: mutations -> no transition, because a market transaction joins no reduce group.
        const std::size_t before_delivery = core.history().size();
        const uint64_t ord_before_delivery = ord;
        auto d1 = core.prepare_group_effect(cause, *first.handle, ord);
        REQUIRE(std::holds_alternative<no::NoChange>(d1));
        CHECK(std::get<no::NoChange>(d1).reason == no::NoChangeReason::NoTransition);
        auto d2 = core.prepare_group_effect(cause, *second.handle, ord);
        REQUIRE(std::holds_alternative<no::NoChange>(d2));
        CHECK(std::get<no::NoChange>(d2).reason == no::NoChangeReason::NoTransition);

        // rules :179 (here :514). expectation corrected: already applied -> no transition, because a market transaction joins no reduce group.
        auto replay_first = core.prepare_group_effect(cause, *first.handle, ord);
        REQUIRE(std::holds_alternative<no::NoChange>(replay_first));
        CHECK(std::get<no::NoChange>(replay_first).reason == no::NoChangeReason::NoTransition);
        auto replay_second = core.prepare_group_effect(cause, *second.handle, ord);
        REQUIRE(std::holds_alternative<no::NoChange>(replay_second));
        CHECK(std::get<no::NoChange>(replay_second).reason == no::NoChangeReason::NoTransition);
        CHECK(core.history().size() == before_delivery);
        CHECK(ord == ord_before_delivery);

        auto successor_req = no::Request{no::Reduce{no::OwnerOpenedUnits{}}, "second", ""};
        successor_req.owner = no::WaitForApplied{*parent.handle};
        successor_req.group = no::Member{7, 3, no::GroupEffect::Reduce};
        const auto successor = core.replace(*second.handle, successor_req, 0, inc, ord);
        REQUIRE(successor.status == no::ReplaceStatus::Replaced);
        REQUIRE(successor.successor);
        auto after_replace = core.group_recipients(cause);
        // rules :179 (here :514). expectation corrected: 1 -> 0 recipients, because a market transaction joins no reduce group.
        REQUIRE(after_replace.size() == 0);
        auto late = core.prepare_group_effect(cause, *successor.successor, ord);
        REQUIRE(std::holds_alternative<no::NoChange>(late));
        CHECK(std::get<no::NoChange>(late).reason == no::NoChangeReason::NoTransition);
        CHECK(core.history().size() == before_delivery + 1);
        // rules :179 (here :514). expectation corrected: already applied -> no transition, because a market transaction joins no reduce group.
        auto replay_dead = core.prepare_group_effect(cause, *second.handle, ord);
        REQUIRE(std::holds_alternative<no::NoChange>(replay_dead));
        CHECK(std::get<no::NoChange>(replay_dead).reason == no::NoChangeReason::NoTransition);
        CHECK(core.find_live(*first.handle));
        CHECK(!core.find_live(*second.handle));
        CHECK(core.find_live(*successor.successor));
        return;
    }
    REQUIRE(recipients.size() == 2);
    CHECK(recipients[0] == *first.handle);
    CHECK(recipients[1] == *second.handle);

    auto d1 = core.prepare_group_effect(cause, *first.handle, ord);
    REQUIRE(std::holds_alternative<no::PreparedMutation>(d1));
    auto d1i = core.install_mutation(std::get<no::PreparedMutation>(std::move(d1)));
    REQUIRE(std::holds_alternative<no::Installed>(d1i));
    ord += std::get<no::Installed>(d1i).events.count;
    REQUIRE(std::holds_alternative<no::DeferredGroupAdjustmentEvent>(core.history().back()));
    const auto adjustment = std::get<no::DeferredGroupAdjustmentEvent>(core.history().back());
    CHECK(adjustment.cause == cause && adjustment.recipient == *first.handle);
    CHECK(adjustment.deferred_delta == 2);
    auto d2 = core.prepare_group_effect(cause, *second.handle, ord);
    REQUIRE(std::holds_alternative<no::PreparedMutation>(d2));
    auto d2i = core.install_mutation(std::get<no::PreparedMutation>(std::move(d2)));
    REQUIRE(std::holds_alternative<no::Installed>(d2i));
    ord += std::get<no::Installed>(d2i).events.count;
    REQUIRE(std::holds_alternative<no::DeferredGroupAdjustmentEvent>(core.history().back()));
    const auto other = std::get<no::DeferredGroupAdjustmentEvent>(core.history().back());
    CHECK(other.cause == cause && other.recipient == *second.handle);
    CHECK(other.deferred_delta == 2 && other.ordinal != adjustment.ordinal);

    const std::size_t after_both = core.history().size();
    const uint64_t ord_before_replay = ord;
    auto replay_first = core.prepare_group_effect(cause, *first.handle, ord);
    REQUIRE(std::holds_alternative<no::NoChange>(replay_first));
    CHECK(std::get<no::NoChange>(replay_first).reason == no::NoChangeReason::AlreadyApplied);
    auto replay_second = core.prepare_group_effect(cause, *second.handle, ord);
    REQUIRE(std::holds_alternative<no::NoChange>(replay_second));
    CHECK(std::get<no::NoChange>(replay_second).reason == no::NoChangeReason::AlreadyApplied);
    CHECK(core.history().size() == after_both);
    CHECK(ord == ord_before_replay);

    auto successor_req = second_req;
    successor_req.comment = "reused-text";
    const auto successor = core.replace(*second.handle, successor_req, 0, inc, ord);
    REQUIRE(successor.status == no::ReplaceStatus::Replaced);
    REQUIRE(successor.successor);
    auto after_replace = core.group_recipients(cause);
    REQUIRE(after_replace.size() == 1);
    CHECK(after_replace[0] == *first.handle);
    auto late = core.prepare_group_effect(cause, *successor.successor, ord);
    REQUIRE(std::holds_alternative<no::PreparationError>(late));
    CHECK(std::get<no::PreparationError>(late).code == no::CoreFailure::InvalidCause);
    CHECK(core.history().size() == after_both + 1);
    auto replay_dead = core.prepare_group_effect(cause, *second.handle, ord);
    REQUIRE(std::holds_alternative<no::NoChange>(replay_dead));
    CHECK(std::get<no::NoChange>(replay_dead).reason == no::NoChangeReason::AlreadyApplied);
    CHECK(core.find_live(*first.handle));
    CHECK(!core.find_live(*second.handle));
    CHECK(core.find_live(*successor.successor));

    // Resolve the same size on both handles. Only the surviving original
    // member may charge the earlier receipt.
    const auto resolve = [&](const no::RequestHandle& handle) {
        no::EvaluationContext at;
        at.cursor.point.ordinal = ord++;
        at.cursor.point.effective_time_ms = 2000;
        at.cursor.point.provenance = NativePriceProvenance::ObservedPrint;
        at.driver_class = no::DriverEligibilityClass::ObservedPrint;
        at.existing_matching_bit = true;
        auto evaluation = core.apply_evaluation(handle, at, facts.post_target, ord);
        REQUIRE(std::holds_alternative<no::Installed>(evaluation));
        ord += std::get<no::Installed>(evaluation).events.count;
        no::TermsResolvedInput input;
        input.raw_price = input.default_resolved_price = input.terms.resolved_price = 50;
        input.terms.units = 5;
        auto binding = core.apply_terms(handle, at, input, ord);
        REQUIRE(std::holds_alternative<no::Installed>(binding));
        ord += std::get<no::Installed>(binding).events.count;
        REQUIRE(std::holds_alternative<no::TermsResolvedEvent>(core.history().back()));
        return std::get<no::TermsResolvedEvent>(core.history().back());
    };
    const auto original = resolve(*first.handle);
    CHECK(original.pending_total == 2 && original.effective_deduction == 2);
    REQUIRE(original.prior_adjustment_ids.size() == 1);
    CHECK(original.prior_adjustment_ids[0].ordinal == adjustment.ordinal);
    REQUIRE(std::holds_alternative<no::RemainingProjectionUnits>(original.remaining_after));
    CHECK(std::get<no::RemainingProjectionUnits>(original.remaining_after).q == 3);
    const auto replacement = resolve(*successor.successor);
    CHECK(replacement.pending_total == 0 && replacement.effective_deduction == 0);
    CHECK(replacement.prior_adjustment_ids.empty());
    REQUIRE(std::holds_alternative<no::RemainingProjectionUnits>(replacement.remaining_after));
    CHECK(std::get<no::RemainingProjectionUnits>(replacement.remaining_after).q == 5);
}

void run_case(const char* name, const std::function<void()>& body) {
    scenario = name;
    ++cases;
    const int previous = failures;
    try {
        body();
    } catch (const StopCase&) {
    } catch (const std::exception& e) {
        ++failures;
        std::printf("FAIL %s unexpected exception: %s\n", name, e.what());
    } catch (...) {
        ++failures;
        std::printf("FAIL %s unexpected nonstandard exception\n", name);
    }
    std::printf("%s %s\n", failures == previous ? "PASS" : "FAIL", name);
}
}  // namespace

int main() {
    run_case("common fill priority and queue sequence", fill_priority_uses_queue_sequence);
    for (double sign : {1.0, -1.0}) {
        run_case("group deduction and partial fill preserve the final fraction",
                 [&] { compensated_group_remainder(sign); });
        run_case(sign > 0 ? "G1 long partial Cancel silent until terminal"
                          : "G1 short partial Cancel silent until terminal",
                 [&] { g1_partial_cancel_until_terminal(sign); });
        run_case(sign > 0 ? "long clipped cancel leaves reduce working"
                          : "short clipped cancel leaves reduce working",
                 [&] { clipped_cancel_leaves_reduce(sign); });
        run_case(sign > 0 ? "long parent binds full child quantity"
                          : "short parent binds full child quantity",
                 [&] { parent_binds_full_child_quantity(sign); });
        run_case(sign > 0 ? "long larger reduce leaves cancel working"
                          : "short larger reduce leaves cancel working",
                 [&] { larger_reduce_leaves_cancel(sign); });
        run_case(sign > 0 ? "G7 long two recipients and later successor"
                          : "G7 short two recipients and later successor",
                 [&] { g7_two_recipients_and_later_successor(sign, no::Limit{100}); });
        run_case(sign > 0 ? "G7 long market excludes children" : "G7 short market excludes children",
                 [&] { g7_two_recipients_and_later_successor(sign, no::Market{}); });
    }
    run_case("only closing requests can wait on an owner", [] { v1_representable_owner_action_size(); });
    run_case("V3 rejection precedence", [] { v3_rejection_precedence(); });
    run_case("a self-wait replacement preserves the predecessor and its closing dependents",
             [] { v4_self_wait_and_invalid_trigger_preserve_dependents(); });
    run_case("V4 foreign/invalid/nonworking replace target beats candidate",
             [] { v4_foreign_invalid_nonworking_beat_candidate(); });
    run_case("G7 core duplicate key and successor exclusion",
             [] { core_duplicate_delivery_and_successor_exclusion(no::Limit{100}); });
    run_case("G7 market cause has no group transition",
             [] { core_duplicate_delivery_and_successor_exclusion(no::Market{}); });
    std::printf("%s native resting group contract: %d cases, %d checks, %d failures\n",
                failures ? "FAIL" : "PASS", cases, checks, failures);
    return failures ? 1 : 0;
}
