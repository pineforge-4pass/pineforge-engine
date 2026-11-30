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
inline namespace engine_script_run_v20 {

/// Where a host stands. Read it off native_state().kind; nothing else reports it.
/// Unconfigured is a fresh host, Ready a staged spec, Running a consumed begin
/// (with NativeRunPhase saying which driving), Completed a finished run whose
/// lots and live requests stay visible but not actionable, and Failed a durable
/// first failure. Cooperative Aborted permits same-key, higher-run reuse;
/// other failures need a new host. Pinned by tests/test_native_host_repairs.cpp.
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

/// A context carrying one causing event ordinal. A zero ordinal is "absent" and
/// yields the None kind rather than a Cause with nothing in it.
inline NativeFailureContext native_failure_cause(std::uint64_t ordinal) noexcept {
    NativeFailureContext context;
    if (ordinal == 0) return context;
    context.kind = NativeFailureContextKind::Cause;
    context.cause.ordinal = ordinal;
    return context;
}
/// A context carrying one addressed request incarnation. A zero incarnation is
/// "absent", as above.
inline NativeFailureContext native_failure_recipient(std::uint64_t incarnation) noexcept {
    NativeFailureContext context;
    if (incarnation == 0) return context;
    context.kind = NativeFailureContextKind::Recipient;
    context.recipient.incarnation = incarnation;
    return context;
}
/// A context carrying one path cursor. A cursor is always meaningful, so there is
/// no absent spelling.
inline NativeFailureContext native_failure_cursor(NativeCoordinate point, double t = 0.0) noexcept {
    NativeFailureContext context;
    context.kind = NativeFailureContextKind::Cursor;
    context.cursor.point = point;
    context.cursor.t = t;
    return context;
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
/// Marked: `unrealized_pnl` is the lot's own term of native_marked_equity(mark)
/// — the move from `entry_price` to `mark`, in account currency, less
/// `entry_commission` — so the marked equity is the realized balance plus the
/// sum of these rows. `favorable_excursion` / `adverse_excursion` are the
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
/// field validate_native_run_spec found. A refusal changes nothing — there is no
/// partial apply.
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
    /// `index` is a bar native_bar_structurally_valid refuses.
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
/// presented, or that quote on the instrument's nearest tick. Configured
/// directional slippage applies once either way.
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
    native_order::Allowance allowance;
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
    std::optional<double> trigger_level;
    NativeCurrentQuoteKind quote_kind = NativeCurrentQuoteKind::MarketDecision;
    NativeCurrentPriceRule price_rule = NativeCurrentPriceRule::AsPresented;
    double default_resolved_price = 0.0;
    std::int64_t fx_effective_time_ms = 0;
    double active_fx = 1.0;
    double pending_group_deduction = 0.0;
};

/// Ephemeral factual view of one prepared execution before any physical effect.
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

/// The host is consulted before generic opening-margin admission.  Admit keeps
/// the native default gate; AdmitWithHostMargin lets a host that owns the
/// source-compatible margin rule take responsibility for that one check.
/// Proceed remains an alias for the v7 spelling used by existing C++ callers.
enum class NativePrecommitVerdict : std::uint8_t {
    Admit = 0,
    Proceed = Admit,
    Refuse = 1,
    AdmitWithHostMargin = 2,
};

/// Ephemeral factual view of one kernel-issued liquidation before its units
/// are fixed. `position` is the physical book being liquidated, `mark` the
/// sizing price the kernel measured the breach at, `equity` the marked equity
/// there and `required` the maintenance requirement of the whole position at
/// that same mark. A host that answers with a value owns the slice quantity.
struct NativeMarginCallView {
    NativePhysicalPosition position;
    double mark = 0.0;
    double equity = 0.0;
    double required = 0.0;
    native_order::MatchCursor cursor;
};

/// Which kernel check point is about to test the maintenance requirement.
/// BarOpen is the script bar's open, after on_native_bar_open and before the
/// bar's own matching; AfterApplied is the re-arm that follows a point's
/// applied fills, the only mid-path check of a bar walked on its modeled
/// waypoints; IntrabarSample is every later delivered sample of a run whose
/// intrabar path is matched as continuous segments (IntrabarPath::lower_tf
/// with SampleEligibility::ContinuousSegments), which has no whole-bar
/// waypoint model: each is measured at its own price immediately before it
/// is matched, as the bar's first sample is at BarOpen, so a breach inside the
/// bar rests its liquidation at the sample that crossed and the path reaches
/// it there. A one-price distribution path (synthesized, or
/// DistributionSamples) is not offered it -- a request armed at a discrete
/// point is matched only at a later one -- and is checked at its first
/// sample and after fills;
/// Calculation is the script calculation of a CalculationOnly model; FxRoll is
/// a step of the
/// run's declared NativeFxCurve: the first driver point the account converts
/// at a different rate than the point before it, offered immediately before
/// that point is matched, with the price where the walk left it -- the
/// requirement moved though no price did. A run that declares no curve has no
/// such point, and a CalculationOnly model, which measures at its calculation
/// alone, is not offered it. These are the kernel's own points: a broker model
/// that checks somewhere else is a host policy, expressed by suppressing the
/// points it does not share.
enum class NativeMarginCheckKind : std::uint32_t {
    BarOpen = 0,
    AfterApplied = 1,
    Calculation = 2,
    FxRoll = 3,
    IntrabarSample = 4,
};

/// Ephemeral factual view of one kernel check point, offered to the host
/// before the check runs. `mark` is the price the kernel would measure the
/// breach at; the modeled path phase is `cursor.point.path_phase`.
struct NativeMarginCheckPoint {
    NativeMarginCheckKind kind = NativeMarginCheckKind::BarOpen;
    NativePhysicalPosition position;
    double mark = 0.0;
    native_order::MatchCursor cursor;
    /// Whether the model already holds a liquidation resting from an earlier
    /// admitted point. A host that suppresses points -- and therefore owns
    /// when a slice sized on a book that has since shrunk is re-sized -- needs
    /// to tell "re-size the live slice" from "take a new one" apart. The
    /// default host admits every point and never reads this.
    bool liquidation_resting = false;
};

/// Ephemeral factual view of the numbers the kernel is about to compare, at
/// one check point, BEFORE the breach test. `equity` is the marked equity on
/// the model's own basis and `required` the kernel's maintenance requirement
/// of the whole position at `mark`; both are exactly what the kernel would
/// compare if the host answered nullopt.
struct NativeMarginRequirementView {
    NativeMarginCheckKind kind = NativeMarginCheckKind::BarOpen;
    NativePhysicalPosition position;
    double mark = 0.0;
    double equity = 0.0;
    double required = 0.0;
    native_order::MatchCursor cursor;
};

/// The host's answer to one requirement view. `required` and `equity` replace
/// the kernel's two numbers for this check point only -- they are a broker's
/// money rule (a rounded requirement, a fee-adjusted equity), never a second
/// account. `force_breach` makes the kernel proceed past `required > equity`
/// even when the answered numbers do not meet it; the sizing policy and
/// resolve_margin_call_units then decide the slice as usual.
struct NativeMarginDecision {
    double required = 0.0;
    double equity = 0.0;
    bool force_breach = false;
};

/// Which trigger of an anchored leg the owner's fill is about to supply.
enum class NativeAnchoredTrigger : std::uint8_t {
    Limit = 0,
    Stop = 1,
    TrailArm = 2,
};

/// Ephemeral read-only facts of one anchored-leg materialization (L7b),
/// offered to the host exactly once, before the ArmedEvent is built. `owner`
/// is the request whose fill arms the leg, `owner_applied_ordinal` that fill's
/// ExecutionAppliedEvent, `owner_lot_incarnation` the lot it opened,
/// `owner_fill_price` its resolved price and `owner_cursor` its cursor. `leg`
/// is the anchored request, `leg_side` the side it trades on (a closing leg
/// trades against the lot the fill opened), `trigger` which trigger receives
/// the level, `offset` the anchor's resolved offset in price units,
/// `price_tick` the run's tick (0 when the run has none) and `kernel_level`
/// the level the kernel would install: fill + offset after the anchor's own
/// rounding. A host that answers with a value owns the installed level; the
/// kernel's representability check still applies.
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

/// The run's generic risk ledger (L9), as the kernel holds it. Every field is
/// zero / absent for a run that declares no NativeRunSpec::risk.
///
/// `blocked` is whether openings are refused right now, and `reason` names the
/// limit that did it — a drawdown or consecutive-loss-days block lasts to the
/// end of the run, the two intraday blocks to the end of their own day.
/// `day_ordinal` is the risk day the ledger is on (the spec's own day basis),
/// `fills_today` the applied fills counted in it, `consecutive_loss_days` the
/// streak of days that closed with a realized loss, `peak_equity` the running
/// peak of the marked equity and `day_open_equity` the equity the current day
/// opened at. `has_day` is false before the first evaluated point.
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

/// Read-only projection of a live generic Trail request. Before its arm is
/// reached, activated is false and the numeric/ordinal fields are zero. Once
/// armed, best_price and current_level are the exact raw matcher values and
/// activation_ordinal identifies the TrailArm event that began tracking.
struct NativeTrailState {
    bool activated = false;
    double best_price = 0.0;
    double current_level = 0.0;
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
/// readiness of execution::Status::UnrepresentableQuantity is a quantity the
/// settlement cannot book exactly on this book, which execute_current answers
/// as a MatchRejectedEvent with MatchRejectReason::UnrepresentableQuantity;
/// the run goes on. The request core's check that the fill can be taken off
/// the request's own units, and the quantity grid's re-check of a boundary
/// Reduce, are made at execution only, so a request whose preview is Applied
/// can still be refused that way.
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

/// Borrowed begin-call facts. The bar/input/syminfo/override pointers expire when
/// prepare_native_begin returns; retained configuration must copy them by
/// value (for example into NativeRunSpec::intrabar).
struct NativeBeginArgs {
    const Bar* bars = nullptr;
    int n = 0;
    std::string input_tf;
    std::string script_tf;
    bool bar_magnifier = false;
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
    /// Which public overload began the run: the bare run(bars, n) lifecycle
    /// (true) or a timeframe-aware / magnified / stream begin (false).  A host
    /// may keep lifecycle surfaces (for example its higher-timeframe series
    /// evaluators) off for the bare overload; empty timeframes alone do not
    /// identify it, they only request auto-detection.
    bool simple_run = false;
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
/// OrderFill is one recalculation at the cursor of an applied execution
/// (NativeCalculationTrigger::BarCloseAndFills and above) and carries that
/// event as its cause. Tick is one recalculation at a modeled path point or
/// an observed print (NativeCalculationTrigger::EveryModeledPoint). SubBar is
/// reserved: a lower-timeframe sub-bar has its own hook, on_native_sub_bar,
/// and is never delivered through on_native_recalculate.
enum class NativeCalculationReason : std::uint8_t {
    BarClose = 0,
    OrderFill = 1,
    Tick = 2,
    SubBar = 3,
};

// Most-derived native strategy host. Binds NativeExecutionConsumer in the
// protected engine constructor. Noncopyable and nonmovable. Lives in the
// same inline engine epoch as BacktestEngine so old-header/new-library
// linkage cannot resolve an unversioned constructor against a different
// base layout.
#define PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V20 1
/// The public native host: an abstract subclass of BacktestEngine with no
/// PineScript on it. Subclass it, override on_native_bar (the only pure-virtual),
/// configure_native(spec), then run() or the stream_* family. Noncopyable and
/// nonmovable: the constructor binds the native consumer, and there is no
/// attach/replace switch. Do not override the inherited on_bar (it is final) and
/// do not write protected engine fields. The whole surface, feature by feature, is
/// docs/pages/native-engine.md; a worked host is examples/native/hello_kernel.cpp.
class NativeStrategyHost : public BacktestEngine {
public:
    NativeStrategyHost();
    NativeStrategyHost(const NativeStrategyHost&) = delete;
    NativeStrategyHost& operator=(const NativeStrategyHost&) = delete;
    NativeStrategyHost(NativeStrategyHost&&) = delete;
    NativeStrategyHost& operator=(NativeStrategyHost&&) = delete;
    ~NativeStrategyHost() override;

    /// The engine's own bar entry, taken over by the native consumer and sealed. A
    /// native host calculates in on_native_bar; this override is what makes overriding
    /// on_bar a compile error rather than a silently dead callback.
    void on_bar(const Bar& bar) final;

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
    /// point. inspect_current_execution/execute_current are legal here.
    virtual void on_native_tick(const Bar&, const NativeTickContext&) {}
    /// One completed bucket of a declared higher-timeframe subscription,
    /// delivered on an accepted input bar before that input is aggregated,
    /// matched or calculated. Never called for a spec whose `subscriptions`
    /// are empty. native_series_bar() already answers with this bar here.
    /// A series built from the auxiliary feed may deliver several buckets on
    /// one input, oldest first.
    virtual void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext&) {}
    /// Precedes the matching pass at the script bar's open decision point.
    /// inspect_current_execution/execute_current are legal in this hook. A host
    /// that has none says so: declare_native_bar_open_hook(false).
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
    /// reason OrderFill: one recalculation at an applied execution's cursor,
    /// driven from the applied-notification drain after that event's
    /// on_native_applied and bounded by
    /// NativeRunSpec::max_recalculations_per_point. `cause` is that event and
    /// is valid only for this call. reason Tick: one recalculation at a
    /// modeled path point or an observed print, with a null cause.
    ///
    /// `bar` is the bar the calculation is about: the script bar under
    /// delivery in batch, the print's value bar for a stream Tick. It is the
    /// COMPLETE script bar even mid-path; current_partial_bar() is the
    /// lookahead-free bar so far, through the last path point consumed (at an
    /// OrderFill inside a segment, the segment's origin). Commands and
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

    /// The calculate-on-fill hook: offered once per applied execution, FIFO, after the
    /// account record and the group/owner/dependency drains. Commands are legal here,
    /// and a request born here is eligible on the remaining path suffix of a
    /// continuous segment. Event values stay valid for the call. Throwing latches
    /// CallbackException. C spelling: pf_native_callbacks_v1::on_applied.
    virtual void on_native_applied(const native_order::ExecutionAppliedEvent&,
                                   const NativeDecisionContext&) {}

    /// The fill-terms hook, consulted at every matching candidate. Return a resolved
    /// price, and units for an unresolved HostSized request; the default is the
    /// identity price with no units, which is what every bare host wants. Answering no
    /// units for a HostSized candidate is MatchRejectReason::TermsUnresolved. It does
    /// not supply a second matcher, book or cash path. C spelling: on_execution_terms
    /// (price, shape, grid) and on_close_units (a host-sized close's units only).
    virtual native_order::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const {
        return {facts.default_resolved_price, std::nullopt,
                native_order::OpeningShape::Transact};
    }
    /// The last gate before a physical effect, offered once per Applied-ready attempt
    /// and never during inspect_current_execution. Proceed takes the kernel's own
    /// path, Refuse records a nonfinancial HostPrecommit rejection, and
    /// AdmitWithHostMargin hands that one opening margin check to the host. The
    /// default proceeds; a host that keeps it says so:
    /// declare_native_precommit_hook(false). C spelling:
    /// pf_native_callbacks_v1::on_precommit, the view flattened into
    /// pf_native_precommit_view_v1.
    virtual NativePrecommitVerdict validate_execution_precommit(
            const NativePrecommitView&) const {
        return NativePrecommitVerdict::Admit;
    }

    /// Consulted at EVERY kernel check point, BEFORE the breach test, exactly
    /// as resolve_execution_terms is consulted before a fill is booked. The
    /// kernel still owns the mechanism -- the level solve, the check points,
    /// the kernel-originated request, its Superseded re-pricing, the receipt
    /// and on_native_margin_call; this hook only supplies the two numbers that
    /// comparison is made of, where brokers legitimately differ. nullopt keeps
    /// the kernel's own. A host may therefore raise a call the kernel would
    /// not make (a rounded requirement, a fee-adjusted equity, force_breach)
    /// or veto one it would (answer numbers that do not breach). Source-
    /// language money quirks -- TradingView's ten-significant-digit rounding,
    /// for one -- belong in this hook, never in the run spec.
    virtual std::optional<NativeMarginDecision> resolve_margin_requirement(
            const NativeMarginRequirementView&) const {
        return std::nullopt;
    }
    /// Consulted at each kernel check point before anything is evaluated. A
    /// host whose broker model does not check there answers false, and the
    /// kernel does not evaluate, re-arm or withdraw at that point: the margin
    /// state is left exactly as the last admitted check point left it.
    /// Every point the run's check mode reaches is offered, including the ones
    /// where the book is flat or the live side has no maintenance fraction --
    /// withdrawing a resting liquidation is part of the check. CalculationOnly
    /// rests nothing, so it offers only the points it could act on.
    virtual bool margin_check_allowed(const NativeMarginCheckPoint&) const {
        return true;
    }
    /// The kernel's own liquidation sizing, offered to the host before the
    /// reduction rests. Returning nullopt keeps the run spec's sizing policy;
    /// a returned value is clamped into (0, held] and wins over it. It keeps
    /// the last word on units, including over a forced breach.
    virtual std::optional<double> resolve_margin_call_units(
            const NativeMarginCallView&) const {
        return std::nullopt;
    }
    /// A kernel-issued liquidation that filled. It is delivered after the
    /// ordinary on_native_applied for the same fill, with the same cursor.
    virtual void on_native_margin_call(const native_order::MarginCallEvent&) {}

    /// The level an anchored leg (FromOwnerFill) is about to be armed at,
    /// offered to the host exactly once per materialization, before the
    /// ArmedEvent is built. Returning nullopt installs the kernel level
    /// (fill + offset after the anchor's rounding); a returned value is the
    /// level to install, still subject to the kernel's representability
    /// check, whose failure is the existing PreparationError path. The
    /// mechanism (the arm, the once-only materialization, the ArmedEvent,
    /// matching) stays the kernel's; only the policy of where the level sits
    /// is the host's, exactly as resolve_execution_terms owns the fill price.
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

    /// Which of two optional hooks this host implements (the optional-hook and quiet-point changes). A host
    /// that declares nothing implements both, which is every host written before
    /// the declarations existed; a declaration stands, across runs, until the
    /// host makes another. Neither moves a value: each lets the kernel skip work
    /// whose only reader is a hook the host does not have.
    ///
    /// declare_native_bar_open_hook(false): on_native_bar_open does nothing, so
    /// the kernel does not call it. It keeps every effect of the call's boundary
    /// that is its own -- the decision context, the point's epoch, the complete
    /// bar at the point's instant, the abort check and the drain of the applied
    /// notifications -- so the run is the run of a host whose hook is empty. C
    /// spelling: a pf_native_callbacks_v1 without on_bar_open declares it.
    void declare_native_bar_open_hook(bool implemented);
    /// declare_native_precommit_hook(false): validate_execution_precommit is the
    /// default admission, so the kernel does not consult it, and builds the
    /// settlement preview it would have been shown (prepare, then project) only
    /// for a host that owns lot excursions, whose closed_lot_excursion every
    /// closing row of that preview consults. The abort check that follows the
    /// hook is kept. C spelling: a pf_native_callbacks_v1 without on_precommit
    /// declares it.
    void declare_native_precommit_hook(bool implemented);

    /// The bar so far, folded from the path points this script bar has
    /// already consumed: open of its first point, running high/low, close at
    /// the last point consumed. A discrete point — the open of the bar or of a
    /// sub-bar, a distribution sample, an observed print — is folded before
    /// its callbacks run, so there the bar closes at the cursor. A fill inside
    /// a segment (a trigger crossed between two path points) comes before the
    /// walk reaches the segment's destination: its on_native_applied and its
    /// OrderFill recalculation read a bar that still ends at the segment's
    /// origin and does not hold the fill price. It never runs ahead of the
    /// cursor. Volume is the activity actually consumed so far — the completed
    /// lower-timeframe sub-bars of an intrabar path, or the prints of an
    /// observed stream — and stays 0 for a modeled path with no intrabar
    /// volume of its own. Valid in the bar-open, applied, tick, sub-bar and
    /// recalculation callbacks; nullopt outside a path walk, including in the
    /// bar's own close calculation, where the host already holds the complete
    /// bar.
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
    /// the current level and the ordinal it activated at. nullopt when the handle is
    /// not a live trail. C spelling: strategy_native_trail_state_v1, with
    /// PF_NATIVE_ABSENT for the empty. Pinned by tests/test_native_trail_state_l5k.cpp.
    std::optional<NativeTrailState> trail_state(
        const native_order::RequestHandle& target) const;
    /// A read-only preview of a current execution: the settlement readiness, any typed
    /// refusal or terms outcome, and the ordered closed-row P&L for an Applied-ready
    /// command. It is never an apply token — execute_current revalidates, and editing
    /// the preview cannot authorize or alter a fill. No C spelling in 1.0 (C-SURFACE-2,
    /// 1.1.0): strategy_native_execute_current_v1 applies the command, so it is no preview.
    NativeCurrentExecutionPreview inspect_current_execution(const NativeCurrentExecution&) const;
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

    /// Append one kernel-owned equity point at this host's report mark.
    /// Returns true only in a running KernelRecordedAtHostMarks run; false
    /// changes nothing. Call at the desired mark inside a native callback.
    /// This is reporting only: it does not book cash or place an order. A
    /// host that records per-point broker hashes still owns those hash rows.
    /// No C spelling: the C spec cannot select KernelRecordedAtHostMarks.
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

    /// The only setup call. Copies the candidate spec, normalizes it and stages it
    /// atomically: Unconfigured or a Completed run with a larger run number becomes
    /// Ready, and a refusal is Failed with no partial apply. Calling it again while
    /// Ready is a Contract failure — use a new host to change unconsumed setup. C spelling:
    /// strategy_configure_native_v1 / _ext_v1, typed refusal _ext_result_v1.
    NativeSetupResult configure_native(const NativeRunSpec& spec);
    /// Stage the run's immutable FX epoch, legal only while Ready. Parallel
    /// timestamp/rate arrays of equal length, strictly increasing timestamps, finite
    /// positive rates; an empty curve clears it and restores the scalar account_fx
    /// fallback. Refused with WrongPhase once the run is Running. C spelling:
    /// strategy_configure_native_fx_curve_v1, typed refusal _fx_curve_ext_v1.
    NativeFxCurveSetupResult configure_native_fx_curve(const NativeFxCurve& curve);
    /// The whole run state as one owning read. The only observation of the lifecycle
    /// and of the durable failure; last_error() is presentation text beside it. C
    /// spelling: strategy_native_state_v1.
    NativeStateView native_state() const;

    /// Accept one complete request. Answers Accepted with a timeline ordinal and a
    /// RequestHandle, or Rejected with a rejection ordinal and a reason. Acceptance is
    /// not a fill: no lot and no fee moves here. Legal from a native callback in
    /// Batch/Warmup/Realtime, or between realtime inputs on the same thread. C
    /// spelling: strategy_native_submit_v1.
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
    /// Replace with options. ReplaceOptions{retain_trigger_state = true} carries the
    /// predecessor's live trigger state — a tracking trail's best, an already active
    /// stop — into the successor instead of restarting it. Predecessor and successor
    /// must hold the same trigger alternative, and a retained best must still produce
    /// a representable level; otherwise the replacement is rejected and the
    /// predecessor stays live. keep_handle re-prices the request in place: the
    /// answer's successor is the target itself, its waiting children and roster
    /// entries stay, and it ranks as the newest request, where a successor would.
    /// keep_binding lets a close bound to the book keep that binding when the book
    /// still has it at the successor's first evaluation, with no CloseBound event.
    /// No C spelling: the C replace takes no options.
    native_order::ReplaceResult replace(const native_order::RequestHandle& target,
                                        const native_order::Request& request,
                                        native_order::ReplaceOptions options);
    /// Cancel one live request by handle. A live request becomes Cancelled; a same-run
    /// absent, replaced or already terminal handle is NotWorking; a foreign or
    /// malformed handle is InvalidHandle. Every outcome is an event. C spelling:
    /// strategy_native_cancel_v1.
    native_order::CancelResult cancel(const native_order::RequestHandle& target);
    /// Working-book snapshot and bulk cancellation. cancel_all returns how
    /// many requests left the book (one CancelledEvent each, dependants
    /// included); cancel_where cancels exactly the live requests carrying that
    /// comment and returns how many of them it cancelled.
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
    /// Withdraw exactly the live requests carrying this comment, and answer how many
    /// of those left the book. An unknown comment is not a command. The comment is
    /// free host text the kernel only copies and compares, and it is not indexed: this
    /// walks the live book once, exactly as cancel_all does.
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
    /// The account's equity marked at this price: the realized balance plus every open
    /// lot's own fee-net term, which is exactly what native_open_lots(mark) sums. It
    /// moves nothing. C spelling: strategy_native_marked_equity_v1.
    double native_marked_equity(double mark) const;
    /// The units a kernel-sized intent resolves to under this run's spec at a
    /// sizing price, a marked equity and an account FX rate -- as a pure query.
    /// units = cash / (price * point_value * fx), cash the basis value or
    /// fraction * equity, net of the percent fee reserve when the intent asks
    /// for it, then the intent's grid policy: this is the same function the
    /// kernel runs at acceptance (SizeTime::AtAcceptance) and at the candidate
    /// (AtMatch), so a host that gates a command on its quantity before it
    /// submits reads the number here rather than keeping its own copy of the
    /// conversion. nullopt when the run is not configured or the basis is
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
    /// (byte-identical literals), an undetected timeframe, or no configured spec.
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
    /// once each through a running digest (pineforge-broker-state/v19). A row is final
    /// once the applied notification of the execution that booked it has returned; a
    /// host may amend it until then. A host that amends or reorders a final row names
    /// the first row it changed here, before the next hash read, and the kernel folds
    /// the rows from there again. Debug builds re-fold every digested row at a run's end
    /// and abort if one changed unannounced.
    void native_closed_rows_amended(std::size_t first_row);

    friend class NativeExecutionConsumer;

protected:
    // Native hosts use the engine's unpresented report values by default.
    // A host adding a whole-array presenter must override this eligibility.
    bool report_presenter_supports_non_full() const noexcept override { return true; }
    // broker_state_hash() folds the continuation the kernel latched at the
    // run's last script report point (NativeReportPolicy::KernelRecorded), so a
    // finished run answers its last per-bar row's value, recording on or off.
    // Before the first point, and under a policy whose host owns the report
    // cadence, it folds the live continuation.
    std::uint64_t broker_state_hash_projection() const override;
};

}  // inline namespace engine_script_run_v20
}  // namespace pineforge
