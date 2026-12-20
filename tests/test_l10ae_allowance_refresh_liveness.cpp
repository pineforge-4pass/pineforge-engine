// A close can refresh only while its bound cycle and side are live.
// Follow the grants through fills, changes of position and repeated prints.
#include <pineforge/native_order.hpp>

// Count allocations during a repeated refresh.
#include "global_allocation_replacement.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

namespace no = pineforge::native_order;
namespace ex = pineforge::execution;
namespace oa = pineforge::order_action;

namespace {
int checks = 0;
int failures = 0;
#define CHECK(x)                                                        \
    do {                                                                \
        ++checks;                                                       \
        if (!(x)) {                                                     \
            ++failures;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);     \
        }                                                               \
    } while (0)
#define CHECK_MSG(x, msg)                                               \
    do {                                                                \
        ++checks;                                                       \
        if (!(x)) {                                                     \
            ++failures;                                                 \
            std::printf("FAIL %s:%d: %s [%s]\n", __FILE__, __LINE__, #x, msg); \
        }                                                               \
    } while (0)
#define REQUIRE(x)                                                      \
    do {                                                                \
        const bool ok_ = bool(x);                                       \
        CHECK(ok_);                                                     \
        if (!ok_) throw std::runtime_error("test prerequisite failed");  \
    } while (0)

const no::RunIdentity kRun{"l10ae-point-allowance-liveness", 1};
constexpr int64_t kCommandTimeMs = 1000;
constexpr int64_t kPointTimeMs = 2000;

// ---------------------------------------------------------------- fixtures ---

no::EvaluationContext print_ctx(uint64_t point) {
    no::EvaluationContext context;
    context.cursor.point.ordinal = point;
    context.cursor.point.effective_time_ms = kPointTimeMs;
    context.cursor.point.provenance = pineforge::NativePriceProvenance::ObservedPrint;
    context.driver_class = no::DriverEligibilityClass::ObservedPrint;
    context.existing_matching_bit = true;
    return context;
}

no::TargetObservation observed(const no::PositionIdentity& position) {
    no::TargetObservation observation;
    observation.current_position = position;
    return observation;
}

no::PositionIdentity flat_book() { return no::PositionFlat{}; }
no::PositionIdentity long_book(int64_t cycle) {
    return no::PositionNonflat{cycle, no::Side::Long};
}
no::PositionIdentity short_book(int64_t cycle) {
    return no::PositionNonflat{cycle, no::Side::Short};
}
int64_t cycle_of(const no::PositionIdentity& position) {
    const auto* nonflat = std::get_if<no::PositionNonflat>(&position);
    return nonflat ? nonflat->cycle : 0;
}

// The point and quantities distinguish a fresh grant from a held one.
struct AllowanceView {
    int kind = 3;  // 0 units, 1 all-scope, 2 deferred, 3 unset
    uint64_t point = 0;
    double initial = 0.0;
    double left = 0.0;

    bool operator==(const AllowanceView& other) const {
        return kind == other.kind && point == other.point && initial == other.initial
            && left == other.left;
    }
};

AllowanceView view(const no::Allowance& allowance) {
    AllowanceView out;
    if (const auto* units = std::get_if<no::AllowanceUnits>(&allowance)) {
        out.kind = 0;
        out.point = units->point_ordinal;
        out.initial = units->initial;
        out.left = units->left;
    } else if (const auto* all = std::get_if<no::AllowanceAllScope>(&allowance)) {
        out.kind = 1;
        out.point = all->point_ordinal;
    } else if (const auto* deferred = std::get_if<no::AllowanceDeferred>(&allowance)) {
        out.kind = 2;
        out.point = deferred->point_ordinal;
    }
    return out;
}

std::string describe(const AllowanceView& value) {
    std::string out = value.kind == 0 ? "units" : value.kind == 1 ? "all"
                  : value.kind == 2 ? "deferred" : "unset";
    out += "{point=" + std::to_string(value.point) + ", initial=" + std::to_string(value.initial)
        + ", left=" + std::to_string(value.left) + "}";
    return out;
}

// A close proposal for the physical preparation boundary: it spends only the
// allowance a point refresh already granted at the proposal's own point.
no::ExecutionProposal close_proposal(uint64_t point, double units,
                                     const no::PositionIdentity& book) {
    no::ExecutionProposal proposal;
    proposal.cursor.point.ordinal = point;
    proposal.cursor.point.effective_time_ms = kPointTimeMs;
    proposal.cursor.point.provenance = pineforge::NativePriceProvenance::ObservedPrint;
    proposal.raw_price = 110.0;
    proposal.resolved_price = 110.0;
    proposal.physical_action = oa::Reduce{units};
    proposal.scope = ex::Book{};
    proposal.pre_fill = book;
    proposal.pre_target = observed(book);
    proposal.inspected_closed_units = std::holds_alternative<no::PositionFlat>(book) ? 0.0 : units;
    proposal.inspected_opened_units = 0.0;
    proposal.inspected_current_ticket = 1;
    return proposal;
}

struct Run {
    no::WorkingRequestCore core{kRun};
    uint64_t inc = 1;
    uint64_t ord = 1;
};

struct Points {
    Run fast;
    uint64_t next_point() const { return fast.ord + 1; }
};

no::RequestHandle submit_on(Run& run, const no::Request& request) {
    const auto result = run.core.submit(request, kCommandTimeMs, run.inc, run.ord);
    REQUIRE(result.status == no::SubmitStatus::Accepted);
    REQUIRE(result.handle);
    return *result.handle;
}

// Evaluation binds a new close or retires one whose book is gone.
void evaluate_on(Run& run, const no::RequestHandle& handle, uint64_t point,
                 const no::PositionIdentity& position) {
    auto prepared = run.core.prepare_evaluation(handle, print_ctx(point), observed(position),
                                                run.ord);
    if (const auto* error = std::get_if<no::PreparationError>(&prepared)) {
        std::printf("  [eval] point=%llu inc=%llu code=%d\n",
                    static_cast<unsigned long long>(point),
                    static_cast<unsigned long long>(handle.incarnation),
                    static_cast<int>(error->code));
    }
    REQUIRE(!std::holds_alternative<no::PreparationError>(prepared));
    if (auto* mutation = std::get_if<no::PreparedMutation>(&prepared)) {
        const auto installed = run.core.install_mutation(std::move(*mutation));
        REQUIRE(std::holds_alternative<no::Installed>(installed));
        run.ord += std::get<no::Installed>(installed).events.count;
    }
}

void fill_on(Run& run, const no::RequestHandle& handle, uint64_t point,
             const no::ExecutionPlan& action, double closed, double opened,
             const no::PositionIdentity& before, const no::PositionIdentity& after) {
    no::ExecutionProposal proposal;
    proposal.cursor.point.ordinal = point;
    proposal.cursor.point.effective_time_ms = kPointTimeMs;
    proposal.cursor.point.provenance = pineforge::NativePriceProvenance::ObservedPrint;
    proposal.raw_price = 110.0;
    proposal.resolved_price = 110.0;
    proposal.physical_action = action;
    proposal.scope = ex::Book{};
    proposal.pre_fill = before;
    proposal.pre_target = observed(before);
    proposal.inspected_closed_units = closed;
    proposal.inspected_opened_units = opened;
    proposal.inspected_current_ticket = 1;
    auto prepared = run.core.prepare_execution(handle, proposal, run.ord);
    if (const auto* error = std::get_if<no::PreparationError>(&prepared)) {
        std::printf("  [fill] point=%llu inc=%llu code=%d\n",
                    static_cast<unsigned long long>(point),
                    static_cast<unsigned long long>(handle.incarnation),
                    static_cast<int>(error->code));
    }
    REQUIRE(!std::holds_alternative<no::PreparationError>(prepared));
    if (const auto* none = std::get_if<no::NoChange>(&prepared)) {
        std::printf("  [fill-nochange] point=%llu inc=%llu reason=%d\n",
                    static_cast<unsigned long long>(point),
                    static_cast<unsigned long long>(handle.incarnation),
                    static_cast<int>(none->reason));
    }
    REQUIRE(std::holds_alternative<no::PreparedExecution>(prepared));
    no::CommittedExecutionFacts facts;
    facts.result.status = ex::Status::Applied;
    facts.result.closed_units = closed;
    facts.result.opened_units = opened;
    facts.result.current_ticket = 1;
    facts.cycle_before = cycle_of(before);
    facts.cycle_after = cycle_of(after);
    facts.post_target = observed(after);
    facts.committed_action = action;
    const auto installed
        = run.core.install_execution(std::get<no::PreparedExecution>(std::move(prepared)), facts);
    REQUIRE(std::holds_alternative<no::Installed>(installed));
    run.ord += std::get<no::Installed>(installed).events.count;
}

void refresh_fast(Run& run, uint64_t point, const no::PositionIdentity& position) {
    for (const auto& row : run.core.live()) {
        if (std::holds_alternative<no::BookClose>(row.authority))
            run.core.refresh_allowance(row.handle(), print_ctx(point), observed(position));
    }
}

bool refresh_checked(Run& run, const no::RequestHandle& handle, uint64_t point,
                     const no::PositionIdentity& position) {
    return run.core.refresh_allowance(handle, print_ctx(point), observed(position));
}

AllowanceView allowance_of(const Run& run, const no::RequestHandle& handle) {
    const auto* live = run.core.find_live(handle);
    REQUIRE(live);
    return view(live->allowance);
}

struct Bound {
    Points p;
    no::RequestHandle seed;
    no::RequestHandle sibling;   // another close of the same book
    no::RequestHandle closer;    // the close under test, bound to cycle 7 Long
    no::RequestHandle reopen;    // an entry leg that can re-open the book
    no::RequestHandle flip;      // an entry leg that can open the other side
    uint64_t bind_point = 0;
    no::PositionIdentity position = flat_book();
};

// Seed five units and bind two independent closes to that position.
void bind_close_to_cycle7(Bound& b) {
    auto& run = b.p.fast;
    b.seed = submit_on(run, no::Request{no::Transact{5.0}, "seed-entry", ""});
    b.sibling = submit_on(run, no::Request{no::Reduce{no::ExplicitUnits{5.0}}, "sibling-close", ""});
    b.closer = submit_on(run, no::Request{no::Reduce{no::ExplicitUnits{5.0}}, "bound-close", ""});
    b.reopen = submit_on(run, no::Request{no::Transact{5.0}, "reopen-entry", ""});
    b.flip = submit_on(run, no::Request{no::Transact{-4.0}, "flip-entry", ""});

    // The seed entry opens the book at cycle 7.
    const uint64_t point = b.p.next_point();
    evaluate_on(run, b.seed, point, b.position);
    const no::PositionIdentity opened = long_book(7);
    fill_on(run, b.seed, point, no::ExecutionPlan{oa::Transact{5.0}}, 0.0, 5.0, b.position, opened);
    b.position = opened;
    CHECK(!b.p.fast.core.find_live(b.seed));

    // Both closes bind to cycle 7 at the following driver point.
    b.bind_point = b.p.next_point();
    for (const auto& handle : {b.sibling, b.closer}) {
        evaluate_on(run, handle, b.bind_point, b.position);
        const auto* live = run.core.find_live(handle);
        REQUIRE(live);
        CHECK(std::holds_alternative<no::BookClose>(live->authority));
        const auto& close = std::get<no::BookClose>(live->authority);
        CHECK(close.cycle == 7);
        CHECK(close.side == no::Side::Long);
        // Binding a five-unit close grants its whole quantity at this point.
        CHECK(view(live->allowance) == (AllowanceView{0, b.bind_point, 5.0, 5.0}));
    }
}

// ------------------------------------------------------- the pinned checks ---

// Closing and reopening in the same bar does not revive an old close.
void closed_lot_is_not_re_allowed_at_a_later_point() {
    Bound b;
    bind_close_to_cycle7(b);
    uint64_t point = b.bind_point;

    const uint64_t death = ++point;
    refresh_fast(b.p.fast, death, b.position);
    // The sibling can still close all five units before its fill.
    CHECK(allowance_of(b.p.fast, b.sibling) == (AllowanceView{0, death, 5.0, 5.0}));
    // The other close has its own full grant on the same live book.
    CHECK(allowance_of(b.p.fast, b.closer) == (AllowanceView{0, death, 5.0, 5.0}));
    fill_on(b.p.fast, b.sibling, death, no::ExecutionPlan{oa::Reduce{5.0}}, 5.0, 0.0, b.position,
            flat_book());
    b.position = flat_book();
    CHECK(!b.p.fast.core.find_live(b.sibling));
    // The sibling's fill retires only the sibling.
    REQUIRE(b.p.fast.core.find_live(b.closer));

    const uint64_t flat_point = ++point;
    refresh_fast(b.p.fast, flat_point, b.position);
    const auto after_flat = allowance_of(b.p.fast, b.closer);
    // A flat book leaves the grant at the last live point.
    CHECK_MSG(after_flat == (AllowanceView{0, death, 5.0, 5.0}), describe(after_flat).c_str());

    // The bar re-enters at the same point through a fresh entry leg, so the
    // next point samples a live book that is not the bound lot.
    const no::PositionIdentity reopened = long_book(9);
    evaluate_on(b.p.fast, b.reopen, flat_point, b.position);
    fill_on(b.p.fast, b.reopen, flat_point, no::ExecutionPlan{oa::Transact{5.0}}, 0.0, 5.0,
            b.position, reopened);
    b.position = reopened;

    const uint64_t reopen_point = ++point;
    refresh_fast(b.p.fast, reopen_point, b.position);
    const auto after_reopen = allowance_of(b.p.fast, b.closer);
    // A new long cycle cannot renew the old cycle's grant.
    CHECK_MSG(after_reopen == (AllowanceView{0, death, 5.0, 5.0}), describe(after_reopen).c_str());
    uint64_t probe_ordinal = b.p.next_point();
    const auto stale = b.p.fast.core.prepare_execution(
            b.closer, close_proposal(reopen_point, 5.0, b.position), probe_ordinal);
    // A grant stamped at an earlier point cannot fund this execution.
    REQUIRE(std::holds_alternative<no::NoChange>(stale));
    CHECK(std::get<no::NoChange>(stale).reason == no::NoChangeReason::NotEligible);
}

// A smaller fill leaves the cycle open for a different close.
void live_lot_is_re_allowed_at_a_later_point() {
    Bound b;
    bind_close_to_cycle7(b);
    uint64_t point = b.bind_point;

    // The sibling only takes part of the book, so cycle 7 stays alive.
    const uint64_t partial = ++point;
    refresh_fast(b.p.fast, partial, b.position);
    // The sibling has its full grant before the two-unit fill.
    CHECK(allowance_of(b.p.fast, b.sibling) == (AllowanceView{0, partial, 5.0, 5.0}));
    // The unfilled order also receives all five units on this print.
    CHECK(allowance_of(b.p.fast, b.closer) == (AllowanceView{0, partial, 5.0, 5.0}));
    fill_on(b.p.fast, b.sibling, partial, no::ExecutionPlan{oa::Reduce{2.0}}, 2.0, 0.0, b.position,
            long_book(7));
    // The order ends even though three units of the position survive.
    CHECK(!b.p.fast.core.find_live(b.sibling));

    const uint64_t later = ++point;
    refresh_fast(b.p.fast, later, long_book(7));
    const auto granted = allowance_of(b.p.fast, b.closer);
    // A live close gets its own five units; only execution clips it to the book.
    CHECK_MSG(granted == (AllowanceView{0, later, 5.0, 5.0}), describe(granted).c_str());
}

// Each sample specifies the grant that should remain after the print.
void point_refresh_agrees_with_the_checked_route_over_the_book_matrix() {
    Bound b;
    bind_close_to_cycle7(b);
    uint64_t point = b.bind_point;
    const uint64_t second = b.bind_point + 2;
    struct Sample {
        no::PositionIdentity book;
        AllowanceView expected;
    };
    const Sample samples[] = {
        {flat_book(),     {0, b.bind_point, 5.0, 5.0}},
        {long_book(7),    {0, second, 5.0, 5.0}},
        {long_book(9),    {0, second, 5.0, 5.0}},
        {short_book(7),   {0, second, 5.0, 5.0}},
        {short_book(12),  {0, second, 5.0, 5.0}},
        {long_book(13),   {0, second, 5.0, 5.0}},
    };
    uint64_t alive_grants = 0;
    for (const auto& sample : samples) {
        const uint64_t at = ++point;
        refresh_fast(b.p.fast, at, sample.book);
        const auto granted = allowance_of(b.p.fast, b.closer);
        // Only the second print matches both cycle and side; other prints hold the last grant.
        CHECK_MSG(granted == sample.expected, describe(granted).c_str());
        if (granted.point == at) ++alive_grants;
    }
    // The matrix is only meaningful if the live book really did re-allow.
    CHECK_MSG(alive_grants == 1, std::to_string(alive_grants).c_str());
}

// A repeated print cannot renew a consumed order.
void same_point_refresh_never_hands_back_a_consumed_allowance() {
    Bound b;
    bind_close_to_cycle7(b);
    const uint64_t point = b.p.next_point();

    const auto history_before = b.p.fast.core.history().size();
    refresh_fast(b.p.fast, point, b.position);
    const auto allocations_before = global_allocation::allocations;
    refresh_fast(b.p.fast, point, b.position);
    // A repeated grant returns before allocating another row.
    CHECK(global_allocation::allocations - allocations_before == 0);
    // Refreshing a bound close writes no journal event.
    CHECK(b.p.fast.core.history().size() - history_before == 0);
    // A repeat on the same print leaves all five units available before the fill.
    CHECK(allowance_of(b.p.fast, b.closer) == (AllowanceView{0, point, 5.0, 5.0}));

    fill_on(b.p.fast, b.closer, point, no::ExecutionPlan{oa::Reduce{2.0}}, 2.0, 0.0, b.position,
            long_book(7));
    b.position = long_book(7);
    // A fill consumes the order even when the position survives.
    CHECK(!b.p.fast.core.find_live(b.closer));
    // The receipt retains the original grant and records zero units left.
    const auto& event = b.p.fast.core.history().back();
    REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(event));
    const auto consumed = view(std::get<no::ExecutionAppliedEvent>(event).allowance_after);
    CHECK_MSG(consumed == (AllowanceView{0, point, 5.0, 0.0}), describe(consumed).c_str());

    refresh_fast(b.p.fast, point, b.position);
    // An erased handle cannot receive a grant on the fill print.
    CHECK(!refresh_checked(b.p.fast, b.closer, point, b.position));
    // The unfilled sibling keeps its full grant on the repeated print.
    CHECK(allowance_of(b.p.fast, b.sibling) == (AllowanceView{0, point, 5.0, 5.0}));

    const uint64_t later = point + 1;
    refresh_fast(b.p.fast, later, b.position);
    const auto* reopen = b.p.fast.core.find_live(b.reopen);
    REQUIRE(reopen);
    // Visiting only bound closes leaves the unevaluated entry unset.
    CHECK(view(reopen->allowance) == (AllowanceView{3, 0, 0.0, 0.0}));
    // The same long cycle renews the sibling's five units at the later point.
    CHECK(allowance_of(b.p.fast, b.sibling) == (AllowanceView{0, later, 5.0, 5.0}));
    // A later print cannot bring the filled order back.
    CHECK(!b.p.fast.core.find_live(b.closer));
}

// Refresh leaves the old grant in place until evaluation retires the close.
void dead_close_still_retires_on_the_ordinary_route() {
    Bound b;
    bind_close_to_cycle7(b);
    uint64_t point = b.bind_point;

    const uint64_t death = ++point;
    refresh_fast(b.p.fast, death, b.position);
    // The sibling is allowed the whole order just before it closes the book.
    CHECK(allowance_of(b.p.fast, b.sibling) == (AllowanceView{0, death, 5.0, 5.0}));
    // The other close is still eligible at that print.
    CHECK(allowance_of(b.p.fast, b.closer) == (AllowanceView{0, death, 5.0, 5.0}));
    fill_on(b.p.fast, b.sibling, death, no::ExecutionPlan{oa::Reduce{5.0}}, 5.0, 0.0, b.position,
            flat_book());
    b.position = flat_book();

    const uint64_t stale = ++point;
    refresh_fast(b.p.fast, stale, b.position);
    // A flat print neither renews the five units nor erases the pending close.
    CHECK(allowance_of(b.p.fast, b.closer) == (AllowanceView{0, death, 5.0, 5.0}));

    evaluate_on(b.p.fast, b.closer, stale, b.position);
    // Evaluation of an empty bound book cancels that close and removes it.
    REQUIRE(!b.p.fast.core.history().empty());
    const auto& event = b.p.fast.core.history().back();
    REQUIRE(std::holds_alternative<no::CancelledEvent>(event));
    const auto& cancelled = std::get<no::CancelledEvent>(event);
    CHECK(cancelled.reason == no::CancelReason::OwnerGone);
    CHECK(cancelled.handle() == b.closer);
    CHECK(!b.p.fast.core.find_live(b.closer));
}
}  // namespace

int main() {
    try {
        closed_lot_is_not_re_allowed_at_a_later_point();
        live_lot_is_re_allowed_at_a_later_point();
        point_refresh_agrees_with_the_checked_route_over_the_book_matrix();
        same_point_refresh_never_hands_back_a_consumed_allowance();
        dead_close_still_retires_on_the_ordinary_route();
    } catch (const std::exception& e) {
        std::printf("FAIL unhandled exception: %s\n", e.what());
        ++failures;
    }
    std::printf("l10ae point-allowance liveness: %d checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
