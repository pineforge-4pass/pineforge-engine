#pragma once

// Pine-only lowering facts. This header deliberately sits above the generic
// native-host surface: no native kernel type learns a Pine source identifier,
// sizing convention, or lifecycle vocabulary from it.
#include <pineforge/native_host.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_projection.hpp>
#include <pineforge/compat/pine/exit_activation.hpp>
#include <pineforge/exit_leg_lifecycle.hpp>
#include <pineforge/compat/pine/intraday_cap.hpp>
#include <pineforge/compat/pine/order_birth.hpp>
#include <pineforge/compat/pine/order_priority.hpp>
#include <pineforge/reservation_expansion.hpp>
#include <pineforge/source/market_admission.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/detail/disk_resident_id_table.hpp>
#include <pineforge/detail/id_pair_store.hpp>
#include <pineforge/detail/adapter_exposure_storage.hpp>
#include <pineforge/detail/scratch_sequence.hpp>
#include <pineforge/source/exit_scratch.hpp>
#include <pineforge/source/memlink_b.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <array>
namespace pineforge::source {

// Pine entry ids and from_entry values are source strings, never a
// kernel-owned identifier type.
using SourceId = std::string;

class PineStrategyHost;
class PineScheduler;
namespace detail {
struct StagedValues;
class PositionTailSpill;
class PositionTailSummary;
struct CommandScratchRun;
std::shared_ptr<ExitScratchContext> make_snapshot_scratch();
}

// Fold pending queues and running digests of append-only logs. The host
// folds its order link separately.
inline constexpr char kSourceAdapterDomain[] = "pineforge-source-adapter/v5";

// The adapter's forced-close vocabulary. These strings are TradingView report
// shape, so they are written and read entirely inside the source layer: the
// kernel records execution::CloseCause instead of decoding them; the source
// layer supplies the corresponding report labels.
inline constexpr char kMarginCallLabel[] = "__margin_call__";
inline constexpr char kIntradayLossComment[] = "Close Position (Max intraday Loss)";
inline constexpr char kMaxDrawdownComment[] = "Close Position (Max Drawdown)";
// The published C contract matched this PREFIX, not the whole comment, so the
// classifier keeps matching the prefix.
inline constexpr char kFillCapCommentPrefix[] =
    "Close Position (Max number of filled orders";

// TradingView's calc_on_order_fills cascade guard. It is a Pine literal, not a
// kernel default: project() hands it to the generic cadence as
// NativeRunSpec::max_recalculations_per_point, and the adapter's own first-open
// execution chain keeps refusing at the same count.
inline constexpr std::uint32_t kCoofLoopGuard = 1U << 20;

enum class PineVaripStorage : std::uint8_t { Unknown, OutsideStore, StoreBacked };

struct PineStrategyConfig {
    bool process_orders_on_close = false;
    bool calc_on_order_fills = false;
    double initial_capital = 1000000.0;
    int default_qty_type = static_cast<int>(QtyType::FIXED);
    double default_qty_value = 1.0;
    int pyramiding = 1;
    double commission_value = 0.0;
    int commission_type = static_cast<int>(CommissionType::PERCENT);
    int slippage = 0;
    double margin_long = std::numeric_limits<double>::quiet_NaN();
    double margin_short = std::numeric_limits<double>::quiet_NaN();
    bool close_entries_rule_any = false;
    bool src_series_active = false;
    int backtest_fill_limits_assumption = 0;
    PineVaripStorage varip_storage = PineVaripStorage::Unknown;
    bool calc_on_every_history_tick = false;
    // A run setting, not a declaration: only the max_unfilled_orders override
    // changes it, and project() hands it to NativeRunSpec::max_unfilled_orders.
    std::uint64_t max_unfilled_orders = order_machine::kDefaultMaxUnfilledOrders;

    // A written margin, including zero or 100, wins on its own side.
    // An omitted margin uses the symbol's positive rate, or 100 if it has none.
    PineStrategyConfig with_margins(
            const std::unordered_map<std::string, double>* symbol = nullptr) const {
        const auto percent = [symbol](double declared, const char* key) {
            if (!std::isnan(declared)) return declared;
            if (symbol && !symbol->empty()) {
                const auto it = symbol->find(key);
                if (it != symbol->end() && std::isfinite(it->second) && it->second > 0)
                    return it->second;
            }
            return 100.0;
        };
        auto result = *this;
        result.margin_long = percent(margin_long, "margin_long");
        result.margin_short = percent(margin_short, "margin_short");
        return result;
    }
};

struct StrategyOverrides {
    double initial_capital = std::numeric_limits<double>::quiet_NaN();
    double commission_value = std::numeric_limits<double>::quiet_NaN();
    double default_qty_value = std::numeric_limits<double>::quiet_NaN();
    int pyramiding = -1;
    int slippage = -1;
    int commission_type = -1;
    int default_qty_type = -1;
    int process_orders_on_close = -1;
    int calc_on_order_fills = -1;
    int close_entries_rule = -1;
    // Negative leaves the run's cap on unfilled orders at its default.
    std::int64_t max_unfilled_orders = -1;
};

// One installed feed of another symbol as the adapter folds it (hash_state):
// its key and its sizes. Its bars are never staged here: the host hands
// them to the projected spec for its configure.
struct StagedInstrumentFeed {
    std::string instrument{};
    std::string tf{};
    std::uint64_t bars = 0;
    std::uint64_t columns = 0;
};

// Value snapshot supplied by PineStrategyHost at the begin boundary. It owns
// every source-side value the adapter needs to form a run spec; none of these
// values are retained by generic native code.
struct StagedConfiguration {
    SymInfo syminfo{};
    InputsMap inputs{};
    std::string chart_timezone{};
    double account_fx = 1.0;
    std::vector<std::int64_t> account_fx_effective_from_ms{};
    std::vector<double> account_fx_per_quote{};
    std::optional<double> quantity_grid{};
    // Other symbols' feeds the host installed for its request sites,
    // by key and size; the host lends their bars to the spec.
    std::vector<StagedInstrumentFeed> instrument_feeds{};
};

enum class PineOrderFamily : std::uint8_t {
    Entry = 0,
    Close = 1,
    CloseAll = 2,
    ExitLimit = 3,
    ExitStop = 4,
    ExitTrail = 5,
    Order = 6,
    Margin = 7,
    Risk = 8,
};

struct PineExitLevels {
    double limit = std::numeric_limits<double>::quiet_NaN();
    double stop = std::numeric_limits<double>::quiet_NaN();
    double trail_points = std::numeric_limits<double>::quiet_NaN();
    double trail_offset = std::numeric_limits<double>::quiet_NaN();
    double trail_price = std::numeric_limits<double>::quiet_NaN();
    double profit_ticks = std::numeric_limits<double>::quiet_NaN();
    double loss_ticks = std::numeric_limits<double>::quiet_NaN();
};

enum class PineCancellationCause : std::int32_t {
    None = 0,
    Replacement = 1,
    Dependency = 2,
    Admission = 3,
    Explicit = 4,
};

struct PineCancellationReceipt {
    PineCancellationCause cause = PineCancellationCause::None;
    std::int32_t state = 0;
    std::int32_t close_claim_release = 0;
    std::uint64_t source_incarnation = 0;
    std::int64_t source_sequence = 0;
    std::uint64_t target_incarnation = 0;
    std::int64_t target_owner = 0;
    std::uint64_t target_revision = 0;
    double close_claim_consumed = std::numeric_limits<double>::quiet_NaN();
    double close_claim_retired = std::numeric_limits<double>::quiet_NaN();

    bool empty() const noexcept {
        return cause == PineCancellationCause::None && !state && !close_claim_release
            && !source_incarnation && !source_sequence && !target_incarnation
            && !target_owner && !target_revision
            && std::isnan(close_claim_consumed) && std::isnan(close_claim_retired);
    }
};

namespace detail {
void hash_cancellation(BrokerStateHashSink&, const PineCancellationReceipt&);
}

struct PineSizingSnapshot {
    double equity = std::numeric_limits<double>::quiet_NaN();
    double price = std::numeric_limits<double>::quiet_NaN();
    double fx = std::numeric_limits<double>::quiet_NaN();
    double mark = std::numeric_limits<double>::quiet_NaN();
    double frozen_units = std::numeric_limits<double>::quiet_NaN();
    bool at_fill = false;
    // Marked equity includes all paid fees. Opening orders use this
    // balance at the calling close for both the budget and the size.
    double strategy_equity = std::numeric_limits<double>::quiet_NaN();
    // Captured with the signal, before any deferred submission. Zero is
    // the ordinary chart-close schedule.
    std::uint64_t placement_evaluation = 0;
};

// Placement evidence embedded in queued commands and scratch payloads.
struct PlacementSnapshot {
    PineOrderFamily family = PineOrderFamily::Entry;
    SourceId source_id{};
    SourceId from_entry{};
    std::string comment{};
    std::string oca_name{};
    int oca_type = 0;
    int qty_type = -1;
    double requested_qty = std::numeric_limits<double>::quiet_NaN();
    // Live projection of a generic OCA reduction.  The original source
    // operand above remains immutable; this receipt-backed value is only for
    // the public pending projection.
    double projection_remaining_qty = std::numeric_limits<double>::quiet_NaN();
    double qty_percent = std::numeric_limits<double>::quiet_NaN();
    // The exit's percentage before sizing; 100 means all. A units request
    // or an older placement without a recorded request leaves this absent.
    double requested_qty_percent = std::numeric_limits<double>::quiet_NaN();
    bool is_long = true;
    bool immediately = false;
    bool opening = false;
    // A terminal Applied fill of an origin-free limit with no protection or
    // replacement definition. Only K1's narrow filled-limit exception needs
    // this receipt. A new incarnation clears it even on a copied lifecycle.
    bool filled_exit = false;
    bool deferred_cohort = false;
    bool reservation_deferred_to_pending_entry = false;
    // A strategy.exit issued while its from_entry had neither an open trade
    // nor an entry order waiting to fill, which TradingView voids. Its request
    // waits in the book as before; the entry's opening withdraws it
    // (withdraw_void_exits), and a re-issue made once the entry exists takes
    // a new place in the exit queue rather than this one's.
    bool void_issue = false;
    // A strategy.exit without from_entry called while no position was held
    // and no entry order of any id was working, which TradingView voids too
    // (MarginOpeningSwitches::void_flat_global_exit). Its request waits in
    // the book as a void call's does; a market entry's opening check never
    // gives way to it and its fill withdraws it, a stop or limit entry's
    // fill clears the flag (settle_void_global_exits).
    bool void_global_issue = false;
    // A strategy.exit called while the position was open and its from_entry
    // held no lot but had an entry order working: TradingView binds it to the
    // entry id, so it waits for that id's next fill through closes, the flat
    // and a cancel and re-entry of the id. Cleared when the id fills, which
    // binds the exit to that fill's lot.
    bool pending_bound_exit = false;
    // The opening that owns this leg and the units it can close. A tick
    // bracket takes its level from that opening; a named percentage target
    // takes its quantity from it. FIFO can book either against an older lot.
    // A pending add keeps the same identity when its fill arms the leg.
    // Orders without per-opening sizing or pricing have an origin of zero.
    std::uint64_t per_entry_origin = 0;
    double per_entry_units = std::numeric_limits<double>::quiet_NaN();
    // Sized when it was placed and executed as a plain market transaction:
    // a margin call or close whose position shrank before it filled crosses
    // zero and opens the difference on the other side
    // (close_point_margin_call).
    bool crosses_zero = false;
    // A follow-up unit queued at a close for the next open: the fill of the
    // call it follows (close_point_follow_up).
    double follow_up_fill = std::numeric_limits<double>::quiet_NaN();
    // A call rested at a path point before the bar's adverse extreme
    // (schedule_margin_call_path).
    bool waypoint_margin_call = false;
    bool fixed_exit_reservation = false;
    bool frozen_market_instruction = false;
    double frozen_market_own_units = std::numeric_limits<double>::quiet_NaN();
    double frozen_market_transaction_units = std::numeric_limits<double>::quiet_NaN();
    bool frozen_market_targeted_close = false;
    bool frozen_market_target_was_long = false;
    // Command-boundary facts read immutably by the fill-time terms and
    // precommit policies.
    bool direction_gate = false;
    bool affordability_policy_active = false;
    bool affordability_close_only = false;
    bool rounded_signal_cost_close_only = false;
    bool reverse_to = false;
    bool replaced_opening = false;
    bool replacement_predecessor_market = false;
    bool terms_priced_reverse = false;
    double frozen_reversal_transaction = std::numeric_limits<double>::quiet_NaN();
    // One book opening at the command: positive while its lots are open,
    // negative after they close, zero before the first opening. This lets
    // a resting order measure elapsed openings without binding to closed lots.
    std::int64_t opening_at_placement = 0;
    void capture_cycle(std::int64_t live, std::int64_t last_opened) noexcept {
        opening_at_placement = live ? live : -last_opened;
    }
    std::int64_t placement_cycle() const noexcept {
        return std::max<std::int64_t>(0, opening_at_placement);
    }
    std::int64_t last_opening_at_placement() const noexcept {
        return std::abs(opening_at_placement);
    }
    std::uint64_t sequential_group = 0;
    std::uint8_t sequential_rank = 0;
    bool has_full_entry_bracket = false;
    // A close can name the opening that supersedes it. An entry has no close parent.
    native_order::RequestHandle paired_reversal_parent{};
    native_order::RequestHandle preserved_by_close_all{};
    std::int32_t preserved_close_all_bar = -1;
    // Explicit bracket legs retain the source opening provenance that caused
    // their submission.  A pending parent rejected at a later candidate can
    // then retire only its own deferred legs.
    native_order::RequestHandle bracket_origin{};
    // This placement required the fresh-origin exception at exit admission.
    // Copies retain the fact; an ordinary or full reissue recomputes it.
    bool fresh_origin_bypass = false;
    std::uint64_t source_sequence = 0;
    std::uint64_t command_ordinal = 0;
    std::uint64_t placement_open_epoch = 0;
    // Command-boundary order is retained separately from native submission
    // order: deferred source commands may materialize after a later command.
    std::uint64_t command_sequence = 0;
    // Source close-callsite lowering facts. They describe one admitted
    // script-evaluation command; the native request remains the sole
    // executable order. `close_first_id` is the id the fill books against in
    // the close ledger (book_close_ledger): the first call of the call site
    // on the bar, whatever id a later call of the site sized the order for.
    std::uint64_t close_callsite_token = 0;
    std::uint32_t close_batch_calls = 0;
    SourceId close_first_id{};
    // Split the signed price exposure by side. Its magnitude is fixed
    // at the call, as are the three separate rate factors.
    double send_close = 0.0;
    double short_margin_per_price_unit = 0.0;
    // Equity at the sending close, net of lots already held on the
    // order's side. Zero is a real budget.
    double send_close_equity = std::numeric_limits<double>::quiet_NaN();
    bool close_retire_ledger_whole = false;
    double long_margin_per_price_unit = 0.0;
    std::int64_t placement_script_open_ms = 0;
    std::int64_t placement_sub_open_ms = 0;
    // Immutable C-row projection facts.  These are source placement facts,
    // not a second executable order: the native request remains the sole
    // owner of matching, trigger state, and terminal receipts.
    std::int32_t projection_created_bar = -1;
    // Set when a source command pinned projection_created_bar itself, so a
    // later submit of the same instance (a bracket leg materialized when its
    // parent entry applies) must not re-stamp it to the submitting bar.
    bool projection_created_bar_pinned = false;
    std::int32_t projection_position_side = static_cast<std::int32_t>(PositionSide::FLAT);
    bool projection_after_close = false;
    // Set when a POOC explicit-qty opposite market entry under pyramiding=0
    // follows both a named strategy.close() and a strategy.cancel() naming an
    // exit leg belonging to that closed entry (#1010, #1131).
    bool pooc_old_exit_cancel_flip = false;
    // A whole close of the opposite position preceded this entry on its bar.
    bool close_first_entry = false;
    bool history_cancel_close = false;
    bool history_whole_lot_close = false;
    // A stored price refusal contributes no projected or executable units.
    bool signal_price_refused = false;
    // Retain both cap fields for stored snapshots and named readback.
    // An entry over the cap no longer creates a snapshot.
    bool projection_over_pyramiding = false;
    bool projection_opposite_market_predecessor = false;
    bool coplaced_stop_over_pyramiding = false;
    std::uint64_t projection_predecessor = 0;
    // The source_sequence of the oldest row reached by following
    // projection_predecessor from this one (this row's own when it has
    // none), fixed when the row is remembered. The chain's
    // older rows may since have been erased, and this is what the terminal
    // explicit-market policy read by walking them.
    std::uint64_t chain_origin_sequence = 0;
    std::uint64_t recreated_after_named_cancelled_entry_incarnation = 0;
    std::uint64_t named_cancel_surviving_exit_incarnation = 0;
    bool retained_parent_topology = false;
    // A flat child declared before a fresh priced parent was already visited
    // (and skipped) by the legacy whole-bar broker pass.  Keep that source
    // chronology outside the native path matcher until the post-calculation
    // point of the parent's fill bar.
    bool defer_until_post_parent_calculation = false;
    bool projection_predecessor_market = false;
    bool projection_predecessor_exit = false;
    bool projection_created_during_coof = false;
    bool projection_coof_at_terminal = false;
    bool projection_coof_mid_bar = false;
    // An adapter-owned immediate source policy may resolve a generic
    // host-sized close at a previously established broker path price.  The
    // request remains owned and settled by the native core; only its
    // immutable terms fact is source-specific.
    double forced_execution_price = std::numeric_limits<double>::quiet_NaN();
    double forced_waypoint_print = std::numeric_limits<double>::quiet_NaN();
    bool coof_open_stop_next_waypoint = false;
    // Reserved for the existing placement layout and digest.
    std::uint8_t market_cascade_depth = 0;
    double projection_default_stop_equity = std::numeric_limits<double>::quiet_NaN();
    double projection_default_stop_signal_close = std::numeric_limits<double>::quiet_NaN();
    double projection_explicit_equity = std::numeric_limits<double>::quiet_NaN();
    double projection_explicit_signal_close = std::numeric_limits<double>::quiet_NaN();
    double projection_affordability_equity = std::numeric_limits<double>::quiet_NaN();
    double projection_affordability_signal_price = std::numeric_limits<double>::quiet_NaN();
    double projection_affordability_held_qty = std::numeric_limits<double>::quiet_NaN();
    PineSizingSnapshot sizing{};
    PineExitLevels exit_levels{};
    // Resolved absolute trail activation used by the source fill policy when
    // trail_points is lowered after its parent opening becomes live.
    double trail_activation_level = std::numeric_limits<double>::quiet_NaN();
    // A source reissue that changes only trail_offset keeps the already-seen
    // raw best while the generic request itself remains live.
    double retained_trail_best = std::numeric_limits<double>::quiet_NaN();
    // Immutable source command observation used by the public admission
    // journal/mirror. It never owns or drives matching.
    MarketAdmissionDraft market_admission{};
    // Source order policy receipts. They are immutable placement/live facts owned by
    // the adapter, never a second executable pending-order representation.
    OrderBirth birth{};
    compat::pine::HistoricalBirthReach birth_reach =
        compat::pine::HistoricalBirthReach::Standard;
    ExitLegActivation leg_activation{};
    compat::pine::ExitActivationPolicy exit_activation{};
    exit_legs::Lifecycle legs{};
    bool restored_after_margin = false;
    ReservationExpansion reservation_expansion{};
    ReservationGrowthSource reservation_growth_source{};
    std::uint64_t reservation_growth_owner_incarnation = 0;
    bool stop_limit_activated = false;
    std::int32_t coof_cascade_seg_i = -1;
    bool coof_cascade_inflight_fires = false;
    bool paired_flat_market_candidate = false;
    double paired_flat_market_own_qty = std::numeric_limits<double>::quiet_NaN();
    double paired_flat_market_signal_close = std::numeric_limits<double>::quiet_NaN();
    double paired_flat_market_signal_equity = std::numeric_limits<double>::quiet_NaN();
    double paired_flat_market_signal_margin_pct = std::numeric_limits<double>::quiet_NaN();
    double paired_flat_market_signal_pointvalue = std::numeric_limits<double>::quiet_NaN();
    double paired_flat_market_signal_fx = std::numeric_limits<double>::quiet_NaN();
    std::int64_t paired_flat_market_peer_seq = 0;
    double paired_flat_market_transaction_qty = std::numeric_limits<double>::quiet_NaN();
    std::int32_t signal_close_mc_bar = -1;
    std::uint64_t signal_close_mc_entry_incarnation = 0;
    std::uint64_t signal_close_mc_fill_seq = 0;
    double signal_close_mc_remaining_qty = std::numeric_limits<double>::quiet_NaN();
    bool pooc_global_full_exit_dynamic_qty = false;
    bool pooc_global_full_exit_tracks_bound_adds = false;
    bool pooc_global_full_exit_bound_add = false;
    PineCancellationReceipt cancellation{};
};

namespace detail {
void charge_snapshot(std::size_t& remaining, const native_order::Request*,
                     const PlacementSnapshot*, const std::string* key);

using RosterBudget = std::shared_ptr<CacheDefaults::LinkWindows::RosterBudget>;

// The public vectors must retain their standard allocator. Observe capacity
// changes at the writer, including the overlap of old and new allocations.
// Erase and pop_back do not free a vector's capacity.
struct RosterCharge {
    RosterBudget budget;
    std::size_t bytes = 0;
    explicit RosterCharge(RosterBudget owner) : budget(std::move(owner)) {}
    RosterCharge(RosterCharge&& other) noexcept
        : budget(other.budget), bytes(std::exchange(other.bytes, 0)) {}
    RosterCharge& operator=(RosterCharge&& other) noexcept {
        if (this != &other) {
            budget->release(bytes);
            budget = other.budget;
            bytes = std::exchange(other.bytes, 0);
        }
        return *this;
    }
    ~RosterCharge() { budget->release(bytes); }

    void replace(std::size_t old_bytes, std::size_t new_bytes) noexcept {
        budget->acquire(new_bytes);
        budget->release(old_bytes);
        bytes = bytes - old_bytes + new_bytes;
    }
    template<class T>
    void append(std::vector<T>& rows, const T& value) {
        const auto before = rows.capacity();
        rows.push_back(value);
        if (rows.capacity() != before) replace(before * sizeof(T), rows.capacity() * sizeof(T));
    }
    template<class T>
    void compact(std::vector<T>& rows) {
        if (rows.empty() || rows.capacity() / 4 > rows.size()) {
            std::vector<T> kept(rows);
            replace(rows.capacity() * sizeof(T), kept.capacity() * sizeof(T));
            kept.swap(rows);
        }
    }
};

// Rebinding this allocator lets the library supply the real sizes of
// hash nodes and bucket arrays, including both arrays during rehash.
template<class T>
struct RosterAllocator {
    using value_type = T;
    using propagate_on_container_move_assignment = std::true_type;
    using propagate_on_container_swap = std::true_type;
    RosterBudget budget;
    explicit RosterAllocator(RosterBudget owner) : budget(std::move(owner)) {}
    RosterAllocator(const RosterAllocator&) noexcept = default;
    RosterAllocator& operator=(const RosterAllocator&) noexcept = default;
    template<class U> RosterAllocator(const RosterAllocator<U>& other) noexcept : budget(other.budget) {}
    T* allocate(std::size_t n) {
        auto* result = std::allocator<T>{}.allocate(n);
        budget->acquire(n * sizeof(T));
        return result;
    }
    void deallocate(T* p, std::size_t n) noexcept {
        std::allocator<T>{}.deallocate(p, n);
        budget->release(n * sizeof(T));
    }
    template<class U> bool operator==(const RosterAllocator<U>& other) const noexcept {
        return budget == other.budget;
    }
    template<class U> bool operator!=(const RosterAllocator<U>& other) const noexcept {
        return !(*this == other);
    }
};
} // namespace detail

// Acceptance-ordered opening roster. size()/digest() describe all accepted
// members; members()/iteration expose the retained window [base(), size()).
// Global positions never change. Indexing outside the retained window is
// an engine_invariant, including historical positions below base().
class OriginRoster {
public:
    using const_iterator = std::vector<native_order::RequestHandle>::const_iterator;
    using const_reverse_iterator =
        std::vector<native_order::RequestHandle>::const_reverse_iterator;

    OriginRoster() : OriginRoster(CacheDefaults::LinkWindows{}) {}
    explicit OriginRoster(const CacheDefaults::LinkWindows& policy)
        : charge_(policy.roster_budget()), positions_(PositionAllocator(charge_.budget)) {}
    OriginRoster(const OriginRoster& other)
        : charge_(other.charge_.budget), items_(other.items_), base_(other.base_),
          positions_(other.positions_), digest_(other.digest_) {
        charge_.replace(0, items_.capacity() * sizeof(native_order::RequestHandle));
        for (const auto& pair : positions_)
            charge_.replace(0, pair.second.capacity() * sizeof(std::size_t));
    }
    OriginRoster& operator=(const OriginRoster& other) {
        if (this != &other) *this = OriginRoster(other);
        return *this;
    }
    OriginRoster(OriginRoster&&) noexcept = default;
    OriginRoster& operator=(OriginRoster&&) noexcept = default;

    void push_back(const native_order::RequestHandle& handle) {
        auto& positions = positions_[handle.incarnation];
        charge_.append(positions, size());
        try {
            charge_.append(items_, handle);
        } catch (...) {
            positions.pop_back();
            throw;
        }
        digest_ = (digest_ ^ handle.incarnation) * 1099511628211ULL;
    }
    // The vector and its native iterators are noexcept borrows, not a
    // replaceable decode page. Another lookup cannot retire their storage.
    const std::vector<native_order::RequestHandle>& members() const noexcept { return items_; }
    // A running digest of the members' incarnations, each
    // folded once, when it was appended.
    std::uint64_t digest() const noexcept { return digest_; }
    static OriginRoster from_retired(std::size_t count, std::uint64_t digest);
    const native_order::RequestHandle& operator[](std::size_t global) const;
    const native_order::RequestHandle& back() const { return (*this)[size() - 1]; }
    bool empty() const noexcept { return size() == 0; }
    std::size_t size() const noexcept { return base_ + items_.size(); }
    const_iterator begin() const noexcept { return items_.begin(); }
    const_iterator end() const noexcept { return items_.end(); }
    const_reverse_iterator rbegin() const noexcept { return items_.rbegin(); }
    const_reverse_iterator rend() const noexcept { return items_.rend(); }
    std::size_t base() const noexcept { return base_; }
    // Ascending global positions of retained entries equal to `handle`.
    template<class Visit>
    void visit_positions_of(const native_order::RequestHandle& handle, Visit visit) const {
        const auto* positions = positions_of(handle.incarnation);
        if (!positions) return;
        for (const auto position : *positions)
            if ((*this)[position] == handle && !visit(position)) return;
    }
    void append_positions_of(const native_order::RequestHandle& handle,
                             std::vector<std::size_t>& out) const;
    // Retire [base(), global); the adapter proves release and reachability.
    void retire_before(std::size_t global);
    // size()/digest() survive retirement; references and iterators may move.
    // empty() describes the logical history, members().empty() the window.

    // Ascending roster positions of the entries carrying `incarnation`, or
    // null when none does. Allocation-free. Simultaneous results point
    // into distinct owned lists; a later lookup releases neither one.
    const std::vector<std::size_t>* positions_of(std::uint64_t incarnation) const noexcept {
        const auto found = positions_.find(incarnation);
        return found == positions_.end() ? nullptr : &found->second;
    }
    std::size_t heap_bytes_estimate() const noexcept {
        auto bytes = items_.capacity() * sizeof(native_order::RequestHandle)
            + positions_.bucket_count() * sizeof(void*);
        for (const auto& row : positions_)
            bytes += sizeof(decltype(positions_)::value_type) + 2 * sizeof(void*)
                + row.second.capacity() * sizeof(std::size_t);
        // The per-run session key inside each handle is a shared run-level
        // object rather than per-row storage. This estimate counts only
        // the handle slots and the incarnation-to-position index above.
        return bytes;
    }

private:
    using PositionAllocator = detail::RosterAllocator<
        std::pair<const std::uint64_t, std::vector<std::size_t>>>;
    detail::RosterCharge charge_;
    std::vector<native_order::RequestHandle> items_;
    std::size_t base_ = 0; // Storage offset; size() already hashes the total.
    std::unordered_map<std::uint64_t, std::vector<std::size_t>, std::hash<std::uint64_t>,
                       std::equal_to<std::uint64_t>, PositionAllocator> positions_;
    std::uint64_t digest_ = 1469598103934665603ULL;
};

// A bracket cancel gets one outcome per accepted leg, in order. Retired
// members between retained handles form a run. When individual identities
// are no longer needed, the run keeps only its position, count, chronology
// and digest. Otherwise the deltas also allow exact member enumeration.
// Consumed-leg facts have their own lifetime, that of the opening.
class BracketRoster {
    static constexpr std::uint64_t kDigestBasis = 1469598103934665603ULL;
    static std::uint64_t fold(std::uint64_t digest, std::uint64_t value) noexcept {
        return (digest ^ value) * 1099511628211ULL;
    }
    using Bytes = detail::MemlinkRows<std::uint8_t>;
    static void put(Bytes& bytes, std::uint64_t& last,
                    std::uint64_t incarnation) {
        const auto delta = incarnation - last;
        std::uint64_t zigzag = (delta << 1) ^ (0ULL - (delta >> 63));
        do {
            std::uint8_t byte = static_cast<std::uint8_t>(zigzag & 0x7FU);
            zigzag >>= 7;
            if (zigzag) byte |= 0x80U;
            bytes.push_back(byte);
        } while (zigzag);
        last = incarnation;
    }
    static std::uint64_t get(const Bytes& bytes, std::size_t& offset,
                             std::uint64_t previous) {
        std::uint64_t zigzag = 0;
        int shift = 0;
        for (;;) {
            const std::uint8_t byte = bytes[offset++];
            zigzag |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
            if (!(byte & 0x80U)) break;
            shift += 7;
        }
        const auto delta = static_cast<std::int64_t>(zigzag >> 1)
            ^ -static_cast<std::int64_t>(zigzag & 1U);
        return previous + static_cast<std::uint64_t>(delta);
    }

    // Erased members between two retained ones: `at` handles of the working
    // tail come before them.
    struct Parked {
        std::size_t at = 0;
        std::size_t count = 0;
        std::uint64_t last = 0;
        std::uint64_t digest = kDigestBasis;
        std::size_t begin = 0;
        std::size_t length = 0;
    };
    // A published generation is immutable. Copies and callbacks can keep
    // reading it while another generation takes its place.
    struct Pages {
        detail::RosterCharge charge;
        detail::MemlinkRows<Parked> runs;
        Bytes bytes;
        std::uint64_t digest;

        Pages(const detail::RosterBudget& budget, std::size_t allowance, std::uint64_t prefix)
            : charge(budget), runs(allowance / 2), bytes(allowance / 2), digest(prefix) {}
        void account() noexcept {
            charge.replace(charge.bytes, runs.resident_bytes() + bytes.resident_bytes());
        }
    };
    std::size_t gap_count() const noexcept { return parked_ ? parked_->runs.size() : 0; }

    // Keep only the last run mutable. Joining a summarized run discards
    // individual deltas but keeps the same count and digest words.
    struct Merge {
        BracketRoster& roster;
        std::shared_ptr<Pages> next;
        Parked tail{};
        explicit Merge(BracketRoster& owner) : roster(owner) {}
        void flush() {
            if (!tail.count) return;
            next->runs.push_back(tail);
            next->digest = fold(fold(fold(next->digest, tail.at), tail.count), tail.digest);
            tail = {};
        }
        void start(std::size_t at) {
            if (!next) {
                const auto& budget = roster.charge_.budget;
                const auto allowance = (budget->window_bytes - roster.page_.bytes) / 4;
                next = std::make_shared<Pages>(budget, std::min(allowance, budget->available_bytes()),
                                               roster.settled_digest_);
            }
            if (tail.at != at) flush();
            if (!tail.count) {
                tail.at = at;
                tail.begin = next->bytes.size();
            }
        }
        void park(std::size_t at, std::uint64_t id, bool keep) {
            start(at);
            if (keep && (!tail.count || tail.length)) {
                put(next->bytes, tail.last, id);
                tail.length = next->bytes.size() - tail.begin;
            } else {
                if (tail.length) next->bytes.truncate(tail.begin);
                tail.length = 0;
                tail.last = id;
            }
            ++tail.count;
            tail.digest = fold(tail.digest, id);
            ++roster.parked_count_;
        }
        void append(std::size_t at, const Parked& from) {
            start(at);
            const auto& bytes = roster.parked_->bytes;
            if (!tail.count) {
                std::array<std::uint8_t, 512> block;
                for (std::size_t i = 0; i < from.length;) {
                    const auto n = std::min(block.size(), from.length - i);
                    bytes.read(from.begin + i, block.data(), n);
                    next->bytes.append(block.data(), n);
                    i += n;
                }
                tail.last = from.last;
                tail.digest = from.digest;
            } else if (!tail.length || !from.length) {
                if (tail.length) next->bytes.truncate(tail.begin);
                tail.digest = fold(fold(tail.digest, from.count), from.digest);
                tail.last = from.last;
            } else {
                std::size_t offset = from.begin;
                std::uint64_t previous = 0;
                for (std::size_t i = 0; i < from.count; ++i) {
                    previous = get(bytes, offset, previous);
                    put(next->bytes, tail.last, previous);
                    tail.digest = fold(tail.digest, previous);
                }
            }
            tail.length = next->bytes.size() - tail.begin;
            tail.count += from.count;
        }
        void publish() {
            flush();
            if (next) next->account();
            roster.parked_ = std::move(next);
        }
    };

    // One materialized working handle shares the roster allowance with
    // the count index. Reuse the slot, but destroy its value as soon as
    // the last iterator releases it. A copied roster starts unpinned.
    struct HotPage {
        using Handle = native_order::RequestHandle;
        struct Slot {
            std::optional<Handle> value;
            std::size_t readers = 0;
        };
        struct Pin {
            std::shared_ptr<Slot> slot;
            const Handle* row = nullptr;

            Pin() = default;
            Pin(const Pin& other) noexcept : slot(other.slot), row(other.row) {
                if (slot) ++slot->readers;
            }
            Pin& operator=(Pin other) noexcept {
                slot.swap(other.slot);
                std::swap(row, other.row);
                return *this;
            }
            ~Pin() {
                if (slot && !--slot->readers) slot->value.reset();
            }
        };
        std::size_t bytes;
        mutable std::shared_ptr<Slot> slot;

        explicit HotPage(std::size_t budget) : bytes(budget >= sizeof(Slot) ? sizeof(Slot) : 0) {}
        HotPage(const HotPage& other) noexcept : bytes(other.bytes) {}
        HotPage& operator=(const HotPage& other) noexcept {
            if (this != &other) {
                bytes = other.bytes;
                slot.reset();
            }
            return *this;
        }
        HotPage(HotPage&&) noexcept = default;
        HotPage& operator=(HotPage&&) noexcept = default;

        void borrow(const Handle& row, Pin& pin, const detail::RosterBudget& budget) const {
            // A second cursor must not displace the first. The owning
            // tail also serves tiny budgets and optional allocation failure.
            pin.row = &row;
            if (!bytes || (slot && slot->readers)) return;
            if (!slot) {
                try {
                    auto* storage = new Slot;
                    budget->acquire(sizeof(Slot));
                    slot = std::shared_ptr<Slot>(storage, [budget](Slot* page) noexcept {
                        delete page;
                        budget->release(sizeof(Slot));
                    });
                }
                catch (const std::bad_alloc&) { return; }
            }
            pin.slot = slot;
            pin.row = &slot->value.emplace(row);
            ++slot->readers;
        }
    };

public:
    // Every materialized member in roster order after the settled prefix,
    // with each parked run in its place. The settled prefix is represented by
    // its count and digest rather than by historical handle bytes.
    class const_iterator {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = native_order::RequestHandle;
        using difference_type = std::ptrdiff_t;
        using pointer = const native_order::RequestHandle*;
        using reference = const native_order::RequestHandle&;

        const_iterator() = default;
        // Borrow through advance or destruction. Copies of a dereferenced
        // iterator share the pin, so advancing one cannot move the other.
        reference operator*() const {
            if (in_parked()) return current_;
            if (!pin_.row) owner_->page_.borrow(owner_->hot_[hot_], pin_, owner_->charge_.budget);
            return *pin_.row;
        }
        pointer operator->() const { return &**this; }
        const_iterator& operator++() {
            advance();
            return *this;
        }
        const_iterator operator++(int) {
            const_iterator before = *this;
            advance();
            return before;
        }
        bool operator==(const const_iterator& other) const noexcept {
            return owner_ == other.owner_ && hot_ == other.hot_ && run_ == other.run_
                && remaining_ == other.remaining_ && run_offset_ == other.run_offset_;
        }
        bool operator!=(const const_iterator& other) const noexcept { return !(*this == other); }

    private:
        friend class BracketRoster;
        const_iterator(const BracketRoster* owner, bool at_end) : owner_(owner) {
            if (at_end) {
                hot_ = owner->hot_.size();
                run_ = owner->gap_count();
                return;
            }
            load();
        }
        bool in_parked() const noexcept {
            return remaining_ != 0;
        }
        void load() {
            while (!remaining_ && run_ < owner_->gap_count()) {
                const auto gap = owner_->parked_->runs[run_];
                if (gap.at != hot_) break;
                if (!gap.length) {
                    ++run_;
                    continue;
                }
                remaining_ = gap.count;
                run_offset_ = gap.begin;
            }
            if (in_parked()) {
                run_previous_ = get(owner_->parked_->bytes, run_offset_, run_previous_);
                current_ = native_order::RequestHandle{owner_->run_, run_previous_};
            }
        }
        void advance() {
            pin_ = {};
            if (in_parked()) {
                if (!--remaining_) {
                    ++run_;
                    run_offset_ = 0;
                    run_previous_ = 0;
                }
            } else {
                ++hot_;
            }
            load();
        }

        const BracketRoster* owner_ = nullptr;
        std::size_t hot_ = 0;
        std::size_t run_ = 0;
        std::size_t remaining_ = 0;
        std::size_t run_offset_ = 0;
        std::uint64_t run_previous_ = 0;
        native_order::RequestHandle current_{};
        mutable HotPage::Pin pin_;
    };

    void push_back(const native_order::RequestHandle& handle) {
        charge_.append(hot_, handle);
        try {
            counts_.set(handle.incarnation, counts_.find(handle.incarnation).value_or(0) + 1);
        } catch (...) {
            account_index();
            hot_.pop_back();
            throw;
        }
        account_index();
    }
    // Materialized members only. size() also counts settled outcomes.
    template<class Visit> void visit_members(Visit&& visit) const {
        for (const auto& handle : *this) visit(handle);
    }
    std::vector<native_order::RequestHandle> members() const {
        std::vector<native_order::RequestHandle> out;
        out.reserve(hot_.size());
        visit_members([&](const auto& handle) { out.push_back(handle); });
        return out;
    }
    // Snapshot the gaps before issuing any cancellation that can reenter.
    template<class Visit> void visit_settled_gaps(Visit&& visit) const {
        const auto snapshot = parked_;
        if (!snapshot) return;
        for (std::size_t i = 0; i < snapshot->runs.size(); ++i) {
            const auto run = snapshot->runs[i];
            visit(run.at, run.count);
        }
    }
    std::vector<std::pair<std::size_t, std::size_t>> settled_gaps() const {
        std::vector<std::pair<std::size_t, std::size_t>> gaps;
        gaps.reserve(gap_count());
        visit_settled_gaps([&](auto at, auto count) { gaps.emplace_back(at, count); });
        return gaps;
    }
    std::size_t parked_resident_bytes() const noexcept {
        return parked_ ? parked_->charge.bytes : 0;
    }
    // The members whose rows the table still holds, in roster order, from the
    // first one onward (erased members between them are parked separately).
    // This noexcept whole-vector borrow has no cursor release point.
    const std::vector<native_order::RequestHandle>& working_tail() const noexcept { return hot_; }
    std::size_t pinned_bytes() const noexcept {
        return page_.slot && page_.slot->value ? sizeof(native_order::RequestHandle) : 0;
    }
    bool empty() const noexcept {
        return settled_count_ == 0 && !parked_ && hot_.empty();
    }
    std::size_t size() const noexcept { return settled_count_ + parked_count_ + hot_.size(); }
    const_iterator begin() const { return const_iterator(this, false); }
    const_iterator end() const { return const_iterator(this, true); }
    // How many members of the working tail carry `incarnation`: every member
    // whose placement row the table still holds. Allocation-free.
    std::size_t count(std::uint64_t incarnation) const noexcept {
        // The public allocation-free observer is noexcept. Once the index
        // needs I/O, count the already-borrowable tail instead. Mutations
        // still use the spilled index while compacting the tail in place.
        if (!counts_.pool()->usage().spilled) return counts_.find(incarnation).value_or(0);
        return static_cast<std::size_t>(std::count_if(hot_.begin(), hot_.end(),
            [&](const auto& handle) { return handle.incarnation == incarnation; }));
    }
    // Whether `handle` is a member of the working tail (where every member
    // whose row is retained is).
    bool holds(const native_order::RequestHandle& handle) const noexcept {
        if (count(handle.incarnation) == 0) return false;
        return std::find(hot_.begin(), hot_.end(), handle) != hot_.end();
    }

    // Moves the working tail's leading members whose rows
    // were erased into the settled prefix, each folded once into the running
    // digest. The parked runs before them join it too, and
    // every later member whose row was erased is parked in place.
    template<class Erased>
    void settle(Erased&& erased) {
        settle(erased, [](std::uint64_t) { return true; });
    }
    template<class Erased, class KeepIdentity>
    void settle(Erased&& erased, KeepIdentity&& keep_identity) {
        std::size_t moved = 0;
        std::size_t absorbed = 0;
        for (;;) {
            for (; absorbed < gap_count() && parked_->runs[absorbed].at == moved; ++absorbed)
                absorb(parked_->runs[absorbed]);
            if (moved == hot_.size()) break;
            const auto& handle = hot_[moved];
            if (!erased(handle.incarnation) || !claims(handle)) break;
            settled_last_ = handle.incarnation;
            ++settled_count_;
            settled_digest_ = fold(settled_digest_, handle.incarnation);
            uncount(handle.incarnation);
            ++moved;
        }
        // Anything behind the first member the table still holds to park?
        bool interior = false;
        for (std::size_t in = moved + 1; in < hot_.size() && !interior; ++in)
            interior = erased(hot_[in].incarnation) && claims(hot_[in]);
        if (!interior) {
            if (moved) hot_.erase(hot_.begin(), hot_.begin() + static_cast<std::ptrdiff_t>(moved));
            if ((moved || absorbed) && parked_) {
                Merge runs(*this);
                for (auto i = absorbed; i < gap_count(); ++i) {
                    const auto run = parked_->runs[i];
                    runs.append(run.at - moved, run);
                }
                runs.publish();
            }
            return;
        }
        // Rebuild the tail: the members kept as handles, and the runs between
        // them, a run's old members before the ones it gains, adjacent runs
        // merged.
        Merge runs(*this);
        std::size_t next_run = absorbed;
        std::size_t out = 0;
        const auto place_runs_before = [&](std::size_t in) {
            for (; next_run < gap_count() && parked_->runs[next_run].at == in; ++next_run)
                runs.append(out, parked_->runs[next_run]);
        };
        for (std::size_t in = moved; in < hot_.size(); ++in) {
            place_runs_before(in);
            const native_order::RequestHandle handle = hot_[in];
            if (in > moved && erased(handle.incarnation) && claims(handle)) {
                runs.park(out, handle.incarnation, keep_identity(handle.incarnation));
                uncount(handle.incarnation);
                continue;
            }
            hot_[out++] = handle;
        }
        place_runs_before(hot_.size());
        hot_.resize(out);
        runs.publish();
    }
    // The settled prefix as the extension fold reads it: its count, and
    // its running digest -- with every parked run's place, count and digest
    // folded after it while any is parked.
    std::size_t settled_count() const noexcept { return settled_count_; }
    // The run identity is enough to reproduce a settled member's non-working
    // cancel outcome after its incarnation bytes have been dropped.
    native_order::RunIdentity run_identity() const noexcept { return run_; }
    std::uint64_t settled_digest() const noexcept {
        return parked_ ? parked_->digest : settled_digest_;
    }
    // A wholly settled family has no mutable member.
    // Keep precisely the prefix needed by a later append or bracket cancel;
    // it need not join the per-bar family walks.
    struct Settled {
        native_order::RunIdentity run{};
        std::uint64_t last = 0;
        std::size_t count = 0;
        std::uint64_t digest = kDigestBasis;
    };
    bool wholly_settled() const noexcept {
        return hot_.empty() && !parked_;
    }
    Settled settled_record() const noexcept {
        return {run_, settled_last_, settled_count_, settled_digest_};
    }
    explicit BracketRoster(const Settled& value)
        : run_(value.run), settled_last_(value.last),
          settled_count_(value.count), settled_digest_(value.digest) {}
    BracketRoster() = default;
    explicit BracketRoster(const CacheDefaults::LinkWindows& policy)
        : charge_(policy.roster_budget()), page_(policy.roster_window_bytes),
          counts_(std::make_shared<CountPool>((policy.roster_window_bytes - page_.bytes) / 2,
                                               charge_.budget)) {}
    BracketRoster(const BracketRoster& other)
        : run_(other.run_), settled_last_(other.settled_last_), settled_count_(other.settled_count_),
          settled_digest_(other.settled_digest_), charge_(other.charge_.budget), hot_(other.hot_),
          parked_(other.parked_), parked_count_(other.parked_count_), page_(other.page_),
          counts_(other.counts_) {
        charge_.replace(0, hot_.capacity() * sizeof(native_order::RequestHandle));
    }
    BracketRoster& operator=(const BracketRoster& other) {
        if (this != &other) *this = BracketRoster(other);
        return *this;
    }
    BracketRoster(BracketRoster&&) noexcept = default;
    BracketRoster& operator=(BracketRoster&&) noexcept = default;

    // Erases every member equal to one of `doomed`, keeping the order of the
    // rest: the same result as erase(remove_if(find in doomed)). A doomed
    // member is a live leg, so it is in the working tail.
    void remove_all(const std::vector<native_order::RequestHandle>& doomed) {
        // Read the caller's list directly. Keep the multiplicity shortcut
        // for the common single removal and skip duplicate incarnations.
        std::size_t sharing = 0;
        const auto shares = [&](auto end, std::uint64_t id) {
            return std::any_of(doomed.begin(), end, [id](const auto& h) { return h.incarnation == id; });
        };
        for (auto it = doomed.begin(); it != doomed.end(); ++it) {
            if (!shares(it, it->incarnation))
                sharing += counts_.find(it->incarnation).value_or(0);
        }
        if (sharing == 0) return;
        // Lowest position holding a member that shares a doomed incarnation.
        std::size_t first = hot_.size();
        while (sharing > 0 && first > 0) {
            --first;
            if (shares(doomed.end(), hot_[first].incarnation)) --sharing;
        }
        remove_all_from(first, [&](const native_order::RequestHandle& handle) {
            return std::find(doomed.begin(), doomed.end(), handle) != doomed.end();
        });
    }
    // Hoisted once per selection, outside the per-family loop. The common
    // one-leg close needs no scratch reads per family; larger selections
    // retain their bounded scratch representation rather than a heap vector.
    struct RemovalSelection {
        const detail::ExitScratchRows<native_order::RequestHandle>& rows;
        std::optional<std::uint64_t> single;
        explicit RemovalSelection(
                const detail::ExitScratchRows<native_order::RequestHandle>& doomed)
            : rows(doomed) {
            if (rows.size() == 1) single = rows.front().incarnation;
        }
        template<class Predicate> bool any(Predicate predicate) const {
            if (single) return predicate(*single);
            for (const auto& handle : rows)
                if (predicate(handle.incarnation)) return true;
            return false;
        }
    };
    void remove_selected(const detail::ExitScratchRows<native_order::RequestHandle>& doomed) {
        if (doomed.empty() || hot_.empty()) return;
        detail::ExitScratchIndex members(doomed.context());
        for (const auto& handle : doomed) members.put(handle.incarnation, 0);
        const RemovalSelection selection(doomed);
        remove_selected(members, doomed.context().run, selection);
    }
    void remove_selected(const detail::ExitScratchIndex& members,
                         const native_order::RunIdentity& run,
                         const RemovalSelection& selection,
                         bool precheck = true) {
        // counts_ is exactly the incarnation multiplicity of hot_: push_back
        // increments, settle uncounts each removed handle, and remove_all_from
        // decrements. Settled/parked members are never in this index.
        if (precheck && !selection.any(
                [&](std::uint64_t incarnation) { return count(incarnation) != 0; })) {
            // Every doomed incarnation has count zero. Checking that EVERY
            // hot member has positive count proves this skipped hot_ contains
            // no doomed member, in O(hot_) without a scratch-tree lookup.
            assert(std::all_of(hot_.begin(), hot_.end(),
                [&](const auto& handle) { return count(handle.incarnation) != 0; }));
            return;
        }
        remove_selected(members, run);
    }
    void remove_selected(const detail::ExitScratchIndex& members,
                         const native_order::RunIdentity& run) {
        const auto contains = [&](const native_order::RequestHandle& handle) {
            return handle.run == run
                && members.find(handle.incarnation) != detail::ExitScratchIndex::absent;
        };
        std::size_t first = 0;
        while (first < hot_.size() && !contains(hot_[first])) ++first;
        if (first != hot_.size()) remove_all_from(first, contains);
    }

private:
    template<class Contains> void remove_all_from(std::size_t first, Contains contains) {
        // A parked run keeps its place among the handles that stay: its
        // `at` counts the handles before it, and two runs no handle
        // separates any more are one.
        Merge runs(*this);
        std::size_t run = 0;
        for (; run < gap_count() && parked_->runs[run].at <= first; ++run) {
            const auto original = parked_->runs[run];
            runs.append(original.at, original);
        }
        std::size_t out = first;
        for (std::size_t in = first; in < hot_.size(); ++in) {
            for (; run < gap_count() && parked_->runs[run].at == in; ++run)
                runs.append(out, parked_->runs[run]);
            if (contains(hot_[in])) {
                uncount(hot_[in].incarnation);
                continue;
            }
            if (out != in) hot_[out] = hot_[in];
            ++out;
        }
        for (; run < gap_count(); ++run) runs.append(out, parked_->runs[run]);
        hot_.resize(out);
        runs.publish();
    }

    // Whether a member of `handle`'s run identity can be kept as an
    // incarnation: every settled and parked member shares one.
    bool claims(const native_order::RequestHandle& handle) {
        if (settled_count_ == 0 && parked_count_ == 0) {
            run_ = handle.run;
            return true;
        }
        return handle.run == run_;
    }
    void uncount(std::uint64_t incarnation) {
        const auto found = counts_.find(incarnation);
        if (!found) return;
        if (*found == 1) counts_.erase(incarnation);
        else counts_.set(incarnation, *found - 1);
    }
    // Moves a parked run's members to the end of the settled prefix.
    void absorb(const Parked& run) {
        if (!run.length) {
            settled_digest_ = fold(fold(settled_digest_, run.count), run.digest);
            settled_last_ = run.last;
            settled_count_ += run.count;
            parked_count_ -= run.count;
            return;
        }
        std::size_t offset = run.begin;
        std::uint64_t previous = 0;
        for (std::size_t index = 0; index < run.count; ++index) {
            previous = get(parked_->bytes, offset, previous);
            settled_last_ = previous;
            settled_digest_ = fold(settled_digest_, previous);
        }
        settled_count_ += run.count;
        parked_count_ -= run.count;
    }

    // The settled prefix is represented by its last incarnation, count and
    // running digest. Its historical varint bytes are intentionally dropped;
    // walks begin at the parked runs and working tail below it.
    native_order::RunIdentity run_{};
    std::uint64_t settled_last_ = 0;
    std::size_t settled_count_ = 0;
    std::uint64_t settled_digest_ = kDigestBasis;
    // The working tail: handles, and the parked runs between them (run_'s
    // incarnations too), in place order.
    detail::RosterCharge charge_{CacheDefaults::LinkWindows{}.roster_budget()};
    std::vector<native_order::RequestHandle> hot_;
    std::shared_ptr<const Pages> parked_;
    std::size_t parked_count_ = 0;
    HotPage page_{charge_.budget->window_bytes};
    // Derived member multiplicity per incarnation over the working tail's
    // handles (never next-decision state).
    // Index copies share their pool. Charge its lazily allocated prefix
    // once and release it with the pool, not with each individual roster.
    struct CountPool : order_machine::storage::Pool {
        detail::RosterCharge prefix;
        CountPool(std::size_t bytes, const detail::RosterBudget& budget)
            : Pool(bytes, ::pineforge::detail::Store::roster), prefix(budget) {}
    };
    order_machine::storage::Index<std::size_t> counts_{
        std::make_shared<CountPool>((charge_.budget->window_bytes - page_.bytes) / 2, charge_.budget)};
    void account_index() noexcept {
        auto& pool = static_cast<CountPool&>(*counts_.pool());
        if (!pool.prefix.bytes) pool.prefix.replace(0, pool.usage().resident_bytes);
    }
};

struct ShortSeedPlan {
    native_order::RequestHandle long_entry{};
    native_order::RequestHandle materialize_long{};
    native_order::RequestHandle final_short{};
    SourceId seed_id{};
    SourceId long_entry_id{};
    SourceId final_short_id{};
    SourceId materialize_label{};
    double seed_qty = std::numeric_limits<double>::quiet_NaN();
    std::int64_t seed_cycle = 0;
    bool active = false;
    // Generic matching must execute the artifact before the final source
    // short.  For variable-size source books their acceptance handles are
    // consequently opposite to their source report incarnations; retain the
    // pending source-report projection until the remnant is closed.
    bool report_swap_pending = false;
};

// The legacy three-object qualification is evaluated at the next broker open
// (`created_bar + 1 == bar_index`), so the complete source candidate waits
// here until that live fact is available.  It is not an executable order.
struct PendingShortSeedPlan {
    ShortSeedPlan plan{};
    std::uint64_t expected_open_epoch = 0;
    bool ready = false;
};

struct DroppedCloseReceipt {
    SourceId source_id{};
    std::string comment{};
    double qty = std::numeric_limits<double>::quiet_NaN();
    double qty_percent = std::numeric_limits<double>::quiet_NaN();
    bool immediately = false;
    std::uint64_t callsite_token = 0;
    std::uint64_t command_ordinal = 0;
};

struct OpenEntryFeeFact {
    native_order::RequestHandle opening{};
    SourceId source_id{};
    double units = 0.0;
    double nonpercent_fee = 0.0;
};

struct SourceDayLedger {
    std::int64_t current_day = std::numeric_limits<std::int64_t>::min();
    int consecutive_loss_days = 0;
    double intraday_start_equity = std::numeric_limits<double>::quiet_NaN();
    // The script bar whose open captured intraday_start_equity: fills at that
    // open point precede the day.
    std::int64_t intraday_start_script_bar = std::numeric_limits<std::int64_t>::min();
    double day_open_net = 0.0;  // Closed profit less the entry fees already paid at day open.
};

// Indexed by the setter's percent argument. Keep even a disabled value
// for a configuration read; an empty slot means no declaration.
struct PineLossLimit {
    std::array<std::optional<double>, 2> amounts{};

    double amount() const noexcept {
        return amounts[0].value_or(amounts[1].value_or(0.0));
    }
    bool active() const noexcept { return amounts[0] > 0.0 || amounts[1] > 0.0; }
};

// Preserve the signed direction codes in replay snapshots and state hashes.
// Neither is an intersection result, never a direction argument.
enum PineEntryDirections : int {
    EntryShortOnly = -1, EntryBoth = 0, EntryLongOnly = 1, EntryNeither = 2
};

inline bool allows_long(PineEntryDirections sides) noexcept {
    return sides == EntryBoth || sides == EntryLongOnly;
}

inline bool allows_short(PineEntryDirections sides) noexcept {
    return sides == EntryBoth || sides == EntryShortOnly;
}

struct PineRiskState {
    PineEntryDirections direction = EntryBoth;
    int max_cons_loss_days = 0;
    // The host's last setting in each unit seeds every run. Script calls
    // tighten that run's link and are included in replay and hash reads.
    PineLossLimit drawdown;
    PineLossLimit intraday_loss;
    double max_position_size = 0.0;
    bool halted = false;
    // Runtime facts belong to the source policy, not to the generic
    // settlement kernel.  They are updated from public native projections at
    // the same broker coordinates at which the retired source route updated
    // its latches.
    double observed_peak_equity = std::numeric_limits<double>::quiet_NaN();
    double observed_max_drawdown = 0.0;
    double fill_peak_equity = std::numeric_limits<double>::quiet_NaN();
    std::int64_t intraday_block_day = std::numeric_limits<std::int64_t>::min();
};

// The source-risk CONFIGURATION alone, for the selected-window replay bracket
// (PineExecutionAdapter::capture_replay_risk_config and
// restore_replay_risk_config). It holds no runtime fact of PineRiskState
// (halted, observed peak or drawdown, intraday block, cancel latch) and none
// of the cap's consumed state.
struct PineReplayRiskConfig {
    PineEntryDirections direction = EntryBoth;
    int max_cons_loss_days = 0;
    PineLossLimit drawdown;
    PineLossLimit intraday_loss;
    // Scalar reads show the sole amount, or cash when both are present.
    // Restore and hashing use the declarations above, never these views.
    double max_drawdown = 0.0;
    double max_drawdown_percent = 0.0;
    double max_intraday_loss = 0.0;
    double max_intraday_loss_percent = 0.0;
    double max_position_size = 0.0;
    compat::pine::CapAttachment cap_attachment = compat::pine::CapAttachment::None;
    compat::pine::CapConfiguration cap_configuration{};
    std::uint8_t cap_declared = 0;
};

class PineExecutionAdapter;

// Read-only view facade for the C pending-order projection. This
// exposes named source values to native fixture tests while keeping
// observer reads side-effect-free; C ABI wiring is separate.
class PendingIntentView {
public:
    int size() const noexcept;
    int probe_fill_qty(int index, double fill_price, double* qty,
                       int* close_only, int* partition) const noexcept;
    int level_resolved(int index) const noexcept;
    int effective_levels(int index, double* stop, double* limit,
                         double* trail_activation) const noexcept;
    int copy_v1(int index, pf_pending_order_v1_t* out) const noexcept;
    int last_bar_dual_entry_path() const noexcept;
    double trail_best_price() const noexcept;
private:
    friend class PineExecutionAdapter;
    const OrderLink* link() const noexcept;
    int visit(const std::function<bool(const OrderLink::StandingOrder&)>& read) const;
    bool at(int index, OrderLink::StandingOrder& row) const noexcept;
    const PineExecutionAdapter* owner_ = nullptr;
};

class PineExecutionAdapter {
public:
    struct FixturePendingSnapshot {
        std::uint64_t incarnation = 0;
        PlacementSnapshot snapshot{};
        bool staged = false;
    };
    // Keep the legacy host's construction surface valid. A null
    // host means this compatibility carrier has no lowering authority.
    explicit PineExecutionAdapter(
            compat::pine::CapAttachment attachment = compat::pine::CapAttachment::None);
    PineExecutionAdapter(NativeStrategyHost& host,
                         compat::pine::CapAttachment attachment = compat::pine::CapAttachment::None);

    void bind(NativeStrategyHost& host) noexcept;
    // Override the run-owned store after bind/reset_for_run for an explicit
    // host-provisioned context. Borrowed through the last nested reader.
    void bind_exit_scratch(detail::ExitScratchContext& context);
    void reset_for_run();
    void set_configuration(const PineStrategyConfig& config) noexcept;
    void set_staged_configuration(const StagedConfiguration& staged);
    void set_staged_configuration(const StagedConfiguration& staged, const CacheDefaults::LinkWindows&);
    // Actual optional cache bytes: input strings and ordering, then FX.
    std::pair<std::size_t, std::size_t> staged_cache_bytes() const noexcept;
    void set_begin_mode(bool is_stream) noexcept;
    void set_id_tables_directory(const std::string& directory); // Position-tail scratch.

    // Diagnostic work counters, excluded from broker continuation state.
    struct PendingScanCounter {
        std::uint64_t calls = 0;
        std::uint64_t open_lot_iterations = 0;
        std::uint64_t max_pending_bracket_legs = 0;
    };
    struct PendingScanWork {
        PendingScanCounter priced_entry, entry, standing_exit, open_lot;
    };
    const PendingScanWork& pending_scan_work() const noexcept { return pending_scan_work_; }

    enum class PositionTailGuard : std::uint8_t {
        None, Inactive, Invalidated, PublicationRewind, PublicationGap,
        BeforeBarrier, NonmonotoneTime, MissingOrigin, ReactivatedOrigin,
        SideMismatch, InvalidQuantity, QuantumShift, MagnitudeShift, MagnitudeOverflow,
        InvalidCertificate, NonfiniteResult, NonPineHost, ShortSeed,
        Amendment, Relabel, Flat, Rebind, Count
    };
    struct PositionTailWork {
        std::uint64_t queries = 0, certified_queries = 0, fallback_queries = 0;
        std::uint64_t update_rows = 0, replay_rows = 0, origin_visits = 0;
        // Populated only by the observation seam. Counts are cumulative
        // within a run; observers take differences at each query.
        std::uint64_t host_rows = 0, spill_rows = 0, replay_host_rows = 0;
        std::uint64_t begin_updates = 0, begin_rows = 0, closed_updates = 0;
        std::uint64_t open_updates = 0, reissue_updates = 0, reissue_rows = 0;
        std::uint64_t sync_updates = 0, invalidations = 0;
        std::uint64_t guard_reasons[static_cast<std::size_t>(PositionTailGuard::Count)]{};
        PositionTailGuard guard_reason = PositionTailGuard::None;
    };

    // `instrument_feeds`, when given, is moved into the spec's instrument
    // feeds (and back into it if the projection throws).
    NativeRunSpec project(const PineStrategyConfig&, const StagedConfiguration&,
                          const NativeBeginArgs&,
                          NativePathOrder path_order = NativePathOrder::Auto,
                          std::vector<NativeInstrumentFeed>* instrument_feeds = nullptr) const;

    // How many relative legs this run placed as anchored kernel children, how
    // many of those the fill-point re-run adopted as its own request, and how
    // many were withdrawn instead (parent ended, definition changed, or the
    // fill point asked for another request).
    struct AnchoredRelativeStats {
        std::uint64_t anchored = 0;
        std::uint64_t adopted = 0;
        std::uint64_t withdrawn = 0;
    };
    const AnchoredRelativeStats& anchored_relative_stats() const noexcept {
        return anchored_relative_stats_;
    }

    // Fixture/public projection of the chart-timezone day decomposition used
    // by the risk and intraday-cap ledgers.  It carries no generic-kernel
    // policy and lets native-route tests avoid reaching into retired host
    // internals.
    std::int64_t chart_day_key(std::int64_t timestamp_ms) const;

    const PendingIntentView& pending_intent_view() const noexcept { return pending_view_; }
    // Return the orders standing at the call, in the machine's order.
    std::vector<FixturePendingSnapshot> fixture_pending_snapshots() const;
    // Same projection, borrowed from the book. False stops the walk.
    int visit_fixture_pending(const std::function<bool(const OrderLink::StandingOrder&)>& read) const;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    // Ownership boundary control: bypass source admission for a stored limit.
    // Inline, no new state; absent from ordinary builds.
    void fixture_value_invalid_drawdown_limit(double value, bool percent) noexcept {
        set_risk_max_drawdown(value, percent);
    }
#endif
    // Fixture-only read of the units still held under this entry id.
    double source_unclosed_qty_for(const SourceId& id) const noexcept {
        return fixture_close_logical_units(id);
    }
    int source_entry_slot_count() const noexcept;
    double fixture_close_logical_units(const SourceId&) const noexcept;
    std::size_t fixture_close_logical_count() const noexcept;

    void set_risk_direction(int direction) noexcept;
    void set_risk_max_cons_loss_days(int value) noexcept;
    void set_risk_max_drawdown(double value, bool percent) noexcept;
    void set_risk_max_intraday_loss(double value, bool percent) noexcept;
    void set_risk_max_position_size(double value) noexcept;
    // Exact capture/restore of the source-risk configuration (replay seam).
    // Restore replaces the declarations, including empty slots, without
    // rewinding risk or cap accounting.
    PineReplayRiskConfig capture_replay_risk_config() const noexcept;
    void restore_replay_risk_config(const PineReplayRiskConfig&) noexcept;
    bool max_drawdown_is_percent() const noexcept {
        return capture_replay_risk_config().drawdown.amounts[1].has_value();
    }
    bool max_intraday_loss_is_percent() const noexcept {
        return capture_replay_risk_config().intraday_loss.amounts[1].has_value();
    }
    void enable_intraday_cap() noexcept;
    void attach_execution_adapter() noexcept;
    // Read-only fixture observations. They expose callback coordinates
    // already owned by the adapter; no test path can mutate the native book.
    bool fixture_coof_recalc_active() const noexcept { return coof_recalc_active_; }
    bool fixture_coof_cursor_is_bar_close() const noexcept {
        return coof_recalc_active_ && coof_context_.coordinate.path_phase == NativePathPhase::Close;
    }
    PineCancellationReceipt* fixture_mutable_cancellation(int index) noexcept;
    void begin_source_evaluation() noexcept;
    const std::vector<HistoryTickCoverage>& history_tick_coverage() const noexcept {
        return history_coverage_;
    }
    // A discrete print has a recorded phase of None. An absent row has no phase.
    std::optional<std::uint8_t> recorded_exit_phase(std::size_t trade_index) const;
    bool is_open_phase_exit(std::size_t trade_index) const;
    // Byte representation used to permute the sparse phase sequence.
    std::uint8_t exit_phase_value(std::size_t trade_index) const;
    std::pair<std::size_t, std::uint64_t> exit_phase_prefix() const noexcept {
        return {exit_phase_final_, exit_phase_digest_};
    }
    std::size_t resident_exit_phases() const noexcept {
        return std::min(trade_exit_phase_.size(), trade_exit_phase_.resident_capacity());
    }
    void permute_exit_phases(std::size_t start, const std::vector<std::size_t>& indices);
    void permute_exit_phase_rows(std::size_t start, std::size_t count,
                                const std::function<std::size_t(std::size_t)>& source_at);
    void hash_state(BrokerStateHashSink&) const;
    // The folds of one dropped-close receipt and one exit phase, onto a
    // running digest (pine_state_hash.cpp).
    static std::uint64_t fold_dropped_close(std::uint64_t digest,
                                            const DroppedCloseReceipt& receipt) noexcept;
    static std::uint64_t fold_exit_phase(std::uint64_t digest, std::uint8_t phase) noexcept;

    // Retained for the untouched legacy source host. New fixture state is
    // represented by the private maps below rather than this carrier alone.
    compat::pine::IntradayCap cap;
    compat::pine::OrderPriority priority;
    MarketAdmissionJournal admission_journal;

private:
    friend class PendingIntentView;
    friend class PineStrategyHost;
    friend class PineScheduler;
    void release_run_results() noexcept;
    // Called once for [trades_.base(), global_end), in forward
    // order, before retiring that prefix. scratch_directory is the
    // already-resolved directory. This is the only dependency binding.
    void preserve_position_tail_before_seal(
        std::size_t global_end, const std::string& scratch_directory);

    // Physical storage of immutable, already-hashed closed rows, not a
    // second logical state. The closed-row digest and position-open mark
    // reconstruct its reachable sequence. File offsets/cache are excluded
    // so the sealed/resident partition cannot change continuation hashes.
    std::shared_ptr<detail::PositionTailSpill> position_tail_spill_;
    // Derived acceleration of the same closed-row source and current live
    // maps. Every successful certificate proves equality to ordered replay;
    // a cache miss, invalidation or complete discard changes only work.
    // No independent broker state and no new H leaf.
    std::shared_ptr<detail::PositionTailSummary> position_tail_summary_;
    void observe_position_tail_rows();
    friend detail::ExitScratchContext& detail::exit_scratch(const PineExecutionAdapter&);
    struct CohortFacts {
        CohortFacts() : CohortFacts(CacheDefaults::LinkWindows{}) {}
        explicit CohortFacts(const CacheDefaults::LinkWindows& policy)
            : origins(policy), opened(policy.roster_window_bytes / 2),
              live_units_by_origin(policy.roster_window_bytes / 2) {}
        native_order::CohortHandle handle{};
        OriginRoster origins;
        detail::MemlinkRows<native_order::RequestHandle> opened;
        struct Record {
            std::uint64_t handle; std::int64_t cycle;
            std::uint64_t origin_count, origin_digest, erased_sides;
        };
        // Live source exposure by opening provenance.  This is source-layer
        // bookkeeping only: the generic core still resolves cohort authority
        // at every candidate.  It lets a command snapshot an existing id's
        // percentage basis before later requests in the same script pass
        // reduce that cohort.
        detail::MemlinkUnits live_units_by_origin;
        std::int64_t cycle = 0;
        Record retired_record() const noexcept;
        static CohortFacts restore_record(const Record&, bool arena_backed = false);
        bool spillable() const noexcept;
        bool held() const noexcept;
        // The sides (bit 0 long, bit 1 short) of the openings
        // in `origins` whose placement rows were erased, so a question about
        // every origin the cohort ever accepted still covers them.
        std::uint8_t erased_opening_sides = 0;
    };
    struct PendingBracketLeg {
        native_order::Request request;
        PlacementSnapshot snapshot;
        SourceId replacement_key;
        std::uint64_t family_key = 0;
    };

    struct PendingEntry {
        native_order::Request request;
        PlacementSnapshot snapshot;
        SourceId replacement_key;
        // Read only while admitting later calls of the same calculation.
        bool follows_pooc_flatten = false;
        bool intervening_close = false;
    };

    struct DelayedMarketOrder {
        native_order::Request request;
        PlacementSnapshot snapshot;
        SourceId replacement_key;
        std::uint64_t release_open_epoch = 0;
        bool execute_at_open = false;
    };

    // The legacy same-bar MARKET transaction is a source-side command batch:
    // all BUY members are admitted before SELL members at the next broker
    // open, while each member retains its placement-time physical quantity.
    // Keep the batch outside the generic core; it contains source ids and the
    // targeted-close artifact that the generic request model must not learn.
    struct EntrySubmissionContext {
        double current = 0.0;
        double limit_price = std::numeric_limits<double>::quiet_NaN();
        double stop_price = std::numeric_limits<double>::quiet_NaN();
        bool default_sized = false;
        bool priced = false;
        bool reverses = false;
        bool opposite_opening_pending = false;
        bool pure_stop_entry = false;
        bool coof_market_next_open = false;
        bool coof_priced_next_open = false;
        bool coof_market_at_second_extreme = false;
        bool paired_all_in_reentry = false;
    };

    struct PendingSameBarCommand {
        native_order::Request request;
        PlacementSnapshot snapshot;
        SourceId replacement_key;
        bool opening = false;
        std::optional<native_order::Request> unbatched_request;
        std::optional<PlacementSnapshot> unbatched_snapshot;
        EntrySubmissionContext unbatched_context;
    };

    // A source command can remain observable through the enclosing source
    // evaluation after generic admission has already produced its terminal
    // receipt.  This is a source projection row, never a second executable
    // request; it expires at the following broker open.
    struct SourceShadowPending {
        PlacementSnapshot snapshot;
        std::string label;
    };

    struct PendingRelativeExit {
        SourceId exit_id;
        SourceId from_entry;
        double trail_points = std::numeric_limits<double>::quiet_NaN();
        double trail_offset = std::numeric_limits<double>::quiet_NaN();
        double trail_price = std::numeric_limits<double>::quiet_NaN();
        double qty_percent = 100.0;
        double requested_qty_percent = std::numeric_limits<double>::quiet_NaN();
        std::string comment;
        double qty = std::numeric_limits<double>::quiet_NaN();
        std::string oca_name;
        double profit_ticks = std::numeric_limits<double>::quiet_NaN();
        double loss_ticks = std::numeric_limits<double>::quiet_NaN();
        // An exit without from_entry called while no position was held and no
        // entry order was working, which TradingView voids
        // (PlacementSnapshot::void_global_issue): no entry's fill arms it.
        bool void_global = false;
        // The caller placed these legs as prices beside a waiting tick leg.
        // Their current levels belong to the standing orders.
        bool has_priced_limit = false;
        bool has_priced_stop = false;
        // A queue slot reserved for the definition; zero while it holds none,
        // and the parent's fill then ranks its legs as they are submitted. A
        // partial percentage definition that names no quantity gets its slot
        // when a later exit of the same entry, neither void nor made at the
        // fill, is sized: it then holds a share and ranks those legs.
        std::uint64_t reservation_sequence = 0;
        std::uint64_t placement_evaluation = 0;
    };

    // One relative leg of a queued strategy.exit, spelled as the
    // kernel's anchored bracket child: the host-sized book close exit()
    // submits at the parent's fill, placed ahead of it (FromOwnerFill under
    // WaitForApplied{parent, PendingUntilArmed, AfterArmPrint, Book}). Until
    // its parent fills it is a kernel request only: no placement row, no live
    // handle, so every source book (reservations, admission, the pending
    // projection) reads exactly what it read before. `installed_level` is the
    // trigger level the arm hook restated; the fill-point exit() re-run
    // adopts the armed request when it is the request it would submit (same
    // trigger bits, same group, a host-sized book close), and withdraws it
    // otherwise.
    struct AnchoredRelativeLeg {
        SourceId exit_id;
        SourceId from_entry;
        PineOrderFamily family = PineOrderFamily::ExitLimit;
        native_order::RequestHandle handle{};
        native_order::RequestHandle parent{};
        bool parent_long = true;
        // The source tick operand this leg was anchored from (profit, loss, or
        // the ceiled trail_points) and, for a trailing leg, the source offset.
        double operand_ticks = 0.0;
        double trail_offset = std::numeric_limits<double>::quiet_NaN();
        native_order::Request request;
        bool armed = false;
        double installed_level = std::numeric_limits<double>::quiet_NaN();
    };

    // Children are kept in fill order, with the fill price that sets the
    // bracket's levels and the units it closes. Reissuing the exit does
    // not give a consumed opening another bracket.
    struct PerEntryExitChild {
        std::uint64_t origin = 0;
        double fill_price = std::numeric_limits<double>::quiet_NaN();
        double units = 0.0;
        bool consumed = false;
    };
    struct PerEntryExit {
        SourceId exit_id;
        SourceId from_entry;
        // A named exit covers an order at its fill only if the call followed the order.
        std::uint64_t last_call = 0;
        std::int64_t cycle = 0;
        // The old side flag and its alignment padding occupy this word.
        std::uint64_t long_side : 1;
        std::uint64_t group_bytes : 63;
        double profit_ticks = std::numeric_limits<double>::quiet_NaN();
        double loss_ticks = std::numeric_limits<double>::quiet_NaN();
        double requested_qty_percent = std::numeric_limits<double>::quiet_NaN();
        std::string text;  // group followed by comment; neither needs a delimiter
        std::vector<PerEntryExitChild> children;
        PerEntryExit() : long_side(true), group_bytes(0) {}
        std::string_view group() const { return std::string_view(text).substr(0, group_bytes); }
        std::string_view comment() const { return std::string_view(text).substr(group_bytes); }
    };

    struct PendingCoofRequest {
        native_order::Request request;
        PlacementSnapshot snapshot;
        SourceId replacement_key;
        bool opening = false;
        std::uint64_t family_key = 0;
        bool next_open = false;
    };

    // Only fixture writers still populate these queues. The first and last
    // rows are writable endpoints. Keep a prefix of the intervening rows
    // in memory and freeze the rest in order with the exit codec.
    template<class Row>
    class PendingRows {
        struct Slot {
            std::uint64_t version = 0, request = 0, snapshot = 0;
            std::uint64_t family = 0;
            EntrySubmissionContext context{};
            std::uint8_t depth = 0, unbatched_depth = 0;
            bool first = false, second = false;
        };
        struct State {
            explicit State(std::size_t bytes)
                : slots(bytes / 2, ::pineforge::detail::Store::pending) {}
            ::pineforge::detail::StoreLease lease;
            std::vector<Row> prefix;
            std::size_t payload_bytes = 0;
            detail::MemlinkRows<Slot> slots;
            std::shared_ptr<detail::ExitScratchContext> scratch;
            Row first{};
            std::optional<Row> last;
            mutable std::optional<Row> decoded, comparison;
        };
        std::unique_ptr<State> state_;
        std::size_t bytes_ = CacheDefaults::LinkWindows{}.snapshot_window_bytes;
        std::size_t payload_ = CacheDefaults::LinkWindows{}.snapshot_payload_bytes;

        std::size_t charge(const Row& row) const {
            auto remaining = payload_;
            if constexpr (std::is_same_v<Row, SourceShadowPending>) {
                const native_order::Request empty{};
                detail::charge_snapshot(remaining, &empty, &row.snapshot, &row.label);
            } else {
                detail::charge_snapshot(remaining, &row.request, &row.snapshot, &row.replacement_key);
                if constexpr (std::is_same_v<Row, PendingSameBarCommand>) {
                    if (row.unbatched_request)
                        detail::charge_snapshot(remaining, &*row.unbatched_request, nullptr, nullptr);
                    if (row.unbatched_snapshot)
                        detail::charge_snapshot(remaining, nullptr, &*row.unbatched_snapshot, nullptr);
                }
            }
            return payload_ - remaining;
        }
        void freeze(const Row& row) {
            const auto size = charge(row);
            auto& prefix = state_->prefix;
            // Reserve a quarter for row objects and a quarter for their
            // variable fields. Copy the values, not spare string capacity.
            const auto room = state_->lease.resize(::pineforge::detail::Store::pending, bytes_ / 2) / 2;
            if (state_->slots.empty() && size <= room - state_->payload_bytes) {
                if (!prefix.capacity() && room >= sizeof(Row)) {
                    try {
                        prefix.reserve(std::min(prefix.max_size(), room / sizeof(Row)));
                    } catch (const std::bad_alloc&) {
                        // The ordinal store can take the whole sequence.
                    }
                }
                if (prefix.size() < prefix.capacity()) {
                    prefix.push_back(row);
                    state_->payload_bytes += size;
                    return;
                }
            }
            if (!state_->scratch) state_->scratch = detail::make_snapshot_scratch();
            auto& scratch = *state_->scratch;
            auto& versions = detail::exit_scratch_versions(scratch);
            Slot slot;
            slot.depth = row.snapshot.market_cascade_depth;
            if constexpr (std::is_same_v<Row, SourceShadowPending>) {
                slot.version = versions.pending(1, {}, row.snapshot, row.label);
            } else {
                slot.version = versions.pending(1, row.request, row.snapshot, row.replacement_key);
                if constexpr (std::is_same_v<Row, PendingBracketLeg>) {
                    slot.family = row.family_key;
                } else if constexpr (std::is_same_v<Row, PendingEntry>) {
                    slot.first = row.follows_pooc_flatten;
                    slot.second = row.intervening_close;
                } else if constexpr (std::is_same_v<Row, PendingCoofRequest>) {
                    slot.first = row.opening;
                    slot.second = row.next_open;
                    slot.family = row.family_key;
                } else {
                    slot.first = row.opening;
                    slot.context = row.unbatched_context;
                    if (row.unbatched_request)
                        slot.request = versions.request(1, *row.unbatched_request);
                    if (row.unbatched_snapshot) {
                        slot.snapshot = versions.placement(1, *row.unbatched_snapshot);
                        slot.unbatched_depth = row.unbatched_snapshot->market_cascade_depth;
                    }
                }
            }
            std::size_t remaining = payload_;
            for (const auto version : {slot.version, slot.request, slot.snapshot}) {
                if (!version) continue;
                detail::ScratchRecordInfo info{};
                detail::exit_scratch_check(scratch.store.point(version, info), scratch.store);
                if (info.value_bytes > remaining)
                    throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                        {{"resource", "sequence_data"}}, "pending snapshot payload too large");
                remaining -= static_cast<std::size_t>(info.value_bytes);
            }
            state_->slots.push_back(slot);
        }
        const Row& thaw(Slot slot, bool comparison) const {
            const auto& versions = detail::exit_scratch_versions(*state_->scratch);
            auto& row = (comparison ? state_->comparison : state_->decoded).emplace();
            if constexpr (std::is_same_v<Row, SourceShadowPending>) {
                native_order::Request unused;
                versions.pending(slot.version, unused, row.snapshot, row.label);
            } else {
                versions.pending(slot.version, row.request, row.snapshot, row.replacement_key);
                if constexpr (std::is_same_v<Row, PendingBracketLeg>) {
                    row.family_key = slot.family;
                } else if constexpr (std::is_same_v<Row, PendingEntry>) {
                    row.follows_pooc_flatten = slot.first;
                    row.intervening_close = slot.second;
                } else if constexpr (std::is_same_v<Row, PendingCoofRequest>) {
                    row.opening = slot.first;
                    row.next_open = slot.second;
                    row.family_key = slot.family;
                } else {
                    row.opening = slot.first;
                    row.unbatched_context = slot.context;
                    if (slot.request) row.unbatched_request = versions.request(slot.request);
                    if (slot.snapshot) {
                        row.unbatched_snapshot = versions.placement(slot.snapshot);
                        row.unbatched_snapshot->market_cascade_depth = slot.unbatched_depth;
                    }
                }
            }
            row.snapshot.market_cascade_depth = slot.depth;
            return row;
        }
    public:
        void configure(const CacheDefaults::LinkWindows& policy) noexcept {
            if (state_) return; // The first append freezes this queue's allowance.
            bytes_ = policy.snapshot_window_bytes;
            payload_ = policy.snapshot_payload_bytes;
        }
        void clear() noexcept { state_.reset(); }
        std::size_t resident_bytes() const noexcept {
            return state_ ? state_->prefix.capacity() * sizeof(Row) + state_->payload_bytes
                          + state_->slots.resident_bytes() : 0;
        }
        std::size_t size() const noexcept {
            return state_ ? 1 + state_->prefix.size() + state_->slots.size() + state_->last.has_value() : 0;
        }
        Row& emplace_back() {
            if (!state_) {
                state_ = std::make_unique<State>(bytes_);
                return state_->first;
            }
            if (state_->last) freeze(*state_->last);
            else charge(state_->first);
            return state_->last.emplace();
        }
        Row& front() { return state_->first; }
        Row& back() { return state_->last ? *state_->last : state_->first; }
        const Row& read(std::size_t i, bool comparison = false) const {
            if (!i || i + 1 == size()) {
                const auto& endpoint = i ? *state_->last : state_->first;
                charge(endpoint);
                return endpoint;
            }
            if (i <= state_->prefix.size()) return state_->prefix[i - 1];
            return thaw(state_->slots[i - 1 - state_->prefix.size()], comparison);
        }
        const Row& operator[](std::size_t i) const { return read(i); }
        struct Cursor {
            const PendingRows& rows;
            std::size_t at;
            const Row& operator*() const { return rows[at]; }
            Cursor& operator++() { ++at; return *this; }
            bool operator!=(const Cursor& other) const { return at != other.at; }
        };
        Cursor begin() const noexcept { return {*this, 0}; }
        Cursor end() const noexcept { return {*this, size()}; }
    };
    static_assert(sizeof(PendingRows<PendingEntry>) == sizeof(std::vector<PendingEntry>),
                  "retain the adapter queue layout");

    void configure_pending(const CacheDefaults::LinkWindows& policy) noexcept {
        pending_bracket_legs_.configure(policy);
        pending_entries_.configure(policy);
        pending_same_bar_commands_.configure(policy);
        source_shadow_pending_.configure(policy);
        pending_coof_requests_.configure(policy);
    }

    struct PendingMarginRevival {
        PlacementSnapshot snapshot;
        std::int32_t decline_bar = -1;
    };

    NativeStrategyHost& require_host() const;
    bool modeled_input() const;
    // Writes one trade's exit phase, refolding when the write lands below the
    // final mark.
    void set_exit_phase(std::size_t trade_index, std::uint8_t phase);
    double cohort_exposure_for(const CohortFacts&) const;
    compat::pine::CapClock cap_clock(const NativeDecisionContext&) const;
    compat::pine::Calculation cap_calculation(const NativeDecisionContext&) const;
    IExecutionConsumer* bound_consumer() const noexcept;
    struct RelativeLegShape {
        PineOrderFamily family = PineOrderFamily::ExitLimit;
        native_order::Trigger trigger = native_order::Limit{};
        double signed_ticks = 0.0;
        double operand_ticks = 0.0;
    };
    void reset_projection() noexcept;
    double default_sizing_quotient(const PineSizingSnapshot&, const pine::orders::Settings&) const;
    double default_sizing_units(const PineSizingSnapshot&) const;
    bool charges_cash_fee() const noexcept;
    // A percent-of-equity default quantity under a cash commission (per
    // order or per contract) takes its percentage of strategy.equity and
    // leaves out the fee its own order pays.
    bool default_sizing_reserves_cash_fee() const noexcept;
    void refresh_pending_view() noexcept;
    using ReceiptHighWaterReader = std::uint64_t (*)(const NativeStrategyHost&) noexcept;

    // Retired receipt-reader bindings that PineStrategyHost installed
    // at every begin. They only identified the host as a
    // PineStrategyHost. The readers ask the host's
    // PineStrategyHost view instead, so nothing reads or writes these two
    // slots; they keep this class's layout, which is part of
    // PineStrategyHost's and so of the generated script's ABI. Removing
    // both slots and ReceiptHighWaterReader requires an engine_script_run
    // epoch change because it alters that ABI's layout.
    ReceiptHighWaterReader event_high_water_reader_ = nullptr;
    ReceiptHighWaterReader terminal_receipt_high_water_reader_ = nullptr;
    int projected_pending_size() const;
    bool projected_pending_at(int index, const PlacementSnapshot*& snapshot,
                              native_order::RequestHandle& handle) const;
    int projected_raw_pending_size() const noexcept;
    bool projected_raw_pending_at(int index, const PlacementSnapshot*& snapshot,
                                  native_order::RequestHandle& handle, bool comparison = false) const;
    static bool same_projected_order(const PlacementSnapshot& left,
                                     const PlacementSnapshot& right) noexcept;
    // What became of a call that places an order.
    enum class CallResult { Accepted, Refused, RefusedAtPrice };

    // @source-state begin
    NativeStrategyHost* host_ = nullptr;
    mutable std::shared_ptr<detail::ExitScratchContext> exit_scratch_;
    // Command data shared with live and deferred placements.
    mutable std::shared_ptr<detail::CommandScratchRun> trade_scratch_run_;
    const PineScheduler* input_scheduler_ = nullptr;
    // Run-result evidence, not executable state. Only the scheduler advances
    // an observation row; the matching book never reads its prices or counts.
    mutable std::vector<HistoryTickCoverage> history_coverage_;
    PineStrategyConfig config_{};
    bool history_declared_pooc_ = false, history_declared_coof_ = false;
    std::uint64_t history_evaluation_ = 0;
    std::uint64_t history_observations_digest_ = 1469598103934665603ULL;
    void begin_history_evaluation(std::uint64_t ordinal);
    void end_history_evaluation() noexcept;
    StagedConfiguration staged_{};
    void stage_values(const StagedConfiguration&, const InputsMap&, const std::vector<std::int64_t>&,
                      const std::vector<double>&, const CacheDefaults::LinkWindows&,
                      const std::string& directory, ScratchIoPolicy);
    mutable std::uint64_t run_counter_ = 0;
    std::uint64_t source_sequence_ = 0;
    std::uint64_t command_ordinal_ = 0;
    std::uint64_t broker_open_epoch_ = 0;
    std::int64_t last_broker_open_ms_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t source_command_sequence_ = 0;
    std::int32_t entry_attempt_bar_ = -1;
    std::uint32_t entry_attempts_on_bar_ = 0;
    PendingRows<PendingBracketLeg> pending_bracket_legs_;
    PendingRows<PendingEntry> pending_entries_;
    std::vector<DelayedMarketOrder> delayed_market_orders_;
    PendingRows<PendingSameBarCommand> pending_same_bar_commands_;
    PendingRows<SourceShadowPending> source_shadow_pending_;
    double pending_same_bar_close_qty_ = 0.0;
    std::vector<PendingRelativeExit> pending_relative_exits_;
    // Mutable: the kernel's arm hook is const and records the level it
    // installed on the leg it restated.
    mutable std::vector<AnchoredRelativeLeg> anchored_relative_legs_;
    AnchoredRelativeStats anchored_relative_stats_{};
    std::int64_t anchored_cohort_sequence_ = 0;
    std::vector<PerEntryExit> per_entry_exits_;
    PendingRows<PendingCoofRequest> pending_coof_requests_;
    std::vector<PendingMarginRevival> pending_margin_revivals_;
    std::vector<native_order::RequestHandle> first_open_newborns_;
    // The dropped-close receipts were a log no decision reads;
    // The extension keeps their count and a running digest, each folded once
    // (fold_dropped_close, pine_state_hash.cpp).
    std::uint64_t dropped_close_count_ = 0;
    std::uint64_t dropped_close_digest_ = 1469598103934665603ULL;
    std::vector<OpenEntryFeeFact> open_entry_fees_;
    // Current executions settle synchronously, while their generic Applied
    // notification is delivered after the enclosing callback.  Record the
    // source-cohort debit so a second immediate command sees the new basis,
    // then suppress just that duplicate debit at notification delivery.
    std::unordered_set<std::uint64_t> current_debited_applied_ordinals_;
    std::unordered_set<std::uint64_t> intraday_loss_relabel_ordinals_;
    // Incarnation zero (never an opening) dates the first percentage TP fill
    // this cycle. Only openings after it need a date. Units are the basis
    // before FIFO cuts. Shadowed lots retain the existing slot-retirement rule.
    struct OpeningExitFacts {
        std::uint64_t applied = 0;
        double units = 0.0;
        bool shadowed = false;
    };
    std::unordered_map<std::uint64_t, OpeningExitFacts> opening_exit_facts_;
    // Preserve the host layout without constructing the retired ledgers.
    alignas(std::map<SourceId, double>) [[maybe_unused]] std::byte reserved_ledger_bytes[
        2 * sizeof(std::map<SourceId, double>) + 3 * sizeof(std::vector<SourceId>)
        + 2 * sizeof(std::unordered_map<SourceId, std::uint64_t>) + 4 * sizeof(std::uint64_t)];
    std::uint64_t last_applied_ordinal_ = 0;
    bool materializing_relative_ = false;
    // The parent whose fill the current materialize_relative_exits re-run
    // serves; only that parent's armed anchored legs are adoptable. Set
    // without materializing_relative_, it is the opening an exit call made
    // at that opening's fill places its one order for
    // (arm_standing_exits_for_opening).
    native_order::RequestHandle materializing_parent_{};
    // Use the reserved word without changing the published host layout.
    order_action::PositionProjection projection_{};
    std::uint32_t : 32;
    std::uint32_t : 32;
    std::uint64_t next_sequential_group_ = 0;
    bool source_batch_mutated_ = false;
    bool coof_recalc_active_ = false;
    bool coof_first_open_ = false;
    std::uint8_t : 8; // Preserve the next field's offset in the script host.
    // Whether the recalculating fill booked the forced_execution_price the
    // adapter set on its request (a fill AT a path point), not the matcher's
    // own price. It sits in the padding before the
    // next 8-byte member, so the class layout does not move.
    bool coof_fill_forced_ = false;
    std::uint8_t : 8; // Retired cancellation carry.
    std::uint64_t coof_market_entry_recalc_incarnation_ = 0;
    std::uint64_t coof_market_entry_recalc_fill_seq_ = 0;
    std::uint64_t coof_current_fill_seq_ = 0;
    double coof_fill_cursor_t_ = std::numeric_limits<double>::quiet_NaN();
    double coof_fill_target_print_ = std::numeric_limits<double>::quiet_NaN();
    NativeDecisionContext coof_context_{};
    Bar coof_script_bar_{};
    bool coof_script_bar_valid_ = false;
    // The per-script-bar POOC close basis was a log no
    // decision reads (the first basis each bar); the hash keeps the last bar key,
    // the count and a running digest of the first basis of each new bar.
    std::int64_t pooc_close_basis_last_bar_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t pooc_close_basis_count_ = 0;
    std::uint64_t pooc_close_basis_digest_ = 1469598103934665603ULL;
    double pooc_open_basis_ = 0.0;
    std::int64_t pooc_open_script_bar_ = std::numeric_limits<std::int64_t>::min();
    std::int64_t close_all_pending_script_bar_ = std::numeric_limits<std::int64_t>::min();
    // Reserved space in the script host for the retired close state.
    std::uint64_t : 64;
    std::uint64_t : 64;
    double last_fx_rate_ = std::numeric_limits<double>::quiet_NaN();
    std::int64_t position_open_script_bar_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t position_open_epoch_ = 0;
    std::int32_t position_open_bar_index_ = -1;
    NativePathPhase position_open_phase_ = NativePathPhase::None;
    bool position_open_priced_ = false;
    std::int64_t last_margin_call_script_bar_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t : 64; // Retired close checkpoint.
    // Retired checkpoint deferral: a carried
    // process_orders_on_close short used to wait behind its bar's close market
    // fills; TradingView checks its checkpoint over
    // the bar's path before the script instead. Never set now, and kept as
    // the constant it folds into the broker-state hash.
    std::int64_t pooc_close_checkpoint_deferred_ms_ = std::numeric_limits<std::int64_t>::min();
    std::int32_t signal_close_mc_event_bar_ = -1;
    std::int64_t signal_close_mc_position_cycle_ = 0;
    std::uint64_t signal_close_mc_entry_incarnation_ = 0;
    std::uint64_t signal_close_mc_fill_seq_ = 0;
    double signal_close_mc_before_qty_ = std::numeric_limits<double>::quiet_NaN();
    double signal_close_mc_remaining_qty_ = std::numeric_limits<double>::quiet_NaN();
    std::uint64_t last_margin_call_event_ordinal_ = 0;
    std::uint64_t last_margin_call_entry_incarnation_ = 0;
    std::int64_t last_margin_call_position_cycle_ = 0;
    bool last_margin_call_at_script_close_ = false;
    double last_margin_call_closed_units_ = 0.0;
    double last_margin_call_remaining_units_ = 0.0;
    std::int64_t risk_coof_direct_script_bar_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t cap_latest_fill_ = 0;
    Bar policy_script_bar_{};
    bool policy_script_bar_valid_ = false;
    std::unordered_set<std::uint64_t> market_pyramid_adds_;
    std::unordered_map<std::uint64_t, NativeTrailState> trail_state_at_open_;
    // The trails retune_carried_trails_for_tick_reach re-priced for the bar
    // in flight, each with its own trailing distance; empty between bars.
    std::vector<std::pair<native_order::RequestHandle, double>> carried_trail_retunes_;
    bool stream_mode_ = false;
    bool session_flags_per_leg_ = false;
    SourceDayLedger day_ledger_{};
    PineRiskState risk_{};
    ShortSeedPlan short_seed_{};
    PendingShortSeedPlan pending_short_seed_{};
    native_order::RequestHandle short_seed_long_candidate_{};
    int last_bar_dual_entry_path_ = 0;
    std::int64_t last_bar_dual_entry_script_open_ms_ =
        std::numeric_limits<std::int64_t>::min();
    PendingIntentView pending_view_{};
    ::pineforge::detail::ScratchSequence<std::uint8_t> trade_exit_phase_;
    [[maybe_unused]] std::uint64_t reserved_publication_words[16]{};
    std::size_t exit_phase_final_ = 0;
    std::uint64_t exit_phase_digest_ = 1469598103934665603ULL;
    // The journal supplies the count, last sequence and digest at hash time.
    mutable std::size_t admission_events_folded_ = 0;
    mutable std::uint64_t admission_events_last_ = 0;
    mutable std::uint64_t admission_events_digest_ = 1469598103934665603ULL;
    // @source-state end
    // Keep the script host's layout, including the string's lifetime at
    // its original offset. The retired checkpoints have no broker state.
    [[maybe_unused]] std::uint64_t reserved_checkpoint_words[9]{};
    [[maybe_unused]] SourceId reserved_checkpoint_id{};
    std::uint64_t : 64;
    // Diagnostic work counter: written from const methods, never read by a
    // decision, deliberately outside source state and the broker hash.
    mutable PendingScanWork pending_scan_work_{};
    std::uint8_t : 8;
    // The bound host's PineStrategyHost view (pine_view_of),
    // kept with the host it was taken from. It was a thread_local memo, and a
    // strategy module is dlopen'd, where every thread_local read is a dynamic
    // TLS lookup. Not state: a function of host_.
    mutable const NativeStrategyHost* pine_view_host_ = nullptr;
    mutable PineStrategyHost* pine_view_ = nullptr;
    PineStrategyHost* pine_view_of(NativeStrategyHost* host) const noexcept;
    OrderLink::Run* loss_limit_run() const noexcept;
    // These scratch fields have pinned offsets in test_abi_layout_probe.
    // The containers are no longer populated.
    struct RetiredRowScratch {
        std::vector<std::uint64_t> roots;
        std::vector<std::uint64_t> askable_origins;
        std::vector<std::uint64_t> live_groups;
        std::vector<std::int32_t> source_bars;
        std::vector<std::pair<std::uint64_t, const PlacementSnapshot*>> candidates;
        std::vector<std::uint64_t> candidate_names;
        std::vector<std::uint64_t> first_reissues;
        std::vector<const PlacementSnapshot*> origin_pins;
        std::vector<std::uint64_t> doomed;
        struct HeldLeg {
            std::uint64_t incarnation = 0;
            const PlacementSnapshot* row = nullptr;
            std::uint64_t read_through = 0;
            bool released = false;
        };
        std::vector<HeldLeg> held;
        std::vector<std::uint64_t> released;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> unsuperseded;
        std::uint64_t reissue_high_water = 0;
        std::int64_t reissue_cycle = -1;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> reissues;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> next_reissues;
        std::vector<std::size_t> new_candidates;
        std::vector<std::size_t> known_candidates;
        std::vector<std::size_t> unresolved_candidates;
        std::vector<std::uint64_t> adopted_reissues;
        // Family counts for the policy input fixture.
        static constexpr std::size_t family_count =
            static_cast<std::size_t>(PineOrderFamily::Risk) + 1;
        static constexpr std::size_t market_order_slot = family_count;
        static constexpr std::size_t exit_policy_slot = family_count + 1;
        std::size_t live_families[family_count + 2]{};
        bool origin_fronts_pinned = true;
    };
    RetiredRowScratch retired_row_scratch_;
    void count_live(const PlacementSnapshot&, bool adding) noexcept;
    bool has_live_trail_policy() const noexcept;
    void fold_admission_events() const;
    // Diagnostic only; never folded into continuation state.
    mutable std::uint64_t projected_raw_pending_calls_ = 0;
    // A disposable projection of current raw positions, never row pointers.
    // Queue writers invalidate the projection before mutation.
    std::uint64_t pending_projection_version_ = 0;
    mutable std::uint64_t projected_pending_version_ = 0;
    mutable bool projected_pending_valid_ = false;
    // First raw index per projected row followed by one link per raw
    // position. Use the former second vector's footprint for the count and
    // shared snapshot, preserving the following fields' offsets.
    mutable std::vector<int> projected_pending_indexes_;
    mutable std::size_t projected_pending_count_ = 0;
    std::shared_ptr<const detail::StagedValues> staged_values_;
    static_assert(sizeof(projected_pending_count_) + sizeof(staged_values_) == sizeof(std::vector<int>));
    std::size_t snapshot_window_bytes() const noexcept;
    bool ensure_projected_pending_index() const;
    int projected_pending_next(int index) const;
    int projected_raw_pending_next(int raw) const noexcept;
    // Bump the version before mutation. Do not keep the returned reference
    // across another pending_write of the same container.
    template<class Row> Row& pending_write(Row& row) noexcept {
        refresh_pending_view();
        return row;
    }
    static int scan_projected_pending_size(const PineExecutionAdapter&);
    static bool scan_projected_pending_at(
        const PineExecutionAdapter&, int index, const PlacementSnapshot*&,
        native_order::RequestHandle&, int* raw_index = nullptr);

public:
    // The queued-request fixture counts both inline and external owners.
    struct RetirementPopulation {
        std::uint64_t pending = 0, owners = 0;
    };
    RetirementPopulation retirement_population() const;

private:
    void finish_retirement_phases();
};

} // namespace pineforge::source
