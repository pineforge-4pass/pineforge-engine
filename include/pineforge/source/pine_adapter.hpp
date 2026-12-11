#pragma once

// Pine-only lowering facts. This header deliberately sits above the generic
// native-host surface: no native kernel type learns a Pine source identifier,
// sizing convention, or lifecycle vocabulary from it.
#include <pineforge/native_host.hpp>
#include <pineforge/compat/pine/exit_activation.hpp>
#include <pineforge/compat/pine/exit_lifecycle.hpp>
#include <pineforge/compat/pine/intraday_cap.hpp>
#include <pineforge/compat/pine/order_birth.hpp>
#include <pineforge/compat/pine/order_priority.hpp>
#include <pineforge/compat/pine/reservation_expansion.hpp>
#include <pineforge/source/market_admission.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/detail/disk_resident_id_table.hpp>
#include <pineforge/detail/id_pair_store.hpp>
#include <pineforge/detail/adapter_exposure_storage.hpp>
#include <pineforge/detail/scratch_sequence.hpp>
#include <pineforge/source/exit_scratch.hpp>
#include <pineforge/source/live_source_identity.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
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
class PositionTailSpill;
class PositionTailSummary;
struct CommandScratchRun;
}

// The v4 digest folds the adapter's live state -- the placement rows it
// still holds, compact records of the erased ones, the pending queues -- and
// running digests of its append-only logs, each element folded once, so the
// extension costs what is live per read, not what the run has done.
// This retirement representation also covers terminal exit fills, which
// fold conditionally, and wholly settled bracket families use the explicit
// pineforge-settled-bracket-families/v1 subdomain (native-feature-parity.md).
inline constexpr char kSourceAdapterDomain[] = "pineforge-source-adapter/v4";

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
    double margin_long = 100.0;
    double margin_short = 100.0;
    bool close_entries_rule_any = false;
    bool src_series_active = false;
    int backtest_fill_limits_assumption = 0;
    PineVaripStorage varip_storage = PineVaripStorage::Unknown;
    bool calc_on_every_history_tick = false;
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
};

struct PineSizingSnapshot {
    double equity = std::numeric_limits<double>::quiet_NaN();
    double price = std::numeric_limits<double>::quiet_NaN();
    double fx = std::numeric_limits<double>::quiet_NaN();
    double mark = std::numeric_limits<double>::quiet_NaN();
    double frozen_units = std::numeric_limits<double>::quiet_NaN();
    bool at_fill = false;
    // strategy.equity at `mark`: every open entry fee charged, the cash ones
    // included, which `equity` restores for the money gates. Recorded at
    // every mark; a percent-of-equity default quantity converts it under a
    // cash commission (default_sizing_reserves_cash_fee), one set later too.
    double strategy_equity = std::numeric_limits<double>::quiet_NaN();
    // Captured with the signal, before any deferred submission. Zero is
    // the ordinary chart-close schedule.
    std::uint64_t placement_evaluation = 0;
};

// Source placement evidence keyed by the native request handle, read by the
// const terms/precommit/projection methods. It is written at the
// submit/replace/applied boundaries, and a retained row is also rewritten in
// place after them -- a filled entry's row when its first exit is attached,
// and the adapter's whole-table scans (suspending, reviving or preserving
// brackets) -- so a row is not immutable evidence of its placement.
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
    // binds the exit to that fill's lot (ExitBindingRuleSwitches).
    bool pending_bound_exit = false;
    // This entry survived the session's loss block at the closing print.
    bool closing_loss_reentry = false;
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
    bool affordability_keep_mc_close_surplus = false;
    bool reverse_to = false;
    bool replaced_opening = false;
    bool replacement_predecessor_market = false;
    bool terms_priced_reverse = false;
    double frozen_reversal_transaction = std::numeric_limits<double>::quiet_NaN();
    std::int64_t placement_cycle = 0;
    std::uint64_t sequential_group = 0;
    std::uint8_t sequential_rank = 0;
    bool has_full_entry_bracket = false;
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
    // K2 :56, K6 :85-:88. The former reservation slots keep the
    // placement layout. These numbers belong to the send, not a match.
    double send_close = 0.0;
    double short_margin_per_price_unit = 0.0;
    double send_close_equity = 0.0;
    bool close_retire_ledger_whole = false;
    double long_margin_per_price_unit = 0.0;
    double margin_per_price_unit(bool buy) const noexcept {
        const double scale[] = {short_margin_per_price_unit, long_margin_per_price_unit};
        return scale[buy]; // fraction * point value * send FX
    }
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
    // A close-first entry (MarginRuleSwitches::close_first_admission): the
    // script called strategy.close(<held id>) or strategy.close_all() of the
    // position this entry opposes earlier on the entry's own script bar.
    // Recorded once, at the entry() call; both admission halves read it.
    bool close_first_entry = false;
    bool history_cancel_close = false;
    bool history_whole_lot_close = false;
    // A reversal the placement half refused at its signal (rule 5);
    // it stays placed so the script's later close of the held id is an
    // ordinary close, and drops at its fill.
    bool signal_price_refused = false;
    bool projection_over_pyramiding = false;
    bool projection_opposite_market_predecessor = false;
    // Set when a pure stop entry under process_orders_on_close (pyramiding=1,
    // bar magnifier on, fixed unit qty, no OCA) is co-placed from flat on the
    // same bar as an earlier same-direction market entry (#1141). Kept separate
    // from projection_over_pyramiding so only validate_precommit's #1141 guard
    // reads it; margin-0 withdrawal, exit reservations and observers keep
    // main's projection_over_pyramiding value. It sits in the padding before
    // projection_predecessor so every pinned PlacementSnapshot offset holds.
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
    // This market entry's place in its cascade if it fills on its birth bar.
    std::uint8_t market_cascade_depth = 0;
    double projection_tv_carry_qty = 0.0;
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

class PlacementTable;

namespace detail {
// The tombstone audit of the placement table. A build whose
// every TU is compiled with -DPINEFORGE_PLACEMENT_AUDIT=1 (CMAKE_CXX_FLAGS)
// keeps every erased row aside instead of freeing it, and records every read
// that would have reached one: a lookup of an erased incarnation, and a
// whole-table scan whose predicate an erased row satisfies. Readers see
// exactly what an ordinary build sees; the audit only counts, and prints its
// counts at exit (to $PINEFORGE_PLACEMENT_AUDIT_LOG, else stderr). One
// process-wide record: audit single-threaded runs. Not installed API.
void placement_audit_erase(const PlacementTable* table, std::uint64_t incarnation,
                           PlacementSnapshot&& row);
void placement_audit_forget(const PlacementTable* table) noexcept;
void placement_audit_miss(const PlacementTable* table, std::uint64_t incarnation,
                          unsigned line) noexcept;
void placement_audit_scan_hit(const PlacementTable* table, std::uint64_t incarnation,
                              unsigned line) noexcept;
// The erased rows the audit keeps for `table`, ascending, or null.
const std::vector<std::pair<std::uint64_t, const PlacementSnapshot*>>*
placement_audit_tombstones(const PlacementTable* table);

// The TradingView margin rules pinned on the tapes under
// tests/fixtures/margin_call_rules, tests/fixtures/margin_ledger_rules and
// tests/fixtures/admission_rules, one switch each so a regression bisects per
// rule; all on, only tests change one. Process-wide, read by every adapter;
// not installed API and no strategy input reaches it.
//
// The admission at the signal and at the fill is two switches:
// unified_placement is its placement half (rules 2 and 5 at the signal close
// for default orders and reversals; the block in entry() and the signal half
// inside resolve_terms) and fill_price_recheck its fill half (sig10(sig10(E) /
// (Q m)) against the slipped tick-built fill quote, a whole drop).
// close_first_admission exempts a close-first entry -- one the script placed
// behind its own strategy.close(<held id>) or strategy.close_all() of the
// position it opposes, on the same bar -- from rule 5 and from the fill half;
// rule 2 still judges it.
struct MarginRuleSwitches {
    bool slipped_signal_admission = true; // placement: money at c', price at c' +- slip
    bool unified_placement = true;        // placement half: rules 2 and 5 at the signal
    bool fill_price_recheck = true;       // fill half: the price-scale re-check
    bool close_first_admission = true;    // a close-first entry: rule 2 only
    bool gain_loss_money = true;          // realized money as the G + L sums
    bool dust_unit_call = true;           // a dust restore calls one unit
    bool long_open_close_checks = true;   // a long's one-unit call at open, low and close
    bool negative_free_cash_call = true;  // negative free cash calls the unit too
    bool coof_next_point_close = true;    // COOF close after a call at the next point
    bool close_point_reversal = true;     // a close_all sized before a close-point call
    // At the open, the orders the opening print executes fill before the
    // margin check runs there.
    bool point_fills_before_margin = true;
    // The point order counts a stop or limit leg of a strategy.exit that also
    // trails (trail_points, trail_offset or trail_price) like any other
    // protective exit: the trail leaves the reached leg's order unchanged.
    bool point_order_trailing_exits = true;
    // The pyramiding cap counts open close-ledger records, one per entry
    // fill not yet booked, not physical lots.
    bool pyramiding_ledger_records = true;
    // A partial strategy.exit child that filled is never revived for the
    // entry incarnation it filled under.
    bool exit_child_tombstones = true;
    // Rule 2's exact tie judges a reversal beside resting exit stop/trail legs.
    bool tie_reversal_beside_exits = true;
};
MarginRuleSwitches& margin_rule_switches() noexcept;

// One switch per TradingView rule pinned on the tapes under
// tests/fixtures/explicit_qty_floor and tests/fixtures/pooc_close_bar_fills, so
// a regression bisects per rule. All on; only tests change one. Process-wide,
// read by every adapter and source host; not installed API, and no strategy
// input reaches it. The session clock rule keeps its own switch (session_time.hpp).
struct ScriptRuleSwitches {
    // An explicit strategy.entry quantity the grid floor would snap UP to a
    // grid point (within 1e-6 of a lot below it) is floored on its shortest
    // decimal instead: 3124.9999999999973 trades 3124.
    bool explicit_qty_decimal_floor = true;
    // Script-visible strategy.equity / strategy.openprofit mark an open
    // position at the tick-built close floor(close / mintick + 0.5) * mintick
    // when the close is off the tick grid (NYSE:F 15m half-cent closes).
    bool equity_tick_mark = true;
    // Under process_orders_on_close, a stop entry and its re-issued bracket
    // that both fill inside one bar settle before the close-time script even
    // when the book still holds an exit whose entry is neither open nor
    // working (flush_pending_bracket_legs).
    bool pooc_bracket_skips_inert_exits = true;
    bool coof_forced_fill_at_waypoint = true;
};
ScriptRuleSwitches& script_rule_switches() noexcept;

// One switch per part of TradingView's strategy.exit binding rule, pinned on
// the tapes under tests/fixtures/exit_binding, the pending-* tapes of
// tests/fixtures/global_exit_children, tests/fixtures/cross_side_exit and
// tests/fixtures/same_side_exit and tests/fixtures/per_entry_exit, so a
// regression bisects per part. A strategy.exit binds when it is called: to
// its entry's open lots, else to the entry id while an order of it is
// working, else the call is ignored. Every part but
// global_exit_binds_held_position and global_exit_per_entry_levels acts only
// with margin requirements off (margin_long = margin_short = 0), the
// setting of their tapes. All on; only
// tests change one. Process-wide, read by every adapter; not installed API,
// and no strategy input reaches it.
struct ExitBindingRuleSwitches {
    // An exit called in position for an entry id with no lot but a limit or
    // stop order working is bound to the id: a close or the flat does not
    // remove it, a cancel of the id's order keeps it for the id's next order,
    // and the id's next fill binds it (PlacementSnapshot::pending_bound_exit).
    bool pending_bound_exit_survives_flat = true;
    // A global exit called while the book is flat binds to the limit and
    // stop entry orders working then: it waits for their fill instead of
    // ending on the flat book.
    bool global_exit_binds_working_entries = true;
    // Under process_orders_on_close an entry order of the side a close
    // flattens, resting from an earlier bar, survives that close when it is
    // a stop, as a limit does.
    bool resting_stop_entry_survives_close = true;
    // Under process_orders_on_close a priced add of an id holding no lot,
    // still at the pyramiding cap once its bar's closes are done, leaves the
    // book at the next opening, judged at that opening only.
    bool priced_add_at_cap_not_placed = true;
    // A global exit called while a position is held binds to that position,
    // whatever the margin setting: an entry order of either side working
    // beside it (resting, placed earlier in the same calculation, or queued
    // by a fill recalculation) lends it neither its side nor its price
    // basis, nor a wait for its fill. Its limit and stop rest on the held
    // side and a profit, loss or trail leg resolves against the held
    // position (PineExecutionAdapter::exit()).
    bool global_exit_binds_held_position = true;
    // Such a held global exit with relative legs (profit, loss) covers the
    // position entry by entry once it holds two entries: each entry has its
    // own bracket at levels from its own fill price, an entry filling after
    // the call gets its bracket at its fill (live for the rest of that bar),
    // each bracket fills once and closes the oldest open trade, and a book
    // that goes flat ends the brackets left (tests/fixtures/per_entry_exit;
    // PineExecutionAdapter::per_entry_exit_call()). Pinned without
    // calc_on_order_fills or process_orders_on_close, on the chart's own bars,
    // under the FIFO close rule.
    bool global_exit_per_entry_levels = true;
};
ExitBindingRuleSwitches& exit_binding_rule_switches() noexcept;

// One switch per part of TradingView's same-pass position view under
// process_orders_on_close, pinned on the tapes under
// tests/fixtures/pooc_close_fill_view: an order that fills at the bar's close
// stays invisible to the script pass that placed it. Both parts act only at
// the re-issued exit that exit() fills at its call (its current-close path,
// stop or limit leg); an ordinary close_all keeps its own size freeze
// Freeze-aware. All on; only tests change one. Process-wide, read by every adapter;
// not installed API, and no strategy input reaches it.
struct PoocCloseFillViewSwitches {
    // The rest of the pass reads the pre-fill strategy.position_size (and so
    // strategy.position_size[1] < 0 and strategy.position_size == 0 stays
    // false until the next bar).
    bool current_exit_keeps_position_view = true;
    // ... and the pre-fill strategy.position_avg_price, while the frozen
    // view holds. Needs current_exit_keeps_position_view.
    bool current_exit_keeps_average_price = true;
};
PoocCloseFillViewSwitches& pooc_close_fill_view_switches() noexcept;
} // namespace detail

#ifndef PINEFORGE_PLACEMENT_AUDIT
#define PINEFORGE_PLACEMENT_AUDIT 0
#endif

// Source placement evidence, keyed by the native request handle's
// incarnation. Handles are monotonically allocated by the native core, so the
// rows are held in incarnation order: a dense window of the recent
// incarnations, indexed directly, and below it the few older rows that
// outlived it. A row lives in a heap node of its own, so a reference to it
// survives every insert and every erase of another row.
//
// A row is erased once the request it describes is no longer
// working and nothing can read it again (PineExecutionAdapter::
// erase_retired_rows), so the table holds what is live, not everything the
// run ever placed. What later logic still consults of an erased row is kept
// here in compact records -- the per-id command-sequence minima and the
// non-margin source ids -- and by the adapter itself (bracket families,
// cohorts). high_water() still names the largest incarnation ever inserted.
class PlacementTable {
public:
    template<bool IsConst>
    class Iterator {
        using Owner = std::conditional_t<IsConst, const PlacementTable, PlacementTable>;
        using Snapshot = std::conditional_t<IsConst, const PlacementSnapshot, PlacementSnapshot>;
        struct Reference {
            Reference(std::uint64_t key, Snapshot& value) : first(key), second(value) {}

            std::uint64_t first = 0;
            Snapshot& second;
        };

    public:
        // libstdc++ dispatches std::find_if/any_of on iterator_traits; a
        // proxy iterator must still publish the five Cpp17 typedefs (libc++
        // tolerated their absence, GCC on the Cloud Run runner did not).
        using iterator_category = std::forward_iterator_tag;
        using value_type = Reference;
        using difference_type = std::ptrdiff_t;
        using pointer = Reference*;
        using reference = Reference;

        Iterator() = default;

        Reference operator*() const { return {key_, borrow()}; }
        Reference* operator->() const {
            reference_.emplace(key_, borrow());
            return &*reference_;
        }
        Iterator& operator++() {
            const auto next = owner_->next_after(key_);
            key_ = next.first;
            row_ = next.second;
            return *this;
        }
        Iterator operator++(int) {
            Iterator before = *this;
            ++*this;
            return before;
        }
        bool operator==(const Iterator& other) const noexcept {
            return owner_ == other.owner_ && key_ == other.key_;
        }
        bool operator!=(const Iterator& other) const noexcept { return !(*this == other); }

    private:
        friend class PlacementTable;
        Iterator(Owner* owner, std::uint64_t key, Snapshot* row)
            : owner_(owner), key_(key), row_(row) {}
        Snapshot& borrow() const {
            if constexpr (!IsConst) ++owner_->pending_observer_version_;
            return *row_;
        }
        Owner* owner_ = nullptr; // Nodes stay stable; key 0 is end().
        std::uint64_t key_ = 0;
        Snapshot* row_ = nullptr;
        mutable std::optional<Reference> reference_;
    };

    using iterator = Iterator<false>;
    using const_iterator = Iterator<true>;

    PlacementTable() = default;
    explicit PlacementTable(std::size_t cache_bytes) : erased_minima_(cache_bytes) {}
    PlacementTable(std::size_t cache_bytes, std::size_t sequence_bytes)
        : sequence_cache_capacity_(CacheCapacity::from_payload(512, sequence_bytes)),
          erased_minima_(cache_bytes) {}
    PlacementTable(CacheCapacity minima, CacheCapacity sequence)
        : sequence_cache_capacity_(sequence), erased_minima_(minima) {}
    // Run setup only, after clear() and before directory/slab binding.
    void set_cache_capacity(CacheCapacity minima, CacheCapacity sequence) {
        erased_minima_.set_cache_capacity(minima);
        sequence_cache_capacity_ = sequence;
        sequence_index_.reset();
    }
    PlacementTable(const PlacementTable&) = delete;
    PlacementTable& operator=(const PlacementTable&) = delete;
    PlacementTable(PlacementTable&&) noexcept = default;
    PlacementTable& operator=(PlacementTable&&) noexcept = default;

    void set_auxiliary_tables_directory(const std::string& directory);
    void bind_auxiliary_scratch_tables(const std::shared_ptr<::pineforge::detail::ScratchSlab>&);
    void fixture_use_memory_auxiliary_tables();
    std::uint64_t auxiliary_disk_bytes() const noexcept;
    std::size_t size() const noexcept { return size_; }
    std::size_t max_size() const noexcept { return window_.max_size(); }
    // Largest incarnation ever inserted, erased rows included. Incarnations
    // are monotone, so a handle above this mark at an observation time was
    // unknown to every adapter collection populated before that observation.
    std::uint64_t high_water() const noexcept { return high_water_; }
    std::array<std::uint64_t, 5> sequence_work() const noexcept;
    std::uint64_t erased_rows() const noexcept { return erased_rows_; }
    // The window is reserved for the rows a run keeps live at once, not for
    // every incarnation it will allocate: the table stays O(live).
    void reserve(std::size_t count) {
        window_.reserve(std::min<std::size_t>(count, kWindowReserve));
    }
    void clear() noexcept { ++pending_observer_version_;
        window_.clear();
        head_ = 0;
        base_ = 1;
        window_rows_ = 0;
        old_.clear(); reset_storage_work();
        size_ = 0;
        high_water_ = 0;
        erased_rows_ = 0; visited_slots_ = 0;
        erased_digest_ = kFoldBasis;
        erased_minima_.clear(); sequence_index_.reset(); sequence_queries_ = sequence_rows_ = 0;
        erased_foreign_ids_.clear();
#if PINEFORGE_PLACEMENT_AUDIT
        detail::placement_audit_forget(this);
#endif
    }
    std::uint64_t visited_slots() const noexcept { return visited_slots_; } // Observer only; never folded.
    iterator begin() noexcept {
        const auto first = next_after(0);
        return iterator(this, first.first, first.second);
    }
    iterator end() noexcept { return iterator(this, 0, nullptr); }
    const_iterator begin() const noexcept {
        const auto first = next_after(0);
        return const_iterator(this, first.first, first.second);
    }
    const_iterator end() const noexcept { return const_iterator(this, 0, nullptr); }
    // The first row above `incarnation`.
    const_iterator upper_bound(std::uint64_t incarnation) const noexcept {
        const auto next = next_after(incarnation);
        return const_iterator(this, next.first, next.second);
    }
    // Every row in incarnation order -- the order begin() walks: the older
    // rows, then the window's -- read straight off the storage rather than
    // re-found at every step. `visit(incarnation, row)` returns true to stop.
    // For a whole-table read: no row is inserted or erased while it runs.
    template<class Visit>
    [[gnu::always_inline]] void visit_rows(Visit&& visit) const {
        for (const auto& entry : old_) { ++visited_slots_;
            if (visit(entry.first, static_cast<const PlacementSnapshot&>(*entry.second))) return;
        }
        for (std::size_t index = head_; index < window_.size(); ++index) {
            const auto& slot = window_[index]; ++visited_slots_;
            if (slot
                && visit(base_ + static_cast<std::uint64_t>(index - head_),
                         static_cast<const PlacementSnapshot&>(*slot))) {
                return;
            }
        }
    }

#if PINEFORGE_PLACEMENT_AUDIT
    iterator find(std::uint64_t incarnation, unsigned line = __builtin_LINE()) noexcept {
        PlacementSnapshot* row = locate(incarnation);
        if (!row) {
            detail::placement_audit_miss(this, incarnation, line);
            return end();
        }
        return iterator(this, incarnation, row);
    }
    const_iterator find(std::uint64_t incarnation,
                        unsigned line = __builtin_LINE()) const noexcept {
        const PlacementSnapshot* row = locate(incarnation);
        if (!row) {
            detail::placement_audit_miss(this, incarnation, line);
            return end();
        }
        return const_iterator(this, incarnation, row);
    }
#else
    iterator find(std::uint64_t incarnation) noexcept {
        PlacementSnapshot* row = locate(incarnation);
        return row ? iterator(this, incarnation, row) : end();
    }
    const_iterator find(std::uint64_t incarnation) const noexcept {
        const PlacementSnapshot* row = locate(incarnation);
        return row ? const_iterator(this, incarnation, row) : end();
    }
#endif

    // Whether a row is held, as a fact about the table rather than a read of
    // the row (the tombstone audit does not count it).
    bool contains(std::uint64_t incarnation) const noexcept {
        return locate(incarnation) != nullptr;
    }

    PlacementSnapshot& at(std::uint64_t incarnation) { ++pending_observer_version_;
        PlacementSnapshot* row = locate(incarnation);
        if (!row) throw std::out_of_range("source placement handle is absent");
        return *row;
    }
    const PlacementSnapshot& at(std::uint64_t incarnation) const {
        const PlacementSnapshot* row = locate(incarnation);
        if (!row) throw std::out_of_range("source placement handle is absent");
        return *row;
    }

    template<class... Args>
    std::pair<iterator, bool> try_emplace(std::uint64_t incarnation, Args&&... args) { ++pending_observer_version_;
        if (incarnation == 0 || incarnation == std::numeric_limits<std::uint64_t>::max()) {
            throw std::length_error("source placement incarnation is out of range");
        }
        if (PlacementSnapshot* existing = locate(incarnation))
            return {iterator(this, incarnation, existing), false};
        std::unique_ptr<PlacementSnapshot> node;
        if (spare_.empty()) {
            node = std::make_unique<PlacementSnapshot>(std::forward<Args>(args)...);
        } else {
            // An erased row's node, reused: no allocation per placement in a
            // run that retires as fast as it places. Every field is assigned.
            node = std::move(spare_.back());
            spare_.pop_back();
            overwrite(*node, std::forward<Args>(args)...);
        }
        PlacementSnapshot* row = node.get(); prepare_place(incarnation);
        change_sequences(incarnation, nullptr, row); place(incarnation, std::move(node));
        ++size_;
        high_water_ = std::max(high_water_, incarnation);
        return {iterator(this, incarnation, row), true};
    }

    // Publish the derived identity update before replacing the retained row.
    // Rewritten predecessors never become erased history.
    void replace(std::uint64_t incarnation, PlacementSnapshot&& snapshot) {
        auto& row = at(incarnation); change_sequences(incarnation, &row, &snapshot); row = std::move(snapshot);
    }

    // Borrow the complete retirement workset before touching any row, cohort
    // side, bracket fact or digest. Duplicate single/pair keys are counted once.
    template<class Enumerate>
    void preflight_erased_rows(const Enumerate& enumerate) const {
        erased_minima_.preflight_keys([&](const auto& emit) {
            enumerate([&](const PlacementSnapshot& row) {
                emit(Minima::KeyView{row.source_id, std::nullopt});
                emit(Minima::KeyView{row.source_id, std::string_view(row.from_entry)});
            });
        });
    }

    // Erases a row. The compact records keep what later logic reads of it:
    // its command sequence under its (source_id, from_entry) and, for a
    // non-margin row, its source id. Returns false when no row is there.
    bool erase(std::uint64_t incarnation) { ++pending_observer_version_;
        const PlacementSnapshot* row = locate(incarnation);
        if (!row) return false;
        preflight_erased_rows([&](const auto& emit) { emit(*row); });
        // A failed derived write publishes no placement or erased-history change.
        change_sequences(incarnation, row, nullptr);
        try { fold_sequence(erased_minima_, *row); } catch (...) { sequence_index_.reset(); throw; }
        std::unique_ptr<PlacementSnapshot> node = take(incarnation);
        remember_erased(*node);
        --size_;
        ++erased_rows_;
#if PINEFORGE_PLACEMENT_AUDIT
        detail::placement_audit_erase(this, incarnation, std::move(*node));
#else
        if (spare_.size() < kSpareNodes) spare_.push_back(std::move(node));
#endif
        return true;
    }

    // Drops the window's empty prefix and, when the window has grown sparse
    // (a long-lived row holding its front while the rows behind it were
    // erased), moves its older rows below it, so the window stays about as
    // long as what is live. Moves no node: every reference stays valid.
    void compact();

    // Smallest command_sequence among the rows ever inserted whose source_id
    // is `source_id`: over the rows bound to `from_entry` when any is, else
    // over all of them; UINT64_MAX when no row carried the id. The retained
    // rows have a replacement-safe backed identity index; erased minima stay
    // separate. An explicitly present UINT64_MAX pair still falls back.
    std::uint64_t command_sequence_for(const std::string& source_id,
                                       const std::string& from_entry) const;
private: friend class PineExecutionAdapter; bool exit_sequences_certified() const noexcept; void begin_exit_sequence_certificate(); void watch_exit_sequence(const SourceId&, const SourceId&); void certify_exit_sequences() noexcept; public:
    // Whether an erased row that is not a margin close carried a source id
    // other than `first` and `second`: what a scan for such a row over every
    // placement ever made reads of the erased ones.
    bool erased_non_margin_id_outside(const SourceId& first,
                                      const SourceId& second) const noexcept {
        for (const auto& id : erased_foreign_ids_)
            if (id != first && id != second) return true;
        return false;
    }

    // The v4 extension fold's view of the erased rows: how many, and a
    // running digest of each one's identity (family, source id, from_entry,
    // command sequence), folded once, when it left.
    std::uint64_t erased_digest() const noexcept { return erased_digest_; }

private:
    static constexpr std::size_t kWindowReserve = 256;
    static constexpr std::size_t kSpareNodes = 64;
    static constexpr std::uint64_t kFoldBasis = 1469598103934665603ULL;
    struct SequenceIndex; SequenceIndex& sequence_index() const; std::array<std::uint64_t, 2> retained_sequences(const SourceId&, const SourceId&) const;
    // Single keys hold the minimum over any from_entry; pair keys hold the
    // exact (source_id, from_entry) minimum. Their separate key domains keep
    // an empty from_entry distinct from the any-entry summary. Neither the
    // directory nor old keys allocate per-id RAM in the bounded backend.
    using Minima = pineforge::detail::IdPairStore<std::uint64_t>;

    // A reused node takes its new row in one assignment.
    static void overwrite(PlacementSnapshot& node, PlacementSnapshot&& row) {
        node = std::move(row);
    }
    static void overwrite(PlacementSnapshot& node, PlacementSnapshot& row) { node = row; }
    static void overwrite(PlacementSnapshot& node, const PlacementSnapshot& row) { node = row; }
    template<class... Args>
    static void overwrite(PlacementSnapshot& node, Args&&... args) {
        node = PlacementSnapshot(std::forward<Args>(args)...);
    }

    static void fold_sequence(Minima& index, const PlacementSnapshot& row) {
        // Keep both original minima, including an explicitly present
        // UINT64_MAX: command_sequence_for uses the same fallback for it.
        // Recurring pairs update their old disk records in place.
        index.preflight_keys([&](const auto& emit) {
            emit(Minima::KeyView{row.source_id, std::nullopt});
            emit(Minima::KeyView{row.source_id, std::string_view(row.from_entry)});
        });
        index.min_assign(row.source_id, row.command_sequence);
        index.min_assign(row.source_id, row.from_entry, row.command_sequence);
    }

    PlacementSnapshot* locate(std::uint64_t incarnation) const noexcept {
        if (!old_only_ && incarnation >= base_) {
            const std::uint64_t offset = incarnation - base_;
            if (offset < window_.size() - head_)
                return window_[head_ + static_cast<std::size_t>(offset)].get();
            return nullptr;
        }
        const auto found = std::lower_bound(old_.begin(), old_.end(), incarnation,
            [this](const auto& entry, std::uint64_t key) { ++lookup_work_; return entry.first < key; });
        return found != old_.end() && found->first == incarnation ? found->second.get()
                                                                  : nullptr;
    }

    // The first row above `after` (0 = the first row), or {0, null}.
    std::pair<std::uint64_t, PlacementSnapshot*> next_after(std::uint64_t after) const noexcept {
        if (after < base_) {
            const auto found = std::upper_bound(old_.begin(), old_.end(), after,
                [](std::uint64_t key, const auto& entry) { return key < entry.first; });
            if (found != old_.end()) { ++visited_slots_; return {found->first, found->second.get()}; }
        }
        std::size_t index = after < base_ ? head_
            : head_ + static_cast<std::size_t>(after - base_) + 1U;
        for (; index < window_.size(); ++index) { ++visited_slots_;
            if (window_[index])
                return {base_ + static_cast<std::uint64_t>(index - head_), window_[index].get()};
        }
        return {0, nullptr};
    }

    void place(std::uint64_t incarnation, std::unique_ptr<PlacementSnapshot> node); void place_old(std::uint64_t, std::unique_ptr<PlacementSnapshot>);
    std::unique_ptr<PlacementSnapshot> take(std::uint64_t incarnation) noexcept;
    void remember_erased(const PlacementSnapshot& row); void prepare_place(std::uint64_t incarnation); void grow_window(std::size_t); bool compact_old() noexcept; void reset_storage_work() noexcept;
    void change_sequences(std::uint64_t, const PlacementSnapshot*, const PlacementSnapshot*);
    // window_[head_ + i] holds incarnation base_ + i, or null; old_ holds the
    // rows below base_, ascending.
    std::vector<std::unique_ptr<PlacementSnapshot>> window_;
    std::size_t head_ = 0;
    std::uint64_t base_ = 1;
    std::size_t window_rows_ = 0;
    std::vector<std::pair<std::uint64_t, std::unique_ptr<PlacementSnapshot>>> old_; bool old_only_ = false;
    std::size_t size_ = 0; std::uint64_t placement_work_ = 0, removal_work_ = 0;
    std::uint64_t high_water_ = 0;
    std::uint64_t erased_rows_ = 0; mutable std::uint64_t visited_slots_ = 0, lookup_work_ = 0;
    std::uint64_t erased_digest_ = kFoldBasis;
    mutable std::shared_ptr<SequenceIndex> sequence_index_; mutable std::uint64_t sequence_queries_ = 0, sequence_rows_ = 0;
    // Physical policy only; the derived backing remains lazy and rebuildable.
    CacheCapacity sequence_cache_capacity_ = CacheCapacity::from_payload(512, 64 * 1024);
    Minima erased_minima_;
    // Up to three distinct source ids of erased non-margin rows: as many as
    // erased_non_margin_id_outside() can ever need.
    std::vector<SourceId> erased_foreign_ids_;
    // Spare nodes and the observer epoch are derived, outside broker state.
    friend class PineExecutionAdapter;
    std::uint64_t pending_observer_version_ = 0;
    std::vector<std::unique_ptr<PlacementSnapshot>> spare_;
};

// Acceptance-ordered opening roster. size()/digest() describe all accepted
// members; members()/iteration expose the retained window [base(), size()).
// The adapter retires a released prefix once no live placement names it.
// Global positions never change. Indexing outside the retained window is
// an engine_invariant, including historical positions below base().
class OriginRoster {
public:
    using const_iterator = std::vector<native_order::RequestHandle>::const_iterator;
    using const_reverse_iterator =
        std::vector<native_order::RequestHandle>::const_reverse_iterator;

    void push_back(const native_order::RequestHandle& handle) {
        auto& positions = positions_[handle.incarnation];
        positions.push_back(size());
        try {
            items_.push_back(handle);
        } catch (...) {
            positions.pop_back();
            throw;
        }
        digest_ = (digest_ ^ handle.incarnation) * 1099511628211ULL;
    }
    const std::vector<native_order::RequestHandle>& members() const noexcept { return items_; }
    // A running digest of the members' incarnations, each
    // folded once, when it was appended (the v4 extension fold's view).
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
    void append_positions_of(const native_order::RequestHandle& handle,
                             std::vector<std::size_t>& out) const;
    // Retire [base(), global); the adapter proves release and reachability.
    void retire_before(std::size_t global);
    // size()/digest() survive retirement; references and iterators may move.
    // empty() describes the logical history, members().empty() the window.

    // Ascending roster positions of the entries carrying `incarnation`, or
    // null when none does. Allocation-free.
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
    std::vector<native_order::RequestHandle> items_;
    std::size_t base_ = 0; // Storage offset; size() already hashes the total.
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> positions_;
    std::uint64_t digest_ = 1469598103934665603ULL;
};

// Ordered member list of one source bracket family. Members are appended per
// accepted leg and only removed when cancelled, so the list retains every
// historical leg while removals target the few live ones near its tail.
//
// The list is still every leg the family placed, in order --
// strategy.exit's bracket cancel asks the kernel to cancel each of them, and a
// leg that no longer works leaves a NotWorking receipt in the command history
// -- but its settled prefix, the members whose placement rows were erased,
// is kept as the members' incarnations, zigzag-varint deltas of one run
// identity, about a byte each, beside a running digest of them. The members
// from the first one whose row the table still holds onward stay as handles:
// only they can be removed (a removal targets a live leg) or read (a
// consumed-leg question reads a leg's row). A member whose row was erased
// answered the consumed-leg question for good; the (leg kind, origin) pair
// it answered for is kept in consumed_ while that origin can still be asked
// about.
//
// An erased member behind one whose row the table still holds
// is parked the same way, in a run between the two handles it sits between
// (Parked: its place, count, digest and varint deltas), so the handles left
// are the members whose rows are retained. An early member a pin keeps (a
// leg of the current position cycle) no longer holds every later member as a
// handle, and the v4 fold, which reads the handles in full and each run as
// its place, count and digest, costs what is retained, not what was placed.
class BracketRoster {
    static constexpr std::uint64_t kDigestBasis = 1469598103934665603ULL;
    static std::uint64_t fold(std::uint64_t digest, std::uint64_t value) noexcept {
        return (digest ^ value) * 1099511628211ULL;
    }
    static void put(std::vector<std::uint8_t>& bytes, std::uint64_t& last,
                    std::uint64_t incarnation) {
        const auto delta = static_cast<std::int64_t>(incarnation) - static_cast<std::int64_t>(last);
        std::uint64_t zigzag = (static_cast<std::uint64_t>(delta) << 1)
            ^ static_cast<std::uint64_t>(delta >> 63);
        do {
            std::uint8_t byte = static_cast<std::uint8_t>(zigzag & 0x7FU);
            zigzag >>= 7;
            if (zigzag) byte |= 0x80U;
            bytes.push_back(byte);
        } while (zigzag);
        last = incarnation;
    }
    static std::uint64_t get(const std::vector<std::uint8_t>& bytes, std::size_t& offset,
                             std::uint64_t previous) noexcept {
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
        return static_cast<std::uint64_t>(static_cast<std::int64_t>(previous) + delta);
    }

    // Erased members between two retained ones: `at` handles of the working
    // tail come before them.
    struct Parked {
        std::size_t at = 0;
        std::size_t count = 0;
        std::uint64_t last = 0;
        std::uint64_t digest = kDigestBasis;
        std::vector<std::uint8_t> bytes;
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
        reference operator*() const { return current_; }
        pointer operator->() const { return &current_; }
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
                && in_run_ == other.in_run_ && run_offset_ == other.run_offset_;
        }
        bool operator!=(const const_iterator& other) const noexcept { return !(*this == other); }

    private:
        friend class BracketRoster;
        const_iterator(const BracketRoster* owner, bool at_end) : owner_(owner) {
            if (at_end) {
                hot_ = owner->hot_.size();
                run_ = owner->parked_.size();
                return;
            }
            load();
        }
        bool in_parked() const noexcept {
            return run_ < owner_->parked_.size() && owner_->parked_[run_].at == hot_;
        }
        void load() {
            if (in_parked()) {
                run_previous_ = get(owner_->parked_[run_].bytes, run_offset_, run_previous_);
                current_ = native_order::RequestHandle{owner_->run_, run_previous_};
            } else if (hot_ < owner_->hot_.size()) {
                current_ = owner_->hot_[hot_];
            }
        }
        void advance() {
            if (in_parked()) {
                if (++in_run_ == owner_->parked_[run_].count) {
                    ++run_;
                    in_run_ = 0;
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
        std::size_t in_run_ = 0;
        std::size_t run_offset_ = 0;
        std::uint64_t run_previous_ = 0;
        native_order::RequestHandle current_{};
    };

    void push_back(const native_order::RequestHandle& handle) {
        auto& count = counts_[handle.incarnation];
        hot_.push_back(handle);
        ++count;
    }
    // Every materialized member after the settled prefix (the bracket
    // cancel's roster). `size()` still includes the settled prefix count.
    std::vector<native_order::RequestHandle> members() const {
        std::vector<native_order::RequestHandle> out;
        out.reserve(size() - settled_count_);
        for (const auto& handle : *this) out.push_back(handle);
        return out;
    }
    // The members whose rows the table still holds, in roster order, from the
    // first one onward (erased members between them are parked separately).
    const std::vector<native_order::RequestHandle>& working_tail() const noexcept { return hot_; }
    // No member, and no fill's fact (record_filled), which alone outlives the
    // members. A member's fact never keeps a family: it goes with the last one.
    bool empty() const noexcept {
        return settled_count_ == 0 && parked_.empty() && hot_.empty()
            && std::none_of(consumed_.begin(), consumed_.end(), fill_fact);
    }
    std::size_t size() const noexcept { return settled_count_ + parked_count_ + hot_.size(); }
    const_iterator begin() const { return const_iterator(this, false); }
    const_iterator end() const { return const_iterator(this, true); }
    // How many members of the working tail carry `incarnation`: every member
    // whose placement row the table still holds. Allocation-free.
    std::size_t count(std::uint64_t incarnation) const noexcept {
        const auto found = counts_.find(incarnation);
        return found == counts_.end() ? 0 : found->second;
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
        std::size_t moved = 0;
        std::size_t absorbed = 0;
        for (;;) {
            for (; absorbed < parked_.size() && parked_[absorbed].at == moved; ++absorbed)
                absorb(parked_[absorbed]);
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
            if (absorbed)
                parked_.erase(parked_.begin(), parked_.begin() + static_cast<std::ptrdiff_t>(absorbed));
            for (auto& run : parked_) run.at -= moved;
            return;
        }
        // Rebuild the tail: the members kept as handles, and the runs between
        // them, a run's old members before the ones it gains, adjacent runs
        // merged.
        std::vector<Parked> runs;
        std::size_t next_run = absorbed;
        std::size_t out = 0;
        const auto place_runs_before = [&](std::size_t in) {
            for (; next_run < parked_.size() && parked_[next_run].at == in; ++next_run) {
                Parked& run = parked_[next_run];
                if (!runs.empty() && runs.back().at == out) {
                    join(runs.back(), run);
                } else {
                    run.at = out;
                    runs.push_back(std::move(run));
                }
            }
        };
        for (std::size_t in = moved; in < hot_.size(); ++in) {
            place_runs_before(in);
            const native_order::RequestHandle handle = hot_[in];
            if (in > moved && erased(handle.incarnation) && claims(handle)) {
                if (runs.empty() || runs.back().at != out) {
                    runs.emplace_back();
                    runs.back().at = out;
                }
                park(runs.back(), handle.incarnation);
                uncount(handle.incarnation);
                continue;
            }
            hot_[out++] = handle;
        }
        place_runs_before(hot_.size());
        hot_.resize(out);
        parked_ = std::move(runs);
    }
    // A consumed-leg fact is one of two things, told apart by kFillFact in its
    // kind byte. A member's fact (record_consumed) is the answer an erased
    // member row gave for its leg kind and origin: it belongs to the
    // membership, so a bracket cancellation or the family's end takes it. A
    // fill's fact (record_filled) says a real partial fill spent the
    // opening's bracket: it outlives the members while the opening can still
    // be asked about. Both answer consumed(); each is kept once.
    static constexpr std::uint8_t kFillFact = 0x80U;
    static bool fill_fact(const std::pair<std::uint8_t, std::uint64_t>& fact) noexcept {
        return (fact.first & kFillFact) != 0;
    }
    void record_consumed(std::uint8_t leg_kind, std::uint64_t origin) {
        const auto fact = std::make_pair(leg_kind, origin);
        if (std::find(consumed_.begin(), consumed_.end(), fact) == consumed_.end())
            consumed_.push_back(fact);
    }
    void record_filled(std::uint8_t leg_kind, std::uint64_t origin) {
        record_consumed(static_cast<std::uint8_t>(leg_kind | kFillFact), origin);
    }
    bool consumed(std::uint8_t leg_kind, std::uint64_t origin) const noexcept {
        return std::any_of(consumed_.begin(), consumed_.end(), [&](const auto& fact) {
            return fact.second == origin
                && static_cast<std::uint8_t>(fact.first & ~kFillFact) == leg_kind;
        });
    }
    // Whether a fill's fact names `origin`: the exit has filled on that
    // opening, through a leg bound to it or through the cover that stands for
    // one (PineExecutionAdapter::on_applied).
    bool filled_on(std::uint64_t origin) const noexcept {
        return std::any_of(consumed_.begin(), consumed_.end(), [&](const auto& fact) {
            return fill_fact(fact) && fact.second == origin;
        });
    }
    // Drops every fill's fact, at the end of its opening's lifetime; whether
    // there was one.
    bool drop_fill_facts() noexcept {
        const auto kept = std::remove_if(consumed_.begin(), consumed_.end(), fill_fact);
        const bool dropped = kept != consumed_.end();
        consumed_.erase(kept, consumed_.end());
        return dropped;
    }
    // Drops one member's fact and keeps a fill's: the script cancelled the
    // working leg whose earlier re-issues left it
    // (PineExecutionAdapter::retire_cancelled_exits).
    void drop_member_fact(std::uint8_t leg_kind, std::uint64_t origin) noexcept {
        consumed_.erase(std::remove(consumed_.begin(), consumed_.end(),
                                    std::make_pair(leg_kind, origin)), consumed_.end());
    }
    // Drops the facts whose origin can no longer be asked about.
    template<class Keep>
    void prune_consumed(Keep&& keep) {
        consumed_.erase(std::remove_if(consumed_.begin(), consumed_.end(),
            [&](const auto& fact) { return !keep(fact.second); }), consumed_.end());
    }
    const std::vector<std::pair<std::uint8_t, std::uint64_t>>& consumed_facts() const noexcept {
        return consumed_;
    }
    // A bracket cancellation removes membership and its historical outcomes,
    // the members' facts among them: a leg that was only re-issued or
    // cancelled, never filled, leaves nothing that stops the exit being
    // placed again. An opening whose leg really filled keeps its fill facts.
    void cancel_members() noexcept {
        hot_.clear();
        parked_.clear();
        counts_.clear();
        run_ = {};
        settled_last_ = 0;
        settled_count_ = 0;
        settled_digest_ = kDigestBasis;
        parked_count_ = 0;
        consumed_.erase(std::remove_if(consumed_.begin(), consumed_.end(),
            [](const auto& fact) { return !fill_fact(fact); }), consumed_.end());
    }
    // The settled prefix as the v4 extension fold reads it: its count, and
    // its running digest -- with every parked run's place, count and digest
    // folded after it while any is parked.
    std::size_t settled_count() const noexcept { return settled_count_; }
    // The run identity is enough to reproduce a settled member's non-working
    // cancel outcome after its incarnation bytes have been dropped.
    native_order::RunIdentity run_identity() const noexcept { return run_; }
    std::uint64_t settled_digest() const noexcept {
        std::uint64_t digest = settled_digest_;
        for (const auto& run : parked_) {
            digest = fold(digest, run.at);
            digest = fold(digest, run.count);
            digest = fold(digest, run.digest);
        }
        return digest;
    }
    // A wholly settled family has no mutable member or consumed-origin fact.
    // Keep precisely the prefix needed by a later append or bracket cancel;
    // it need not join the per-bar family walks.
    struct Settled {
        native_order::RunIdentity run{};
        std::uint64_t last = 0;
        std::size_t count = 0;
        std::uint64_t digest = kDigestBasis;
    };
    bool wholly_settled() const noexcept {
        return hot_.empty() && parked_.empty() && consumed_.empty();
    }
    Settled settled_record() const noexcept {
        return {run_, settled_last_, settled_count_, settled_digest_};
    }
    explicit BracketRoster(const Settled& value)
        : run_(value.run), settled_last_(value.last),
          settled_count_(value.count), settled_digest_(value.digest) {}
    BracketRoster() = default;

    // Erases every member equal to one of `doomed`, keeping the order of the
    // rest: the same result as erase(remove_if(find in doomed)). A doomed
    // member is a live leg, so it is in the working tail.
    void remove_all(const std::vector<native_order::RequestHandle>& doomed) {
        std::vector<std::uint64_t> incarnations;
        std::size_t sharing = 0;
        for (const auto& handle : doomed) {
            if (std::find(incarnations.begin(), incarnations.end(), handle.incarnation)
                != incarnations.end()) continue;
            incarnations.push_back(handle.incarnation);
            const auto found = counts_.find(handle.incarnation);
            if (found != counts_.end()) sharing += found->second;
        }
        if (sharing == 0) return;
        // Lowest position holding a member that shares a doomed incarnation.
        std::size_t first = hot_.size();
        while (sharing > 0 && first > 0) {
            --first;
            if (std::find(incarnations.begin(), incarnations.end(), hot_[first].incarnation)
                != incarnations.end()) --sharing;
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
        std::size_t run = 0;
        while (run < parked_.size() && parked_[run].at <= first) ++run;
        std::size_t out = first;
        for (std::size_t in = first; in < hot_.size(); ++in) {
            for (; run < parked_.size() && parked_[run].at == in; ++run) parked_[run].at = out;
            if (contains(hot_[in])) {
                const auto found = counts_.find(hot_[in].incarnation);
                if (--found->second == 0) counts_.erase(found);
                continue;
            }
            if (out != in) hot_[out] = hot_[in];
            ++out;
        }
        for (; run < parked_.size(); ++run) parked_[run].at = out;
        hot_.resize(out);
        for (std::size_t index = 1; index < parked_.size();) {
            if (parked_[index].at == parked_[index - 1].at) {
                join(parked_[index - 1], parked_[index]);
                parked_.erase(parked_.begin() + static_cast<std::ptrdiff_t>(index));
            } else {
                ++index;
            }
        }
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
        if (found != counts_.end() && --found->second == 0) counts_.erase(found);
    }
    void park(Parked& run, std::uint64_t incarnation) {
        put(run.bytes, run.last, incarnation);
        ++run.count;
        run.digest = fold(run.digest, incarnation);
        ++parked_count_;
    }
    // Appends `from`'s members to `into`, in order.
    void join(Parked& into, const Parked& from) {
        std::size_t offset = 0;
        std::uint64_t previous = 0;
        for (std::size_t index = 0; index < from.count; ++index) {
            previous = get(from.bytes, offset, previous);
            put(into.bytes, into.last, previous);
            into.digest = fold(into.digest, previous);
        }
        into.count += from.count;
    }
    // Moves a parked run's members to the end of the settled prefix.
    void absorb(const Parked& run) {
        std::size_t offset = 0;
        std::uint64_t previous = 0;
        for (std::size_t index = 0; index < run.count; ++index) {
            previous = get(run.bytes, offset, previous);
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
    std::vector<native_order::RequestHandle> hot_;
    std::vector<Parked> parked_;
    std::size_t parked_count_ = 0;
    // Derived member multiplicity per incarnation over the working tail's
    // handles (never next-decision state).
    std::unordered_map<std::uint64_t, std::size_t> counts_;
    // (leg kind, opening incarnation), retained while the origin is askable;
    // kFillFact in the kind marks a fill's fact, which also outlives members.
    std::vector<std::pair<std::uint8_t, std::uint64_t>> consumed_;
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
    std::int64_t cons_loss_leg_key = std::numeric_limits<std::int64_t>::min();  // the session-leg key the consecutive-loss count settles on, set only where the run says the session's ranges are separate sessions (#1382)
    int consecutive_loss_days = 0;
    std::int64_t intraday_loss_day = std::numeric_limits<std::int64_t>::min();
    double intraday_start_equity = std::numeric_limits<double>::quiet_NaN();
    // The script bar whose open captured intraday_start_equity: fills at that
    // open point precede the day.
    std::int64_t intraday_start_script_bar = std::numeric_limits<std::int64_t>::min();
    double intraday_realized = 0.0;  // closed trades of the consecutive-loss count's leg: the trading day, or one session leg (#1382)
    std::uint64_t observed_applied_ordinal = 0;
};

struct PineRiskState {
    int direction = 0; // 0 both, >0 long, <0 short
    int max_cons_loss_days = 0;
    double max_drawdown = 0.0;
    bool max_drawdown_percent = false;
    double max_intraday_loss = 0.0;
    bool max_intraday_loss_percent = false;
    double max_position_size = 0.0;
    bool cons_loss_legs = false;  // max_cons_loss_days counts each comma range of the session as its own day (#1382)
    bool halted = false;
    // Runtime facts belong to the source policy, not to the generic
    // settlement kernel.  They are updated from public native projections at
    // the same broker coordinates at which the retired source route updated
    // its latches.
    double observed_peak_equity = std::numeric_limits<double>::quiet_NaN();
    double observed_max_drawdown = 0.0;
    double fill_peak_equity = std::numeric_limits<double>::quiet_NaN();
    std::int64_t intraday_block_day = std::numeric_limits<std::int64_t>::min();
    bool intraday_cancel_pending = false;
    bool intraday_reentry_pending = false;
};

// The source-risk CONFIGURATION alone, for the selected-window replay bracket
// (PineExecutionAdapter::capture_replay_risk_config and
// restore_replay_risk_config). It holds no runtime fact of PineRiskState
// (halted, observed peak or drawdown, intraday block, cancel latch) and none
// of the cap's consumed state. The percent flags are kept exactly because the
// setters make them sticky.
struct PineReplayRiskConfig {
    int direction = 0; // 0 both, >0 long, <0 short
    int max_cons_loss_days = 0;
    double max_drawdown = 0.0;
    bool max_drawdown_percent = false;
    double max_intraday_loss = 0.0;
    bool max_intraday_loss_percent = false;
    double max_position_size = 0.0;
    compat::pine::CapAttachment cap_attachment = compat::pine::CapAttachment::None;
    compat::pine::CapConfiguration cap_configuration{};
    std::uint8_t cap_declared = 0;
};

class PineExecutionAdapter;

} // namespace pineforge::source

namespace pineforge::detail {
void bind_tree_scratch_tables(source::PineExecutionAdapter&,
                              const std::shared_ptr<ScratchSlab>&);
void bind_id_pair_scratch_tables(source::PineExecutionAdapter&,
                                 const std::shared_ptr<ScratchSlab>&);
} // namespace pineforge::detail

namespace pineforge::source {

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
    int short_seed_collision_role(int index) const noexcept;
    int last_bar_dual_entry_path() const noexcept;
    double trail_best_price() const noexcept;
private:
    friend class PineExecutionAdapter;
    double position_before_order(const PlacementSnapshot&, const native_order::RequestHandle&, double held) const;
    const PineExecutionAdapter* owner_ = nullptr;
};

class PineExecutionAdapter {
public:
    struct FixturePendingSnapshot {
        std::uint64_t incarnation = 0;
        PlacementSnapshot snapshot{};
        bool staged = false;
    };
    struct FixtureCloseCallsite {
        std::uint64_t token = 0;
        bool active = false;
        double target = 0.0;
        int calls = 0;
        SourceId id{};
        std::string comment{};
        std::uint64_t queue_sequence = 0;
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
    // Pine source state counts chart/source bars. The kernel coordinate is
    // script-bar space, so projection rows use this explicit source index and
    // never rewrite a kernel lot or trade row.
    int projection_bar_index(const NativeDecisionContext&) const noexcept;
    int projection_bar_index(const NativeCoordinate&) const noexcept;
    void reset_for_run();
    void set_cache_policy_for_run(const CacheDefaults& policy);
    void set_configuration(const PineStrategyConfig& config) noexcept;
    void set_staged_configuration(const StagedConfiguration& staged);
    void set_begin_mode(bool is_stream, bool bar_magnifier = false) noexcept;
    void set_id_tables_directory(const std::string& directory); // Source-id tables, after reset.
    void set_auxiliary_tables_directory(const std::string& directory); // Same binding.
    void fixture_use_memory_auxiliary_tables();
    void fixture_cohort_implicit_spill_interval(std::size_t calls) noexcept {
        cohorts_by_id_.fixture_implicit_spill_interval(calls);
    }
    // Test seam: forwards the spill predicate from the adapter to its cohort table.
    void fixture_spill_predicate(bool (*predicate)(const std::string&)) noexcept {
        cohorts_by_id_.fixture_spill_predicate(predicate);
    }
    void fixture_verify_source_entry_slots(bool enabled) noexcept {
        fixture_verify_source_entry_slots_ = enabled;
    }
    void fixture_bracket_remove_precheck(bool enabled) noexcept {
        fixture_bracket_remove_precheck_ = enabled;
    }
    std::uint64_t fixture_auxiliary_disk_bytes() const noexcept;
    std::uint64_t fixture_erased_digest() const noexcept { return placement_.erased_digest(); }
    std::uint64_t fixture_erased_rows() const noexcept { return placement_.erased_rows(); }
    const ::pineforge::detail::IdPairStore<std::int64_t, true>&
    fixture_consumed_partial_exit_cycles() const noexcept { return consumed_partial_exit_cycles_; }

    // Diagnostic work counters, excluded from broker continuation state.
    struct PendingScanCounter {
        std::uint64_t calls = 0;
        std::uint64_t live_handle_iterations = 0, placement_find_calls = 0;
        std::uint64_t open_lot_iterations = 0;
        std::uint64_t max_live_handles = 0, max_placement = 0;
        std::uint64_t max_pending_bracket_legs = 0;
        std::uint64_t max_resident_cohorts = 0, max_logical_cohorts = 0;
    };
    struct PendingScanWork {
        PendingScanCounter priced_entry, entry, standing_exit, open_lot;
    };
    const PendingScanWork& pending_scan_work() const noexcept { return pending_scan_work_; }
    const auto& cohort_table_work() const noexcept { return cohorts_by_id_.work_counters(); }
    struct CohortHeapEstimate {
        std::size_t resident_rows = 0, total_bytes = 0, bytes_per_row = 0;
        std::size_t row_bytes = 0, key_bytes = 0, origin_bytes = 0;
        std::size_t opened_bytes = 0, live_unit_bytes = 0, directory_bytes = 0;
    };
    // Snapshot only: O(resident rows + retained origins), no allocation/I/O.
    // Capacities include inline string storage; node/control sizes are
    // estimates. bytes_per_row counts PHYSICAL rows (deferred empty rows
    // inflate it). Physical resident rows <= 2x the rows kept at the last
    // spill pass + 64 (+ pinned). This is not a bound on pending-order memory.
    CohortHeapEstimate cohort_heap_estimate() const noexcept;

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
    PositionTailWork position_tail_work() const noexcept;

    // `instrument_feeds`, when given, is moved into the spec's instrument
    // feeds (and back into it if the projection throws).
    NativeRunSpec project(const PineStrategyConfig&, const StagedConfiguration&,
                          const NativeBeginArgs&,
                          NativePathOrder path_order = NativePathOrder::Auto,
                          std::vector<NativeInstrumentFeed>* instrument_feeds = nullptr) const;

    void entry(const SourceId& id, bool is_long,
               double limit_price = std::numeric_limits<double>::quiet_NaN(),
               double stop_price = std::numeric_limits<double>::quiet_NaN(),
               double qty = std::numeric_limits<double>::quiet_NaN(),
               const std::string& comment = {}, const std::string& oca_name = {},
               int oca_type = 0, int qty_type = -1);
    void close(const SourceId& id, const std::string& comment = {},
               double qty = std::numeric_limits<double>::quiet_NaN(),
               double qty_percent = std::numeric_limits<double>::quiet_NaN(),
               bool immediately = false, std::uint64_t callsite_token = 0);
    void close_all();
    void exit(const SourceId& exit_id, const SourceId& from_entry,
              double limit_price, double stop_price,
              double trail_points = std::numeric_limits<double>::quiet_NaN(),
              double trail_offset = std::numeric_limits<double>::quiet_NaN(),
              double trail_price = std::numeric_limits<double>::quiet_NaN(),
              double qty_percent = 100.0, const std::string& comment = {},
              double qty = std::numeric_limits<double>::quiet_NaN(),
              const std::string& oca_name = {},
              double profit_ticks = std::numeric_limits<double>::quiet_NaN(),
              double loss_ticks = std::numeric_limits<double>::quiet_NaN());
    void exit_with_leg_comments(
        const SourceId& exit_id, const SourceId& from_entry, double limit_price, double stop_price,
        double trail_points = std::numeric_limits<double>::quiet_NaN(),
        double trail_offset = std::numeric_limits<double>::quiet_NaN(),
        double trail_price = std::numeric_limits<double>::quiet_NaN(),
        double qty_percent = 100.0, const std::string& comment = {},
        double qty = std::numeric_limits<double>::quiet_NaN(), const std::string& oca_name = {},
        double profit_ticks = std::numeric_limits<double>::quiet_NaN(),
        double loss_ticks = std::numeric_limits<double>::quiet_NaN(),
        const std::optional<std::string>& comment_profit = std::nullopt,
        const std::optional<std::string>& comment_loss = std::nullopt,
        const std::optional<std::string>& comment_trailing = std::nullopt);
    void exit_cancel_bracket(const SourceId& exit_id, const SourceId& from_entry,
                             const std::string& comment = {});
    void cancel(const SourceId& id);
    void cancel_all();
    void order(const SourceId& id, bool is_long, double qty,
               double limit_price = std::numeric_limits<double>::quiet_NaN(),
               double stop_price = std::numeric_limits<double>::quiet_NaN(),
               const std::string& oca_name = {}, int oca_type = 0, const std::string& comment = {});

    native_order::ExecutionTerms resolve_terms(const NativeExecutionTermsFacts&) const;
    // anchor_relative_exits runs at the end of a source
    // evaluation: every queued relative strategy.exit whose parent entry is a
    // live kernel request is submitted as that parent's anchored bracket
    // child. resolve_anchored_level is the kernel's once-per-arm level hook:
    // the kernel computes fill + ticks on the tick ladder, and TradingView's
    // spelling of that ladder point and its trigger projection (the half-tick
    // threshold exit() also applies) are restated there.
    void anchor_relative_exits();
    std::optional<double> resolve_anchored_level(const NativeAnchoredLevelView&) const;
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
    // Sizing classification, answered for the command a default-sized MARKET
    // entry on this side would write at the CURRENT execution point: true when
    // the core's native_order::Sized names the whole conversion, so the units
    // that settle are the core's and only the source lot floor and the source
    // admission gates run on top.  Pure in the run's declaration, the staged
    // instrument and that point; nothing is remembered.
    bool core_sizes_default_opening(bool is_long) const;
    // Read-only source scratch ticket, called after exit admission and before
    // financial commit. Host held-units publication must follow validation.
    void preflight_id_pair_precommit(const NativePrecommitView&) const;
    NativePrecommitVerdict validate_precommit(const NativePrecommitView&) const;
    // The three policy answers the kernel's margin model asks of its
    // host. `margin_check_allowed` is TradingView's scheduling -- the kernel
    // offers its own check points and the adapter admits only the ones
    // TradingView would also check at; `resolve_margin_requirement` is
    // TradingView's money (its fee-adjusted equity basis and its
    // ten-significant-digit requirement); `resolve_margin_call_units` is its
    // sizing (the lot-floored 4x restore and the whole-drop band).
    // TradingView's margin money at one mark: the requirement (on its
    // ten-significant-digit ladder where a lot is worth under one unit of
    // account) against its fee-adjusted live equity. One implementation, read
    // by the adapter's own checkpoints and by the kernel's requirement hook.
    struct SourceMarginMoney {
        bool valid = false;
        double mark = 0.0;
        double held = 0.0;
        double unit_margin = 0.0;
        double exact_required = 0.0;
        double required = 0.0;
        double equity = 0.0;
        // One unit's margin per unit of price (point value x FX x margin
        // fraction), and whether the book is short.
        double scale = 0.0;
        bool short_book = false;
        bool long_tick_book = false;
    };
    SourceMarginMoney source_margin_money(double mark_price,
                                          std::int64_t sub_bar_open_ms) const;
    // `print`, when finite, is the price the call executes at: its one-unit
    // band and the short gate are priced there instead of at the mark moved
    // by the exit side's slippage.
    double source_margin_units(const SourceMarginMoney&, bool opening_checkpoint, bool gated = true,
                               double print = std::numeric_limits<double>::quiet_NaN()) const;
    double lagged_margin_follow_up_units(const std::vector<NativeOpenLot>& lots,
                                         const SourceMarginMoney& money, double called,
                                         double fill, std::int64_t sub_bar_open_ms) const;
    double source_margin_fill_price(double fire, bool close_is_buy) const;

    bool source_margin_rounded_tie_veto() const;
    bool margin_check_allowed(const NativeMarginCheckPoint&) const;
    bool intrabar_sample_checked(const NativeMarginCheckPoint&) const;
    std::optional<NativeMarginDecision> resolve_margin_requirement(
        const NativeMarginRequirementView&) const;
    std::optional<double> resolve_margin_call_units(const NativeMarginCallView&) const;
    void on_bar_open(const Bar&, const NativeDecisionContext&);
    void on_tick(const Bar&, const NativeTickContext&);
    // Called from the generic calculation callback before the source script
    // runs, at the executable decision point on_bar_close then sees.
    void on_bar_close_before_script(const Bar&, const NativeDecisionContext&);
    // Called from the generic calculation callback after the source script
    // has returned while the current decision point remains executable.
    void on_bar_close(const Bar&, const NativeDecisionContext&);
    void on_applied(const native_order::ExecutionAppliedEvent&, const NativeDecisionContext&);
    void source_batch_end();

    // Fixture/public projection of the chart-timezone day decomposition used
    // by the risk and intraday-cap ledgers.  It carries no generic-kernel
    // policy and lets native-route tests avoid reaching into retired host
    // internals.
    std::int64_t chart_day_key(std::int64_t timestamp_ms) const;

    int short_seed_collision_role_v1(native_order::RequestHandle) const noexcept;
    const PendingIntentView& pending_intent_view() const noexcept { return pending_view_; }
    // Read-only fixture facade for command-boundary rows that have not yet
    // become live native requests.  It never participates in matching.
    std::vector<FixturePendingSnapshot> fixture_pending_snapshots() const;
#ifdef PINEFORGE_VALUE_INVALID_FIXTURES
    // Ownership boundary control: bypass source admission for a stored limit.
    // Inline, no new state; absent from ordinary builds.
    void fixture_value_invalid_drawdown_limit(double value, bool percent) noexcept {
        risk_.max_drawdown = value;
        risk_.max_drawdown_percent = percent;
    }
#endif
    // Fixture-only read of the source cohort's currently live quantity. It
    // projects the adapter's truthful opening facts; it does not recreate the
    // deleted executable id ledger.
    double source_unclosed_qty_for(const SourceId& id) const noexcept {
        return cohort_exposure_for(id);
    }
    int source_entry_slot_count() const noexcept;
    double fixture_close_logical_units(const SourceId&) const noexcept;
    std::size_t fixture_close_logical_count() const noexcept {
        return close_logical_units_.size();
    }
    double fixture_close_pending_debt() const noexcept {
        return close_batch_pending_debt_;
    }
    double fixture_close_admitted_total() const noexcept {
        return close_batch_admitted_total_;
    }
    std::vector<FixtureCloseCallsite> fixture_close_callsites() const;

    void set_risk_direction(int direction) noexcept;
    void set_risk_max_cons_loss_days(int value) noexcept;
    // Whether the comma-separated ranges of the session are separate sessions, so that
    // max_cons_loss_days counts each as its own day (syminfo "session_legs", #1382).
    void set_risk_cons_loss_legs(bool legs) noexcept { risk_.cons_loss_legs = legs; }
    bool risk_cons_loss_legs() const noexcept { return risk_.cons_loss_legs; }
    void set_risk_max_drawdown(double value, bool percent) noexcept;
    void set_risk_max_intraday_loss(double value, bool percent) noexcept;
    void set_risk_max_position_size(double value) noexcept;
    // Exact capture/restore of the source-risk configuration (replay seam).
    // Restore writes the seven risk fields directly, because the setters above
    // keep percent flags sticky, and restores the cap's three configuration
    // fields through IntradayCap::restore_replay_configuration. No risk runtime
    // fact and no cap accounting is read or written.
    PineReplayRiskConfig capture_replay_risk_config() const noexcept;
    void restore_replay_risk_config(const PineReplayRiskConfig&) noexcept;
    bool allows_risk_direction(bool is_long) const noexcept {
        return risk_.direction == 0 || (is_long ? risk_.direction > 0 : risk_.direction < 0);
    }
    bool max_drawdown_is_percent() const noexcept { return risk_.max_drawdown_percent; }
    bool max_intraday_loss_is_percent() const noexcept {
        return risk_.max_intraday_loss_percent;
    }
    bool take_intraday_loss_relabel(std::uint64_t ordinal) noexcept;
    void set_margin_call_enabled(bool enabled) noexcept;
    // Moved out of PyramidEntry: the physical
    // lots opened by request incarnation `incarnation` came from a
    // same-direction MARKET pyramid add — not the base open, not a priced
    // entry.  When a from_entry priced bracket exit fills on such an add's OWN
    // entry bar, and after it in TV's open-tick fill sequence, the exit covers
    // (scratches) the add dur-0.  The reader also gates on
    // `entry_bar_index == bar`, so prior-bar slices are never covered.  This
    // is TradingView provenance, so it is adapter state keyed by the lot's
    // entry incarnation rather than a field on the generic lot.
    void mark_market_pyramid_add(std::uint64_t incarnation);
    bool market_pyramid_add(std::uint64_t incarnation) const noexcept {
        return market_pyramid_adds_.count(incarnation) != 0;
    }
    void enable_intraday_cap() noexcept;
    void attach_execution_adapter() noexcept;
    bool calc_on_order_fills() const noexcept { return config_.calc_on_order_fills; }
    bool process_orders_on_close() const noexcept { return config_.process_orders_on_close; }
    // Read-only fixture observations. They expose callback coordinates
    // already owned by the adapter; no test path can mutate the native book.
    bool fixture_coof_recalc_active() const noexcept { return coof_recalc_active_; }
    bool fixture_coof_cursor_is_bar_close() const noexcept {
        return coof_recalc_active_ && coof_context_.coordinate.path_phase == NativePathPhase::Close;
    }
    PineCancellationReceipt* fixture_mutable_cancellation(int index) noexcept;
    void fixture_remove_entry_without_named_cancel(const SourceId&);
    void begin_source_evaluation() noexcept {
        named_entry_cancel_tokens_.clear();
        pending_same_bar_close_qty_ = 0.0;
        source_batch_mutated_ = false;
    }
    const std::vector<HistoryTickCoverage>& history_tick_coverage() const noexcept {
        return history_coverage_;
    }
    bool fixture_named_entry_cancel_active(const SourceId& id) const noexcept {
        return named_entry_cancel_tokens_.find(id) != named_entry_cancel_tokens_.end();
    }
    std::vector<native_order::RequestHandle> take_first_open_newborns();
    // Pull terminal generic receipts before a source callback observes the
    // next command boundary.  This retires group-cancelled bracket siblings
    // and pending origins rejected by native admission.
    void observe_terminal_receipts();
    // Called by the fixture scheduler after one source script evaluation so
    // re-priced carried bracket legs retain their original roster order before
    // newly pending-entry legs are appended.
    void flush_pending_bracket_legs(
        native_order::RequestHandle just_applied = {},
        bool post_calculation = true,
        bool pre_script_drain = false);
    // Ordinary POOC same-direction adds are held until the source evaluation
    // closes, so a later close_all in that same evaluation settles first and
    // the add opens the next source position at the same close point.
    void flush_pending_entries();
    void flush_pending_closes();
    void release_delayed_orders(
        bool explicit_brackets_only = false,
        double current_open = std::numeric_limits<double>::quiet_NaN());
    void begin_coof_recalc(const native_order::ExecutionAppliedEvent&,
                           const NativeDecisionContext&, bool first_open,
                           std::uint64_t source_fill_sequence);
    void end_coof_recalc() noexcept;
    bool suppress_grouped_stop_recalc(
        const native_order::ExecutionAppliedEvent&,
        const NativeDecisionContext&) const;
    // The fill ends a chain of four fills of one historical bar that holds a
    // strategy.exit fill: no recalculation after it (#1393).
    bool exit_cascade_full(
        const native_order::ExecutionAppliedEvent&,
        const NativeDecisionContext&) const;
    // The event fills a strategy.close / close_all sent with immediately =
    // true, executed by the bar's own calculation.
    bool immediate_calculation_close(
        const native_order::ExecutionAppliedEvent&,
        const NativeDecisionContext&) const noexcept;
    struct ExitGroupWork;
    std::uint64_t command_sequence_for_exit(const SourceId& exit_id,
                                            const SourceId& from_entry = {}) const;
    bool is_open_phase_exit(std::size_t trade_index) const;
    std::uint8_t exit_phase_value(std::size_t trade_index) const;
    std::pair<std::size_t, std::uint64_t> exit_phase_prefix() const noexcept {
        return {exit_phase_final_, exit_phase_digest_};
    }
    std::size_t resident_exit_phases() const noexcept {
        return std::min(trade_exit_phase_.size(), trade_exit_phase_.resident_capacity());
    }
    // Reorders trade_exit_phase_[start..) to follow a same-bar exit-group sort:
    // slot start + i takes the phase of the trade previously at indices[i].
    void permute_exit_phases(std::size_t start, const std::vector<std::size_t>& indices);
    void permute_exit_phase_rows(std::size_t start, std::size_t count,
                                const std::function<std::size_t(std::size_t)>& source_at); ExitGroupWork exit_group_work() const noexcept;
    // The place of each of `ids` among the children one global strategy.exit
    // fill closes, in TradingView's entry-id table (exit_rank_keys_); nullopt
    // where the pinned table does not reach (PineStrategyHost::
    // order_global_exit_children).
    std::optional<std::vector<std::uint32_t>> global_exit_child_ranks(
        const std::vector<SourceId>& ids) const;
    // Whether a live leg of any exit other than `exit_id` (a strategy.exit
    // that names no entry, of which `filled` is the leg that filled) would
    // trigger at `price` too, closing a position of the given side.
    bool other_exit_reaches(double price, bool closing_long, const SourceId& exit_id,
                            const native_order::RequestHandle& filled) const;
    void hash_state(BrokerStateHashSink&) const;
    // The v4 folds of one dropped-close receipt and one exit phase, onto a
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
    static bool history_tick_falls_back(const PineStrategyConfig&, const StagedConfiguration&,
                                        const NativeBeginArgs&, const PineStrategyHost*) noexcept;
    friend void ::pineforge::detail::bind_id_pair_scratch_tables(
        PineExecutionAdapter&, const std::shared_ptr<::pineforge::detail::ScratchSlab>&);
    friend void ::pineforge::detail::bind_tree_scratch_tables(
        PineExecutionAdapter&, const std::shared_ptr<::pineforge::detail::ScratchSlab>&);
    void release_run_results() noexcept;
    bool partial_exit_sibling_live(const PlacementSnapshot&,
                                  native_order::RequestHandle) const;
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
    void begin_position_tail_summary();
    friend detail::ExitScratchContext& detail::exit_scratch(const PineExecutionAdapter&);
    struct CohortFacts {
        native_order::CohortHandle handle{};
        OriginRoster origins;
        std::vector<native_order::RequestHandle> opened;
        struct Record {
            std::uint64_t handle; std::int64_t cycle;
            std::uint64_t origin_count, origin_digest, erased_sides;
        };
        // Live source exposure by opening provenance.  This is source-layer
        // bookkeeping only: the generic core still resolves cohort authority
        // at every candidate.  It lets a command snapshot an existing id's
        // percentage basis before later requests in the same script pass
        // reduce that cohort.
        std::unordered_map<std::uint64_t, double> live_units_by_origin;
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
    using CohortTable = ::pineforge::detail::DiskResidentIdTable<CohortFacts>;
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

    // A sell-side stop that is already marketable at the open, while
    // a buy-side open-marketable stop of the same flat pair is still live,
    // is held out of kernel matching (legacy opposing-stop pass-0 deferral)
    // and admitted after the bar path so later-path same-direction legs can
    // pyramid first. forced_execution_price keeps the open fill.
    struct DeferredOpenMarketableSell {
        PlacementSnapshot snapshot;
        native_order::OrderIntent intent;
        SourceId replacement_key;
        double fill_price = std::numeric_limits<double>::quiet_NaN();
        double path_position = 0.0;
        bool open_marketable = false;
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
        bool follows_pooc_flatten = false;
    };

    struct PendingSameBarCommand {
        native_order::Request request;
        PlacementSnapshot snapshot;
        SourceId replacement_key;
        bool opening = false;
        // A same-id MARKET reissue booked as a transaction of its own units
        // and the held opposite units it left out, which the
        // short-seed book puts back.
        bool staged_reversal = false;
        double staged_reversal_held_units = 0.0;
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
        bool has_ranked_share(const SourceId& entry) const;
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
        void set_text(const std::string& name, const std::string& note) {
            text.assign(name).append(note);
            group_bytes = name.size();
        }
    };

    struct PendingCoofRequest {
        native_order::Request request;
        PlacementSnapshot snapshot;
        SourceId replacement_key;
        bool opening = false;
        std::uint64_t family_key = 0;
        bool next_open = false;
    };

    struct PendingMarginRevival {
        PlacementSnapshot snapshot;
        std::int32_t decline_bar = -1;
    };

    struct NamedEntryCancelToken {
        std::uint64_t entry_incarnation = 0;
        std::uint64_t surviving_exit_incarnation = 0;
    };

    // One strategy.close call site on one bar: TradingView keeps one order
    // per site. Its quantity and comment are the last effective call's, the
    // id its fill books against the first effective call's.
    struct CloseCallsiteState {
        bool active = false;
        std::uint64_t token = 0;
        int calls = 0;
        SourceId first_id{};
        SourceId id{};
        std::string comment{};
        double target = 0.0;
        std::uint64_t queue_sequence = 0;
        // Per-site POOC close-batch retired-exit scratch (#1010, #1131): tracks
        // exit legs retired by this site's close so only a subsequent
        // strategy.cancel() naming one of those exits enables the deferred-flip
        // carry. Stored in the map node value so adapter/host layouts stay
        // unchanged and lifetime matches the close batch.
        std::array<std::uint64_t, 8> retired_exit_incarnations{};
        std::uint8_t retired_exit_count = 0;
        bool old_exit_cancelled = false;
    };

    // One opening fill's share of the close ledger: the units entered under
    // `id` that no close has booked yet. Records keep fill order; adjacent
    // records of one id merge.
    struct CloseLedgerRecord {
        SourceId id{};
        double units = 0.0;
    };

    NativeStrategyHost& require_host() const;
    bool modeled_input() const;
    void require_cohort_ticket(const SourceId* prospective = nullptr) const;
    native_order::CohortHandle cohort_for(const SourceId& id);
    native_order::CohortHandle find_cohort_handle(const SourceId&) const;
    void remember_cohort_handle(const SourceId&, native_order::CohortHandle) const;
    std::optional<native_order::RequestHandle> submit_or_replace(
        native_order::Request request, PlacementSnapshot snapshot, bool opening,
        const SourceId& replacement_key = {});
    void remember(const native_order::RequestHandle&, PlacementSnapshot&&);
    void retire(native_order::RequestHandle) noexcept;
    // Erases the placement rows no reader can reach again
    // (pine_adapter.cpp explains the rule); run at every bar open.
    void erase_retired_rows(const NativeDecisionContext&);
    // Takes out of the kernel's cohort rosters every origin
    // that can no longer be bound, before retiring the adapter's prefix.
    void retire_origin_prefixes();
    void release_closed_cohort_origins();
    bool lifecycle_readable(const PlacementSnapshot&) const noexcept;
    // Writes one trade's exit phase, refolding when the write lands below the
    // final mark.
    void set_exit_phase(std::size_t trade_index, std::uint8_t phase);
    std::vector<native_order::RequestHandle> openings_for(const SourceId&) const;
    double cohort_exposure_for(const SourceId&) const noexcept;
    double cohort_exposure_for(const CohortFacts&) const noexcept;
    // The units an exit's from_entry holds; none when it names no entry.
    std::optional<double> from_entry_units(const SourceId&) const noexcept;
    bool from_entry_filled_this_cycle(const SourceId&) const;
    double percent_commission_live_equity(double) const noexcept;
    // The same equity at an explicit account-currency rate: the rate an
    // execution converts at, which its terms facts carry
    // (NativeExecutionTermsFacts::active_fx); none, the presented clock's.
    double percent_commission_live_equity(double, std::optional<double> fx) const noexcept;
    // The kernel's marked equity at `mark` (every open entry fee charged),
    // at `fx` when given: strategy.equity under a cash commission.
    double strategy_equity_at(double mark, std::optional<double> fx) const noexcept;
    double opening_funds_at(double mark, std::optional<double> fx) const;
    // Records both equities a sizing snapshot carries at `mark`: `equity`
    // (percent_commission_live_equity) and, for a cash-fee percent-of-equity
    // default quantity, `strategy_equity`.
    void mark_sizing_equity(PineSizingSnapshot&, double mark,
                            std::optional<double> fx = std::nullopt) const noexcept;
    double quantize_close_units(double basis, double percent) const noexcept;
    double quantize_percent_exit_units(double requested,
                                       double available) const noexcept;
    void exit_with_reservation_sequence(
        const SourceId& exit_id, const SourceId& from_entry,
        double limit_price, double stop_price, double trail_points,
        double trail_offset, double trail_price, double qty_percent,
        const std::string& comment, double qty, const std::string& oca_name,
        double profit_ticks, double loss_ticks, std::uint64_t reservation_sequence,
        double intent_percent, bool prearm_rearm = false, std::uint64_t placement_evaluation = 0);
    bool compute_exit_reservation(const SourceId& exit_id,
                                  const SourceId& from_entry,
                                  double requested_qty,
                                  double& qty_percent,
                                  double live_basis,
                                  double percentage_basis,
                                  double& reserved_qty,
                                  std::uint64_t& reservation_sequence,
                                  bool whole_position_percent,
                                  double pending_market_units) const;
    void withdraw_percent_limits(const SourceId& exit_id, const SourceId& from_entry,
                                 std::optional<std::uint64_t> origin);
    double completed_opening_units(std::uint64_t origin, bool long_side, const SourceId& from_entry);
    void reconcile_deferred_exit_reservations(const SourceId& from_entry,
                                               double live_basis);
    void reconcile_exit_reservations_after_margin();
    double active_staged_fx(std::int64_t) const noexcept;
    void apply_fx_open_margin_slice(const Bar&, const NativeDecisionContext&);
    void apply_fx_opening_margin_slice(const native_order::ExecutionAppliedEvent&,
                                       const NativeDecisionContext&);
    void schedule_preopen_margin_slice(const Bar&, const NativeDecisionContext&);
    bool leveraged_entry_bar_checked() const noexcept;
    bool preopen_slice_class(const PlacementSnapshot&,
                             const NativeDecisionContext&) const noexcept;
    // For both helpers, resolved_execution_price == nullopt prices at mark_price
    // with exit-side slippage; a value pins that already-resolved price unchanged
    // when the execution price is forced.
    bool submit_margin_call_slice(double mark_price, const NativeDecisionContext&,
                                  bool opening_checkpoint = false,
                                  std::optional<double> resolved_execution_price = std::nullopt,
                                  std::optional<double> paid_order_equity = std::nullopt);
    bool submit_margin_call_units(double mark_price, const NativeDecisionContext&,
                                  double units,
                                  bool force_execution_price = true,
                                  std::optional<double> resolved_execution_price = std::nullopt);
    bool submit_tv_money_long_margin_call(const Bar&, const NativeDecisionContext&,
                                          int* fired_waypoint = nullptr,
                                          bool through_close_point = true);
    bool long_tick_margin_scope() const;
    void observe_long_tick_margin_bar(const Bar&);
    void fold_source_money();
    void fold_source_money_through(const PineStrategyHost& pine, std::uint64_t count);
    bool gain_loss_regime() const;
    bool gain_loss_run_regime() const;
    double gain_loss_signal_equity(double mark) const;
    double gain_loss_mirror_equity(double mark) const;
    std::optional<double> pooc_fee_units(const PineSizingSnapshot&) const;
    double tv_pooc_fee_grossed_unit(double price) const;
    bool unified_admission_scope(const PlacementSnapshot&, bool market_or_stop,
                                 double signed_units, double units,
                                 bool beside_exits = false) const;
    bool unified_admission_terms(const PlacementSnapshot&, const NativeExecutionTermsFacts&,
                                 bool market_or_stop, bool opposite,
                                 native_order::ExecutionTerms& result, bool& admitted) const;
    bool unified_fill_admits(const PlacementSnapshot&, double units, double quote) const;
    void record_close_first(bool whole_position);
    bool all_in_reversal_precedes_close_all(double held) const;
    void credit_pyramiding_record(const SourceId& id, std::uint64_t incarnation, double units);
    void book_pyramiding_records(const SourceId& id, std::uint64_t armed_for, double units);
    std::optional<std::size_t> open_ledger_records() const;
    std::optional<std::size_t> held_ledger_records() const;
    std::uint64_t entry_incarnation_of(const SourceId& from_entry) const;
    bool exit_tombstoned(const SourceId& exit_id, const SourceId& from_entry) const;
    bool unified_placement_book_clear() const;
    bool pinned_lot_grid() const;
    bool slipped_long_margin_scope() const;
    bool slipped_long_book_scope() const;
    double slipped_long_margin_units(double quote) const;
    bool slipped_long_unit_shortfall(double quote) const;
    bool close_all_at_next_point(
        const Bar&, int fired,
        const std::vector<std::pair<native_order::RequestHandle, PlacementSnapshot>>& closes,
        const NativeDecisionContext&);
    bool slipped_pooc_opening_money_scope(
        const Bar&, const NativeDecisionContext&) const;
    bool submit_slipped_pooc_opening_money_call(
        const Bar&, const NativeDecisionContext&);
    bool schedule_tv_money_long_margin_before_trail(
        const Bar&, const NativeDecisionContext&);
    std::optional<std::int64_t> flat_sibling_placement(std::size_t min_lots) const;
    bool flat_sibling_book(const PlacementSnapshot&, std::int32_t interval_index,
                           NativePathPhase phase) const;
    bool flat_sibling_fill_follows(const PlacementSnapshot&,
                                   const native_order::RequestHandle&) const;
    bool add_sibling_fill_follows(const PlacementSnapshot&,
                                  const native_order::RequestHandle&) const;
    std::size_t add_sibling_lots(std::int64_t placed) const;
    bool whole_unit_follow_up_due(double called_units, double mark) const;
    bool margin_follow_up_scope() const noexcept;
    double margin_follow_up_units(double called_units, double fill,
                                  std::int64_t sub_bar_open_ms) const;
    void follow_margin_call(double called_units, double fill, double current,
                            const NativeDecisionContext&);
    bool short_call_vetoed(const SourceMarginMoney&, double units, bool opening_checkpoint,
                           double print = std::numeric_limits<double>::quiet_NaN()) const;
    // The opening-call schedule after a process_orders_on_close close fill
    // (MarginOpeningSwitches): its scope, the call sized at the close and the
    // calls the open takes after it.
    bool close_sized_open_call_scope(bool short_book, bool several_lots = false) const;
    double close_sized_open_units(double close_mark, double print,
                                  std::int64_t sub_bar_open_ms) const;
    bool run_close_sized_open_calls(double units, double opening_mark,
                                    const NativeDecisionContext&);
    // The opening checkpoint at the fill that opened or grew a full-margin
    // book (on_applied): the exit legs that fill ahead of it, and its call.
    bool opening_released_leg(const PlacementSnapshot& row, std::uint64_t leg,
                              std::uint64_t opening, const SourceId& id, bool short_book,
                              const NativeDecisionContext&) const;
    bool priced_exit_precedes_opening(bool short_book, std::uint64_t opening,
                                      const SourceId& opening_id, const NativeDecisionContext&,
                                      const PlacementSnapshot* filled, bool* at_open) const;
    bool single_contract_entry(const PlacementSnapshot&, const NativeCoordinate&, double closing,
                               std::optional<std::size_t> prior_trades = std::nullopt) const;
    void run_opening_checkpoint(double fill, bool market, bool sibling_book,
                                bool adds_book_last, const NativeDecisionContext&,
                                std::optional<double> paid_order_equity = std::nullopt);
    double open_print_follow_up_units(double held_before, double equity_before, double entry,
                                      double called, double fill, bool short_book,
                                      std::int64_t sub_bar_open_ms) const;
    double open_print_lot_follow_up_units(const std::vector<std::pair<double, double>>& taken,
                                          double equity_before, double held_before, double fill,
                                          bool short_book, std::int64_t sub_bar_open_ms) const;
    bool lagged_short_scope() const noexcept;
    double lagged_short_follow_up_units(const std::vector<std::pair<double, double>>& taken,
                                        double equity_before, double held_before, double fill,
                                        std::int64_t sub_bar_open_ms) const;
    double call_short_with_lagged_follow_up(double mark, double units,
                                            const NativeDecisionContext&, bool owed = false);
    bool whole_share_lag_scope() const noexcept;
    double whole_share_lag_units(const std::vector<std::pair<double, double>>& taken,
                                 double equity_before, double held_before, double fill,
                                 std::int64_t sub_bar_open_ms) const;
    bool open_call_owing_follow_up(double opening_mark, const NativeDecisionContext&);
    bool short_path_points_scope(const NativeDecisionContext&) const;
    void execute_owed_short_follow_up(int point, double price, const NativeDecisionContext&);
    void hold_owed_close_follow_up(double close, const NativeDecisionContext&);
    void book_owed_close_follow_up(const Bar&, const NativeDecisionContext&);
    void walk_short_path_points(const Bar&, const NativeDecisionContext&);
    void schedule_lagged_short_follow_up(const native_order::ExecutionAppliedEvent&,
                                         const NativeDecisionContext&);
    bool pending_veto_point_first(const Bar&, const NativeDecisionContext&, double opening_mark);
    void record_close_call_after_script(double book_before, double called,
                                        const NativeDecisionContext&);
    void apply_frozen_reversal_close(const PlacementSnapshot&, const NativeExecutionTermsFacts&,
                                     native_order::ExecutionTerms&) const;
    native_order::ExecutionTerms resolve_source_terms(const NativeExecutionTermsFacts&) const;
    // Issue #1361: fills, at the execution's own point, the market orders a
    // history-tick execution before the bar's close placed (the scheduler
    // calls it after that execution's body).
    void execute_history_point_markets(const NativeDecisionContext&);
    bool frozen_reversal_closes(const PlacementSnapshot&, double signed_units) const noexcept;
    bool sequential_pair_member(const PlacementSnapshot&) const;
    static bool prior_cycle_close_only(const PlacementSnapshot&, double signed_units,
                                       std::int32_t created_side) noexcept;
    std::optional<native_order::OpeningShape> opposite_opening_shape(
        const PlacementSnapshot&, std::uint64_t target_incarnation, double signed_units,
        bool market_trigger, std::int32_t created_side, bool after_close, int fill_bar = -1) const;
    double gain_loss_closed_equity() const;
    bool declined_reversal_at_open(const Bar&) const;
    bool reversal_precedes_other_orders(native_order::RequestHandle, const PlacementSnapshot&) const;
    bool plain_reversal_admitted_at_open(native_order::RequestHandle, const Bar&,
                                         const NativeDecisionContext&) const;
    bool schedule_margin_call_path(const Bar&, const NativeDecisionContext&);
    bool schedule_priced_opening_margin(const Bar&, const NativeDecisionContext&, double fill);
    bool close_point_margin_scope() const noexcept;
    void withdraw_waypoint_margin_calls();
    bool rest_waypoint_margin_call(const Bar&, int from, int to, const NativeDecisionContext&);
    bool close_point_margin_call(const Bar&, const NativeDecisionContext&, bool cancelled);
    bool book_close_point_call(double mark, double units, const NativeDecisionContext&,
                               bool queued, double reference_mark = 0.0);
    void close_point_follow_up(double mark, double called_units, const NativeDecisionContext&);
    std::vector<std::pair<native_order::RequestHandle, PlacementSnapshot>>
    same_bar_close_alls(const NativeDecisionContext&) const;
    void size_close_alls_at_placement(
        std::vector<std::pair<native_order::RequestHandle, PlacementSnapshot>>&, double placed);
    bool close_point_margin_call_at_open(const Bar&, const Bar& prior,
                                         const NativeDecisionContext&);
    double source_margin_one_unit(const SourceMarginMoney&) const;
    bool source_margin_unit_restores(const SourceMarginMoney&, double fill) const;
    void defer_declined_reversal_exits_at_adverse(const Bar&,
                                                  const NativeDecisionContext&,
                                                  bool margin_scheduled);
    bool intraday_loss_breached(double mark_price) const;
    void cancel_all_except(std::uint64_t keep_incarnation);
    void close_intraday_loss_reentry();
    bool submit_intraday_loss_close(double mark_price, const NativeDecisionContext&,
                                    bool execute_current, bool use_limit = false);
    void schedule_intraday_loss_path(const Bar&, const NativeDecisionContext&); bool cap_first_bar_adverse(const native_order::ExecutionAppliedEvent&, const NativeDecisionContext&, bool day_start_bar);
    void update_risk_state(double mark_price);
    bool intraday_loss_orders_blocked() const noexcept;
    compat::pine::CapClock cap_clock(const NativeDecisionContext&) const;
    compat::pine::Calculation cap_calculation(const NativeDecisionContext&) const;
    compat::pine::MatchedAttempt cap_attempt(
        const PlacementSnapshot&, std::uint64_t incarnation,
        const native_order::ExecutionAppliedEvent* applied = nullptr) const;
    bool cap_placement_denied(const NativeDecisionContext&);
    void observe_intraday_cap(const native_order::ExecutionAppliedEvent&,
                              const PlacementSnapshot&, const NativeDecisionContext&);
    void observe_intraday_cap_noop(bool is_long, const NativeDecisionContext&);
    void execute_cap_close_now(const compat::pine::CloseNow&);
    void execute_due_cap_close(const NativeDecisionContext&);
    void maybe_activate_short_seed_plan();
    void activate_short_seed_plan_at_open(const NativeDecisionContext&);
    bool qualify_short_seed_plan(const ShortSeedPlan&) const;
    bool short_seed_context_is_live() const noexcept;
    void record_dropped_close(const SourceId&, const std::string&, double, double,
                              bool, std::uint64_t);
    void record_opening_fee(const PlacementSnapshot&,
                            const native_order::ExecutionAppliedEvent&);
    void consume_opening_fees(const native_order::ExecutionAppliedEvent&,
                              const SourceId*);
    void consume_cohort_units(const SourceId&, const native_order::ExecutionAppliedEvent&);
    void consume_closed_trade_rows(const native_order::ExecutionAppliedEvent&,
                                   const PlacementSnapshot*);
    bool origin_is_pending(const native_order::RequestHandle&) const noexcept;
    // Roster positions, latest first, of the cohort's origins that are live
    // handles. origin_is_pending() accepts only live handles, so walking these
    // positions meets exactly the pending origins a reverse walk of the whole
    // roster meets, in the same order.
    std::vector<std::size_t> live_origin_positions(const CohortFacts&) const;
    // Lookups over the bookkeeping the adapter retains for
    // the whole run -- every origin a cohort ever accepted, every leg an exit
    // family ever placed -- answered from an index the native consumer keeps
    // for this adapter (its host cache; pine_adapter.cpp), since the adapter
    // is a by-value member of PineStrategyHost and so holds none. Each
    // answers exactly what the walk it replaces answers, and each walks when
    // the consumer keeps no cache. bound_consumer() is the bound host's
    // consumer, or null for a host that is not a PineStrategyHost.
    IExecutionConsumer* bound_consumer() const noexcept;
    // Whether any origin the cohort ever accepted is an opening on that side.
    bool cohort_opened_on_side(const CohortFacts&, bool is_long) const noexcept;
    // Whether a leg of that kind the (exit id, from_entry) family placed for
    // that origin was consumed: a retained fact or a member of the family
    // neither working, dormant nor withdrawn.
    bool origin_leg_consumed(std::uint64_t family_key, PineOrderFamily,
                             const native_order::RequestHandle& origin) const noexcept;
    // Whether an immediate strategy.close was placed on that bar.
    bool immediate_close_placed_on(std::int32_t bar) const noexcept;
    void cancel_bracket_origin(native_order::RequestHandle);
    // executed_at: the ordinal a terminal receipt executed at, when the
    // observer reads it later; a later strategy.exit call's leg accepted
    // after it is not a sibling.
    void cancel_bracket_siblings(native_order::RequestHandle, std::uint64_t executed_at = 0);
    void cancel_exit_orders_for_full_close(const SourceId& from_entry);
    void cancel_exit_orders_for_full_close(const detail::ScratchByteSource& from_entry);
    void cancel_exit_orders_for_full_close(const SourceId& from_entry,
                                           bool preserve_resting_relative);
    void cancel_exit_orders_for_full_close(const detail::ScratchByteSource& from_entry,
                                           bool preserve_resting_relative);
    void retire_in_position_exits_at_flat(bool preserve_pending_parents,
                                          bool dormant_rows_only,
                                          const PlacementSnapshot* paired_close);
    // The consumed definitions identify which legs acquired units at this fill.
    std::vector<PendingRelativeExit> materialize_relative_exits(
        PlacementSnapshot, const native_order::ExecutionAppliedEvent&);
    double standing_exit_price(const PendingRelativeExit&, PineOrderFamily) const;
    void withdraw_anchored_relative_legs(const SourceId* exit_id,
                                         const SourceId* from_entry);
    void withdraw_anchored_relative_readers(const detail::ScratchByteSource* exit_id,
                                            const detail::ScratchByteSource* from_entry);
    bool anchorable_relative_exit(const PendingRelativeExit&,
                                  native_order::RequestHandle& parent,
                                  bool& parent_long) const;
    struct RelativeLegShape {
        PineOrderFamily family = PineOrderFamily::ExitLimit;
        native_order::Trigger trigger = native_order::Limit{};
        double signed_ticks = 0.0;
        double operand_ticks = 0.0;
    };
    std::vector<RelativeLegShape> relative_leg_shapes(const PendingRelativeExit&,
                                                      bool parent_long) const;
    bool armed_relative_legs_adoptable(const PlacementSnapshot& opening,
                                       const native_order::ExecutionAppliedEvent&,
                                       const std::vector<PendingRelativeExit>&) const;
    // TradingView's trigger projection of an exit level, one spelling for
    // exit() and for the kernel's arm hook: the limit leg's tick-quantized
    // threshold (raw on-grid under calc_on_order_fills) and the one-shot
    // trail activation touch.
    double exit_limit_trigger(double limit_price, double tick, bool exit_is_buy) const noexcept;
    double one_shot_trail_trigger(double activation, double source_trail_offset, double tick,
                                  bool exit_is_buy, bool quantized_activation) const noexcept;
    void materialize_pending_bracket_legs(
        const native_order::ExecutionAppliedEvent&);
    void stage_flat_children_before_parent(const SourceId&, std::int32_t,
                                           std::int64_t);
    bool mixed_market_cascade_full(bool has_close) const;
    bool defer_coof_tail() const noexcept;
    bool coof_fill_at_second_extreme() const noexcept;
    bool source_path_uses_high_first(const Bar&) const noexcept;
    bool coof_fill_on_path_point() const noexcept;
    bool coof_fill_at_path_point(double waypoint) const noexcept;
    bool coof_waits_for_next_sub_bar() const noexcept;
    bool coof_current_fill_was_forced_waypoint() const noexcept;
    enum class OpenBracketFill : std::uint8_t { Other, Reentry, ThroughLimit };
    OpenBracketFill open_bracket_fill(const native_order::ExecutionAppliedEvent&,
                                      const NativeDecisionContext&, const PlacementSnapshot&) const;
    double coof_next_waypoint(int* path_index = nullptr) const noexcept;
    bool coof_remaining_recrosses(double level, bool long_position) const noexcept;
    bool coof_leg_reaches_exit(const PlacementSnapshot&) const noexcept;
    void flush_coof_tail(bool openings_only = false,
                         bool include_next_open = false);
    native_order::Owner owner_for_close(const SourceId&, bool dynamic) const;
    bool same_bar_market_tx_scope() const;
    bool fixed_unmargined_market_batch_scope() const;
    void reroute_fixed_entries_before_request(bool invalidate_batch = true);
    std::size_t accepted_entries_in_cycle(bool is_long, const SourceId& id) const;
    bool opposite_entry_opening_pending(bool is_long) const;
    bool keeps_sequential_sizing(bool is_long, double position) const noexcept;
    double position_at_call(double held, const SourceId* replacing = nullptr) const;
    void submit_entry_with_policy(native_order::Request request, PlacementSnapshot snapshot,
                                 const SourceId& id, const EntrySubmissionContext& context);
    void reroute_incomplete_fixed_batch(bool invalidate_batch);
    void flush_pending_same_bar_commands(bool flat_pair_follows = false,
                                         bool invalidate_batch = true);
    // The placement-time default quantity: the core's own conversion, read as
    // a query (NativeStrategyHost::native_sized_units) and floored by the
    // source.  The source's money band and affordability gates consume the
    // number before any request exists.
    double default_sizing_units(const PineSizingSnapshot&) const;
    double resting_limit_sizing_units(const PineSizingSnapshot&) const;
    // The three pieces of the default quantity the source keeps as its own
    // policy: the money the percentage is taken of (with its equity mark and
    // its ten-significant-digit rounding), whether a percentage fee is
    // reserved out of it, and the lot floor applied to the core's quotient.
    double default_percent_of_equity() const noexcept;
    double default_sizing_cash(const PineSizingSnapshot&) const;
    bool default_sizing_reserves_percent_fee() const noexcept;
    // A percent-of-equity default quantity under a cash commission (per
    // order or per contract) takes its percentage of strategy.equity and
    // leaves out the fee its own order pays.
    bool default_sizing_reserves_cash_fee() const noexcept;
    double default_sizing_lot_floor(double units) const noexcept;
    // A typed quantity (qty_type cash / percent_of_equity) names money, not
    // units: `money` converted at `price` by the core (native_sized_units:
    // CashValue, the percentage fee reserve) and floored onto the quantity
    // grid. typed_entry_units picks the money a typed entry's fill books --
    // the cash itself, or a percentage of the source's sizing equity at
    // `price` (of the hypothetical Flatten's realized balance for a typed
    // reversal); std::nullopt where that projection has no Pine host.
    double typed_quantity_units(double money, bool percent, double price, double fx) const;
    std::optional<double> typed_entry_units(const PlacementSnapshot&, double price, double fx,
                                            native_order::RequestHandle target) const;
    // The core intent a default-quantity declaration spells -- the source
    // money as a CashValue basis, the core's fee reserve, the raw quotient --
    // and the sided intent a re-lowerable opening carries.  std::nullopt keeps
    // the host-resolved shape for every path the core cannot name.
    std::optional<native_order::Sized> default_sizing_shape(
        const PineSizingSnapshot&) const;
    std::optional<native_order::Sized> default_sizing_intent(
        const PineSizingSnapshot&, bool is_long) const;
    // True when the price the core will freeze for a Sized opening accepted
    // NOW is bit-for-bit the price this snapshot already froze.  A command
    // deferred to a later execution point, or one whose sizing price the
    // source took from somewhere other than the signal rule, fails it and
    // keeps its host-resolved intent.
    bool core_sizing_price_matches(const PineSizingSnapshot&, bool is_long) const;
    double default_market_sizing_price(double mark, bool is_long) const noexcept;
    native_order::Trigger trigger_for(double limit_price, double stop_price) const;
    native_order::Group group_for(const std::string&, int, std::int64_t = 0,
                                  bool exit_family = false) const;
    PineSizingSnapshot sizing_snapshot() const;
    std::uint64_t key_for(const SourceId&, const SourceId& = {}) const noexcept;
    void refresh_pending_view() noexcept;
    OrderBirth capture_order_birth() const;
    bool opening_market_short_scope(PineOrderFamily) const;
    void initialize_l4c_policy(PlacementSnapshot&, native_order::RequestHandle);
    void update_l4c_priority();
    void update_l4c_lifecycle(const native_order::ExecutionAppliedEvent&,
                              const NativeDecisionContext&);
    using ReceiptHighWaterReader = std::uint64_t (*)(const NativeStrategyHost&) noexcept;

    // The consumer's terminal-receipt high water as observe_terminal_receipts
    // last read it, advanced only on a run without an intrabar path (it stays
    // 0 under the magnifier). It no longer gates any read: it only feeds the
    // broker-state hash (pine_state_hash.cpp), so removing it would move
    // hash values.
    std::uint64_t terminal_receipt_cursor_ = 0;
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
    bool is_declined_market_reversal(
        const native_order::MatchRejectedEvent&) const noexcept;
    bool follows_same_bar_declined_reversal(
        const PlacementSnapshot&, const NativePrecommitView&) const;
    bool bracket_belongs_to_reversal(
        const PlacementSnapshot&, const PlacementSnapshot&) const;
    void suspend_brackets_for_reversal(
        const PlacementSnapshot&, const exit_legs::Frame&, double open_price);
    void suspend_declined_reversal_brackets(
        const native_order::MatchRejectedEvent&);
    bool reissue_revives_declined_exit(const PlacementSnapshot&) const noexcept;
    void suspend_coof_declined_reversal_at_open(
        const Bar&, const NativeDecisionContext&);
    void hold_reversal_pair_brackets(const SourceId&);
    // A script cancel (strategy.cancel of an id, or cancel_all when `id` is
    // null) retires every leg of the lifecycle of each exit it withdrew --
    // the live requests in `cancelled` (incarnation, Cancelled event ordinal)
    // and every other exit row it names -- so no later margin call revives
    // one, including dormant rows and the other rows of the withdrawn
    // lifecycle.
    void retire_cancelled_exits(
        const SourceId* id,
        const std::vector<std::pair<std::uint64_t, std::uint64_t>>& cancelled);
    void purge_brackets_after_applied_reversal(
        const PlacementSnapshot&, const native_order::ExecutionAppliedEvent&);
    void revive_brackets_after_margin(
        const native_order::ExecutionAppliedEvent&, const NativeDecisionContext&);
    int projected_pending_size() const noexcept;
    bool projected_pending_at(int index, const PlacementSnapshot*& snapshot,
                              native_order::RequestHandle& handle) const noexcept;
    int projected_raw_pending_size() const noexcept;
    bool projected_raw_pending_at(int index, const PlacementSnapshot*& snapshot,
                                  native_order::RequestHandle& handle) const noexcept;
    static bool same_projected_order(const PlacementSnapshot& left,
                                     const PlacementSnapshot& right) noexcept;
    void apply_open_market_admission(const NativeDecisionContext&);
    void defer_open_marketable_sells(const Bar& bar);
    void admit_deferred_open_marketable_sells();
    void rearm_throttled_reopens();
    // A carried trailing stop reached on the bar's tick-built path: the
    // trail's distance re-priced for one bar, then restored (pine_adapter.cpp).
    void retune_carried_trails_for_tick_reach(const Bar&, const NativeDecisionContext&);
    void restore_carried_trail_retunes();
    void flush_pooc_marketable_limit_entry_fills(const Bar&, const NativeDecisionContext&);
    // At the closing tick, or from a close's receipt. A calculation-time flatten
    // releases only the limit add placed before that close.
    void fill_pooc_close_entries(double raw_close, const NativeDecisionContext&,
                                 bool after_close, const PlacementSnapshot* flatten = nullptr);
    void flush_pooc_marketable_exit_fills(const Bar&, const NativeDecisionContext&);
    // The close pass's exit fills at a close tick, and whether the calculation
    // still has an order the close fills at any price.
    void fill_pooc_close_exits(double raw_close, const NativeDecisionContext&);
    bool pooc_close_market_pending(const NativeDecisionContext&) const;
    bool pooc_close_entry_immediate_pending(const NativeDecisionContext&,
                                            const native_order::RequestHandle* except) const;
    // A from_entry "" exit without a quantity that is the book's only exit:
    // it closes its percentage of the position it fills against.
    bool fill_time_global_exit(const PlacementSnapshot&) const;
    // A held global exit with relative legs, entry by entry
    // (ExitBindingRuleSwitches::global_exit_per_entry_levels).
    bool per_entry_exit_scope(bool named = false) const;
    detail::ExitScratchRows<PerEntryExitChild> per_entry_open_entries(
        bool long_side, const SourceId& from_entry = {}) const;
    detail::ExitScratchRows<native_order::RequestHandle> per_entry_child_legs(
        const SourceId& exit_id, std::uint64_t origin) const;
    detail::ExitScratchRows<native_order::RequestHandle> scoped_per_entry_child_legs(
        const SourceId& exit_id, std::uint64_t origin, const SourceId& from_entry) const;
    bool named_per_entry_scope(const SourceId& exit_id, const SourceId& from_entry) const;
    void end_named_per_entry_exit(const SourceId& exit_id, const SourceId& from_entry);
    bool per_entry_exit_call(const SourceId& exit_id, const SourceId& from_entry, double limit,
                             double stop, double trail_points, double trail_offset,
                             double trail_price, double qty_percent, const std::string& comment,
                             double qty, const std::string& oca_name, double profit_ticks,
                             double loss_ticks, std::uint64_t command_sequence, double intent_percent);
    void submit_per_entry_child(const PerEntryExit& exit, const PerEntryExitChild& child,
                                std::uint64_t command_sequence,
                                std::optional<PineOrderFamily> only_leg = std::nullopt);
    void per_entry_exits_at_entry_fill(const PlacementSnapshot& opening,
                                       const native_order::ExecutionAppliedEvent& event);
    void per_entry_exits_after_fill(const std::optional<PlacementSnapshot>& placement,
                                    const native_order::ExecutionAppliedEvent& event);
    void end_per_entry_exit(std::size_t index);
    void cancel_working_legs(
        const detail::ExitScratchRows<native_order::RequestHandle>& legs, bool retire_ended = false);
    void order_per_entry_point_ties();
    void record_market_review(admission::Checkpoint, int,
                              const std::vector<native_order::RequestHandle>&);
    void refresh_pending_sizing_after_margin(
        const native_order::ExecutionAppliedEvent&, const NativeDecisionContext&);
    void apply_reversal_gap_bracket_policy(
        const Bar&, const NativeDecisionContext&, bool defer_trails = false);
    struct OpeningStopFill {
        native_order::RequestHandle handle;
        native_order::Group group;
        double signed_units, price;
    };
    // Only the matching print can consume these facts. The next open replaces
    // its identity before matching; none carries a decision to another bar.
    struct OpeningPrint {
        std::uint64_t ordinal = 0, reversal = 0, reversal_point = 0;
        double previous_close = std::numeric_limits<double>::quiet_NaN();
        std::vector<native_order::DefinitionRef> return_entries;
        std::vector<OpeningStopFill> stops;
        bool is_return(const native_order::RequestDefinition& order) const {
            return std::any_of(return_entries.begin(), return_entries.end(), [&](const auto& entry) {
                return entry->birth.acceptance_ordinal == order.birth.acceptance_ordinal;
            });
        }
    };
    bool at_opening_print(const NativeCoordinate&) const;
    bool has_queued_open_return(bool reversal_is_buy) const;
    NativePrecommitVerdict precommit_verdict(const NativePrecommitView&) const;
    bool crossed_open_stop(const PlacementSnapshot&, const native_order::Request&, bool buy,
                           double print, int bar) const;
    void order_open_stop_reversals(double print, const NativeDecisionContext&);
    void remember_crossed_stops(const NativePrecommitView&) const;
    void fill_crossed_stops(const std::vector<OpeningStopFill>&);
    void reaccept_gapped_bracket_behind_same_id_add(
        const Bar&, const NativeDecisionContext&);
    void order_open_marketable_limit_entries(const Bar&, const NativeDecisionContext&);
    void apply_terminal_explicit_market_policy(const NativeDecisionContext&);
    void apply_terminal_explicit_market_policy(const NativeDecisionContext&, bool execute_now);
    bool enqueue_pooc_fifo_close(const SourceId&, const std::string&,
                                 std::uint64_t, std::uint64_t);
    void observe_close_ledger(const native_order::ExecutionAppliedEvent&,
                              const PlacementSnapshot*);
    bool entry_order_pending(const SourceId&) const;
    bool entry_order_working(const SourceId* id) const;
    bool priced_entry_order_working(const SourceId* id) const;
    bool margins_disabled() const noexcept;
    bool whole_level_exit(double limit_price, double stop_price, double trail_points,
                          double trail_price, double profit_ticks, double loss_ticks, double qty,
                          double qty_percent) const noexcept;
    bool open_lot_of(const SourceId& id) const;
    bool standing_exit(const SourceId& exit_id, const SourceId& from_entry) const;
    void unvoid_exit(PlacementSnapshot& row);
    void execute_or_withdraw_close(native_order::RequestHandle close, bool void_issue);
    void withdraw_void_exits(const SourceId& entry_id);
    void settle_void_global_exits(bool market_entry);
    void bind_pending_exits_to_fill(const SourceId& entry_id);
    void withdraw_unplaced_cap_adds(const NativeDecisionContext& context);
    void stash_id_bound_exits(const SourceId& entry_id);
    void rearm_id_bound_exits(const SourceId& entry_id);
    // An opening that fills while a quantity-named exit of its id stands
    // gets its own order of that exit.
    void arm_standing_exits_for_opening(const PlacementSnapshot& opening,
                                        const native_order::ExecutionAppliedEvent& event);
    void place_entry(const SourceId& id, bool is_long, double limit_price, double stop_price,
                     double qty, const std::string& comment, const std::string& oca_name,
                     int oca_type, int qty_type);
    void capture_order_funds(PlacementSnapshot&) const;
    bool admit_submit_transaction(PlacementSnapshot&, native_order::Request&,
                                  double position, native_order::Transact amount);
    void credit_close_ledger(const SourceId&, double units);
    void book_close_ledger(const SourceId&, double units);

    // @source-state begin
    NativeStrategyHost* host_ = nullptr;
    mutable std::shared_ptr<detail::ExitScratchContext> exit_scratch_;
    // trade_scratch_run_ owns the holder for pending exit-leg comments; its type is retained only for layout.
    mutable std::shared_ptr<detail::CommandScratchRun> trade_scratch_run_;
    // The opening print and its dependent fills use the old dependency scratch slot.
    std::shared_ptr<OpeningPrint> dependency_scratch_run_;
    const PineScheduler* input_scheduler_ = nullptr;
    // Run-result evidence, not executable state. Only the scheduler advances
    // an observation row; the matching book never reads its prices or counts.
    mutable std::vector<HistoryTickCoverage> history_coverage_;
    PineStrategyConfig config_{};
    bool history_declared_pooc_ = false, history_declared_coof_ = false;
    std::uint64_t history_evaluation_ = 0;
    std::uint64_t history_observations_digest_ = 1469598103934665603ULL;
    bool current_evaluation(const PlacementSnapshot& row) const noexcept {
        return !config_.calc_on_every_history_tick
            || (history_evaluation_ && row.sizing.placement_evaluation == history_evaluation_);
    }
    bool same_evaluation(const PlacementSnapshot& a, const PlacementSnapshot& b) const noexcept {
        return !config_.calc_on_every_history_tick
            || (a.sizing.placement_evaluation != 0
                && a.sizing.placement_evaluation == b.sizing.placement_evaluation);
    }
    void begin_history_evaluation(std::uint64_t ordinal);
    void end_history_evaluation() noexcept;
    StagedConfiguration staged_{};
    mutable std::uint64_t run_counter_ = 0;
    std::uint64_t source_sequence_ = 0;
    std::uint64_t command_ordinal_ = 0;
    std::uint64_t broker_open_epoch_ = 0;
    std::int64_t last_broker_open_ms_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t source_command_sequence_ = 0;
    std::int32_t entry_attempt_bar_ = -1;
    std::uint32_t entry_attempts_on_bar_ = 0;
    // 192 KiB per adapter, not per engine. One adapter owns each cache;
    // these private disk read caches are never shared across threads.
    CohortTable cohorts_by_id_{pineforge::detail::IdTableReadCache::kCacheBytes};
    void observe_pending_scan(PendingScanCounter&) const noexcept;
    CohortTable::iterator require_cohort(const SourceId&);
    PlacementTable placement_{pineforge::detail::IdTableReadCache::kPairCacheBytes};
    std::unordered_map<std::uint64_t, detail::LiveSourceHandle> live_by_source_key_;
    std::unordered_map<std::uint64_t, BracketRoster> bracket_families_;
    // Immutable, wholly settled families. All appends restore through
    // bracket_family(); exit_cancel_bracket also consults this archive. The keyed
    // digest is updated on every insertion/removal, never cached over a
    // mutable roster. Run identity has the same normalization as v4 handles.
    std::unordered_map<std::uint64_t, BracketRoster::Settled> settled_bracket_families_;
    std::uint64_t settled_bracket_digest_ = 0;
    BracketRoster& bracket_family(std::uint64_t key);
    void archive_settled_bracket_families();
    void clear_bracket_families() noexcept;
    std::vector<PendingBracketLeg> pending_bracket_legs_;
    std::vector<PendingEntry> pending_entries_;
    std::vector<DelayedMarketOrder> delayed_market_orders_;
    std::vector<DeferredOpenMarketableSell> deferred_open_marketable_sells_;
    // Flat stop entries the per-bar priced-entry throttle refused; re-armed
    // as their original stop at the bar close (validate_precommit is const).
    struct RestingEntry : PlacementSnapshot {
        native_order::OrderIntent intent;
    };
    mutable std::vector<RestingEntry> throttled_reopen_rearm_;
    int entry_openings_interval_index_ = -1;
    int entry_openings_this_interval_ = 0;
    std::vector<PendingSameBarCommand> pending_same_bar_commands_;
    std::vector<SourceShadowPending> source_shadow_pending_;
    double pending_same_bar_close_qty_ = 0.0;
    std::vector<PendingRelativeExit> pending_relative_exits_;
    // Mutable: the kernel's arm hook is const and records the level it
    // installed on the leg it restated.
    mutable std::vector<AnchoredRelativeLeg> anchored_relative_legs_;
    AnchoredRelativeStats anchored_relative_stats_{};
    std::int64_t anchored_cohort_sequence_ = 0;
    std::vector<PerEntryExit> per_entry_exits_;
    std::vector<PendingCoofRequest> pending_coof_requests_;
    std::vector<PendingMarginRevival> pending_margin_revivals_;
    std::vector<native_order::RequestHandle> live_handles_;
    std::vector<native_order::RequestHandle> first_open_newborns_;
    // The dropped-close receipts were a log no decision reads;
    // v4 keeps their count and a running digest, each folded once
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
    // Positive: the position cycle. Negative: the last order of a split
    // percentage target filled at the negated Applied ordinal.
    pineforge::detail::IdPairStore<std::int64_t, true> consumed_partial_exit_cycles_{
        pineforge::detail::IdTableReadCache::kPairCacheBytes};
    // Incarnation zero (never an opening) dates the first percentage TP fill
    // this cycle. Only openings after it need a date. Units are the basis
    // before FIFO cuts. Shadowed lots retain the existing slot-retirement rule.
    struct OpeningExitFacts {
        std::uint64_t applied = 0;
        double units = 0.0;
        bool shadowed = false;
    };
    std::unordered_map<std::uint64_t, OpeningExitFacts> opening_exit_facts_;
    void forget_opening(std::uint64_t origin);
    std::unordered_map<SourceId, NamedEntryCancelToken> named_entry_cancel_tokens_;
    // An exit bound to its entry id whose working order a strategy.cancel of
    // the id withdrew (PlacementSnapshot::pending_bound_exit): TradingView
    // keeps the binding, so the id's next entry order re-arms the exit as
    // called. The native request ends with its parent order, so the call is
    // kept here, one per (exit id, entry id) pair.
    struct IdBoundExit {
        SourceId exit_id;
        SourceId from_entry;
        PineExitLevels levels;
        double qty_percent = std::numeric_limits<double>::quiet_NaN();
        double qty = std::numeric_limits<double>::quiet_NaN();
        std::string comment;
        std::string oca_name;
        double requested_qty_percent = std::numeric_limits<double>::quiet_NaN();
    };
    std::vector<IdBoundExit> id_bound_exits_;
    // The close ledger: per id, the units entered under it that no close has
    // booked yet (close_logical_units_), and the same units by opening fill
    // in fill order (close_ledger_records_), which a booking beyond its id's
    // own units spills over oldest first.
    std::map<SourceId, double> close_logical_units_;
    std::vector<CloseLedgerRecord> close_ledger_records_;
    // The pyramiding records: one per entry fill, unmerged, with the incarnation
    // of the opening that filled it, booked as the close ledger books
    // (book_pyramiding_records); kept only under pyramiding above one.
    struct PyramidingRecord {
        SourceId id{};
        std::uint64_t incarnation = 0;
        double units = 0.0;
    };
    std::vector<PyramidingRecord> pyramiding_records_;
    // The partial strategy.exit children that filled, keyed
    // exit_id "\x1f" from_entry, to the entry incarnation they filled under.
    std::unordered_map<SourceId, std::uint64_t> exit_tombstones_;
    std::map<std::uint64_t, CloseCallsiteState> close_batch_callsites_;
    std::int32_t close_batch_bar_ = -1;
    // Whether a close has booked a pyramiding record while an earlier one kept
    // units: until then the records are the open lots, oldest first.
    bool pyramiding_records_diverged_ = false;
    std::uint64_t close_batch_queue_sequence_ = 0;
    double close_batch_pending_debt_ = 0.0;
    double close_batch_admitted_total_ = 0.0;
    std::uint64_t receipt_cursor_ = 0;
    std::uint64_t last_applied_ordinal_ = 0;
    bool materializing_relative_ = false;
    // The parent whose fill the current materialize_relative_exits re-run
    // serves; only that parent's armed anchored legs are adoptable. Set
    // without materializing_relative_, it is the opening an exit call made
    // at that opening's fill places its one order for
    // (arm_standing_exits_for_opening).
    native_order::RequestHandle materializing_parent_{};
    std::int64_t current_position_cycle_ = 0;
    int current_position_sign_ = 0;
    std::uint32_t whole_lot_qty_close_entry_seq_ = 0;
    std::uint64_t next_sequential_group_ = 0;
    bool source_batch_mutated_ = false;
    bool coof_recalc_active_ = false;
    bool coof_first_open_ = false;
    bool coof_open_stop_next_waypoint_ = false;
    // Whether the recalculating fill booked the forced_execution_price the
    // adapter set on its request (a fill AT a path point), not the matcher's
    // own price. It sits in the padding before the
    // next 8-byte member, so the class layout does not move.
    bool coof_fill_forced_ = false;
    bool non_pooc_close_cancel_pending_ = false;
    OpenBracketFill coof_open_bracket_fill_ = OpenBracketFill::Other;
    std::uint8_t coof_market_fill_depth_ = 0;
    std::uint64_t coof_market_entry_recalc_incarnation_ = 0;
    std::uint64_t coof_market_entry_recalc_fill_seq_ = 0;
    std::uint64_t coof_current_fill_seq_ = 0;
    double coof_fill_cursor_t_ = std::numeric_limits<double>::quiet_NaN();
    double coof_fill_target_print_ = std::numeric_limits<double>::quiet_NaN();
    NativeDecisionContext coof_context_{};
    Bar coof_script_bar_{};
    bool coof_script_bar_valid_ = false;
    std::int32_t cancelled_close_exit_bar_ = -1;
    // The per-script-bar POOC close basis was a log no
    // decision reads (the first basis each bar); v4 keeps the last bar key,
    // the count and a running digest of the first basis of each new bar.
    std::int64_t pooc_close_basis_last_bar_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t pooc_close_basis_count_ = 0;
    std::uint64_t pooc_close_basis_digest_ = 1469598103934665603ULL;
    double pooc_open_basis_ = 0.0;
    std::int64_t pooc_open_script_bar_ = std::numeric_limits<std::int64_t>::min();
    std::int64_t close_all_pending_script_bar_ = std::numeric_limits<std::int64_t>::min();
    // The script bar on which the script last called strategy.close(<held
    // id>) or strategy.close_all() while a position was open, and that
    // position's side (+1 long, -1 short): the close-first fact entry() reads.
    std::int64_t close_first_script_bar_ = std::numeric_limits<std::int64_t>::min();
    std::int32_t close_first_side_ = 0;
    std::int32_t whole_lot_qty_close_side_ = 0;
    double last_fx_rate_ = std::numeric_limits<double>::quiet_NaN();
    std::int64_t position_open_script_bar_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t position_open_epoch_ = 0;
    std::int32_t position_open_bar_index_ = -1;
    NativePathPhase position_open_phase_ = NativePathPhase::None;
    bool position_open_priced_ = false;
    std::int64_t last_margin_call_script_bar_ = std::numeric_limits<std::int64_t>::min();
    // The driver point ordinal whose kernel margin check the adapter's
    // own scheduling admitted. The kernel offers its check points at every
    // bar; exactly the one TradingView also checks at is let through, and
    // only for the driver point it was armed on.
    //
    // Deliberately NOT folded into the broker state hash. Driver point
    // ordinals are strictly monotone within a run and this value is only ever
    // compared for equality with the current point's, so from the first point
    // after the one it names it can never match again: it carries no
    // information across any observation boundary the hash identifies. Folding
    // it would move every adapter state hash (and the pinned hash-neutrality
    // evidence in tests/test_adapter_report_relower.cpp) for a value that is
    // dead by the time the next one is taken.
    std::uint64_t kernel_margin_path_point_ = std::numeric_limits<std::uint64_t>::max();
    // The driver point ordinal at which the adapter re-sizes a RESTING kernel
    // liquidation from the post-exit book (matching
    // the legacy cancel-and-reschedule after a priced bracket leg of this
    // script bar fills). A point named here is admitted only while a slice
    // actually rests, because the legacy broker did nothing at all when none
    // did. Same hash argument as kernel_margin_path_point_ above: a strictly
    // monotone ordinal compared only for equality with the current point's.
    std::uint64_t kernel_margin_resize_point_ = std::numeric_limits<std::uint64_t>::max();
    // The kernel check point whose adverse mark is the bar's close alone: its
    // call is the close's, taken after the script (close_point_margin_call).
    // And the script bar whose script called strategy.cancel_all(), which
    // withdraws that call. Same hash argument as kernel_margin_path_point_:
    // each is compared only for equality with the current point or bar, and
    // is dead once that bar's close has been checked.
    std::uint64_t close_margin_point_ = std::numeric_limits<std::uint64_t>::max();
    std::int64_t close_margin_cancelled_bar_ = std::numeric_limits<std::int64_t>::min();
    // The script bar whose close owes a follow-up (follow_margin_call), booked
    // there after the script, and the units it owes. Same hash argument: set
    // on the bar's path, dead once its close is checked.
    std::int64_t close_margin_follow_up_bar_ = std::numeric_limits<std::int64_t>::min();
    double close_margin_follow_up_units_ = 0.0;
    // The script bar whose path checks the adapter rests itself, point by
    // point, after a call at a point before the bar's adverse extreme
    // (rest_waypoint_margin_call). Same hash argument: set on the bar's path,
    // cleared at its close.
    std::int64_t waypoint_chain_bar_ = std::numeric_limits<std::int64_t>::min();
    // The script bar whose close queued a call for the next open
    // (close_point_margin_call): one the script's cancel_all() withdrew,
    // placed again behind its orders, or a one-unit call the close's fill
    // would not restore, tried again there.
    std::int64_t close_margin_open_bar_ = std::numeric_limits<std::int64_t>::min();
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
    // TradingView's realized money (gain_loss_money): every closed trade's
    // profit, in booking order, summed into gains and into losses apart.
    double source_gains_ = 0.0;
    double source_losses_ = 0.0;
    std::uint64_t source_money_folded_ = 0;
    std::int64_t risk_coof_direct_script_bar_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t cap_latest_fill_ = 0;
    bool source_margin_call_enabled_ = true;
    Bar policy_script_bar_{};
    bool policy_script_bar_valid_ = false;
    std::unordered_set<std::uint64_t> market_pyramid_adds_;
    std::unordered_map<std::uint64_t, NativeTrailState> trail_state_at_open_;
    // The trails retune_carried_trails_for_tick_reach re-priced for the bar
    // in flight, each with its own trailing distance; empty between bars.
    std::vector<std::pair<native_order::RequestHandle, double>> carried_trail_retunes_;
    bool stream_mode_ = false;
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
public:
    struct ExitGroupWork {
        std::uint64_t publications = 0, tail_rows = 0, comparisons = 0;
        std::uint64_t sequence_queries = 0, sequence_rows = 0, sequence_index_operations = 0;
        std::uint64_t sequence_index_pages = 0, sequence_index_resident_bytes = 0;
        std::uint64_t scratch_operations = 0, replacements = 0;
        std::size_t retained_placements = 0;
    };
private:
    // Derived ordering evidence and diagnostics are absent from the state fold.
    struct ExitGroupCertificate {
        const TradeLedger* ledger = nullptr;
        std::size_t base = 0, start = 0, end = 0;
        bool rows_valid = false;
    } exit_group_certificate_;
    ExitGroupWork exit_group_work_{};
    bool exit_group_certified(const TradeLedger&) const noexcept;
    void invalidate_exit_group(std::size_t first, std::size_t count = 1) noexcept;
    void certify_exit_group(const TradeLedger&, std::size_t start, bool ordered = true);
    void finish_exit_group_sort(::pineforge::detail::CommandScratchStore&,
                                const ::pineforge::detail::ScratchStoreStats&) noexcept;
    // TradingView's entry-id table (global_exit_child_ranks): every entry id
    // in the order of its first fill, never removed, with a running digest,
    // and the most keys it ever held counting one transient key per live
    // strategy.close / close_all order -- and, for the alternative the tapes
    // leave open, per live strategy.order market order too.
    ::pineforge::detail::DiskIdTable<std::uint32_t> exit_rank_keys_{
        pineforge::detail::IdTableReadCache::kCacheBytes};
    std::uint64_t exit_rank_keys_digest_ = 1469598103934665603ULL;
    std::uint32_t exit_rank_peak_ = 0;
    std::uint32_t exit_rank_alt_peak_ = 0;
    void require_tree_precommit(const NativePrecommitView&) const;
    void require_exit_rank_key(const SourceId&) const;
    void note_exit_rank_key(const SourceId&);
    void note_exit_rank_transients();
    // The exit phases of the trades before exit_phase_final_
    // are final (a same-bar exit sort reorders only its own bar's rows) and
    // folded once into exit_phase_digest_; a write below the mark refolds.
    std::size_t exit_phase_final_ = 0;
    std::uint64_t exit_phase_digest_ = 1469598103934665603ULL;
    // The v4 admission fold uses global event counts. Its retired prefix is
    // the restart point; the window may still change within a command/bar.
    // Folding at each script-bar end keeps recording-off runs bounded too.
    // admission_events_last_ validates the boundary without indexing a row
    // below the journal's retired prefix.
    mutable std::size_t admission_events_folded_ = 0;
    mutable std::uint64_t admission_events_last_ = 0;
    mutable std::uint64_t admission_events_digest_ = 1469598103934665603ULL;
    // A short's lagged follow-up (MarginScheduleSwitches::
    // lagged_short_follow_up) owed at a point of a script bar's path, booked
    // there ahead of that point's own check: the script bar, the point (0
    // its open, 1 and 2 its extremes in path order, 3 its close) and the
    // units. A process_orders_on_close close owes the next bar's open.
    std::int64_t owed_follow_up_bar_ = std::numeric_limits<std::int64_t>::min();
    std::int32_t owed_follow_up_point_ = -1;
    double owed_follow_up_units_ = 0.0;
    // A qualifying full-margin long keeps the tick checkpoint policy
    // through the position. The cursor avoids checking its opening
    // twice; a single re-check after a sale owes units to the next waypoint,
    // including the next open after a close. Cleared at flat or reversal.
    bool long_tick_margin_active_ = false;
    std::int64_t long_tick_margin_bar_ = std::numeric_limits<std::int64_t>::min();
    std::int32_t long_tick_margin_point_ = -1;
    double long_tick_margin_owed_units_ = 0.0;
    // A margin call booked at a close after the script (the close's own
    // check or a follow-up owed there): the script bar, the book the script
    // saw and the units called. A reversal the script placed there keeps the
    // close quantity it saw (MarginScheduleSwitches::frozen_reversal_close).
    std::int64_t close_call_after_script_bar_ = std::numeric_limits<std::int64_t>::min();
    double close_call_after_script_book_ = 0.0;
    double close_call_after_script_units_ = 0.0;
    // The opening checkpoint a market entry opening the book at an open owes
    // once the exit legs it released, marketable at that open, have filled
    // there, on the book they leave (MarginOpeningSwitches::
    // open_marketable_exit_first): the script bar, the entry's request and id
    // and its fill.
    std::int64_t open_exit_first_bar_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t open_exit_first_origin_ = 0;
    SourceId open_exit_first_id_{};
    double open_exit_first_fill_ = 0.0;
    // @source-state end
    // Derived, bounded lookup of immutable run-local handles. No live
    // payload, negative lookup or iterator is retained; eviction changes
    // only lookup work. Admission still precedes every close-owner lookup.
    struct CohortHandleCacheEntry {
        SourceId id;
        native_order::CohortHandle handle{};
    };
    // Diagnostic work counter: written from const methods, never read by a
    // decision, deliberately outside source state and the broker hash.
    mutable PendingScanWork pending_scan_work_{};
    // Derived decision cache, maintained from CohortFacts::opened pushes,
    // erases and whole-vector clears, asserted against those hashed vectors
    // in non-Release builds and checked by the fixture oracle in Release.
    std::size_t cohort_opened_slot_count_ = 0;
    bool fixture_verify_source_entry_slots_ = false;
    bool fixture_bracket_remove_precheck_ = true;
    // Set while an open's calls that TradingView does not repeat at one
    // price book (run_close_sized_open_calls, open_call_owing_follow_up); the
    // requests submitted meanwhile are listed in unrepeated_margin_calls_
    // until their on_applied, dispatched after the open's hook returns, reads
    // them there (recheck_at_fill). Not state: the flag is set and cleared
    // within one call, and the list lives within one driver point -- every
    // listed request is applied at the open that placed it, and each
    // on_bar_open empties it.
    bool open_call_sequence_ = false;
    std::vector<std::uint64_t> unrepeated_margin_calls_;
    // Install-time magnifier fact from NativeBeginArgs. Scheduler already
    // folds retained_.bar_magnifier; this copy is the host-kind-free query
    // for qualify_short_seed_plan.
    bool bar_magnifier_ = false;
    // The bound host's PineStrategyHost view (pine_view_of),
    // kept with the host it was taken from. It was a thread_local memo, and a
    // strategy module is dlopen'd, where every thread_local read is a dynamic
    // TLS lookup. Not state: a function of host_.
    mutable const NativeStrategyHost* pine_view_host_ = nullptr;
    mutable PineStrategyHost* pine_view_ = nullptr;
    PineStrategyHost* pine_view_of(NativeStrategyHost* host) const noexcept;
    // erase_retired_rows()'s working sets, kept so that a bar
    // that erases nothing allocates nothing once they have grown (a quiet bar
    // must not allocate: tests/test_adapter_quiet_bar.cpp). Not state: every
    // sweep empties the working sets first; only the derived memos described
    // below survive a sweep.
    struct RetiredRowScratch {
        std::vector<std::uint64_t> roots;
        std::vector<std::uint64_t> askable_origins;
        std::vector<std::uint64_t> live_groups;
        std::vector<std::int32_t> source_bars;
        std::vector<std::pair<std::uint64_t, const PlacementSnapshot*>> candidates;
        std::vector<std::uint64_t> candidate_names;
        std::vector<std::uint64_t> first_reissues;
        std::vector<const PlacementSnapshot*> origin_pins; // Rebuilt each sweep; not state.
        std::vector<std::uint64_t> doomed;
        // K1 legs that supersession can release (incarnation,
        // row, read-through high water, released flag); released incarnations sorted.
        struct HeldLeg {
            std::uint64_t incarnation = 0;
            const PlacementSnapshot* row = nullptr;
            std::uint64_t read_through = 0;
            bool released = false;
        };
        std::vector<HeldLeg> held;
        std::vector<std::uint64_t> released;
        // A memo that survives sweeps (clear() keeps it; a run begin empties
        // it): per leg held at the last test, the table's high water it was
        // found unsuperseded through. It answers what reading every row would:
        // the fields the test reads never change once a row is placed, and a
        // row that could supersede the leg is newer than every row it covers.
        std::vector<std::pair<std::uint64_t, std::uint64_t>> unsuperseded;
        // K3's exact first-reissue lookup over immutable identity/age/stop
        // fields. New candidates read all rows; unresolved old candidates
        // read only rows above reissue_high_water. A pinned first witness
        // needs no more reads. A run begin clears this derived memo.
        std::uint64_t reissue_high_water = 0;
        std::int64_t reissue_cycle = -1;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> reissues;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> next_reissues;
        std::vector<std::size_t> new_candidates;
        std::vector<std::size_t> known_candidates;
        std::vector<std::size_t> unresolved_candidates;
        // Anchored legs may be remembered after newer incarnations. They
        // are new peers too, even below the high water. Kept until a K3
        // pass consumes them (quiet-bar returns must not discard them).
        std::vector<std::uint64_t> adopted_reissues;
        // release_closed_cohort_origins()'s working sets --
        // the chain roots of the working requests, the openings of the open
        // lots and those no roster holds as a root, the origins leaving a
        // roster (cohort, incarnation), and the handle a lot is looked up by
        // (its run identity copied only when it changes) -- and whether a
        // receipt read has seen a command other than Accepted since its last
        // pass (a memo: fresh working roots release nothing; begin sets it).
        std::vector<std::uint64_t> working_roots;
        std::vector<std::uint64_t> lot_openings;
        std::vector<std::uint64_t> successor_lots;
        std::vector<std::pair<native_order::CohortHandle, std::uint64_t>> released_origins;
        native_order::RequestHandle lot_probe{};
        bool roster_pass_due = true;
        // Derived live-family counts stay in step with placements and live handles
        // at their shared writer; they add no lifecycle or hash state. Contiguous
        // Entry..Risk slots count families; extra slots count unpriced Order rows
        // and rows eligible for dynamic-exit or capture policy.
        static constexpr std::size_t family_count =
            static_cast<std::size_t>(PineOrderFamily::Risk) + 1;
        static constexpr std::size_t market_order_slot = family_count;
        static constexpr std::size_t exit_policy_slot = family_count + 1;
        std::size_t live_families[family_count + 2]{};
        // True certifies the existing retire_origin_prefixes early return:
        // each nonempty front has a placement. Only placement erasure can
        // falsify it; a new origin is appended after remember().
        bool origin_fronts_pinned = true;
        void clear() noexcept {
            roots.clear();
            askable_origins.clear();
            live_groups.clear();
            source_bars.clear();
            candidates.clear();
            candidate_names.clear();
            first_reissues.clear();
            origin_pins.clear();
            doomed.clear();
            held.clear();
            released.clear();
            next_reissues.clear();
            new_candidates.clear();
            known_candidates.clear();
            unresolved_candidates.clear();
        }
    };
    RetiredRowScratch retired_row_scratch_;
    void remember_live(const native_order::RequestHandle&, PlacementSnapshot&&);
    void forget_live(const native_order::RequestHandle&) noexcept;
    void requeue_live(const native_order::RequestHandle&);
    // After a source evaluation, queue this bar's same-side limits by level,
    // least marketable first, for a shared fill at the next open (#1366).
    void order_same_bar_limit_levels();
    void clear_live() noexcept;
    void erase_placement(std::uint64_t);
    void count_live(const PlacementSnapshot&, bool adding) noexcept;
    void assert_live_counts() const noexcept;
    bool has_live_family(PineOrderFamily) const noexcept;
    bool has_live_exit_policy() const noexcept;
    bool has_live_trail_policy() const noexcept;
    // The configuration's part of the margin and admission scopes, which the
    // per-bar path asks several times a bar: each a conjunction of reads of
    // config_ and staged_ alone, formed again whenever either is set
    // (set_configuration, set_staged_configuration), the only way either
    // changes. Not state: a function of config_ and staged_. A run outside a
    // scope answers it here without the call; inside, the scope's own tests
    // run as before.
    struct StagedScopeFacts {
        bool positive_grid = false;     // a lot step above 0
        bool unit_grid = false;         // a lot step in (0, 1]
        bool unit_point_money = false;  // point value 1, no FX series
        bool unit_money = false;        // and an account FX rate of 1
        bool mintick = false;           // a finite positive mintick
    };
    StagedScopeFacts staged_scopes_{};
    bool lot_grid_pinned_ = false;          // pinned_lot_grid()
    bool gain_loss_configured_ = false;     // gain_loss_regime()'s configuration
    bool slipped_long_configured_ = false;  // slipped_long_margin_scope()'s
    bool unified_configured_ = false;       // unified_admission_scope()'s
    bool ledger_records_configured_ = false;  // the pyramiding records'
    bool pooc_fee_configured_ = false;      // pooc_fee_units()'s
    void refresh_configuration_scopes(const PineStrategyConfig& config) noexcept;
    bool bind_bracket_to_market_turn();
    void release_market_turn_brackets(const NativeDecisionContext&);
    void order_same_point_entries(); // Queue entries in order at their shared fill point.
    void note_full_close_exit_cancel(const std::vector<std::pair<std::uint64_t, std::uint64_t>>&);
    std::uint64_t reopen_after_full_close(native_order::RequestHandle, const SourceId&, bool) const;
    void order_same_cycle_opposite_market_entries();
    bool same_cycle_opposite_market_read_shape(
        const NativePhysicalPosition& base_pos, int cycle_bar, std::int64_t cycle_open_ms,
        bool candidates_unit_qty, const std::vector<NativeWorkingRequest>& live_requests,
        std::size_t long_count, std::size_t short_count, bool turn_called_before_reopen) const;
    double pending_opposite_market_units(bool is_long, std::int64_t script_open_ms, const SourceId& id) const;
    bool full_close_reopen_terms(const PlacementSnapshot&, const NativeExecutionTermsFacts&,
                                 native_order::ExecutionTerms&) const;
    bool same_point_pair_scope() const;
    bool same_point_two_leg_book(const SourceId& id, std::int64_t script_open_ms) const;
    bool same_point_pair_fill_follows(const PlacementSnapshot& filled,
                                      const native_order::RequestHandle& filled_handle,
                                      double price) const;
    // A flat market-and-priced pair at a process_orders_on_close close.
    bool fill_pooc_close_pair(double raw_close, const NativeDecisionContext& context);
    void finish_admission_bar();
    void on_bar_close_policy(const Bar&, const NativeDecisionContext&);
    void fold_admission_events() const;
    std::uint64_t checked_live_key(const SourceId&) const;
    detail::LiveSourceHandle live_source_value(native_order::RequestHandle, const SourceId&) const;
    void cancel_reversal_exit_owners(const std::vector<SourceId>& preserved,
                                    detail::ExitScratchRows<SourceId>& selection);
    // Diagnostic only; never folded into continuation state.
    mutable std::uint64_t projected_raw_pending_calls_ = 0;
    // A disposable projection of current raw positions, never row pointers.
    // Mutable placement borrows and every queue writer invalidate its inputs.
    std::uint64_t pending_projection_version_ = 0;
    mutable std::uint64_t projected_pending_version_ = 0;
    mutable std::uint64_t projected_placement_version_ = 0;
    mutable bool projected_pending_valid_ = false;
    mutable std::vector<int> projected_pending_indexes_;
    mutable std::vector<int> projected_pending_next_;
    bool ensure_projected_pending_index() const;
    int projected_pending_next(int index) const noexcept;
    int projected_raw_pending_next(int raw) const noexcept;
    int projected_level_resolved(const PlacementSnapshot&) const noexcept;
    // Bump the version before mutation. Do not keep the returned reference
    // across another pending_write of the same container.
    template<class Row> Row& pending_write(Row& row) noexcept {
        refresh_pending_view();
        return row;
    }
    static int scan_projected_pending_size(const PineExecutionAdapter&) noexcept;
    static bool scan_projected_pending_at(
        const PineExecutionAdapter&, int index, const PlacementSnapshot*&,
        native_order::RequestHandle&, int* raw_index = nullptr) noexcept;

public:
    // Cumulative physical work, reset at run begin. No decision or state fold
    // reads these integers. Population snapshots are explicit diagnostics.
    struct RetirementWork {
        std::uint64_t placement_sweeps = 0, prefix_sweeps = 0;
        std::uint64_t row_visits = 0, pin_rows = 0, gate_rows = 0;
        std::uint64_t candidate_rows = 0, final_rows = 0;
        std::uint64_t pin_comparisons = 0, peer_visits = 0, held_comparisons = 0;
        std::uint64_t k3_pairs = 0, root_visits = 0, family_visits = 0;
        std::uint64_t cohort_rows = 0, certificate_rows = 0, fronts_tested = 0;
        std::uint64_t missing_fronts = 0, missing_fronts_pinned = 0;
        std::uint64_t rows_erased = 0, origins_retired = 0;
        // Slots include empty dense-window slots, as well as returned old rows.
        // Backing counts are restored/spilled cohort records, not page I/O.
        std::uint64_t placement_slots = 0, backing_rows_restored = 0;
        std::uint64_t backing_rows_spilled = 0, spill_rows_visited = 0;
        // Debug repeats the sweep independently of the decision-path counts.
        std::uint64_t validation_sweeps = 0, validation_row_visits = 0;
    };
    struct RetirementPopulation {
        std::uint64_t m = 0, R = 0, C = 0;
        std::uint64_t live = 0, pending = 0, owners = 0, opened = 0, retired_exit_rows = 0;
    };
    const RetirementWork& retirement_work() const noexcept { return retirement_work_; }
    // Explicit observation only: visits placements to classify nonlive exits.
    RetirementPopulation retirement_population() const;

private:
    RetirementWork retirement_work_{};
    struct RetirementObservation {
        PineExecutionAdapter& adapter;
        RetirementWork& work;
        std::uint64_t slots, restored, spilled, spill_visits;
        explicit RetirementObservation(PineExecutionAdapter& owner) noexcept
            : RetirementObservation(owner, owner.retirement_work_) {}
        RetirementObservation(PineExecutionAdapter& owner, RetirementWork& destination) noexcept
            : adapter(owner), work(destination), slots(owner.placement_.visited_slots()),
              restored(owner.cohorts_by_id_.work_counters().rows_restored),
              spilled(owner.cohorts_by_id_.work_counters().rows_spilled),
              spill_visits(owner.cohorts_by_id_.work_counters().rows_visited_by_spill) {}
        ~RetirementObservation() {
            const auto& backing = adapter.cohorts_by_id_.work_counters();
            work.placement_slots += adapter.placement_.visited_slots() - slots;
            work.backing_rows_restored += backing.rows_restored - restored;
            work.backing_rows_spilled += backing.rows_spilled - spilled;
            work.spill_rows_visited += backing.rows_visited_by_spill - spill_visits;
        }
    };
    // Exact current references, never a digest or a historical placement copy.
    // These sets and the certificate are derived scratch, outside source state.
    struct RetirementInputs {
        std::vector<std::uint64_t> roots, askable, groups, marks;
        std::vector<std::int32_t> bar_numbers;
        bool operator==(const RetirementInputs& other) const noexcept {
            return roots == other.roots && askable == other.askable
                && groups == other.groups && marks == other.marks && bar_numbers == other.bar_numbers;
        }
    };
    struct RetirementGate {
        RetirementInputs saved, current;
        bool certified = false;
        std::int64_t cycle = -1, interval = -1;
        std::int64_t broker_open = std::numeric_limits<std::int64_t>::min();
        std::int64_t interval_expiry = std::numeric_limits<std::int64_t>::max();
        std::int64_t broker_expiry = std::numeric_limits<std::int64_t>::max();
    };
    RetirementGate retirement_gate_;
    // Append derived cache storage so existing member offsets remain stable.
    mutable std::array<CohortHandleCacheEntry, 8> cohort_handle_cache_{};
    mutable std::size_t cohort_handle_cache_next_ = 0;
    // The lot of a qualifying full-margin long as its script bar opened (or
    // as its own fill opened it there): the bar, the lot's opening request,
    // its units and the extremes the kernel had sampled for it by then. The
    // long-tick walk books the calls of a bar's intrabar waypoints from that
    // bar's calculation, after the kernel has walked the whole path, when the
    // lot has also sampled the prices printed after the call; the closing row
    // is booked from these and the path up to its own waypoint instead
    // (submit_long_tick_margin_units). Not state: read only by a call of the
    // bar and lot it names, so it is dead at every bar boundary. Appended so
    // existing member offsets remain stable.
    struct LongTickOpenLot {
        std::int64_t bar = std::numeric_limits<std::int64_t>::min();
        std::uint64_t incarnation = 0;
        double units = 0.0;
        double favorable = 0.0;
        double adverse = 0.0;
        // The lot's never re-expressed copy of the same extremes
        // (PyramidEntry::sampled_max_runup and sampled_max_drawdown); NaN while
        // the lot carries none, which means the copy equals the pair above.
        double sampled_favorable = std::numeric_limits<double>::quiet_NaN();
        double sampled_adverse = std::numeric_limits<double>::quiet_NaN();
    };
    LongTickOpenLot long_tick_open_lot_{};
    void note_long_tick_open_lot(const Bar&);
    bool submit_long_tick_margin_units(const Bar&, const double* path, int point, double mark,
                                       const NativeDecisionContext&, double units);
    void invalidate_retirement() noexcept { retirement_gate_.certified = false; }
    bool capture_retirement_inputs(RetirementInputs&) const;
    void observe_retirement_expiry(const PlacementSnapshot&, std::int64_t interval) noexcept;
    void sweep_retired_rows(const NativeDecisionContext&, RetirementWork&);
    void finish_retirement_phases();
    bool open_lots_include_raw_order() const;
    bool closed_lot_exit_cancelled_this_bar(std::int64_t script_bar, int bar_index,
                                            double held,
                                            const SourceId* cancelled_id = nullptr) const;
    bool another_child_fills_on_leg(const PlacementSnapshot&, const native_order::ExecutionAppliedEvent&,
                                    const NativeDecisionContext&, bool closing_long) const;
    // Whether a default percent-of-equity long stop entry that fills at the
    // level it was sized at passes the price-scale fill check
    // (unified_fill_admits), though its cost exceeds the binary equity by the
    // rounding of its ten-digit sizing money: validate_precommit's true-flat
    // gap check then does not refuse it (engine issue 1031). Appended like
    // the declarations above; no state.
    bool level_sized_stop_fill_admits(const PlacementSnapshot&, const NativePrecommitView&) const;
#ifndef NDEBUG
    std::array<std::uint64_t, 3> retirement_validation_state() const;
#endif
    // Whether a margin call of the refusal's bar and position was booked before it; no state.
    bool margin_call_came_first(const native_order::MatchRejectedEvent& event) const;
};

namespace detail {
// The TradingView margin-call schedule rules pinned on the tapes under
// tests/fixtures/margin_call_rules (short-cutoff-gate) and
// tests/fixtures/margin_schedule_rules, one switch each so a regression
// bisects per rule; all on, only tests change one. Process-wide, read by every
// adapter; not installed API and no strategy input reaches it.
struct MarginScheduleSwitches {
    // A short's call of X units found at mark p is taken only where it
    // restores the book at its own slipped print p': X p' m > Q p' m - E(p).
    bool short_call_gate = true;
    // A carried process_orders_on_close short is checked at every point of
    // its bar's path before the script: the open, both extremes, the close.
    // Ablate it together with close_call_follow_up_at_open: each corrects its
    // own bars, and with one off the other's equity error can flip a later
    // one-lot boundary (a third-party NYSE:F 15 strategy: 144 exact rows with this on and
    // the follow-up off, 169 with both off, 177 with both on).
    bool short_path_points = true;
    // After a short's call TradingView checks the book again at the call's
    // fill with the called units out of it but their P&L unbooked, lot by
    // lot, first in first out, and calls the last still-short check's
    // lot-floored restore four times at the bar's next path point.
    bool lagged_short_follow_up = true;
    // A deficit the open's check found and vetoed stays pending: the first
    // path point whose segment touches a resting exit is checked before that
    // exit, and after a call there the exit fills at that point.
    bool pending_veto_first = true;
    // A reversal or close the script placed at a close where a margin call
    // is booked after it keeps the close quantity the script saw.
    bool frozen_reversal_close = true;
    // A same-side add at full margin is judged as the whole book at the
    // tick-built signal close against the fee-charged equity there.
    bool add_signal_close = true;
    // A long's lagged follow-up on whole-share lot grids too.
    bool whole_share_lagged_follow_up = true;
    // The money of a commission-free long's one-unit call after a trade
    // history: initial capital plus the G + L sums.
    bool long_call_gain_loss = true;
    // A process_orders_on_close short's call sized at the previous close and
    // executed at the open is followed at that open, at the call's own fill.
    bool close_call_follow_up_at_open = true;
    // A process_orders_on_close short's lagged follow-up owed to its bar's
    // close is booked after the script, ahead of the fills of the orders the
    // script placed there, which keep the sizes they were placed with: a
    // strategy.close(id) or close_all() opens the excess on the other side as
    // its own lot, a reversal entry's excess joins the entry's lot.
    bool close_follow_up_after_script = true;
};
MarginScheduleSwitches& margin_schedule_switches() noexcept;

// The opening-call rules pinned on the tapes under
// tests/fixtures/margin_open_rules: the call a full-margin
// process_orders_on_close position takes at the open after the close fill
// that opened it, the open's check after an add filled there, the fill-time
// admission of an explicit quantity at the open and the refined lagged
// follow-up. One switch each so a regression bisects per rule; all on, only
// tests change one. Process-wide; not installed API and no strategy input
// reaches it.
struct MarginOpeningSwitches {
    // The call is sized at the source close c': money and unit margin at c',
    // a long's as a short's.
    bool close_sized_long_call = true;
    // Its one-unit band and the short gate are priced at the call's own
    // print, the open's tick moved by the exit side's slippage.
    bool close_call_gate_at_print = true;
    // After it the open checks the booked book at its own mark, gated at the
    // same print; short there with nothing booked, the sequence ends.
    bool booked_open_recheck = true;
    // Then the lagged follow-up of the last call, at that print; a short's
    // booked re-check owes it to the first extreme instead.
    bool open_print_follow_up = true;
    // A leveraged book's open check runs after the market adds filling at
    // that open, on the book holding them and their entry fees.
    bool open_check_after_add_fill = true;
    // An explicit-quantity market entry from flat filling at the open is
    // dropped where sig10(sig10(E) / Q m) is below the slipped open tick.
    bool open_fill_admission = true;
    // The lagged follow-up, with its one-unit fallback, on whole-share books.
    bool whole_share_lagged_short = true;
    // A follow-up that books leaves its own follow-up for the next point.
    bool chained_follow_up = true;
    // An owed follow-up is dropped at a point whose own check is short.
    // In the opening-call scope the open's own call, and a short's booked
    // re-check, owe their follow-up to the bar's first extreme.
    bool short_point_drops_owed = true;
    // The schedule on a book of several lots the close's fills opened: the
    // call sized at the close on the whole book, taken first in first out,
    // and its follow-up checked lot by lot over the lots it took.
    bool lot_by_lot_open_follow_up = true;
    // A market entry opening the book from flat at a bar's open (one entry,
    // neither process_orders_on_close nor calc_on_order_fills) is checked
    // there after the exit legs it released -- its own, and a strategy.exit
    // without from_entry placed while flat after the entry -- already
    // marketable at that open, have filled, on the book they leave, a long's
    // as a short's; a leg the bar reaches only after the open fills after the
    // check's call. Off, and for every other fill or leg: a short's check
    // gives way to any leg the bar touches.
    bool open_marketable_exit_first = true;
    // A strategy.exit without from_entry called while flat with no entry
    // order of any id working (not calc_on_order_fills) is void: the opening
    // check of the market entry placed after it is taken as with no exit,
    // and that entry's fill withdraws its legs, which never fill. Where a
    // stop or limit entry fills first the legs keep their former course.
    bool void_flat_global_exit = true;
};
MarginOpeningSwitches& margin_opening_switches() noexcept;
} // namespace detail

} // namespace pineforge::source
