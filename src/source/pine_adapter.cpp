#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_input_domain.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <orders/sizes.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/quantity_intent.hpp>
#include "order_link_run.hpp"
#include "pine_cohort_exposure.hpp"
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../engine_internal.hpp"
#include "../engine_value_invalid.hpp"
#include "../native_calendar_memo.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_feed_period.hpp"
#include "../session_grid_policy.hpp"
#include "../timezone.hpp"
#include "pine_host_reads.hpp"
#include "pine_quiet_bar.hpp"
#include "pine_run_failure.hpp"
#include "command_scratch_run.hpp"
#include "pine_command_scratch_production.hpp"
#include "../command_scratch_cache.hpp"
#include "exit_scratch_versions_production.hpp"
#include "pine_position_tail.hpp"
#include "pine_position_tail_binding.hpp"
#include "pine_position_tail_summary.hpp"
#include "pine_source_key_test.hpp"
// Only an adapter TU using the existing observation seam selects the
// counting instantiations. Normal builds select the empty diagnostic tag.
#ifndef PINEFORGE_POSITION_TAIL_DIAGNOSTICS
#ifdef PINEFORGE_POSITION_TAIL_OBSERVE
#define PINEFORGE_POSITION_TAIL_DIAGNOSTICS \
    ::pineforge::source::detail::PositionTailDiagnostics
#else
#define PINEFORGE_POSITION_TAIL_DIAGNOSTICS \
    ::pineforge::source::detail::PositionTailNoDiagnostics
#endif
#endif

// Compile-time observation only, as for the position-tail seam above. No
// environment variable, strategy input or test population selects a path.
// Overrides observe lookup work only; the default has no storage or I/O.
#ifndef PINEFORGE_LOOKUP_INDEX_WORK
#define PINEFORGE_LOOKUP_INDEX_WORK(site, owner, run, count) ((void)0)
#endif

#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <typeinfo>
#include <utility>

namespace pineforge::source {

bool PineExecutionAdapter::modeled_input() const {
    if (input_scheduler_ && input_scheduler_->input_is_observed_ticks()) {
        return false;
    }
    // The scheduler's other input is a confirmed bar. A close callback
    // identifies the calculation, not the input that supplied its price.
    const auto* point = host_ ? detail::callback_point(*host_) : nullptr;
    return input_scheduler_ != nullptr
        || (point && modeled_pine_input(point->decision.coordinate.provenance));
}

namespace {

void throw_named_refusal(const NativeRunSpec&, NativeRunSpecValidation);
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

using detail::ExitCommentOwner;
using detail::PineExitCommentDefinition;
using CommentLookup = detail::ExitCommentKey<std::string_view>;
CommentLookup comment_key(ExitCommentOwner owner, const SourceId& id, const SourceId& entry) {
    return {owner, id, entry, PineOrderFamily::Entry, 0, 0, 0};
}
CommentLookup comment_key(const PlacementSnapshot& row) {
    return {ExitCommentOwner::Placement, row.source_id, row.from_entry, row.family,
            row.command_sequence, row.command_ordinal, row.command_ordinal ? row.source_sequence : 0};
}



template<class Visit> void visit_bound_openings(const native_order::BindOpenings&, const Visit&);

native_order::CloseOrder lot_close_order(const PineStrategyConfig& config) noexcept {
    return config.close_entries_rule_any ? native_order::CloseOrder::OwnFirst
                                        : native_order::CloseOrder::OldestFirst;
}

bool finite_positive(double value) noexcept {
    return std::isfinite(value) && value > 0.0;
}


std::uint64_t fnv_append(std::uint64_t value, const void* bytes, std::size_t size) noexcept {
    const auto* p = static_cast<const unsigned char*>(bytes);
    for (std::size_t i = 0; i < size; ++i) {
        value ^= p[i];
        value *= 1099511628211ULL;
    }
    return value;
}

std::uint64_t fnv_string(std::string_view value) noexcept {
    return fnv_append(1469598103934665603ULL, value.data(), value.size());
}

void copy_pending_string(std::string_view value, char* out, std::uint8_t* truncated,
                         std::uint64_t* hash) noexcept {
    *hash = fnv_string(value);
    const std::size_t size = std::min<std::size_t>(value.size(), 63U);
    if (size != 0) std::memcpy(out, value.data(), size);
    out[size] = '\0';
    *truncated = value.size() > size ? 1U : 0U;
}

void copy_pending_prefixed_string(std::string_view prefix, std::string_view value,
                                  char* out, std::uint8_t* truncated,
                                  std::uint64_t* hash) noexcept {
    // The public mirror is callable with allocation disabled. Hash and copy
    // the synthetic close prefix in-place instead of materializing a string.
    std::uint64_t digest = fnv_append(
        1469598103934665603ULL, prefix.data(), prefix.size());
    *hash = fnv_append(digest, value.data(), value.size());
    const std::size_t total = prefix.size() + value.size();
    const std::size_t prefix_size = std::min<std::size_t>(prefix.size(), 63U);
    if (prefix_size != 0) std::memcpy(out, prefix.data(), prefix_size);
    const std::size_t value_size = std::min<std::size_t>(
        value.size(), 63U - prefix_size);
    if (value_size != 0)
        std::memcpy(out + prefix_size, value.data(), value_size);
    out[prefix_size + value_size] = '\0';
    *truncated = total > prefix_size + value_size ? 1U : 0U;
}

int mirror_order_type(PineOrderFamily family) noexcept {
    switch (family) {
    case PineOrderFamily::Entry: return 1;
    case PineOrderFamily::Order: return 3;
    case PineOrderFamily::Close:
    case PineOrderFamily::CloseAll:
    case PineOrderFamily::ExitLimit:
    case PineOrderFamily::ExitStop:
    case PineOrderFamily::ExitTrail: return 2;
    case PineOrderFamily::Margin:
    case PineOrderFamily::Risk: return 0;
    }
    return 0;
}

[[maybe_unused]] std::uint64_t source_key(const SourceId& left, const SourceId& right) noexcept {
    std::uint64_t value = fnv_string(left);
    const char separator = '\0';
    value = fnv_append(value, &separator, sizeof(separator));
    return detail::source_key_test_mask(fnv_append(value, right.data(), right.size()));
}

double nearest_tick(double value, double tick) noexcept {
    return order_action::nearest_tick(value, tick, 0.0).mark;
}

NativeFeeKind fee_kind_for(int commission_type) noexcept {
    switch (static_cast<CommissionType>(commission_type)) {
    case CommissionType::CASH_PER_CONTRACT: return NativeFeeKind::CashPerUnit;
    case CommissionType::CASH_PER_ORDER: return NativeFeeKind::CashPerExecution;
    case CommissionType::PERCENT: return NativeFeeKind::Percent;
    }
    // The two enums cover the same three values. Leave an unknown value
    // for the run spec's fee-kind validation.
    // Derived from the general path (no special case); no TradingView reading; internal: no visible output
    return static_cast<NativeFeeKind>(commission_type);
}


} // namespace

#if PINEFORGE_PINE_QUIET_BAR_PROBE
namespace detail {
QuietBarCounts& quiet_bar_counts() noexcept {
    static QuietBarCounts counts;
    return counts;
}
}  // namespace detail
#endif

PineExecutionAdapter::PineExecutionAdapter() {
    pending_view_.owner_ = this;
}

PineExecutionAdapter::PineExecutionAdapter(NativeStrategyHost& host)
    : PineExecutionAdapter() {
    bind(host);
}

namespace detail {
namespace {
// Share the production attached-arena/disk selection and per-run I/O policy.
struct ExitScratchStorage {
    // Fixed geometry, independent of bars, handles and text widths.
    static constexpr std::size_t page_size = 512;
    ::pineforge::detail::StoreLease lease;
    std::unique_ptr<pineforge::detail::ScratchBacking> backing;
    CommandScratchStore store;

    ExitScratchStorage(ScratchKeyOrder order, CacheCapacity capacity)
        : backing(make_command_scratch_backing(page_size, capacity.reserve_lines(
              lease, ::pineforge::detail::Store::projection, page_size))),
          store{{2, page_size, 1, 1, order,
                 pineforge::detail::ScratchOpenMode::create_empty}, backing.get()} {
        exit_scratch_check(store.status(), store);
    }
};

struct ExitScratchRun {
    ExitScratchStorage scratch;
    ExitScratchContext context;
    ExitScratchVersionsProduction versions;

    ExitScratchRun(const native_order::RunIdentity& run, CacheCapacity capacity,
                   const CacheDefaults::LinkWindows& policy)
        : scratch(exit_scratch_key_order(), capacity),
          context{scratch.store, run}, versions(scratch.store, policy) {
        context.versions = &versions;
    }
};

std::shared_ptr<ExitScratchContext> make_exit_scratch(
        const native_order::RunIdentity& identity, CacheCapacity capacity,
        const CacheDefaults::LinkWindows& policy) {
    auto run = std::make_shared<ExitScratchRun>(identity, capacity, policy);
    return {run, &run->context};
}
} // namespace

std::shared_ptr<ExitScratchContext> make_snapshot_scratch() {
    return make_exit_scratch({}, {}, {});
}

ExitScratchContext& exit_scratch(const PineExecutionAdapter& adapter) {
    if (!adapter.exit_scratch_) exit_scratch_failure(ScratchStatus::programming_error);
    return *adapter.exit_scratch_;
}
ExitScratchError::ExitScratchError(ScratchStatus status)
    : coded<std::logic_error>(
          status == ScratchStatus::io_error ? RunFailureCode::scratch_io_failed
              : RunFailureCode::engine_invariant,
          {},
          "exit scratch operation failed"),
      status_(status) {}

[[noreturn]] void exit_scratch_failure(ScratchStatus status) {
    throw ExitScratchError(status);
}
} // namespace detail

namespace {
PineExitCommentDefinition saved_comments(const detail::CommandScratchRun* run, CommentLookup key) {
    if (!run) return {};
    const auto& rows = run->exit_comments.rows;
    const auto it = rows.find(key);
    return it == rows.end() ? nullptr : it->second;
}

// The hash borrows these operands from the book for the duration of its fold.
using CommentFields = std::array<const std::string*, 4>;
CommentFields comment_fields(const detail::CommandScratchRun* run, CommentLookup key) {
    const auto notes = saved_comments(run, key);
    if (!notes) return {};
    return {&notes->common, notes->profit ? &*notes->profit : nullptr,
            notes->loss ? &*notes->loss : nullptr, notes->trailing ? &*notes->trailing : nullptr};
}
} // namespace

namespace detail {
CommentFields placement_comment_fields(const CommandScratchRun* run, const PlacementSnapshot& row) {
    return comment_fields(run, comment_key(row));
}
CommentFields relative_comment_fields(const CommandScratchRun* run, const SourceId& id, const SourceId& entry) {
    return comment_fields(run, comment_key(ExitCommentOwner::Relative, id, entry));
}
CommentFields per_entry_comment_fields(const CommandScratchRun* run, const SourceId& id, const SourceId& entry) {
    return comment_fields(run, comment_key(ExitCommentOwner::PerEntry, id, entry));
}
} // namespace detail

void PineExecutionAdapter::bind_exit_scratch(detail::ExitScratchContext& context) {
    detail::exit_scratch_check(context.store.status(), context.store);
    if (context.store.transaction_active())
        detail::exit_scratch_failure(detail::ScratchStatus::programming_error);
    if (exit_scratch_.get() == &context) return;
    exit_scratch_ = std::shared_ptr<detail::ExitScratchContext>(
        &context, [](detail::ExitScratchContext*) {});
}

void PineExecutionAdapter::bind(NativeStrategyHost& host) noexcept {
    if (position_tail_summary_)
        position_tail_summary_->invalidate(PositionTailGuard::Rebind,
                                           PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
    host_ = &host;
    exit_scratch_ = nullptr;
    pine_view_host_ = nullptr;
    const auto* pine_host = pine_view_of(host_);
    input_scheduler_ = pine_host ? &pine_host->scheduler_ : nullptr;
}

// The bound host's PineStrategyHost view: dynamic_cast's answer, taken once
// per host instead of at every call site (several a bar), and again at every
// bind and run begin. The handle-preserving reissue change: an adapter member; it was a thread_local
// memo (keyed by the host, its object and its dynamic type), and a strategy
// module is dlopen'd, where every thread_local read is a dynamic TLS lookup.
// The adapter is its host's own member, bound to it at construction, and a
// host's dynamic type is fixed once the adapter can be asked.
PineStrategyHost* PineExecutionAdapter::pine_view_of(NativeStrategyHost* host) const noexcept {
    if (host != pine_view_host_) {
        pine_view_host_ = host;
        pine_view_ = host ? dynamic_cast<PineStrategyHost*>(host) : nullptr;
    }
    return pine_view_;
}

namespace {
[[noreturn]] void refuse_unbound_adapter() {
    throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                  "Pine execution adapter is not bound to a native host");
}
}  // namespace

// The refusal is out of line so this check is a test and a load wherever it
// inlines (the per-pump state cache: the adapter reads its host through it at every read).
NativeStrategyHost& PineExecutionAdapter::require_host() const {
    if (!host_) refuse_unbound_adapter();
    return *host_;
}


// The host bookkeeping index cache: the indexes the adapter reads its retained bookkeeping
// through. The native consumer keeps them for the adapter (a by-value member
// of PineStrategyHost, whose layout is the generated script's ABI, holds no
// index itself), drops them at every run begin, and never reads them. They
// are derived from state the adapter retains and hashes, folded into nothing,
// and each lookup answers what the walk it replaces answers.
// The kind of the cache below (pine_host_reads.hpp, the per-pump state cache).
const char detail::kPineRunCacheKind = 0;

namespace {

class AdapterLookupIndex final : public detail::PineRunCache {
public:
    std::uint64_t answers = 0;

    // The lookup observer reads the sizes of these collections.
    std::vector<std::uint64_t> unbound;
    std::array<std::unordered_map<std::uint64_t, std::vector<std::uint64_t>>, 3> legs_by_origin;
    std::unordered_map<std::int32_t, std::vector<std::uint64_t>> immediate_closes_by_bar;

    // The UTC chart-day memo: chart_day_key's last day on a UTC chart -- the whole
    // seconds [day_lo, day_hi) of one floor day inside the civil arithmetic's
    // span, and the key they answer. That key is a function of the floor day
    // alone, so every second of the range answers it. Empty until the first
    // arithmetic read; never counted in `answers`.
    std::int64_t day_lo = 1;
    std::int64_t day_hi = 0;
    std::int64_t day_key = 0;

    std::uint64_t answered() const noexcept override { return answers; }

    void clear() noexcept {
        clear_rows();
        day_lo = 1;
        day_hi = 0;
        day_key = 0;
    }

    void clear_rows() noexcept {
        unbound.clear();
        for (auto& legs : legs_by_origin) legs.clear();
        immediate_closes_by_bar.clear();
    }

};


// The index `consumer` keeps for the adapter at `owner` in run `run`: the
// one it adopted in this run, else (when `create`) a fresh one, else null.
// Any other cache it holds (another adapter bound to the same host, an
// earlier run) is replaced, never read.
AdapterLookupIndex* adapter_lookup_index(IExecutionConsumer* consumer, const void* owner,
                                         std::uint64_t run, bool create = true) noexcept {
    if (!consumer) return nullptr;
    auto& native = as_native_consumer(*consumer);
    NativeHostCache* const cache = native.host_cache();
    auto* index = cache && cache->kind() == &detail::kPineRunCacheKind
        ? static_cast<AdapterLookupIndex*>(cache) : nullptr;
    if (index && index->owner == owner && index->run == run) return index;
    if (!create) return nullptr;
    try {
        auto fresh = std::make_unique<AdapterLookupIndex>();
        fresh->owner = owner;
        fresh->run = run;
        return static_cast<AdapterLookupIndex*>(native.adopt_host_cache(std::move(fresh)));
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

// A fresh index for the adapter at `owner` in run `run`, adopted by `native`,
// or null when it holds none. Out of line: the per-bar read below reaches it
// once a run.
[[gnu::noinline]] AdapterLookupIndex* adopt_lookup_index(NativeExecutionConsumer& native,
                                                         const void* owner,
                                                         std::uint64_t run) noexcept {
    try {
        auto fresh = std::make_unique<AdapterLookupIndex>();
        fresh->owner = owner;
        fresh->run = run;
        return static_cast<AdapterLookupIndex*>(native.adopt_host_cache(std::move(fresh)));
    } catch (...) {
        return nullptr;
    }
}

// The same index, reached for a read made on every bar (the UTC chart-day memo): the
// consumer straight off the host's engine slot (NativeExecutionConsumer::
// bound, which is what the host's own reads use) and the cache's exact type,
// instead of the host's Pine view and a dynamic_cast, which cost about what
// that read saves. AdapterLookupIndex is final, so the type test answers
// exactly what adapter_lookup_index's dynamic_cast does, and the index it
// finds or adopts is the one adapter_lookup_index answers for the same run.
AdapterLookupIndex* parked_lookup_index(NativeStrategyHost* host, const void* owner,
                                        std::uint64_t run) noexcept {
    if (host == nullptr) return nullptr;
    NativeExecutionConsumer* native = nullptr;
    try {
        native = &NativeExecutionConsumer::bound(*host);
    } catch (...) {
        return nullptr;
    }
    NativeHostCache* cache = native->host_cache();
    if (cache != nullptr && typeid(*cache) == typeid(AdapterLookupIndex)) {
        auto* index = static_cast<AdapterLookupIndex*>(cache);
        if (index->owner == owner && index->run == run) return index;
    }
    return adopt_lookup_index(*native, owner, run);
}

} // namespace

// The per-pump state cache (pine_host_reads.hpp): the running spec's facts the host reads
// every bar, taken once per run into the adapter's cache -- the P7 index, which
// the run's first lookup would otherwise create. Only a running spec is fixed
// for the run the cache belongs to.
void detail::take_run_facts(NativeExecutionConsumer& consumer,
                            const PineExecutionAdapter& adapter, std::uint64_t run) {
    if (!consumer.running()) return;
    if (auto* index = adapter_lookup_index(&consumer, &adapter, run))
        index->aggregates_input_bars = consumer.aggregates_input();
}

IExecutionConsumer* PineExecutionAdapter::bound_consumer() const noexcept {
    auto* pine = pine_view_of(host_);
    if (!pine) return nullptr;
    try {
        return &detail::run_consumer(*pine);
    } catch (...) {
        return nullptr;
    }
}

void PineExecutionAdapter::release_run_results() noexcept {
    history_coverage_.release();
    position_tail_spill_.reset();
    if (position_tail_summary_) position_tail_summary_->release_scratch();
}

void PineExecutionAdapter::reset_for_run() {
    trade_scratch_run_.reset();
    history_coverage_.clear();
    history_evaluation_ = 0;
    history_observations_digest_ = 1469598103934665603ULL;
    history_declared_pooc_ = history_declared_coof_ = false;
    position_tail_spill_.reset();
    const auto windows = host_ ? detail::run_consumer(*host_).link_windows() : CacheDefaults::LinkWindows{};
    position_tail_summary_ = std::make_shared<detail::AdapterPositionTailSummary>(windows);
    exit_scratch_ = nullptr;
    pine_view_host_ = nullptr;
    if (auto* index = adapter_lookup_index(bound_consumer(), this, run_counter_, false))
        index->clear();
    admission_journal.reset();
    pending_scan_work_ = {};
    pending_write(pending_bracket_legs_).clear();
    pending_write(pending_entries_).clear();
    delayed_market_orders_.clear();
    pending_write(pending_same_bar_commands_).clear();
    pending_write(source_shadow_pending_).clear();
    pending_same_bar_close_qty_ = 0.0;
    pending_relative_exits_.clear();
    anchored_relative_legs_.clear();
    anchored_relative_stats_ = {};
    anchored_cohort_sequence_ = 0;
    per_entry_exits_.clear();
    pending_write(pending_coof_requests_).clear();
    configure_pending(windows);
    pending_margin_revivals_.clear();
    for (auto& count : retired_row_scratch_.live_families) count = 0;
    first_open_newborns_.clear();
    dropped_close_count_ = 0;
    dropped_close_digest_ = 1469598103934665603ULL;
    open_entry_fees_.clear();
    trade_exit_phase_.clear();
    exit_phase_final_ = 0;
    exit_phase_digest_ = 1469598103934665603ULL;
    admission_events_folded_ = 0;
    admission_events_last_ = 0;
    admission_events_digest_ = 1469598103934665603ULL;
    current_debited_applied_ordinals_.clear();
    intraday_loss_relabel_ordinals_.clear();
    opening_exit_facts_.clear();
    last_applied_ordinal_ = 0;
    materializing_relative_ = false;
    next_sequential_group_ = 0;
    source_batch_mutated_ = false;
    coof_recalc_active_ = false;
    coof_first_open_ = false;
    coof_fill_forced_ = false;
    coof_market_entry_recalc_incarnation_ = 0;
    coof_market_entry_recalc_fill_seq_ = 0;
    coof_current_fill_seq_ = 0;
    coof_fill_cursor_t_ = kNaN;
    coof_fill_target_print_ = kNaN;
    coof_context_ = {};
    coof_script_bar_ = {};
    coof_script_bar_valid_ = false;
    pooc_close_basis_last_bar_ = std::numeric_limits<std::int64_t>::min();
    pooc_close_basis_count_ = 0;
    pooc_close_basis_digest_ = 1469598103934665603ULL;
    pooc_open_basis_ = 0.0;
    pooc_open_script_bar_ = std::numeric_limits<std::int64_t>::min();
    close_all_pending_script_bar_ = std::numeric_limits<std::int64_t>::min();
    last_fx_rate_ = kNaN;
    position_open_script_bar_ = std::numeric_limits<std::int64_t>::min();
    position_open_epoch_ = 0;
    position_open_bar_index_ = -1;
    position_open_phase_ = NativePathPhase::None;
    position_open_priced_ = false;
    last_margin_call_script_bar_ = std::numeric_limits<std::int64_t>::min();
    pooc_close_checkpoint_deferred_ms_ = std::numeric_limits<std::int64_t>::min();
    signal_close_mc_event_bar_ = -1;
    signal_close_mc_position_cycle_ = 0;
    signal_close_mc_entry_incarnation_ = 0;
    signal_close_mc_fill_seq_ = 0;
    signal_close_mc_before_qty_ = kNaN;
    signal_close_mc_remaining_qty_ = kNaN;
    last_margin_call_event_ordinal_ = 0;
    last_margin_call_entry_incarnation_ = 0;
    last_margin_call_position_cycle_ = 0;
    last_margin_call_at_script_close_ = false;
    last_margin_call_closed_units_ = 0.0;
    last_margin_call_remaining_units_ = 0.0;
    risk_coof_direct_script_bar_ = std::numeric_limits<std::int64_t>::min();
    cap_latest_fill_ = 0;
    day_ledger_ = {};
    risk_.observed_peak_equity = kNaN;
    risk_.observed_max_drawdown = 0.0;
    risk_.fill_peak_equity = kNaN;
    risk_.intraday_block_day = std::numeric_limits<std::int64_t>::min();
    policy_script_bar_ = {};
    policy_script_bar_valid_ = false;
    market_pyramid_adds_.clear();
    trail_state_at_open_.clear();
    carried_trail_retunes_.clear();
    stream_mode_ = false;
    short_seed_ = {};
    pending_short_seed_ = {};
    short_seed_long_candidate_ = {};
    last_bar_dual_entry_path_ = 0;
    last_bar_dual_entry_script_open_ms_ =
        std::numeric_limits<std::int64_t>::min();
    source_sequence_ = 0;
    command_ordinal_ = 0;
    projection_ = {};
    broker_open_epoch_ = 0;
    last_broker_open_ms_ = std::numeric_limits<std::int64_t>::min();
    source_command_sequence_ = 0;
    entry_attempt_bar_ = -1;
    entry_attempts_on_bar_ = 0;
    cap.reset_run();
    refresh_pending_view();
}



void PineExecutionAdapter::set_configuration(const PineStrategyConfig& config) noexcept {
    // With the gaps between the fields: follow_configuration() compares all bytes.
    static_assert(std::is_trivially_copyable_v<PineStrategyConfig>);
    std::memcpy(&config_, &config, sizeof config);
    history_declared_pooc_ = config.calc_on_every_history_tick && config.process_orders_on_close;
    history_declared_coof_ = config.calc_on_every_history_tick && config.calc_on_order_fills;
    if (config.calc_on_every_history_tick) {
        // Only the adapter normalizes these switches. The order walk gets
        // the declared values, just as it does at the start of a run.
        config_.process_orders_on_close = false;
        config_.calc_on_order_fills = false;
    }
    if (config.backtest_fill_limits_assumption < 0) {
        std::fprintf(stderr,
                     "pineforge: warning: backtest_fill_limits_assumption=%d clamped to 0\n",
                     config.backtest_fill_limits_assumption);
        config_.backtest_fill_limits_assumption = 0;
    }
    if (auto* pine = pine_view_of(host_)) pine->link_.run_->configure_calls(config);
}

void PineExecutionAdapter::follow_configuration(const PineStrategyConfig& config) noexcept {
    // Bytes, since a margin nobody declared is no number and equals nothing.
    const auto* pine = pine_view_of(host_);
    if (pine && pine->link_.run_->configured
        && std::memcmp(&config_, &config, sizeof config) == 0) return;
    set_configuration(config);
}

void PineExecutionAdapter::reset_projection() noexcept {
    projection_ = {};
    if (trade_scratch_run_) {
        trade_scratch_run_->claims_released_through = 0;
        trade_scratch_run_->reserved_orders.clear();
    }
}

void PineExecutionAdapter::begin_source_evaluation() noexcept {
    reset_projection();
    pending_same_bar_close_qty_ = 0.0;
    source_batch_mutated_ = false;
}

void PineExecutionAdapter::begin_history_evaluation(std::uint64_t ordinal) {
    if (ordinal == 0 || history_evaluation_ != 0)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "overlapping history executions");
    history_evaluation_ = ordinal;
}

void PineExecutionAdapter::end_history_evaluation() noexcept {
    // Expire statement order only. An accepted close, its ledger reservation
    // and a WaitForApplied dependency continue to belong to their handles.
    history_evaluation_ = 0;
    entry_attempt_bar_ = -1;
    entry_attempts_on_bar_ = 0;
    close_all_pending_script_bar_ = std::numeric_limits<std::int64_t>::min();
    begin_source_evaluation();
}


void PineExecutionAdapter::set_begin_mode(bool is_stream) noexcept {
    stream_mode_ = is_stream;
}

const char* instrument_feed_field_name(NativeRunSpecField field) noexcept {
    switch (field) {
    case NativeRunSpecField::InstrumentFeedInstrument: return "instrument_feed_instrument";
    case NativeRunSpecField::InstrumentFeedTimeframe: return "instrument_feed_timeframe";
    case NativeRunSpecField::InstrumentFeedBars: return "instrument_feed_bars";
    case NativeRunSpecField::InstrumentFeedClose: return "instrument_feed_close";
    case NativeRunSpecField::InstrumentFeedColumns: return "instrument_feed_columns";
    case NativeRunSpecField::SubscriptionInstrument: return "subscription_instrument";
    default: return nullptr;
    }
}

static RunFailureValue run_spec_field_failure(NativeRunSpecField field,
                                              const char*& name) noexcept {
    using F = NativeRunSpecField;
    const char* symbol = nullptr;
    const char* setting = nullptr;
    const char* option = nullptr;
    const char* feed = instrument_feed_field_name(field);
    switch (field) {
    case F::Ticker: symbol = "ticker"; break;
    case F::TickerId: symbol = "ticker_id"; break;
    case F::Type: symbol = "type"; break;
    case F::Currency: symbol = "currency"; break;
    case F::BaseCurrency: symbol = "base_currency"; break;
    case F::Description: symbol = "description"; break;
    case F::Country: symbol = "country"; break;
    case F::SessionCorrections: symbol = "session_corrections"; break;
    case F::SessionHolidays: symbol = "session_holidays"; break;
    case F::VolumeType: symbol = "volume_type"; break;
    case F::Timezone: symbol = "timezone"; break;
    case F::Session: symbol = "session"; break;
    case F::ChartTimezone: symbol = "chart_timezone"; break;
    case F::PointValue: symbol = "point_value"; break;
    case F::AccountFx: symbol = "account_fx"; break;
    case F::PriceTick: symbol = "price_tick"; break;
    case F::QuantityGrid:
        name = nullptr;
        return make_run_failure(RunFailureCode::lot_grid_rejected, {});
    case F::InitialCapital: setting = "initial_capital"; break;
    case F::SlippageTicks: setting = "slippage_ticks"; break;
    case F::FeeKind: setting = "fee_kind"; break;
    case F::FeeValue: setting = "fee_value"; break;
    case F::CloseExecution: setting = "close_execution"; break;
    case F::MaxAbsUnits: setting = "max_abs_units"; break;
    case F::MaxOpenLots: setting = "max_open_lots"; break;
    case F::AllowedOpenDirections: setting = "allowed_open_directions"; break;
    case F::InitialMarginFraction: setting = "initial_margin_fraction"; break;
    case F::PriceGrid: setting = "price_grid"; break;
    case F::GridRounding: setting = "grid_rounding"; break;
    case F::MarginModel: setting = "margin_model"; break;
    case F::MarginInitial: setting = "margin_initial"; break;
    case F::MarginMaintenance: setting = "margin_maintenance"; break;
    case F::MarginSizing: setting = "margin_sizing"; break;
    case F::MarginShortfallMultiple: setting = "margin_shortfall_multiple"; break;
    case F::MarginMinUnits: setting = "margin_min_units"; break;
    case F::MarginCheck: setting = "margin_check"; break;
    case F::MarginEquityBasis: setting = "margin_equity_basis"; break;
    case F::MarginLevelBase: setting = "margin_level_base"; break;
    case F::Calculation: setting = "calculation"; break;
    case F::OpenBarView: setting = "open_bar_view"; break;
    case F::RiskLimits: setting = "risk_limits"; break;
    case F::RiskDrawdown: setting = "risk_drawdown"; break;
    case F::RiskIntradayLoss: setting = "risk_intraday_loss"; break;
    case F::RiskLossDays: setting = "risk_loss_days"; break;
    case F::RiskFillsPerDay: setting = "risk_fills_per_day"; break;
    case F::RiskDayBasis: setting = "risk_day_basis"; break;
    case F::RiskAction: setting = "risk_action"; break;
    case F::QuantityTolerance: setting = "quantity_tolerance"; break;
    case F::InputTimeframe: option = "input_timeframe"; break;
    case F::ScriptTimeframe: option = "script_timeframe"; break;
    case F::IntrabarTimeframe: option = "intrabar_timeframe"; break;
    case F::IntrabarSamples: option = "intrabar_samples"; break;
    case F::IntrabarDistribution: option = "intrabar_distribution"; break;
    case F::IntrabarVolumeSamples: option = "intrabar_volume_samples"; break;
    case F::IntrabarSampleEligibility: option = "intrabar_sample_eligibility"; break;
    case F::PathOrder: option = "path_order"; break;
    // The other symbols' feeds the harness installed (strategy_set_symbol_feed):
    // symbol_feeds_refused, named by instrument_feed_field_name above.
    case F::InstrumentFeedInstrument:
    case F::InstrumentFeedTimeframe:
    case F::InstrumentFeedBars:
    case F::InstrumentFeedClose:
    case F::InstrumentFeedColumns:
    case F::SubscriptionInstrument:
        break;
    // The fields the adapter builds itself: a refusal there is our bug.
    case F::None:
    case F::SessionKey:
    case F::RunNumber:
    case F::AbortReporting:
    case F::TimeframeUndetected:
    case F::SlotLabelPolicy:
    case F::LegacyTolerance:
    case F::ReportPolicy:
    case F::SubscriptionTimeframe:
    case F::SubscriptionBars:
    case F::AuxiliaryFeedTimeframe:
    case F::AuxiliaryFeedBars:
    case F::SubscriptionSource:
    case F::EventRetention:
        break;
    }
    name = symbol ? symbol : setting ? setting : option ? option : feed;
    try {
        if (symbol) {
            return make_run_failure(RunFailureCode::symbol_metadata_rejected,
                                    {{"field", symbol}});
        }
        if (setting) {
            return make_run_failure(RunFailureCode::strategy_settings_rejected,
                                    {{"field", setting}});
        }
        if (option) {
            return make_run_failure(RunFailureCode::run_options_rejected,
                                    {{"option", option}});
        }
        if (feed) {
            return make_run_failure(RunFailureCode::symbol_feeds_refused,
                                    {{"reason", "kernel_refused_series"}, {"field", feed}});
        }
    } catch (const std::bad_alloc&) {
        return RunFailureValue{RunFailureCode::out_of_memory, nullptr};
    }
    return make_run_failure(RunFailureCode::engine_invariant, {});
}

RunFailureValue run_spec_field_failure(NativeRunSpecField field) noexcept {
    const char* name = nullptr;
    return run_spec_field_failure(field, name);
}

// The refusal of a run spec field. An id 2.0.0 removed names its removal.
[[noreturn]] void refuse_run_spec_field(NativeRunSpecField field) {
    using F = NativeRunSpecField;
    const char* name = nullptr;
    auto failure = run_spec_field_failure(field, name);
    if (field == F::MarginSizing || field == F::MarginMinUnits || field == F::MarginCheck
        || field == F::MarginEquityBasis || field == F::MarginLevelBase) {
        throw coded<std::logic_error>(std::move(failure),
                                      std::string(name) + " was removed in 2.0.0");
    }
    const auto label = name ? name : std::to_string(static_cast<unsigned>(field));
    throw coded<std::logic_error>(
        std::move(failure), "Pine adapter produced invalid native run spec field " + label);
}

// The caller names no timeframe, and the bars don't tell it.
[[noreturn]] static void ask_for_input_timeframe() {
    throw coded<std::runtime_error>(
        RunFailureCode::run_options_rejected, {{"option", "input_timeframe"}},
        "cannot infer input timeframe from the distance between the bars; pass input_tf explicitly");
}

NativeRunSpec PineExecutionAdapter::project(const PineStrategyConfig& config,
                                             const StagedConfiguration& staged,
                                             const NativeBeginArgs& args,
                                             NativePathOrder path_order,
                                             std::vector<NativeInstrumentFeed>* instrument_feeds) const {
    NativeRunSpec spec;
    history_coverage_.clear();
    if (run_counter_ == std::numeric_limits<std::uint64_t>::max()) {
        throw coded<std::overflow_error>(RunFailureCode::engine_invariant, {},
                                         "Pine native run counter exhausted");
    }
    const std::string timezone = staged.syminfo.timezone.empty() ? "UTC" : staged.syminfo.timezone;
    const std::string session = staged.syminfo.session.empty() ? "24x7" : staged.syminfo.session;
    // Only trading hours and time zone identify the clock. The kind is a label.
    spec.identity = {session + "@" + timezone, ++run_counter_};

    // Preserve explicit labels even on a single bar. An unlabelled batch
    // needs two stamps to infer an interval.
    spec.timeframe_undetected = args.n < 2 && !args.is_stream
        && args.input_tf.empty() && args.script_tf.empty();
    if (!spec.timeframe_undetected) {
        std::string effective_input = args.input_tf;
        if (effective_input.empty() && args.n >= 2 && args.bars != nullptr) {
            effective_input = detect_timeframe(args.bars, args.n);
        }
        if (effective_input.empty()) ask_for_input_timeframe();
        spec.input_tf = std::move(effective_input);
        spec.script_tf = args.script_tf.empty() ? spec.input_tf : args.script_tf;
        // A chart counts several weeks or months as its requests do. Any other
        // chart leaves the setting alone, so its run identity stays.
        const auto restarts = [](const std::string& tf) {
            return native_calendar::parse_timeframe(tf)
                && !internal::counts_agree(calendar_period_for(tf), tf_multiplier(tf));
        };
        spec.restart_periods_each_year = restarts(spec.input_tf) || restarts(spec.script_tf);
    }
    spec.ticker = staged.syminfo.ticker;
    spec.tickerid = staged.syminfo.tickerid;
    spec.type = staged.syminfo.type;
    spec.currency = staged.syminfo.currency;
    spec.basecurrency = staged.syminfo.basecurrency;
    spec.description = staged.syminfo.description;
    spec.country = staged.syminfo.country;
    spec.session_corrections = staged.syminfo.session_corrections;
    spec.session_holidays = staged.syminfo.session_holidays;
    spec.volumetype = staged.syminfo.volumetype;
    spec.timezone = timezone;
    spec.session = session;
    spec.session_kind = staged.syminfo.session_kind;
    spec.regular_hours = staged.syminfo.regular_hours;
    spec.extended_hours = staged.syminfo.extended_hours;
    spec.chart_timezone = staged.chart_timezone;
    spec.initial_capital = config.initial_capital;
    spec.point_value = staged.syminfo.pointvalue;
    spec.account_fx = staged.account_fx;
    // The run and the order book count every distance in the declared tick.
    spec.price_tick = staged.syminfo.mintick;
    // A negative declaration lies above the run spec's signed
    // tick limit after conversion, so the normal range check rejects it.
    spec.slippage_ticks = static_cast<std::uint32_t>(config.slippage);
    if (config.backtest_fill_limits_assumption > 0) {
        spec.limit_fill_penetration_ticks =
            static_cast<std::uint32_t>(config.backtest_fill_limits_assumption);
    }
    // The run's cap on unfilled orders; the order link hands it to the machine.
    spec.max_unfilled_orders = config.max_unfilled_orders;
    spec.fee_kind = fee_kind_for(config.commission_type);
    spec.fee_value = config.commission_value;
    spec.quantity_grid = staged.quantity_grid;
    // Lane XSYM-D: another symbol's bars a request site reads are the
    // kernel's instrument feeds, merged by interval there. A run that
    // installs none leaves the field empty, which folds nothing. They are the
    // host's own, moved in rather than copied (AR-R4); a throw below, the
    // validation at the end included, moves them back.
    struct FeedsBack {
        std::vector<NativeInstrumentFeed>* home;
        NativeRunSpec& spec;
        int pending = std::uncaught_exceptions();
        ~FeedsBack() {
            if (home != nullptr && std::uncaught_exceptions() > pending)
                *home = std::exchange(spec.instrument_feeds, {});
        }
    } feeds_back{instrument_feeds, spec};
    if (instrument_feeds != nullptr) spec.instrument_feeds = std::exchange(*instrument_feeds, {});
    // A13: source hosts opt into the generic tolerant batch ingress.
    // Native-only hosts retain the strict Canonical/None defaults.
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;
    if (args.is_stream) {
        // Keep the existing stream mask in the run identity. The wider
        // price range above applies to the entire warmup.
        spec.legacy_tolerance = static_cast<NativeFeedTolerance>(
            static_cast<std::uint32_t>(spec.legacy_tolerance)
            | static_cast<std::uint32_t>(NativeFeedTolerance::WarmupNonNegativeOHLC));
    }
    spec.path_order = path_order;
    // The link runs both the fill calculations and the orders at the close.
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    // A chart bar that opens after the end of the run is not part of it.
    std::int64_t end_ms = std::numeric_limits<std::int64_t>::max();
    if (const auto* pine = pine_view_of(host_)) {
        pf_selected_window_config_v1 range{};
        end_ms = detail::last_chart_open(pine->get_syminfo_metadata("series_end_ms"),
            args.is_stream || NativeExecutionConsumer::selected_window_pending(*pine, &range));
    }
    ChartLookup chart_lookup;
    std::vector<Bar> chart_only;
    NativeExecutionConsumer::DayLabels chart_labels;
    if (host_ != nullptr) {
        auto& consumer = NativeExecutionConsumer::bound(*host_);
        consumer.stage_lower_path_source(nullptr);
        // Only a shifted stamp of a day, a week or a month needs a translation.
        // All other rows, including raw passthrough labels, keep their own key.
        const auto* pine = pine_view_of(host_);
        if (pine && args.bars && args.n > 0 && !pine->chart_bars_.empty()) {
            const auto& rows = pine->chart_bars_;
            const auto chart = native_calendar::parse_timeframe(spec.script_tf);
            const auto input = native_calendar::parse_timeframe(spec.input_tf);
            if (chart && input && (input->is_fixed() || native_calendar::joins_days(*input, *chart))
                && internal::native_feed_period(*chart) != internal::native_feed_period(*input)) {
                const auto cal = run_calendar(spec);
                // A chart of several days is cut at the stamps themselves.
                const bool labelled = chart->is_calendar()
                    && (chart->unit() != native_calendar::TimeframeUnit::Day || chart->count() == 1);
                if (cal && labelled) chart_labels = NativeExecutionConsumer::resolve_day_labels(
                    *cal, *chart, args.bars, args.n, rows.size(),
                    [&rows](std::size_t i) { return rows.timestamp(i); });
                if (args.bar_magnifier && input->is_fixed()) {
                    // A price anywhere between consecutive chart stamps is
                    // enough. Only bars with no input need a separate turn.
                    // An input that trades across a stamp belongs to the later bar.
                    native_calendar::SessionDayMemo memo;
                    const auto cut = [&](std::size_t i) {
                        return cal ? native_calendar::lower_cut(*cal, *chart, *input, rows.timestamp(i), memo)
                                   : rows.timestamp(i);
                    };
                    // One that opens at the end of a range or later is not part of it.
                    pf_selected_window_config_v1 range{};
                    const auto last = NativeExecutionConsumer::selected_window_pending(*pine, &range)
                        ? range.end_ms - 1 : end_ms;
                    const auto* first = args.bars;
                    const auto* end = first + args.n;
                    for (std::size_t i = 0; i < rows.size() && rows.timestamp(i) <= last; ++i) {
                        first = std::lower_bound(first, end, cut(i),
                            [](const Bar& bar, std::int64_t t) { return bar.timestamp < t; });
                        if (first == end || (i + 1 < rows.size() && first->timestamp >= cut(i + 1)))
                            chart_only.push_back(rows[i]);
                    }
                }
            }
            chart_lookup = [pine, chart_labels](std::int64_t open) {
                return pine->recorded_chart_bar(NativeExecutionConsumer::chart_label(chart_labels, open));
            };
        }
    }
    if (args.bar_magnifier) {
        // A lower path requires a clock, and a single bar has no distance to
        // read it from. Without a bar nothing reads the label.
        if (spec.timeframe_undetected) {
            if (args.n > 0) ask_for_input_timeframe();
            spec.input_tf = spec.script_tf = "1";
            spec.timeframe_undetected = false;
        }
        // The source returns the input itself when it cannot build finer
        // bars. With no lower interval the chart bar supplies the one piece.
        IntrabarPath::lower_tf path;
        // Only a feed fine enough to supply the requested slots can
        // justify a fixed remainder. Otherwise retain the pairing error.
        const auto input = native_calendar::parse_timeframe(spec.input_tf);
        const auto chart = native_calendar::parse_timeframe(spec.script_tf);
        const auto slots = native_calendar::parse_timeframe(tradingview_intrabar_timeframe(spec.script_tf));
        const bool retain = !input || !chart || !slots
            || !native_calendar::can_straddle(*input, *chart)
            || native_calendar::compatibility(*input, *slots).pairing
                   != native_calendar::TimeframePairing::ScriptFiner;
        if (retain && host_ != nullptr) {
            auto& consumer = NativeExecutionConsumer::bound(*host_);
            consumer.stage_lower_path_source(
                make_magnifier_path_source(args.bars, args.n, spec.input_tf,
                                           spec.script_tf, spec.session, spec.timezone,
                                           chart_lookup));
        } else if (retain && args.bars && args.n > 0) {
            path.bars = tradingview_magnifier_bars(
                args.bars, args.n, spec.input_tf, spec.script_tf, spec.session,
                spec.timezone);
        }
        path.tf = spec.input_tf;
        // Keep the public arguments for validation. The continuous path
        // crosses working prices between the bar's literal corners.
        path.samples = args.magnifier_samples;
        path.distribution = args.magnifier_distribution;
        spec.intrabar.value = std::move(path);
        spec.exact_waypoint_execution = true;
    } else if (!config.calc_on_every_history_tick && !spec.timeframe_undetected
               && (args.magnifier_samples != 4
                   || args.magnifier_distribution != MagnifierDistribution::ENDPOINTS)) {
        // The timeframe entry point requires a path for nondefault
        // arguments even when inactive. An empty feed walks the chart.
        IntrabarPath::lower_tf inert;
        inert.tf = spec.input_tf;
        spec.intrabar.value = std::move(inert);
    }
    // The chart walk supplies each calculation. The script
    // owns its checkpoint and the storage of values that survive it.
    if (config.calc_on_every_history_tick) {
        // The bound host already captured this begin. Standalone projections
        // have the same borrowed input lifetime and use the same admission.
        std::optional<PineScheduler> standalone;
        const auto* pine = pine_view_of(host_);
        const bool retained = pine && &pine->adapter_ == this;
        if (!retained) standalone.emplace().capture_begin(args);
        auto input = (retained ? pine->scheduler_ : *standalone).retained_input();
        // The driver's labels date its history even without a separate chart's prices.
        // This preview uses the same input; each calculation still checks its own bar.
        NativeExecutionConsumer::DayLabels labels;
        // A bar of the chart's own keeps its prices also where a range leaves out its stamp.
        ChartLookup shown;
        if (chart_lookup) shown = [&](std::int64_t open) {
            auto bar = chart_lookup(open);
            if (bar) bar->timestamp = NativeExecutionConsumer::chart_label(labels, open);
            return bar;
        };
        // The period of the chart that the start of a range cuts.
        pf_selected_window_config_v1 range{};
        std::optional<native_calendar::NativeInterval> cut;
        const auto chart = native_calendar::parse_timeframe(spec.script_tf);
        const auto source = native_calendar::parse_timeframe(spec.input_tf);
        const auto cal = run_calendar(spec);
        if (pine && cal && chart && source) {
            const int count = static_cast<int>(input.size());
            NativeExecutionConsumer::DayLabels feed, joined;
            if (source->is_fixed() && internal::native_feed_period(*chart) == internal::daily_feed_period)
                feed = NativeExecutionConsumer::resolve_day_labels(*pine, *cal, *chart, input.data(), count);
            native_calendar::SessionDayMemo memo;
            // A batch cuts a chart of several days at the dates that trade.
            if (native_calendar::joins_days(*source, *chart)
                && (args.is_stream || chart->unit() != native_calendar::TimeframeUnit::Day)) {
                auto market = staged.syminfo;
                market.timezone = timezone;
                market.session = session;
                joined = NativeExecutionConsumer::first_day_labels(
                    *cal, *source, *chart, &market, input.data(), count, memo);
            }
            const bool ranged = NativeExecutionConsumer::selected_window_pending(*pine, &range);
            labels = NativeExecutionConsumer::merge_day_labels(chart_labels, feed, joined,
                                                               ranged ? &range : nullptr);
            const auto period = ranged
                ? native_calendar::interval_containing(*cal, *chart, range.start_ms, memo) : std::nullopt;
            if (period) {
                const auto pairing = native_calendar::compatibility(*source, *chart).pairing;
                cut = native_calendar::start_period_inputs(
                    period, NativeExecutionConsumer::chart_label(labels, period->open_ms), *cal, *chart,
                    *source, pairing == native_calendar::TimeframePairing::Passthrough, range.start_ms, memo);
            }
        }
        const auto* run = host_ ? &detail::run_consumer(*host_) : nullptr;
        history_coverage_ = {(run ? run->host_windows() : CacheDefaults::NativeWindows{}).diagnostic_cache_bytes,
            run ? run->report_scratch_directory(*host_) : std::string{},
            run ? run->scratch_io_policy_for_run() : ScratchIoPolicy{}};
        std::optional<HistoryTickCoverage> refused;
        visit_history_tick_window(input.data(), static_cast<int>(input.size()), spec.input_tf,
            spec.script_tf, session, timezone,
            spec.intrabar.lower() && !internal::same_timeframe(spec.input_tf, spec.script_tf),
            shown, chart_only, [&](HistoryTickCoverage& row) {
                // A bar that is cut does not run, so it has no row. A first piece
                // that crosses the bar's open begins before it.
                const auto& first = row.available_from_ms;
                if (first && native_calendar::in_partial_start_period(
                        cut, range.start_ms, std::max(*first, row.chart_open_ms.value_or(*first)))) return;
                if (!labels.empty() && row.chart_open_ms && !pine->recorded_chart_bar(*row.chart_open_ms))
                    row.chart_open_ms = NativeExecutionConsumer::chart_label(labels, *row.chart_open_ms);
                // Nor does a bar behind the end of the run. A gap before it goes with it.
                if ((first ? row.chart_open_ms.value_or(*first) : row.chart_end_ms.value_or(end_ms)) > end_ms)
                    return;
                // Live prices go on with a chart bar that the warmup leaves open.
                if (args.is_stream && row.available_to_ms < row.chart_end_ms
                    && row.available_to_ms > input.back().timestamp) row.reason.clear();
                if (!refused && !row.reason.empty()) refused = row;
                history_coverage_.push_back(row);
            });
        if (refused) {
            RunFailureArgs facts{{"option", "calc_on_every_history_tick"}, {"chart_interval", spec.script_tf},
                {"lower_clock", refused->lower_clock}, {"phase", refused->phase},
                {"history_tick_coverage", history_tick_refusal_json(*refused, history_coverage_.size())}};
            if (refused->chart_open_ms) facts.emplace_back("chart_open_ms", *refused->chart_open_ms);
            throw coded<std::runtime_error>(RunFailureCode::run_options_rejected,
                                             std::move(facts), refused->reason);
        }
        // The order link plays all four points when a bar closes. In a stream the
        // driver goes on with live bars, so it calculates once a bar throughout.
        if (!args.is_stream) {
            spec.calculation = NativeCalculationTrigger::EveryModeledPoint;
            spec.max_recalculations_per_point = 0;
            spec.exact_waypoint_execution = true;
        }
    } else if (config.calc_on_order_fills) {
        spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
        spec.max_recalculations_per_point = kCoofLoopGuard;
    }
    // Pine's request_abort surface reports a cooperative cancellation through
    // status, not through last_error(). Native-only hosts retain Error.
    spec.abort_reporting = NativeAbortReporting::Quiet;
    // At range end the host marks the open lots and refolds the last point.
    // Only row profit and return include an estimated exit fee.
    spec.report_policy = NativeReportPolicy::KernelRecordedAtHostMarks;
    // The link supplies the entry limits and allowed direction to the machine.
    spec.allowed_open_directions = NativeOpenDirections::Both;
    // The order link handles margin calls. Disable native liquidation.
    spec.margin = std::nullopt;
    // Use the kernel's default journal window.
    spec.event_retention = NativeEventRetention::Window;
    const auto validation = host_ != nullptr
        ? NativeExecutionConsumer::bound(*host_).normalize_projected_spec(spec)
        : native_bar_views_v1::normalize_native_run_spec(spec, {});
    if (!validation) {
        throw_named_refusal(spec, validation);
        refuse_run_spec_field(validation.field);
    }
    // Projection owns only the standalone exit service. Trade and dependency
    // workspaces are installed once by the admitted run's consumer/host setup.
    const CacheDefaults defaults;
    const auto& cache_policy = host_ ? host_->cache_policy_for_run() : defaults;
    auto exit_scratch = detail::make_exit_scratch(spec.identity, cache_policy.projection_exit_pages,
        host_ ? detail::run_consumer(*host_).link_windows() : CacheDefaults::LinkWindows{});
    if (host_) {
        const auto& core = NativeExecutionConsumer::bound(*host_).request_core();
        core.stage_close_order(lot_close_order(config));
        if (spec.limit_fill_penetration_ticks != 0u && finite_positive(spec.price_tick))
            native_order::stage_limit_penetration_policy(core, {true, nullptr,
                [](const void*, const native_order::RequestHandle&) noexcept { return true; }});
    }
    exit_scratch_ = std::move(exit_scratch);
    if (host_) NativeExecutionConsumer::bound(*host_).stage_chart_labels(
        std::move(chart_labels), std::move(chart_only));
    return spec;
}

// The order link supplies the same margin ceiling and fee schedule for a quote.
double PineExecutionAdapter::default_sizing_quotient(
        const PineSizingSnapshot& sizing, const pine::orders::Settings& settings) const {
    if (!std::isfinite(sizing.price) || !std::isfinite(sizing.fx)) {
        engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                             EngineValueReason::nonfinite);
        return 0.0;
    }
    if (settings.size_kind == ::pine::orders::SizeKind::PercentOfEquity && !std::isfinite(sizing.equity)) {
        engine_command_value_invalid_or_count("sizing.basis", EngineValueStage::sizing,
                                             EngineValueReason::nonfinite);
        return 0.0;
    }
    const double price = std::abs(sizing.price);
    if (::pine::orders::negative_share(settings, {price, sizing.equity, sizing.fx, false},
                                       ::pine::orders::none, "strategy.default_entry_qty",
                                       [price] { return price; }))
        return 0.0;
    const auto from_cash = [](double cash, order_action::UnitCost cost) {
        if (!std::isfinite(cash) || !std::isfinite(cost.total)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::nonfinite);
            return 0.0;
        }
        const double units = cost.units(cash);
        if (std::isinf(units)) {
            engine_command_value_invalid_or_count("sizing.quantity", EngineValueStage::sizing,
                                                 EngineValueReason::numeric_overflow);
            return 0.0;
        }
        return units;
    };
    // A hypothetical quote asks for a signed quantity without placing an order.
    return ::pine::orders::sign(sizing.price) * ::pine::orders::money_quotient(
        settings, price, sizing.equity, sizing.fx, from_cash);
}

double PineExecutionAdapter::default_sizing_units(const PineSizingSnapshot& sizing) const {
    const auto* host = pine_view_of(&require_host());
    if (!host) return 0.0;
    // A quote may precede the first command after a declaration change.
    const auto settings = host->link_.run_->call_settings(host->config_);
    const double quantity = settings.size_kind == ::pine::orders::SizeKind::Units
        ? settings.size : default_sizing_quotient(sizing, settings);
    return ::pine::orders::cut_units(quantity, settings.step);
}

bool PineExecutionAdapter::charges_cash_fee() const noexcept {
    return (config_.commission_type == static_cast<int>(CommissionType::CASH_PER_ORDER)
            || config_.commission_type == static_cast<int>(CommissionType::CASH_PER_CONTRACT))
        && config_.commission_value > 0.0;
}

bool PineExecutionAdapter::default_sizing_reserves_cash_fee() const noexcept {
    return config_.default_qty_type == static_cast<int>(QtyType::PERCENT_OF_EQUITY)
        && charges_cash_fee();
}

namespace detail {
template<class Units> CohortExposureFold fold_exposure_rows(const OriginRoster&, const Units&);
#ifdef PINEFORGE_COHORT_EXPOSURE_FIXTURES
template<class Units> void verify_exposure_rows(const OriginRoster&, const Units&, double);
#endif
}

double PineExecutionAdapter::cohort_exposure_for(const CohortFacts& facts) const {
    PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_call", this, run_counter_, 1);
    // Quantities follow source insertion order, never the lookup table's
    // hash buckets. Each retained position contributes separately.
    // Repeated incarnations contribute once per occurrence, in that order.
    // The paged lookup reads a single unit at a time.
    // Finite/positive filtering and the final clamp preserve overflow to zero.
    // Reordering, regrouping or multiplying repeated units changes bits.
    // Diagnostic work belongs to the returned value, never adapter state.
    // The seam receives the original roster and map by const reference.
    // Global positions keep their order after prefix retirement.
    // A unit row without a retained position contributes no term.
    const auto folded = detail::fold_exposure_rows(facts.origins, facts.live_units_by_origin);
    PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_step", this, run_counter_, folded.steps);
    PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_window", this, run_counter_,
                               facts.origins.members().size());
    PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_rows", this, run_counter_,
                               facts.live_units_by_origin.size());
    if (folded.path == 2)
        PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_path_b", this, run_counter_, 1);
    if (folded.path == 3)
        PINEFORGE_LOOKUP_INDEX_WORK("cohort_exposure_b_abandoned", this, run_counter_, 1);
#ifdef PINEFORGE_COHORT_EXPOSURE_FIXTURES
    detail::verify_exposure_rows(facts.origins, facts.live_units_by_origin, folded.total);
#endif
    // The fixture oracle is independent of the selected production path.
    // It checks every call, including both empty-state early returns.
    // No aggregate or reservation state is updated by this read.
    // Callers receive only the clamped exposure value.
    return folded.total;
}

std::optional<std::uint8_t> PineExecutionAdapter::recorded_exit_phase(
        std::size_t trade_index) const {
    const std::size_t base = host_ ? detail::run_consumer(*host_).closed_trade_prefix().base : 0;
    if (trade_index < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "exit-phase read precedes the sealed prefix");
    const auto offset = trade_index - base;
    if (offset >= trade_exit_phase_.size()) return std::nullopt;
    return trade_exit_phase_[offset];
}

bool PineExecutionAdapter::is_open_phase_exit(std::size_t trade_index) const {
    return recorded_exit_phase(trade_index) == static_cast<std::uint8_t>(NativePathPhase::Open);
}

std::uint8_t PineExecutionAdapter::exit_phase_value(std::size_t trade_index) const {
    return recorded_exit_phase(trade_index).value_or(static_cast<std::uint8_t>(NativePathPhase::None));
}

void PineExecutionAdapter::permute_exit_phases(std::size_t start,
                                               const std::vector<std::size_t>& indices) {
    permute_exit_phase_rows(start, indices.size(),
                           [&](std::size_t i) { return indices[i]; });
}

void PineExecutionAdapter::permute_exit_phase_rows(
        std::size_t start, std::size_t count,
        const std::function<std::size_t(std::size_t)>& source_at) {
    // A permutation moves bytes, including gaps in the sparse tail.
    if (position_tail_summary_)
        position_tail_summary_->invalidate(PositionTailGuard::Amendment,
                                           PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
    const auto none = static_cast<std::uint8_t>(NativePathPhase::None);
    const std::size_t base = host_ ? detail::run_consumer(*host_).closed_trade_prefix().base : 0;
    if (start < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "exit-phase permutation precedes the sealed prefix");
    ::pineforge::detail::ScratchSequence<std::uint8_t> permuted;
    if (host_)
        permuted.set_directory(detail::run_consumer(*host_).report_scratch_directory(*host_));
    for (std::size_t i = 0; i < count; ++i)
        permuted.push_back(exit_phase_value(source_at(i)));
    for (std::size_t i = 0; i < permuted.size(); ++i) {
        const std::size_t target = start + i;
        if (target - base >= trade_exit_phase_.size() && permuted[i] == none) continue;
        set_exit_phase(target, permuted[i]);
    }
}

void PineExecutionAdapter::set_exit_phase(std::size_t trade_index, std::uint8_t phase) {
    const auto prefix = host_ ? detail::run_consumer(*host_).closed_trade_prefix()
                             : NativeExecutionConsumer::ClosedTradePrefix{};
    if (trade_index < prefix.base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "exit-phase write precedes the sealed prefix");
    const std::size_t offset = trade_index - prefix.base;
    if (trade_exit_phase_.empty() && host_)
        trade_exit_phase_.set_directory(detail::run_consumer(*host_).report_scratch_directory(*host_));
    if (offset >= trade_exit_phase_.size())
        trade_exit_phase_.resize(offset + 1, static_cast<std::uint8_t>(NativePathPhase::None));
    if (trade_index < exit_phase_final_ && trade_exit_phase_[offset] != phase) {
        // A final phase rewritten: fold the prefix afresh at the next mark.
        exit_phase_final_ = prefix.base;
        exit_phase_digest_ = prefix.exit_phase_digest;
        if (host_) detail::run_consumer(*host_).restart_exit_phases();
    }
    trade_exit_phase_.set(offset, phase);
}


namespace {
bool utc_day_zone(const std::string& tz) { return tz.empty() || tz == "UTC" || tz == "Etc/UTC"; }
constexpr std::int64_t kChartDayCivilSpan = std::int64_t{1} << 40;

// chart_day_key on a UTC chart for a second `secs` inside the arithmetic's
// span: gmtime_r's day and month, the kernel's civil date of the floor day
// (native_calendar::native_civil_date). Everything below reads the floor day
// alone, so the day's seconds all answer its key, and `index` (when there is
// one) keeps them with it.
[[gnu::noinline]] std::int64_t civil_chart_day_key(AdapterLookupIndex* index,
                                                   std::int64_t secs) noexcept {
    const std::int64_t days = secs / 86400 - (secs % 86400 < 0 ? 1 : 0);
    const native_calendar::NativeCivilDate date = native_calendar::native_civil_date(days);
    const std::int64_t key = std::int64_t{date.day} * 100 + date.month;
    if (index != nullptr) {
        index->day_lo = std::max(days * 86400, -kChartDayCivilSpan + 1);
        index->day_hi = std::min(days * 86400 + 86400, kChartDayCivilSpan);
        index->day_key = key;
    }
    return key;
}

// Decompose on the exchange or chart clock, with a UTC fallback.
enum class DayFields { Unavailable, Utc, Local };

[[gnu::noinline]] DayFields libc_day_fields(const std::string& timezone, bool utc_chart,
                                           std::time_t seconds, std::tm& fields) {
    const auto utc = [&]() {
        return ::gmtime_r(&seconds, &fields) ? DayFields::Utc : DayFields::Unavailable;
    };
    if (utc_chart) return utc();
    bool local = false;
    try {
        tz_util::ScopedTimezone guard(timezone);
        local = ::localtime_r(&seconds, &fields) != nullptr;
    } catch (const std::exception& error) {
        if (tz_util::timezone_failure_is_resource(error)) throw;
    } catch (...) {  // Other conversion failures retain the UTC fallback.
    }
    return local ? DayFields::Local : utc();
}

std::int64_t libc_chart_day_key(const std::string& timezone, bool utc_chart,
                               std::time_t seconds) {
    std::tm fields{};
    if (libc_day_fields(timezone, utc_chart, seconds, fields) == DayFields::Unavailable)
        return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(fields.tm_mday) * 100
        + static_cast<std::int64_t>(fields.tm_mon + 1);
}

}  // namespace

PineStrategyHost::BarTime PineStrategyHost::fixture_chart_time(std::int64_t timestamp_ms) const {
    const auto seconds = static_cast<std::time_t>(timestamp_ms / 1000);
    std::tm fields{};
    tz_util::ScopedTimezone guard(chart_timezone_);
    ::localtime_r(&seconds, &fields);
    return BarTime::from_tm(fields);
}

std::int64_t PineExecutionAdapter::chart_day_key(std::int64_t timestamp_ms) const {
    const std::time_t seconds = static_cast<std::time_t>(timestamp_ms / 1000);
    const std::string& timezone = staged_.chart_timezone;
    const bool utc_chart = utc_day_zone(timezone);
    if (utc_chart) {
        // gmtime_r's day and month without the libc call every bar paid:
        // civil arithmetic on the floor day, exact for every second within
        // +/-2^40 of the epoch. gmtime_r keeps the rest.
        const std::int64_t secs = static_cast<std::int64_t>(seconds);
        if (secs > -kChartDayCivilSpan && secs < kChartDayCivilSpan) {
            // A second of the day last read here answers that day's key: the
            // day is kept with the consumer that keeps this adapter's lookup
            // state for the run (the UTC chart-day memo). An unbound adapter, or a
            // consumer that holds no cache, computes every read as it always did.
            AdapterLookupIndex* index = parked_lookup_index(host_, this, run_counter_);
            if (index != nullptr && index->day_lo <= secs && secs < index->day_hi)
                return index->day_key;
            return civil_chart_day_key(index, secs);
        }
    }
    return libc_chart_day_key(timezone, utc_chart, seconds);
}

compat::pine::CapClock PineExecutionAdapter::cap_clock(
        const NativeDecisionContext& context) const {
    const auto& tz = staged_.syminfo.timezone;
    return {context.sub_bar_open_ms,
            staged_.syminfo.session.empty() ? "24x7" : staged_.syminfo.session,
            tz.empty() ? "UTC" : tz};
}

compat::pine::Calculation PineExecutionAdapter::cap_calculation(
        const NativeDecisionContext& context) const {
    const auto state = detail::run_state(require_host());
    const auto* pine_host = pine_view_of(&require_host());
    const bool magnifier = pine_host
        ? pine_host->scheduler_.bar_magnifier_enabled()
        : context.sub_count > 1;
    return {config_.process_orders_on_close, config_.calc_on_order_fills,
            coof_recalc_active_, magnifier,
            !modeled_input() && state.phase == NativeRunPhase::Warmup,
            modeled_input(),
            !config_.close_entries_rule_any,
            context.coordinate.interval_index};
}


int PineExecutionAdapter::visit_fixture_pending(
        const std::function<bool(const OrderLink::StandingOrder&)>& read) const {
    return pending_view_.visit(read);
}

std::vector<PineExecutionAdapter::FixturePendingSnapshot>
PineExecutionAdapter::fixture_pending_snapshots() const {
    std::vector<FixturePendingSnapshot> rows;
    const auto read = [&](const OrderLink::StandingOrder& order) {
        auto& row = rows.emplace_back().snapshot;
        row.family = order.family;
        row.source_id = order.id;
        row.from_entry = order.from_entry;
        row.comment = order.comment;
        row.oca_name = order.group;
        row.oca_type = order.group_kind;
        row.is_long = order.buy;
        row.requested_qty = order.requested_units;
        row.requested_qty_percent = order.percent;
        row.affordability_close_only = order.close_only;
        row.sizing.equity = order.sizing_equity;
        row.sizing.price = order.sizing_price;
        row.sizing.fx = order.sizing_fx;
        row.sizing.mark = order.sizing_mark;
        row.sizing.frozen_units = order.frozen_units;
        row.projection_remaining_qty = order.units;
        row.qty_percent = order.percent;
        row.frozen_market_transaction_units = order.market_units;
        row.exit_levels = {order.limit, order.stop, order.trail_points, order.trail_offset,
                           order.trail_price, order.profit_ticks, order.loss_ticks};
        return true;
    };
    visit_fixture_pending(std::cref(read));
    return rows;
}

PineCancellationReceipt*
PineExecutionAdapter::fixture_mutable_cancellation(int index) noexcept try {
    auto* host = dynamic_cast<PineStrategyHost*>(host_);
    OrderLink::StandingOrder row;
    if (!host || !pending_view_.at(index, row) || !row.place) return nullptr;
    return host->link_.mutable_cancellation(row.place);
} catch (const std::bad_alloc&) {
    return nullptr;
}


void PineExecutionAdapter::set_risk_direction(int direction) noexcept {
    const bool longs = allows_long(risk_.direction) && direction >= 0;
    const bool shorts = allows_short(risk_.direction) && direction <= 0;
    risk_.direction = longs ? (shorts ? EntryBoth : EntryLongOnly)
                            : (shorts ? EntryShortOnly : EntryNeither);
}
void PineExecutionAdapter::set_risk_max_cons_loss_days(int value) noexcept { risk_.max_cons_loss_days = value; }
void PineExecutionAdapter::set_risk_max_drawdown(double value, bool percent) noexcept {
    risk_.drawdown.amounts[percent] = value;
}
void PineExecutionAdapter::set_risk_max_intraday_loss(double value, bool percent) noexcept {
    risk_.intraday_loss.amounts[percent] = value;
}
void PineExecutionAdapter::set_risk_max_position_size(double value) noexcept { risk_.max_position_size = value; }

// The limits in force belong to the script's host. Its adapter and its link
// agree until a run changes one, which first sets the host's own limits aside.
// From then on the link holds them. The count keeps only a finished run's two
// losses readable until the next begin.
OrderLink::Run* PineExecutionAdapter::loss_limit_run() const noexcept {
    auto* host = pine_view_of(host_);
    const auto* held = host ? detail::held_host_run(*host) : nullptr;
    return host && (host->source_callback_count_ || (held && held->initial_limits))
        ? host->link_.run_.get() : nullptr;
}

// Every adapter bound to a script's host takes and restores that host's limits.
PineReplayRiskConfig PineExecutionAdapter::capture_replay_risk_config() const noexcept {
    const auto* host = pine_view_of(host_);
    if (host && &host->adapter_ != this) return host->adapter_.capture_replay_risk_config();
    PineReplayRiskConfig snapshot;
    snapshot.direction = risk_.direction;
    snapshot.max_cons_loss_days = risk_.max_cons_loss_days;
    snapshot.max_position_size = risk_.max_position_size;
    snapshot.cap_configuration = cap.configuration();
    if (const auto* run = loss_limit_run()) {
        const auto& limits = run->risk.limits;
        // Until the host restores its settings, replay sees the book's
        // limits, even if the last statement asked for more.
        const auto* held = detail::held_host_run(*host_);
        if (held && held->initial_limits) {
            snapshot.cap_configuration.limit = limits.fills_per_day;
            if (limits.losing_days != pine::orders::infinity)
                snapshot.max_cons_loss_days = OrderLink::losing_day_count(limits.losing_days);
            if (run->settings.most_units != pine::orders::infinity)
                snapshot.max_position_size = run->settings.most_units;
        }
        for (bool percent : {false, true}) {
            constexpr double absent = pine::orders::LossLimit::absent;
            const double drawdown = limits.drawdown.amounts[percent];
            const double daily = limits.loss_per_day.amounts[percent];
            if (drawdown != absent) snapshot.drawdown.amounts[percent] = drawdown;
            if (daily != absent) snapshot.intraday_loss.amounts[percent] = daily;
        }
    } else {
        snapshot.drawdown = risk_.drawdown;
        snapshot.intraday_loss = risk_.intraday_loss;
    }
    snapshot.max_drawdown = snapshot.drawdown.amount();
    snapshot.max_drawdown_percent = snapshot.drawdown.amounts[1].value_or(0.0);
    snapshot.max_intraday_loss = snapshot.intraday_loss.amount();
    snapshot.max_intraday_loss_percent = snapshot.intraday_loss.amounts[1].value_or(0.0);
    return snapshot;
}
void PineExecutionAdapter::restore_replay_risk_config(const PineReplayRiskConfig& snapshot) {
    auto* host = pine_view_of(host_);
    if (host && &host->adapter_ != this) return host->adapter_.restore_replay_risk_config(snapshot);
    // Like a script's statement, a restore during a run belongs to this run only.
    if (host && host->settings_in_use()) {
        auto& initial = detail::timeframe_change_state(*host)->initial_limits;
        if (!initial) initial = capture_replay_risk_config();
    }
    risk_.direction = snapshot.direction;
    risk_.max_cons_loss_days = snapshot.max_cons_loss_days;
    if (auto* run = loss_limit_run()) {
        auto& limits = run->risk.limits;
        // Restoring a snapshot replaces even a tighter limit. An empty
        // setting leaves all the room available.
        run->settings.longs = allows_long(snapshot.direction);
        run->settings.shorts = allows_short(snapshot.direction);
        limits.fills_per_day = snapshot.cap_configuration.limit;
        limits.losing_days = snapshot.max_cons_loss_days == 0
            ? pine::orders::infinity : ta_number(snapshot.max_cons_loss_days);
        run->settings.most_units = pine::orders::positive_limit(snapshot.max_position_size);
        for (bool percent : {false, true}) {
            constexpr double absent = pine::orders::LossLimit::absent;
            limits.drawdown.amounts[percent] = snapshot.drawdown.amounts[percent].value_or(absent);
            limits.loss_per_day.amounts[percent] = snapshot.intraday_loss.amounts[percent].value_or(absent);
        }
    } else {
        risk_.drawdown = snapshot.drawdown;
        risk_.intraday_loss = snapshot.intraday_loss;
    }
    risk_.max_position_size = snapshot.max_position_size;
    cap.restore_replay_configuration(snapshot.cap_configuration);
}
void PineExecutionAdapter::attach_execution_adapter() noexcept { priority.attach(); }


void PineExecutionAdapter::refresh_pending_view() noexcept {
    ++pending_projection_version_;
    projected_pending_valid_ = false;
    std::vector<int>{}.swap(projected_pending_indexes_);
    projected_pending_count_ = 0;
}

int PineExecutionAdapter::projected_raw_pending_size() const noexcept {
    const std::size_t total = pending_same_bar_commands_.size() + pending_entries_.size()
        + pending_bracket_legs_.size() + pending_coof_requests_.size()
        + source_shadow_pending_.size();
    return total > static_cast<std::size_t>(std::numeric_limits<int>::max())
        ? std::numeric_limits<int>::max() : static_cast<int>(total);
}

bool PineExecutionAdapter::projected_raw_pending_at(
        int index, const PlacementSnapshot*& snapshot,
        native_order::RequestHandle& handle, bool comparison) const {
    ++projected_raw_pending_calls_; snapshot = nullptr;
    handle = {};
    if (index < 0) return false;
    std::size_t offset = static_cast<std::size_t>(index);
    const auto locate = [&](const auto& rows, auto read) {
        if (offset >= rows.size()) {
            offset -= rows.size();
            return false;
        }
        // Comparing an earlier exit cannot evict the candidate being read.
        snapshot = &read(rows.read(offset, comparison));
        return true;
    };
    if (locate(pending_same_bar_commands_,
               [](const PendingSameBarCommand& row) -> const PlacementSnapshot& {
                   return row.snapshot;
               })) return true;
    if (locate(pending_entries_,
               [](const PendingEntry& row) -> const PlacementSnapshot& {
                   return row.snapshot;
               })) return true;
    if (locate(pending_bracket_legs_,
               [](const PendingBracketLeg& row) -> const PlacementSnapshot& {
                   return row.snapshot;
               })) return true;
    if (locate(pending_coof_requests_,
               [](const PendingCoofRequest& row) -> const PlacementSnapshot& {
                   return row.snapshot;
               })) return true;
    return locate(source_shadow_pending_,
                  [](const SourceShadowPending& row) -> const PlacementSnapshot& {
                      return row.snapshot;
                  });
}

bool PineExecutionAdapter::same_projected_order(
        const PlacementSnapshot& left,
        const PlacementSnapshot& right) noexcept {
    const auto is_exit = [](PineOrderFamily family) {
        return family == PineOrderFamily::ExitLimit
            || family == PineOrderFamily::ExitStop
            || family == PineOrderFamily::ExitTrail;
    };
    if (!is_exit(left.family) || !is_exit(right.family)) return false;
    return left.source_id == right.source_id
        && left.from_entry == right.from_entry
        && left.bracket_origin == right.bracket_origin;
}

bool PineExecutionAdapter::ensure_projected_pending_index() const try {
    if (projected_pending_valid_ && projected_pending_version_ == pending_projection_version_)
        return true;
    const int raw_count = projected_raw_pending_size();
    const auto slots = static_cast<std::size_t>(raw_count);
    // Two output columns and a half-full table of raw positions. A larger
    // book takes the existing exact scan, including sibling traversal.
    if (slots > snapshot_window_bytes() / (4 * sizeof(int))) return false;
    std::vector<int> indexes(2 * slots, -1), exits(2 * slots, -1);
    std::size_t count = 0;
    // A group's first raw slot survives; later slots form an ordered chain.
    for (int raw = 0; raw < raw_count; ++raw) {
        const PlacementSnapshot* row = nullptr;
        native_order::RequestHandle handle;
        if (!projected_raw_pending_at(raw, row, handle) || !row) continue;
        const bool exit = row->family == PineOrderFamily::ExitLimit
            || row->family == PineOrderFamily::ExitStop
            || row->family == PineOrderFamily::ExitTrail;
        if (exit) {
            const auto& origin = row->bracket_origin;
            std::size_t hash = 0;
            const auto add = [&](std::size_t value) {
                hash ^= value + 0x9e3779b9U + (hash << 6U) + (hash >> 2U);
            };
            const std::hash<std::string_view> text;
            add(text(row->source_id)); add(text(row->from_entry));
            add(text(origin.run.session_key.string()));
            add(std::hash<std::uint64_t>{}(origin.run.run_number));
            add(std::hash<std::uint64_t>{}(origin.incarnation));
            auto at = hash % exits.size();
            while (exits[at] >= 0) {
                const PlacementSnapshot* earlier = nullptr;
                native_order::RequestHandle prior;
                if (projected_raw_pending_at(exits[at], earlier, prior, true) && earlier
                    && same_projected_order(*row, *earlier)) break;
                at = (at + 1) % exits.size();
            }
            const int previous = std::exchange(exits[at], raw);
            if (previous >= 0) {
                indexes[slots + static_cast<std::size_t>(previous)] = raw;
                continue;
            }
        }
        indexes[count++] = raw;
    }
    // Publish complete integer indexes only; failed allocation leaves exact scans in charge.
    projected_pending_indexes_.swap(indexes);
    projected_pending_count_ = count;
    projected_pending_version_ = pending_projection_version_;
    projected_pending_valid_ = true; return true;
} catch (const std::bad_alloc&) { projected_pending_valid_ = false; return false; }

const OrderLink* PendingIntentView::link() const noexcept {
    const auto* host = owner_ ? dynamic_cast<const PineStrategyHost*>(owner_->host_) : nullptr;
    return host ? &host->link_ : nullptr;
}

int PendingIntentView::visit(
        const std::function<bool(const OrderLink::StandingOrder&)>& read) const {
    const auto* orders = link();
    return orders ? orders->pending_orders(read) : 0;
}

int PendingIntentView::size() const noexcept { return visit({}); }

bool PendingIntentView::at(int index, OrderLink::StandingOrder& row) const noexcept {
    if (index < 0) return false;
    const auto* orders = link();
    return orders && orders->pending_order(index, row);
}

int PendingIntentView::probe_fill_qty(int index, double, double* qty,
                                      int* close_only, int* partition) const noexcept {
    OrderLink::StandingOrder row;
    if (!qty || !close_only || !partition || !at(index, row)) return -1;
    // Even AT_FILL is a description of the call. A quote cannot resize
    // the working transaction. Exits have no opening or sizing partition.
    *qty = row.opening;
    *close_only = row.opening == 0.0;
    *partition = row.partition;
    return std::isnan(row.opening) ? 1 : 0;
}

int PendingIntentView::level_resolved(int index) const noexcept {
    OrderLink::StandingOrder row;
    if (!at(index, row)) return -1;
    return std::isfinite(row.units);
}

int PendingIntentView::effective_levels(int index, double* stop, double* limit,
                                        double* trail_activation) const noexcept {
    OrderLink::StandingOrder row;
    if (!stop || !limit || !trail_activation || !at(index, row)) return -1;
    *stop = row.stop;
    *limit = row.limit;
    *trail_activation = row.activation;
    return 0;
}

int PendingIntentView::copy_v1(int index, pf_pending_order_v1_t* out) const noexcept {
    OrderLink::StandingOrder row;
    const auto* orders = link();
    if (!out || !orders || !orders->pending_order(index, row)) return -1;
    std::memset(out, 0, sizeof(*out));
    out->struct_version = PF_PENDING_ORDER_STRUCT_VERSION;
    out->size = sizeof(*out);
    copy_pending_prefixed_string(row.prefix, row.id, out->id,
                                 &out->id_truncated, &out->id_hash64);
    copy_pending_string(row.from_entry, out->from_entry, &out->from_entry_truncated,
                        &out->from_entry_hash64);
    copy_pending_string(row.group, out->oca_name, &out->oca_name_truncated, &out->oca_name_hash64);
    copy_pending_string(row.comment, out->comment, &out->comment_truncated, &out->comment_hash64);
    out->type = mirror_order_type(row.family);
    out->is_long = row.buy;
    out->created_bar = row.created_bar;
    out->created_position_side = row.created_position_side;
    out->created_position_cycle_seq = row.created_position_cycle_seq;
    out->sizing_equity = row.sizing_equity;
    out->sizing_mark = row.sizing_mark;
    out->sizing_price = row.sizing_price;
    out->sizing_fx = row.sizing_fx;
    out->frozen_default_qty = row.frozen_units;
    out->default_stop_placement_qty = row.frozen_units;
    out->default_stop_placement_equity = row.sizing_equity;
    out->default_stop_placement_signal_close = row.sizing_mark;
    out->default_stop_sizing_price = row.sizing_price;
    out->affordability_close_only = row.close_only;
    out->tv_carry_qty = row.carry;
    out->oca_type = row.group_kind;
    out->stop_limit_activated = row.armed;
    out->limit_price = row.limit;
    out->stop_price = row.stop;
    out->profit_ticks = row.profit_ticks;
    out->loss_ticks = row.loss_ticks;
    out->trail_points = row.trail_points;
    out->trail_price = row.trail_price;
    out->trail_offset = row.trail_offset;
    out->qty = row.units;
    out->market_admission_observation_requested_quantity = row.requested_units;
    out->qty_type = -1;
    out->qty_percent = row.percent;
    // A group can reduce one price without changing the exit's plan.
    // A waiting call only has its request, not a lot to compare it with.
    out->requested_partial = std::isfinite(row.basis)
        ? row.plan < row.basis : row.percent < 100.0;
    if (row.wish) {
        using Kind = QuantityIntent::Kind;
        switch (row.wish->kind()) {
        case Kind::All:
            out->quantity_intent_kind = 1;
            out->full_percent_exit_request = row.family != PineOrderFamily::Order;
            break;
        case Kind::Units:
            out->quantity_intent_kind = 2;
            out->quantity_intent_units = row.wish->units();
            break;
        case Kind::Fraction:
            out->quantity_intent_kind = 3;
            out->quantity_intent_numerator = row.wish->numerator();
            out->quantity_intent_denominator = row.wish->denominator();
            out->full_percent_exit_request = row.wish->numerator() == row.wish->denominator();
            break;
        }
    }

    // Market transaction units always describe the working order.
    const bool targeted = row.family == PineOrderFamily::Close;
    out->pine_frozen_market_instruction_kind = targeted ? 2U : std::isfinite(row.market_units);
    out->pine_frozen_market_instruction_transaction_units = row.market_units;
    out->sbmt_tx_qty = row.market_units;
    out->sbmt_close_qty = targeted ? row.units : kNaN;
    out->sbmt_close_buy = targeted && row.buy;
    copy_pending_string(targeted ? row.from_entry : std::string_view{},
                        out->pine_frozen_market_instruction_target_id,
                        &out->pine_frozen_market_instruction_target_id_truncated,
                        &out->pine_frozen_market_instruction_target_id_hash64);

    // Queue places move. They cannot stand in for a birth, a source
    // sequence or an incarnation. Leave receipt presence bits clear.
    out->birth_bar = out->birth_cursor_index = -1;
    out->coof_cascade_seg_i = out->same_id_stop_deferred_close_all_bar = -1;
    out->signal_close_mc_bar = out->dormant_hold_bar = out->dormant_reversal_kill_bar = -1;
    out->birth_cursor_price = out->signal_close_mc_remaining_qty = kNaN;
    out->explicit_placement_equity = out->explicit_slipped_signal_close = kNaN;
    out->affordability_placement_equity = out->affordability_signal_price = kNaN;
    out->affordability_held_qty = out->pine_frozen_market_instruction_own_units = kNaN;
    out->sbmt_own_qty = out->paired_flat_market_transaction_qty = kNaN;
    out->paired_flat_market_own_qty = out->paired_flat_market_signal_close = kNaN;
    out->paired_flat_market_signal_equity = out->paired_flat_market_signal_margin_pct = kNaN;
    out->paired_flat_market_signal_pointvalue = out->paired_flat_market_signal_fx = kNaN;
    out->dormant_original_stop_price = out->dormant_trail_best = out->dormant_trail_best_start = kNaN;
    out->suppressed_close_consumed_ledger_qty = out->suppressed_close_retired_ledger_qty = kNaN;
    const PineCancellationReceipt empty{};
    const auto& receipt = row.cancellation ? *row.cancellation : empty;
    out->cancellation_cause = static_cast<std::int32_t>(receipt.cause);
    out->cancellation_state = receipt.state;
    out->cancellation_close_claim_release = receipt.close_claim_release;
    out->cancellation_source_incarnation = receipt.source_incarnation;
    out->cancellation_source_sequence = receipt.source_sequence;
    out->cancellation_target_incarnation = receipt.target_incarnation;
    out->cancellation_target_owner = receipt.target_owner;
    out->cancellation_target_revision = receipt.target_revision;
    out->cancellation_close_claim_consumed = receipt.close_claim_consumed;
    out->cancellation_close_claim_retired = receipt.close_claim_retired;
    // The call defines the prices even when only one of them is working.
    // A new call changes the cover number but keeps the lot's exit number.
    const auto prices = orders->definition_prices(row);
    out->legs_definition_value_present = row.definition != nullptr;
    if (row.definition) {
        out->legs_definition_incarnation = row.exit_number ? row.exit_number : row.cover_number;
        out->legs_definition_revision = row.cover_number;
    }
    out->legs_definition_limit_price = prices.limit;
    out->legs_definition_stop_price = prices.stop;
    out->legs_definition_trail_points = prices.trail_points;
    out->legs_definition_trail_price = prices.trail_price;
    out->legs_definition_trail_offset = prices.trail_offset;
    out->legs_definition_profit_ticks = prices.profit_ticks;
    out->legs_definition_loss_ticks = prices.loss_ticks;
    out->legs_suspension_revival_definition_limit_price = kNaN;
    out->legs_suspension_revival_definition_stop_price = kNaN;
    out->legs_suspension_revival_definition_trail_points = kNaN;
    out->legs_suspension_revival_definition_trail_price = kNaN;
    out->legs_suspension_revival_definition_trail_offset = kNaN;
    out->legs_suspension_revival_definition_profit_ticks = kNaN;
    out->legs_suspension_revival_definition_loss_ticks = kNaN;
    out->legs_suspension_replacement_revival_definition_limit_price = kNaN;
    out->legs_suspension_replacement_revival_definition_stop_price = kNaN;
    out->legs_suspension_replacement_revival_definition_trail_points = kNaN;
    out->legs_suspension_replacement_revival_definition_trail_price = kNaN;
    out->legs_suspension_replacement_revival_definition_trail_offset = kNaN;
    out->legs_suspension_replacement_revival_definition_profit_ticks = kNaN;
    out->legs_suspension_replacement_revival_definition_loss_ticks = kNaN;
    out->legs_last_stage_revival_definition_limit_price = kNaN;
    out->legs_last_stage_revival_definition_stop_price = kNaN;
    out->legs_last_stage_revival_definition_trail_points = kNaN;
    out->legs_last_stage_revival_definition_trail_price = kNaN;
    out->legs_last_stage_revival_definition_trail_offset = kNaN;
    out->legs_last_stage_revival_definition_profit_ticks = kNaN;
    out->legs_last_stage_revival_definition_loss_ticks = kNaN;
    out->legs_suspension_window_best = out->legs_suspension_window_prefix = kNaN;
    out->legs_last_suspend_window_best = out->legs_last_suspend_window_prefix = kNaN;
    out->legs_last_observe_high = out->legs_last_observe_low = kNaN;
    out->legs_suspension_legs_item0 = out->legs_suspension_legs_item1 =
        out->legs_suspension_legs_item2 = UINT32_MAX;
    out->legs_last_suspend_legs_item0 = out->legs_last_suspend_legs_item1 =
        out->legs_last_suspend_legs_item2 = UINT32_MAX;
    out->legs_last_suspend_retire_item0 = out->legs_last_suspend_retire_item1 =
        out->legs_last_suspend_retire_item2 = UINT32_MAX;
    out->legs_last_restore_legs_item0 = out->legs_last_restore_legs_item1 =
        out->legs_last_restore_legs_item2 = UINT32_MAX;
    out->legs_last_cancel_legs_item0 = out->legs_last_cancel_legs_item1 =
        out->legs_last_cancel_legs_item2 = UINT32_MAX;
    return 0;
}

int PendingIntentView::last_bar_dual_entry_path() const noexcept {
    return owner_ ? owner_->last_bar_dual_entry_path_ : 0;
}

double PendingIntentView::trail_best_price() const noexcept {
    const auto* orders = link();
    const auto* run = orders ? orders->run_.get() : nullptr;
    return order_machine::trail_best_price(run ? &run->machine.state() : nullptr);
}


// L18 dependency adapter. L8c supplies the approved global prefix end and
// L6b-4 supplies the bound scratch directory. No sink text/curve API is
// involved: DESIGN 3.8 permits a second private unlinked scratch file.
void PineExecutionAdapter::preserve_position_tail_before_seal(
        std::size_t global_end, const std::string& scratch_directory) {
    auto* pine = pine_view_of(host_);
    if (!pine || global_end < pine->trades_.base() || global_end > pine->trades_.size()) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "invalid Pine position-tail seal prefix");
    }
    observe_position_tail_rows(); // never miss a row retired by the row source
    // The applied cycle change already emptied the spill. While flat
    // there is no position to preserve; retain its file for the next one.
    if (position_open_script_bar_ == std::numeric_limits<std::int64_t>::min()) return;
    detail::PositionTailBinding::preserve(position_tail_spill_, pine->trades_, global_end,
        position_open_script_bar_, scratch_directory,
        pine->cache_policy_for_run().position_tail_pages);
}

void PineExecutionAdapter::observe_position_tail_rows() {
    if (!position_tail_summary_) return;
    auto* pine = pine_view_of(host_);
    // Non-Pine hosts can amend rows without the Pine permutation seam.
    if (!pine) {
        position_tail_summary_->invalidate(PositionTailGuard::NonPineHost,
                                           PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
        return;
    }
    const auto& host = require_host();
    position_tail_summary_->observe(pine->trades_.base(), host.closed_trade_count(),
        [&](std::size_t index) -> Trade { return host.get_trade(static_cast<int>(index)); },
        PINEFORGE_POSITION_TAIL_DIAGNOSTICS{});
}

double PineStrategyHost::default_entry_qty(double fill_price) const {
    // TradingView does not validate this query's hypothetical price before
    // applying the declared sizing mode: fixed sizing ignores it, while
    // money sizing returns zero for NaN/zero and a signed grid quantity for
    // a negative price. Observation only: no order or driver state changes.
    if (config_.default_qty_type == static_cast<int>(QtyType::FIXED)) {
        return ::pine::orders::cut_units(config_.default_qty_value, link_.sizing_settings().step);
    }
    PineSizingSnapshot sizing;
    sizing.placement_evaluation = adapter_.history_evaluation_;
    sizing.fx = adapter_.staged_.account_fx;
    if (const auto point = detail::callback_point(*this)) {
        // Mark the account once at the tick-rounded signal. Use the chart
        // opening rate for both the equity budget and the cost per unit.
        sizing.mark = nearest_tick(point->price, adapter_.staged_.syminfo.mintick);
        sizing.fx = account_currency_fx_at(NativeExecutionConsumer::fx_time(point->decision.coordinate));
        sizing.strategy_equity = marked_equity_at(sizing.mark, sizing.fx);
        sizing.equity = sizing.strategy_equity;
    }
    if (!std::isfinite(fill_price)) return 0.0;
    const double rounded_price =
        nearest_tick(std::abs(fill_price), adapter_.staged_.syminfo.mintick);
    sizing.price = std::copysign(rounded_price, fill_price);
    return adapter_.default_sizing_units(sizing);
}

} // namespace pineforge::source

#include "exit_payload_codec.inc"

namespace pineforge::source {

// These definitions are appended so existing source citations
// keep their line numbers. Only the retained window is addressable; the
// original count and append digest remain the source hash's logical words.
const native_order::RequestHandle& OriginRoster::operator[](std::size_t global) const {
    if (global < base_ || global >= size()) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "origin roster read outside retained window");
    }
    return items_[global - base_];
}

void OriginRoster::append_positions_of(const native_order::RequestHandle& handle,
                                       std::vector<std::size_t>& out) const {
    visit_positions_of(handle, [&](std::size_t position) {
        out.push_back(position);
        return true;
    });
}

void OriginRoster::retire_before(std::size_t global) {
    if (global < base_ || global > size()) {
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                      "origin roster retirement outside retained window");
    }
    if (global == base_) return;
    // Commit the non-allocating edits first. A compaction allocation failure
    // may abort the run, but cannot leave the index using the previous base.
    for (auto at = positions_.begin(); at != positions_.end();) {
        auto& positions = at->second;
        const auto kept = std::lower_bound(positions.begin(), positions.end(), global);
        positions.erase(positions.begin(), kept);
        if (positions.empty()) {
            charge_.replace(positions.capacity() * sizeof(std::size_t), 0);
            at = positions_.erase(at);
        } else ++at;
    }
    items_.erase(items_.begin(), items_.begin() + static_cast<std::ptrdiff_t>(global - base_));
    base_ = global;
    charge_.compact(items_);
    if (items_.empty()) {
        decltype(positions_)(positions_.get_allocator()).swap(positions_);
        return;
    }
    // An old peak must not leave a historical vector, inner vector or bucket
    // allocation resident. Slack is bounded by the current retained window.
    for (auto& row : positions_) charge_.compact(row.second);
    if (positions_.bucket_count() / 4 > positions_.size())
        positions_.rehash(positions_.size());
}

PineExecutionAdapter::RetirementPopulation
PineExecutionAdapter::retirement_population() const {
    RetirementPopulation result;
    result.pending = pending_bracket_legs_.size() + pending_entries_.size()
        + delayed_market_orders_.size() + pending_same_bar_commands_.size()
        + source_shadow_pending_.size() + pending_coof_requests_.size()
        + pending_margin_revivals_.size() + anchored_relative_legs_.size();
    const auto owners = [&](const native_order::Request& request) {
        if (const auto* wait = std::get_if<native_order::WaitForApplied>(&request.owner))
            result.owners += wait->parent.incarnation != 0;
        else if (const auto* opening = std::get_if<native_order::BindOpening>(&request.owner))
            result.owners += opening->opening.incarnation != 0;
        else if (const auto* openings = std::get_if<native_order::BindOpenings>(&request.owner))
            visit_bound_openings(*openings,
                [&](std::uint64_t incarnation) { result.owners += incarnation != 0; });
    };
    for (const auto& leg : pending_bracket_legs_) owners(leg.request);
    for (const auto& entry : pending_entries_) owners(entry.request);
    for (const auto& order : delayed_market_orders_) owners(order.request);
    for (const auto& command : pending_same_bar_commands_) owners(command.request);
    for (const auto& request : pending_coof_requests_) owners(request.request);
    for (const auto& leg : anchored_relative_legs_) owners(leg.request);
    return result;
}

OriginRoster OriginRoster::from_retired(std::size_t count, std::uint64_t digest) {
    OriginRoster result;
    result.base_ = count;
    result.digest_ = digest;
    return result;
}

PineExecutionAdapter::CohortFacts::Record
PineExecutionAdapter::CohortFacts::retired_record() const noexcept {
    static_assert(sizeof(Record) == 40, "retired cohort scratch record");
    return {handle.value, cycle, origins.size(), origins.digest(), erased_opening_sides};
}

PineExecutionAdapter::CohortFacts
PineExecutionAdapter::CohortFacts::restore_record(const Record& row, bool /*arena_backed*/) {
    if (row.handle == 0 || static_cast<std::uint64_t>(
            static_cast<std::size_t>(row.origin_count)) != row.origin_count
        || row.erased_sides > 3) {
        ::pineforge::detail::raise_scratch_io_error(EIO, "scratch cohort invalid record");
    }
    CohortFacts facts;
    facts.handle.value = row.handle;
    facts.cycle = row.cycle;
    facts.origins = OriginRoster::from_retired(
        static_cast<std::size_t>(row.origin_count), row.origin_digest);
    facts.erased_opening_sides = static_cast<std::uint8_t>(row.erased_sides);
    return facts;
}

bool PineExecutionAdapter::CohortFacts::spillable() const noexcept {
    return origins.members().empty() && opened.empty() && live_units_by_origin.empty();
}

bool PineExecutionAdapter::CohortFacts::held() const noexcept {
    // Predicate and held-walk design credited to the contributor of external PR #458.
    return !opened.empty() || !live_units_by_origin.empty();
}

void PineExecutionAdapter::set_id_tables_directory(const std::string& directory) {
    if (!position_tail_summary_)
        position_tail_summary_ = std::make_shared<detail::AdapterPositionTailSummary>(
            host_ ? detail::run_consumer(*host_).link_windows() : CacheDefaults::LinkWindows{});
    position_tail_summary_->set_directory(directory);
}

void PineExecutionAdapter::count_live(const PlacementSnapshot& row, bool adding) noexcept {
    const auto change = [&](std::size_t slot) {
        auto& count = retired_row_scratch_.live_families[slot];
        if (adding) ++count;
        else { assert(count != 0); --count; }
    };
    change(static_cast<std::size_t>(row.family));
    if (row.family == PineOrderFamily::Order
        && !finite_positive(row.exit_levels.limit) && !finite_positive(row.exit_levels.stop))
        change(RetiredRowScratch::market_order_slot);
    // submit_or_replace initializes dynamic quantity only for !opening;
    // initialize_l4c_policy captures expansion only for an exit family.
    // A replacement may carry an immutable capture into any family. Include
    // it too: close_population never erases a capture; any later creation is
    // on an exit-family row, which already belongs to this policy population.
    if (!row.opening || row.family == PineOrderFamily::ExitLimit
        || row.family == PineOrderFamily::ExitStop || row.family == PineOrderFamily::ExitTrail
        || row.reservation_expansion.capture().has_value())
        change(RetiredRowScratch::exit_policy_slot);
}

bool PineExecutionAdapter::has_live_trail_policy() const noexcept {
    const auto& counts = retired_row_scratch_.live_families;
    return counts[static_cast<std::size_t>(PineOrderFamily::Entry)] != 0
        || counts[static_cast<std::size_t>(PineOrderFamily::ExitStop)] != 0
        || counts[static_cast<std::size_t>(PineOrderFamily::ExitTrail)] != 0;
}

// Original exact scans serve allocation failures and independent Debug checks.
int PineExecutionAdapter::scan_projected_pending_size(
        const PineExecutionAdapter& owner) {
    const int raw_count = owner.projected_raw_pending_size();
    int count = 0;
    for (int index = 0; index < raw_count; ++index) {
        const PlacementSnapshot* candidate = nullptr;
        native_order::RequestHandle handle;
        if (!owner.projected_raw_pending_at(index, candidate, handle) || !candidate) continue;
        bool duplicate = false;
        if (candidate->family == PineOrderFamily::ExitLimit
            || candidate->family == PineOrderFamily::ExitStop
            || candidate->family == PineOrderFamily::ExitTrail) {
            for (int prior = 0; prior < index; ++prior) {
                const PlacementSnapshot* earlier = nullptr;
                native_order::RequestHandle earlier_handle;
                if (owner.projected_raw_pending_at(prior, earlier, earlier_handle, true) && earlier
                    && same_projected_order(*candidate, *earlier)) {
                    duplicate = true;
                    break;
                }
            }
        }
        if (!duplicate && count != std::numeric_limits<int>::max()) ++count;
    }
    return count;
}

bool PineExecutionAdapter::scan_projected_pending_at(
        const PineExecutionAdapter& owner, int index, const PlacementSnapshot*& snapshot,
        native_order::RequestHandle& handle, int* raw_index) {
    snapshot = nullptr;
    handle = {};
    if (raw_index) *raw_index = -1;
    if (index < 0) return false;
    const int raw_count = owner.projected_raw_pending_size();
    int projected = 0;
    for (int raw = 0; raw < raw_count; ++raw) {
        const PlacementSnapshot* candidate = nullptr;
        native_order::RequestHandle candidate_handle;
        if (!owner.projected_raw_pending_at(raw, candidate, candidate_handle) || !candidate) continue;
        bool duplicate = false;
        if (candidate->family == PineOrderFamily::ExitLimit
            || candidate->family == PineOrderFamily::ExitStop
            || candidate->family == PineOrderFamily::ExitTrail) {
            for (int prior = 0; prior < raw; ++prior) {
                const PlacementSnapshot* earlier = nullptr;
                native_order::RequestHandle earlier_handle;
                if (owner.projected_raw_pending_at(prior, earlier, earlier_handle, true) && earlier
                    && same_projected_order(*candidate, *earlier)) {
                    duplicate = true;
                    break;
                }
            }
        }
        if (duplicate) continue;
        if (projected++ == index) {
            snapshot = candidate;
            handle = candidate_handle;
            if (raw_index) *raw_index = raw;
            return true;
        }
    }
    return false;
}

int PineExecutionAdapter::projected_pending_size() const {
    if (!ensure_projected_pending_index()) return scan_projected_pending_size(*this);
    const int count = static_cast<int>(projected_pending_count_);
#ifndef NDEBUG
    if (projected_raw_pending_size() <= 256)
        assert(count == scan_projected_pending_size(*this));
#endif
    return count;
}

bool PineExecutionAdapter::projected_pending_at(
        int index, const PlacementSnapshot*& snapshot,
        native_order::RequestHandle& handle) const {
    snapshot = nullptr;
    handle = {};
    bool found = false;
    if (index >= 0) {
        if (!ensure_projected_pending_index())
            return scan_projected_pending_at(*this, index, snapshot, handle);
        if (static_cast<std::size_t>(index) < projected_pending_count_)
            found = projected_raw_pending_at(
                projected_pending_indexes_[static_cast<std::size_t>(index)], snapshot, handle);
    }
#ifndef NDEBUG
    if (projected_raw_pending_size() <= 256) {
        const PlacementSnapshot* expected_snapshot = nullptr;
        native_order::RequestHandle expected_handle;
        const bool expected_found = scan_projected_pending_at(
            *this, index, expected_snapshot, expected_handle);
        assert(found == expected_found);
        assert(snapshot == expected_snapshot);
        assert(handle == expected_handle);
    }
#endif
    return found;
}

int PineExecutionAdapter::projected_pending_next(int index) const {
    if (!projected_pending_valid_) {
        const PlacementSnapshot* snapshot = nullptr;
        native_order::RequestHandle handle;
        int raw = -1;
        if (!scan_projected_pending_at(*this, index, snapshot, handle, &raw)) return -1;
        return projected_raw_pending_next(raw);
    }
    return projected_raw_pending_next(
        projected_pending_indexes_[static_cast<std::size_t>(index)]);
}

int PineExecutionAdapter::projected_raw_pending_next(int raw) const noexcept {
    // Stay on the scan for the whole observer call, including sibling merges.
    // The next independent accessor retries the index build.
    if (raw < 0) return -1;
    if (!projected_pending_valid_)
        return raw < projected_raw_pending_size() - 1 ? raw + 1 : -1;
    return projected_pending_indexes_[projected_pending_indexes_.size() / 2 + static_cast<std::size_t>(raw)];
}

} // namespace pineforge::source

namespace pineforge::source {

void PineExecutionAdapter::finish_retirement_phases() {
    const std::size_t base = detail::run_consumer(require_host()).closed_trade_prefix().base;
    if (exit_phase_final_ < base)
        throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                       "exit-phase fold precedes the sealed prefix");
    for (; exit_phase_final_ < base + trade_exit_phase_.size(); ++exit_phase_final_)
        exit_phase_digest_ = fold_exit_phase(exit_phase_digest_,
                                             trade_exit_phase_.at(exit_phase_final_ - base));
    detail::run_consumer(require_host()).finish_exit_phase_restart();
}

} // namespace pineforge::source

#include "pine_adapter_probe.hpp"

namespace pineforge::source::detail {

template<class Units>
CohortExposureFold fold_exposure_rows(const OriginRoster& origins,
                                      const Units& live_units_by_origin) {
    if (live_units_by_origin.empty() || origins.members().empty()) return {0.0, 0, 0};
    std::uint64_t steps = 0;
    std::uint8_t path = 1;
    double total = 0.0;
    const auto add = [&](double units) {
        if (std::isfinite(units) && units > 0.0) total += units;
    };
    const auto result = [&]() -> CohortExposureFold {
        return {std::isfinite(total) ? total : 0.0, steps, path};
    };
    if (origins.members().size() > 4 * live_units_by_origin.size() + 16) {
        // Positions are disjoint across incarnations and ascending within
        // each row. Sorting all occurrences restores the roster's order.
        struct Term { std::size_t position; double units; };
        Term buf[kCohortFoldStack];
        std::size_t n = 0;
        std::size_t mapped = 0;
        bool abandoned = false;
        for (const auto& unit : live_units_by_origin) {
            ++steps;
            const auto* positions = origins.positions_of(unit.first);
            if (!positions) continue;
            for (const auto position : *positions) {
                ++steps;
                ++mapped;
                if (n == kCohortFoldStack) {
                    abandoned = true;
                    continue;
                }
                buf[n++] = {position, unit.second};
            }
        }
        if (!abandoned) {
            std::sort(buf, buf + n, [](const Term& a, const Term& b) noexcept {
                return a.position < b.position;
            });
            // Deterministic sort charge: P * ceil(log2 P), zero for P <= 1.
            std::uint64_t levels = 0;
            for (auto remaining = n > 0 ? n - 1 : 0; remaining; remaining >>= 1)
                ++levels;
            steps += static_cast<std::uint64_t>(n) * levels;
            for (std::size_t i = 0; i < n; ++i) {
                ++steps;
                add(buf[i].units);
            }
            path = 2;
            return result();
        }
        // The partial stack gather is discarded. Comparing this charge with
        // M keeps either overflow completion bounded by the frozen selector.
        const auto mapped_count = static_cast<std::uint64_t>(mapped);
        const auto row_count =
            static_cast<std::uint64_t>(live_units_by_origin.size());
        // The selector has P + 1 passes. Each pass can inspect all R rows
        // and all P positions, including positions in exhausted rows.
        const auto charge_max = std::numeric_limits<std::uint64_t>::max();
        const auto charge_add = [charge_max](std::uint64_t left,
                                             std::uint64_t right) noexcept {
            return right > charge_max - left ? charge_max : left + right;
        };
        const auto charge_mul = [charge_max](std::uint64_t left,
                                             std::uint64_t right) noexcept {
            return left != 0 && right > charge_max / left
                ? charge_max : left * right;
        };
        const auto pass_count = mapped_count == charge_max
            ? charge_max : mapped_count + 1;
        const auto selector_charge =
            charge_mul(pass_count, charge_add(row_count, mapped_count));
        path = 3;
        if (static_cast<std::uint64_t>(origins.members().size()) >= selector_charge) {
            // Frozen selector, kept term-for-term so its acceptance-ordered
            // floating-point additions remain the old fold's additions.
            bool have_previous = false;
            std::size_t previous = 0;
            for (;;) {
                bool have_next = false;
                std::size_t next = 0;
                double units = 0.0;
                for (const auto& unit : live_units_by_origin) {
                    ++steps;
                    const auto* positions = origins.positions_of(unit.first);
                    if (!positions) continue;
                    for (const auto position : *positions) {
                        ++steps;
                        if (have_previous && position <= previous) continue;
                        if (!have_next || position < next) {
                            have_next = true;
                            next = position;
                            units = unit.second;
                        }
                        break;
                    }
                }
                if (!have_next) break;
                add(units);
                have_previous = true;
                previous = next;
            }
            return result();
        }
    }
    for (const auto& origin : origins) {
        ++steps;
        const auto unit = live_units_by_origin.find(origin.incarnation);
        if (unit == live_units_by_origin.end()) continue;
        add((*unit).second);
    }
    return result();
}

CohortExposureFold fold_cohort_exposure(
        const OriginRoster& origins,
        const std::unordered_map<std::uint64_t, double>& live_units_by_origin) noexcept {
    return fold_exposure_rows(origins, live_units_by_origin);
}

#ifdef PINEFORGE_COHORT_EXPOSURE_FIXTURES
template<class Units>
void verify_exposure_rows(const OriginRoster& origins, const Units& live_units_by_origin,
                          double actual) {
    // Frozen selector: deliberately independent of the production fold.
    double total = 0.0;
    // `live_units_by_origin` is a lookup table.  Quantities must follow the
    // cohort's deterministic source insertion order, never its hash buckets.
    // Only roster positions whose incarnation has a unit row can contribute:
    // step through just those, ascending, rather than the id's whole entry
    // history. Allocation-free (the pending-order readback calls this).
    bool have_previous = false;
    std::size_t previous = 0;
    for (;;) {
        bool have_next = false;
        std::size_t next = 0;
        double units = 0.0;
        for (const auto& unit : live_units_by_origin) {
            const auto* positions = origins.positions_of(unit.first);
            if (!positions) continue;
            for (const auto position : *positions) {
                if (have_previous && position <= previous) continue;
                if (!have_next || position < next) {
                    have_next = true;
                    next = position;
                    units = unit.second;
                }
                break;
            }
        }
        if (!have_next) break;
        if (std::isfinite(units) && units > 0.0) total += units;
        have_previous = true;
        previous = next;
    }
    const double expected = std::isfinite(total) && total > 0.0 ? total : 0.0;
    if (std::memcmp(&actual, &expected, sizeof expected) != 0) std::abort();
}
void verify_cohort_exposure(
        const OriginRoster& origins,
        const std::unordered_map<std::uint64_t, double>& live_units_by_origin,
        double actual) noexcept {
    verify_exposure_rows(origins, live_units_by_origin, actual);
}
#endif

LookupIndexCounts probe_lookup_index(const NativeHostCache* cache) noexcept {
    if (cache == nullptr || typeid(*cache) != typeid(AdapterLookupIndex)) return {};
    const auto& index = static_cast<const AdapterLookupIndex&>(*cache);
    LookupIndexCounts counts{true, index.unbound.size()};
    std::size_t kind = 0;
    for (const auto& by_origin : index.legs_by_origin) {
        counts.legs_by_origin_keys[kind] = by_origin.size();
        for (const auto& row : by_origin)
            counts.legs_by_origin_ids[kind] += row.second.size();
        ++kind;
    }
    counts.immediate_closes_keys = index.immediate_closes_by_bar.size();
    for (const auto& row : index.immediate_closes_by_bar)
        counts.immediate_closes_ids += row.second.size();
    return counts;
}

} // namespace pineforge::source::detail

namespace pineforge::source {

namespace {

void throw_named_refusal(const NativeRunSpec& spec,
                         NativeRunSpecValidation validation) {
    using E = NativeRunSpecError;
    using F = NativeRunSpecField;
    using P = native_calendar::TimeframePairing;
    // The lookup names a zone file or a database that it cannot read.
    if (validation.error == E::UnresolvedTimezone)
        (void)native_calendar::timezone_lookup_accepted(
            validation.field == F::Timezone ? spec.timezone : spec.chart_timezone);
    const bool intrabar_failure = validation.error == E::InvalidIntrabarPath
        && validation.field == F::IntrabarTimeframe;
    const bool pairing_failure = validation.error == E::IncompatibleTimeframes
        && (validation.field == F::ScriptTimeframe
            || validation.field == F::IntrabarTimeframe);
    if (!intrabar_failure && !pairing_failure) return;

    const auto* lower = spec.intrabar.lower();
    if (intrabar_failure && lower == nullptr) return;
    const auto script = native_calendar::parse_timeframe(spec.script_tf);
    if (!script) return;
    const std::string& source_tf = intrabar_failure ? lower->tf : spec.input_tf;
    const auto source = native_calendar::parse_timeframe(source_tf);
    if (!source) return;
    const char* reason = nullptr;
    std::string rule;
    // Describe the validator's own calendar pairing, including calendar
    // counts and second/minute pairs, without changing its admission.
    switch (native_calendar::compatibility(*source, *script).pairing) {
    case P::ScriptFiner:
        reason = intrabar_failure ? "script_finer_than_intrabar" : "script_finer_than_input";
        rule = "script timeframe '" + spec.script_tf + "' is finer than "
            + (intrabar_failure ? "intrabar" : "input") + " timeframe '" + source_tf + "'";
        break;
    case P::IndivisibleFixed:
        reason = intrabar_failure ? "intrabar_not_divisible" : "not_divisible";
        rule = spec.script_tf + " is not a multiple of " + source_tf;
        break;
    default:
        return;
    }

    RunFailureArgs args{
        {"option", validation.field == F::IntrabarTimeframe
            ? "intrabar_timeframe" : "script_timeframe"},
        {"input_tf", spec.input_tf}, {"script_tf", spec.script_tf}, {"reason", reason}};
    std::string text = "input timeframe '" + spec.input_tf
        + "' cannot build script timeframe '" + spec.script_tf + "'";
    if (lower != nullptr) {
        args.emplace_back("intrabar_tf", lower->tf);
        text += " using intrabar timeframe '" + lower->tf + "'";
    }
    text += " (" + rule + "); pass bars whose timeframe divides the script timeframe '"
        + spec.script_tf + "'";
    text += script->unit() == native_calendar::TimeframeUnit::Second
        ? ", for example 1-second bars." : ", for example 1-minute bars.";
    throw coded<std::logic_error>(RunFailureCode::run_options_rejected, args, text);
}

template<class Visit>
void visit_bound_openings(const native_order::BindOpenings& owner, const Visit& visit) {
    const auto* external = owner.external_openings.get();
    const auto count = native_order::opening_count(owner.openings, external);
    for (std::uint64_t i = 0; i < count; ++i) {
        native_order::RequestHandle member;
        detail::exit_scratch_check(native_order::opening_at(owner.openings, external, i, member));
        visit(member.incarnation);
    }
}

} // namespace

} // namespace pineforge::source

namespace pineforge::compat::pine {

namespace {
const native_calendar::SessionCalendar* timed_session(const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, "UTC");
    return calendar && !calendar->windows().empty() ? calendar : nullptr;
}
} // namespace

bool IntradayCap::has_timed_session(const std::string& session) {
    return timed_session(session) != nullptr;
}

std::int64_t IntradayCap::session_day_key(std::int64_t timestamp, const std::string& session,
                                         const std::string& timezone) {
    return session_day_key(timestamp, session, timezone, nullptr);
}

// Up to when the exchange's date stays `date`, the one of `timestamp`: its
// midnight, or the first instant that may have another offset. The time
// itself where neither is known.
static std::int64_t date_until(std::int64_t timestamp, std::int64_t date, const std::string& timezone,
                               const native_calendar::SessionCalendar& schedule) {
    using Limits = std::numeric_limits<std::int64_t>;
    if (date == Limits::min() || timestamp > Limits::max() - kMsPerDay) return timestamp;
    // exchange_day_key truncates to whole seconds, including before the epoch.
    const auto seconds = timestamp / 1000;
    auto until = Limits::max();
    std::int64_t offset = 0;
    if (!source::utc_day_zone(timezone)) {
        std::tm fields{};
        decompose_ms_local(seconds * 1000, timezone, fields);
        offset = fields.tm_gmtoff;
        until = native_calendar::offset_until(schedule, seconds * 1000);
    }
    const auto midnight = (date + 1) * kSecPerDay - offset;
    if (midnight > Limits::max() / 1000) return timestamp;
    until = std::min(until, midnight * 1000);
    return until <= 0 && until >= Limits::min() + 999 ? until - 999 : until;
}

std::int64_t IntradayCap::session_day_key(std::int64_t timestamp, const std::string& session,
                                         const std::string& timezone, DayCursor* cursor, bool own_date) {
    // Hours of a single date say themselves where its sessions begin.
    const auto listed = internal::TradingCalendarScope::corrected_day(timestamp, timezone, session);
    if (listed && listed->session_open) return *listed->session_open;
    if (listed) cursor = nullptr;
    const auto generation = cursor ? tz_util::ZoneRestoreScope::calendar_generation() : 0;
    if (!generation) cursor = nullptr;
    if (cursor && cursor->generation == generation
        && cursor->from <= timestamp && timestamp < cursor->until) return cursor->key;
    const auto* schedule = native_calendar::kept_calendar(session, timezone);
    if (!schedule) return exchange_day_key(timestamp, timezone);
    std::int64_t schedule_end = 0;
    const auto* calendar = &native_calendar::schedule_at(*schedule, timestamp, schedule_end);
    if (calendar->all_day()) {
        const auto key = exchange_day_key(timestamp, timezone);
        if (cursor) *cursor = {generation, timestamp,
            std::min(date_until(timestamp, key, timezone, *schedule), schedule_end), key};
        return key;
    }
    // The cycle locates the opens on the wall clock. The calendar assigns
    // an overnight cycle to the next listed trading date, even when its
    // evening and morning belong to different civil cycles.
    std::int64_t until = timestamp;
    const auto cycle = cursor ? internal::session_trading_day_index(timestamp, timezone, session, until)
                              : internal::session_trading_day_index(timestamp, timezone, session);
    if (own_date) {
        // Hours within one date have no evening before it. A bar ahead of the
        // opening counts for the date it trades on.
        const auto date = exchange_day_key(timestamp, timezone);
        // The cycle reads one offset for a whole UTC date. When the clocks change,
        // its midnight can be an hour away from the one at which the date changes.
        if (cursor) until = std::min(until, date_until(timestamp, date, timezone, *schedule));
        const auto& hours = schedule->on_day(date);
        if (date > cycle && !hours.windows().empty() && !native_calendar::extends_past_midnight(hours)) {
            const auto opens = wall_minute_ms(date * (kSecPerDay / 60) + hours.origin_minutes(), timezone);
            if (timestamp < opens) {
                const auto key = session_day_key(opens, session, timezone, cursor, own_date);
                // Every bar up to the opening has this key.
                if (cursor && cursor->from == opens) cursor->from = timestamp;
                return key;
            }
        }
    }
    auto day = cycle;
    if (!schedule->every_schedule([](const auto& hours) { return !native_calendar::splits_overnight(hours); })) {
        auto& memo = native_calendar::window_calendar_memo(*schedule);
        if (const auto resolved = native_calendar::session_day_at(*schedule, timestamp, memo))
            day = resolved->ordinal;
        // Friday's night and Sunday's are two sessions of one trading day.
        if (native_calendar::opens_both_evenings(*schedule)) day = cycle + 1;
        if (cursor) {
            const auto span = native_calendar::cycle_certificate(*schedule, timestamp, memo);
            until = span ? std::min(until, span->next_origin_ms) : timestamp;
        }
    } else if (listed && calendar->windows().size() > 1 && !session_grid_policy::has_restart(*calendar)
               && native_calendar::extends_past_midnight(*calendar)) {
        // Joined by U over a night, trading on a holiday goes on in the evening of the
        // next trading date. On TradingView the first flag and the fill limit do so.
        day = listed->date - internal::session_trading_date_shift_days(session);
    }
    // Only a comma starts another day for the daily limits.
    const auto& windows = calendar->windows();
    const auto opened = schedule->dated() ? native_calendar::opened_day(*schedule, timestamp)
        : native_calendar::ListedDay{calendar, cycle + 1, cycle * (kSecPerDay / 60) + calendar->origin_minutes()};
    std::int64_t key = day;
    for (std::size_t i = 1; i < windows.size(); ++i) {
        if (windows[i].separator_before() != ',') continue;
        const auto open = wall_minute_ms(opened.open_of(windows[i]), timezone);
        if (timestamp < open) until = std::min(until, open);
        key += day - (timestamp < open);
    }
    if (cursor) *cursor = {generation, timestamp, std::min(until, schedule_end), key};
    return key;
}

std::int64_t IntradayCap::exchange_day_key(std::int64_t timestamp_ms, const std::string& timezone) {
    const auto seconds = static_cast<std::time_t>(timestamp_ms / 1000);
    if (source::utc_day_zone(timezone)) {
        const auto secs = static_cast<std::int64_t>(seconds);
        return secs / 86400 - (secs % 86400 < 0);
    }
    // Several risk checks use the same bar open. Reuse that second's date
    // without extending it across an offset change or a midnight boundary.
    const std::string_view zone(timezone);
    thread_local std::array<char, 64> zone_bytes{};
    thread_local std::string_view previous_zone;
    thread_local std::optional<std::pair<std::time_t, std::int64_t>> previous_day;
    if (previous_day && previous_day->first == seconds && previous_zone == zone)
        return previous_day->second;

    std::tm fields{};
    const auto converted = source::libc_day_fields(timezone, false, seconds, fields);
    if (converted == source::DayFields::Unavailable) return std::numeric_limits<std::int64_t>::min();
    const auto day = native_calendar::native_civil_days(fields.tm_year + 1900, fields.tm_mon + 1,
                                                       fields.tm_mday);
    if (converted == source::DayFields::Local && zone.size() <= zone_bytes.size()) {
        if (previous_zone != zone) {
            std::copy(zone.begin(), zone.end(), zone_bytes.begin());
            previous_zone = {zone_bytes.data(), zone.size()};
        }
        previous_day.emplace(seconds, day);
    }
    return day;
}

} // namespace pineforge::compat::pine
