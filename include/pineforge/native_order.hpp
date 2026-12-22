#pragma once

#include "execution.hpp"
#include "cache_policy.hpp"
#include "execution_reverse_to.hpp"
#include "execution_close_scope.hpp"
#include "market_driver.hpp"
#include "native_order_identity.hpp"
#include "detail/scratch_readback.hpp"
#include "payload_readback.hpp"
#include "price_grid.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge::detail {
class ScratchSlab;
class ScratchFile;
class NativeHistoryOwner; class BookLinks;
struct NativeExecutionWindows;
struct NativeWindowPeak {
    std::size_t rows = 0;
    std::size_t width = 0;
    void observe(std::size_t n, std::size_t bytes) noexcept {
        rows = std::max(rows, n);
        width = bytes;
    }
};
struct NativeWindowStats {
    NativeWindowPeak drivers, accounts, notifications, journal, ticks;
    NativeWindowPeak event_export;
    NativeWindowPeak working_snapshot, lot_snapshot, owner_handles;
    NativeWindowPeak drain, trails, seeds, due, starts, skipped, provenance;
    NativeWindowPeak claims, named, all, targets, candidates, fees;
    NativeWindowPeak pre_open, activation, series, feeds, projection, ranges, warnings;
    std::size_t span_rows = 0;
    std::size_t book_transfer = 0;
};
struct ReadThroughCacheStats;
}
// The matcher (src/native_execution_consumer.hpp) is declared in the engine
// epoch, as run_failure.hpp and execution_consumer.hpp declare epoch classes,
// so the friends below name that one class and no other.
namespace pineforge {
inline namespace native_run_spec_v4 { struct NativeRunSpec; }
struct CacheCapacity;
inline namespace engine_script_run_v23 {
class NativeExecutionConsumer;
}
}

namespace pineforge::native_order {
inline namespace native_order_v9 {

// Isolated working-request/value core: current LIVE requests and immutable
// command history. It does not own positions, cash, paid fees, matching,
// calendar, host phase, or a second physical book.
//
// Identity types remain native_order_v1. Request/core/event values are v8.
// Physical execution::Action is unchanged; native Reduce uses a typed size
// source instead of a dummy units field. ExecutionPlan is a transient widening
// used at the core/consumer boundary.

using Flatten = execution::Flatten;
/// A signed book transaction: finite nonzero admitted units on the side their sign names.
/// It opens, and it closes against a live opposite book on the way, so a
/// transaction larger than an opposite position still opens the remainder. An
/// opening denial rejects the ENTIRE transaction, including that remainder.
using Transact = order_action::Transact;
using HandleVisitor = void (*)(void*, const RequestHandle&);

/// A host-maintained, run-scoped roster identity.  Zero is invalid and is
/// never allocated by WorkingRequestCore.
struct CohortHandle {
    std::uint64_t value = 0;
};
inline bool operator==(CohortHandle left, CohortHandle right) noexcept {
    return left.value == right.value;
}
inline bool operator!=(CohortHandle left, CohortHandle right) noexcept {
    return !(left == right);
}
inline bool operator<(CohortHandle left, CohortHandle right) noexcept {
    return left.value < right.value;
}

/// Target exposure after admission of the explicit signed size. This is distinct
/// from execution::ReverseTo, which is the transient resolved execution plan.
struct ReverseTo {
    double signed_units = 0.0;
};

enum class HostSizedKind : std::uint8_t { Open = 0, Close = 1 };
enum class Side : std::uint8_t { Long = 0, Short = 1 };
/// An opening or a closing whose quantity the HOST resolves, in
/// NativeStrategyHost::resolve_execution_terms. `side` is required for an
/// opening, which must declare where it trades. A host-sized request that reaches
/// a candidate with no units answered is MatchRejectReason::TermsUnresolved. It is
/// the adapter's sizing seam; a bare host that wants the kernel to resolve a cash
/// or equity basis uses Sized instead. The C surface admits HostSized as a cohort
/// close or a Book-scoped WaitForApplied close only (the 1.0 C boundary table).
struct HostSized {
    HostSizedKind kind = HostSizedKind::Open;
    std::optional<Side> side;
};

/// Resolved host sizing normally remains subject to the run's quantity grid.
/// A host may instead authenticate literal units for a pure reduction; the
/// consumer still proves that the positive quantity is representable within
/// the selected exposure before it can reach settlement.
enum class ExecutionGridPolicy : std::uint8_t {
    SnapToGrid = 0,
    ExplicitUnits = 1,
};

/// The kernel converts a cash budget or equity fraction to units at the
/// sizing point. A host that supplies its own units can use HostSized.
struct CashValue {
    double cash = 0.0;                 // account currency
};
/// A fraction in (0, 1] of MARKED equity at the sizing point. The other SizeBasis
/// alternative, CashValue, is an absolute account-currency amount. Before fees,
/// units = cash / (price * point_value * fx).
struct EquityFraction {
    double fraction = 0.0;             // of marked equity at the sizing point (0.10 = 10 %)
};
/// The two bases a Sized intent may name. Extended only by appending, so an
/// existing aggregate initializer keeps its meaning.
using SizeBasis = std::variant<CashValue, EquityFraction>;

/// AtMatch converts the basis when the order matches. AtAcceptance
/// converts and checks the units at submit or replace, then keeps them.
enum class SizeTime : std::uint8_t { AtMatch = 0, AtAcceptance = 1 };

/// Resolved uses the match price for AtMatch and the call price for
/// AtAcceptance. Signal and SignalOnTick keep the call price for either.
/// At the call (18a), start on the nearest declared tick. Add signed
/// slippage for a market or, for a stop, after taking the farther of
/// that tick and the working stop. A limit takes the better price without
/// slippage. A stop-limit reaches its stop first, then prices the limit.
enum class SizePrice : std::uint8_t { Resolved = 0, Signal = 1, SignalOnTick = 2 };

/// AtMatch uses the match bar's opening rate and marks the current book
/// at the sizing price, even for a signal price. AtAcceptance uses the
/// call bar's opening rate and equity marked at the decision price.
/// The call's funds and rate govern admission in both cases.
/// Both apply grid_policy when converting to units.
///
/// At the candidate, resolve_execution_terms sees the units as
/// RemainingUnits. The host can change the units only with AtMatch.
/// Without a decision point at the call, only AtMatch with Resolved
/// can supply a size.
struct Sized {
    Side side = Side::Long;
    SizeBasis basis{};
    /// When the basis converts to units.
    SizeTime time = SizeTime::AtAcceptance;
    /// Which price the basis converts at; see SizePrice. Appended after `time`
    /// because Sized has no positional aggregate initializer outside tests that
    /// stop at the basis.
    SizePrice price = SizePrice::Resolved;
    /// SnapToGrid floors the resolved units onto the run's quantity grid.
    /// ExplicitUnits keeps the literal quotient, which the ordinary on-grid
    /// terms gate then refuses when a grid is configured and the quotient is
    /// off it; the two are identical on an ungridded run.
    ExecutionGridPolicy grid_policy = ExecutionGridPolicy::SnapToGrid;
    /// Equity sizing reserves commission by default. Percent and per-unit
    /// fees raise the unit cost; a per-order fee reduces the budget.
    /// Cash sizing always spends the full budget.
    bool reserve_percent_fee = true;
};

/// A finite positive reduction, capped by the live exposure of its scope.
/// Explicit sizes without a declared grid are cut to whole 1e-8 units
/// at admission (docs/order-machine.md, rule 18).
struct ExplicitUnits {
    double units = 0.0;
};
/// A reduction of exactly what the owner's fill opened, bound at the arm and
/// reported by a QuantityBoundEvent. It is the arm-time size, which is why no
/// SizeTime::AtArm exists.
struct OwnerOpenedUnits {};
/// Gross claims the whole bound scope; NetOfSiblings first subtracts the units
/// already claimed by the live sibling reduces bound to that same scope.  The
/// keys are opaque request/owner handles, never source identifiers.
enum class ScopeClaim : std::uint8_t { Gross = 0, NetOfSiblings = 1 };
/// Which measurement of the bound scope the fraction is taken of. AtMatch (the
/// default) reads the scope as it stands at the matching candidate.
/// AtAcceptance freezes the scope SIZE when the request is accepted -- the
/// placement-time live basis -- so two 50 % siblings on one 10-unit lot both
/// claim 5 under Gross even after the first has already executed. NetOfSiblings
/// then subtracts the live sibling claims from that frozen basis.
enum class ScopeBasis : std::uint8_t { AtMatch = 0, AtAcceptance = 1 };
/// A fraction in (0, 1] of the bound scope, resolved at the matching candidate.
/// The resolution is units = scope * fraction, one binary64 multiplication: a
/// caller that spells its size as a percent converts percent -> fraction
/// itself, so no second rounding step is introduced here.
struct ScopeFraction {
    double fraction = 1.0;
    ScopeClaim claim = ScopeClaim::Gross;
    /// Appended last so every existing aggregate initializer keeps its meaning.
    ScopeBasis basis = ScopeBasis::AtMatch;
};
/// How much a Reduce takes: literal units, the owner's own opening, or a fraction
/// of the bound scope.
using ReductionSize = std::variant<ExplicitUnits, OwnerOpenedUnits, ScopeFraction>;
/// A closing-only intent. It never opens, so it stays legal while the run's
/// opening limits are already exceeded, and it uses CURRENT exposure rather than
/// the acceptance-cycle book. On a flat book it terminalizes a NoEffectEvent: no
/// execution identity, no fill, no fee, no physical action.
struct Reduce {
    ReductionSize size;
};
/// What a request does. Six alternatives: Flatten (quantity-free whole-book
/// close), Reduce (closing only), Transact (a signed book transaction), ReverseTo
/// (an exact signed target exposure), HostSized (the host resolves the quantity)
/// and Sized (the kernel resolves it from a cash or equity basis). The variant's
/// size is pinned by the frozen C++ ABI fixtures, so appending an alternative is
/// an epoch decision.
using OrderIntent = std::variant<Flatten, Reduce, Transact, ReverseTo, HostSized, Sized>;

/// Match at the next eligible matching point, with no level to reach. A market
/// request accepted on bar N cannot fill on that bar's already delivered opening.
struct Market {};
/// `fill_through` lets slippage carry a fill past the limit. The level
/// and the required penetration still gate execution.
/// `ignore_penetration` opts this limit out of run-level
/// `NativeRunSpec::limit_fill_penetration_ticks` without changing its price protection.
struct Limit {
    double price = 0.0;
    bool fill_through = false;
    bool ignore_penetration = false;
};
/// A stop trigger: the modeled path has to reach `price` from the adverse side. A
/// crossing books the level itself; a point already past it (a gapped open) books
/// that print. Under a quantizing trigger grid the core re-validates the
/// activation on the same ladder the matcher used, so a hit the matcher reports is
/// never refused.
struct Stop {
    double price = 0.0;
};
/// A stop that, once reached, becomes a limit at `limit`. The stop gates and the
/// limit bounds; an anchored FromOwnerFill level is refused for this trigger,
/// because the anchor materializes one level and this trigger has two.
struct StopLimit {
    double stop = 0.0;
    double limit = 0.0;
};
/// Trail offset in price ticks. Acceptance drops fractional ticks, writes the
/// whole ticks times the run's price tick into Trail::offset and clears this spelling.
struct TrailTicks {
    double ticks = 0.0;
};
/// The stop follows the running best at a distance of whole ticks. A print
/// at the stop reaches it, even at activation when the distance is zero.
/// Negative and nonfinite offsets are rejected.
/// arm_price absent means the trail is already armed and starts riding at the
/// first print. Under a FromOwnerFill anchor it means the owner's fill
/// supplies the threshold, which is that anchor's whole point: absent is the
/// anchored spelling, 0.0 is the equivalent placeholder kept legal for hosts
/// that already write it, and any other written level is refused because the
/// arm would overwrite it.
///
/// best_seed is where the running best STARTS, appended last so every existing
/// {offset}, {offset, arm_price} and {offset, arm_price, ticks} initializer
/// keeps its meaning. Absent (the default) is the established behaviour: the
/// best is the arm's own print -- the arm threshold's own ladder point when a
/// crossing armed it, the first print the trail sees when it was submitted
/// already armed. A present seed is a floor on that start: at the arm the best
/// becomes the favourable one of the seed and the arm print (the higher for a
/// sell trail, the lower for a buy trail), so a host whose position already
/// reached a level before this request existed does not restart the ride at a
/// worse print. It is a generic broker shape -- a trail that rides from its
/// activation rather than from the next print -- and the level is the host's
/// own number: the kernel neither derives it nor knows what named it. It is
/// absolute (an anchor moves the arm threshold, never the seed), it must be
/// finite and positive, and keeps its chart precision. It is folded into the request digest only when
/// present, so every trail without one keeps the digest it had before the
/// field existed.
struct Trail {
    double offset = 0.0;
    std::optional<double> arm_price;
    std::optional<TrailTicks> ticks = std::nullopt;
    std::optional<double> best_seed = std::nullopt;
};
using Trigger = std::variant<Market, Limit, Stop, StopLimit, Trail>;

/// HalfUp and Directional require a positive price tick at acceptance.
/// Raw permits a zero tick. All three keep fill + offset in the request
/// and place it on the declared tick like a direct order of the same kind and side.
enum class NativeAnchorRounding : std::uint8_t {
    Raw = 0,
    HalfUp = 1,
    Directional = 2,
};

/// The request supplies the trigger price directly. Matching places that
/// price on the declared tick to get the working level.
struct Absolute {};
/// Defer the price until the owner fills. Acceptance converts a signed offset
/// in ticks to price units when `ticks` is set. At the arm, the request keeps
/// the plain sum fill + offset unless the host supplies a price. ArmedEvent
/// and the live book show that stored price. Matching places it on the
/// declared tick just as for Absolute.
///
/// Only a WaitForApplied child can use this anchor. Leave the price unwritten:
/// 0.0 for Limit or Stop, absent or 0.0 for Trail::arm_price.
struct FromOwnerFill {
    double offset = 0.0;
    bool ticks = false;
    NativeAnchorRounding rounding = NativeAnchorRounding::Raw;
};
using TriggerAnchor = std::variant<Absolute, FromOwnerFill>;

/// Replacement behaviour that is not expressible in the successor request.
/// retain_trigger_state carries the predecessor's live trigger state (a
/// tracking trail's best, an already active stop) into the successor instead
/// of restarting it; predecessor and successor must hold the same trigger
/// alternative.
///
/// keep_handle re-prices the request in place: the new definition keeps the
/// target's handle, and with it the request's lineage (its predecessor link
/// and chain root) and its dependents -- a child waiting on it keeps waiting,
/// a roster that names it keeps it -- where a plain replace retires the handle
/// and issues a successor. Everything else is the replace: the same checks and
/// refusals, a new immutable definition and birth, a fresh live row (remaining,
/// allowance and trigger state restart unless retain_trigger_state keeps the
/// last), and one ReplacedEvent, whose two definitions share the handle. The
/// re-price takes the number of the run's request sequence a successor's
/// incarnation would have taken, as the definition's priority
/// (RequestDefinition::priority): matching ranks it the newest request, where a
/// successor stands, and the requests after it are numbered as if the replace
/// had issued a handle. No handle is issued under that number.
///
/// keep_binding carries a close's book binding across the replace. A successor
/// that starts unbound (an Independent close) and whose predecessor was bound
/// to the book, or carried such a binding itself, records the binding's cycle
/// and side (RequestDefinition::kept_binding). Where the successor would bind,
/// at its first evaluation, a book that still has that cycle and side binds it
/// with no CloseBoundEvent; any other book binds it, or ends it, exactly as it
/// does a successor that carried nothing. So the option changes the events a
/// run records, never what it matches. Anywhere else it carries nothing.
/// Either option may be given alone.
struct ReplaceOptions {
    bool retain_trigger_state = false;
    bool keep_handle = false;
    bool keep_binding = false;
};

/// A match consumes the whole order, bounded by the lots it can close.
struct ImmediateRemaining {};
using Capacity = std::variant<ImmediateRemaining>;

/// Whether an owner-related request that arms is a working order before its
/// arm. Working (the default) is the established book: the request is listed
/// by native_working_requests() from acceptance on. PendingUntilArmed keeps
/// it out of that enumeration until its ArmedEvent; it is still a live
/// request the whole time -- accepted, addressable by handle (replace,
/// cancel, trail_state), counted by cancel_all / cancel_where, and folded
/// into the continuation identity -- and it never matches before the arm
/// under either value. Visibility governs enumeration, not addressing.
enum class NativeArmVisibility : std::uint8_t {
    Working = 0,
    PendingUntilArmed = 1,
};

/// When an armed request may first match. The arm happens inside its owner's
/// fill settlement. Both choices use the level bound at the arm and let
/// sibling prices in a cancel group compete for the same units. AtArmPrint
/// (the default) lets a reached level match on the owner's print. AfterArmPrint
/// gives the armed request the birth rule of a request submitted from the
/// owner's fill callback: on the driver point that armed it, it sees only the
/// path after the print -- a level the print already satisfies does not match
/// there, a later crossing on that point still does -- and from the next
/// driver point on it is an ordinary working request. It governs the level
/// test of a priced trigger (limit, stop, stop-limit, trail arm); a market
/// trigger has no level and is unaffected. Both are broker models: a
/// contingent child that enters the book after its parent's trade cannot
/// trade on that print, a simulated bracket commonly may.
enum class NativeArmFirstMatch : std::uint8_t {
    AtArmPrint = 0,
    AfterArmPrint = 1,
};

/// What an armed CLOSING request (Reduce, Flatten, a HostSized close) closes.
/// OwnerLot (the default) is the established relation: the lot its owner's
/// fill opened, and nothing a later add brings. Book binds it, at the arm, to
/// the whole position that fill left -- the very book authority an
/// Independent close submitted from the owner's fill callback acquires -- so
/// a protective leg placed with its entry covers later adds and settles
/// through the book like any other close. A HostSized close may wait for its
/// owner only under Book: the owner-lot relation sizes from the units the
/// owner opened, whereas a book close is sized by the host at the match.
/// Openings have no arm scope. Submit them from the owner's applied callback.
enum class NativeArmScope : std::uint8_t {
    OwnerLot = 0,
    Book = 1,
};

/// No owner: the request stands on its own book authority. Required for Sized, and
/// the default.
struct Independent {};
/// A closing leg that arms on its owner's fill (the ArmedEvent). `visibility`, then
/// `first_match`, then `scope` are appended last so every existing {parent},
/// {parent, visibility} initializer keeps its meaning.
struct WaitForApplied {
    RequestHandle parent;
    NativeArmVisibility visibility = NativeArmVisibility::Working;
    NativeArmFirstMatch first_match = NativeArmFirstMatch::AtArmPrint;
    NativeArmScope scope = NativeArmScope::OwnerLot;
};
/// Bind to ONE already-live opening, by its handle and the positive cycle it is
/// live in. A reduce bound this way closes that lot and nothing a later add
/// brings.
struct BindOpening {
    RequestHandle opening;
    int64_t cycle = 0;
};
/// Immutable membership, independent of a source scratch scope. A successful
/// read changes out; an error leaves it unchanged. No read allocates.
class OpeningReadback {
public:
    virtual ~OpeningReadback() noexcept = default;
    virtual std::uint64_t count() const noexcept = 0;
    virtual detail::ScratchStatus opening_at(
        std::uint64_t index, RequestHandle& out) const noexcept = 0;
};

// A verbatim range is also used for refused inputs. Such a range may
// contain duplicates, invalid handles or handles from different runs.
class StoredOpeningRange final : public OpeningReadback {
public:
    StoredOpeningRange();
    ~StoredOpeningRange() override;
    void append(const RequestHandle&);
    std::size_t resident_handles() const noexcept { return size_ ? 1 : 0; }
    std::uint64_t count() const noexcept override { return size_; }
    detail::ScratchStatus opening_at(
        std::uint64_t index, RequestHandle& out) const noexcept override;
private:
    RequestHandle first_{};
    std::uint64_t size_ = 0;
    std::unique_ptr<detail::ScratchFile> file_;
};

/// Call-local input. Enrollment freezes it before retaining a definition;
/// neither this object nor its callback/context is retained.
class OpeningInputCursor final : public OpeningReadback {
public:
    using Reader = detail::ScratchStatus (*)(void*, std::uint64_t, RequestHandle&);
    OpeningInputCursor(std::uint64_t count, void* context, Reader reader) noexcept
        : count_(count), context_(context), reader_(reader) {}
    std::uint64_t count() const noexcept override { return count_; }
    detail::ScratchStatus opening_at(
        std::uint64_t index, RequestHandle& out) const noexcept override;
private:
    std::uint64_t count_;
    void* context_;
    Reader reader_;
};

/// Freeze and canonicalize a same-run, unique stream. Uses bounded workspace
/// and an exclusive unlinked file; failure leaves out unchanged (an allocation
/// failure throws typed out_of_memory). Only creation of the fixed-size owner allocates.
detail::ScratchStatus freeze_openings(
    const RunIdentity&, const OpeningReadback&,
    std::shared_ptr<const OpeningReadback>& out);

std::uint64_t opening_count(const std::vector<RequestHandle>&,
                           const OpeningReadback*) noexcept;
detail::ScratchStatus opening_at(const std::vector<RequestHandle>&,
    const OpeningReadback*, std::uint64_t, RequestHandle&) noexcept;
/// Bind to a fixed cohort of already-live openings. Every handle must be unique,
/// nonzero, of this run and physically live in `cycle`; enrollment rejects the
/// ENTIRE request if any member is invalid. The accepted definition keeps the
/// original cohort in canonical handle order even as later retirement narrows the
/// live subset, and execution still closes lots in physical FIFO order.
struct BindOpenings {
    std::vector<RequestHandle> openings;
    int64_t cycle = 0;
    std::shared_ptr<const OpeningReadback> external_openings;

    /// Copy input in its submitted order, including invalid members. Only
    /// admission canonicalizes the range and shares it with the authority.
    static BindOpenings from_incarnations(const RunIdentity& run, const std::uint64_t* ids,
                                         std::size_t count, std::int64_t cycle) {
        if (count && !ids) throw std::invalid_argument("missing opening incarnations");
        auto stored = std::make_shared<StoredOpeningRange>();
        for (std::size_t i = 0; i < count; ++i) stored->append({run, ids[i]});
        return {{}, cycle, std::move(stored)};
    }
};
/// Bind to a host-built roster (cohort_open / cohort_add / cohort_remove), read at
/// the match rather than frozen at submit. This owner pairs with a C++ host-sized close.
struct BindCohort {
    CohortHandle cohort;
};
/// A cohort supplies the live trades and quantity for a close. Lot order
/// determines whether that quantity comes from the oldest lots in the book
/// or from the covered trades' own lots.
enum class CloseOrder : std::uint8_t { OldestFirst, OwnFirst };
using Owner = std::variant<Independent, WaitForApplied, BindOpening, BindOpenings, BindCohort>;

/// Reduce deducts the fill from siblings on its side and cancels known opposite siblings.
enum class GroupEffect : std::uint8_t { Cancel = 0, Reduce = 1 };
struct NoGroup {};
struct Member {
    std::uint64_t group = 0;
    std::int64_t cohort = 0;
    GroupEffect effect = GroupEffect::Cancel;
};
using Group = std::variant<NoGroup, Member>;

/// A destination on a modeled walk. The slot is the position in traversal
/// order (opening, first turn, second turn, close), independent of the quote.
struct PathPoint {
    std::int64_t interval_index;
    std::int32_t sub_index;
    std::int32_t slot;

    static int slot_of(NativePathPhase phase, bool high_first) noexcept {
        switch (phase) {
        case NativePathPhase::Open:  return 0;
        case NativePathPhase::High:  return high_first ? 1 : 2;
        case NativePathPhase::Low:   return high_first ? 2 : 1;
        case NativePathPhase::Close: return 3;
        default:                     return -1;
        }
    }

    static PathPoint next_open(const NativeDecisionContext& context) noexcept {
        const std::int64_t bar = context.coordinate.interval_index;
        return context.is_terminal_sub_bar ? PathPoint{bar + 1, 0, 0}
                                          : PathPoint{bar, context.sub_index + 1, 0};
    }
};

inline bool operator<(const PathPoint& a, const PathPoint& b) noexcept {
    if (a.interval_index != b.interval_index) return a.interval_index < b.interval_index;
    if (a.sub_index != b.sub_index) return a.sub_index < b.sub_index;
    return a.slot < b.slot;
}

inline bool operator==(const PathPoint& a, const PathPoint& b) noexcept {
    return a.interval_index == b.interval_index && a.sub_index == b.sub_index && a.slot == b.slot;
}

/// Aggregate field order keeps market construction:
///   Request{Transact{1.0}, "buy", "comment"}
///   Request{Flatten{}, "flat", ""}
///   Request{Reduce{ExplicitUnits{3}}, "close", ""}
/// New fields default to Market / ImmediateRemaining / Independent / NoGroup.
/// market_request() converts a physical execution::Action (explicit Reduce
/// units only) into that same market Request. Host market-only methods must
/// reject nondefault extras; they must not drop them.
struct Request {
    OrderIntent intent{};
    std::string label{};
    std::string comment{};
    Trigger trigger = Market{};
    Capacity capacity = ImmediateRemaining{};
    Owner owner = Independent{};
    Group group = NoGroup{};  // A market request joins no group.
    TriggerAnchor anchor = Absolute{};
    // Lower market priorities run first across sides. Equal priorities
    // (including the default zeros) keep queue order.
    struct FillPointPriority {
        std::uint64_t open = 0;
        std::uint64_t path = 0;
    } fill_priority{};
    /// The caller's destination travels with the request. Crossings start
    /// at the eligible cursor, independent of the named slot.
    std::optional<PathPoint> destination{};
    /// Host call number for attribution. The live queue breaks ties.
    std::uint64_t call_ordinal = 0;

    // A market call retains its declared name but never joins the group.
    const Member* group_member() const noexcept {
        return std::holds_alternative<Market>(trigger) ? nullptr : std::get_if<Member>(&group);
    }
};

/// Lower priorities run first. Columns are buys and sells; rows follow
/// Trigger. A stop-limit competes at its limit, including on its arm print.
inline Request::FillPointPriority fill_point_priority(const Trigger& trigger, bool buy) noexcept {
    constexpr std::uint64_t priority[][2] = {
        {1, 3}, // market
        {5, 6}, // limit
        {2, 4}, // stop
        {5, 6}, // stop-limit
        {2, 4}, // trailing stop
    };
    static_assert(std::size(priority) == std::variant_size_v<Trigger>);
    const auto rank = priority[trigger.index()][!buy];
    return {rank, rank};
}

/// Complete request schema, including owner text and every opening handle.
/// intent/trigger/capacity/owner/group/anchor have an unsigned variant `tag`;
/// label/comment are top-level byte fields. See the production freeze codec.
class RequestReadback final : public detail::PayloadReadback {
public:
    RequestReadback() noexcept = default;
    RequestReadback(const detail::CommandScratchStore& store, detail::ScratchHandle version) noexcept
        : PayloadReadback(store, version, detail::PayloadSchema::request) {}
    explicit RequestReadback(detail::PayloadReadback view) noexcept : PayloadReadback(view) {}
    detail::ScratchStatus label(detail::PayloadField& out) const noexcept {
        return find("label", out);
    }
    detail::ScratchStatus comment(detail::PayloadField& out) const noexcept {
        return find("comment", out);
    }
};

inline OrderIntent intent_from_physical(const execution::Action& action) {
    if (std::holds_alternative<execution::Flatten>(action)) return Flatten{};
    if (const auto* transact = std::get_if<order_action::Transact>(&action)) {
        return *transact;
    }
    const auto& reduce = std::get<order_action::Reduce>(action);
    return Reduce{ExplicitUnits{reduce.units}};
}

inline Request market_request(execution::Action action,
                              std::string label = {},
                              std::string comment = {}) {
    return Request{intent_from_physical(action), std::move(label), std::move(comment)};
}

inline bool has_market_defaults(const Request& request) noexcept {
    return std::holds_alternative<Market>(request.trigger)
        && !request.destination
        && std::holds_alternative<ImmediateRemaining>(request.capacity)
        && std::holds_alternative<Independent>(request.owner)
        && std::holds_alternative<NoGroup>(request.group)
        && std::holds_alternative<Absolute>(request.anchor)
        && request.fill_priority.open == 0 && request.fill_priority.path == 0;
}

struct EventId {
    RunIdentity run;
    uint64_t ordinal = 0;
};

inline bool operator==(const EventId& a, const EventId& b) {
    return a.ordinal == b.ordinal && a.run == b.run;
}
inline bool operator!=(const EventId& a, const EventId& b) { return !(a == b); }

struct MatchCursor {
    NativeCoordinate point{};
    double t = 0.0;
};

inline bool operator==(const MatchCursor& a, const MatchCursor& b) noexcept {
    return a.point.ordinal == b.point.ordinal && a.t == b.t
        && a.point.interval_index == b.point.interval_index
        && a.point.effective_time_ms == b.point.effective_time_ms
        && a.point.provenance == b.point.provenance
        && a.point.path_phase == b.point.path_phase;
}
inline bool operator!=(const MatchCursor& a, const MatchCursor& b) noexcept { return !(a == b); }

inline std::uint8_t display_waypoint(const MatchCursor& cursor) noexcept {
    return static_cast<std::uint8_t>(cursor.point.path_phase);
}

struct RemainingUnbound {};
struct RemainingFlattenAll {};
/// A resolved remaining quantity, in units. The kernel publishes a Sized intent's
/// own resolution here, BEFORE the host's terms hook runs, so an override sees the
/// kernel's number and may answer with a different one.
struct RemainingUnits {
    double q = 0.0;
    double roundoff = 0.0;

    // Only the full amount includes its rounding remainder.
    Transact slice(double amount, bool buy) const noexcept {
        const double tail = amount < q ? 0.0 : roundoff;
        return {buy ? amount : -amount, buy ? tail : -tail};
    }
};
struct RemainingDeferred {};
/// A dynamic cohort has no currently live member.  This is a live deferral,
/// not a terminal receipt: the consumer retries it at the next candidate.
struct NoTarget {};
using Remaining = std::variant<RemainingUnbound, RemainingFlattenAll, RemainingUnits,
                               RemainingDeferred, NoTarget>;

struct RemainingProjectionUnbound {};
struct RemainingProjectionFlattenAll {};
struct RemainingProjectionUnits {
    double q = 0.0;
    double roundoff = 0.0;
};
struct RemainingProjectionDeferred {};
struct RemainingProjectionNoTarget {};
using RemainingProjection =
        std::variant<RemainingProjectionUnbound, RemainingProjectionFlattenAll,
                     RemainingProjectionUnits, RemainingProjectionDeferred,
                     RemainingProjectionNoTarget>;

struct BookTransaction {};
/// The authority an unarmed WaitForApplied child holds: accepted and live, but
/// never a matching candidate until its owner's fill arms it — under either
/// visibility.
struct Wait {
    RequestHandle parent;
};
/// Historical journal payload. A new opening is an independent callback order.
struct ArmedTransaction {
    RequestHandle parent;
    EventId cause;
    MatchCursor cause_cursor{};
};
struct UnboundBookClose {};
/// The authority an armed leg acquires under NativeArmScope::Book: the whole
/// position its owner's fill left, on this cycle and side, bound at the fill's
/// cursor. It is the same authority an Independent close has, which is what lets a
/// protective leg placed with its entry also cover later adds.
struct BookClose {
    int64_t cycle = 0;
    Side side = Side::Long;
    EventId binding_event;
    MatchCursor binding_cursor{};
};
struct EnrollmentFromCommand {
    EventId accepted;
};
struct EnrollmentFromApplied {
    EventId cause;
    MatchCursor cursor{};
};
using Enrollment = std::variant<EnrollmentFromCommand, EnrollmentFromApplied>;
struct OpeningClose {
    RequestHandle opening;
    int64_t cycle = 0;
    Side side = Side::Long;
    Enrollment enrollment;
};
/// Immutable fixed cohort. Current physical liveness is observed, never stored
/// here; later fragments of an enrolled provenance remain authorized.
struct OpeningsClose {
    std::vector<RequestHandle> openings;
    int64_t cycle = 0;
    Side side = Side::Long;
    Enrollment enrollment;
    std::shared_ptr<const OpeningReadback> external_openings;
};
struct CohortClose {
    CohortHandle cohort;
};
using Authority = std::variant<BookTransaction, Wait, ArmedTransaction, UnboundBookClose, BookClose,
                               OpeningClose, OpeningsClose, CohortClose>;

/// Native authorization receipt, converted to a call-local financial
/// SelectedOpeningSet only at the consumer's settlement boundary.
struct SelectedExposure {
    int64_t cycle = 0;
    std::vector<uint64_t> incarnations;
};
/// What one execution acted on: the whole book, one opening's exposure, or a bound
/// selection. Reported on ExecutionAppliedEvent::scope. The financial
/// execution::CloseScope remains the original two-alternative type; this is the
/// native view, and a selected close's committed row range identifies the actual
/// contributors.
using ExecutionScope = std::variant<execution::Book, execution::OpeningExposure, SelectedExposure>;

struct MarketReady {};
struct LimitReady {};
struct StopIdle {};
struct StopActive {};
struct StopLimitPending {};
struct StopLimitLive {};
struct TrailWaitArm {};
/// A trail riding its running best. `activation_ordinal` is the ordinal of
/// this request's own TrailArm ActivatedEvent -- NativeTrailState's
/// activation_ordinal, kept in state so it outlives the journal window -- and
/// 0 for a successor that retained its predecessor's tracking
/// (ReplaceOptions::retain_trigger_state), which never armed itself. A
/// re-price that kept the handle (ReplaceOptions::keep_handle) keeps it: that
/// same request armed.
struct TrailTrack {
    double best = 0.0;
    uint64_t activation_ordinal = 0;
};
/// A triggered trail; `activation_ordinal` carries TrailTrack's.
struct TrailActive {
    double best_at_trigger = 0.0;
    uint64_t activation_ordinal = 0;
};
using TriggerState = std::variant<MarketReady, LimitReady, StopIdle, StopActive, StopLimitPending,
                                  StopLimitLive, TrailWaitArm, TrailTrack, TrailActive>;

struct AllowanceUnset {};
struct AllowanceUnits {
    uint64_t point_ordinal = 0;
    double initial = 0.0;
    double left = 0.0;
};
struct AllowanceAllScope {
    uint64_t point_ordinal = 0;
};
struct AllowanceDeferred {
    uint64_t point_ordinal = 0;
};
using Allowance = std::variant<AllowanceUnset, AllowanceUnits, AllowanceAllScope,
                               AllowanceDeferred>;

struct PendingNone {};
struct PendingDeferred {
    double total = 0.0;
    uint64_t count = 0;
    EventId tail_receipt;
};
using PendingAdjustments = std::variant<PendingNone, PendingDeferred>;

struct PositionFlat {};
struct PositionNonflat {
    int64_t cycle = 0;
    Side side = Side::Long;
};
using PositionIdentity = std::variant<PositionFlat, PositionNonflat>;

struct OpeningObservation {
    RequestHandle queried_opening;
    int64_t queried_cycle = 0;
    PositionIdentity current_position;
    bool has_live_matching_lot = false;
};

/// Borrowed through the enclosing command/evaluation and any prepare/install
/// pair that copies its TargetObservation, including nested reads.
class OpeningObservationReadback {
public:
    virtual ~OpeningObservationReadback() noexcept = default;
    virtual std::uint64_t count() const noexcept = 0;
    virtual detail::ScratchStatus observation_at(
        std::uint64_t index, OpeningObservation& out) const noexcept = 0;
};

// A target's published layout has one pointer for the readback. Borrowed
// readers keep their original pointer value. Owned readers share an
// intrusive reference; copying a target never copies its spilled rows.
class RetainedObservations : public OpeningObservationReadback {
    friend class ObservationLink;
    mutable std::atomic<std::size_t> references_{1};
};

class ObservationLink {
    static_assert(alignof(OpeningObservationReadback) >= 2);
    static constexpr std::uintptr_t owned = 1;
    std::uintptr_t bits_ = 0;
    void release() noexcept {
        if (!(bits_ & owned)) return;
        const auto* reader = static_cast<const RetainedObservations*>(get());
        if (reader->references_.fetch_sub(1, std::memory_order_acq_rel) == 1) delete reader;
    }
public:
    ObservationLink(const OpeningObservationReadback* reader = nullptr) noexcept
        : bits_(reinterpret_cast<std::uintptr_t>(reader)) {}
    ObservationLink(const ObservationLink& other) noexcept : bits_(other.bits_) {
        if (bits_ & owned)
            static_cast<const RetainedObservations*>(get())->references_.fetch_add(
                1, std::memory_order_relaxed);
    }
    ObservationLink(ObservationLink&& other) noexcept : bits_(std::exchange(other.bits_, 0)) {}
    ObservationLink& operator=(ObservationLink other) noexcept {
        std::swap(bits_, other.bits_);
        return *this;
    }
    ~ObservationLink() { release(); }
    const OpeningObservationReadback* get() const noexcept {
        return reinterpret_cast<const OpeningObservationReadback*>(bits_ & ~owned);
    }
    operator const OpeningObservationReadback*() const noexcept { return get(); }
    const OpeningObservationReadback* operator->() const noexcept { return get(); }
    void retain(std::unique_ptr<RetainedObservations> reader) noexcept {
        release();
        const OpeningObservationReadback* ptr = reader.release();
        bits_ = ptr ? reinterpret_cast<std::uintptr_t>(ptr) | owned : 0;
    }
};
static_assert(sizeof(ObservationLink) == sizeof(const OpeningObservationReadback*));

struct TargetObservation {
    PositionIdentity current_position;
    std::optional<OpeningObservation> opening;
    std::vector<OpeningObservation> openings;
    ObservationLink external_openings{};
};

std::uint64_t opening_observation_count(const TargetObservation&) noexcept;
detail::ScratchStatus opening_observation_at(
    const TargetObservation&, std::uint64_t, OpeningObservation&) noexcept;

/// Who authored a request. Host is every request a host submits, replaces or
/// cancels, and it is the whole existing population: it folds nothing into the
/// continuation digest, so no established hash moves. KernelLiquidation marks
/// the margin model's own Reduce or Flatten; KernelRisk marks the Flatten a
/// NativeRiskAction::FlattenAndBlock breach issues at its breach point
/// (native_execution_consumer.cpp, pinned by tests/test_native_risk_limits.cpp).
enum class RequestOrigin : std::uint8_t {
    Host = 0,
    KernelLiquidation = 1,
    KernelRisk = 2,
};

/// The immutable accepted form of one request: its handle, the request value as
/// accepted, its birth (acceptance ordinal and decision floor), its origin
/// (RequestOrigin::Host, or the kernel's own for a liquidation or a risk flatten)
/// and its authority. Every event carries a shared pointer to it, so a reader
/// holds the definition the kernel matched against and not a later re-read.
struct RequestDefinition {
    RequestHandle handle;
    Request request;
    Birth birth;
    std::optional<RequestHandle> predecessor;
    /// Appended last so every existing aggregate initializer keeps its meaning.
    RequestOrigin origin = RequestOrigin::Host;
    /// The first handle of this request's replace chain -- the request the
    /// chain began with, which is how a cohort roster names every request of
    /// the chain (cohort_add, cohort_contains). Empty for a request that
    /// replaced nothing: its chain begins with itself. Set by the core at the
    /// replace that creates the definition, from the predecessor's own root,
    /// so it never needs the predecessor's journal events. Appended after
    /// `origin` for the same reason `origin` was.
    std::optional<RequestHandle> root;
    /// Where the definition stands in the run's queue: the number of the
    /// run's request sequence the command that placed it took. Matching
    /// breaks a tie at one cursor oldest number first, and the working book
    /// is held in this order (WorkingRequestCore::live). 0, as every accepted
    /// request and replace successor has it, means the handle's incarnation,
    /// the number its command took; a re-price that kept the handle
    /// (ReplaceOptions::keep_handle) or an armed limit takes a new place. Read it
    /// through LiveRequest::priority. Appended after `root`, like it.
    uint64_t priority = 0;
    /// The book binding a replace carried forward (ReplaceOptions::
    /// keep_binding): the cycle and side of the book its predecessor was bound
    /// to. The request starts unbound, and at its first evaluation a live book
    /// with this cycle and side binds it with no CloseBoundEvent. Empty for
    /// every other definition.
    std::optional<PositionNonflat> kept_binding;
};
using DefinitionRef = std::shared_ptr<const RequestDefinition>;

struct LiveRequest {
    static constexpr std::uint8_t format_version = 1;
    DefinitionRef definition;
    Remaining remaining = RemainingUnbound{};
    Authority authority = UnboundBookClose{};
    TriggerState trigger_state = MarketReady{};
    Allowance allowance = AllowanceUnset{};
    PendingAdjustments pending = PendingNone{};
    /// Measurements from the call that created this request.
    std::optional<double> sizing_units;   // Sized with SizeTime::AtAcceptance
    // Exposure for a reduction; for an opening, the ceiling in quote
    // currency, or available account funds if the size is deferred.
    std::optional<double> sizing_scope;
    std::optional<double> sizing_price;   // SizePrice::Signal / SignalOnTick
    std::optional<double> opening_fx;     // Rate used to price the opening at the call.

    static std::optional<Side> deferred_opening_side(const Request& request) noexcept {
        if (const auto* sized = std::get_if<Sized>(&request.intent))
            if (sized->time == SizeTime::AtMatch) return sized->side;
        if (const auto* host = std::get_if<HostSized>(&request.intent))
            if (host->kind == HostSizedKind::Open) return host->side;
        return std::nullopt;
    }

    std::optional<double> opening_price_limit() const noexcept {
        if (deferred_opening_side(request()) || std::holds_alternative<Reduce>(request().intent))
            return std::nullopt;
        return sizing_scope;
    }

    const RequestHandle& handle() const noexcept { return definition->handle; }
    const Request& request() const noexcept { return definition->request; }
    bool priced_book_close() const noexcept {
        return (std::holds_alternative<BookClose>(authority)
                || std::holds_alternative<UnboundBookClose>(authority))
            && !std::holds_alternative<Market>(request().trigger);
    }
    const Birth& birth() const noexcept { return definition->birth; }
    const std::optional<RequestHandle>& predecessor() const noexcept {
        return definition->predecessor;
    }
    /// Its place in the queue (RequestDefinition::priority): the handle's
    /// incarnation, unless a re-price or activation took a later number.
    uint64_t priority() const noexcept {
        return definition->priority != 0 ? definition->priority : definition->handle.incarnation;
    }
};

/// Whether a request may be considered at this driver point: the point's ordinal
/// must be strictly past the birth acceptance ordinal AND its effective time at or
/// past the birth's decision-time lower bound. This is the birth gate — it is why
/// a request accepted on bar N cannot fill on that bar's already delivered
/// opening — and a request born mid-path in on_native_applied is admitted at the
/// current cursor instead, on the unconsumed suffix of that segment.
inline bool point_eligible(const LiveRequest& live,
                           uint64_t point_ordinal,
                           int64_t effective_time_ms) noexcept {
    return point_eligible(live.birth(), point_ordinal, effective_time_ms);
}

/// v2 exact binary64 grid: r=abs(q)/s, n=round(r) half away from zero, g=n*s.
/// Intermediates finite, 1<=n<=2^53, abs(abs(q)-g) <= 4*ulp(max(abs(q),abs(g)))
/// and < s/2. ulp is nextafter toward +inf. Does not rewrite q.
inline bool quantity_on_grid(double q, double step) noexcept {
    return order_action::on_quantity_grid(q, step);
}

/// Why a command was refused. The decision is made at submit or replace,
/// before any new request record exists. The request may have an invalid
/// quantity or basis, an off-grid quantity, an owner the intent may not take,
/// a trigger the run cannot resolve, or an opening the run refuses at
/// placement (PlacementAdmission).
enum class RequestRejectReason : std::uint8_t {
    InvalidQuantity = 0,
    OffGrid = 1,
    InvalidTrigger = 2,
    InvalidCapacity = 3,
    InvalidOwner = 4,
    InvalidQuantityBasis = 5,
    InvalidGroup = 6,
    /// An opening with a known size failed admission at the call (rules 4 and 19).
    PlacementAdmission = 7,
};

enum class SubmitStatus { Accepted, Rejected };
enum class ReplaceStatus { Replaced, ReplaceRejected, NotWorking, InvalidHandle };
enum class CancelStatus { Cancelled, NotWorking, InvalidHandle };

/// What submit answers. Accepted carries a timeline ordinal and a RequestHandle
/// (session, run, incarnation); Rejected carries a rejection ordinal, no handle
/// and a reason. Acceptance is not a fill: no lot, no cash and no fee moves here,
/// and the ordinary fill appears later as an ExecutionAppliedEvent on the same
/// command history.
struct SubmitResult {
    SubmitStatus status = SubmitStatus::Rejected;
    uint64_t event_ordinal = 0;
    std::optional<RequestHandle> handle;
    std::optional<RequestRejectReason> reason;
};

struct ReplaceResult {
    ReplaceStatus status = ReplaceStatus::InvalidHandle;
    uint64_t event_ordinal = 0;
    std::optional<RequestHandle> successor;
    std::optional<RequestRejectReason> reason;
};

struct CancelResult {
    CancelStatus status = CancelStatus::InvalidHandle;
    uint64_t event_ordinal = 0;
};

/// Why a CANDIDATE was refused at a matching point. Every refusal is terminal:
/// the MatchRejectedEvent ends the request, and a host that still wants it
/// submits again. OpeningDirection, MaxAbsUnits, InitialMargin and RiskLimit
/// are admission gates; TermsUnresolved is a host-sized or basis-sized
/// quantity that could not be resolved; NoOppositeExposure and
/// InvalidTerms are shapes the answered terms cannot take;
/// UnrepresentableQuantity is a quantity the settlement cannot book exactly on
/// the book it met.
enum class MatchRejectReason : std::uint8_t {
    NonpositivePrice = 0,
    OpeningDirection = 1,
    MaxAbsUnits = 2,
    /// The fill would leave more open lots than the run allows.
    MaxOpenLots = 3,
    InitialMargin = 4,
    TermsUnresolved = 5,
    InvalidTerms = 6,
    NoOppositeExposure = 7,
    HostPrecommit = 8,
    /// An opening refused while the run spec's generic risk limits are
    /// blocking (L9). Reduces never reach this gate.
    RiskLimit = 9,
    /// The settlement's inspection answered execution::Status::
    /// UnrepresentableQuantity: a close split binary64 cannot hold (a rest
    /// below half an ulp of the lot it ends in, a whole lot that cannot
    /// decrement the rest or move the running sum), a reduction or transaction
    /// the position absorbs, or an opening the surviving book absorbs; or the
    /// request core cannot take the fill off the request's own units
    /// (CoreFailure::NonrepresentableQuantity: a scope of dust closed by a far
    /// larger request);
    /// or what an off-grid Reduce the grid admitted as a FIFO boundary of its
    /// scope settles no longer closes whole lots of the book it meets
    /// (CommandContext::units_are_scope_boundary). The request ends here,
    /// nothing moves, and the run goes on; the settlement's and the core's
    /// cases stopped the whole run before the representable-quantity refusal change.
    UnrepresentableQuantity = 10,
};

/// Which price a candidate is being offered at: the point's own price, or the
/// request's trigger level (a crossing that books the level itself). A host reads
/// it off the terms facts, and the trail suites read it back off the applied event
/// to tell a level fill from a path fill.
enum class NativeCandidatePriceKind : std::uint8_t {
    PointPrice = 0,
    TriggerLevel = 1,
    CurrentQuote = 2,
};

enum class OpeningShape : std::uint8_t {
    Transact = 0,
    ReverseTo = 1,
    CloseOpposite = 2,
};

struct ExecutionTerms {
    double resolved_price = 0.0;
    std::optional<double> units;
    OpeningShape shape = OpeningShape::Transact;
    ExecutionGridPolicy grid_policy = ExecutionGridPolicy::SnapToGrid;
};

/// The settlement shape one execution takes. Derived by the kernel from the intent
/// and the answered terms; a host never constructs it.
using ExecutionPlan = std::variant<execution::Flatten, order_action::Reduce,
                                   order_action::Transact, execution::ReverseTo>;

inline ExecutionPlan to_execution_plan(const execution::Action& action) {
    return std::visit([](const auto& alternative) -> ExecutionPlan {
        return alternative;
    }, action);
}

struct TermsResolvedInput {
    NativeCandidatePriceKind price_kind = NativeCandidatePriceKind::PointPrice;
    bool shared_cursor_collision = false;
    double raw_price = 0.0;
    double default_resolved_price = 0.0;
    ExecutionTerms terms;
};

/// Why a request left the book. Host is an explicit cancel or a same-id call that replaces it
/// (order machine rule 5d); Group an OCA sibling's effect; OwnerGone a parent that was rejected,
/// replaced or cancelled, which ends its waiting children; Superseded the kernel withdrawing its
/// own liquidation before re-pricing it. Every reason is carried on a CancelledEvent.
enum class CancelReason : std::uint8_t {
    User = 0,
    Group = 1,
    OwnerGone = 2,
    UnsupportedRelation = 3,
    /// A kernel-originated request the kernel itself withdrew: the liquidation
    /// level or its units moved, or the requirement is no longer breached.
    Superseded = 4,
};

enum class AppliedTerminalReason : std::uint8_t {
    WorkingUnitsSatisfied = 0,
    Flattened = 1,
    TargetExhausted = 2,
};

enum class ActivationKind : std::uint8_t {
    Stop = 0,
    StopLimit = 1,
    TrailArm = 2,
    TrailTrigger = 3,
};

enum class CoreFailure : std::uint8_t {
    Invariant = 0,
    InvalidCause = 1,
    NonrepresentableQuantity = 2,
    MissingObservation = 3,
    StaleHandle = 4,
    UnsupportedTransition = 5,
    ConflictingReceipt = 6,
    /// A group deduction's pending total that overflows binary64 (or a
    /// non-finite reservation, which a valid run does not reach). A deduction
    /// binary64 cannot take off its recipient is absorbed instead (the
    /// absorbed-deduction rule); it failed the run with this discriminator before.
    UnrepresentableReservation = 7,
    InvalidScope = 8,
    InvalidProposal = 9,
    ObservationMismatch = 10,
};

enum class DriverEligibilityClass : std::uint8_t {
    ObservedPrint = 0,
    CarriedOpen = 1,
    TickAfterCalculation = 2,
    ConfirmedOpen = 3,
    ConfirmedExcursion = 4,
    ConfirmedAfterCalculationClose = 5,
    CurrentExecution = 6,
};

enum class CommandSurface : std::uint8_t { General = 0, MarketOnly = 1 };

/// One request was accepted: the definition, and the timeline ordinal it was
/// accepted at. The first event of every request's history.
struct AcceptedEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    CommandSurface surface = CommandSurface::General;
    const RequestHandle& handle() const noexcept { return definition->handle; }
    const Request& request() const noexcept { return definition->request; }
    const Birth& birth() const noexcept { return definition->birth; }
};

struct RejectedEvent {
    uint64_t ordinal = 0;
    Request request;
    RequestRejectReason reason = RequestRejectReason::InvalidQuantity;
    CommandSurface surface = CommandSurface::General;
    int decision_bar_index = -1;
    int64_t decision_time_ms = 0;
};

struct ReplacedEvent {
    uint64_t ordinal = 0;
    DefinitionRef predecessor_definition;
    DefinitionRef successor_definition;
    CommandSurface surface = CommandSurface::General;
    const RequestHandle& predecessor() const noexcept { return predecessor_definition->handle; }
    const Request& predecessor_request() const noexcept { return predecessor_definition->request; }
    const RequestHandle& successor() const noexcept { return successor_definition->handle; }
    const Request& successor_request() const noexcept { return successor_definition->request; }
    const Birth& successor_birth() const noexcept { return successor_definition->birth; }
    /// Whether the replace kept the handle (ReplaceOptions::keep_handle): the
    /// successor definition is the same request re-priced, and only such a
    /// definition carries a priority of its own.
    bool kept_handle() const noexcept { return successor_definition->priority != 0; }
};

struct ReplaceRejectedEvent {
    uint64_t ordinal = 0;
    DefinitionRef live_definition;
    Request attempted;
    RequestRejectReason reason = RequestRejectReason::InvalidQuantity;
    CommandSurface surface = CommandSurface::General;
    int decision_bar_index = -1;
    int64_t decision_time_ms = 0;
    const RequestHandle& target() const noexcept { return live_definition->handle; }
    const Request& live_request() const noexcept { return live_definition->request; }
};

struct CancelledEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    CancelReason reason = CancelReason::User;
    std::optional<EventId> cause;
    Authority prior_authority = UnboundBookClose{};
    RemainingProjection unexecuted = RemainingProjectionUnbound{};
    PendingAdjustments pending = PendingNone{};
    int decision_bar_index = -1;
    int64_t decision_time_ms = 0;
    const RequestHandle& handle() const noexcept { return definition->handle; }
    const Request& request() const noexcept { return definition->request; }
};

struct NotWorkingEvent {
    uint64_t ordinal = 0;
    RequestHandle target;
    std::optional<Request> attempted;
    CommandSurface surface = CommandSurface::General;
};

struct InvalidHandleEvent {
    uint64_t ordinal = 0;
    RequestHandle target;
    std::optional<Request> attempted;
    CommandSurface surface = CommandSurface::General;
};

/// A reduction or a flatten that had nothing to close: terminal, with no execution
/// identity, no fill, no fee and no physical action. It is an outcome, not a
/// failure.
struct NoEffectEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    RemainingProjection remaining = RemainingProjectionUnbound{};
    Authority authority = UnboundBookClose{};
    MatchCursor cursor{};
    const RequestHandle& handle() const noexcept { return definition->handle; }
    const Request& request() const noexcept { return definition->request; }
    const Birth& birth() const noexcept { return definition->birth; }
};

/// One candidate's execution terms, recorded. For a request whose units were
/// deferred it also binds them: it spends the pending group chain
/// (`prior_adjustment_ids`, `pending_total`), takes `effective_deduction` off the
/// resolved units and leaves `remaining_after`. That deduction is 0 with a
/// positive `pending_total` and positive resolved units when binary64 cannot
/// take the total off them -- absorbed, and the units stand (the absorbed-deduction rule).
struct TermsResolvedEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    MatchCursor cursor{};
    TermsResolvedInput input;
    std::vector<EventId> prior_adjustment_ids;
    double pending_total = 0.0;
    double effective_deduction = 0.0;
    RemainingProjection remaining_before = RemainingProjectionDeferred{};
    RemainingProjection remaining_after = RemainingProjectionUnits{};
    Allowance allowance_after = AllowanceUnset{};
    const RequestHandle& handle() const noexcept { return definition->handle; }
    const Request& request() const noexcept { return definition->request; }
    const Birth& birth() const noexcept { return definition->birth; }
};

/// A candidate the run refused, with its MatchRejectReason and the cursor it was
/// refused at. It carries an event ordinal but no execution identity, and it is
/// the request's last event: every match refusal erases the live request.
struct MatchRejectedEvent {
    uint64_t ordinal = 0;
    MatchRejectReason reason = MatchRejectReason::OpeningDirection;
    DefinitionRef definition;
    RemainingProjection remaining = RemainingProjectionUnbound{};
    Authority authority = UnboundBookClose{};
    MatchCursor cursor{};
    std::optional<ExecutionTerms> attempted_terms;
    const RequestHandle& handle() const noexcept { return definition->handle; }
    const Request& request() const noexcept { return definition->request; }
    const Birth& birth() const noexcept { return definition->birth; }
};

struct CloseBoundEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    int64_t cycle = 0;
    Side side = Side::Long;
    MatchCursor cursor{};
    Authority before = UnboundBookClose{};
    Authority after = UnboundBookClose{};
};

struct ActivatedEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    ActivationKind kind = ActivationKind::Stop;
    TriggerState before = StopIdle{};
    TriggerState after = StopActive{};
    double reached_price = 0.0;
    MatchCursor cursor{};
};

/// One committed execution: the definition, the cursor, the resolved price and
/// units, the scope it acted on, the committed closed-row range, the cycle on
/// either side, and the ticket it booked under. Delivered to on_native_applied and
/// recorded in native_events(); the account observation that follows it shares its
/// ordinal.
struct ExecutionAppliedEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    /// On an observed print, raw_price is the incoming trade price.
    /// A crossed order can book a different resolved_price.
    double raw_price = 0.0;
    double resolved_price = 0.0;
    double current_ticket = 0.0;
    std::size_t first_trade_index = 0;
    std::size_t closed_trade_count = 0;
    uint64_t opened_lot_incarnation = 0;
    double closed_units = 0.0;
    double opened_units = 0.0;
    double filled_working = 0.0;
    RemainingProjection remaining_before = RemainingProjectionUnbound{};
    RemainingProjection remaining_after = RemainingProjectionUnbound{};
    Allowance allowance_before = AllowanceUnset{};
    Allowance allowance_after = AllowanceUnset{};
    bool terminal = true;
    std::optional<AppliedTerminalReason> terminal_reason;
    int64_t cycle_before = 0;
    int64_t cycle_after = 0;
    ExecutionScope scope = execution::Book{};
    MatchCursor cursor{};
    const RequestHandle& handle() const noexcept { return definition->handle; }
    const Request& request() const noexcept { return definition->request; }
    const Birth& birth() const noexcept { return definition->birth; }
    int64_t effective_time_ms() const noexcept { return cursor.point.effective_time_ms; }
    int64_t interval_open_ms() const noexcept { return cursor.point.open_ms; }
    int64_t interval_last_traded_close_ms() const noexcept {
        return cursor.point.last_traded_close_ms;
    }
    int interval_index() const noexcept { return cursor.point.interval_index; }
    std::uint8_t provenance() const noexcept {
        return static_cast<std::uint8_t>(cursor.point.provenance);
    }
};

/// A group effect's deduction from a live sibling whose remaining units are
/// known (GroupEffect::Reduce): `requested_delta` is the member fill's
/// `filled_working`, `actual_deduction` the part taken -- capped at `before`,
/// which then cancels the sibling -- and `after` is fl(before -
/// actual_deduction). A deduction binary64 cannot take off `before` (at most
/// half an ulp of it: fl(before - d) is `before`) is absorbed (the absorbed-deduction rule):
/// `actual_deduction` is 0 and `after` equals `before`, the exact binary64
/// result, and the member's fill stands. A deduction that is taken is positive,
/// so an `actual_deduction` of 0 names an absorbed one.
struct ReservationReducedEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    EventId cause;
    RequestHandle recipient;
    GroupEffect effect = GroupEffect::Reduce;
    double requested_delta = 0.0;
    double actual_deduction = 0.0;
    RemainingUnits before{};
    RemainingProjection after = RemainingProjectionUnits{};
};

/// A group effect's deduction deferred into a standing sibling whose units are not known
/// yet: its pending total grows by `deferred_delta`, in commit order, and the
/// receipts chain back through `previous_pending_receipt` until the terms
/// bind its units. A child waiting for its parent is not a recipient. A
/// fill the total cannot move (fl(total + fill) is the total) is absorbed (R5
/// lane K-ULP5): `deferred_delta` is 0, `pending_after` is `pending_before` and
/// the event joins no chain. A total below half an ulp of a later fill rounds
/// into it, as binary64 addition does.
struct DeferredGroupAdjustmentEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    EventId cause;
    RequestHandle recipient;
    GroupEffect effect = GroupEffect::Reduce;
    double deferred_delta = 0.0;
    PendingAdjustments pending_before = PendingNone{};
    PendingDeferred pending_after{};
    std::optional<EventId> previous_pending_receipt;
};

/// A Reduce{OwnerOpenedUnits} was bound, at its owner's fill, to what that fill
/// opened. It is how a bracket child's size becomes a number, and it precedes the
/// ArmedEvent of the same drain. While waiting it was not a group member:
/// `prior_adjustment_ids` is empty, `pending_total` and `effective_deduction`
/// are zero, and `remaining` holds all `source_units`.
struct QuantityBoundEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    EventId source;
    double source_units = 0.0;
    std::vector<EventId> prior_adjustment_ids;
    double pending_total = 0.0;
    double effective_deduction = 0.0;
    RemainingProjection remaining = RemainingProjectionUnits{};
};

/// At the arm an anchored leg becomes Absolute. Its definition carries the
/// checked request price (fill + offset or the host's answer), just as the
/// live book and C working rows do. Under NativeArmScope::Book the event
/// also carries the BookClose the leg acquired.
struct ArmedEvent {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    Authority before = Wait{};
    Authority after = ArmedTransaction{};
    Enrollment enrollment = EnrollmentFromApplied{};
    std::optional<EventId> quantity_resolution;
};

/// The account's decision and its actual fill. A delayed fill retains the
/// equity and maintenance requirement that caused the order to be issued.
struct MarginCallEvent {
    std::string id;
    std::int64_t bar_time_ms = 0;
    double units = 0.0;
    double fill_price = 0.0;
    double equity = 0.0;
    double required = 0.0;
    std::uint64_t ticket = 0;
};

/// The journal envelope is not part of the host's notification.
struct MarginCallReceipt {
    uint64_t ordinal = 0;
    DefinitionRef definition;
    EventId applied;
    MatchCursor cursor{};
    MarginCallEvent call;
    const RequestHandle& handle() const noexcept { return definition->handle; }
    const Request& request() const noexcept { return definition->request; }
};

/// Which generic risk limit of NativeRunSpec::risk a NativeRiskEvent reports.
enum class RiskLimitKind : std::uint8_t {
    MaxDrawdown = 0,
    MaxIntradayLoss = 1,
    MaxConsecutiveLossDays = 2,
    MaxFillsPerDay = 3,
};

/// One generic risk limit breaching (L9). It is not bound to a request: the
/// block it opens is an account fact, so this event carries no definition.
/// `limit` is the threshold in the unit the breach was measured in — account
/// currency for the two loss limits (a percent limit is already resolved
/// against its basis equity here), days or fills for the two counts — and
/// `observed` is the measured value that reached it. `day_ordinal` is the
/// risk day the breach happened on, on the spec's own day basis, and `cursor`
/// is the point it was measured at.
struct NativeRiskEvent {
    uint64_t ordinal = 0;
    RiskLimitKind kind = RiskLimitKind::MaxDrawdown;
    double limit = 0.0;
    double observed = 0.0;
    std::int64_t day_ordinal = 0;
    MatchCursor cursor{};
};

/// Every alternative of one request's history, as one value. native_events()
/// returns them as the NativeEventKind::Command rows, and
/// strategy_native_events_v1 flattens the same set into one tagged POD. The
/// variant's size is pinned by the frozen C++ ABI fixtures.
using CommandEvent = std::variant<AcceptedEvent,
                                  RejectedEvent,
                                  ReplacedEvent,
                                  ReplaceRejectedEvent,
                                  CancelledEvent,
                                  NotWorkingEvent,
                                  InvalidHandleEvent,
                                  NoEffectEvent,
                                  MatchRejectedEvent,
                                  ExecutionAppliedEvent,
                                  CloseBoundEvent,
                                  ActivatedEvent,
                                  ReservationReducedEvent,
                                  DeferredGroupAdjustmentEvent,
                                  QuantityBoundEvent,
                                  ArmedEvent,
                                  TermsResolvedEvent,
                                  MarginCallReceipt,
                                  NativeRiskEvent>;

class JournalRecordSource final : public detail::ScratchByteSource {
public:
    explicit JournalRecordSource(const CommandEvent&) noexcept;
    std::uint64_t size() const noexcept override { return length_; }
    detail::ScratchStatus read(std::uint64_t, detail::ScratchBuffer) const noexcept override;
private:
    const CommandEvent* event_;
    std::uint64_t length_ = 0;
    detail::ScratchStatus status_ = detail::ScratchStatus::ok;
};
JournalRecordSource encode_journal_record(const CommandEvent&) noexcept;
// Owning decode is an explicit diagnostic surface; an allocation failure throws typed out_of_memory.
detail::ScratchStatus decode_journal_record(const detail::ScratchByteSource&,
    detail::ScratchBuffer, CommandEvent&);
/// Variable fields in schema order. Text and the session name before
/// each handle/id are byte slices. Numeric rows use index/count instead
/// of offset/length. An empty field emits one part with count zero.
struct JournalPayloadPart {
    enum class Kind { Text, Session, Opening, Adjustment, Incarnation };
    Kind kind;
    std::uint64_t offset, count;
    std::string_view bytes{};
    std::uint64_t run_number = 0, value = 0;
};
using JournalPayloadVisitor = bool (*)(void*, const JournalPayloadPart&);
detail::ScratchStatus visit_journal_payload(const detail::ScratchByteSource&,
    detail::ScratchBuffer, std::size_t payload_bytes, void*, JournalPayloadVisitor);
class WorkingRequestCore;
void bind_journal_codec(WorkingRequestCore&, detail::CommandScratchStore&);
detail::ScratchStatus append_journal_record(WorkingRequestCore&,
    const detail::ScratchByteSource&) noexcept;
const detail::ScratchReadback& journal_readback(const WorkingRequestCore&);

/// Almost every prepared command yields one history event. Keep that ordinary
/// transactional payload inline; the overflow vector preserves the existing
/// arbitrary-length behavior for group/lifecycle plans that emit more events.
class InlineCommandEvents {
public:
    InlineCommandEvents() = default;
    InlineCommandEvents(InlineCommandEvents&& other) noexcept : size_(other.size_) {
        for (std::size_t i = 0; i < size_ && i < inline_.size(); ++i) {
            inline_[i] = std::move(other.inline_[i]);
        }
        overflow_ = std::move(other.overflow_);
        other.size_ = 0;
    }
    InlineCommandEvents& operator=(InlineCommandEvents&& other) noexcept {
        if (this != &other) {
            clear();
            size_ = other.size_;
            for (std::size_t i = 0; i < size_ && i < inline_.size(); ++i) {
                inline_[i] = std::move(other.inline_[i]);
            }
            overflow_ = std::move(other.overflow_);
            other.size_ = 0;
        }
        return *this;
    }
    InlineCommandEvents(const InlineCommandEvents& other) : size_(other.size_) {
        for (std::size_t i = 0; i < size_ && i < inline_.size(); ++i) {
            inline_[i] = other.inline_[i];
        }
        overflow_ = other.overflow_;
    }
    InlineCommandEvents& operator=(const InlineCommandEvents& other) {
        if (this != &other) {
            clear();
            size_ = other.size_;
            for (std::size_t i = 0; i < size_ && i < inline_.size(); ++i) {
                inline_[i] = other.inline_[i];
            }
            overflow_ = other.overflow_;
        }
        return *this;
    }

    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    template<class Event>
    void emplace_back(Event&& event) {
        push_back(CommandEvent(std::forward<Event>(event)));
    }

    void push_back(CommandEvent event) {
        if (overflow_.empty() && size_ < inline_.size()) {
            inline_[size_++].emplace(std::move(event));
            return;
        }
        if (overflow_.empty()) {
            overflow_.reserve(inline_.size() * 2U);
            for (std::size_t i = 0; i < size_; ++i) {
                overflow_.push_back(std::move(*inline_[i]));
                inline_[i].reset();
            }
        }
        overflow_.push_back(std::move(event));
        ++size_;
    }

    void clear() noexcept {
        for (std::size_t i = 0; i < size_ && i < inline_.size(); ++i) {
            inline_[i].reset();
        }
        overflow_.clear();
        size_ = 0;
    }

    CommandEvent& front() noexcept { return (*this)[0]; }
    const CommandEvent& front() const noexcept { return (*this)[0]; }
    CommandEvent& operator[](std::size_t index) noexcept {
        return overflow_.empty() ? *inline_[index] : overflow_[index];
    }
    const CommandEvent& operator[](std::size_t index) const noexcept {
        return overflow_.empty() ? *inline_[index] : overflow_[index];
    }

private:
    std::array<std::optional<CommandEvent>, 2> inline_{};
    std::vector<CommandEvent> overflow_{};
    std::size_t size_ = 0;
};

/// What acceptance needs from the run to judge a command: the point's ordinal and
/// coordinate, the price tick the tick spellings resolve against, the quantity
/// grid, and the live book. Built by the consumer; a host never constructs one.
struct CommandContext {
    int64_t decision_time_ms = 0;
    std::optional<double> quantity_grid;
    std::optional<OpeningObservation> opening;
    CommandSurface surface = CommandSurface::General;
    std::vector<OpeningObservation> openings;
    /// Units the kernel calculated at the call for a Sized{AtAcceptance} request
    /// or the magnitude already cut for an explicit reduction.
    /// Without a sizing quote the matching path reports TermsUnresolved.
    std::optional<double> sizing_units;
    /// The run's price tick, needed only to resolve a tick-spelled trail
    /// offset or trigger anchor. A tick spelling without a usable tick here is
    /// rejected rather than silently read as a price distance.
    std::optional<double> price_tick;
    /// Placement-time sizing measurements the execution consumer owns, supplied
    /// only for the intent that asks for them. Appended last, exactly like
    /// sizing_units, so the existing positional aggregate initializers keep
    /// their meaning.
    ///
    /// sizing_scope: the exposure for a reduction sized at acceptance,
    ///   the opening ceiling in quote currency, or account funds for deferred size.
    /// sizing_price: the frozen signal price, for a Sized whose SizePrice is
    ///   Signal or SignalOnTick.
    /// sizing_admissible: false when the opening fails a check at the call (rules 4 and 19).
    std::optional<double> sizing_scope;
    std::optional<double> sizing_price;
    bool sizing_admissible = true;
    /// A Reduce's ExplicitUnits are a FIFO boundary of its scope: the binary64
    /// sum, in book order, of the scope's lots through one of them -- the head
    /// lot's own size, a prefix, the whole scope. Such a quantity is on the
    /// quantity grid whatever the grid predicate answers: these are the book's
    /// own quantities, which settlement arithmetic can move off any decimal
    /// grid; closing them takes whole lots and splits none (the representable-quantity refusal change).
    /// The execution consumer measures it at submit, for a request of
    /// ImmediateRemaining capacity; its candidate settles what then remains
    /// only on the grid, at a boundary of the scope as it stands or at least at
    /// its held total, and refuses anything else (MatchRejectReason::
    /// UnrepresentableQuantity). Appended last, like the members above.
    bool units_are_scope_boundary = false;
    const OpeningObservationReadback* external_openings = nullptr;
    /// Script-bar index and optional event-point decision time carried onto
    /// RejectedEvent / ReplaceRejectedEvent; negative bar index means unset.
    int decision_bar_index = -1;
    std::optional<int64_t> decision_event_time_ms;
    std::optional<double> opening_fx;
    /// Why the quote failed, when sizing_admissible is false.
    RequestRejectReason sizing_refusal = RequestRejectReason::PlacementAdmission;
};

struct EvaluationContext {
    MatchCursor cursor{};
    DriverEligibilityClass driver_class = DriverEligibilityClass::ObservedPrint;
    bool existing_matching_bit = false;
    /// Generic current-point delivery. At Open, the consumer sets this only for
    /// a market/immediate request born by the pre-open provider. On a continuous
    /// OHLC segment, it also admits a request born by an applied callback onto
    /// the unconsumed suffix. It is transient and never retained in a request.
    bool pre_open_birth_eligible = false;
    /// Set only while resolving a CohortClose candidate.  It carries the
    /// physical side of the currently live selected roster and is not retained
    /// in a request definition.
    std::optional<Side> cohort_side;
};

/// Called once before ArmedEvent. The offset is in price units. `kernel_level`
/// is the default working level: fill + offset placed on the declared tick
/// for this kind of request and side. Returning nullopt keeps the plain sum
/// in the trigger. A returned price is stored as supplied. Both must pass
/// the same representability check or the arm fails with PreparationError.
using AnchoredLevelResolver = std::function<std::optional<double>(
        const LiveRequest& leg, const ExecutionAppliedEvent& owner_fill, Side leg_side,
        double offset, double kernel_level)>;

/// The owner fill supplies the origin; the host may restate its level.
struct ArmContext {
    std::optional<double> price_tick;
    /// Empty or nullopt keeps fill + offset.
    AnchoredLevelResolver resolve_level;
};

struct BeginTrailTracking {
    MatchCursor cursor{};
    double reached_price = 0.0;
};
struct ObserveTrailExtremum {
    MatchCursor cursor{};
    double reached_price = 0.0;
};
struct ActivateStop {
    MatchCursor cursor{};
    double reached_price = 0.0;
};
struct ActivateStopLimit {
    MatchCursor cursor{};
    double reached_price = 0.0;
};
struct ActivateTrail {
    MatchCursor cursor{};
    double reached_price = 0.0;
};
using TriggerTransition = std::variant<BeginTrailTracking, ObserveTrailExtremum, ActivateStop,
                                       ActivateStopLimit, ActivateTrail>;

/// The declaration passed to activation checks. The historical rounding
/// fields remain for source compatibility; only the symbol defines prices.
struct ActivationGrid {
    double price_tick = 0.0;
    bool half_up = true;
    double ladder_tick = 0.0;
    double move = 0.0;
    double scale = 0.0;
    double unit = 0.0;
};

struct ExecutionProposal {
    MatchCursor cursor{};
    /// Carries the generic pre-open delivery authorization from the matching
    /// evaluation through the synchronous execution preparation.
    bool pre_open_birth_eligible = false;
    double raw_price = 0.0;
    double resolved_price = 0.0;
    ExecutionPlan physical_action{};
    /// The membership that authorized this match. The fill receipt reports
    /// the lots the close order settles against.
    ExecutionScope scope = execution::Book{};
    PositionIdentity pre_fill = PositionFlat{};
    double inspected_closed_units = 0.0;
    double inspected_opened_units = 0.0;
    double inspected_current_ticket = 0.0;
    TargetObservation pre_target{};
    // The pre-fill lots are gone by the direct apply. Keep their count
    // with the inspection, never on the working order or its receipt.
    std::optional<double> inspected_book_steps{};
    // These openings have claims but cannot take part in this fill.
    std::vector<RequestHandle> sleeping_openings{};
};

struct CommittedExecutionFacts {
    execution::Result result{};
    int64_t cycle_before = 0;
    int64_t cycle_after = 0;
    TargetObservation post_target{};
    ExecutionPlan committed_action{};
};

/// Where an install put its events: `first_index` is an ABSOLUTE journal
/// position -- the count of events the run committed before them -- so it
/// stays valid when the front of the journal is retired
/// (WorkingRequestCore::history_at reads it back).
struct EventRange {
    std::size_t first_index = 0;
    std::size_t count = 0;
};

struct Installed {
    EventRange events{};
};

enum class InstallError : std::uint8_t {
    StalePreparation = 0,
    WrongCoreOrRun = 1,
    AlreadyConsumed = 2,
};

using InstallResult = std::variant<Installed, InstallError>;

enum class NoChangeReason : std::uint8_t {
    NoTransition = 0,
    StillWaiting = 1,
    NotEligible = 2,
    NotWorking = 3,
    AlreadyApplied = 4,
};

struct NoChange {
    NoChangeReason reason = NoChangeReason::NoTransition;
};

/// A working-request preparation that could not produce a representable
/// instruction — a nonrepresentable quantity, most often. Reported as a settlement
/// failure, which fails the run: it is a contract breach, not a refused candidate.
struct PreparationError {
    CoreFailure code = CoreFailure::Invariant;
    EventId cause;
    RequestHandle target;
};

template <class T>
using Preparation = std::variant<T, NoChange, PreparationError>;

template <class R>
struct CommandInstalled {
    R result{};
    EventRange events{};
};

template <class R>
using InstalledCommand = std::variant<CommandInstalled<R>, InstallError>;

class PreparedSubmit;
class PreparedReplace;
class PreparedCancel;
class PreparedMutation;
class PreparedExecution;

struct EligibilityFacts {
    bool birth_ok = false;
    bool waiting = false;
    bool driver_ok = false;
    bool needs_close_bind = false;
    bool ready_to_match = false;
    Side position_side = Side::Long;
    bool is_buy = false;
    const Trigger* trigger = nullptr;
    const TriggerState* trigger_state = nullptr;
    const Remaining* remaining = nullptr;
    const Allowance* allowance = nullptr;
    const Authority* authority = nullptr;
};

/// A borrowed range of canonical roots in increasing incarnation order.
/// A member survives the end of its order until explicitly removed.
class CohortOrigins {
public:
    struct const_iterator {
        using iterator_category = std::input_iterator_tag;
        using value_type = RequestHandle;
        using difference_type = std::ptrdiff_t;
        using pointer = void;
        using reference = RequestHandle;

        const CohortOrigins* range = nullptr;
        std::size_t index = 0;
        std::uint64_t offset = 0;
        RequestHandle current{};
        RequestHandle operator*() const {
            return range->resident_ ? (*range->resident_)[index] : current;
        }
        const_iterator& operator++();
        const_iterator operator++(int) { auto old = *this; ++*this; return old; }
        bool operator==(const const_iterator& rhs) const {
            return range == rhs.range && index == rhs.index;
        }
        bool operator!=(const const_iterator& rhs) const { return !(*this == rhs); }
    };
    std::size_t size() const noexcept { return count_; }
    bool empty() const noexcept { return !count_; }
    std::size_t capacity() const noexcept { return resident_ ? resident_->capacity() : 0; }
    const_iterator begin() const;
    const_iterator end() const noexcept { return {this, count_}; }
    template<class Range>
    bool operator==(const Range& rhs) const {
        return size() == rhs.size() && std::equal(begin(), end(), rhs.begin());
    }
private:
    friend class WorkingRequestCore;
    void advance(const_iterator& it) const;
    const std::vector<RequestHandle>* resident_ = nullptr;
    const WorkingRequestCore* core_ = nullptr;
    std::uint64_t header_ = 0;
    std::size_t count_ = 0;
};

struct CohortRoster {
    CohortHandle handle{};
    /// Canonical origin handles in increasing incarnation order.
    std::vector<RequestHandle> origins;
};

enum class CohortReceiptOperation : std::uint8_t { Add = 0, Remove = 1 };
enum class CohortReceiptStatus : std::uint8_t {
    Applied = 0,
    InvalidHandle = 1,
    UnknownOrigin = 2,
    TerminalOrigin = 3,
};
struct CohortReceipt {
    CohortReceiptOperation operation = CohortReceiptOperation::Add;
    CohortReceiptStatus status = CohortReceiptStatus::InvalidHandle;
    CohortHandle cohort{};
    RequestHandle origin{};
};

/// One group-effect receipt: the applied event that caused it, the request it
/// acted on, the effect, and the ordinal of the event that recorded the
/// outcome. A drain that meets the same cause, recipient and effect again finds
/// it and applies nothing (WorkingRequestCore::group_effect_receipt).
struct GroupEffectReceipt {
    EventId cause{};
    RequestHandle recipient{};
    GroupEffect effect = GroupEffect::Reduce;
    uint64_t outcome_ordinal = 0;
};

/// Payload row policy for pending batches and committed-row read caches.
/// Shared line metadata is additional; retained history/backing admission are
/// independent. Zero disables optional residency. One fixed pending record
/// per store remains so prepared installation cannot allocate or do I/O.
struct TailWindowConfig {
    std::size_t successor_root_rows = 64;
    std::size_t receipt_rows = 64;
    std::size_t chain_segment_rows = 16;
};

/// Storage observations only, excluded from continuation state.
struct TailWindowStats {
    std::size_t successor_root_capacity_rows = 0;
    std::size_t receipt_capacity_rows = 0;
    std::size_t chain_index_capacity_rows = 0;
    std::uint64_t successor_root_reads = 0;
    std::uint64_t receipt_reads = 0;
    std::uint64_t chain_index_reads = 0;
    std::uint64_t chain_id_reads = 0;
    std::uint64_t successor_root_read_bytes = 0;
    std::uint64_t receipt_read_bytes = 0;
    std::uint64_t chain_index_read_bytes = 0;
    std::size_t successor_root_pending_bytes = 0;
    std::size_t receipt_pending_bytes = 0;
    std::size_t chain_index_pending_bytes = 0;
    std::size_t successor_root_control_bytes = 0;
    std::size_t receipt_control_bytes = 0;
    std::size_t chain_index_control_bytes = 0;
};

enum class TailWindowKind { successor_roots, receipts, chain_segments };

// Internal matching inputs for a run. The borrowed context must outlive
// matching. The selector is a read-only query on an accepted request; its
// answer is folded for each live stop-limit. The defaults retain ordinary
// open and stop-limit matching.
struct LimitPenetrationPolicy {
    bool require_at_open = false;
    const void* context = nullptr;
    bool (*for_activated_stop)(const void*, const RequestHandle&) noexcept = nullptr;
};

class WorkingRequestCore {
public:
    class CohortView;
    class JournalView;
    class LiveView;
    explicit WorkingRequestCore(RunIdentity identity);
    WorkingRequestCore(RunIdentity identity, TailWindowConfig windows);
    /// Inclusive committed-row read-cache allowances. Pending write batches
    /// keep their internal defaults, independently of these optional caches.
    WorkingRequestCore(RunIdentity identity, CacheCapacity successor_roots,
                       CacheCapacity receipts, CacheCapacity chain_segments);
    TailWindowConfig tail_window_config() const noexcept;
    TailWindowStats tail_window_stats() const noexcept;
    detail::NativeWindowStats native_window_stats() const noexcept {
        return instance_ ? instance_->peaks : detail::NativeWindowStats{};
    }
    detail::ReadThroughCacheStats tail_read_cache_stats(TailWindowKind kind) const noexcept;
    WorkingRequestCore(const WorkingRequestCore&) = delete;
    WorkingRequestCore& operator=(const WorkingRequestCore&) = delete;
    /// Move transfers the complete run. The source becomes empty/unbound;
    /// commands throw invalid_argument without mutation until reset rebinds it.
    /// Self move-assignment preserves the current run.
    WorkingRequestCore(WorkingRequestCore&& other) noexcept;
    WorkingRequestCore& operator=(WorkingRequestCore&& other) noexcept;
    void set_successor_roots_directory(const std::string& directory); // After reset, before the first spill; empty uses TMPDIR or /tmp.
    void bind_scratch_slab(const std::shared_ptr<::pineforge::detail::ScratchSlab>& slab);
    void reset(RunIdentity identity);

    const RunIdentity& identity() const noexcept { return identity_; }
    /// The working book, in queue order: ascending LiveRequest::priority,
    /// which is incarnation order until a re-price keeps a handle
    /// (ReplaceOptions::keep_handle) and takes its request to the back.
    /// The book is a read view (LiveView). Up to a fixed bound its rows are
    /// resident; a larger book keeps its newest rows outside the heap, in an
    /// external ordered table, and the view reads them back in queue order.
    /// A row the view hands out stays valid until the next few spilled rows it
    /// reads or the next command; a command that targets a row outside the
    /// heap brings that row back first.
    LiveView live() const noexcept;
    /// How many requests are live, resident or not, in O(1); and the request
    /// at queue rank `rank` (std::out_of_range when none).
    std::size_t live_size() const noexcept;
    const LiveRequest& live_at(std::size_t rank) const;
    /// Whether some live rows are outside the heap: live_at and live_back
    /// then walk the book in queue order instead of indexing it.
    bool book_spilled() const noexcept { return spilled_count() != 0; }
    /// The command journal's retained window, oldest first. Commits append at
    /// the back and retire_history drops a prefix, so the window holds the
    /// absolute journal positions [history_base(), history_end()). A core
    /// nothing retires -- every core its consumer runs under a retaining
    /// policy -- keeps the whole journal and history_base() stays 0.
    /// The window is a read view (JournalView): its newest events are resident
    /// and its older ones, past a fixed resident bound, live in external
    /// pages that the view reads back through a fixed page cache. A reference
    /// it hands out stays valid until the next read or the next command.
    /// A caller that needs two rows copies the first before reading the second.
    JournalView history() const noexcept;
    /// How many events have been retired from the front of the journal.
    std::size_t history_base() const noexcept { return history_base_; }
    /// The absolute journal length: every event this run has committed,
    /// retained or not. EventRange::first_index counts in this space.
    std::size_t history_end() const noexcept;
    /// The event at an absolute journal position; std::out_of_range when it
    /// is not retained.
    const CommandEvent& history_at(std::size_t absolute) const;
    /// Read one retained record's variable fields without materializing it.
    /// Parts expire at callback return. False cancels the walk.
    detail::ScratchStatus visit_journal_payload(std::size_t absolute, std::size_t payload_bytes,
                                                void*, JournalPayloadVisitor) const;
    detail::ScratchStatus visit_journal_payload(std::size_t absolute, void* context,
                                                JournalPayloadVisitor visitor) const {
        return visit_journal_payload(absolute, instance_ ? instance_->policy.event_payload_bytes : 0,
                                     context, visitor);
    }
    /// Retire the journal prefix whose ordinals are <= through_ordinal. It
    /// stops ahead of the first event a live request still reads -- the head
    /// of a deferred group-adjustment chain (collect_pending_chain) -- and
    /// drops group-effect keys whose causes are <= retired_through(). The
    /// consumer must fold those keys first; queued applied notifications pin
    /// their causes. Live rows, logical counters and cohort rosters do not
    /// move. Answers the number of journal events retired.
    std::size_t retire_history(uint64_t through_ordinal);
    /// The ordinal of the newest retired event, 0 while none is.
    uint64_t retired_through() const noexcept { return retired_through_; }
    /// Logical roster sequence in allocation order, including empty rosters
    /// whose members have been removed. Empty rows are synthesized from
    /// the dense handle sequence. Each row owns its list of members.
    CohortView cohorts() const noexcept;
    /// Borrow one ordered member range until the next cohort edit.
    CohortOrigins cohort_origins(CohortHandle handle) const;
    /// The retained cohort-receipt window, in command order. Its absolute
    /// positions are [cohort_receipt_base(), cohort_receipt_count()). A
    /// standalone core retains all rows until its reader retires them; the
    /// Window consumer retires each row after folding it into its digest.
    /// The caller owns the list. Use the view to read scratch one row
    /// at a time and handle read failures.
    std::vector<CohortReceipt> cohort_receipts() const noexcept;
    class CohortReceiptView {
    public:
        struct const_iterator {
            using iterator_category = std::input_iterator_tag;
            using value_type = CohortReceipt;
            using difference_type = std::ptrdiff_t;
            using pointer = void;
            using reference = CohortReceipt;
            const WorkingRequestCore* core = nullptr;
            std::size_t index = 0;
            CohortReceipt operator*() const { return core->cohort_receipt_at(index); }
            const_iterator& operator++() { ++index; return *this; }
            const_iterator operator++(int) { auto old = *this; ++*this; return old; }
            bool operator==(const const_iterator& rhs) const {
                return core == rhs.core && index == rhs.index;
            }
            bool operator!=(const const_iterator& rhs) const { return !(*this == rhs); }
        };
        std::size_t size() const noexcept {
            return core_->cohort_receipt_count() - core_->cohort_receipt_base();
        }
        bool empty() const noexcept { return size() == 0; }
        std::size_t capacity() const noexcept { return core_->cohort_receipts_.capacity(); }
        CohortReceipt operator[](std::size_t i) const { return core_->cohort_receipt_at(i); }
        CohortReceipt front() const { return (*this)[0]; }
        CohortReceipt back() const { return (*this)[size() - 1]; }
        const_iterator begin() const noexcept { return {core_, 0}; }
        const_iterator end() const noexcept { return {core_, size()}; }
    private:
        friend class WorkingRequestCore;
        explicit CohortReceiptView(const WorkingRequestCore* core) : core_(core) {}
        const WorkingRequestCore* core_;
    };
    CohortReceiptView cohort_receipt_view() const noexcept { return CohortReceiptView(this); }
    std::size_t cohort_receipt_base() const noexcept { return cohort_receipts_base_; }
    /// Every cohort receipt this run committed, retained or not.
    std::size_t cohort_receipt_count() const noexcept;
    /// Drop the prefix strictly below the absolute position through, clamped
    /// to the window. The reader must have folded these rows first. Does not
    /// change rosters, command counters, prepared-command validity or totals.
    std::size_t retire_cohort_receipts(std::size_t through) noexcept;
    /// The core's two durable counters: the ordinal of the last committed
    /// event and the last incarnation a command consumed. A later command must
    /// exceed both.
    uint64_t last_ordinal() const noexcept { return last_ordinal_; }
    uint64_t last_incarnation() const noexcept { return last_incarnation_; }
    /// Group-effect keys in cause/commit order, retaining [base, count).
    /// Count is the total ever committed; base advances with retire_history.
    /// A cause's recipients stay in drain/queue order, even after keep_handle
    /// re-pricing. Older-than-newest causes are InvalidCause unless replayed.
    /// A retired index asserts in Debug and throws out_of_range otherwise.
    /// Only the newest few keys are resident: the rest of the retained window
    /// is read back from an external fixed-record log, so a pinned journal
    /// (a live deferred chain) no longer grows the heap with its receipts.
    std::size_t group_effect_receipt_base() const noexcept;
    std::size_t group_effect_receipt_count() const noexcept;
    GroupEffectReceipt group_effect_receipt(std::size_t index) const;
    /// The prior adjustment ids a TermsResolvedEvent spent, in chain order
    /// (none for a QuantityBoundEvent). `visit` is called once per
    /// id until it answers false. A chain of up to kInlineAdjustmentIds links
    /// is in the event's own prior_adjustment_ids exactly as before; a longer
    /// one is not copied into the event (a vector of every id would be O(chain
    /// length) in the event and in its prepared token) but kept in an external
    /// list this call reads back in fixed pages. Answers false when
    /// `resolution` names no such event in the retained window.
    bool visit_prior_adjustments(const EventId& resolution,
                                 const std::function<bool(const EventId&)>& visit) const;
    /// How many prior adjustment ids that event spent (0 when none or unknown).
    std::size_t prior_adjustment_count(const EventId& resolution) const;
    /// The longest chain whose ids an event still carries inline.
    static constexpr std::size_t kInlineAdjustmentIds = 256;
    /// Disjoint ascending [first, last] ranges of issued handles. The view
    /// borrows the core; each read returns a copy, including on scratch.
    class IssuedView {
    public:
        using value_type = std::pair<uint64_t, uint64_t>;
        std::size_t size() const noexcept { return core_->issued_count_; }
        bool empty() const noexcept { return size() == 0; }
        /// Resident range slots, including the open range, not a limit on size().
        std::size_t capacity() const noexcept;
        value_type operator[](std::size_t index) const;
        value_type front() const { return (*this)[0]; }
        value_type back() const noexcept { return core_->issued_open_; }
    private:
        friend class WorkingRequestCore;
        explicit IssuedView(const WorkingRequestCore* core) noexcept : core_(core) {}
        const WorkingRequestCore* core_;
    };
    IssuedView issued_incarnations() const noexcept { return IssuedView(this); }
    const LiveRequest* find_live(const RequestHandle& handle) const;
    /// find_live for a reader that keeps the row across further reads of the
    /// book. A spilled row's copy lives as long as the answer does, whatever
    /// the book reads next; a resident row's answer owns nothing and, like
    /// find_live's, stays valid until the next command. Null when no live
    /// request has the handle.
    std::shared_ptr<const LiveRequest> hold_live(const RequestHandle& handle) const;
    /// A read of the book's spilled rows that failed where its reader cannot
    /// throw (a noexcept fold of the book): the reader hands the failure here
    /// and answers true, and from then on every read of the spilled rows and
    /// every command that moves one throws it again -- an I/O failure as the
    /// typed scratch failure (scratch_io_failed) -- until reset. False, with
    /// nothing kept, when the book has never spilled: it then has no such read.
    bool carry_book_read_failure(std::exception_ptr failure) const noexcept;
    /// Throws a carried read failure from a spilled row or a resident row's opening list.
    void rethrow_book_read_failure() const;
    /// How many spilled rows the book has read back to answer a lookup -- by
    /// handle (find_live, hold_live), by rank (live_at, live_back) -- and how
    /// many table steps those lookups walked, since this core was built or
    /// reset. A walk of live() in queue order is not counted, nor is a read of
    /// a row at the table entry such a walk found it at (the matcher reusing a
    /// row it scanned): neither searches the book. Diagnostics only: nothing
    /// folds them and no decision reads them.
    struct BookLookupReads {
        std::uint64_t rows = 0;
        std::uint64_t steps = 0;
    };
    BookLookupReads book_lookup_reads() const noexcept;
    const CommandEvent* event_at(const EventId& id) const;
    detail::BookLinks& book_links() const; // what each order hangs on, beside the rows
    /// Command-boundary roster maintenance.  A rejected add/remove records a
    /// durable generic receipt but never emits a market event.
    CohortHandle cohort_open();
    void cohort_add(CohortHandle cohort, RequestHandle origin);
    void cohort_remove(CohortHandle cohort, RequestHandle origin);
    bool cohort_contains(CohortHandle cohort, const RequestHandle& opening) const;
    void stage_close_order(CloseOrder order) const noexcept { instance_->staged_close_order = order; }
    void set_close_order(std::optional<CloseOrder> order) const noexcept { instance_->close_order = order; }
    bool closes_by_lot(const LiveRequest& live) const noexcept {
        // The host sizes the entire eligible scope once, not each lot in it.
        if (instance_->close_order != CloseOrder::OwnFirst || !live.priced_book_close()
            || std::holds_alternative<HostSized>(live.request().intent)) return false;
        // A reduce group debits one balance per request, once per fill.
        const auto* member = live.request().group_member();
        return !member || member->effect != GroupEffect::Reduce;
    }

    /// R1 producer convenience: prepare then install one command. Bound opening
    /// enrollment requires CommandContext observations via prepare_submit.
    SubmitResult submit(const Request& request,
                        int64_t decision_time_ms,
                        uint64_t& next_order_incarnation,
                        uint64_t& next_timeline_ordinal,
                        std::optional<double> quantity_grid = std::nullopt);

    ReplaceResult replace(const RequestHandle& target,
                          const Request& request,
                          int64_t decision_time_ms,
                          uint64_t& next_order_incarnation,
                          uint64_t& next_timeline_ordinal,
                          std::optional<double> quantity_grid = std::nullopt,
                          ReplaceOptions options = {});

    CancelResult cancel(const RequestHandle& target, uint64_t& next_timeline_ordinal);

    /// Consumer-only typed prepare/install. Prepare may reserve storage and
    /// invalidate live/history references; it does not change logical state.
    /// Tokens are move-only, bound to this instance/run/epoch, and do not
    /// survive another prepare/install, reset, or move.
    PreparedSubmit prepare_submit(const Request& request,
                                  const CommandContext& context,
                                  uint64_t& next_order_incarnation,
                                  uint64_t& next_timeline_ordinal,
                                  RequestOrigin origin = RequestOrigin::Host);
    PreparedReplace prepare_replace(const RequestHandle& target,
                                    const Request& request,
                                    const CommandContext& context,
                                    uint64_t& next_order_incarnation,
                                    uint64_t& next_timeline_ordinal,
                                    ReplaceOptions options = {});
    /// `reason` lets the kernel withdraw its own request under the durable
    /// Superseded receipt. Host cancels keep the default User reason.
    PreparedCancel prepare_cancel(const RequestHandle& target, uint64_t& next_timeline_ordinal,
                                  CancelReason reason = CancelReason::User,
                                  int64_t decision_time_ms = 0,
                                  int decision_bar_index = -1);

    InstalledCommand<SubmitResult> install_submit(PreparedSubmit&& prepared) noexcept;
    InstalledCommand<ReplaceResult> install_replace(PreparedReplace&& prepared) noexcept;
    InstalledCommand<CancelResult> install_cancel(PreparedCancel&& prepared) noexcept;

    Preparation<PreparedMutation> prepare_evaluation(const RequestHandle& target,
                                                     const EvaluationContext& context,
                                                     const TargetObservation& observation,
                                                     uint64_t& next_timeline_ordinal);
    /// The same preparation under an explicit open activation grant: the caller
    /// vouches, for this handle alone, that the request is to be read as born
    /// before this point. The grant satisfies only the strict ordinal half of
    /// the birth gate, and only at an Open cursor whose effective time is not
    /// before the request's decision-time lower bound. It relaxes no time floor
    /// and no trigger, driver, quantity, margin or price check, it leaves the
    /// other birth exceptions as they stand, and it gives
    /// EvaluationContext::pre_open_birth_eligible no new meaning (that bool stays
    /// market/immediate only). Nothing retains it -- no request, plan or prepared
    /// token -- so every call that tests the gate takes it afresh; the check and
    /// the apply of an execution each do. The form above is this one with the
    /// grant false.
    Preparation<PreparedMutation> prepare_evaluation(const RequestHandle& target,
                                                     const EvaluationContext& context,
                                                     const TargetObservation& observation,
                                                     uint64_t& next_timeline_ordinal,
                                                     bool open_activation_grant);
    /// `grid` carries the run's activation grid (ActivationGrid); the default
    /// is the raw rule, so every existing caller keeps its meaning.
    Preparation<PreparedMutation> prepare_trigger(const RequestHandle& target,
                                                  const TriggerTransition& transition,
                                                  DriverEligibilityClass driver_class,
                                                  uint64_t& next_timeline_ordinal,
                                                  std::optional<Side> cohort_side = std::nullopt,
                                                  const ActivationGrid& grid = {});
    /// prepare_trigger under the open activation grant of prepare_evaluation: the
    /// cursor test every trigger transition makes (Stop, StopLimit and Trail
    /// activation among them) takes the grant too. Every parameter is explicit,
    /// so no earlier call can resolve to this form.
    Preparation<PreparedMutation> prepare_trigger(const RequestHandle& target,
                                                  const TriggerTransition& transition,
                                                  DriverEligibilityClass driver_class,
                                                  uint64_t& next_timeline_ordinal,
                                                  std::optional<Side> cohort_side,
                                                  const ActivationGrid& grid,
                                                  bool open_activation_grant);
    InstallResult install_mutation(PreparedMutation&& prepared) noexcept;

    Preparation<PreparedExecution> prepare_execution(const RequestHandle& target,
                                                     const ExecutionProposal& proposal,
                                                     uint64_t& next_timeline_ordinal);
    /// prepare_execution under the open activation grant of prepare_evaluation.
    /// The token holds no grant: install_execution does not read the birth gate.
    Preparation<PreparedExecution> prepare_execution(const RequestHandle& target,
                                                     const ExecutionProposal& proposal,
                                                     uint64_t& next_timeline_ordinal,
                                                     bool open_activation_grant);
    InstallResult install_execution(PreparedExecution&& prepared,
                                    const CommittedExecutionFacts& facts) noexcept;
    Preparation<PreparedMutation> prepare_no_effect(const RequestHandle& target,
                                                    const EvaluationContext& context,
                                                    uint64_t& next_timeline_ordinal);
    Preparation<PreparedMutation> prepare_match_rejected(const RequestHandle& target,
                                                         const EvaluationContext& context,
                                                         MatchRejectReason reason,
                                                         uint64_t& next_timeline_ordinal);
    Preparation<PreparedMutation> prepare_match_rejected(
            const RequestHandle& target,
            const EvaluationContext& context,
            MatchRejectReason reason,
            std::optional<ExecutionTerms> attempted_terms,
            uint64_t& next_timeline_ordinal);
    Preparation<PreparedMutation> prepare_terms(const RequestHandle& target,
                                                 const EvaluationContext& context,
                                                 const TermsResolvedInput& input,
                                                 uint64_t& next_timeline_ordinal);

    /// Append one MarginCallEvent to the immutable history. The target is the
    /// kernel-originated request that filled, which is already terminal by the
    /// time its margin facts are recorded, so no live row moves.
    Preparation<PreparedMutation> prepare_margin_call(const MarginCallReceipt& event,
                                                      uint64_t& next_timeline_ordinal);

    /// Append one NativeRiskEvent to the immutable history. It names an
    /// account-level breach rather than a request, so it moves no live row and
    /// carries no definition; the kernel's own response (an opening block, and
    /// with FlattenAndBlock a KernelRisk Flatten) is separate from the record.
    Preparation<PreparedMutation> prepare_risk_event(const NativeRiskEvent& event,
                                                     uint64_t& next_timeline_ordinal);

    /// The allowance that prepare_evaluation would install for this point.
    static Allowance evaluated_allowance(const LiveRequest& live, uint64_t point) noexcept;
    bool refresh_allowance(const RequestHandle& target,
                           const EvaluationContext& context,
                           const TargetObservation& observation);
    /// refresh_allowance under the open activation grant of prepare_evaluation.
    bool refresh_allowance(const RequestHandle& target,
                           const EvaluationContext& context,
                           const TargetObservation& observation,
                           bool open_activation_grant);
    /// The same refresh, handed the run's timeline: an unbound close that
    /// carried a binding the book still has (ReplaceOptions::keep_binding) is
    /// bound here too, to the BookClose its CloseBoundEvent would install, and
    /// takes that event's ordinal without recording it. The form above leaves
    /// every unbound close to the evaluation.
    bool refresh_allowance(const RequestHandle& target,
                           const EvaluationContext& context,
                           const TargetObservation& observation,
                           uint64_t& next_timeline_ordinal);
    /// The timeline-handed refresh under the open activation grant.
    bool refresh_allowance(const RequestHandle& target,
                           const EvaluationContext& context,
                           const TargetObservation& observation,
                           uint64_t& next_timeline_ordinal,
                           bool open_activation_grant);
    bool refresh_cohort_allowance(const RequestHandle& target,
                                  const EvaluationContext& context,
                                  const TargetObservation& observation);
    /// Pure arithmetic over the cached pending total. Outputs are assigned only
    /// after every validation and subtraction succeeds. A total binary64 cannot
    /// take off the resolved units is absorbed: the deduction is 0 and the
    /// units stand (the absorbed-deduction rule).
    static bool effective_host_units(const PendingAdjustments& pending,
                                     double resolved_units,
                                     double* deduction,
                                     double* after,
                                     bool* exhausted) noexcept;
    static bool effective_host_units_at_step(const PendingAdjustments& pending,
                                             double resolved_units, double* deduction,
                                             double* after, bool* exhausted, double step) noexcept;

    void reserve(std::size_t expected_events);
    /// The standing siblings an applied member's fill reaches (never a child
    /// waiting for its parent) -- its group, another
    /// cohort, born before the fill; none for a fill with no effect, such as a
    /// Cancel member's nonterminal one -- in queue order (live()): a request
    /// re-priced with its handle kept stands behind every sibling accepted or
    /// re-priced before it, where a plain replace's successor stands (the
    /// stable group-recipient ordering).
    std::vector<RequestHandle> group_recipients(const EventId& applied) const;
    std::vector<RequestHandle> waiting_children(const RequestHandle& parent) const;
    bool has_waiting_children(const RequestHandle& parent) const;
    std::vector<RequestHandle> bound_close_handles() const;
    /// The same three lists written over `out`, whose capacity a caller that
    /// keeps it reuses (the direct request-core forms): the same handles in the same order.
    void group_recipients(const EventId& applied, std::vector<RequestHandle>& out) const;
    void waiting_children(const RequestHandle& parent, std::vector<RequestHandle>& out) const;
    void bound_close_handles(std::vector<RequestHandle>& out) const;
    /// Synchronous queue-order reads. Callbacks may read the core or write a separate scratch
    /// store; they must not mutate this core. `resting`: only priced closes without a position.
    void visit_group_recipients(const EventId&, void*, HandleVisitor, bool resting = false) const;
    void visit_waiting_children(const RequestHandle&, void*, HandleVisitor) const;
    void visit_bound_close_handles(void*, HandleVisitor) const;

    Preparation<PreparedMutation> prepare_group_effect(const EventId& applied,
                                                       const RequestHandle& recipient,
                                                       uint64_t& next_timeline_ordinal);
    /// `arm` carries the materialization facts of an anchored leg (the price
    /// tick a rounded anchor snaps to, the host's level restatement); a
    /// default-constructed value is exactly the pre-lane behaviour, so every
    /// existing caller keeps its meaning.
    Preparation<PreparedMutation> prepare_owner_applied(
            const EventId& applied,
            const RequestHandle& child,
            const std::optional<OpeningObservation>& observation,
            uint64_t& next_timeline_ordinal,
            const ArmContext& arm = {});
    Preparation<PreparedMutation> prepare_bound_expiry(const EventId& physical_cause,
                                                       const RequestHandle& child,
                                                       const TargetObservation& observation,
                                                       uint64_t& next_timeline_ordinal);
    Preparation<PreparedMutation> prepare_parent_terminal(const EventId& terminal_or_replaced,
                                                          const RequestHandle& child,
                                                          uint64_t& next_timeline_ordinal,
                                                          int64_t fallback_decision_time_ms = 0,
                                                          int fallback_decision_bar_index = -1);

    /// The direct forms (the direct request-core forms). Each apply_* makes the checks of the
    /// prepare_* it is named after, in the same order, and answers what that
    /// prepare_* followed at once by its install answers: the same NoChange or
    /// PreparationError, the same exception at the same point with nothing
    /// changed, and otherwise the same events at the same absolute journal
    /// positions, the same live rows, receipts, chain index and counters, and a
    /// token prepared before it just as stale. What it does not do is stage:
    /// no token, plan or row copy stands between the checks and the write --
    /// the live row is updated where it stands and each event is appended
    /// once. A caller that installs what it prepares straight away uses these;
    /// the prepare/install pairs stay for a caller that holds a token across
    /// other work, or that may decide not to install (an anchored arm whose
    /// restatement hook failed). An execution's direct form comes in the two
    /// halves its caller needs around the settlement it proposes:
    /// check_execution makes prepare_execution's checks and its seal (the same
    /// NoChange, PreparationError or exception, the same reservation and
    /// epoch) and holds nothing; apply_execution, after the settlement, makes
    /// them again and then does what install_execution does with the token
    /// prepare_execution would have made. A caller changes nothing in the core
    /// between the two; if the checks no longer pass, apply_execution answers
    /// StalePreparation and writes nothing.
    CommandInstalled<SubmitResult> apply_submit(const Request& request,
                                                const CommandContext& context,
                                                uint64_t& next_order_incarnation,
                                                uint64_t& next_timeline_ordinal,
                                                RequestOrigin origin = RequestOrigin::Host);
    CommandInstalled<ReplaceResult> apply_replace(const RequestHandle& target,
                                                  const Request& request,
                                                  const CommandContext& context,
                                                  uint64_t& next_order_incarnation,
                                                  uint64_t& next_timeline_ordinal,
                                                  ReplaceOptions options = {});
    CommandInstalled<CancelResult> apply_cancel(const RequestHandle& target,
                                                uint64_t& next_timeline_ordinal,
                                                CancelReason reason = CancelReason::User,
                                                int64_t decision_time_ms = 0,
                                                int decision_bar_index = -1);
    Preparation<Installed> apply_evaluation(const RequestHandle& target,
                                            const EvaluationContext& context,
                                            const TargetObservation& observation,
                                            uint64_t& next_timeline_ordinal);
    /// apply_evaluation under the open activation grant of prepare_evaluation.
    Preparation<Installed> apply_evaluation(const RequestHandle& target,
                                            const EvaluationContext& context,
                                            const TargetObservation& observation,
                                            uint64_t& next_timeline_ordinal,
                                            bool open_activation_grant);
    Preparation<Installed> apply_trigger(const RequestHandle& target,
                                         const TriggerTransition& transition,
                                         DriverEligibilityClass driver_class,
                                         uint64_t& next_timeline_ordinal,
                                         std::optional<Side> cohort_side = std::nullopt,
                                         const ActivationGrid& grid = {});
    /// apply_trigger under the open activation grant of prepare_evaluation; every
    /// parameter is explicit, like prepare_trigger's grant form.
    Preparation<Installed> apply_trigger(const RequestHandle& target,
                                         const TriggerTransition& transition,
                                         DriverEligibilityClass driver_class,
                                         uint64_t& next_timeline_ordinal,
                                         std::optional<Side> cohort_side,
                                         const ActivationGrid& grid,
                                         bool open_activation_grant);
    Preparation<Installed> apply_no_effect(const RequestHandle& target,
                                           const EvaluationContext& context,
                                           uint64_t& next_timeline_ordinal);
    Preparation<Installed> apply_match_rejected(const RequestHandle& target,
                                                const EvaluationContext& context,
                                                MatchRejectReason reason,
                                                std::optional<ExecutionTerms> attempted_terms,
                                                uint64_t& next_timeline_ordinal);
    Preparation<Installed> apply_terms(const RequestHandle& target,
                                       const EvaluationContext& context,
                                       const TermsResolvedInput& input,
                                       uint64_t& next_timeline_ordinal);
    Preparation<Installed> apply_margin_call(const MarginCallReceipt& event,
                                             uint64_t& next_timeline_ordinal);
    Preparation<Installed> apply_risk_event(const NativeRiskEvent& event,
                                            uint64_t& next_timeline_ordinal);
    Preparation<Installed> apply_group_effect(const EventId& applied,
                                              const RequestHandle& recipient,
                                              uint64_t& next_timeline_ordinal);
    Preparation<Installed> apply_owner_applied(const EventId& applied,
                                               const RequestHandle& child,
                                               const std::optional<OpeningObservation>& observation,
                                               uint64_t& next_timeline_ordinal,
                                               const ArmContext& arm = {});
    Preparation<Installed> apply_bound_expiry(const EventId& physical_cause,
                                              const RequestHandle& child,
                                              const TargetObservation& observation,
                                              uint64_t& next_timeline_ordinal);
    Preparation<Installed> apply_parent_terminal(const EventId& terminal_or_replaced,
                                                 const RequestHandle& child,
                                                 uint64_t& next_timeline_ordinal,
                                                 int64_t fallback_decision_time_ms = 0,
                                                 int fallback_decision_bar_index = -1);
    Preparation<std::monostate> check_execution(const RequestHandle& target,
                                                const ExecutionProposal& proposal,
                                                uint64_t& next_timeline_ordinal);
    /// check_execution and apply_execution under the open activation grant of
    /// prepare_evaluation. The two make the same birth test, so a caller hands
    /// both the grant its scope holds; an apply given a different one answers
    /// StalePreparation like any check that no longer passes.
    Preparation<std::monostate> check_execution(const RequestHandle& target,
                                                const ExecutionProposal& proposal,
                                                uint64_t& next_timeline_ordinal,
                                                bool open_activation_grant);
    InstallResult apply_execution(const RequestHandle& target,
                                  const ExecutionProposal& proposal,
                                  const CommittedExecutionFacts& facts,
                                  uint64_t& next_timeline_ordinal);
    InstallResult apply_execution(const RequestHandle& target,
                                  const ExecutionProposal& proposal,
                                  const CommittedExecutionFacts& facts,
                                  uint64_t& next_timeline_ordinal,
                                  bool open_activation_grant);

    EligibilityFacts eligibility_facts(const LiveRequest& live,
                                       const EvaluationContext& context) const noexcept;
    /// eligibility_facts and evaluation_eligible under the open activation grant
    /// of prepare_evaluation: the grant can only set birth_ok.
    EligibilityFacts eligibility_facts(const LiveRequest& live,
                                       const EvaluationContext& context,
                                       bool open_activation_grant) const noexcept;
    bool evaluation_eligible(const LiveRequest& live,
                             const EvaluationContext& context) const noexcept;
    bool evaluation_eligible(const LiveRequest& live,
                             const EvaluationContext& context,
                             bool open_activation_grant) const noexcept;
    bool trigger_permits_driver(const Trigger& trigger,
                                const TriggerState& state,
                                DriverEligibilityClass driver_class,
                                bool existing_matching_bit) const noexcept;
    bool working_is_buy(const LiveRequest& live,
                        std::optional<Side> cohort_side = std::nullopt) const noexcept;
    /// Copy populated rosters in handle order. Walks use cohort_lookup.
    std::map<std::uint64_t, CohortRoster> nonempty_cohorts() const noexcept;
    /// Walk every handle, including empty ones, without copying its members.
    /// Lookup by key accepts only populated handles.
    class CohortLookup {
    public:
        struct Row {
            CohortHandle handle;
            CohortOrigins origins;
        };
        struct const_iterator {
            using iterator_category = std::input_iterator_tag;
            using value_type = Row;
            using difference_type = std::ptrdiff_t;
            using pointer = void;
            using reference = Row;
            const WorkingRequestCore* core;
            std::uint64_t key;
            Row operator*() const {
                const CohortHandle handle{key};
                return {handle, core->cohort_origins(handle)};
            }
            const_iterator& operator++() noexcept { ++key; return *this; }
            const_iterator operator++(int) noexcept { auto old = *this; ++*this; return old; }
            bool operator==(const const_iterator& rhs) const noexcept {
                return core == rhs.core && key == rhs.key;
            }
            bool operator!=(const const_iterator& rhs) const noexcept { return !(*this == rhs); }
        };
        std::size_t size() const noexcept { return core_->next_cohort_handle_ - 1; }
        const_iterator begin() const noexcept { return {core_, 1}; }
        const_iterator end() const noexcept { return {core_, core_->next_cohort_handle_}; }
        Row at(std::uint64_t handle) const;
    private:
        friend class WorkingRequestCore;
        explicit CohortLookup(const WorkingRequestCore* core) : core_(core) {}
        const WorkingRequestCore* core_;
    };
    CohortLookup cohort_lookup() const noexcept { return CohortLookup(this); }

private:
    enum class TargetKind { Live, NotWorking, InvalidHandle };
    void release_run_history() noexcept;
    void check_history_available() const;
    const CommandEvent& history_row(std::size_t absolute, std::optional<CommandEvent>* transfer) const;
    // Native-private bridge. The existing opaque journal owns the resource;
    // this borrow ends at reset/move/destruction, like its other core reads.
    const detail::NativeHistoryOwner* managed_history_owner() const noexcept;
    friend void bind_journal_codec(WorkingRequestCore&, detail::CommandScratchStore&);
    friend detail::ScratchStatus append_journal_record(WorkingRequestCore&,
        const detail::ScratchByteSource&) noexcept;
    friend const detail::ScratchReadback& journal_readback(const WorkingRequestCore&);
    friend class PreparedSubmit;
    friend class PreparedReplace;
    friend class PreparedCancel;
    friend class PreparedMutation;
    friend class PreparedExecution;
    // The matcher reuses a row it scanned outside the heap through the place
    // its walk found the row at (book_generation, hold_scanned below).
    friend class ::pineforge::engine_script_run_v23::NativeExecutionConsumer;
    friend struct ::pineforge::CacheDefaults;
    // `chosen`: the order machine picked this recipient. Standalone journal
    // callers have no machine and ask the group here. The balance after a
    // reduction is the journal's own either way. `closed`: the side held
    // before the fill, which a fill that only closed units traded against.
    struct Chosen {
        Chosen(bool machine, std::optional<Side> held = std::nullopt) noexcept
            : by_machine(machine), closed(held) {}
        bool by_machine;
        std::optional<Side> closed;
    };
    Preparation<PreparedMutation> prepare_group_receipt(
        const EventId&, const RequestHandle&, uint64_t&, Chosen chosen);
    Preparation<Installed> apply_group_receipt(
        const EventId&, const RequestHandle&, uint64_t&, Chosen chosen);
    // An opening gives a waiting close its owner even when the current
    // driver cannot match the close's price.
    Preparation<PreparedMutation> prepare_book_binding(
        const RequestHandle&, const EvaluationContext&, const PositionNonflat&, uint64_t&);
    friend void stage_limit_penetration_policy(const WorkingRequestCore&,
                                              LimitPenetrationPolicy);

    // A path transition uses the same delivery context as evaluation.
    // An explicit opening grant is independent of that context.
    Preparation<PreparedMutation> prepare_matched_trigger(
        const RequestHandle&, const TriggerTransition&, const EvaluationContext&,
        uint64_t&, const ActivationGrid&, bool open_activation_grant,
        std::optional<double> working_level = {});
    Preparation<Installed> apply_matched_trigger(
        const RequestHandle&, const TriggerTransition&, const EvaluationContext&,
        uint64_t&, const ActivationGrid&, bool open_activation_grant,
        std::optional<double> working_level = {});

    static void require_identity(const RunIdentity& identity);
    static void require_grid(std::optional<double> quantity_grid);
    static void require_distinct_counters(uint64_t& next_order_incarnation,
                                          uint64_t& next_timeline_ordinal);
    static bool valid_size_basis(const SizeBasis& basis) noexcept;
    // The consumer borrows the run tolerance for this command only.
    // Standalone journal commands use exact admission.
    PreparedSubmit prepare_submit_at(const Request&, const CommandContext&, uint64_t&, uint64_t&,
                                     double tolerance, RequestOrigin);
    PreparedReplace prepare_replace_at(const RequestHandle&, const Request&, const CommandContext&,
                                       uint64_t&, uint64_t&, double tolerance, ReplaceOptions);
    CommandInstalled<SubmitResult> apply_submit_at(const Request&, const CommandContext&,
                                                    uint64_t&, uint64_t&, double tolerance, RequestOrigin);
    CommandInstalled<ReplaceResult> apply_replace_at(const RequestHandle&, const Request&, const CommandContext&,
                                                     uint64_t&, uint64_t&, double tolerance, ReplaceOptions);
    std::optional<RequestRejectReason> validate_request(
            Request& request,
            const CommandContext& context,
            const RequestDefinition* replace_target, double tolerance) const;
    /// Resolves tick-spelled trail offsets and trigger anchors in place
    /// against context.price_tick. Runs after validate_request, on the staged
    /// copy that becomes the stored definition.
    static std::optional<RequestRejectReason> resolve_tick_spellings(
            Request& request, const CommandContext& context);
    LiveRequest make_live(const std::shared_ptr<RequestDefinition>& definition,
                          const CommandContext& context,
                          EventId accepted) const;
    ExecutionScope cohort_fill_scope(SelectedExposure&& covered) const;
    enum class ReceiptLookup : std::uint8_t { Absent = 0, Present = 1, Conflict = 2 };
    /// What a chain walk keeps of the chain's ids besides its total: the ids
    /// of a chain of up to kInlineAdjustmentIds links, in chain order, or --
    /// for a longer one -- where the walk wrote them (an external list of
    /// 8-byte ordinals), so no vector of every id is ever built.
    struct ChainIds {
        std::vector<EventId> inline_ids;
        uint64_t count = 0;
        bool external = false;
        uint64_t offset = 0;
    };
    /// Walks the live deferred chain `pending` back from its tail, checking
    /// every link, then replays it forward in commit order to reproduce the
    /// total's exact accumulation. False on any link that does not check.
    bool collect_pending_chain(const PendingAdjustments& pending,
                               const RequestHandle& recipient,
                               ChainIds* ids,
                               double* total);
    ReceiptLookup receipt_lookup(const EventId& cause, const RequestHandle& recipient,
                                 GroupEffect effect, const ExecutionAppliedEvent* fill,
                                 std::optional<Side> closed) const;
    bool authenticate_receipt_outcome(const CommandEvent& event, const EventId& cause,
                                      const RequestHandle& recipient, GroupEffect effect,
                                      const ExecutionAppliedEvent* fill,
                                      std::optional<Side> closed) const;
    /// The first retained group-effect key whose cause is above `retired`
    /// (the end of the keys when none): the base retire_history moves to. Reads
    /// the external log, so it may throw; apply_receipt_base cannot.
    std::size_t receipts_first_above(uint64_t retired) const;
    void apply_receipt_base(std::size_t base) noexcept;
    /// The external stores are created on first use, in the directory
    /// set_successor_roots_directory named.
    void ensure_receipt_store();
    CacheCapacity tail_cache_capacity(TailWindowKind kind) const noexcept;
    void prepare_codec_frames();
    void ensure_chain_segments();
    /// Appends one event to the journal (storage reserved by reserve_plan or
    /// seal_direct) and advances the absolute length. A bound codec reports I/O.
    void append_event(CommandEvent&& event);
    void set_journal_cache_bytes(std::size_t bytes) noexcept;
    // An event-only transition has no live-book edits. Its producer can
    // stream an arbitrary number of events before publishing the range.
    class EventBatch {
        WorkingRequestCore& core_;
        std::size_t first_, expected_, count_ = 0;
        std::uint64_t pages_, extent_, ordinal_, chain_floor_;
        bool committed_ = false;
    public:
        EventBatch(WorkingRequestCore&, std::size_t expected);
        EventBatch(const EventBatch&) = delete;
        EventBatch& operator=(const EventBatch&) = delete;
        ~EventBatch() noexcept;
        std::size_t size() const noexcept { return count_; }
        void push(CommandEvent event);
        EventRange publish();
    };
    /// A first deferred link starts a chain whose head retire_history must
    /// keep; a row that held a chain and no longer does makes the cached
    /// floor a lower bound until it is recomputed.
    void note_chain_birth(const CommandEvent& event) noexcept;
    void note_chain_loss(const LiveRequest& row) noexcept;
    /// The working book's row erase: every erase goes through here so the
    /// chain floor hears of a chain that left with its row.
    void erase_live(std::size_t index) noexcept;
    bool trail_level_ok(double best, double offset, bool is_buy, double* stop,
                        internal::PriceGrid grid) const noexcept;
    /// Whether this run's core accepted a request under `handle`, live or
    /// not: what a cohort command answers UnknownOrigin by.
    bool issued(const RequestHandle& handle) const;
    void reserve_issued(uint64_t incarnation);
    /// The first handle of `origin`'s replace chain (RequestDefinition::root),
    /// read from the live row or, for a request that is no longer working,
    /// from the chain index; nullopt for a handle this run never issued.
    std::optional<RequestHandle> canonical_cohort_origin(
        const RequestHandle& origin, uint64_t* next_row = nullptr) const;
    bool cohort_exists(CohortHandle cohort) const noexcept;
    /// Records an accepted request's incarnation and, for a replace
    /// successor, its chain root, in the chain index. Storage is reserved by
    /// reserve_plan, so this cannot throw inside commit.
    void index_committed(const CommandEvent& event) noexcept;
    /// The head of every live deferred group-adjustment chain: the lowest
    /// ordinal retire_history must keep, or nullopt when no chain is live.
    std::optional<uint64_t> pending_chain_floor() const;

    uint64_t usable_ordinal(uint64_t next) const;
    uint64_t usable_incarnation(uint64_t next) const;
    /// The working book's position of the request under `incarnation`, or
    /// live_.size(), while repriced_ names a re-priced request: a search by
    /// queue order (the priority repriced_ names, or the handle's own number).
    std::size_t repriced_position(uint64_t incarnation) const noexcept;
    /// refresh_allowance's body, and its bind for an unbound close that
    /// carried a binding, under the open activation grant (false for every
    /// form that does not name one).
    bool refresh_allowance(const RequestHandle& target, const EvaluationContext& context,
                           const TargetObservation& observation,
                           uint64_t* next_timeline_ordinal, bool open_activation_grant);
    bool refresh_kept_binding(LiveRequest& live, const EvaluationContext& context,
                              const TargetObservation& observation,
                              uint64_t& next_timeline_ordinal);
    TargetKind classify_repriced(uint64_t incarnation, std::size_t* live_index) const noexcept;
    const LiveRequest* find_repriced(uint64_t incarnation) const noexcept;
    /// Records that the request under `incarnation` now stands at
    /// `priority` (a keep_handle re-price), dropping the entries of requests
    /// that have left the book once they outnumber its rows. The caller has
    /// reserved one entry.
    void note_repriced(uint64_t incarnation, uint64_t priority) noexcept;
    /// classify among the resident rows only.
    TargetKind classify_resident(const RequestHandle& handle, std::size_t* live_index) const;
    /// The index of the row a command targets in live_. A target outside the
    /// heap (a spilled row) is brought back into live_ first -- the one place
    /// the book changes without a command committing -- so every command
    /// reads and writes its row where the resident book keeps it.
    TargetKind classify(const RequestHandle& handle, std::size_t* live_index);
    // Matching still needs a live request after its point has reached it.
    // Only the working part of that book accepts cancellation or replacement.
    TargetKind working_target(const RequestHandle& handle, std::size_t* live_index);
    bool due(const RequestHandle& handle) const;
    bool bump_epoch() noexcept;
    void require_epoch_room() const;
    void clear_unbound() noexcept;
    void carry_live_read_failure(std::exception_ptr failure) const noexcept;
    struct InstanceBinding {
        uint64_t generation = 1;
        bool expired = false;
        // Unset for a native host: a roster close selects its members, and
        // a priced close trades its size once. A front end projects its
        // order before the run and when its settings change.
        std::optional<CloseOrder> staged_close_order;
        std::optional<CloseOrder> close_order;
        std::exception_ptr resident_read_failure;
        LimitPenetrationPolicy staged_limit_penetration{};
        LimitPenetrationPolicy limit_penetration{};
        double quantity_step = 0.0;
        internal::PriceGrid prices{};
        // Physical run storage follows the binding through moves and reset.
        std::shared_ptr<detail::NativeExecutionWindows> windows;
        CacheDefaults::NativeWindows configured, policy;
        std::shared_ptr<NativeRunSpec> shared_spec;
        detail::NativeWindowStats peaks;
        std::size_t order_transfer_bytes = 4096; std::shared_ptr<detail::BookLinks> links;
    };
    struct MutationPlan {
        std::weak_ptr<InstanceBinding> instance;
        uint64_t generation = 0;
        uint64_t epoch = 0;
        RunIdentity run;
        std::size_t history_size = 0;
        uint64_t last_ordinal = 0;
        bool consumed = false;
        InlineCommandEvents events;
        std::uint8_t live_change = 0;  // 0 none, 1 push, 2 erase, 3 update
        std::size_t live_index = 0;
        LiveRequest live_row{};
        bool consume_incarnation = false;
        uint64_t incarnation_used = 0;
        // An ordinal the mutation takes with no event: a kept binding's
        // (ReplaceOptions::keep_binding). 0: none.
        uint64_t skipped_ordinal = 0;
        bool add_receipt = false;
        EventId receipt_cause{};
        RequestHandle receipt_recipient{};
        GroupEffect receipt_effect = GroupEffect::Reduce;
        uint64_t receipt_outcome = 0;
        // A resolution event whose chain is longer than kInlineAdjustmentIds
        // keeps its ids in the external list the chain walk wrote: the event's
        // ordinal, where the list starts and how many ids it holds.
        bool chain_segment = false;
        uint64_t chain_event_ordinal = 0;
        uint64_t chain_offset = 0;
        uint64_t chain_count = 0;
    };
    std::optional<InstallError> validate_plan(const MutationPlan& plan) const noexcept;
    // prepare_replace / apply_replace past their checks, for a replace that
    // keeps the handle or carries a binding (ReplaceOptions::keep_handle /
    // keep_binding), and the successor row the two share.
    PreparedReplace prepare_replace_kept(std::size_t live_index, const RequestHandle& staged_target,
                                         Request&& staged, uint64_t ordinal, uint64_t incarnation,
                                         const CommandContext& context, ReplaceOptions options,
                                         MutationPlan&& plan);
    // apply_replace's two instantiations: <false> is a plain replace,
    // <true> (through apply_replace_kept, out of line) one with the options.
    template <bool Kept>
    CommandInstalled<ReplaceResult> apply_replace_as(const RequestHandle& target,
                                                     const Request& request,
                                                     const CommandContext& context,
                                                     uint64_t& next_order_incarnation,
                                                     uint64_t& next_timeline_ordinal,
                                                     double tolerance, ReplaceOptions options);
    CommandInstalled<ReplaceResult> apply_replace_kept(const RequestHandle& target,
                                                       const Request& request,
                                                       const CommandContext& context,
                                                       uint64_t& next_order_incarnation,
                                                       uint64_t& next_timeline_ordinal,
                                                       double tolerance, ReplaceOptions options);
    LiveRequest kept_successor(std::size_t live_index, const RequestHandle& staged_target,
                               Request&& staged, uint64_t ordinal, uint64_t incarnation,
                               const CommandContext& context, ReplaceOptions options) const;
    InstallResult commit(MutationPlan& plan) noexcept;
    MutationPlan begin_plan() const;
    void reserve_plan(const MutationPlan& plan);
    void bind_plan(MutationPlan& plan) const;
    void seal_plan(MutationPlan& plan);
    PreparedMutation finish_mutation(MutationPlan plan);

    // The direct forms' halves of a plan (the direct request-core forms). begin_direct makes
    // begin_plan's checks; seal_direct reserves what seal_plan would reserve
    // for `events` events and the live change and takes the seal's epoch;
    // append_direct appends one event exactly as commit does (the journal
    // append, the chain index for a command that consumes an incarnation,
    // the last ordinal); finish_direct takes commit's epoch and answers the
    // range. Nothing after seal_direct can throw. seal_direct also makes the
    // journal's room -- it may write the oldest resident events to an
    // external page first -- so a pointer into the journal taken before it is
    // read before it, as for prepare_*. `chain_segment` reserves the external
    // list index row of a resolution whose chain was written externally.
    void begin_direct() const;
    void seal_direct(std::size_t events, bool push_live, bool add_receipt,
                     uint64_t issued_incarnation = 0, bool chain_segment = false);
    /// Records the external id list of a resolution event just appended by
    /// append_direct (room made by seal_direct). Cannot throw.
    void note_chain_segment(uint64_t event_ordinal, uint64_t offset, uint64_t count) noexcept;
    template <class Event>
    void append_direct(Event&& event, bool consume_incarnation);
    EventRange finish_direct(std::size_t first) noexcept;
    template <class Event>
    Installed end_direct(std::size_t live_index, Event&& event);
    // What prepare_execution computes for its events and its retained row,
    // as values: check_execution and apply_execution make the same checks
    // through it (execution_values), so what apply_execution writes is what
    // the token would have held.
    struct ExecutionValues {
        std::size_t live_index = 0;
        uint64_t ordinal = 0;
        double filled = 0.0;
        AppliedTerminalReason reason = AppliedTerminalReason::WorkingUnitsSatisfied;
        RemainingProjection remaining_after = RemainingProjectionUnits{};
        Allowance allowance_after = AllowanceUnset{};
        ExecutionScope scope = execution::Book{};
    };
    Preparation<ExecutionValues> execution_values(const RequestHandle& target,
                                                  const ExecutionProposal& proposal,
                                                  uint64_t& next_timeline_ordinal,
                                                  bool open_activation_grant);

    // The journal, group-effect keys and long chains' id lists keep a fixed
    // resident part and spill the rest to run-owned scratch on demand. The
    // shared owners are defined in native_order.cpp.
    struct JournalStore;
    struct ReceiptStore;
    struct ChainSegments;
    // E02: the working book keeps at most a fixed number of rows in live_,
    // sorted by priority; its newest rows beyond that wait in BookSpill (an
    // external ordered table of serialized rows), spilled_count() of them.
    // The queue is the merge of the two in priority order. A row is in
    // exactly one of them; a command that targets a spilled row brings it
    // back into live_ (classify), and a row that would not fit pushes the
    // newest resident rows out first (make_book_room). repriced_ names only
    // resident rows.
    // The stores' state lives in the stores (the journal's length, the keys'
    // base and count, the spilled rows' count) and the directory they spill
    // into is the successor roots' (scratch_directory), so that the core
    // itself keeps the size it had before the stores existed.
    struct BookSpill;
    std::size_t spilled_count() const noexcept;
    const std::string& scratch_directory() const noexcept;
    // A position in the merged queue: the next resident row and the next
    // spilled one (a table offset, 0 when none) with its priority.
    struct BookCursor {
        std::size_t r = 0;
        uint64_t at = 0;
        uint64_t spilled_priority = 0;
    };
    void make_book_room();
    bool promote_book_row(uint64_t incarnation, std::size_t* index);
    const LiveRequest* spilled_row(uint64_t incarnation) const;
    std::shared_ptr<LiveRequest> spilled_held(uint64_t incarnation) const;
    const LiveRequest* find_resident(const RequestHandle& handle) const noexcept;
    // How many times the spilled table has been rebuilt (BookSpill::compact):
    // a table offset taken under one generation names nothing under the next.
    uint64_t book_generation() const noexcept;
    // hold_live for a row a walk of live() stood on outside the heap, at table
    // offset `at` (LiveView::const_iterator::spilled_at) under `generation`:
    // the row is read from that entry, with no search of the table, while the
    // entry still holds the request spilled. Otherwise -- the table rebuilt
    // since, the row back in the heap or ended -- it answers hold_live(handle).
    std::shared_ptr<const LiveRequest> hold_scanned(const RequestHandle& handle, uint64_t at,
                                                    uint64_t generation) const;
    void forget_repriced(uint64_t incarnation) noexcept;
    BookCursor book_begin() const;
    bool book_done(const BookCursor& cursor) const noexcept;
    bool book_next_spilled(const BookCursor& cursor) const noexcept;
    void book_step(BookCursor& cursor) const;
    const LiveRequest& live_back() const;
    /// Visits every live row in queue order until `visit` answers false. A
    /// spilled row is a copy that lives only for its visit.
    template <class Visit>
    void visit_book(Visit&& visit) const;

    RunIdentity identity_;
    std::shared_ptr<InstanceBinding> instance_;
    std::vector<LiveRequest> live_;
    std::shared_ptr<BookSpill> book_spill_;
    uint64_t last_ordinal_ = 0;
    uint64_t last_incarnation_ = 0;
    uint64_t epoch_ = 0;
    // The journal window: how many events were retired from its front and the
    // ordinal of the newest retired event. The events themselves -- resident
    // chunks plus external pages, the ordinal lookup over both, and the
    // absolute length (the position the next event takes) -- are the store's.
    std::shared_ptr<JournalStore> journal_;
    std::size_t history_base_ = 0;
    uint64_t retired_through_ = 0;
    // The head of the oldest live deferred chain (kNoChainFloor: none), a
    // lower bound unless chain_floor_exact_ (see note_chain_birth /
    // note_chain_loss).
    static constexpr uint64_t kNoChainFloor = std::numeric_limits<uint64_t>::max();
    mutable uint64_t chain_floor_ = kNoChainFloor;
    mutable bool chain_floor_exact_ = true;
    std::shared_ptr<ChainSegments> chain_segments_;
    // Successor roots spill in order and fold once at installation.
    struct SuccessorRootIndex;
    void reserve_successor_root();
    void append_successor_root(uint64_t incarnation, uint64_t root) noexcept;
    std::optional<uint64_t> successor_root(uint64_t incarnation, uint64_t* next_row) const;
    // Only the last range can grow. A number spent on priority leaves a gap.
    IssuedView::value_type issued_open_{};
    std::size_t issued_count_ = 0;
    std::shared_ptr<SuccessorRootIndex> successor_roots_;
    // The requests a keep_handle re-price moved in the queue, ascending by
    // incarnation: (incarnation, priority). The book is held by priority, so
    // a handle lookup reads its priority here; a handle absent here is at its
    // own incarnation. Derived from the book (each row's definition carries
    // its priority), so nothing folds it; an entry outlives its request
    // until the next re-price prunes it, and a lookup through it finds no
    // row because no other request takes that priority.
    std::vector<std::pair<uint64_t, uint64_t>> repriced_;
    // Readback-only base; total/digest stay in the consumer. Keys are in
    // cause/drain order, retained at [group_effect_receipt_base(),
    // group_effect_receipt_count()) and held by the receipt store (a resident
    // tail over an external log), which also keeps the base and the count.
    std::shared_ptr<ReceiptStore> receipt_store_;
    std::uint64_t next_cohort_handle_ = 1;
    friend class CohortOrigins;
    CohortRoster cohort_roster(CohortHandle handle) const;
    void edit_cohort(CohortHandle handle, RequestHandle root, CohortReceiptOperation operation);
    // The directory and its vectors share one allowance. Once they spill,
    // the journal's ordered table holds both the counts and the members.
    std::map<std::uint64_t, std::vector<RequestHandle>> cohorts_;
    void configure_cohort_storage(const std::string& directory, ScratchIoPolicy io);
    void commit_cohort_receipt(const CohortReceipt& receipt,
                               const std::optional<RequestHandle>& canonical);
    CohortReceipt cohort_receipt_at(std::size_t index) const;
    // Only the newest receipts live here. The journal owns the older pages.
    std::vector<CohortReceipt> cohort_receipts_;
    // Storage cursor only: the consumer hashes the lifetime count and every
    // receipt, independently of how many of their rows have been retired.
    std::size_t cohort_receipts_base_ = 0;
};

// Project a policy for the next begin without modifying the previous run's
// active policy. The consumer takes it when it starts the new request core.
inline void stage_limit_penetration_policy(const WorkingRequestCore& core,
                                          LimitPenetrationPolicy policy) {
    if (!core.instance_)
        throw std::logic_error("cannot configure matching on an unbound request core");
    core.instance_->staged_limit_penetration = policy;
}

// Repeated dereferences share the same row until the iterator advances.
// An indexed read returns a row that outlives the view.
class WorkingRequestCore::CohortView {
public:
    class const_iterator {
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = CohortRoster;
        using difference_type = std::ptrdiff_t;
        using pointer = const CohortRoster*;
        using reference = const CohortRoster&;

        const_iterator() noexcept = default;
        reference operator*() const noexcept;
        pointer operator->() const noexcept { return &**this; }
        const_iterator& operator++() noexcept { ++index_; return *this; }
        const_iterator operator++(int) {
            auto previous = *this;
            ++*this;
            return previous;
        }
        friend bool operator==(const const_iterator& left, const const_iterator& right) noexcept {
            return left.core_ == right.core_ && left.index_ == right.index_;
        }
        friend bool operator!=(const const_iterator& left, const const_iterator& right) noexcept {
            return !(left == right);
        }

    private:
        friend class CohortView;
        const_iterator(const WorkingRequestCore* core, std::size_t index) noexcept
            : core_(core), index_(index) {}
        const WorkingRequestCore* core_ = nullptr;
        std::size_t index_ = 0;
        mutable CohortRoster row_{};
    };

    std::size_t size() const noexcept {
        return static_cast<std::size_t>(core_->next_cohort_handle_ - 1);
    }
    bool empty() const noexcept { return size() == 0; }
    const_iterator begin() const noexcept { return const_iterator(core_, 0); }
    const_iterator end() const noexcept { return const_iterator(core_, size()); }
    CohortRoster operator[](std::size_t index) const {
        return core_->cohort_roster(CohortHandle{static_cast<std::uint64_t>(index) + 1});
    }

private:
    friend class WorkingRequestCore;
    explicit CohortView(const WorkingRequestCore* core) noexcept : core_(core) {}
    const WorkingRequestCore* core_;
};

// A non-owning read view of the command journal's retained window
// (WorkingRequestCore::history), with the read interface the window had as a
// std::vector<CommandEvent>: size, empty, front, back, indexing relative to
// history_base(), random-access iteration, and a conversion to a vector for
// a reader that wants an owning copy. The newest events are resident; older
// ones sit in external pages that the view reads back through a fixed page
// cache. A reference stays valid until the next read or the next command.
// Copy the first row before reading a second. An old read may do I/O and throw.
// capacity() and max_size() answer one huge bound: nothing is reserved for an
// external window. Positions are absolute inside the iterator, so an
// iterator survives a retirement that leaves its event in the window.
class WorkingRequestCore::JournalView {
public:
    class const_iterator {
    public:
        using iterator_category = std::random_access_iterator_tag;
        using value_type = CommandEvent;
        using difference_type = std::ptrdiff_t;
        using pointer = const CommandEvent*;
        using reference = const CommandEvent&;

        const_iterator() noexcept = default;
        reference operator*() const { return core_->history_at(position_); }
        pointer operator->() const { return &core_->history_at(position_); }
        reference operator[](difference_type offset) const { return *(*this + offset); }
        const_iterator& operator++() noexcept { ++position_; return *this; }
        const_iterator operator++(int) noexcept {
            const_iterator previous = *this;
            ++position_;
            return previous;
        }
        const_iterator& operator--() noexcept { --position_; return *this; }
        const_iterator operator--(int) noexcept {
            const_iterator previous = *this;
            --position_;
            return previous;
        }
        const_iterator& operator+=(difference_type offset) noexcept {
            position_ = static_cast<std::size_t>(static_cast<difference_type>(position_) + offset);
            return *this;
        }
        const_iterator& operator-=(difference_type offset) noexcept { return *this += -offset; }
        friend const_iterator operator+(const_iterator iterator, difference_type offset) noexcept {
            iterator += offset;
            return iterator;
        }
        friend const_iterator operator+(difference_type offset, const_iterator iterator) noexcept {
            iterator += offset;
            return iterator;
        }
        friend const_iterator operator-(const_iterator iterator, difference_type offset) noexcept {
            iterator -= offset;
            return iterator;
        }
        friend difference_type operator-(const const_iterator& left,
                                         const const_iterator& right) noexcept {
            return static_cast<difference_type>(left.position_)
                 - static_cast<difference_type>(right.position_);
        }
        friend bool operator==(const const_iterator& left, const const_iterator& right) noexcept {
            return left.position_ == right.position_;
        }
        friend bool operator!=(const const_iterator& left, const const_iterator& right) noexcept {
            return left.position_ != right.position_;
        }
        friend bool operator<(const const_iterator& left, const const_iterator& right) noexcept {
            return left.position_ < right.position_;
        }
        friend bool operator>(const const_iterator& left, const const_iterator& right) noexcept {
            return left.position_ > right.position_;
        }
        friend bool operator<=(const const_iterator& left, const const_iterator& right) noexcept {
            return left.position_ <= right.position_;
        }
        friend bool operator>=(const const_iterator& left, const const_iterator& right) noexcept {
            return left.position_ >= right.position_;
        }

    private:
        friend class JournalView;
        const_iterator(const WorkingRequestCore* core, std::size_t position) noexcept
            : core_(core), position_(position) {}
        const WorkingRequestCore* core_ = nullptr;
        std::size_t position_ = 0;
    };
    using value_type = CommandEvent;
    using size_type = std::size_t;
    using reference = const CommandEvent&;
    using const_reference = const CommandEvent&;
    using iterator = const_iterator;

    std::size_t size() const noexcept { return core_->history_end() - core_->history_base(); }
    bool empty() const noexcept { return size() == 0; }
    std::size_t max_size() const noexcept {
        return static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / 4;
    }
    std::size_t capacity() const noexcept { return max_size(); }
    const CommandEvent& operator[](std::size_t index) const {
        return core_->history_at(core_->history_base() + index);
    }
    const CommandEvent& at(std::size_t index) const {
        if (index >= size()) throw std::out_of_range("native journal index is not retained");
        return (*this)[index];
    }
    const CommandEvent& front() const { return (*this)[0]; }
    const CommandEvent& back() const { return (*this)[size() - 1]; }
    const_iterator begin() const noexcept { return const_iterator(core_, core_->history_base()); }
    const_iterator end() const noexcept { return const_iterator(core_, core_->history_end()); }
    const_iterator cbegin() const noexcept { return begin(); }
    const_iterator cend() const noexcept { return end(); }
    operator std::vector<CommandEvent>() const {
        std::vector<CommandEvent> rows;
        rows.reserve(size());
        visit([&](const auto& event) { rows.push_back(event); return true; });
        return rows;
    }
    /// Borrow one event at a time. Returning false stops before the next read.
    template<class Visitor> bool visit(Visitor&& visitor) const {
        const auto end = core_->history_end();
        for (auto i = core_->history_base(); i < end; ++i) {
            std::optional<CommandEvent> transfer;
            if (!visitor(core_->history_row(i, &transfer))) return false;
        }
        return true;
    }

private:
    friend class WorkingRequestCore;
    explicit JournalView(const WorkingRequestCore* core) noexcept : core_(core) {}
    const WorkingRequestCore* core_;
};

// A non-owning read view of the working book in queue order
// (WorkingRequestCore::live), with the read interface the book had as a
// std::vector<LiveRequest>: size, empty, front, back, indexing by queue rank,
// forward iteration, and a conversion to a vector for a reader that wants an
// owning copy. The resident rows are read in place; the rows outside the heap
// (a book past its resident bound) are read back one at a time, in queue
// order, so an iteration holds at most one of them. A reference to a spilled
// row stays valid until the next few spilled rows are read or the next
// command. Iterating costs one external read per spilled row; indexing by rank
// walks to it.
class WorkingRequestCore::LiveView {
public:
    class const_iterator {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = LiveRequest;
        using difference_type = std::ptrdiff_t;
        using pointer = const LiveRequest*;
        using reference = const LiveRequest&;

        const_iterator() noexcept = default;
        reference operator*() const;
        pointer operator->() const { return &**this; }
        /// The row the iterator stands on, held as hold_live holds it: a
        /// spilled row stays valid as long as the answer does, however far
        /// the iterator or any other reader of the book moves on.
        std::shared_ptr<const LiveRequest> hold() const;
        const_iterator& operator++();
        const_iterator operator++(int) {
            const_iterator previous = *this;
            ++*this;
            return previous;
        }
        friend bool operator==(const const_iterator& left, const const_iterator& right) noexcept {
            return left.core_ == right.core_ && left.cursor_.r == right.cursor_.r
                && left.cursor_.at == right.cursor_.at;
        }
        friend bool operator!=(const const_iterator& left, const const_iterator& right) noexcept {
            return !(left == right);
        }

    private:
        friend class LiveView;
        friend class ::pineforge::engine_script_run_v23::NativeExecutionConsumer;
        const_iterator(const WorkingRequestCore* core, BookCursor cursor) noexcept
            : core_(core), cursor_(cursor) {}
        // The spilled table's offset of the row the iterator stands on, 0
        // when that row is resident (WorkingRequestCore::hold_scanned).
        uint64_t spilled_at() const noexcept { return held_ ? cursor_.at : 0; }
        // Loads the spilled row the cursor stands on, if it does.
        void settle();
        const WorkingRequestCore* core_ = nullptr;
        BookCursor cursor_{};
        std::shared_ptr<LiveRequest> held_;
    };
    using value_type = LiveRequest;
    using size_type = std::size_t;
    using reference = const LiveRequest&;
    using const_reference = const LiveRequest&;
    using iterator = const_iterator;

    std::size_t size() const noexcept { return core_->live_size(); }
    bool empty() const noexcept { return size() == 0; }
    const LiveRequest& operator[](std::size_t rank) const { return core_->live_at(rank); }
    const LiveRequest& at(std::size_t rank) const { return core_->live_at(rank); }
    const LiveRequest& front() const { return core_->live_at(0); }
    const LiveRequest& back() const { return core_->live_back(); }
    const_iterator begin() const;
    const_iterator end() const;
    const_iterator cbegin() const { return begin(); }
    const_iterator cend() const { return end(); }
    operator std::vector<LiveRequest>() const;
    /// Visit in queue order, including spilled requests. Do not mutate the
    /// book or keep a reference to the active row beyond the callback.
    template<class Visitor> bool visit(Visitor&& visitor) const {
        for (const auto& row : *this) if (!visitor(row)) return false;
        return true;
    }

private:
    friend class WorkingRequestCore;
    explicit LiveView(const WorkingRequestCore* core) noexcept : core_(core) {}
    const WorkingRequestCore* core_;
};

class PreparedSubmit {
public:
    PreparedSubmit() noexcept;
    PreparedSubmit(PreparedSubmit&&) noexcept;
    PreparedSubmit& operator=(PreparedSubmit&&) noexcept;
    ~PreparedSubmit();
    PreparedSubmit(const PreparedSubmit&) = delete;
    PreparedSubmit& operator=(const PreparedSubmit&) = delete;
    explicit operator bool() const noexcept;
    const SubmitResult& predicted() const;
    EventId predicted_event_id() const;

private:
    friend class WorkingRequestCore;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    explicit PreparedSubmit(std::unique_ptr<Impl> impl) noexcept;
};

class PreparedReplace {
public:
    PreparedReplace() noexcept;
    PreparedReplace(PreparedReplace&&) noexcept;
    PreparedReplace& operator=(PreparedReplace&&) noexcept;
    ~PreparedReplace();
    PreparedReplace(const PreparedReplace&) = delete;
    PreparedReplace& operator=(const PreparedReplace&) = delete;
    explicit operator bool() const noexcept;
    const ReplaceResult& predicted() const;
    EventId predicted_event_id() const;

private:
    friend class WorkingRequestCore;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    explicit PreparedReplace(std::unique_ptr<Impl> impl) noexcept;
};

class PreparedCancel {
public:
    PreparedCancel() noexcept;
    PreparedCancel(PreparedCancel&&) noexcept;
    PreparedCancel& operator=(PreparedCancel&&) noexcept;
    ~PreparedCancel();
    PreparedCancel(const PreparedCancel&) = delete;
    PreparedCancel& operator=(const PreparedCancel&) = delete;
    explicit operator bool() const noexcept;
    const CancelResult& predicted() const;
    EventId predicted_event_id() const;

private:
    friend class WorkingRequestCore;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    explicit PreparedCancel(std::unique_ptr<Impl> impl) noexcept;
};

class PreparedMutation {
public:
    PreparedMutation() noexcept;
    PreparedMutation(PreparedMutation&&) noexcept;
    PreparedMutation& operator=(PreparedMutation&&) noexcept;
    ~PreparedMutation();
    PreparedMutation(const PreparedMutation&) = delete;
    PreparedMutation& operator=(const PreparedMutation&) = delete;
    explicit operator bool() const noexcept;

private:
    friend class WorkingRequestCore;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    explicit PreparedMutation(std::unique_ptr<Impl> impl) noexcept;
};

class PreparedExecution {
public:
    PreparedExecution() noexcept;
    PreparedExecution(PreparedExecution&&) noexcept;
    PreparedExecution& operator=(PreparedExecution&&) noexcept;
    ~PreparedExecution();
    PreparedExecution(const PreparedExecution&) = delete;
    PreparedExecution& operator=(const PreparedExecution&) = delete;
    explicit operator bool() const noexcept;

private:
    friend class WorkingRequestCore;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    explicit PreparedExecution(std::unique_ptr<Impl> impl) noexcept;
};

static_assert(std::is_nothrow_move_constructible_v<Request>);
static_assert(std::is_nothrow_move_assignable_v<Request>);
static_assert(std::is_nothrow_move_constructible_v<LiveRequest>);
static_assert(std::is_nothrow_move_assignable_v<LiveRequest>);
static_assert(std::is_nothrow_move_constructible_v<CommandEvent>);
static_assert(std::is_nothrow_move_assignable_v<CommandEvent>);
static_assert(std::is_nothrow_move_constructible_v<SubmitResult>);
static_assert(std::is_nothrow_move_constructible_v<ReplaceResult>);
static_assert(std::is_nothrow_move_constructible_v<CancelResult>);
static_assert(std::is_nothrow_move_constructible_v<NoEffectEvent>);
static_assert(std::is_nothrow_move_constructible_v<MatchRejectedEvent>);
static_assert(std::is_nothrow_move_constructible_v<ExecutionAppliedEvent>);
static_assert(std::is_nothrow_move_constructible_v<MatchCursor>);
static_assert(std::variant_size_v<OrderIntent> == 6);
static_assert(std::variant_size_v<ReductionSize> == 3);
static_assert(std::variant_size_v<SizeBasis> == 2);
static_assert(std::variant_size_v<Remaining> == 5);
static_assert(std::variant_size_v<RemainingProjection> == 5);
static_assert(std::variant_size_v<Allowance> == 4);
static_assert(std::variant_size_v<CommandEvent> == 19);
static_assert(std::variant_size_v<ExecutionPlan> == 4);
static_assert(std::variant_size_v<ExecutionScope> == 3);
static_assert(std::variant_size_v<TriggerState> == 9);
static_assert(std::variant_size_v<TriggerAnchor> == 2);

}  // inline namespace native_order_v9
}  // namespace pineforge::native_order

namespace std {
template <>
struct hash<pineforge::native_order::CohortHandle> {
    std::size_t operator()(pineforge::native_order::CohortHandle value) const noexcept {
        return static_cast<std::size_t>(value.value ^ (value.value >> 32));
    }
};
}  // namespace std
