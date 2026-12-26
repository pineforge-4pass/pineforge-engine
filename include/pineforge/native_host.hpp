#pragma once

#include <pineforge/engine.hpp>
#include <pineforge/market_driver.hpp>
#include <pineforge/native_fx_curve.hpp>
#include <pineforge/native_order.hpp>
#include <pineforge/native_run_spec.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {

/// Where a host stands. Read it off native_state().kind; nothing else reports it.
/// Unconfigured is a fresh host, Ready a staged spec, Running a consumed begin
/// (with NativeRunPhase saying which driving), Completed a finished run whose
/// lots and live requests stay visible but not actionable, and Failed a durable
/// first failure. Cooperative Aborted permits same-key, higher-run reuse;
/// other failures need a new host.
enum class NativeLifecycleKind : std::uint8_t {
    Unconfigured = 0,
    Ready = 1,
    Running = 2,
    Completed = 3,
    Failed = 4,
};

/// Which driving is Running: a batch run(), a stream's internal warmup, or its
/// realtime leg. Folded into native_continuation_hash() on purpose — a consumer
/// mid-warmup and one mid-realtime are not interchangeable continuations — which
/// is why a batch and a stream over identical bars record different per-bar
/// broker-state hashes while booking identical trades.
enum class NativeRunPhase : std::uint8_t {
    Batch = 0,
    Warmup = 1,
    Realtime = 2,
};

/// How a Completed run ended: a batch reached the last bar, or a stream was
/// ended. Reporting only; the book, the report and every hash are what the run
/// left.
enum class NativeCompletion : std::uint8_t {
    BatchComplete = 0,
    StreamEnded = 1,
};

/// The durable first failure of a run, in NativeFailure::code. InvalidSpecification
/// is a refused spec at configure, Contract a lifecycle misuse (a second
/// configure, a run number at or under the high water), Preflight a bar array the
/// driver refused, UnsupportedSource a source-only setter or command on a bare
/// host, CallbackException a host callback that threw or a C callback that
/// returned non-zero, and Aborted a cooperative abort. The rest are internal
/// exhaustion states with no rollback promise. Later run/stream_* calls refuse;
/// only Aborted permits configure_native with the same key and higher run.
enum class NativeFailureCode : std::uint16_t {
    None = 0,
    InvalidSpecification = 1,
    Contract = 2,
    Preflight = 3,
    UnsupportedSource = 4,
    CallbackException = 5,
    SettlementFailure = 6,
    Allocation = 7,
    CounterExhausted = 8,
    Aborted = 9,
    ProjectionMismatch = 10,
    Calendar = 11,
    Unexpected = 12,
};

/// Which operation was in flight when the failure latched — the second half of
/// "what went wrong", beside NativeFailureCode. Presentation only; the kernel
/// takes no decision on it.
enum class NativeFailureOperation : std::uint16_t {
    None = 0,
    Configure = 1,
    Begin = 2,
    Command = 3,
    Input = 4,
    Callback = 5,
    Settlement = 6,
    Mutation = 7,
    Stream = 8,
};

/// In-run failure references. Identifiers belong to NativeFailed.spec->identity;
/// they never carry a second RunIdentity string. Kind is a bit-union of the
/// typed alternatives below (Cause=1, Recipient=2, Cursor=4).
enum class NativeFailureContextKind : std::uint8_t {
    None = 0,
    Cause = 1,
    Recipient = 2,
    CauseRecipient = 3,
    Cursor = 4,
    CauseCursor = 5,
    RecipientCursor = 6,
    CauseRecipientCursor = 7,
};

/// The event ordinal a failure was caused by, 0 when absent. Populated only when
/// native_failure_has_cause() is true for the context's kind.
struct NativeInRunCause {
    std::uint64_t ordinal = 0;  // 0 = absent
};

/// The request incarnation a failure was addressed to, 0 when absent. Populated
/// only when native_failure_has_recipient() is true.
struct NativeInRunRecipient {
    std::uint64_t incarnation = 0;  // 0 = absent
};

/// Where on the modeled path a failure happened: the driver point's coordinate and
/// its interpolation position t. Populated only when native_failure_has_cursor()
/// is true.
struct NativeInRunCursor {
    NativeCoordinate point{};
    double t = 0.0;
};

/// The three in-run facts a failure may carry, tagged by kind. Copy and move are
/// allocation-free — this is what a failed host reports from inside a callback —
/// and the predicates below say which alternatives are populated rather than
/// asking a caller to decode the bit-union itself.
struct NativeFailureContext {
    NativeFailureContextKind kind = NativeFailureContextKind::None;
    NativeInRunCause cause{};
    NativeInRunRecipient recipient{};
    NativeInRunCursor cursor{};
};

/// The bit-union under NativeFailureContextKind: Cause=1, Recipient=2, Cursor=4.
/// Prefer the three predicates below to testing these bits by hand.
constexpr std::uint8_t native_failure_context_bits(NativeFailureContextKind kind) noexcept {
    return static_cast<std::uint8_t>(kind);
}
/// Whether a context of this kind populates its NativeInRunCause.
constexpr bool native_failure_has_cause(NativeFailureContextKind kind) noexcept {
    return (native_failure_context_bits(kind) & 1u) != 0;
}
/// Whether a context of this kind populates its NativeInRunRecipient.
constexpr bool native_failure_has_recipient(NativeFailureContextKind kind) noexcept {
    return (native_failure_context_bits(kind) & 2u) != 0;
}
/// Whether a context of this kind populates its NativeInRunCursor.
constexpr bool native_failure_has_cursor(NativeFailureContextKind kind) noexcept {
    return (native_failure_context_bits(kind) & 4u) != 0;
}
/// Whether this context populates its NativeInRunCause. The overload a reader of
/// native_state().failure.context wants.
constexpr bool native_failure_has_cause(const NativeFailureContext& context) noexcept {
    return native_failure_has_cause(context.kind);
}
/// Whether this context populates its NativeInRunRecipient.
constexpr bool native_failure_has_recipient(const NativeFailureContext& context) noexcept {
    return native_failure_has_recipient(context.kind);
}
/// Whether this context populates its NativeInRunCursor.
constexpr bool native_failure_has_cursor(const NativeFailureContext& context) noexcept {
    return native_failure_has_cursor(context.kind);
}

/// The kind that says exactly these three alternatives are populated.
constexpr NativeFailureContextKind native_failure_context_kind(
        bool cause, bool recipient, bool cursor) noexcept {
    return static_cast<NativeFailureContextKind>(
            (cause ? 1u : 0u) | (recipient ? 2u : 0u) | (cursor ? 4u : 0u));
}

/// Copies only ordinals/incarnation/cursor scalars. Foreign run identities are
/// dropped rather than stored under the failed spec's identity.
inline NativeFailureContext native_failure_context_in_run(
        const native_order::RunIdentity& run,
        const native_order::EventId* cause,
        const native_order::RequestHandle* recipient,
        const native_order::MatchCursor* cursor) noexcept {
    NativeFailureContext context;
    bool has_cause = false;
    bool has_recipient = false;
    bool has_cursor = false;
    if (cause != nullptr && cause->ordinal != 0 && cause->run == run) {
        has_cause = true;
        context.cause.ordinal = cause->ordinal;
    }
    if (recipient != nullptr && recipient->incarnation != 0 && recipient->run == run) {
        has_recipient = true;
        context.recipient.incarnation = recipient->incarnation;
    }
    if (cursor != nullptr) {
        has_cursor = true;
        context.cursor.point = cursor->point;
        context.cursor.t = cursor->t;
    }
    context.kind = native_failure_context_kind(has_cause, has_recipient, has_cursor);
    return context;
}

/// The durable record native_state().failure answers: the code, the operation it
/// happened in, an optional event ordinal and discriminator, and the
/// allocation-free context. last_error() is presentation text beside it and is
/// never the authority. Copy and move do not allocate.
struct NativeFailure {
    NativeFailureCode code = NativeFailureCode::None;
    NativeFailureOperation operation = NativeFailureOperation::None;
    std::uint64_t ordinal = 0;       // 0 = absent
    std::uint32_t discriminator = 0;
    NativeFailureContext context{};
};

/// The NativeLifecycle alternatives, one per NativeLifecycleKind. Ready, Running
/// and Completed own a copy of the staged spec; Failed owns it only when configure
/// got that far. NativeStateView is the flattened read a host uses; this variant is
/// the consumer's own storage.
struct NativeUnconfigured {};
struct NativeReady { NativeRunSpec spec; };
struct NativeRunning { NativeRunSpec spec; NativeRunPhase phase = NativeRunPhase::Batch; };
struct NativeCompleted { NativeRunSpec spec; NativeCompletion completion = NativeCompletion::BatchComplete; };
struct NativeFailed { std::optional<NativeRunSpec> spec; NativeFailure failure; };

/// The lifecycle as one value. Exhaustive over the five alternatives above.
using NativeLifecycle = std::variant<NativeUnconfigured, NativeReady, NativeRunning,
                                     NativeCompleted, NativeFailed>;

/// The RunIdentity the failed spec carried, or nullptr when configure failed
/// before staging one. This is how a caller names the run a failure belongs to
/// without the failure carrying a second identity string of its own.
inline const native_order::RunIdentity* native_failed_run_identity(
        const NativeFailed& failed) noexcept {
    return failed.spec ? &failed.spec->identity : nullptr;
}

static_assert(std::is_trivially_copyable_v<NativeInRunCause>);
static_assert(std::is_trivially_copyable_v<NativeInRunRecipient>);
static_assert(std::is_trivially_copyable_v<NativeInRunCursor>);
static_assert(std::is_trivially_copyable_v<NativeFailureContext>);
static_assert(std::is_trivially_copyable_v<NativeFailure>);
static_assert(std::is_nothrow_copy_constructible_v<NativeFailure>);
static_assert(std::is_nothrow_copy_assignable_v<NativeFailure>);
static_assert(std::is_nothrow_move_constructible_v<NativeFailed>);
static_assert(std::is_nothrow_move_assignable_v<NativeFailed>);

/// The flattened run state native_state() answers: the lifecycle kind, a borrowed
/// pointer to the staged spec (nullptr when Unconfigured), the phase, how a
/// Completed run ended, the durable failure, the consumed run-number high water
/// and the monotonic decision floor. The spec pointer is valid until the next
/// configure or begin. C spelling: strategy_native_state_v1 (no spec, no failure context).
struct NativeStateView {
    NativeLifecycleKind kind = NativeLifecycleKind::Unconfigured;
    const NativeRunSpec* spec = nullptr;
    NativeRunPhase phase = NativeRunPhase::Batch;
    NativeCompletion completion = NativeCompletion::BatchComplete;
    NativeFailure failure{};
    uint64_t consumed_high_water = 0;
    int64_t decision_floor_ms = 0;
};

/// The book as one aggregate: signed units, the volume-weighted average entry
/// price and the number of open physical lots. physical_position() answers it;
/// native_open_lots(mark) is the same book lot by lot. C spelling:
/// strategy_native_position_v1.
struct NativePhysicalPosition {
    double signed_units = 0.0;
    double average_price = 0.0;
    std::size_t lot_count = 0;
};

/// Owning value row for one open physical lot, copied at query time by
/// native_open_lots(mark) — the lot-by-lot view of the same book
/// physical_position() aggregates. Every field is what the book already
/// holds; nothing is computed that the kernel does not already keep.
///
/// Identity: `ordinal` is the lot's position in the book (oldest first),
/// `entry_incarnation` the request record whose fill opened it (never
/// reused; 0 only for a legacy synthetic lot) and `cycle` the position cycle
/// the lot belongs to (the value BindOpening / BindOpenings name).
///
/// Booking: `entry_label` / `entry_comment` are the opening request's own,
/// `entry_time_ms` / `entry_bar_index` its fill point, `entry_price` the
/// booked price, `signed_units` the lot's remaining units (> 0 long, < 0
/// short) and `entry_commission` the entry fee still on the lot in account
/// currency — a partial realization takes its share with it.
///
/// Marked: `unrealized_pnl` is the move from `entry_price` to `mark`, in account
/// currency, less `entry_commission`. The realized balance plus these rows is
/// native_marked_equity(mark); with ten_digit_money `mark` is the nearest tick of
/// the price asked for, and the last digits can differ.
/// `favorable_excursion` / `adverse_excursion` are the
/// largest moves for and against the lot the kernel has sampled along the
/// delivered path, in account currency, with `mark` itself folded in; both
/// are gross of fees and never negative. A host that owns lot excursions
/// (owns_lot_excursions) keeps its own sampler, so for that run the kernel's
/// two fields fold `mark` alone. A NaN `mark` keeps every booking fact,
/// leaves `unrealized_pnl` NaN and folds nothing into the excursions.
struct NativeOpenLot {
    std::size_t ordinal = 0;
    std::uint64_t entry_incarnation = 0;
    std::int64_t cycle = 0;
    native_order::Side side = native_order::Side::Long;
    std::string entry_label;
    std::string entry_comment;
    std::int64_t entry_time_ms = 0;
    int entry_bar_index = -1;
    double entry_price = 0.0;
    double signed_units = 0.0;
    double entry_commission = 0.0;
    double mark = std::numeric_limits<double>::quiet_NaN();
    double unrealized_pnl = std::numeric_limits<double>::quiet_NaN();
    double favorable_excursion = 0.0;
    double adverse_excursion = 0.0;
};

/// Callback-local view of the same FIFO row. Text borrows the physical lot;
/// arbitrary label/comment widths require no per-row allocation.
struct NativeOpenLotView {
    std::size_t ordinal = 0;
    std::uint64_t entry_incarnation = 0;
    std::int64_t cycle = 0;
    native_order::Side side = native_order::Side::Long;
    std::string_view entry_label;
    std::string_view entry_comment;
    std::int64_t entry_time_ms = 0;
    int entry_bar_index = -1;
    double entry_price = 0.0;
    double signed_units = 0.0;
    double entry_commission = 0.0;
    double mark = std::numeric_limits<double>::quiet_NaN();
    double unrealized_pnl = std::numeric_limits<double>::quiet_NaN();
    double favorable_excursion = 0.0;
    double adverse_excursion = 0.0;
};

/// The account row that follows an applied execution in the event history: the
/// shared ordinal, the effective time, the marked equity, the realized balance and
/// the signed book after it. One per applied execution, so an applied event and
/// its observation share an ordinal — advance an event cursor by the last returned
/// ordinal, never mid-group.
struct NativeAccountObservation {
    uint64_t ordinal = 0;
    int64_t effective_time_ms = 0;
    double marked_equity = 0.0;
    double realized_balance = 0.0;
    double signed_units = 0.0;
};

/// Which of NativeMarketEvent's three alternatives is populated.
enum class NativeEventKind : std::uint8_t {
    Command = 0,
    Driver = 1,
    Account = 2,
};

/// One owning row of native_events(after_ordinal): a command event, a driver point
/// or an account observation, tagged by kind. Later commands and the next run's
/// reset do not invalidate a row already returned. C spelling: strategy_native_events_v1,
/// one tagged POD with each kind's documented fields; the rest is C++-only in 1.0.
struct NativeMarketEvent {
    NativeEventKind kind = NativeEventKind::Command;
    uint64_t ordinal = 0;
    std::optional<native_order::CommandEvent> command;
    std::optional<NativeDriverPoint> driver;
    std::optional<NativeAccountObservation> account;
};

/// Whether a setup call applied its value or refused it. Failed leaves engine
/// storage untouched.
enum class NativeSetupStatus : std::uint8_t { Applied = 0, Failed = 1 };

/// What configure_native answers: the status and, on refusal, the first error
/// field validate_native_run_spec found. A refusal applies nothing of the spec, and
/// the host is Failed behind it, as native_state() says. A refused declare call lets the run go on.
struct NativeSetupResult {
    NativeSetupStatus status = NativeSetupStatus::Failed;
    NativeRunSpecValidation validation{};
};

/// What configure_native_fx_curve answers: the status and, on refusal, the curve
/// validation with the index of the first bad point. A refusal leaves the staged
/// curve as it was.
struct NativeFxCurveSetupResult {
    NativeSetupStatus status = NativeSetupStatus::Failed;
    NativeFxCurveValidation validation{};
};

/// Why append_auxiliary_bars refused. Every enumerator is one of the causes
/// that call's contract already names, and none of them is a run-spec field, so
/// this is its own word list rather than a NativeRunSpecError: the appended
/// bars are a live input, not a staged value. HostFailed and Reentrant are the
/// two legality refusals every public stream input shares — a host that has
/// already latched its durable failure, and a call made from inside a callback
/// or an in-flight input, which is itself the Contract failure that latches
/// one. The rest change nothing and do not fail the host.
enum class NativeAuxiliaryAppendError : std::uint8_t {
    None = 0,
    /// The host had already failed; nothing was read.
    HostFailed = 1,
    /// Called from inside a callback or an in-flight input. This call LATCHES
    /// NativeFailureCode::Contract — it is the one refusal here that does.
    Reentrant = 2,
    /// The run is not on its realtime leg (a batch, or a stream still in
    /// warmup). There is no live feed to append to.
    NotRealtime = 3,
    /// The run declared no auxiliary feed, in its spec or at begin.
    NoAuxiliaryFeed = 4,
    /// A null array with a non-zero count. A null array of zero bars is
    /// accepted and is a no-op.
    InvalidBarArray = 5,
    /// `index` is a bar native_live_bar_structurally_valid refuses.
    InvalidBar = 6,
    /// `index` is a bar that is not strictly after its predecessor — the one
    /// before it in this call, or the feed's last bar for index 0.
    UnorderedBars = 7,
    /// The first bar opened inside an input period the run has already
    /// accepted. Its slice is closed, and folding it late would build a series
    /// no batch of the same bars could.
    InputPeriodAlreadyAccepted = 8,
    /// Growing the appended-bar store threw. This one DOES fail the host.
    AllocationFailure = 9,
};

/// What append_auxiliary_bars_result answers: the status, the refusal by name,
/// and which bar OF THIS CALL it stopped on. `index` is 0 for every refusal
/// that is not about one bar, and for an Applied append. A refusal appends
/// nothing — there is no partial append.
struct NativeAuxiliaryAppendResult {
    NativeSetupStatus status = NativeSetupStatus::Failed;
    NativeAuxiliaryAppendError error = NativeAuxiliaryAppendError::None;
    std::size_t index = 0;
};

/// Which price a current execution settles at: the active callback's quote as
/// presented, or that quote on the instrument's nearest tick. The run's price grid
/// and its directional slippage apply once either way.
enum class NativeCurrentPriceRule : std::uint8_t { AsPresented = 0, NearestTick = 1 };
/// Where a price came from: the callback's own market decision point, or the
/// execution it is anchored to. A current execution inherits its cause's quote, so
/// a chain does not compound slippage.
enum class NativeCurrentQuoteKind : std::uint8_t { MarketDecision = 0, ExecutionAnchor = 1 };

/// Read-only owning-value facts for one candidate. The host is already the
/// engine, so no engine handle or prepared execution token is exposed here.
struct NativeExecutionTermsFacts {
    native_order::RequestHandle target;
    native_order::DefinitionRef definition;
    native_order::MatchCursor cursor;
    native_order::DriverEligibilityClass driver_class;
    native_order::TriggerState trigger_state;
    native_order::Remaining remaining;
    native_order::Allowance allowance;  ///< What is left of the order at its turn, as `remaining` says.
    native_order::ExecutionScope scope;
    double scope_exposure_units = 0.0;
    NativePhysicalPosition position;
    double opposite_book_units = 0.0;
    bool is_buy = false;
    native_order::NativeCandidatePriceKind price_kind =
        native_order::NativeCandidatePriceKind::PointPrice;
    /// A retained crossing can share a rounded cursor quote with another
    /// request's level. The receipt keeps this distinction durable.
    bool shared_cursor_collision = false;
    double raw_price = 0.0;
    std::optional<double> trigger_level;  ///< The level as written, when the order has one.
    NativeCurrentQuoteKind quote_kind = NativeCurrentQuoteKind::MarketDecision;
    NativeCurrentPriceRule price_rule = NativeCurrentPriceRule::AsPresented;
    double default_resolved_price = 0.0;
    std::int64_t fx_effective_time_ms = 0;  ///< The moment whose rate counts (account_fx_at_bar_open).
    double active_fx = 1.0;                ///< Rate in force at that moment.
    double pending_group_deduction = 0.0;
};

/// One prepared execution just before settlement. The opening units are signed
/// and exclude any units that close the other side.
struct NativePrecommitView {
    native_order::RequestHandle target;
    native_order::DefinitionRef definition;
    native_order::MatchCursor cursor;
    native_order::ExecutionPlan plan;
    native_order::ExecutionScope scope;
    double raw_price = 0.0;
    double resolved_price = 0.0;
    double inspected_closed_units = 0.0;
    double inspected_opened_units = 0.0;
    double inspected_current_ticket = 0.0;
    execution::Status settlement_readiness = execution::Status::Applied;
    execution::AccountEffectProjection account;
    std::vector<double> closed_row_pnl;
    bool current = false;
};

/// Admit keeps the kernel's decision. Only AdmitWithHostMargin covers a
/// shortfall at the fill. Refuse vetoes a prepared fill.
/// Proceed remains an alias for the v7 spelling used by existing C++ callers.
enum class NativePrecommitVerdict : std::uint8_t {
    Admit = 0,
    Proceed = Admit,
    Refuse = 1,
    AdmitWithHostMargin = 2,
};

/// Which trigger of an anchored leg the owner's fill is about to supply.
enum class NativeAnchoredTrigger : std::uint8_t {
    Limit = 0,
    Stop = 1,
    TrailArm = 2,
};

/// Ephemeral read-only facts of one anchored-leg materialization,
/// offered to the host exactly once, before the ArmedEvent is built. `owner`
/// is the request whose fill arms the leg, `owner_applied_ordinal` that fill's
/// ExecutionAppliedEvent, `owner_lot_incarnation` the lot it opened,
/// `owner_fill_price` its resolved price and `owner_cursor` its cursor. `leg`
/// is the anchored request, `leg_side` the side it trades on (a closing leg
/// trades against the lot the fill opened), `trigger` which trigger receives
/// the level, `offset` the anchor's resolved offset in price units,
/// `price_tick` the run's tick (0 when the run has none) and `kernel_level`
/// the level the request stores unless the host supplies a price: fill + offset,
/// rounded as the anchor says, so the plain sum for Raw. Matching works with the
/// stored price as with a price written in the request.
struct NativeAnchoredLevelView {
    native_order::RequestHandle owner;
    std::uint64_t owner_applied_ordinal = 0;
    std::uint64_t owner_lot_incarnation = 0;
    double owner_fill_price = 0.0;
    native_order::MatchCursor owner_cursor;
    native_order::RequestHandle leg;
    native_order::Side leg_side = native_order::Side::Long;
    NativeAnchoredTrigger trigger = NativeAnchoredTrigger::Limit;
    double offset = 0.0;
    double price_tick = 0.0;
    double kernel_level = 0.0;
};

/// The run's generic risk ledger, as the kernel holds it. Every field is
/// zero / absent for a run that declares no NativeRunSpec::risk.
///
/// `blocked` is whether openings are refused right now, and `reason` names the
/// limit that did it — a drawdown or consecutive-loss-days block lasts to the
/// end of the run, the two intraday blocks to the end of their own day.
/// `day_ordinal` is the risk day the ledger is on (the spec's own day basis),
/// `fills_today` the applied fills counted in it, `consecutive_loss_days` the
/// streak of days that closed with a realized loss, `peak_equity` the running
/// peak of the marked equity and `day_open_equity` the equity the current day
/// opened at, also in the hook there. `has_day` is false before the first opening.
struct NativeRiskState {
    bool blocked = false;
    std::optional<native_order::RiskLimitKind> reason;
    bool has_day = false;
    std::int64_t day_ordinal = 0;
    std::uint64_t fills_today = 0;
    std::uint32_t consecutive_loss_days = 0;
    double peak_equity = 0.0;
    double day_open_equity = 0.0;
};

/// What current_execution_point() answers inside a callback: the point's decision
/// context, its price, which quote that price is, and the ordinal the quote came
/// from. nullopt outside a decision point. C spelling: pf_native_decision_v1's
/// price and quote_kind, on every callback (no quote origin ordinal).
struct NativeCurrentPointView {
    NativeDecisionContext decision;
    double price = 0.0;
    NativeCurrentQuoteKind quote_kind = NativeCurrentQuoteKind::MarketDecision;
    std::uint64_t quote_origin_ordinal = 0;
};

/// Read-only projection of a live generic Trail request. Before its arm is reached, and
/// there until its own turn, activated is false and the numeric/ordinal fields are zero.
/// Once armed, best_price is the best print since the start, the price at which the program stands
/// included (on the grid its tick, but for NativeOrderRules::trail_meets_at_best), current_level the stop
/// at its distance from that best, not rounded, and activation_ordinal the TrailArm event that began it.
struct NativeTrailState {
    bool activated = false;
    double best_price = 0.0;
    double current_level = 0.0; // NaN while it waits for a parent that opens nothing
    std::uint64_t activation_ordinal = 0;
};

/// Owning value row for one live request, copied at query time. The
/// definition is the accepted (and, for an anchored leg, already materialized)
/// request; remaining is what is left to execute; trigger_state is where the
/// request's own trigger has reached. Later commands do not invalidate a row
/// that was already returned.
struct NativeWorkingRequest {
    native_order::DefinitionRef definition;
    native_order::RemainingProjection remaining = native_order::RemainingProjectionUnbound{};
    native_order::TriggerState trigger_state = native_order::MarketReady{};
};

/// Which of a request's two free-text identity fields a bulk predicate reads.
/// Both are host text the kernel only copies and compares: Comment is the
/// established cancel_where selector and keeps value 0, Label is the field a
/// host that names its orders puts its own id in.
enum class NativeRequestField : std::uint8_t { Comment = 0, Label = 1 };

/// Why a current-execution command cannot be consumed here. Every value is a fact
/// about the command or the phase, never a host verdict: the host's own veto is
/// validate_execution_precommit. strategy_native_execute_current_v1 answers the
/// same verdicts in C.
enum class NativeCurrentRefusal : std::uint8_t {
    NoExecutionContext = 0, Reentrant = 1, InvalidHandle = 2, NotWorking = 3,
    NotAcceptedInCallback = 4, UnsupportedRequest = 5, UnreadyOwner = 6,
    InvalidSelection = 7, ConfigurationMismatch = 8,
};

/// A synchronous execution of one request accepted or replaced in this very
/// callback: a target handle and a price rule, and nothing else. Membership,
/// quantity and ownership come from the request; this command cannot supply
/// another selection, a saved cursor, a price, a ticket or a prepared financial
/// plan. Pinned by tests/test_native_current_execution.cpp.
struct NativeCurrentExecution {
    native_order::RequestHandle target;
    NativeCurrentPriceRule price_rule = NativeCurrentPriceRule::AsPresented;
};

/// Recomputed observations, never an apply token. Readiness is the financial
/// pre-source preparation boundary, independent of account projection validity
/// and excluding opening admission and late counter/lifecycle checks. A
/// readiness of execution::Status::UnrepresentableQuantity is a quantity that
/// can't be booked on the lots it meets, which execute_current answers as a
/// MatchRejectedEvent with MatchRejectReason::UnrepresentableQuantity; the run
/// goes on. Two looks are made at execution only: the quantity grid's second
/// look at a Reduce that ends with a lot, and the journal's check of the
/// request's own units. So a request whose preview is Applied can still be
/// refused that way.
struct NativeCurrentExecutionPreview {
    std::optional<NativeCurrentRefusal> refusal;
    std::optional<execution::Status> settlement_readiness;
    execution::AccountEffectProjection account;
    std::vector<double> closed_row_pnl;
    std::optional<native_order::MatchRejectReason> terms_rejection;
    std::optional<native_order::CancelReason> terms_cancellation;
};

/// What execute_current answers: a refusal, or the applied outcome. Execution
/// revalidates, so a preview obtained earlier is an observation and never an
/// apply token.
using NativeCurrentExecutionResult = std::variant<NativeCurrentRefusal,
    native_order::ExecutionAppliedEvent, native_order::NoEffectEvent,
    native_order::MatchRejectedEvent, native_order::CancelledEvent>;

/// Optional second base for hosts accepting a borrowed profit span instead
/// of the owning vector. The span expires on return; the vector is empty.
struct NativePrecommitRows {
    virtual ~NativePrecommitRows() = default;
    virtual NativePrecommitVerdict validate_precommit_rows(
        const NativePrecommitView&, const double*, std::size_t) const = 0;
};

/// Borrowed begin-call facts. The bar/input/syminfo/override pointers expire when
/// prepare_native_begin returns; retained configuration must copy them by
/// value (for example into NativeRunSpec::intrabar).
struct NativeBeginArgs {
    const Bar* bars = nullptr;
    int n = 0;
    std::string input_tf;
    std::string script_tf;
    bool bar_magnifier = false;  // These six change no walk unless the host puts them in its spec.
    int magnifier_samples = 4;
    MagnifierDistribution magnifier_distribution = MagnifierDistribution::ENDPOINTS;
    bool magnifier_volume_weighted = false;
    int magnifier_volume_weighted_min_samples = 2;
    int magnifier_volume_weighted_max_samples = 64;
    const InputsMap* inputs = nullptr;
    /// The rich run overload's symbol metadata is borrowed only for this
    /// callback.  A provider that uses it must copy the fields it needs into
    /// its retained NativeRunSpec/staged metadata before returning.
    const SymInfo* syminfo = nullptr;
    const void* overrides_opaque = nullptr;
    bool is_stream = false;
    int warmup_n = 0;
    /// True for the bare run(bars, n), false for a timeframe-aware, magnified
    /// or stream begin. A host may keep its higher-timeframe evaluators off for
    /// it; empty timeframes do not identify it, they request auto-detection.
    bool simple_run = false;
    /// No magnifier switch was given; only then a host's own declaration counts.
    bool bar_magnifier_not_given = false;
};

/// Accepted input facts presented before the generic consumer aggregates the
/// bar into its script interval or evaluates any matching point. This is not a
/// source-language callback: native hosts may observe raw input cadence through
/// it without taking ownership of matching or aggregation.
struct NativeInputContext {
    native_calendar::NativeInterval input_interval{};
    native_calendar::NativeInterval script_interval{};
    int input_index = 0;
    bool completes_script_interval = false;
};

/// One accepted realtime print before native matching at its current decision
/// point. The Bar is a value presentation of that print (O=H=L=C=price,
/// volume=print quantity, timestamp=print timestamp); no source-language
/// policy is embedded here. Sequence zero retains the public TradeTick
/// sentinel meaning “provider did not supply a sequence”.
struct NativeTickContext {
    NativeDecisionContext decision{};
    std::uint64_t sequence = 0;
};

/// One completed higher-timeframe bucket of a declared subscription
/// (NativeRunSpec::subscriptions), presented before the calculation of the
/// input bar it is delivered on.
///
/// `subscription` indexes NativeRunSpec::subscriptions. `interval` is the
/// bucket's own calendar interval: its period at the subscription's timeframe,
/// located by its first contributing bar through the run's session calendar,
/// and left zeroed when that lookup has no answer. For a series built from the
/// auxiliary feed (NativeSeriesSource::AuxiliaryFeed) a contributing bar is a
/// FEED bar, while `delivered_at_ms` stays the accepted input it rides on.
/// `completion` is Confirmed when the last contributing feed bar reaches
/// the bucket's close, including a close clipped by the session. It is
/// LazyComplete when an input reveals the close without a closing feed bar,
/// including a primary slice with no auxiliary bars. `delivered_at_ms` is
/// the accepted primary input's label: under lookahead_off, the input whose
/// slice completed the bucket; under historical lookahead_on, the input
/// whose slice held its first contributing feed bar.
struct NativeTimeframeBarContext {
    std::size_t subscription = 0;
    native_calendar::NativeInterval interval{};
    NativeCompletionKind completion = NativeCompletionKind::Confirmed;
    std::int64_t delivered_at_ms = 0;
};

/// Why the kernel is asking the host to calculate. BarClose is the script
/// bar's own calculation and is delivered for every run, whatever the spec's
/// NativeCalculationTrigger is: every calculation is routed through
/// on_native_recalculate, whose default forwards to on_native_bar, so a host
/// that only implements on_native_bar sees exactly what it saw before.
/// OrderFill follows one fill (NativeCalculationTrigger::EachFill) or all the
/// fills of a stop (EachStopWithFills); its cause is that execution, or the last.
/// Tick is one recalculation at a modeled path point or
/// an observed print (NativeCalculationTrigger::EachPoint). SubBar is
/// reserved: a lower-timeframe sub-bar has its own hook, on_native_sub_bar,
/// and is never delivered through on_native_recalculate.
enum class NativeCalculationReason : std::uint8_t {
    BarClose = 0,
    OrderFill = 1,
    Tick = 2,
    SubBar = 3,
};

/// What a price mark of a stream's feed (stream_push_calculation) is for the host. A mark
/// repeats the last print of the running bar and adds no trade and no volume. Ignored: nothing,
/// the default of a program. Price: on_native_recalculate comes with the reason Tick, for a host
/// that goes on with orders of its own there, and it doesn't count as a calculation.
/// Calculation: the same call, and it counts as one. A script's host answers Calculation if the
/// script asks for one at every price, otherwise Price.
enum class NativeStreamMarks : std::uint8_t {
    Ignored = 0,
    Price = 1,
    Calculation = 2,
};

// The engine's strategy: its constructor binds NativeExecutionConsumer.
// Noncopyable and nonmovable. Lives in the inline engine epoch with the parts
// it stands on (engine.hpp), so old-header/new-library linkage
// cannot resolve an unversioned constructor against a different base layout.
#define PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V20 1 // The word of 1.16.0; its hosts may still ask.
#define PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V23 1
/// The public native host: an abstract class with no
/// PineScript on it. Subclass it, override on_native_bar (the only pure-virtual),
/// configure_native(spec), then run() or the stream_* family. Noncopyable and
/// nonmovable: the constructor binds the native consumer, and there is no
/// attach/replace switch. Do not override on_bar (it is final) and
/// do not write protected engine fields. The whole surface, feature by feature, is
/// docs/pages/native-engine.md; a worked host is examples/native/hello_kernel.cpp.
///
/// It is a handle (StrategyHandle) that has a position, an account, settings, a
/// clock, trades, a report, a stream, requests and outputs. Each of them is a class
/// of its own in engine.hpp, and their fields are the host's own.
class NativeStrategyHost : public StrategyHandle,
                           public StrategyPosition,
                           public StrategyAccount,
                           public StrategySettings,
                           public StrategyClock,
                           public StrategyTrades,
                           public StrategyReport,
                           public StrategyLive,
                           public StrategyRequests,
                           public StrategyOutputs {
public:
    /// The name of this class in programs written for 1.16.0 and before.
    using BacktestEngine = NativeStrategyHost;

    NativeStrategyHost();
    NativeStrategyHost(const NativeStrategyHost&) = delete;
    NativeStrategyHost& operator=(const NativeStrategyHost&) = delete;
    NativeStrategyHost(NativeStrategyHost&&) = delete;
    NativeStrategyHost& operator=(NativeStrategyHost&&) = delete;
    ~NativeStrategyHost() override;

    /// The engine's own bar entry, taken over by the native consumer and sealed. A
    /// native host calculates in on_native_bar; being final is what makes overriding
    /// on_bar a compile error rather than a silently dead callback.
    virtual void on_bar(const Bar& bar) final;

    /// Offered once per begin, before the run starts, with the begin's own arguments —
    /// the bars, the timeframe literals, the magnifier settings, and the rich
    /// overload's InputsMap / SymInfo / opaque overrides. A provider that reads them
    /// must copy what it needs before returning: the views expire with the call. The
    /// default does nothing, which is every bare host. No C spelling: a C run is
    /// declared up front with strategy_configure_native_ext_v1.
    virtual void prepare_native_begin(const NativeBeginArgs&) {}
    /// Offered once per successful begin, after the reset and before any bar. It is
    /// the one place declare_timeframe_subscriptions and declare_auxiliary_feed are
    /// legal, and the kernel registers the declared series only after it returns — so
    /// a host that registers evaluators of its own here keeps them. native_series_bar
    /// answers nullopt for every index inside it, because nothing is registered yet.
    /// C spelling: pf_native_callbacks_v1::on_run_begin.
    virtual void on_native_run_begin() {}
    /// Called once for every accepted confirmed input bar, before that bar is
    /// aggregated or matched. It has no current execution point.
    virtual void on_native_input(const Bar&, const NativeInputContext&) {}
    /// Called once for every accepted realtime print, before matching at that
    /// point. inspect_current_execution/execute_current are legal here. A host
    /// that has none says so: declare_native_tick_hook(false).
    virtual void on_native_tick(const Bar&, const NativeTickContext&) {}
    /// One completed bucket of a declared higher-timeframe subscription,
    /// delivered on an accepted input bar before that input is aggregated,
    /// matched or calculated. Never called for a spec whose `subscriptions`
    /// are empty. native_series_bar() already answers with this bar here.
    /// A series built from the auxiliary feed may deliver several buckets on
    /// one input, oldest first.
    virtual void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext&) {}
    /// Precedes the matching pass at the script bar's open decision point.
    /// inspect_current_execution/execute_current are legal in this hook. The
    /// kernel makes no call for a host without a version of its own.
    virtual void on_native_bar_open(const Bar&, const NativeDecisionContext&) {}
    /// The current decision point remains valid for the complete callback.
    /// A host may therefore execute a command after its own script-body work
    /// returns, before the consumer advances beyond this calculation point.
    virtual void on_native_bar(const Bar& bar, const NativeDecisionContext& context) = 0;

    /// EVERY calculation of the run arrives here first, including the script
    /// bar's own close calculation (reason BarClose, cause nullptr), whose
    /// default forwarding keeps on_native_bar the complete contract for a host
    /// that never opts into another cadence.
    ///
    /// OrderFill comes right after each fill's on_native_applied, before the next
    /// order is taken, or once at a stop for all of its fills, as the run asks,
    /// subject to NativeRunSpec::max_recalculations_per_point. Its `cause` is that
    /// execution, or the last of the stop, valid only for this call. Tick has a null
    /// cause and comes once its point, or the observed print, has been matched.
    ///
    /// `bar` is the bar the calculation is about: the script bar under
    /// delivery in batch, the print's value bar for a stream Tick. It is the
    /// COMPLETE script bar even mid-path; current_partial_bar() is the
    /// lookahead-free bar so far, through the last path point consumed. Commands and
    /// execute_current are legal here exactly as in on_native_applied.
    virtual void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                                       NativeCalculationReason reason,
                                       const native_order::ExecutionAppliedEvent* cause) {
        (void)reason;
        (void)cause;
        on_native_bar(bar, ctx);
    }

    /// One completed lower-timeframe sub-bar of an IntrabarPath::lower_tf
    /// path, delivered after that sub-bar's whole matching path and before the
    /// next sub-bar's. Never called for a run without a retained lower feed:
    /// a synthesized path and a plain confirmed bar have no sub-bars of their
    /// own. The decision point is the sub-bar's last modeled point, so
    /// commands and execute_current are legal and a request born here follows
    /// the ordinary birth rule.
    virtual void on_native_sub_bar(const Bar& sub, const NativeDecisionContext& ctx) {
        (void)sub;
        (void)ctx;
    }

    /// Each fill is offered once, before the next order is taken. The account's look comes
    /// after the last. A market order sent here waits for the next opening or the round after
    /// a closing calculation, or trades where the bar's way stands with
    /// NativeOrderRules::market_trades_on_the_way. Another that is sent at an opening or at a
    /// corner of the bar's way has its first turn where the next stretch begins, at the same price.
    /// Sent inside a stretch it is met on the rest of it at exactly its level, or from the next
    /// corner on. In a run on ticks it waits for the next print. With
    /// NativeOrderRules::fills_told_at_next_price the fills on the way of a bar are offered at the bar's
    /// next price, all of them behind the last. Event values stay valid for the call.
    /// Throwing latches CallbackException. C spelling: pf_native_callbacks_v1::on_applied.
    virtual void on_native_applied(const native_order::ExecutionAppliedEvent&,
                                   const NativeDecisionContext&) {}

    /// The fill-terms hook, consulted at every matching candidate, the account's own
    /// orders included: a margin call, the close of a limit. Return a resolved
    /// price, and units for an unresolved HostSized request; the default is the
    /// identity price with no units, which is what every bare host wants. Answering no
    /// units for a HostSized candidate is MatchRejectReason::TermsUnresolved. It does
    /// not supply a second matcher, book or cash path. A margin call asks once, before its
    /// units are fixed: the facts have those that it would sell at the run's own price, and
    /// the price that it gets here counts in what it sells. C spelling: on_execution_terms
    /// (price, shape, grid) and on_close_units (host-sized closes only).
    virtual native_order::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const {
        return {facts.default_resolved_price, std::nullopt,
                native_order::OpeningShape::Transact};
    }
    /// Asked once per attempt ready to settle, before the run's own limits and the money, but not
    /// above the highest price of NativeOrderRules::money_at_call. Never asked at the call that sends an
    /// order or in inspect_current_execution. Refuse records HostPrecommit. C: on_precommit.
    virtual NativePrecommitVerdict validate_execution_precommit(
            const NativePrecommitView&) const {
        return NativePrecommitVerdict::Admit;
    }

    /// A liquidation of the account's own that filled, directly behind its
    /// on_native_applied and with the same cursor. The event tells what the
    /// sale leaves behind, at the price of the sale: the equity, the margin
    /// that has to cover the rest, the position and its liquidation price.
    /// This notice cannot change the order, its size or its id. Throwing
    /// latches CallbackException, as in on_native_applied.
    /// C spelling: pf_native_callbacks_v1::on_margin_call.
    virtual void on_native_margin_call(const native_order::MarginCallEvent&) {}

    /// Called once per FromOwnerFill leg before the ArmedEvent is built.
    /// `kernel_level` is what the request stores if the host returns nullopt.
    /// For example, on a 0.25 tick a sell limit at 100 + 0.1 is 100.1 with Raw
    /// and 100.25 with Directional. The ArmedEvent, the working request and the
    /// match read that one level.
    ///
    /// Returning nullopt stores fill + offset after the anchor's rounding, and a
    /// returned price is stored as supplied. Each can be any finite number, below zero
    /// too. A leg whose level is no finite number ends alone, and the run goes on.
    virtual std::optional<double> resolve_anchored_level(
            const NativeAnchoredLevelView&) const {
        return std::nullopt;
    }

    /// RULING A48 — the ONE generic per-lot excursion capability. A host that
    /// returns true here takes ownership of every open lot's favorable/adverse
    /// excursion: the consumer stops sampling excursion at matched trigger
    /// prices and the closing row takes both magnitudes from
    /// closed_lot_excursion(). Facts in, magnitudes out; nothing about the
    /// host's price model crosses the boundary in either direction.
    virtual bool owns_lot_excursions() const noexcept { return false; }
    /// The per-lot excursion a host owns, consulted for every closing row once
    /// owns_lot_excursions() answers true. Returning the declined value gives that row
    /// the kernel's own zero magnitudes, because nothing was sampled for it — the
    /// consumer stops sampling at matched trigger prices for the whole run as soon as
    /// ownership is declared. C spelling: pf_native_callbacks_v1::on_lot_excursion,
    /// where installing the hook IS declaring ownership.
    virtual ClosedLotExcursion closed_lot_excursion(
            const ClosedLotExcursionFacts&) const {
        return {};
    }

    /// declare_native_bar_open_hook(false): on_native_bar_open does nothing, so
    /// the kernel does not call it, as for a host without its own version. It keeps
    /// every effect of the call's boundary that is its own -- the decision context,
    /// the point's epoch, the complete bar at the point's instant, the abort check and
    /// the drain of the applied notifications -- so the run is the run of a host whose
    /// hook is empty. C spelling: a pf_native_callbacks_v1 without on_bar_open.
    void declare_native_bar_open_hook(bool implemented);
    /// declare_native_tick_hook(false): on_native_tick does nothing, so the kernel
    /// does not call it, and the run is the run of a host whose hook is empty. C
    /// spelling: a pf_native_callbacks_v1 without on_tick declares it.
    void declare_native_tick_hook(bool implemented);
    /// Declare false to use default admission without calling
    /// validate_execution_precommit, as for a host without its own version. Only a
    /// host that owns lot excursions still needs the settlement preview. The default
    /// is true, and a declaration stands across runs until the host changes it.
    void declare_native_precommit_hook(bool implemented);

    /// The bar so far, folded from the path points this script bar has
    /// already consumed: open of its first point, running high/low, close at
    /// the last point consumed. A discrete point — the open of the bar or of a
    /// sub-bar, a distribution sample, an observed print — is folded before
    /// its callbacks run, so there the bar closes at the cursor. A fill inside
    /// a segment (a trigger crossed between two path points) comes before the
    /// walk reaches the segment's destination: on_native_applied and its OrderFill
    /// read a bar that still ends at the segment's origin, without the fill price.
    /// It never runs ahead of the cursor. Volume is the activity actually
    /// consumed so far — the completed lower-timeframe sub-bars of an intrabar
    /// path, or the prints of an observed stream — and stays 0 for a modeled
    /// path with no intrabar volume of its own. Valid in the bar-open, applied,
    /// tick, sub-bar and recalculation callbacks; nullopt outside a path walk,
    /// including in the bar's own close calculation, where the host already
    /// holds the complete bar.
    std::optional<Bar> current_partial_bar() const;
    /// How many recalculations the kernel has driven this run, and how many it
    /// suppressed because a point had already spent its
    /// max_recalculations_per_point budget. Observation only.
    std::uint64_t native_recalculation_count() const;
    /// How many recalculations max_recalculations_per_point dropped at their matching
    /// point. The executions themselves were still applied and still delivered to
    /// on_native_applied; only the calculation they would have driven was skipped. C
    /// spelling: strategy_native_recalculations_v1, beside the driven count.
    std::uint64_t native_recalculations_skipped() const;

    /// The active callback's quote and calendar-derived decision context, as an owning
    /// value. nullopt outside a decision point. C spelling:
    /// pf_native_decision_v1::price / ::quote_kind, on every callback.
    std::optional<NativeCurrentPointView> current_execution_point() const;
    /// Where one live trail's own trigger has reached: activated, the running best,
    /// the current level and the ordinal it activated at. It says what the trail has seen
    /// at the moment it is asked. nullopt when the handle is not a live trail. C spelling:
    /// strategy_native_trail_state_v1, with PF_NATIVE_ABSENT for the empty. Pinned by
    /// tests/test_native_trail_state_l5k.cpp.
    std::optional<NativeTrailState> trail_state(
        const native_order::RequestHandle& target) const;
    /// A read-only preview of a current execution: the settlement readiness, any typed
    /// refusal or terms outcome, and the ordered closed-row P&L for an Applied-ready
    /// command. It is never an apply token — execute_current revalidates, and editing
    /// the preview cannot authorize or alter a fill. It is not yet available from C:
    /// strategy_native_execute_current_v1 applies the command, so it is no preview.
    NativeCurrentExecutionPreview inspect_current_execution(const NativeCurrentExecution&) const;
    /// As above, with profits borrowed for the callback instead of copied
    /// into the result vector. The callback never receives an apply token.
    NativeCurrentExecutionPreview visit_current_execution_profits(const NativeCurrentExecution&,
        void* context, void (*visit)(void*, const double*, std::size_t)) const;
    /// Consume, synchronously, a request accepted or replaced in this very callback.
    /// Answers a refusal or the applied outcome; applied effects and relationship
    /// drains are visible before the call returns. Only the named target is consumed.
    /// C spelling: strategy_native_execute_current_v1.
    NativeCurrentExecutionResult execute_current(const NativeCurrentExecution&);

    /// Activate only the named pending stop-limit when its stop is reached by
    /// the current quote. nullopt means activated or already live; a refusal
    /// changes nothing. Does not execute the limit or evaluate other requests.
    std::optional<NativeCurrentRefusal> activate_current_stop_limit(
        const native_order::RequestHandle& target);

    /// Append one kernel-owned equity point and fold the run's extremes here,
    /// and let the position held now count for the largest position: in such a
    /// run the marks alone do, and a size held only between two of them does not,
    /// unless the run has NativeRunSpec::report_every_look.
    /// Returns true only in a running KernelRecordedAtHostMarks run; false
    /// changes nothing. Call at the desired mark inside a native callback.
    /// This is reporting only: it does not book cash or place an order. A
    /// host that records per-point broker hashes still owns those hash rows.
    /// C spelling: strategy_native_mark_report_point_v1.
    bool mark_native_report_point(int64_t report_ts);

    /// The latest completed bucket delivered for a declared subscription, or
    /// nullopt before its first delivery / for an unknown index. Legal inside
    /// every native callback, including on_native_timeframe_bar itself. A
    /// gaps = true series answers nullopt again on every input bar it
    /// delivered nothing on.
    std::optional<Bar> native_series_bar(std::size_t subscription) const;

    /// Declare this run's higher-timeframe series from inside
    /// on_native_run_begin, for a host whose series are known only to its own
    /// begin-time registration. The list REPLACES the staged spec's
    /// `subscriptions`, and the kernel registers from the staged spec after
    /// this callback returns, so a host's own registration cannot erase the
    /// kernel's and the run's continuation identity folds what actually ran.
    /// Legal only inside on_native_run_begin: anywhere else, and for a list
    /// this run's input timeframe would refuse (the same validation
    /// configure_native applies), it stages nothing, changes nothing and
    /// answers false. Not virtual: the host calls the kernel here, never the
    /// other way round.
    ///
    /// The bool cannot tell those two refusals apart:
    /// declare_timeframe_subscriptions_result below answers the same call by
    /// name and this spelling is exactly `... .status == Applied`.
    bool declare_timeframe_subscriptions(
        std::vector<NativeTimeframeSubscription> subscriptions);
    /// The same call, answered the way configure_native answers the identical
    /// validation: Applied, or Failed with the first error field
    /// validate_native_timeframe_subscriptions found. A call made outside
    /// on_native_run_begin -- or on a host that has already failed -- judged
    /// no list at all and is NativeRunSpecError::WrongPhase at
    /// NativeRunSpecField::None. Same commands, same staging, same
    /// refusals as the bool spelling above.
    NativeSetupResult declare_timeframe_subscriptions_result(
        std::vector<NativeTimeframeSubscription> subscriptions);

    /// The same begin-time hook for NativeRunSpec::auxiliary_feed: the feed
    /// REPLACES the staged spec's own (nullopt withdraws it), and the kernel
    /// registers from the staged spec after on_native_run_begin returns. It is
    /// judged together with the series staged at that moment, so a host that
    /// names both here declares the feed first and its AuxiliaryFeed series
    /// second. Legal only inside on_native_run_begin: anywhere else, for a
    /// feed this run's input timeframe would refuse, and for one that would
    /// leave a staged AuxiliaryFeed series without its bars, it changes
    /// nothing and answers false. Not virtual.
    ///
    /// Three refusals, one bit: declare_auxiliary_feed_result below answers
    /// the same call by name, and this spelling is `... .status == Applied`.
    bool declare_auxiliary_feed(std::optional<NativeAuxiliaryFeed> feed);
    /// The same call, answered the way configure_native answers the identical
    /// validation: Applied, or Failed with the first error field the judged
    /// feed-and-series pair produced (AuxiliaryFeedNotFinerThanInput for a
    /// feed the input refuses, SubscriptionWithoutAuxiliaryFeed for a
    /// withdrawal that would strand a staged series). Outside
    /// on_native_run_begin nothing was judged: WrongPhase at
    /// NativeRunSpecField::None.
    NativeSetupResult declare_auxiliary_feed_result(std::optional<NativeAuxiliaryFeed> feed);

    /// A realtime stream's later bars of its declared auxiliary feed. They
    /// join the feed behind every bar it holds and ride on the next accepted
    /// input whose period they opened before — the routing rule a batch of the
    /// same bars applies. Legal between stream inputs on a Realtime run that
    /// declared a feed. Refused by name, changing nothing and without failing
    /// the host: bars out of order or not after the feed's last bar, a bar
    /// with invalid OHLCV, and a bar that opened inside an input period
    /// already accepted (its slice is closed; no batch could build that
    /// series). Calling it from inside a callback is the contract failure
    /// every reentrant stream input is.
    ///
    /// "By name" is what append_auxiliary_bars_result below answers; this
    /// spelling is its `status == NativeSetupStatus::Applied` and carries none
    /// of the names.
    bool append_auxiliary_bars(const Bar* bars, std::size_t n);
    /// The same call, answering NativeAuxiliaryAppendError and the bar of this
    /// call it stopped on. Same commands, same appended bars, same latched
    /// Contract failure for a reentrant call; last_error() stays the
    /// presentation text beside it.
    NativeAuxiliaryAppendResult append_auxiliary_bars_result(const Bar* bars, std::size_t n);

    /// Copies the candidate spec, normalizes it and stages it
    /// atomically: Unconfigured or a Completed run with a larger run number becomes
    /// Ready, and a refusal is Failed with no partial apply. Calling it again while
    /// Ready is a Contract failure — use a new host to change unconsumed setup. C spelling:
    /// strategy_configure_native_v1 / _ext_v1, typed refusal _ext_result_v1.
    NativeSetupResult configure_native(const NativeRunSpec& spec);
    /// Share the run input instead of copying it. The engine has exclusive
    /// write access (normalization and begin declarations) until replacement
    /// or destruction. Do not share a mutable spec between active hosts.
    NativeSetupResult configure_native_shared(std::shared_ptr<NativeRunSpec> spec);
    /// Stage the run's immutable FX epoch, legal only while Ready. Parallel
    /// timestamp/rate arrays of equal length, strictly increasing timestamps, finite
    /// positive rates; an empty curve clears it and restores the scalar account_fx
    /// fallback. Refused with WrongPhase once the run is Running. C spelling:
    /// strategy_configure_native_fx_curve_v1, typed refusal _fx_curve_ext_v1.
    NativeFxCurveSetupResult configure_native_fx_curve(const NativeFxCurve& curve);
    /// Borrow the input for validation and copy it directly into the ready spec's curve.
    NativeFxCurveSetupResult configure_native_fx_pairs(const std::int64_t*, const double*, std::size_t);
    /// The whole run state as one owning read. The only observation of the lifecycle
    /// and of the durable failure; last_error() is presentation text beside it. C
    /// spelling: strategy_native_state_v1.
    NativeStateView native_state() const;

    /// Accept one complete request. Answers Accepted with a timeline ordinal and a RequestHandle, or
    /// Rejected with a rejection ordinal and a reason. Acceptance is not a fill: no lot and no fee
    /// moves here. Legal from a native callback in Batch/Warmup/Realtime, or between realtime inputs
    /// on the same thread. C spelling: strategy_native_submit_v1.
    native_order::SubmitResult submit(const native_order::Request& request);
    /// Replace one live request: validate first, then retire that incarnation and
    /// birth a successor with a new handle, a new priority and a predecessor link. A
    /// ReplaceRejected leaves the target live; a same-run absent, replaced or terminal
    /// handle is NotWorking, a foreign or malformed one InvalidHandle. Every outcome
    /// is an event, and no outcome moves a lot. C spelling:
    /// strategy_native_replace_v1.
    native_order::ReplaceResult replace(const native_order::RequestHandle& target,
                                        const native_order::Request& request);
    /// The deliberately narrow market-default convenience: the same acceptance path as
    /// submit, but it REFUSES a nondefault trigger, capacity, owner or group rather
    /// than dropping it. No C spelling, by design — the same request is
    /// strategy_native_submit_v1 with PF_NATIVE_TRIGGER_MARKET and a zero-filled
    /// struct.
    native_order::SubmitResult submit_market(const native_order::Request& request);
    /// The same market-default convenience for a replace; see submit_market.
    native_order::ReplaceResult replace_market(const native_order::RequestHandle& target,
                                               const native_order::Request& request);
    /// Replace with options. retain_trigger_state carries the predecessor's live trigger
    /// state — what trail_state tells at the call, an already active stop — into the successor,
    /// also when that names another start or another owner; a plain replace starts anew.
    /// Both must hold the same trigger alternative, and a retained best must still
    /// produce a representable level; otherwise the replacement is rejected and the
    /// predecessor stays live. keep_handle re-prices the request in place: the
    /// answer's successor is the target itself, its waiting children and roster
    /// entries stay, and it ranks as the newest request, where a successor would.
    /// keep_binding only spares a close the CloseBound event while the book still has its
    /// binding: with or without it, the successor meets its lots at its own first turn.
    /// No C spelling: the C replace takes no options.
    native_order::ReplaceResult replace(const native_order::RequestHandle& target,
                                        const native_order::Request& request,
                                        native_order::ReplaceOptions options);
    /// Give one live limit or stop another price and leave all else of it as it is: its
    /// handle, the lots it closes, its group, what is left of it, and the requests that wait
    /// for it. So the stop of an entry that has traded can follow the market. Like every
    /// replace it is a call of its own, with a ReplacedEvent, whose two definitions share the
    /// handle, and it ranks as the newest request, where 1.16.0's replace put it. It is as old
    /// as that call: on ticks a price that the notice of a fill gives meets the next print
    /// first, as a request that is sent there. The answer's successor is the target itself.
    /// Any finite price is taken as written, below zero too.
    /// ReplaceRejected with InvalidTrigger leaves the request as it was: the price is no
    /// finite number, or the request has no price of its own. That is a market order, a
    /// stop-limit, a trail, or a child whose level hangs on a fill that has not come yet. A
    /// target that doesn't work any more is NotWorking, a foreign or malformed one
    /// InvalidHandle, and the event names no request then, as after a cancel. C spelling:
    /// strategy_native_reprice_v1.
    native_order::ReplaceResult reprice(const native_order::RequestHandle& target, double price);
    /// Cancel one live request by handle. A live request becomes Cancelled; a same-run
    /// absent, replaced or already terminal handle is NotWorking; a foreign or
    /// malformed handle is InvalidHandle. Every outcome is an event. C spelling:
    /// strategy_native_cancel_v1.
    native_order::CancelResult cancel(const native_order::RequestHandle& target);
    /// Working-book snapshot and bulk cancellation. cancel_all returns how many requests left the
    /// book (one CancelledEvent each, dependants included); cancel_where cancels the live requests
    /// carrying that comment and returns how many of them it cancelled. A cancel or a replace
    /// names one order: the other members of its group keep working. A front end can have orders
    /// in the same queue. They are listed too, one row for each price that works, and a cancel
    /// reaches them like the requests.
    ///
    /// The second form chooses which identity field the text is compared
    /// against: NativeRequestField::Comment is the one-argument form, and
    /// NativeRequestField::Label addresses the requests by their label, the
    /// one-call equivalent of cancelling every order a host issued under its
    /// own id. Neither form indexes anything: both walk the live book once,
    /// like cancel_all, so a label may be reused, replaced or left empty
    /// without any bookkeeping to keep in step. Text that matches nothing is
    /// not a command.
    std::vector<NativeWorkingRequest> native_working_requests() const;
    /// Live-order reads, owning accessor's visibility; spilled rows may allocate and do scratch I/O.
    /// Callbacks may read or write their own scratch store, but issue no host
    /// commands. False returns cancelled, even for the last row.
    detail::ScratchStatus visit_native_working_requests(void*, bool (*)(void*, const NativeWorkingRequest&)) const;
    void native_visit_working_requests(void*, void (*)(void*, const NativeWorkingRequest&)) const;
    std::optional<NativeWorkingRequest> native_working_request(
        const native_order::RequestHandle&) const;
    /// Withdraw every live request, dependants of a cancelled owner included, and
    /// answer how many left the book. One CancelledEvent per request. C spelling:
    /// strategy_native_cancel_all_v1.
    std::size_t cancel_all();
    /// Withdraw the live requests carrying this comment and count those cancelled.
    /// A cancel or a replace names one order: the other members of its group
    /// keep working.
    /// An unknown comment is not a command. The comment is free host text the
    /// kernel only copies and compares; this walks the live book once, as cancel_all does.
    std::size_t cancel_where(std::string_view comment);
    /// The same predicate over either identity text. NativeRequestField::Label
    /// addresses requests by Request::label — the one call that withdraws every live
    /// request a host issued under one of its own order ids. "" is the text a request
    /// carrying no such field matches. C spelling:
    /// strategy_native_cancel_where_v1(host, text, PF_NATIVE_FIELD_LABEL).
    std::size_t cancel_where(std::string_view text, NativeRequestField field);
    /// Open a roster a later close can bind to. The handle is what a
    /// native_order::BindCohort owner names. C spelling:
    /// strategy_native_cohort_open_v1.
    native_order::CohortHandle cohort_open();
    /// Enroll one accepted opening's handle in a roster. C spelling:
    /// strategy_native_cohort_add_v1.
    void cohort_add(native_order::CohortHandle cohort, native_order::RequestHandle origin);
    /// Take one opening back off a roster. C spelling:
    /// strategy_native_cohort_remove_v1.
    void cohort_remove(native_order::CohortHandle cohort, native_order::RequestHandle origin);

    /// The book as one aggregate, copied out. C spelling:
    /// strategy_native_position_v1.
    NativePhysicalPosition physical_position() const;
    /// The book lot by lot, oldest first, marked at `mark`: one NativeOpenLot
    /// per physical lot (physical_position().lot_count rows), copied at query
    /// time. Legal wherever physical_position() is; observation only, it
    /// moves no fill, no hash and no row.
    std::vector<NativeOpenLot> native_open_lots(double mark) const;
    detail::ScratchStatus visit_native_open_lots(double mark, void*, bool (*)(void*, const NativeOpenLotView&)) const;
    void native_visit_open_lots(double mark, void*, void (*)(void*, const NativeOpenLotView&)) const;
    detail::ScratchStatus visit_native_open_lot_values(void*, bool (*)(void*, std::uint64_t, double, double)) const;
    /// The account's equity marked at this price: the realized balance plus the rows of
    /// native_open_lots(mark). With ten_digit_money the last digits can differ from that
    /// sum. It moves nothing. C spelling: strategy_native_marked_equity_v1.
    double native_marked_equity(double mark) const;
    /// The units a kernel-sized intent resolves to under this run's spec at a
    /// sizing price, a marked equity and an account FX rate -- as a pure query.
    /// With reserve_percent_fee set, a percent fee is kept back from the money
    /// before the grid policy. The kernel sizes with this same function, so a
    /// host can read the units here before placing an order.
    /// nullopt when the run is not configured or the basis is
    /// unresolvable at those inputs (non-positive money or denominator, a
    /// below-one-step quotient under SnapToGrid). Observation only: it moves
    /// nothing and freezes nothing.
    std::optional<double> native_sized_units(const native_order::Sized& sized, double price,
                                             double equity, double fx) const;
    /// The price at which the marked equity falls below the run's maintenance
    /// requirement for the live position's side. nullopt when the run declares
    /// no margin model, the side has no maintenance fraction, the book is flat,
    /// or no finite price solves the breach (a long at full maintenance).
    std::optional<double> native_liquidation_price() const;
    /// Whether the configured run's script bars are buckets the kernel gathers
    /// from its input bars -- native_calendar::pairing_aggregates of the
    /// pairing it resolved for the spec's input and script timeframes -- rather
    /// than the input bars themselves. False for a chart-timeframe run
    /// (the same timeframe twice), an undetected timeframe, or no configured spec.
    bool native_aggregates_input_bars() const;
    /// The run's generic risk ledger. Every field is its zero for a run that
    /// declares no NativeRunSpec::risk; observation only, it moves nothing.
    NativeRiskState native_risk_state() const;
    /// Owning snapshots copied at query time. Later commands/reset do not
    /// invalidate already returned values. The rows are what the run's
    /// NativeRunSpec::event_retention keeps: under Window the command events
    /// the host has not yet acknowledged, and no driver point or account row;
    /// a read from below native_event_window_start() starts there.
    /// After release_run_results(), new reads throw a coded std::logic_error
    /// (engine_invariant). Returned snapshots retain their own data.
    std::vector<NativeMarketEvent> native_events(uint64_t after_ordinal) const;
    /// Order commands in call order, including placements reported by the
    /// host. Use this view's ordinals for both reads and acknowledgements.
    /// Once this view has acknowledged, no row above its mark goes, whatever
    /// the host acknowledges. Before that, check this view's window start.
    std::vector<NativeMarketEvent> native_order_events(uint64_t after_ordinal) const;
    uint64_t native_order_event_window_start() const;
    void native_acknowledge_order_events(uint64_t through_ordinal);
    /// Merge the retained streams in native_events order, borrowing one row
    /// per callback. False stops before advancing that row's cursor.
    bool native_visit_events(uint64_t after_ordinal, void* context,
                             bool (*visit)(void*, const NativeMarketEvent&)) const;
    /// The host has read every event through `through_ordinal` (the bounded event journal).
    /// Under NativeEventRetention::Window the kernel drops the acknowledged
    /// command events at the next script-bar boundary -- never one its own live
    /// state still reads -- and keeps every event above the acknowledgement for
    /// a later read. The first call also marks the host as one that polls:
    /// until a host acknowledges, the kernel treats it as served by its
    /// callbacks alone and closes its window at every script-bar end, so a
    /// polling host acknowledges at its run begin (0 is legal: "nothing read
    /// yet"). An acknowledgement is never lowered by a later, smaller one; one
    /// above the event high water acknowledges the high water, never events
    /// that have not happened; and before a run begins, or once it has ended,
    /// it records nothing (the next begin starts a new journal). Full and
    /// Commands keep the whole journal whatever is acknowledged. C spelling:
    /// strategy_native_acknowledge_events_v1.
    void native_acknowledge_events(uint64_t through_ordinal);
    /// The oldest ordinal a read can still return: every command event at or
    /// above it is retained, and native_events(after) for an `after` below it
    /// starts here, the events before it having been dropped by the window.
    /// 1 while nothing was dropped, which is every run under Full or Commands.
    /// C spelling: strategy_native_event_window_v1.
    uint64_t native_event_window_start() const;
    /// How many events of `kind` this run produced that the window let go
    /// unread: the explicit signal of a read that fell behind. Command: the
    /// commands retired while the host had acknowledged nothing (a host that
    /// acknowledges at its run begin, even 0, loses none). Driver / Account:
    /// every driver point / account row the run's retention does not keep
    /// (Window keeps neither, Commands keeps account rows), acknowledged or
    /// not. 0 for every kind under Full. Reset at each begin.
    /// C spelling: strategy_native_events_dropped_v1.
    uint64_t native_events_dropped(NativeEventKind kind) const;
    /// The run's monotonic decision floor in epoch milliseconds — the same value
    /// NativeStateView::decision_floor_ms carries. Every request's birth is compared
    /// against this floor, not against a later lowered clock, and a refused preflight
    /// does not raise it. C spelling: pf_native_state_v1::decision_floor_ms.
    int64_t native_decision_floor() const;
    /// The highest run_number this host has consumed. It lives OUTSIDE per-run reset,
    /// so a later run on the same host needs a strictly larger number; a fresh host
    /// reads 0 and may therefore replay the same logical run. C spelling:
    /// pf_native_state_v1::consumed_high_water.
    uint64_t native_consumed_high_water() const;
    /// The consumer's continuation identity: what a stream resumes against. It folds
    /// the run's resolved timezone identity by its content — the kind, the effective
    /// definition and a digest of the zone resources actually read — and not by where
    /// they live, so two hosts carrying the same tzdata release answer the same value
    /// for the same spec over the same bars (the timezone-content identity change). A tzdata update that
    /// rewrites the zone's rules moves it, which is why it is still not a source
    /// constant: pin `native_run_spec_digest(spec)` for that, and compare continuation
    /// values between runs. C spelling:
    /// strategy_native_continuation_hash_v1.
    uint64_t native_continuation_hash() const;
    /// Phase-independent digest over the ordered orders and fills only (no run
    /// phase or completion tag), for comparing a stream run against a batch
    /// replay over the same bars. The phase-folding native_continuation_hash()
    /// above stays unchanged.
    uint64_t native_order_fill_digest() const;
    /// The closed rows (the engine's trades_) are part of broker_state_hash(), folded
    /// once each through a running digest (pineforge-broker-state/v22). A row is final
    /// once the applied notification of the execution that booked it has returned; a
    /// host may amend it until then. A host that amends or reorders a final row names
    /// the first row it changed here, before the next hash read, and the kernel folds
    /// the rows from there again. Debug builds re-fold every digested row at a run's end
    /// and abort if one changed unannounced.
    /// Another profit, named or not, changes the report, which adds up its rows. The
    /// account keeps what its fills have booked, and net_profit() reads that.
    void native_closed_rows_amended(std::size_t first_row);

    // The consumer is the kernel's own execution authority, so this
    // friendship is also the access path for the request.security feed
    // machinery a native higher-timeframe subscription drives:
    // register_security_eval, prepare_native_security_feeds and
    // feed_security_eval_state stay protected members of this class and are
    // still out of reach of host code, while the consumer calls them at
    // begin and from its accepted-input path.
    friend class NativeExecutionConsumer;

protected:
    // broker_state_hash() folds the continuation the kernel latched at the
    // run's last script report point (NativeReportPolicy::KernelRecorded), so a
    // finished run answers its last per-bar row's value, recording on or off.
    // Before the first point, and under a policy whose host owns the report
    // cadence, it folds the live continuation.
    virtual std::uint64_t broker_state_hash_projection() const;

    /// Once after the fills at a print and their applied hooks, before the
    /// next price. A level met on the way between two halts is a print of
    /// its own here. Commands and execute_current are legal:
    /// their fills still report through on_native_applied but do not end
    /// this print a second time.
    virtual void on_native_print_end(const NativeDecisionContext&) {}

    /// What is a price mark of the stream's feed for this host? Asked once in each stream, when
    /// its warmup is over.
    virtual NativeStreamMarks native_stream_marks() { return NativeStreamMarks::Ignored; }
    /// The bar that a stream leaves open, once in stream_end. Only a host that takes marks gets
    /// it: it has followed the prices up to the last mark, and the rest is here. No calculation
    /// follows.
    virtual void finish_stream_prices(const Bar&) {}

    // From here on: what a host does with its parts.
    //
    // The terminal range-end row source rebuilds rows through the engine's
    // non-mutating close builder and reads the live lots.
    friend class OpenReportRowSource;
    IExecutionConsumer& execution_consumer();
    const IExecutionConsumer& execution_consumer() const;
    // The host's own durable state, folded last into broker_state_hash():
    // called exactly once per hash, after the kernel's generic broker state.
    // A host whose next decision depends on state the kernel does not own — a
    // regime, a counter, a model — overrides this and folds it, under its own
    // domain tag, so a replay that diverges there diverges in the hash. The
    // override replaces the default; call NativeStrategyHost::hash_host_extension
    // first to keep the default's bytes and append to them. A host that
    // overrides nothing folds exactly what it always folded: the default
    // forwards to the deprecated spelling below, whose default is the
    // "source:none" marker.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    virtual void hash_host_extension(BrokerStateHashSink&) const;
    // Deprecated spelling of hash_host_extension, named by the source layer
    // before a bare host could extend the fold. Still folded when it is the
    // only one overridden, so an existing subclass compiles and hashes
    // unchanged; the kernel itself calls hash_host_extension only.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    virtual void hash_source_extension(BrokerStateHashSink&) const;
    std::uint64_t broker_state_hash_from_execution_hash(std::uint64_t) const;
    void prepare_recorded_hash();

    void begin_metrics_streaming_v1(bool admitted_shape);
    void sync_metrics_streaming_held_v1() const;
    void finish_metrics_streaming_v1(
        metrics::MetricsRatioCurveV1, pf_equity_stats_t* = nullptr) const;
    template<class Source>
    void observe_metrics_curve_v1(const Source& curve, std::int64_t count,
                                  pf_equity_stats_t* equity = nullptr) const {
        finish_metrics_streaming_v1(
            {const_cast<Source*>(&curve), count,
             [](void* context, std::int64_t index) {
                 return (*static_cast<const Source*>(context))[index];
             }}, equity);
    }

public:
    // Separate equity-mode helper; set_report_mode_v1 does not call it. The envelope owner must
    // first establish replay/presentation eligibility and all OTHER sequence
    // policies. This helper alone does not advertise a complete mode provider.
    // Status values follow the versioned contract: accepted=0, invalid=-1,
    // busy=-3, conflict=-4, replay unavailable=-5 (SUMMARY_ONLY with a
    // registered execution observer). A refusal preserves the pending mode.
    // Configuration takes effect at the next run begin.
    int set_equity_report_mode(ReportMode mode);
    std::int64_t equity_logical_point_count() const;
    pf_equity_point_t recorded_equity_point(std::size_t index) const;
    void replace_equity_point(std::size_t index, const pf_equity_point_t& point);

protected:
    // The entry-side declaration of the excursion capability
    // (lot_excursion_hook_): the owner of a lot's
    // excursion names where the lot's opening fill sits on its entry bar, and
    // the kernel derives the two entry-bar mask flags of every lot booked
    // under `entry_incarnation` from the bar's path, walked in the leg order
    // the run declares (NativeRunSpec::path_order, the order the matcher
    // walks).  A fill the path never reaches leaves that lot's flags as they
    // were.  The flags are durable lot state: they are folded into the run
    // hash and handed back to the owner on the closing row's
    // ClosedLotExcursionFacts.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void declare_opened_lot_entry_bar_mask(uint64_t entry_incarnation,
                                           const Bar& entry_bar,
                                           OpenedLotFillPoint fill_point);
    // Questions about the present book. None places an order or changes the
    // account: a program trades through submit() and execute_current(). The
    // machine that holds the lots picks them, as for an order. The answer is
    // the order's: a question counts its size in the unit that the book would
    // take for this order, and leaves the book as it is. A size that no unit
    // counts is UnrepresentableQuantity, but a close takes what is held,
    // however much it names. Before the first run nothing is held.
    execution::SettlementInspection inspect_native_settlement(
        const execution::Action& action, const execution::Fill& fill) const;
    // Synchronous selected-close extensions. Book preserves the original
    // action semantics; OpeningExposure permits only Flatten/Reduce and is
    // revalidated against the current physical book on every call. The notional
    // and the charges convert at the active bar's opening rate.
    execution::SettlementInspection inspect_native_settlement_scoped(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope) const;
    // The same inspection at an explicit account-currency rate: the resulting
    // notional and the quoted charges convert at `fx` and no clock is read.
    // inspect_native_settlement_scoped() is this at the account's current rate.
    execution::SettlementInspection inspect_native_settlement_scoped_at(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope, double fx) const;
    // --- Additive selected close (not a CloseScope overload) ---
    execution::SettlementInspection inspect_native_settlement_selected(
        const execution::Action& action,
        const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection) const;
    // The selected inspection at an explicit account-currency rate, as
    // inspect_native_settlement_scoped_at is the scoped one.
    execution::SettlementInspection inspect_native_settlement_selected_at(
        const execution::Action& action,
        const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection, double fx) const;
    // --- Additive non-applying account/effect projection ---
    execution::AccountEffectProjection project_native_settlement_v1(
        const execution::Action& action,
        const execution::Fill& fill) const;
    // The same projection at an explicit account-currency rate: its rows, its
    // quoted charges, its notional and its marked equity convert at `fx`, and
    // no clock is read. project_native_settlement_v1() is this at the
    // account's current rate.
    execution::AccountEffectProjection project_native_settlement_at(
        const execution::Action& action,
        const execution::Fill& fill, double fx) const;
    execution::AccountEffectProjection project_native_settlement_scoped_v1(
        const execution::Action& action,
        const execution::Fill& fill,
        execution::CloseScope scope) const;
    execution::AccountEffectProjection project_native_settlement_selected_v1(
        const execution::Action& action,
        const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection) const;
    // Opposite-book reversal to an exact signed exposure. Unlike Transact,
    // the opening is not a remainder of transaction units minus held units.
    // These calls only quote the reversal. Submit a native_order::ReverseTo
    // request for execution by the order machine.
    execution::SettlementInspection inspect_native_reversal_v1(
        const execution::ReverseTo& reversal,
        const execution::Fill& fill) const;
    // The reversal inspection at an explicit account-currency rate.
    execution::SettlementInspection inspect_native_reversal_at(
        const execution::ReverseTo& reversal,
        const execution::Fill& fill, double fx) const;
    execution::AccountEffectProjection project_native_reversal_v1(
        const execution::ReverseTo& reversal,
        const execution::Fill& fill) const;
    // Native account value: realized balance plus the marked position minus
    // their remaining paid entry costs, for every fee type. No Pine sizing or
    // end-of-range reporting convention participates in this value.
    double marked_equity(double price) const;
    // The same value at an explicit account-currency rate, and its only
    // implementation: marked_equity(price) is this at the account's current
    // rate, a margin check calls it at the rate of the price it looks at. The
    // account that a run's own queue trades in answers itself.
    double marked_equity_at(double price, double fx) const;

    // A result takes a price on the tick as the account writes that tick, if the
    // account's marks stand on ticks. Any other price goes in as it is.
    double accounting_price(double price) const;
    // The price at which the account sees a print: the print itself where the
    // account has no tick, otherwise the print on the declared tick,
    // independently of price bands.
    double position_mark(double price) const { return mark_step().mark(price); }
    detail::MarkStep mark_step() const;
    double calculation_mark(double chart_price) const;
    double level_on_price_grid(double level) const {
        const auto grid = symbol_grid(syminfo_.mintick, qty_step_);
        const auto prices = grid.prices.grid(grid.tick);
        const double band = internal::PriceGrid::band_points / grid.prices.scale;
        return prices.nearby(level, band * ((1.0 / grid.prices.scale) / prices.step()));
    }
    // --- Commission helper ---
    // PERCENT commission is a % of the order's notional value. The notional
    // (fill_price × qty × pointvalue) is in the symbol's QUOTE currency; the
    // commission a strategy() reports is in ACCOUNT currency, so it needs the
    // same instrument->account conversion as the margin gate below
    // (account_currency_fx_, default 1.0 — no-op for the corpus). Cash-per-
    // order / cash-per-contract are already account-currency-native (a
    // trader configures "$20 per contract" in their own currency), so they
    // are untouched.
    double calc_commission(double fill_price, double qty) const {
        // Only a percentage converts, so only it reads the current rate.
        return calc_commission_at(fill_price, qty,
                                  commission_type_ == CommissionType::PERCENT
                                      ? active_account_currency_fx() : 1.0);
    }
    // calc_commission at an explicit account-currency rate `fx`: what a row
    // that converts at a rate of its own charges. A percentage follows the signed
    // price, as the account books it: a fill below zero is credited.
    double calc_commission_at(double fill_price, double qty, double fx) const {
        return order_action::fill_commission(commission_type_, commission_value_, fill_price,
                                             syminfo_.pointvalue, fx, qty, arithmetic());
    }

    // Quote the entire order before dividing it among the trades.
    double execution_ticket(const execution::Fill& fill, double units, double fx) const;

    // The entry charges of the open position, as its account counts them: the sum
    // that each fill brings.
    double paid_entry_fees() const {
        return open_entry_fee_total_;
    }

    void snapshot_entry_commission(PyramidEntry& pe) const {
        pe.set_entry_commission(order_action::commission_basis(calc_commission(pe.price, pe.qty), pe.qty,
                                                               arithmetic()));
    }

    // Native cash and equity orders convert to units once at the call.
    // The kernel checks those units at placement for both timing tags.
    // The order machine checks maintenance.
    // What a script-visible position accessor reads around a close is decided
    // by NativeCloseExecution, not by a freeze in this class.
    double current_equity() const { return initial_capital_ + net_profit(); }
    // What a price adds the open position to: the closed trades alone, or less the fees
    // of the open lots where the losses hold them. The account counts the same.
    double closed_equity() const {
        return losses_hold_open_fees()
            ? initial_capital_ + closed_profit_sums().net(open_entry_fee_total_) : current_equity();
    }

    // The run's largest rise and drop as parts of the first capital.
    double max_runup_percent() const {
        return (initial_capital_ > 0.0) ? (max_runup_ / initial_capital_) * 100.0 : 0.0;
    }
    double max_drawdown_percent() const {
        return (initial_capital_ > 0.0) ? (max_drawdown_ / initial_capital_) * 100.0 : 0.0;
    }
    double grossprofit_percent() const {
        return (initial_capital_ > 0.0) ? (gross_profit() / initial_capital_) * 100.0 : 0.0;
    }
    double grossloss_percent() const {
        return (initial_capital_ > 0.0) ? (gross_loss() / initial_capital_) * 100.0 : 0.0;
    }
    double open_trades_capital_held() const {
        if (position_side_ == PositionSide::FLAT) return 0.0;
        return std::abs(position_qty_ * position_entry_price_) * syminfo_.pointvalue;
    }

    // The average already weights the booked prices. It need not be on
    // the tick grid. The new mark is the price as the account sees it.
    double position_profit_at(PositionSide side, double average, double qty,
                              double price, double fx) const {
        if (side == PositionSide::FLAT) return 0.0;
        return order_machine::position_profit(average, position_mark(price),
            side == PositionSide::SHORT ? -qty : qty, syminfo_.pointvalue, fx);
    }

    // Gross open profit. Paid entry fees belong to the account, once.
    double open_profit(double current_price) const {
        if (position_side_ == PositionSide::FLAT) return 0.0;
        return open_profit_at(current_price, active_account_currency_fx());
    }
    // open_profit at an explicit account-currency rate `fx`.
    double open_profit_at(double current_price, double fx) const {
        return position_profit_at(position_side_, position_entry_price_, position_qty_,
                                  current_price, fx);
    }

    // What closed_equity() lacks: the open profit, less the entry fees on the
    // remaining units unless the losses hold them.
    double net_open_profit(double gross) const {
        return losses_hold_open_fees() ? gross : gross - open_entry_fee_total_;
    }

    // The report settings the run was started with (NativeRunSpec).
    bool report_every_look() const;
    bool report_entry_fee_when_paid() const;
    // The open part of the report's equity: gross while an entry's fee waits
    // for its close, net where it counts from the moment it is paid.
    double reported_open_profit(double gross) const {
        return report_entry_fee_when_paid() ? net_open_profit(gross) : gross;
    }
    // The report's equity at this open profit. fee_when_paid is the run's
    // NativeRunSpec::report_entry_fee_when_paid. A fee that waits for its close
    // is in neither part, also where the losses hold it.
    double reported_equity(double gross, bool fee_when_paid) const {
        return fee_when_paid ? closed_equity() + net_open_profit(gross) : current_equity() + gross;
    }

    // fee_when_paid is the run's NativeRunSpec::report_entry_fee_when_paid, rate
    // the account's currency for one unit of the symbol's.
    ClosingMark closing_mark(bool fee_when_paid, double rate) const;
    ClosingValue closing_value() const;
    double terminal_open_profit() const;

    void mark_range_end_equity(const pf_equity_point_t& last, report::EquityBasis basis) const {
        // The terminal trade rows are quotes, not settlements.
        if (report_replay_state())
            amend_report_replay_point(last.time_ms, basis, net_open_profit(last.open_profit));
    }

    int32_t intern_trace_name(const std::string& name);

    // Registers one aggregating evaluator: the requested timeframe's buckets
    // built from the run's evaluator input timeframe, passthrough when the
    // two are equal. Publication modes are not the kernel's: a source host
    // keeps its own per-sec_id semantics beside this state and a native
    // subscription's modes are the consumer's delivery rules.
    void register_security_eval(int sec_id, const std::string& requested_tf,
                                const std::string& input_tf);
    // The one path to evaluate_security(): installs the requested context's
    // bar index for the evaluator's TA members (ta::bar_context()) for the
    // duration of the dispatch. `bar_index` is the 0-based index of the
    // requested-context bar being evaluated — the just-completed bucket for a
    // complete evaluation (eval_complete_count - 1), the in-progress bucket
    // for a partial one (eval_complete_count) — so every
    // compute()/recompute() dispatch of one requested bar rewrites the same
    // ring slot, and a conditional window call inside the security expression
    // is addressed exactly like TradingView addresses it.
    void dispatch_security_eval(SecurityEvalState& state, const Bar& bar,
                                bool publish, int64_t bar_index);
    // The generic evaluator step for one input bar: aggregate, take the
    // native bar of a completed bucket where a feed serves the timeframe,
    // and dispatch the completed bucket. Publication at the last contributing
    // input is the consumer's; a source host composes its own step.
    void feed_security_eval_state(SecurityEvalState&, const Bar& input_bar, bool confirmed = false,
                                  std::optional<int64_t> next = std::nullopt);
    // An auxiliary series resolves intervals in the timeframe of its own
    // contributing bars, independently of the primary input's timeframe.
    void feed_security_eval_state(SecurityEvalState& state, const Bar& input_bar,
                                  const std::string& feed_tf, bool confirmed = false,
                                  std::optional<int64_t> next = std::nullopt);
    // A subscription takes both completed prices in order and evaluates
    // each at delivery. A direct feed evaluates them immediately. `keeper`
    // holds what the calendar has answered from one input to the next.
    AggregatedBar aggregate_security_input(SecurityEvalState&, const Bar&,
                                            const std::string& feed_tf, bool confirmed,
                                            std::optional<int64_t> next,
                                            const internal::EarlyOpenings* keeper = nullptr);
    // Whether a requested day, week or month takes in the bar that opens at `at`. A chart within
    // the day gives it the chart bars that open inside the hours, each with all of its inputs. An
    // early or a late one is in no period and doesn't keep one open. The exchange's own weeks and
    // months have such bars on every date (TimeframeAggregator::holds_every_date). A longer chart
    // bar is taken whole. The caller has put the request's calendar in force (TradingCalendarScope).
    bool counts_for_request(const TimeframeAggregator& aggregator, int64_t at) const;
    // The input that tells whether the requested bar goes on behind the one at `at`: `next`, or
    // else the first one that counts of those behind it. `later` gives these one by one.
    std::optional<int64_t> next_for_request(const TimeframeAggregator& aggregator, int64_t at,
                                            std::optional<int64_t> next,
                                            const std::function<std::optional<int64_t>()>& later) const;
    // A request can stand in the expression of another one. That one's bar is the chart bar for it,
    // whether it ends ahead of the run's own chart bar or goes on behind it.
    struct CallingBar {
        native_calendar::Timeframe timeframe;
        int64_t end_ms;
    };
    // `open_is_held`: the caller has seen that the hours hold the opening of
    // the chart bar this input belongs to. `kept`: the request's own answers
    // of the calendar, which the caller has put under the mark of this moment.
    // `calling`: the bar that holds this input there.
    AggregatedBar aggregate_request_input(TimeframeAggregator& aggregator,
        const Bar& bar, const std::string& input, const std::string& target,
        std::optional<int64_t> next, std::optional<int64_t> caller_close,
        bool confirmed, const SessionDates& dates,
        const std::string& timezone, const std::string& session, bool open_is_held = false,
        internal::KeptPeriods* kept = nullptr, const CallingBar* calling = nullptr);
    bool native_fixed_security_clock(const SecurityEvalState&) const;
    std::optional<AggregatedBar> next_native_fixed_security_bar(
        SecurityEvalState&, int64_t horizon_ms, int64_t input_ms = 0,
        std::optional<int64_t> next_input_ms = std::nullopt);

    virtual void configure_security_evaluators() {}
    virtual void evaluate_security(int sec_id, const Bar& bar, bool is_complete) {}
    virtual void clear_security(int sec_id) {}
    // The TA-library ambient settings a host asks for while one requested
    // series is evaluated. The kernel's own step (feed_security_eval_state)
    // asks once for each completed bar it dispatches, just before
    // evaluate_security(), and holds the answer for that evaluation only.
    // Every field asks for nothing by default and the default answer is
    // empty, so a host that does not override this runs exactly as before.
    struct SecurityEvalAmbient {
        // Raise ta::ema_na_warmup_flag() for the evaluation, so a ta::EMA
        // that names no seeding and first computes inside it latches
        // EmaSeeding::SimpleAverage. Raise-only: false leaves the value in
        // force as it is, an enclosing scope's included.
        bool ema_na_warmup = false;
    };
    virtual SecurityEvalAmbient security_eval_ambient(const SecurityEvalState&) const {
        return {};
    }
    void evaluate_security_completion(SecurityEvalState&, const Bar&, int input_count,
                                      SecurityEvalAmbient);

    // What the strategy itself keeps from one calculation to the next, for a run
    // that is saved and loaded whole (pineforge/save/strategy.hpp). Called only
    // between two calculations. False says that the class does not tell; such a
    // run comes back by playing its inputs again.
    virtual bool save_script_state(save::Writer&) const { return false; }
    virtual bool load_script_state(save::Reader&) { return false; }
    // The same for the kind of host that runs the strategy: for a script its orders
    // and all that its language keeps. A load is handed the history of the run again.
    virtual bool save_host_state(save::Writer&) const { return false; }
    virtual bool load_host_state(save::Reader&, const Bar* /*history*/, int /*n*/) { return false; }

    // Measures the equity once, at this price and rate. The report walks the
    // points of the curve by the same step.
    void fold_equity_at(double price, double fx) {
        fold_closing_equity(reported_equity(open_profit_at(price, fx), report_entry_fee_when_paid()));
    }

    int report_equity_month_key(std::int64_t time_ms) const {
        // An out-of-domain no-curve attempt is unpublishable: the monthly
        // fold requests whole-report recovery. Avoid invoking the legacy
        // int month-key expression speculatively on that attempt.
        if (metrics_streaming_.no_curve && !metrics::monthly_replay_time_supported_v1(time_ms))
            return 0;
        return metrics::equity_month_key(time_ms, chart_timezone_);
    }

    // Record one equity point per SCRIPT bar. ``script_bar_ts`` must be the
    // script-bar open timestamp captured BEFORE dispatch — current_bar_.timestamp
    // is overwritten by the magnifier sub-bar walk (engine_run.cpp), which would
    // make the curve differ between magnifier on/off.
    void record_equity_point(int64_t script_bar_ts) {
        record_equity_point(script_bar_ts, closing_value());
    }
    void record_equity_point(int64_t script_bar_ts, ClosingValue close);
    // The point of a calculation that the run's extremes count. As long as its row
    // stays in the list, it waits there until somebody asks for them. Every bar in which
    // the program does something comes past here, so what is seldom lies in functions of
    // its own.
    void record_closing_point(int64_t script_bar_ts, ClosingValue close) {
        if (equity_curve_.owes_ && owes_closing_point(script_bar_ts, close)) return;
        if (!point_is_a_row()) return record_closing_point_by_mode(script_bar_ts, close);
        add_closing_row(script_bar_ts, close);
    }
    void record_closing_point_by_mode(int64_t script_bar_ts, ClosingValue close);
    // The same while the list lacks points of a flat book: true if this one is one more of
    // them. If not, the list has them all from then on.
    [[gnu::cold]] bool owes_closing_point(int64_t script_bar_ts, ClosingValue close) noexcept;
    void add_closing_row(int64_t script_bar_ts, ClosingValue close) {
        // Each row of a report file takes the place of the last one, so it can't wait.
        if (report_sink_state_.writer) fold_closing_equity(close.equity);
        else ++taken_.waiting;
        add_equity_row(script_bar_ts, close);
    }
    // The list lacks nothing here.
    void add_equity_row(int64_t script_bar_ts, ClosingValue close) {
        order_action::count_work(&order_action::TradeWork::curve_rows);
        auto& row = report_sink_state_.writer ? release_equity_row()
                                              : equity_curve_.points_.emplace_back();
        report_sink_state_.selected_released_extremes[2] = close.equity;
        row.time_ms = script_bar_ts;
        row.equity = close.equity;
        row.open_profit = close.open;
        metrics_streaming_.receipt_final = false;
        if (position_side_ != PositionSide::FLAT) ++bars_in_market_;
    }
    // How many of the next points are one row each and nothing else while no order
    // fills. add_equity_row_at makes such a point out of the bar's close and one mark
    // for all of them, and asks neither the book nor the driver. A table of rates has
    // no such points, unless the caller knows that the rate stands for them all. A
    // report file takes any number of them. A write can fail there, at the same point
    // as ever.
    std::size_t equity_rows_left(bool rate_stands = false) const {
        if (!point_is_a_row() || !(rate_stands || account_currency_fx_timestamps_.empty())) return 0;
        return report_sink_state_.writer ? std::numeric_limits<std::size_t>::max()
                                         : equity_curve_.capacity() - equity_curve_.size();
    }
    void add_equity_row_at(int64_t script_bar_ts, double bar_close, const ClosingMark& mark) {
        const auto close = mark.at(bar_close);
        if (equity_curve_.owes_ && owes_closing_point(script_bar_ts, close)) return;
        add_closing_row(script_bar_ts, close);
    }
    // The same for so many bars at once, with `length` from one to the next, or 0 where that
    // isn't the same. The list has room for their points, and bars_in_market_ has counted
    // each at its time. With a flat book it does without them for now.
    void add_equity_rows(const Bar* bars, std::size_t count, int64_t length, ClosingMark mark) noexcept;
    [[gnu::noinline]] void record_equity_point_by_mode(int64_t script_bar_ts, ClosingValue close) {
        // M05/M06 may have edited the preceding held slot since its append.
        // Consume that edit BEFORE either storage path releases the point.
        if (metrics_streaming_.fold) sync_metrics_streaming_held_v1();
        const bool summary = active_equity_report_mode_ == ReportMode::SUMMARY_ONLY
            || metrics_streaming_.no_curve;
        // Only a sink's writer has a prior point to release.
        if (summary || !report_sink_state_.writer ? equity_curve_.empty() : prepare_equity_point())
            first_bar_open_ = current_bar_.open;
        const auto p = sample_equity_point(script_bar_ts, close);
        if (summary) {
            if (!equity_curve_.empty()) {
                // The point's month stands as long as its time does.
                const auto& held = equity_curve_.back();
                const auto* kept = summary_equity_fold_.held_point();
                summary_equity_fold_.replace_last(held, kept && kept->time_ms == held.time_ms
                    ? summary_equity_fold_.held_month_key() : report_equity_month_key(held.time_ms));
            }
            summary_equity_fold_.fold(
                p, report_equity_month_key(p.time_ms),
                true, position_side_ != PositionSide::FLAT);
            if (equity_curve_.empty()) equity_curve_.points_.push_back(p);
            else equity_curve_.points_.back() = p;
            summary_equity_snapshot_valid_ = summary_equity_ratios_ready_ = false;
            summary_equity_ratios_.reset();
        } else {
            store_equity_point(p);
        }
        if (metrics_streaming_.fold) {
            metrics_streaming_.fold->append(
                p, report_equity_month_key(p.time_ms));
            ++metrics_streaming_.points;
            metrics_streaming_.receipt.stop_boundary.completed_marks = metrics_streaming_.points;
            metrics_streaming_.receipt.stop_boundary.kind =
                metrics::MetricsStopBoundaryKindV1::CompletedMark;
        }
        metrics_streaming_.receipt_final = false;
        if (position_side_ != PositionSide::FLAT) ++bars_in_market_;
    }

    // Percent excursions: trade.max_runup / max_drawdown are stored in
    // account currency (× pointvalue, see build_close_trade_with_costs), so the entry
    // cost denominator must be in currency too (entry × qty × pointvalue).
    // pointvalue=1 cancels out and matches the legacy ratio bit-for-bit.
    double closed_trade_max_runup_percent(int idx) const {
        const auto* row = closed_trade_numbers(idx);
        const double cost = row ? row->entry_price * row->qty * syminfo_.pointvalue : 0.0;
        return (cost > 0.0) ? (row->max_runup / cost) * 100.0 : 0.0;
    }
    double closed_trade_max_drawdown_percent(int idx) const {
        const auto* row = closed_trade_numbers(idx);
        const double cost = row ? row->entry_price * row->qty * syminfo_.pointvalue : 0.0;
        return (cost > 0.0) ? (row->max_drawdown / cost) * 100.0 : 0.0;
    }

    // --- Open position trade accessors (strategy.opentrades.*) ---
    double open_trade_profit(int idx) const;
    // The mark of the chart's close, and what a lot of the open position has won at it, less
    // its opening fee.
    struct MarkedLot {
        double mark, profit;
    };
    MarkedLot marked_lot(const PyramidEntry& lot) const;
    double open_trade_profit_percent(int idx) const;
    double open_trade_commission(int idx) const;
    double open_trade_max_drawdown(int idx) const;
    double open_trade_max_drawdown_percent(int idx) const;
    double open_trade_max_runup(int idx) const;
    double open_trade_max_runup_percent(int idx) const;

    struct NativeSettlementStage;
    struct NativeSettlementRows;
    // `unit`: what the units of the stage are counted in.
    void finish_native_settlement_stage(NativeSettlementStage& stage, const execution::Fill& fill,
                                        const order_action::SizeStep& unit) const;
    execution::SettlementInspection inspect_native_settlement_stage(
        const NativeSettlementStage& stage, const execution::Fill& fill) const;
    execution::AccountEffectProjection project_native_settlement_stage(
        const NativeSettlementStage& stage, const execution::Fill& fill) const;
    execution::Result commit_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context);
    void build_native_settlement_close_rows(
        const NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) const;
    execution::Status prepare_native_settlement_commit(
        const NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) const;
    void preflight_native_settlement_effects(
        const NativeSettlementStage& stage, const NativeSettlementRows& rows);
    execution::Result commit_prepared_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows);
    // Lets the size a fill leaves count for the largest position, unless the
    // run takes that at its host's report marks alone.
    void count_filled_position();
    void append_quoted_lot(PyramidEntry lot, double total_qty, double average_price);
    // Opens a new position cycle with `lot` as its only lot: a fresh cycle
    // id, the per-position state reset, and the stream observation recorded.
    // The position has the lot's size, or `total_qty` where it counts in other units.
    void open_quoted_position(PositionSide requested, PyramidEntry lot, double average_price,
                              std::optional<double> total_qty = {});
    // The entry at which the report's buying and holding starts: the last one handed in.
    // Without one it starts at the first open; the kernel itself hands in none.
    void record_first_fill(double price, double fx);
    // A host can book a result of its own, trade.pnl, without spending a lot.
    // The next order is sized, tested and limited with the new equity.
    // With a script, a booked loss counts for the daily loss limit at the next change of price
    // while a position is open, for the drawdown limit at the next fill that ends units, and for
    // the limit on losing days at the end of the day.
    void record_close_trade(Trade trade);
    // Quote the ticket and retain the count of all booked units.
    order_action::CommissionBasis quote_execution_commissions(
        const execution::Fill& fill, double fx, const double* closed_units, size_t count,
        double opening_units) const;
    // The Trade row a close of ``close_qty`` of ``pe`` at ``fill_price`` on
    // the current bar would record (pnl, pnl_pct, commission, excursions, bar
    // indexes), without its bookkeeping: the range-end report row.
    Trade build_close_trade_with_costs(const PyramidEntry& pe, double close_qty,
        double fill_price, bool was_long, double entry_commission,
        double exit_commission,
        const execution::PhysicalExecutionContext& context) const;
    // A terminal-row read supplies its retained answer (or the kernel model)
    // and never consults the host again.
    Trade build_close_trade_with_costs(const PyramidEntry& pe, double close_qty,
        double fill_price, bool was_long, double entry_commission,
        double exit_commission,
        const execution::PhysicalExecutionContext& context,
        const ClosedLotExcursion* retained_excursion, bool consult_excursion_hook) const;
    // The same row without its texts, as the ledger keeps it: the settlement builds it
    // here and commits it through append_closed_trade. Whoever has booked the close
    // names the price that the lot opened at and the profit. Without it the row works
    // out its own.
    TradeLedger::Numbers build_close_numbers(const PyramidEntry& pe, double entry_price,
        double close_qty, double fill_price, bool was_long, double entry_commission,
        double exit_commission,
        const execution::PhysicalExecutionContext& context,
        std::optional<double> profit = {},
        const ClosedLotExcursion* retained_excursion = nullptr,
        bool consult_excursion_hook = true) const;
    void reset_position_state_to_flat();
    // Reset ALL per-run state (trades, accumulators, position, pending orders,
    // equity extremes, risk latches, intraday/day counters, source-series
    // history) so a reused handle's run N is bit-identical to a fresh handle's
    // run 1. Preserves configuration (initial_capital_, commission_*,
    // syminfo_, inputs_) — those are set before run() and must
    // survive it. Called at the top of every
    // run() loop entrypoint. See tests/test_handle_reuse_reset.cpp.
    void reset_run_state();
    double active_account_currency_fx() const {
        return account_currency_fx_at(account_currency_fx_timestamps_.empty() ? 0 : active_fx_time());
    }
    int64_t active_fx_time() const;
    // Where the setters write the scalar rate and the curve. A host whose run
    // takes neither can keep them elsewhere, for the next run.
    struct SuppliedRates {
        double& scalar;
        std::vector<int64_t>& timestamps;
        std::vector<double>& rates;
    };
    virtual SuppliedRates supplied_rates() noexcept {
        return {account_currency_fx_, account_currency_fx_timestamps_, account_currency_fx_rates_};
    }
    // Both scalar setters mark valid rates supplied; invalid rates clear the
    // mark, restore the 1.0 fallback and return false.
    bool install_account_currency_fx_scalar(double rate) noexcept;
    // Whether a requested bar waits for its usual close instead of ending with its last
    // input: where the run says so (NativeRunSpec::series_wait_for_close), by the kind of
    // the symbol (data_end_days), and on the grid of a chart where the hours leave no
    // close between two days (days_meet).
    bool requests_wait_for_close() const;
    void apply_request_calendar(TimeframeAggregator&) const;
    // Sets each bar of the official feeds of a day or longer to the opening of the session
    // that its stamp stands for, as the run's rows show it. Beside rows of a day it has the
    // stamp of the row of its date (stamped_as_rows). Longer rows leave the feeds as they were
    // given, unless the requests read these rows `at_openings`: then a feed's own dates for stamps, such as
    // midnight, go to the openings of their trading, too (rows_for_requests).
    // Where the rows and a feed came in with the end of each bar for its stamp, both are read
    // at the openings of these bars. With `carry_on` a feed that ends before the rows do
    // goes on without bars, with the openings that these show behind it (openings_behind): the
    // days on file alone then make no week or month in which the rows go on. A program's own
    // series doesn't ask for that. It is made of the bars that the program gave.
    void open_native_feeds(const Bar* rows, int n, bool carry_on = false, bool at_openings = false);
    // The rows by whose prices a feed tells whether its bars end at their stamps: the run's own ones if they are of
    // a day or shorter, or a second feed's shorter ones beside rows of a day or longer.
    internal::FinerBars finest_rows(const Bar* rows, int n) const;
    // The periods of an official feed over the run's rows: where each of its bars opens, and an instant of the trading
    // date that the bar has, mostly the last row before the next one opens. `evenings` are the stamps not on file.
    struct NativePeriods {
        internal::PeriodStamps stamps;
        internal::TradeInstants trade_instants;
        std::vector<int64_t> evenings;
    };
    // `evenings` are periods as well, for the weeks and the months that are made of these days. `nights` are the same
    // bars from when on their rows trade, where the hours open one at another time (internal::bars_from_their_nights).
    NativePeriods native_feed_periods(std::size_t feed, const Bar* input_bars, int n_input,
                                      const std::vector<int64_t>& evenings = {}, const Bar* nights = nullptr) const;
    // The first rows of the dates that trade behind their hours alone (TradingCalendarScope::evening_until),
    // that a feed of days lacks, and that lie in another week or month than its bar before them. And the openings of
    // the other dates that it lacks (NativeSecurityFeed::alone).
    std::vector<int64_t> evenings_beside_days(std::size_t feed, const Bar* input_bars, int n_input) const;
    // The place of the exchange's days that make a week, a month or several days (`unit`) without bars of their own, or
    // -1: where the run's weeks or months end with days that it counts for the next one (rows_end_with_short_days),
    // for several days beside longer rows, and where a clock has cut the file's days: they aren't the exchange's dates.
    int days_on_file_for(CalendarPeriod unit) const;
    // The time by which such a day counts for a week or a month. It is its stamp among the rows. But the weeks and the
    // months can last by the stamps on file themselves (TimeframeAggregator::own_period), and then a day lies in the
    // one that holds its stamp in the file, also where the run lays it on an opening ahead of that, as a Monday on the
    // Sunday evening. Their file can end them inside such a day. Its last price isn't known by then, so it counts for
    // the next one, by its last moment among the `rows` of the run (internal::last_of_day). A Sunday's short day can
    // have its stamp in none of them, ahead of the first one. It lies in the one that holds the session which opens
    // behind it.
    int64_t counted_from(const TimeframeAggregator& request, const NativeSecurityFeed& days, std::size_t at,
                         const Bar* rows, std::size_t count) const;
    // The place of the file with the exchange's single months, if a request for several of them takes its prices from
    // there: the rows of the run don't end with a month where they are weeks or several days. -1 beside other rows and
    // without that file.
    int months_on_file(const std::string& timeframe) const;
    // The first date of the month for which a stamp counts. In hours with a night apart from the day the night of a
    // Monday can lie on Friday's evening, and so still in the month before.
    int64_t month_from(int64_t stamp) const;
    // The bar of such a request that holds a row stamped `ms`, made of the months of that file. Nothing where the file
    // lacks one of them.
    std::optional<Bar> joined_months(std::size_t file, const TimeframeAggregator& request, int64_t ms) const;
    void prepare_native_security_feeds(const Bar* input_bars, int n_input);
    void prepare_native_security_feeds(const Bar*, int, std::optional<int64_t> from, std::optional<int64_t> until);
    void prepare_chart_day_partition(const Bar* input_bars, int n_input);
    bool substitute_native_security_bar(SecurityEvalState& state, Bar& bar,
                                        bool count_miss = true);

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    virtual bool source_aux_security_feed_enabled() const;
    virtual void source_aux_security_input_view(const Bar*& bars, int& n) const;
    bool aux_security_feed_enabled() const {
        return source_aux_security_feed_enabled();
    }
#endif

    void stream_observe_entry(const PyramidEntry& pe);
    // The comment that a stream's action and an open row of the report show for
    // an entry. The default leaves the lot's own; a script's host shows the id
    // where there is none.
    virtual void source_stream_entry_comment(const PyramidEntry&, std::string&) const;
    void present_report_entry_comment(Trade& trade) const;
    void stream_observe_exit(size_t trade_index, const std::string& order_id);
    void stream_refresh_action_metadata(size_t first_action, size_t first_trade);

    // fill_report helpers (defined in engine_report.cpp).
    void fill_trades_section(ReportC* out) const;
    void fill_account_trades(ReportC* out) const;
    // The entry fees of a position still held, where the report takes them
    // off without a row that brings them.
    double report_paid_entry_fees() const;
    double report_net_profit(const ReportC* presented = nullptr) const;
    void account_unmarked_entries(ReportC& report) const;
    // The report's net profit is settled before any presenter or
    // equity fold, including report modes that need no presentation.
    virtual void present_report(ReportC*) const {}
    // The last word on the finished metric blocks, in every report mode.
    virtual void present_metrics(pf_metrics_t&) const {}
    // Host declaration, not an override detector: true covers the engine's
    // default presenter, which leaves the report's values as they are. Any host
    // that overrides present_report MUST also override this hook: return false
    // until its exact bounded-state adapter supports non-FULL capture.
    // Eligibility must be known before begin; inheriting true does not prove
    // an arbitrary whole-array presenter eligible. A live report asks at every
    // read, under every report policy: false gives the presenter all rows.
    virtual bool report_presenter_supports_non_full() const noexcept { return true; }
    void fill_metrics_section(ReportC* out) const;
    void fill_security_diag_section(ReportC* out) const;
    void fill_trace_section(ReportC* out) const;

    // Every setter calls this first. A setting that comes during a run fails the run and
    // throws. A host whose setters mean something else then says so here.
    virtual void guard_native_mutation(const char* operation);
    SettingEdits* pending_settings();
    void install_instrument_metadata(const std::string& key, double value);

    // Install a setting now, or keep it until the run that owns the settings is
    // over. Both are defined in src/setting_edits.hpp, for the engine's own sources.
    template<class Install, class... Values>
    auto write_setting(SettingTarget target, Install install, Values&&... values);
    template<class T, class Value>
    void assign_setting(const char* name, T& field, Value&& value);

    // A queued setting takes effect on a later run, and its mark with it.
    template<class T>
    void assign_symbol_fact(const char* name, T& field, const T& value, bool& supplied);

    // A successful write either installed this value or copied it into
    // the run's edit list. Reading the live map cannot confirm a queued edit.
    bool write_input(const std::string& key, const std::string& value);

    struct ExecutionConsumerSlot {
        bool native = false;
        mutable std::unique_ptr<IExecutionConsumer> ptr;
    };
    ExecutionConsumerSlot execution_consumer_slot_;

public:
    int execution_contract() const;
    bool native_bound() const;

    // All run() overloads preflight the entire chart array before modifying
    // configuration, resetting state, preparing scripts or dispatching bars.
    // Require n >= 0, a non-null pointer when n > 0, finite enclosed OHLC,
    // volume that is finite >= 0 or NaN (unavailable), and strictly increasing
    // timestamps with representable positive int64 deltas. Finite signed/zero
    // prices, off-grid prices and gaps are structurally admitted, without a
    // guarantee about their financial or extreme-calendar arithmetic.
    // Rejection sets last_error() and preserves state except entry-time error,
    // run-status and abort bookkeeping. n == 0 retains empty-new-run semantics.
    // Processing exceptions after preflight do not imply state rollback.
    void run(const Bar* bars, int n);

    void run(const Bar* input_bars, int n_input,
             const std::string& input_tf,
             const std::string& script_tf,
             int bar_magnifier = -1,  // 0: off, positive: on, negative: not given
             int magnifier_samples = 4,
             MagnifierDistribution magnifier_dist = MagnifierDistribution::ENDPOINTS);

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // Copies a finer request.security-only feed for subsequent historical
    // runs. n == 0 clears it. Validation that depends on native chart bars is
    // intentionally deferred to run(), where failures reach last_error().
    virtual bool set_aux_security_feed(const Bar* bars, int n,
                               const std::string& input_tf);
    // The same feed without a copy: the caller keeps the rows alive and
    // unchanged until the feed is replaced or cleared.
    virtual bool set_aux_security_feed_borrowed(const Bar* bars, int n,
                                                const std::string& input_tf);
    // Copies a second feed, finer than the one above (aux_finer_feed.hpp),
    // for subsequent historical runs. n == 0 clears it.
    virtual bool set_aux_security_finer_feed(const Bar* bars, int n,
                                             const std::string& input_tf);
#endif

    // Copies the exchange's own bars of one higher timeframe for the
    // request.security evaluators that request exactly it (see
    // strategy_set_native_security_feed in pineforge.h). n == 0 clears that
    // timeframe's feed. Routing is built per run once the evaluators exist.
    bool set_native_security_feed(const std::string& timeframe,
                                  const Bar* bars, int n);

    // Another symbol's bars, facts and recorded request values, for a source
    // host whose request sites name them (strategy_set_symbol_feed and its
    // three siblings in pineforge.h). These are that host's doors: the kernel
    // base keeps none of it and answers false without a word, as it does for
    // set_aux_security_feed. A host with no source layer installs another
    // instrument's bars in its run spec (NativeRunSpec::instrument_feeds).
    virtual bool set_symbol_feed(const std::string& key, const std::string& timeframe,
                                 const Bar* bars, const int64_t* close_ms, int n);
    virtual bool set_symbol_feed_column(const std::string& key, const std::string& timeframe,
                                        const std::string& name, const double* values, int n);
    virtual bool set_symbol_facts(const std::string& key, const std::string& field,
                                  const std::string& value);
    virtual bool set_recorded_series(const std::string& key, const int64_t* chart_open_ms,
                                     const double* values, int n);
    // Copies the chart's own bars for a source host whose input is finer than
    // the chart (strategy_set_chart_bars in pineforge.h). n == 0 clears them.
    // The kernel base keeps none and answers false, as above.
    virtual bool set_chart_bars(const Bar* bars, int n);

    // Execute confirmed historical bars, then keep this exact instance alive
    // for realtime trade updates. The warmup feed must contain at least one
    // complete input-timeframe bar. Normalized ticks begin at or after the next
    // input bar's open. A later tick or stream_advance_time() can close the
    // forming bar. An interval without ticks is a bar only if the run says so.
    bool stream_begin(const Bar* warmup_bars, int n_warmup,
                      const std::string& input_tf,
                      const std::string& script_tf = "");
    // Confirmed bars use the batch's OHLC broker kernel. The first tick/bar locks the
    // input mode; mixing them is rejected, and so is a missing in-session bar. None is
    // missing in a closed session or before the time last given to stream_advance_time().
    bool stream_push_bar(const Bar& bar);
    bool stream_push_tick(const TradeTick& tick);
    // A live calculation happened at this price and time; the standing book is evaluated over the prices since the previous one.
    bool stream_push_calculation(double price, int64_t timestamp_ms);
    bool stream_push_ticks(const TradeTick* ticks, int n);
    bool stream_push_c_ticks(const pf_trade_tick_t* ticks, int n);
    bool stream_advance_time(int64_t timestamp_ms);
    // End the stream. A trailing script bar whose session has closed by the
    // calendar is completed, as a batch run completes it at its end, when the
    // stream received realtime input or finalize_partial_input_bar is true. The
    // time last said decides, also where its last inputs are missing or had no trade.
    // Any other input bar still forming is completed only with true, else left open.
    bool stream_end(bool finalize_partial_input_bar = false);
    // Observable broker + stream cursors/forming bars, not a serialization of
    // arbitrary strategy members. Deterministic strategy code is required.
    uint64_t stream_state_hash() const;

    // Install an effective-time FX curve (account-currency units per one unit
    // of symbol quote currency). Points are copied and must have strictly
    // increasing epoch-ms timestamps plus positive finite rates. The latest at
    // or before a price's moment applies (NativeRunSpec::account_fx_at_bar_open).
    // Passing n=0 clears the curve and restores the scalar metadata fallback.
    bool set_account_currency_fx_series(const int64_t* timestamps_ms,
                                        const double* rates, int n);

    // Install the host's scalar account-currency FX rate: account-currency
    // units per one unit of the symbol's quote currency. When conversion is
    // needed this rate applies wherever no curve point is active.
    // A finite positive rate is installed and marked as supplied by the host,
    // 1.0 included: an explicit 1.0 is host data, the default 1.0 is not.
    // Any other value restores the 1.0 fallback, clears the mark and returns
    // false. Run configuration, like the curve: false and nothing changed once
    // a stream's warmup has begun. The "account_currency_fx" metadata key
    // uses the same rate validation when the host installs the value.
    bool set_account_currency_fx_scalar(double rate);
    // Whether the host supplied the rate supplied_account_currency_fx_at(at_ms)
    // answers: an explicit scalar, or a curve point effective at or before
    // at_ms. False where only the 1.0 fallback would answer, which includes
    // every instant before a curve's first point when no scalar was supplied.
    // A host that keeps rates by pairs of currencies answers for those as well.
    virtual bool has_account_currency_fx_at(std::int64_t at_ms) const noexcept;
    // The rates of one pair, `to` units for one unit of `from`, for a source
    // host whose scripts convert between currencies (strategy_set_currency_rate_series
    // in pineforge.h). The kernel knows the two currencies of its own rate only:
    // its base keeps no pair and answers false, as it does for set_symbol_feed.
    virtual bool set_currency_rate_series(const std::string& from, const std::string& to,
                                          const std::int64_t* times, const double* rates,
                                          std::int64_t count);

    void run(const Bar* input_bars, int n_input,
             const std::string& input_tf,
             const std::string& script_tf,
             const std::unordered_map<std::string, std::string>& inputs,
             const SymInfo& syminfo,
             // Opaque host-override handle: the kernel only forwards it to
             // prepare_native_begin() as NativeBeginArgs::overrides_opaque
             // and never dereferences it. A host layer that defines its own
             // override record passes its address and casts it back there.
             const void* overrides = nullptr,
             int bar_magnifier = -1,  // 0: off, positive: on, negative: not given
             int magnifier_samples = 4,
             MagnifierDistribution magnifier_dist = MagnifierDistribution::ENDPOINTS);

    // Read-only run diagnostics, outside reports and broker-state hashes.
    int report_cache_stats(std::uint64_t* resident_bytes,
                           std::uint64_t* allocation_bypass_count) const noexcept;
    // A range-end row is rebuilt from its terminal lot mark on every value read.
    Trade get_report_trade(int i) const {
        return presented_closed_trade(static_cast<std::size_t>(i));
    }
    // A borrowed report row lasts until the next ledger read. C strings
    // are published separately until the next run or handle destruction.
    const Trade& materialize_report_trade(int i) const;

    // ABI v4 live-runtime surface (task 9): classify why a REPORT-row
    // closed trade exited -- report-row scope (spans trades_ then
    // range_end_trades_, like get_report_trade above), so this cannot reuse
    // the protected closed_trade_* names (strategy.
    // closedtrades.* scope: trades_ only, std::string returns). 0 UNKNOWN
    // (bad index), 1 SCRIPT, 2 BRACKET, 3 MARGIN_CALL, 4 INTRADAY_LOSS_CAP,
    // 5 INTRADAY_FILL_CAP, 6 RANGE_END. Defined in engine_trade_accessors.cpp;
    // see strategy_closed_trade_close_cause (pineforge.h) for the exact
    // derivation order.
    int closed_trade_close_cause(int i) const;

    void fill_report(ReportC* out) const;

    // Report envelope v1 (include/pineforge/report_mode.h). Select before
    // execution; inspect the returned status constant (PF_REPORT_MODE_ACCEPTED
    // on success). Rejection is atomic. SUMMARY_ONLY must never fall back to
    // FULL.
    //
    // SUMMARY_ONLY and STREAMED keep the logical trade total and the exact
    // folds, and return no resident TradeC array: trade rows are rebuilt one
    // at a time from the closed ledger and the terminal lot mark.
    int set_report_mode_v1(ReportMode mode);
    // Streaming-ratio report-only routing and diagnostics.
    // New engines default to streaming Sharpe On. Explicit Off keeps the
    // exact curve route when SharpeBar is needed; Returns always keeps it.
    // Preferences apply at the next begin; an existing receipt stays bound
    // to the configuration of the attempt it describes.
    metrics::MetricsStreamingStatusV1 set_metrics_streaming_v1(
        metrics::StreamingSharpeV1, metrics::MetricsNeedMaskV1);
    // The receipt also observes the final metric equity mark when nonempty;
    // this observation never participates in the planned extent's identity.
    metrics::MetricsStreamingStatusV1 metrics_extent_receipt_v1(
        metrics::MetricsExtentReceiptV1*) const;
    metrics::MetricsStreamingStatusV1 admit_metrics_plain_v1(
        const MetricsPlainInputsV1&, const metrics::MetricsExtentPlanV1&,
        metrics::MetricsExtentReceiptV1*);
    // Recovery is a separate host proof, never implied by PLAIN. A prepared
    // no-curve adapter MUST resolve a LegacyRerun receipt before publication;
    // that speculative attempt exposes no owning report until resolution.
    metrics::MetricsStreamingStatusV1 prepare_metrics_streaming_v1(
        const metrics::MetricsStreamingConfigV1&,
        const metrics::MetricsExtentPlanV1&);
    // Initialize metadata.struct_size/version before reading. A successful
    // read assembles through fill_report; without an execution observer or selected generation, FULL and STREAMED present on every read; the first STREAMED read after a completed run writes the sink.
    // Release the owned payload with free_report(&out->report).
    int fill_report_envelope_v1(ReportEnvelopeV1* out) const;

    // Per-input override (title -> serialized value). A source host holds
    // inputs, overrides and instrument facts for the whole run, including
    // stream warmup and gaps between pushes. Plain writes during that time
    // apply in call order at exit, before the next run. Reads see only the
    // current run's settings until then. Native mutation guards still apply.
    void set_input(const std::string& key, const std::string& value) {
        (void)write_input(key, value);
    }
    void clear_inputs();
    void set_trade_start_time(int64_t timestamp_ms);

    // Set the chart's display timezone. Keep it separate from the
    // symbol's exchange timezone so changing the display does not move
    // bars between the hours or days a script uses for calculations.
    //
    // The two settings serve different purposes:
    //   * ``chart_timezone_`` tells the chart how to display a timestamp.
    //   * ``syminfo_.timezone`` tells the script which local time that
    //     timestamp represents at the exchange. It defaults to UTC until
    //     the feed supplies the exchange timezone via set_syminfo_timezone.
    //
    // As recorded on TradingView, Pine chooses the timezone from the
    // expression:
    //   * Bare ``hour``, ``minute`` and ``dayofweek`` read the current
    //     bar's opening time in the exchange timezone.
    //   * ``hour(time)``, ``minute(time)`` and ``dayofweek(time)`` use
    //     the same timezone for the timestamp passed to them.
    //   * ``hour(time, tz)`` uses the explicit ``tz`` for that call.
    //     It does not change either setting.
    //
    // For example, take a symbol that trades 24x7 in UTC and a chart
    // displayed in Asia/Hong_Kong (UTC+8). At midnight UTC:
    //   * The chart shows 08:00.
    //   * ``hour`` and ``hour(time)`` both return 0.
    //   * ``hour(time, "Asia/Hong_Kong")`` returns 8.
    //
    // A script that groups bars by ``hour`` therefore counts this bar
    // in the midnight bucket, even when the display reads 08:00.
    void set_chart_timezone(const std::string& tz);

    // --- Symbol metadata injection (data feed → syminfo.*) ---
    // The exchange timezone + session feed session.ismarket / time(session)
    // predicates. They default to UTC / 24x7 (crypto); a data feed pushes
    // the real values via these setters before run().
    //
    // The source-layer intraday cap consumes a valid explicit session and this
    // timezone through its risk-day policy. Other risk-day rules keep
    // chart_timezone_, as do continuous/unconfigured order-counter clocks;
    // the existing crypto-on-shifted-chart contract therefore remains intact.
    void set_syminfo_timezone(const std::string& tz);
    void set_syminfo_session(const std::string& s);
    // ``syminfo.type`` ("crypto" default; "forex" / "stock" / "futures" /
    // "index" / "fund" / "cfd" per TradingView). Scripts branch on it for
    // instrument conventions — the canonical one being the pip size
    // (``syminfo.type == "forex" ? 0.0001 : syminfo.mintick``), which on a
    // 5-digit FX symbol under the crypto default computed every pip-scaled
    // stop/target 10x too tight (finding 454). Empty is ignored.
    void set_syminfo_type(const std::string& t);
    // Empty values and invalid session kinds leave the previous value in place. A key the kernel keeps no member for goes to the host (set_host_symbol_string).
    bool set_syminfo_string(const std::string& key, const std::string& value);
    bool add_session_correction(std::int32_t date, const char* session);
    bool add_session_holiday(std::int32_t date);
    // Runtime syminfo injection (by design — the engine stores no instrument
    // metadata of its own; the harness supplies it per run). mintick drives the
    // directional fill snap + slippage*tick economics; pointvalue is the
    // futures $-per-point multiplier applied to every money path (realized
    // PnL + excursions, open profit / equity, percent/cash sizing, percent
    // commission notionals, margin check — see tests/test_pointvalue.cpp).
    // Both default to crypto/equity values (0.01 / 1.0) and only matter when the
    // harness sets a non-default instrument.
    void set_syminfo_mintick(double m);
    // An optional price-banded tick table (issue #1189), for any market:
    // `threshold_count` ascending thresholds and `threshold_count + 1` ticks,
    // the tick below each threshold and then the tick at and above the last
    // (PriceTickTable). Installing it does not change the declared tick.
    // A count of zero removes the table. An invalid table is refused whole
    // and the one already held stays.
    [[noreturn]] static void refuse_price_tick_table(const std::string& why);
    void set_price_tick_table(const double* thresholds, const double* ticks,
                              int threshold_count);
    void set_syminfo_pointvalue(double pv);

    virtual void set_syminfo_metadata(const std::string& key, double value);

    // Host run-mode overrides behind the frozen C setters
    // strategy_set_realtime_tail / strategy_set_probe_suppress_tail_logic
    // (pineforge.h). The kernel keeps no forming-tail state of its own: a
    // batch is complete input and the forward path is the stream, so
    // "the last fed bar is still forming" and "run only the broker steps on
    // the last bar" are a host's live-probe protocol, not a kernel mode. A
    // host that models one (source::PineStrategyHost, for the live runner's
    // probe / settle cycle) overrides both, owns the state and answers true.
    // The kernel default keeps the C ingress contract these setters always
    // had on a bare host -- accepted before begin, guarded like every other
    // setter, and inert (no kernel path ever read the flags on a native
    // host) -- so it stores nothing, leaves last_error() untouched and
    // answers false, meaning "no such mode here". The source-runtime extraction: the flags
    // were members of the engine's class until then.
    virtual bool set_realtime_tail(bool on, int horizon_bars);
    virtual bool set_probe_suppress_tail_logic(bool on);

    // Force this run's intrabar path order (ABI v4 live-runtime surface,
    // task 4): 0 AUTO (the unchanged |H-O| vs |O-L| rule), 1 HIGH_FIRST
    // (O -> H -> L -> C), 2 LOW_FIRST (O -> L -> H -> C). Any other value is
    // refused with a typed setting error. A live probe runs the SAME forming
    // bar under both forced orders and keeps only the fills that agree between the two --
    // a fill that depends on which leg TradingView's own still-forming bar
    // will resolve to is path-dependent and must be suppressed rather than
    // guessed.
    // Persistent configuration, like set_realtime_tail -- stays set until a
    // caller passes mode=0. It only stores the mode: a native-bound source
    // provider projects it into NativeRunSpec::path_order at begin (a bare
    // native host declares that field itself), and the native driver walks
    // the spec field, handing the declared order to the intrabar sampler
    // itself (internal::sample_price_path_ordered).
    // Default AUTO (mode=0): every historical run stays byte-identical to
    // before this flag existed.
    void set_path_order(int mode);

    // Compute a deterministic, order-independent
    // FNV-1a 64 hash over every piece of broker state that decides the next
    // bar's fills (position, book, pyramid lots, trail scalars, cycle/
    // intraday/risk latches, frozen sizing, equity sums). Two engines with
    // equal broker state hash equally regardless of unordered-container
    // insertion history; any difference in that state changes the hash.
    // Implemented in engine_state_hash.cpp; coverage of the marked
    // broker-state regions (grep engine.hpp for "broker-state") is
    // enforced by scripts/check_broker_state_hash_coverage.py.
    uint64_t broker_state_hash() const;

    // Phase-independent digest over the ordered orders and fills only (live
    // working orders, order/fill lifecycle history, open filled lots, and
    // closed trades). Deliberately omits run phase, completion tag, and stream
    // transport state so a stream and a replay over identical bars hash equal.
    uint64_t order_fill_digest() const;

    double trail_best_price() const { return observe_trail_best_price_v1(); }
    // ABI v4 live-runtime surface (task 9): public forwarders for the C
    // ABI, which -- being extern "C" free functions -- cannot reach the
    // protected signed_position_size() / current_equity() above.
    // signed_position_size() is strategy.position_size (freeze-aware:
    // reads the pre-close position while a same-bar POOC close is frozen).
    // current_equity() is initial capital plus realized net profit
    // (strategy.initial_capital + strategy.netprofit). NOT Pine's
    // strategy.equity, which adds open profit on top of this (see the
    // sizing_equity formula and the equity-curve remark below, both
    // current_equity() + open_profit(...)).
    double initial_capital() const;
    virtual double live_position_size() const {
        if (position_side_ == PositionSide::LONG) return position_qty_;
        if (position_side_ == PositionSide::SHORT) return -position_qty_;
        return 0.0;
    }
    // Live observers get read-only views
    // of the arbitration this run's last bar decided, of the resting-order
    // book in force for the next bar and of the engine-computed derived
    // values of one resting order. Every one is a pure const read, so a run
    // is byte-identical whether or not a caller reads it. The kernel reads
    // the trail best from its book. The other observers return 0 or -1
    // unless the host overrides them. The C surface documents each value
    // (strategy_last_bar_dual_entry_path, strategy_pending_orders_len,
    // strategy_pending_order_get, strategy_pending_order_fill_qty,
    // strategy_pending_order_level_resolved,
    // strategy_pending_order_effective_levels, strategy_trail_best_price --
    // include/pineforge/pineforge.h).
    virtual int observe_last_bar_dual_entry_path_v1() const;
    virtual int observe_pending_count_v1() const;
    virtual int observe_pending_copy_v1(int index, pf_pending_order_v1_t* out) const;
    virtual int observe_probe_fill_qty(int index, double fill_price, double* qty,
                                       int* close_only, int* partition) const;
    virtual int observe_pending_level_resolved(int index) const;
    virtual int observe_pending_effective_levels(int index, double* stop,
                                                 double* limit,
                                                 double* trail_activation) const;
    virtual double observe_trail_best_price_v1() const; virtual bool set_symbol_feed_borrowed(const std::string&, const std::string&, const Bar*, const int64_t*, int) { guard_native_mutation("set_symbol_feed_borrowed"); return false; } virtual bool set_host_symbol_string(const std::string&, const std::string&) { return false; }  // a chart symbol string the kernel keeps no member for; a host that keeps it overrides
    double live_current_equity() const { return current_equity(); }

    // ABI v4 live-runtime surface (task 6): when on, every report point
    // appends broker_state_hash() to broker_state_hashes_
    // immediately after that bar's record_equity_point() call -- under
    // KernelRecorded the execution consumer's record_script_report_point,
    // which every script calculation it delivers reaches (confirmed,
    // intrabar and aggregated bars, in a batch run and across a stream's
    // warmup and realtime legs); a host that records or marks its own report
    // points appends its own row at each -- so a completed run's recorded
    // array has one row per report point (and, under KernelRecorded, matches
    // script_bars_processed and pf_report_t::broker_state_hash_len 1:1) --
    // including on strategy_stream_fill_report, whose report is the
    // cumulative warmup + realtime run. Default off: broker_state_hashes_
    // stays empty, fill_report emits a null/zero-length array, and every
    // historical run stays byte-identical to before this flag existed.
    // reset_run_state() clears the recorded array on every run() (the
    // warmup leg of stream_begin included) regardless of this flag's
    // value; the flag itself is persistent configuration, like
    // set_realtime_tail, so it must be set BEFORE stream_begin to also
    // cover the warmup bars.
    //
    // What a row is, and what it is for. A row is the run's CONTINUATION
    // IDENTITY at that bar, not its trade outcome: broker_state_hash() is
    // broker_state_hash_from_execution_hash(continuation_hash()), so it folds
    // the kernel's broker state AND, ahead of it, the state a resume would
    // continue from. NativeRunPhase (Batch/Warmup/Realtime, readable as
    // native_state().phase) is part of that continuation on purpose, because a
    // consumer mid-warmup and one mid-realtime are not interchangeable
    // continuations. So the array is a replay check WITHIN one driving mode
    // and deliberately not across modes:
    //   * same driving -- two runs driven the same way record the same rows,
    //     and the row after bar k is the last row of a run driven the same way
    //     that ended at bar k (a batch and a stream at any warmup split);
    //   * different driving -- run(), stream_begin(warmup=1)+push and
    //     stream_begin(warmup=all) over the same bars booking the same trades
    //     record different rows from index 0; only the length identity above
    //     survives. Without subscriptions, streams share their Warmup prefix.
    //   * the broker half alone IS driving-mode invariant: factor the
    //     continuation out with broker_state_hash_from_execution_hash(fixed)
    //     and the remaining fold is identical at every bar in every driving.
    // The batch<->stream oracle is therefore the OUTCOME, not this array:
    // tests/test_native_margin_fx_roll.cpp section 8 and
    // tests/test_native_report_truth.cpp are the kernel witnesses;
    // tests/test_streaming_l4d.cpp is the source-layer companion, and
    // scripts/check_corpus_parity.sh covers the Pine adapter.
    // Both directions are pinned in tests/test_native_report_truth.cpp.
    void set_broker_state_hash_recording(bool on);

    // Toggle volume-weighted per-sub-bar sampling of the intrabar path (see
    // magnifier_volume_weighted_). Has no effect unless bar magnifier is
    // enabled.
    void set_magnifier_volume_weighted(bool on);

    // --- Runtime trace API ---
    // Default off so existing strategies pay zero cost. The validator
    // flips this on per-strategy via ``strategy_set_trace_enabled`` (the
    // FFI shim defined in c_abi.cpp) before running a backtest whose
    // per-bar values it wants to cross-reference against TradingView.
    void set_trace_enabled(bool on);

    // Push a typed per-bar value into the trace buffer. Cheap when
    // disabled — a single bool branch and return. When enabled, name
    // interning amortises to a single hash lookup per call after the
    // first occurrence; the actual record is a 24-byte POD push_back.
    //
    // The bool / int overloads internally cast to double so the
    // transpiler pragma can emit a single call shape regardless of the
    // source variable's Pine type — keeping codegen rewrites trivial.
    void trace(const std::string& name, double value);
    void trace(const std::string& name, bool value)  { trace(name, value ? 1.0 : 0.0); }
    void trace(const std::string& name, int value)   { trace(name, static_cast<double>(value)); }

    // --- Recorded outputs (StrategyOutputs) ---
    // false: refused (nothing declared, or a change while the host is Running);
    // last_error() says which unless it holds a failed run's error, and a
    // success leaves it as it is. A change of the flag clears the record.
    bool set_outputs_enabled(bool on);
    int64_t output_bars_len() const;
    bool output_bar_times_copy(int64_t from_bar, int64_t* open_ms, int64_t* close_ms,
                               int64_t capacity, int64_t* written) const;
    bool output_series_copy(int slot, int64_t from_bar, double* out, int64_t capacity,
                            int64_t* written) const;
    // Drops the queued events; rows, ordinals and the sequence stay.
    void output_events_clear();

protected:
    // Once, before the first run: the slots per row, the outputs an event may
    // name and the values kept per run. Repeating it repeats the same counts.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void declare_outputs(int series_slots, int outputs, int run_constants = 0);
    // At every run's beginning (a C++ host: on_native_run_begin): an empty
    // record, the sequence from 1, every run value unwritten. Idempotent.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_run_begin();
    // Opens the row of the bar being calculated: a new row above the last
    // row's open, the last row again (a recalculation) at an equal one; a
    // lower open throws. The writers below return at once while recording is
    // off.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_bar(int64_t open_ms, int64_t close_ms);
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_value(int slot, double value);
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_event(int output, double value);
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_event(int output, double value, const std::string& message);

private:
    void clear_output_record();
    bool output_host_running() const;
    void record_output_event(int output, double value, const std::string* message);

    int report_sink_setter_status() const;
    void begin_report_sink();
    void finish_report_sink(ReportC* out) const;
    void stage_report_sink_equity_tail(const ReportC* out) const;
    void compute_report_sink_metrics(ReportC* out, std::int64_t equity_count,
                                     CacheCapacity equity_capacity) const;
    void compute_report_sink_trade_metrics(ReportC* out,
                                           const TradeC* open_rows, int count) const;
    void write_report_sink_trades(const TradeC* open_rows, int count) const;
    // Each open row starts with closed profits less
    // the entry fees of all lots still open at the end. Add only this
    // row's profit, which already includes its own entry fee.
    double total_at_mark(double pnl) const {
        return internal::close_total(trade_list_fold(), range_end_trades_.entry_fees_,
                                     losses_hold_open_fees()) + pnl;
    }
    void write_trade_total(std::size_t index, const Trade& trade, double presented_pnl) const;
    void fill_report_sink_metrics_section(ReportC* out) const;
    template<class Write> void report_sink_record(Write write) const;
    bool stream_report_sink_trace(const std::string& name, const TraceEntryC& entry);
    void reset_report_sink_outputs();
    std::int64_t report_sink_output_row() const;
    void write_report_sink_output_row() const;
    void write_report_sink_events() const;
    void retire_report_sink_output_row();
    void write_report_sink_hashes() const;
    void retire_report_sink_hashes();
    void fill_recorded_hashes(ReportC* out) const;
    void begin_report_replay();
    void finish_report_replay(const ReportC* out) const;
    void record_report_replay_point(const pf_equity_point_t& point);

public:
    // The C descriptor is copied only after the lifecycle/shape checks. The
    // existing idle barrier covers begin callbacks even when the sink is OFF.
    int set_scratch_tables_v1(const pf_scratch_tables_v1* descriptor) {
        if (descriptor && (descriptor->struct_size != sizeof(*descriptor)
            || descriptor->version != 1 || descriptor->reserved != 0
            || descriptor->backend > static_cast<std::uint32_t>(
                detail::ScratchTableBackend::bounded_memory)
            || descriptor->V > 27)) return -1;
        const int status = report_sink_setter_status();
        if (status != 0) return status;
        detail::ScratchTableConfig next;
        if (descriptor) {
            next.backend = static_cast<detail::ScratchTableBackend>(descriptor->backend);
            next.manifest = {descriptor->K_q, descriptor->B_q,
                             descriptor->K_e, descriptor->B_e,
                             descriptor->K_c, descriptor->B_c,
                             descriptor->U, descriptor->B_U,
                             descriptor->V, descriptor->B_V, descriptor->R};
        }
        scratch_table_config_ = next;
        return 0;
    }

    // Physical policy lives behind the opaque consumer, so these additive
    // methods do not change the engine's layout or virtual interface.
    int set_cache_policy_v1(const pf_cache_policy_v1* descriptor);
    void set_cache_policy(const CacheDefaults& policy);
    const CacheDefaults& cache_policy_config() const;
    const CacheDefaults& cache_policy_for_run() const;
    void set_trade_cache_policy(const TradeCachePolicy& policy);
    const TradeCachePolicy& trade_cache_policy_for_run() const;
    void set_scratch_io_policy(const ScratchIoPolicy& policy);
    int set_scratch_io_policy_v1(const pf_scratch_io_policy_v1* descriptor);
    const ScratchIoPolicy& scratch_io_policy_config() const;
    const ScratchIoPolicy& scratch_io_policy_for_run() const;

    // Gross result of a lot at an explicit mark and rate. Hosts replacing
    // a previous mark in a budget use the same arithmetic as settlement.
    double lot_profit(double entry, double mark, double units, bool is_long, double fx) const {
        const auto step = mark_step();
        return order_machine::position_profit(step.written(entry), step.written(mark),
                                              is_long ? units : -units, syminfo_.pointvalue, fx);
    }

    // The additive C ABI delegates here; receipt queries never bind a consumer.
    int set_report_sink_v1(const pf_report_sink_v1* sink);
    int set_report_sink_fd_v1(const pf_report_sink_fd_v1* sink);
    int report_sink_receipt_v1(pf_report_sink_receipt_v1* out) const noexcept;
    int report_sink_summary_v1(pf_report_sink_summary_v1* out) const noexcept;
    int report_sink_diagnostics_v1(pf_report_sink_diagnostics_v1* out) const noexcept;
    int set_report_replay_v1(const char* path, const char* run_id);
    int set_trade_totals_fd_v1(int fd);
    double report_pointvalue() const noexcept;
    // Codegen opts in only for modules that do not read closedtrades.*.
    // The policy is read where closed rows are sealed.
    void set_trade_history_streamable(bool streamable);

protected:
    void amend_report_replay_point(std::int64_t time, report::EquityBasis basis,
                                  double term) const;
    report::ReplayBalance report_replay_balance() const;

    // Reports and actions read a detached row. The report space includes
    // terminal marks so a host can display both on the same bar coordinates.
    virtual Trade presented_closed_trade(std::size_t index) const {
        if (index < trades_.size()) return trades_.report_row(index);
        trades_.check_not_released();
        return range_end_trades_.marked_row(index - trades_.size());
    }

    // Each price that is walked and each closing calculation, with its rate. The report
    // measures here only if the run asks for it (NativeRunSpec::report_every_look). Only
    // then the prices of a bar on which nothing can trade come here too. No hook for programs.
    virtual void observe_native_halt(double price, double fx) {
        if (report_every_look()) fold_equity_at(price, fx);
    }

    void store_equity_point(const pf_equity_point_t& point);
    bool prepare_equity_point(); // release the prior point; true for the first
    void refold_equity_tail();
    void present_report_equity_tail(ReportC* out) const;
    // The closed trades alone, by their rows once a program has rewritten one. A presenter
    // that sums edited rows of a position still held starts here and adds them one by one.
    double report_closed_net_profit() const {
        const auto closed = closed_profit_rewritten() ? report_closed_profit_sums() : closed_profit_sums();
        const double paid = report_paid_entry_fees();
        return losses_hold_open_fees() ? closed.net(paid) : closed.net() - paid;
    }

    // Optional sequence retention. The default is
    // the historical owning-array path, byte-identical to before. SummaryOnly
    // keeps one fixed ordered witness per sequence instead, so trial memory
    // does not grow with the bar, trace, row or event population. A report
    // sink streams the complete sequence externally in either mode.
public:
    int set_optional_report_mode(report_sequence::ReportMode mode);
    report_sequence::OptionalSequenceSummary optional_sequence_summary() const;

private:
    void fold_pending_hashes_into_witness() const;
    void fold_current_output_row_witness() const;
    void finalize_summary_output_row();
    static void fold_hash_leaf(report_sequence::SequenceWitness& witness,
                               std::uint64_t hash);
    static void fold_trace_leaf(report_sequence::SequenceWitness& witness,
                                std::int64_t timestamp, std::int32_t bar_index,
                                const std::string& name, double value);
    static void fold_row_leaf(report_sequence::SequenceWitness& witness,
                              std::int64_t row, std::int64_t open_ms,
                              std::int64_t close_ms, const detail::OutputColumn<double>& values,
                              std::int64_t count);
    static void fold_event_leaf(report_sequence::SequenceWitness& witness,
                                const OutputEvent& event, std::string_view message);

public:
    /// Release the run's closed trade ledger, report scratch, native command
    /// history and successor-root index after the last result read.
    /// An active run or stream refuses with a coded std::logic_error
    /// (setting_rejected) without changing the run.
    /// closed_trade_count() still returns the run's count. Trade row, report
    /// and journal reads refuse with engine_invariant until the next begin.
    /// Repeating the release succeeds. Published sink output and returned
    /// owning trade and event values remain available.
    void release_run_results();

    /// Set the next bounded run's live order ID limit while idle (0: no separate limit).
    int set_scratch_live_order_ids_limit(std::uint64_t limit);

private:
    // Every closed row enters the trade list here. A fill has already posted
    // each cut to the account by the time its rows reach the ledger. The texts
    // go in from where they stand.
    void append_closed_trade(const TradeLedger::Numbers& numbers, const TradeLedger::Texts& texts,
                             double booked_profit, const std::string& order_id);
};

}  // inline namespace engine_script_run_v23
}  // namespace pineforge
