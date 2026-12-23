#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/store_memory.hpp>
#include <pineforge/detail/scratch_store.hpp>
#include <pineforge/detail/scratch_array.hpp>
#include <pineforge/detail/scratch_arena.hpp>
#include <pineforge/detail/ta_lookback.hpp>
#include <pineforge/execution_consumer.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/native_order_link.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/native_bar_views.hpp>
#include <pineforge/metrics_stream.hpp>
#include <pineforge/map_capacity.hpp>
#include "native_calendar_memo.hpp"
#include "native_selected_epoch.hpp"
#include "presentation_capture_window.hpp"
#include "runtime_ambient.hpp"
#include "native_calc_plan.hpp"
#include "run_cache_diagnostics.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>
#include "report_scratch.hpp"
#include "report_trade_rows.hpp"
#include "row_store.hpp"
namespace pineforge::report { struct LiveReportPatch; }
namespace pineforge::detail { struct NativeHistoryRegistryStats; struct StagedLot; struct LotTotals; }
namespace pineforge::detail { struct MapStoreHolder; struct MemoryRun; struct MemoryParts; }

namespace pineforge::detail {
class MemoryPlan {
public:
    StoreMemory::Limits limits{};
    TradeCachePolicy trade;
    CacheDefaults::NativeWindows native;
    CacheDefaults::LinkWindows link;
    CacheDefaults::DeskWindows desk;
    ScriptCachePolicy script;
    std::size_t pages = CacheDefaults::default_spill_bytes;
    std::size_t rows = StoreMemory::row_shares * 64 * 1024, total = 0;
};

// The host keeps its independent C++ settings across descriptor resets.
struct PendingWindows : CacheDefaults::LinkWindows {
    std::unique_ptr<MemoryPlan> plan;
    CacheDefaults::NativeWindows independent;
    std::array<bool, 64> named{}; // the kinds of the cache descriptor in force
};
} // namespace pineforge::detail
#define PINEFORGE_HAS_DEPENDENCY_SCRATCH_V1 1

namespace pineforge::native_order {
// Only an amount stated in the order is independent of the sizing quote.
inline bool has_explicit_units(const OrderIntent& intent) noexcept {
    const auto* reduce = std::get_if<Reduce>(&intent);
    return std::holds_alternative<Transact>(intent) || std::holds_alternative<ReverseTo>(intent)
        || (reduce && std::holds_alternative<ExplicitUnits>(reduce->size));
}
}

namespace pineforge {
inline namespace engine_script_run_v23 {
class LiveReportAccumulator;
// Lookup state a host derives from its own bookkeeping and cannot keep in its
// own object -- a generated script's ABI fixes that object's layout -- parked
// with the consumer that serves the host (the host bookkeeping index cache). The consumer owns
// it for the host, drops it at every run begin, so it never outlives the run
// it was built over, and never reads it: nothing in it is hashed, recorded or
// otherwise observable, and the host verifies whatever it reads back.
class NativeHostCache {
public:
    NativeHostCache() = default;
    // `kind` names the host's cache type, so the host recognizes its own
    // cache with one comparison instead of a dynamic_cast (the per-pump state cache: it
    // reads one every bar). Any address the host owns will do; the consumer
    // never reads it.
    explicit NativeHostCache(const void* kind) noexcept : kind_(kind) {}
    NativeHostCache(const NativeHostCache&) = delete;
    NativeHostCache& operator=(const NativeHostCache&) = delete;
    virtual ~NativeHostCache() = default;
    // How many lookups the cache answered in place of the host's own scan.
    virtual std::uint64_t answered() const noexcept = 0;
    const void* kind() const noexcept { return kind_; }

private:
    const void* kind_ = nullptr;
};
// Opaque run state a host cannot rebuild by scanning, parked with the consumer
// that serves it. Unlike NativeHostCache, which only shortcuts a scan the host
// can repeat, the slot is mandatory: no switch, no fallback, and the host
// allocates before it adopts, so an allocation failure surfaces in the host and
// never silently drops the state. The consumer owns it through an ordinary
// unique_ptr (no callback), drops it at every admitted run begin, and never
// reads, hashes or records it: a host whose state is trading state folds it
// itself.
class NativeHostState {
public:
    // `kind` names the host's state type, so the host recognizes its own state
    // with one comparison instead of a dynamic_cast. Any address the host owns
    // will do; the consumer never reads it.
    explicit NativeHostState(const void* kind) noexcept : kind_(kind) {}
    NativeHostState(const NativeHostState&) = delete;
    NativeHostState& operator=(const NativeHostState&) = delete;
    NativeHostState(NativeHostState&&) = delete;
    NativeHostState& operator=(NativeHostState&&) = delete;
    virtual ~NativeHostState() noexcept = default;
    const void* kind() const noexcept { return kind_; }

private:
    const void* kind_;
};
// The journal window's stress switch (NativeExecutionConsumer::
// set_retire_every_point): a build compiled with
// -DPINEFORGE_STRESS_RETIRE_EVERY_POINT starts every consumer with it on, so a
// harness that cannot reach the consumer -- the corpus, the kernel battery --
// runs every Window run retiring at every driver point. Off in every shipped
// build.
#ifdef PINEFORGE_STRESS_RETIRE_EVERY_POINT
inline constexpr bool kRetireEveryPointDefault = true;
#else
inline constexpr bool kRetireEveryPointDefault = false;
#endif

class NativeExecutionConsumer final : public NativeRunDispatch {
    friend class ::pineforge::NativeOrderLink;
    // Declared first so embedded cache registrations detach before this sink
    // dies. Its destructor also detaches the engine's longer-lived ledger.
    detail::RunCacheDiagnostics run_cache_diagnostics_;
    // Observational run notices only: never execution inputs or hash state.
    std::map<std::pair<int, std::string>, std::string> run_warning_records_;
    std::string run_warnings_json_ = "[]";
    bool run_warnings_unavailable_ = false;
    // Creation-time run policy, captured before the derived host constructs
    // script state. A run reset never adopts another host's thread default.
    const std::unique_ptr<detail::ListLimits> list_limits_{new detail::ListLimits(detail::newborn_list_limits())};
public:
    static int report_cache_stats(const BacktestEngine& engine,
                                  std::uint64_t* resident_bytes,
                                  std::uint64_t* allocation_bypass_count) noexcept;
    enum class CommandScratchBinding : std::size_t {
        Trade, Dependency, Book, Exit, Count
    };
    // Source services retain their borrowed bindings' owner through teardown.
    // Trade/Dependency/Book use the typed run workspaces below; Exit retains its
    // existing source service. These own storage, not a second broker state.
    void retain_command_scratch_owner(CommandScratchBinding,
                                      std::shared_ptr<void> owner) noexcept;

    // Run setup installs one production workspace in the named borrowed slot.
    // Only Trade, Dependency and Book are run workspaces; Exit retains its existing
    // source-owned service above. No store is created by a command or accessor.
    void provision_run_command_scratch(CommandScratchBinding, detail::ScratchKeyOrder,
                                       detail::CommandScratchStore*& borrower);
    struct CommandScratchSnapshot {
        detail::ScratchStatus status = detail::ScratchStatus::ok;
        std::uint64_t digest = 0;
        // Failure transport only, not logical durable store state/hash input.
        std::optional<detail::ReportScratchIoError> failure;
    };
    // After release, this is the exact state_digest previously read from the
    // live store. It preserves existing post-run hash bytes without a backing.
    std::optional<CommandScratchSnapshot> released_command_scratch(
        CommandScratchBinding) const noexcept;
    // Surface carried backing failures before callers fold a released digest.
    void rethrow_released_command_scratch_failure(CommandScratchBinding binding) const {
        const auto released = released_command_scratch(binding);
        if (released && released->status == detail::ScratchStatus::io_error)
            detail::rethrow_carried_scratch_failure(
                released->failure ? &*released->failure : nullptr);
    }

    // The digests the spec fold takes of the run spec's three bar arrays
    // (intrabar path, declared series, auxiliary feed). See spec_bar_digests_.
    struct SpecBarDigests {
        std::uint64_t intrabar = 0;
        std::uint64_t subscriptions = 0;
        std::uint64_t auxiliary = 0;
        std::uint64_t instruments = 0;
    };

    bool is_native() const noexcept override { return true; }
    void refuse_source_mutation(const char* operation) override;
    bool stage_account_currency_fx_series(const std::vector<std::int64_t>& timestamps,
                                          const std::vector<double>& rates) override;
    // Whether that setter holds a series, as opposed to rates the host itself worked out.
    bool caller_rate_series() const noexcept { return staged_ingress_fx_; }
    // A fill, look or calculation keeps its chart bar's opening quote,
    // even when its execution time reaches the next opening boundary.
    template<class ChartPoint>
    static constexpr std::int64_t fx_time(const ChartPoint& point) noexcept {
        return point.open_ms;
    }

    // The incoming callback belongs to its own bucket. Once it returns,
    // the walk and report may still be sealing the previous bucket.
    std::int64_t active_fx_time(std::int64_t presented_ms) const noexcept {
        if (script_.has_data && !input_callback_context_) return fx_time(script_.interval);
        if (accepted_input_) return fx_time(accepted_input_->context.script_interval);
        return current_input_open_ ? fx_time(callback_context_.coordinate) : presented_ms;
    }
    uint64_t continuation_hash() const noexcept override;
    std::uint64_t script_hash(std::uint64_t prefix) const noexcept;
    uint64_t order_fill_digest(const BacktestEngine& engine) const;

    // Installed at run begin by an adapter that owns a chart partition. A
    // period that opens before `first_ms` is no chart bar.
    // Empty leaves all nominal calendar and completion paths unchanged.
    void set_script_period_source(std::shared_ptr<TimeframeAggregator::PeriodSource>,
                                  const Bar* bars, std::size_t n, std::int64_t first_ms);
    // A path preview uses the same daily feed clock as execution.
    using DayLabels = std::vector<std::pair<std::int64_t, std::int64_t>>;
    static DayLabels resolve_day_labels(const BacktestEngine& engine,
        const native_calendar::SessionCalendar& calendar, const native_calendar::Timeframe& timeframe,
        const Bar* input, int count);
    static DayLabels resolve_day_labels(const native_calendar::SessionCalendar& calendar,
        const native_calendar::Timeframe& timeframe, const Bar* input, int count,
        std::size_t days, const std::function<std::int64_t(std::size_t)>& stamp);
    // The chart bars of these inputs that open with a later day than their period
    // (native_calendar::first_day_open).
    static DayLabels first_day_labels(const native_calendar::SessionCalendar& calendar,
        const native_calendar::Timeframe& input_tf, const native_calendar::Timeframe& chart,
        const SymInfo* symbol, const Bar* input, int count, native_calendar::SessionDayMemo& memo);
    // One table of them all: the chart's own bars lead, then the daily feed, then
    // `joined`, the first_day_labels. A bar belongs to the range in which it opens
    // by the calendar and by `joined`. An own bar or a stamp of the feed on the
    // other side of a bound would move it, so that one is left out. `range` can be null.
    static DayLabels merge_day_labels(const DayLabels& own, const DayLabels& feed,
        const DayLabels& joined, const pf_selected_window_config_v1* range);
    static std::int64_t chart_label(const DayLabels& labels, std::int64_t open);
    // The labels of this run's chart bars. Weeks and months have them before the
    // host's begin, days only after it: it can still hand in the feed that dates them.
    DayLabels run_day_labels(const BacktestEngine& engine, const Bar* input, int count) const;
    // The source and a daily request can label the same calendar
    // interval differently. Keep their clocks independent.
    void stage_chart_labels(DayLabels labels, std::vector<Bar> chart_only = {}) {
        pending_bar_views_.chart_labels = std::move(labels);
        pending_bar_views_.chart_only = std::move(chart_only);
    }
    // How many chart bars without input run. The one that the start of a range cuts does not.
    std::size_t chart_only_bars() const;
    // When the first of them behind `time` opens.
    std::optional<std::int64_t> chart_only_after(std::int64_t time) const {
        const auto& bars = active_bar_views_.chart_only;
        const auto bar = std::upper_bound(bars.begin(), bars.end(), time,
            [](std::int64_t at, const Bar& later) { return at < later.timestamp; });
        if (bar == bars.end()) return std::nullopt;
        return bar->timestamp;
    }
    // When the last of them before `time` opens.
    std::optional<std::int64_t> chart_only_before(std::int64_t time) const {
        const auto& bars = active_bar_views_.chart_only;
        const auto bar = std::lower_bound(bars.begin(), bars.end(), time,
            [](const Bar& earlier, std::int64_t at) { return earlier.timestamp < at; });
        if (bar == bars.begin()) return std::nullopt;
        return (bar - 1)->timestamp;
    }
    std::int64_t chart_open_for(std::int64_t script_open) const;
    // Whether trading is left in the chart bar of a batch's last input, behind
    // that input (script_trading_ends). Such a bar is not calculated.
    bool script_tail_open(std::int64_t final_input_ms) const;
    // The symbol whose days off and short days can end a chart bar, or null.
    const SymInfo* listed_symbol() const noexcept {
        return downcast_host_ ? &downcast_host_->syminfo_ : nullptr;
    }
    // Run-begin opt-in: calculate that bar all the same. A host asks for it
    // when it knows that the bar is over: it holds the whole bar or a later
    // input, or a dated schedule closes earlier than the repeating calendar.
    bool include_batch_script_tail(std::int64_t final_input_ms);
    // Run-begin opt-in: the batch takes only the first inputs that it was handed.
    void end_batch_after(std::size_t inputs) noexcept { batch_inputs_ = static_cast<int>(inputs); }
    // Read-only chart population over the admitted native intervals. Counts
    // lazy boundary seals and a final natural close or opted-in batch tail,
    // independently of the request-completion preview.
    std::optional<std::size_t> batch_script_population(const Bar*, std::size_t) const;
    // The opening of the last chart bar over these inputs that is calculated.
    // The bar that a stream still builds is calculated later, so it counts.
    std::optional<std::int64_t> last_script_open(const Bar*, std::size_t) const;
    std::optional<native_calendar::NativeInterval> script_period_interval(
            std::int64_t stamp) const {
        return script_period_.source ? script_interval_at(stamp) : std::nullopt;
    }
    // The configured calendar span, including a known timeframe whose
    // execution uses raw passthrough labels. Does not change that partition.
    std::optional<native_calendar::NativeInterval> script_calendar_interval(
        std::int64_t stamp) const;
    // The interval of an input, before the run has accepted any.
    std::optional<native_calendar::NativeInterval> input_calendar_interval(
            std::int64_t stamp) const {
        return input_interval_at(stamp);
    }
    // `slot` is that of the row at `stamp`: the same, ended where the row itself ends.
    native_calendar::NativeInterval ended_with_row(const native_calendar::NativeInterval& slot,
                                                   std::int64_t stamp) const {
        return native_calendar::ended_with_row(slot, stamp, input_tf_, calendar_, listed_symbol());
    }
    // Day edges a clipped opening bar shares with the bar after it.
    native_calendar::ClippedDayEdges script_clipped_day_edges(std::int64_t stamp) const {
        return native_calendar::clipped_day_edges(calendar_, script_tf_, stamp, calendar_memo_);
    }
    // Only accepted CONFIRMED input supplies a completion horizon. A tick
    // callback cannot turn its still-open slot into a completed observation.
    std::optional<native_calendar::NativeInterval> accepted_input_interval(
        std::int64_t stamp) const {
        const auto* latest = accepted_input_
            ? &accepted_input_->context.input_interval
            : last_accepted_input_ ? &*last_accepted_input_ : nullptr;
        if (latest && ((accepted_input_ && stamp == accepted_input_->stamp)
                       || native_confirmed_bar_label_admitted(*latest, stamp)))
            return completion_input_interval(*latest);
        if (!latest || stamp > latest->open_ms) return std::nullopt;
        const auto interval = input_interval_at(stamp);
        return interval ? completion_input_interval(*interval) : std::nullopt;
    }
    std::optional<native_calendar::NativeInterval> accepted_completion_interval() const {
        const auto* latest = accepted_input_
            ? &accepted_input_->context.input_interval
            : last_accepted_input_ ? &*last_accepted_input_ : nullptr;
        return latest ? completion_input_interval(*latest) : std::nullopt;
    }

    template<class Dispatch>
    auto with_run_scopes(BacktestEngine& engine, NativeFailureOperation operation,
                         Dispatch dispatch) -> decltype(dispatch());
    void run_simple(NativeStrategyHost& engine, const Bar* bars, int n) override;
    void run_tf(NativeStrategyHost& engine,
                const Bar* input_bars, int n_input,
                const std::string& input_tf,
                const std::string& script_tf,
                int bar_magnifier,
                int magnifier_samples,
                MagnifierDistribution magnifier_dist) override;
    void run_rich(NativeStrategyHost& engine,
                  const Bar* input_bars, int n_input,
                  const std::string& input_tf,
                  const std::string& script_tf,
                  const std::unordered_map<std::string, std::string>& inputs,
                  const SymInfo& syminfo,
                  const void* overrides,
                  int bar_magnifier,
                  int magnifier_samples,
                  MagnifierDistribution magnifier_dist) override;

    bool stream_begin(NativeStrategyHost& engine,
                      const Bar* warmup_bars, int n_warmup,
                      const std::string& input_tf,
                      const std::string& script_tf) override;
    bool stream_push_bar(NativeStrategyHost& engine, const Bar& bar) override;
    bool stream_push_tick(NativeStrategyHost& engine, const TradeTick& tick) override;
    bool stream_push_calculation(BacktestEngine& owner, double price, std::int64_t time) { return NativeRunDispatch::stream_push_calculation(owner, price, time); }
    bool stream_push_calculation(NativeStrategyHost& engine, double price, int64_t timestamp_ms) override;
    bool stream_push_ticks(NativeStrategyHost& engine, const TradeTick* ticks, int n) override;
    bool stream_push_c_ticks(BacktestEngine&, const pf_trade_tick_t*, int);
    bool stream_advance_time(NativeStrategyHost& engine, int64_t timestamp_ms) override;
    bool stream_end(NativeStrategyHost& engine, bool finalize_partial_input_bar) override;

    NativeSetupResult configure(NativeStrategyHost& engine, const NativeRunSpec& spec);
    // The same configure on a spec the caller gives up: it is judged in
    // place and moved into Ready only when Applied, so nothing is copied and
    // a refusal leaves the caller its own (normalized) object.
    NativeSetupResult configure(NativeStrategyHost& engine, NativeRunSpec&& spec);
    NativeSetupResult configure_shared(NativeStrategyHost& engine, std::shared_ptr<NativeRunSpec> spec);
    NativeFxCurveSetupResult configure_fx_curve(const NativeFxCurve& curve);
    NativeFxCurveSetupResult configure_fx_pairs(const std::int64_t*, std::size_t, const double*, std::size_t);
    // One named result, so the view is built in the caller's slot.
    NativeStateView view() const {
        NativeStateView v;
        v.consumed_high_water = consumed_high_water_;
        v.decision_floor_ms = decision_floor();
        // running_spec_ is non-null exactly while state_ holds NativeRunning
        // (see cache_running_policy), whose spec it points at: the view the
        // lifecycle probe builds for that alternative, without walking the
        // variant first.
        if (running_spec_) {
            v.kind = NativeLifecycleKind::Running;
            v.spec = running_spec_;
            v.phase = std::get_if<NativeRunning>(&state_)->phase;
        } else {
            probe_lifecycle(v);
        }
        return v;
    }
    void probe_lifecycle(NativeStateView& v) const;
    // The running run's chart timeframe as it was read at the configuration;
    // null outside a run and where none was detected.
    const native_calendar::Timeframe* running_chart_timeframe() const noexcept {
        return running_spec_ && script_tf_.valid() ? &script_tf_ : nullptr;
    }
    // view()'s kind, spec and phase, read in place (the per-pump state cache): the
    // running run's own fields, or the lifecycle probe's answer. A host that
    // needs one field reads it here instead of building the whole view
    // (NativeStrategyHost::native_state, out of line and by value). running()
    // is the branch view() takes.
    bool running() const noexcept { return running_spec_ != nullptr; }
    std::shared_ptr<detail::ScratchRun> scratch_run() const noexcept;
    std::shared_ptr<detail::MapStoreHolder> script_store() const noexcept;
    const CacheDefaults& cache_policy_config() const noexcept { return cache_policy_config_; }
    static void set_row_store_bytes(BacktestEngine& engine, std::size_t bytes) {
        bound(engine).attempt_->row_store_bytes = bytes;
    }
    internal::RowStores& row_stores() noexcept { return attempt_->rows; }
    const internal::RowStores& row_stores() const noexcept { return attempt_->rows; }
    bool row_capacity_within_limit(const BacktestEngine& engine) const noexcept {
        const auto& r = row_stores();
        return engine.equity_curve_.capacity() <= r.equity.capacity(r.bytes)
            && engine.broker_state_hashes_.capacity() <= r.hashes.capacity(r.bytes)
            && engine.output_open_ms_.capacity() <= r.opens.capacity(r.bytes)
            && engine.output_close_ms_.capacity() <= r.ends.capacity(r.bytes);
    }
    std::pair<std::size_t, std::size_t> placement_row_counts() const noexcept;
    const CacheDefaults& cache_policy_for_run() const noexcept {
        return cache_policy_preparing_ ? attempt_->cache : cache_policy_run_;
    }
    void set_cache_policy_config(const CacheDefaults& policy,
                                 std::unique_ptr<detail::MemoryPlan> plan = {},
                                 const std::array<bool, 64>& named = {}) noexcept {
        auto& native = requests_.instance_->configured;
        if (link_config_->plan) native = link_config_->independent;
        if (plan) link_config_->independent = std::exchange(native, plan->native);
        link_config_->plan = std::move(plan);
        link_config_->named = named;
        cache_policy_config_ = policy;
    }

    const TradeCachePolicy& trade_cache_policy_for_run() const noexcept {
        return cache_policy_preparing_ ? attempt_->trade : trade_cache_run_;
    }
    void set_trade_cache_policy_config(const TradeCachePolicy& policy) noexcept {
        trade_cache_config_ = policy;
    }
    const CacheDefaults::LinkWindows& link_windows() const noexcept {
        return cache_policy_preparing_ ? attempt_->link : *link_run_;
    }
    void set_link_windows(const CacheDefaults::LinkWindows& windows) noexcept {
        static_cast<CacheDefaults::LinkWindows&>(*link_config_) = windows;
    }
    const ScratchIoPolicy& scratch_io_policy_config() const noexcept {
        return scratch_io_policy_config_;
    }
    const ScratchIoPolicy& scratch_io_policy_for_run() const noexcept {
        return cache_policy_preparing_ ? scratch_io_policy_attempt_ : scratch_io_policy_run_;
    }
    void set_scratch_io_policy_config(const ScratchIoPolicy& policy) noexcept {
        scratch_io_policy_config_ = policy;
    }
    bool scratch_policy_setter_busy() const noexcept {
        return preparing_begin_ || cache_policy_preparing_ || in_callback_
            || processing_input_ || in_attempt_call_ || running();
    }
    // Whether the configured spec's script bars are buckets gathered from its
    // input under the resolved pairing (native_aggregates_input_bars).
    bool aggregates_input() const noexcept {
        return native_calendar::pairing_aggregates(pairing_);
    }
    // Whether the run makes its script bars from the input at all. Rows that
    // cross the bounds of those bars count here too.
    bool joins_input() const noexcept {
        return aggregates_input()
            || pairing_.pairing == native_calendar::TimeframePairing::IndivisibleFixed;
    }
    NativeLifecycleKind state_kind() const {
        return running_spec_ ? NativeLifecycleKind::Running : view().kind;
    }
    const NativeRunSpec* state_spec() const {
        return running_spec_ ? running_spec_ : view().spec;
    }
    NativeRunPhase state_phase() const {
        return running_spec_ ? std::get_if<NativeRunning>(&state_)->phase : view().phase;
    }
    // The leg order this run walks over `bar`: the declared
    // NativeRunSpec::path_order, and the open-proximity rule under Auto or
    // before a spec is configured. It is the order the confirmed-bar driver
    // walks, and the one a question asked from a host callback is answered
    // in (NativeStrategyHost::declare_opened_lot_entry_bar_mask).
    bool path_high_first(const Bar& bar) const;
    native_order::SubmitResult submit(NativeStrategyHost& engine, const native_order::Request& request);
    native_order::ReplaceResult replace(NativeStrategyHost& engine,
                                        const native_order::RequestHandle& target,
                                        const native_order::Request& request,
                                        native_order::ReplaceOptions options = {});
    native_order::SubmitResult submit_market(NativeStrategyHost& engine,
                                             const native_order::Request& request);
    native_order::ReplaceResult replace_market(NativeStrategyHost& engine,
                                               const native_order::RequestHandle& target,
                                               const native_order::Request& request);
    native_order::CancelResult cancel(NativeStrategyHost& engine,
                                      const native_order::RequestHandle& target);
    std::vector<NativeWorkingRequest> working_requests() const;
    std::size_t cancel_all(NativeStrategyHost& engine);
    std::size_t cancel_where(NativeStrategyHost& engine, std::string_view text,
                             NativeRequestField field = NativeRequestField::Comment);
    native_order::CohortHandle cohort_open(NativeStrategyHost& engine);
    void cohort_add(NativeStrategyHost& engine, native_order::CohortHandle cohort,
                    native_order::RequestHandle origin);
    void cohort_remove(NativeStrategyHost& engine, native_order::CohortHandle cohort,
                       native_order::RequestHandle origin);
    std::optional<NativeCurrentPointView> current_execution_point() const {
        if (const auto* point = current_point()) return *point;
        return std::nullopt;
    }
    // The point current_execution_point() copies, read in place (the
    // per-pump state cache): the callback's frame, or null. It holds for the callback that
    // asked -- a host's commands and current executions inside one callback
    // leave its frame as it is -- and a caller reads it there.
    const NativeCurrentPointView* current_point() const noexcept {
        if (!in_callback_ || !current_frame_ || !std::holds_alternative<NativeRunning>(state_))
            return nullptr;
        return published_point_ ? published_point_ : &current_frame_->point;
    }
    double calculation_price(double chart_price) const noexcept {
        // Only a separate decision (CalculationScope) replaces the chart
        // price. An ordinary calculation publishes the driver's own point.
        return published_point_ && current_frame_ && published_point_ != &current_frame_->point
            ? published_point_->price : chart_price;
    }
    double report_price(double chart_close) const noexcept {
        // A print can move the forming bar without another calculation.
        return has_forming_ ? forming_.close : chart_close;
    }
    // The input bar in progress, or null. It takes a print after the print's callbacks.
    const Bar* forming_input() const noexcept { return has_forming_ ? &forming_ : nullptr; }
    // Whether a script bar still waits for its calculation when an input of the one that
    // opens at `next_open_ms` comes. That input seals it (seal_stale_script).
    bool script_waits(std::int64_t next_open_ms) const noexcept;
    // A calculation can share an execution's callback. Present its decision
    // to host reads without changing the anchor commands execute against.
    class CalculationScope {
    public:
        explicit CalculationScope(NativeExecutionConsumer& consumer)
            : consumer_(consumer), point_(consumer.current_frame_.value().point),
              previous_(consumer.published_point_) {
            point_.decision.coordinate.provenance = NativePriceProvenance::Calculation;
            consumer_.published_point_ = &point_;
        }
        ~CalculationScope() { consumer_.published_point_ = previous_; }
        CalculationScope(const CalculationScope&) = delete;
        CalculationScope& operator=(const CalculationScope&) = delete;

    private:
        NativeExecutionConsumer& consumer_;
        NativeCurrentPointView point_;
        const NativeCurrentPointView* previous_;
    };
    // The existing publication points at the calculation only for the
    // duration of its body. An applied-event callback owns a separate frame.
    class CalculationBody {
    public:
        explicit CalculationBody(NativeExecutionConsumer& run) noexcept
            : run_(run), prior_(run.published_point_) {
            run_.published_point_ = run_.current_point();
        }
        ~CalculationBody() { run_.published_point_ = prior_; }
        CalculationBody(const CalculationBody&) = delete;
        CalculationBody& operator=(const CalculationBody&) = delete;
    private:
        NativeExecutionConsumer& run_;
        const NativeCurrentPointView* prior_;
    };
    bool in_run_begin() const noexcept { return in_run_begin_; }
    bool calculating() const noexcept {
        return published_point_ &&
            (callback_phase_ == CallbackPhase::Bar || callback_phase_ == CallbackPhase::Tick);
    }
    const order_machine::State* order_state() const noexcept {
        return orders_ ? &orders_->state() : nullptr;
    }
    std::optional<NativeTrailState> trail_state(
        const NativeStrategyHost& engine, const native_order::RequestHandle& target) const;
    NativeCurrentExecutionPreview inspect_current_execution(
        const NativeStrategyHost& engine, const NativeCurrentExecution& command,
        detail::ScratchArray<double>* profits = nullptr) const;
    NativeCurrentExecutionResult execute_current(
        NativeStrategyHost& engine, const NativeCurrentExecution& command);
    static execution::Result import_settlement(const BacktestEngine&, execution::Result);
    static const NativeOrderLink* settlement_book(const BacktestEngine& engine) {
        if (!engine.execution_consumer_slot_.ptr) return nullptr;
        const auto& consumer = bound(engine);
        return consumer.running() ? consumer.orders_.get() : nullptr;
    }
    // A host that owns its book reports the decisions it already made.
    // These journal writes never enqueue a second working order.
    struct OrderSource {
        std::size_t label;
        std::int64_t steps;
    };
    void stage_order_acceptance(native_order::RequestDefinition, OrderSource);
    native_order::DefinitionRef take_order_acceptance(NativeStrategyHost&, std::uint64_t place,
                                                      OrderSource* source = nullptr);
    native_order::Birth publish_accepted_order(NativeStrategyHost&,
                                               const std::shared_ptr<native_order::RequestDefinition>&);
    void publish_activation(NativeStrategyHost&, native_order::ActivatedEvent event);
    void publish_refused_match(NativeStrategyHost&, const native_order::ExecutionAppliedEvent& match);
    using SettlementWriter = std::function<void(const native_order::ExecutionAppliedEvent&,
                                                const NativeDecisionContext&)>;
    using ChildOrder = std::function<std::shared_ptr<native_order::RequestDefinition>(std::size_t)>;
    using ChildBirth = std::function<native_order::Birth(std::size_t)>;
    void publish_settled_execution(NativeStrategyHost& engine,
                                   native_order::ExecutionAppliedEvent event, double execution_fx,
                                   std::size_t child_count = 0,
                                   const ChildOrder& child_at = {},
                                   const std::optional<native_order::MarginCallEvent>& call = {},
                                   const SettlementWriter& write = {},
                                   const ChildBirth& birth_at = {});
    // A host that settles its fills itself brings a workspace for its trades
    // when the run begins. A fill settled inside its calculation is told at once.
    bool settles_itself() const noexcept {
        return run_command_scratch_[static_cast<std::size_t>(CommandScratchBinding::Trade)] != nullptr;
    }
    void publish_cancelled_order(NativeStrategyHost&, native_order::DefinitionRef definition,
                                 native_order::CancelReason reason);
    // Compatibility boundary for the ledger writer. The machine's account
    // already observed each cut in Money::booked before publication.
    bool has_position_margin() const noexcept { return false; }
    void observe_margin_cut(const BacktestEngine&, const detail::StagedLot*, std::size_t,
                            std::size_t, double, double, double) {}
    // Retirement can still refer to the last opened cycle after its final
    // lot closes. The allocator already carries that history across flat.
    static std::int64_t last_opened_cycle(const BacktestEngine& engine) noexcept {
        return engine.next_position_cycle_seq_ - 1;
    }
    // Derive both position and step count from the physical lots.
    static order_action::BookSteps book_steps(const BacktestEngine& engine,
            std::optional<double> grid) {
        return order_action::BookSteps::from(engine.pyramid_entries_, grid.value_or(0.0));
    }
    NativePhysicalPosition position(const BacktestEngine& engine) const;
private:
    static NativePhysicalPosition position_from_totals(const BacktestEngine& engine, double units,
            const order_machine::EntryValue& entries) {
        NativePhysicalPosition out;
        const auto n = engine.pyramid_entries_.size();
        out.lot_count = n;
        if (n == 0) return out;
        if (n == 1) {
            const auto& lot = engine.pyramid_entries_[0];
            out.signed_units = engine.position_side_ == PositionSide::SHORT ? -lot.qty : lot.qty;
            // Multiplying and dividing by the same size can change the booked price.
            out.average_price = lot.qty > 0.0 ? lot.price : 0.0;
            return out;
        }
        out.signed_units = engine.position_side_ == PositionSide::SHORT ? -units : units;
        out.average_price = entries.average(units);
        return out;
    }
public:
    std::vector<NativeOpenLot> open_lots(const NativeStrategyHost& engine, double mark) const;
    // Until a look or a different fill reaches the entry price or worse,
    // the gross drawdown alone cannot tell how much of the fee was earned.
    struct FeeMarks {
        double last;
        double least_gain = std::numeric_limits<double>::infinity();
    };
    const FeeMarks* fee_marks(std::size_t index) const noexcept;
    void forget_fee_marks(std::size_t index) noexcept;
    void clear_fee_marks() noexcept;
    double marked(const NativeStrategyHost& engine, double price) const;
    std::optional<double> host_liquidation_price(const NativeStrategyHost& engine) const;
    // NativeStrategyHost::native_sized_units: the L3 basis arithmetic under the
    // applied spec, as a pure query (R5 N11).
    std::optional<double> sized_units_preview(const native_order::Sized& sized, double price,
                                              double equity, double fx) const;
    NativeRiskState risk_state() const;
    static NativeStrategyHost* native_host(NativeStrategyHost& host) noexcept { return &host; }
    static const NativeStrategyHost* native_host(const NativeStrategyHost& host) noexcept { return &host; }
    // The consumer `engine` is bound to, read straight off its slot: what
    // NativeStrategyHost::execution_consumer() answers, without that out-of-line
    // (and, on hardened toolchains, stack-protected) call behind every
    // NativeStrategyHost read -- the Pine adapter makes some forty a bar (R5
    // lane PERF-L1). A slot left empty still goes through
    // execution_consumer(), which binds a consumer exactly as it always has.
    static NativeExecutionConsumer& bound(const BacktestEngine& engine) {
        IExecutionConsumer* consumer = engine.execution_consumer_slot_.ptr.get();
        if (consumer == nullptr) {
            consumer = &const_cast<IExecutionConsumer&>(engine.execution_consumer());
        }
        return static_cast<NativeExecutionConsumer&>(*consumer);
    }
    // The run-failure record (include/pineforge/run_failure.hpp) for writers
    // outside the consumer: the text goes to last_error_ and the code, its
    // canonical arguments and that same text to the record, in one call. The
    // getters answer the stored code while its text is last_error_; a
    // non-empty last_error_ no coded writer wrote reads
    // engine_unclassified_error; no failure reads "". Error paths only.
    static void note_failure_record(BacktestEngine& engine, std::string text,
                                    RunFailureValue value);
    // Record and latch an idle void-setter refusal; preserve durable/in-flight
    // and unconsumed first causes. The next begin consumes the latch and keeps
    // the record; a later admitted begin clears it. The failed value was not
    // applied: retrying the start without reapplying it uses the previous value.
    // The recorded text begins "Error before the first bar: " (or
    // "Error on bar N: " when a bar is being executed).
    static void latch_void_setter_refusal(BacktestEngine& engine,
                                         const std::exception* error) noexcept;
    static void clear_failure_record(BacktestEngine& engine) noexcept;
    static const char* failure_code_of(const BacktestEngine& engine) noexcept;
    static const char* failure_args_of(const BacktestEngine& engine) noexcept;
    static RunFailureValue failure_value_of(const BacktestEngine& engine) noexcept;
    static bool cabi_run_results_release_refused(const BacktestEngine& engine) noexcept;
    static void note_cabi_run_results_release_refusal(BacktestEngine& engine) noexcept;
    static void clear_cabi_run_results_release_refusal(const BacktestEngine& engine) noexcept;
    static const char* run_warnings_of(const BacktestEngine& engine) noexcept;
    static int write_run_warnings_of(const BacktestEngine& engine,
                                     int (*write)(void*, const char*, std::uint64_t), void* context) noexcept;
    static void mark_run_warnings_unavailable(BacktestEngine& engine) noexcept;
    void record_run_warning(int sec_id, std::string code, std::string args_json);
    void finish_run_warnings();
    // Whether retained rows answer the latest run/stream_begin call (ledger below):
    // false after a call that never reached begin_ready's reset_run_state() or was
    // refused over a live attempt; true after begin or with no consumer bound.
    // fill_report publishes partial rows on failure except for report_sink_failed:
    // every later read is empty ReportC, even after finish-time sink failure following run success;
    // status, code, arguments and message stay in the run-failure latch. The C stream seam
    // fill_snapshot_report reads the latest reset attempt's rows through the same gate.
    static bool rows_are_current(const BacktestEngine& engine) noexcept;
    static void fill_snapshot_report(const BacktestEngine& engine, ReportC* out);
    bool run_results_release_busy() const noexcept { return selected_epoch_busy(); }
    void release_run_results() noexcept;
    std::vector<NativeMarketEvent> events_after(uint64_t after_ordinal) const;
    std::vector<NativeMarketEvent> order_events_after(uint64_t after) const;
    void acknowledge_order_events(uint64_t through) noexcept;
    uint64_t order_event_window_start() const noexcept;
    bool visit_events_after(uint64_t after_ordinal, void* context,
                            bool (*visit)(void*, const NativeMarketEvent&)) const;
    // The command rows of events_after(after_ordinal), read in place (the
    // in-place command journal reads). The history is in ordinal order, so those rows are exactly
    // the events from first_command_after(after_ordinal) on (the history's
    // size when there are none); events_after takes its own slice here too.
    // visit_commands_after visits them as the history stood when the call
    // began, in history order, with one COPY per event -- the copy each
    // materialised row was -- so a visitor that appends to the history (a
    // cancel it issues) neither sees what it appended nor holds an event the
    // append reallocated. It stops at, and answers, the first true a visitor returns. Driver points
    // and account rows are never visited. Search and visit read spill pages: either can throw.
    std::size_t first_command_after(uint64_t after_ordinal) const;
    // Whether a command event above `after_ordinal` is in the journal: the
    // first test first_command_after makes, which answers the history's size
    // exactly when it fails. A reader that only asks whether anything lies
    // past its cursor asks this, in O(1), rather than comparing that search
    // with a second one from its start (the optional-hook and quiet-point changes).
    bool has_command_after(uint64_t after_ordinal) const noexcept {
        const auto& history = requests_.history();
        return !history.empty()
            && std::visit([](const auto& payload) { return payload.ordinal; }, history.back())
                > after_ordinal;
    }
    template <class Visit>
    bool visit_commands_after(uint64_t after_ordinal, Visit&& visit) const {
        requests_.check_history_available();
        const auto& history = requests_.history();
        const std::size_t end = history.size();
        // The history only grows inside a run; the size is re-read anyway so
        // a visit can never index past it.
        for (std::size_t index = first_command_after(after_ordinal);
             index < end && index < history.size(); ++index) {
            std::optional<native_order::CommandEvent> transfer;
            const auto& row = requests_.history_row(requests_.history_base() + index, &transfer);
            if (!transfer) transfer.emplace(row);
            if (visit(std::as_const(*transfer))) return true;
        }
        return false;
    }
    uint64_t event_high_water() const noexcept;
    // V19-B, the reader side of the journal window
    // (NativeStrategyHost::native_acknowledge_events /
    // native_event_window_start). acknowledge_events records that the host
    // has read every event through `through_ordinal`: clamped to the event
    // high water, never lowered, and nothing at all outside a running run.
    // event_window_start is the oldest ordinal a read can still return.
    void acknowledge_events(uint64_t through_ordinal) noexcept;
    uint64_t event_window_start() const noexcept { return requests_.retired_through() + 1; }
    // The events of `kind` this run produced that the window let go unread
    // (NativeStrategyHost::native_events_dropped): a command retired before
    // the host acknowledged anything, and every driver point or account row
    // the run's retention does not keep. Zero for every kind under Full.
    uint64_t events_dropped(NativeEventKind kind) const noexcept {
        switch (kind) {
        case NativeEventKind::Command: return dropped_commands_;
        case NativeEventKind::Driver: return dropped_drivers_;
        case NativeEventKind::Account: return dropped_accounts_;
        }
        return 0;
    }
    // For the run that begins, from inside on_native_run_begin. A host that says
    // nothing gets the default, in every run.
    void set_type_ends_short_periods(bool ends) noexcept { type_ends_short_periods_ = ends; }
    bool type_ends_short_periods() const noexcept { return type_ends_short_periods_; }
    void set_first_bar_dates_periods(bool dates) noexcept { first_bar_dates_periods_ = dates; }
    bool first_bar_dates_periods() const noexcept { return first_bar_dates_periods_; }
    void set_fills_raise_position_peaks(bool raise) noexcept { fills_raise_position_peaks_ = raise; }
    bool fills_raise_position_peaks() const noexcept { return fills_raise_position_peaks_; }
    // Which hooks the host implements. A capability of the host, kept
    // across runs and folded into nothing: the kernel skips only work whose
    // one reader is the missing hook, and the run is the one the host would
    // get with an empty hook, value for value.
    void declare_bar_open_hook(bool implemented) noexcept { bar_open_hook_ = implemented; }
    void declare_precommit_hook(bool implemented) noexcept { precommit_hook_ = implemented; }
    bool has_bar_open_hook() const noexcept { return bar_open_hook_; }
    // For the run that begins, from inside on_native_run_begin. A host that says
    // nothing gets the default, in every run.
    void set_hours_end_series_bars(bool ends) noexcept { hours_end_series_bars_ = ends; }
    // The broker-state hash's closed-row half (pineforge-broker-state/v21,
    // NativeStrategyHost::broker_state_hash_from_execution_hash): a running digest
    // of `rows`' six folded fields, each final row folded once. See the
    // definition for the finality rule. closed_rows_digest_holds re-folds the
    // rows the digest has taken and answers whether they still match: the
    // Debug check a run's end makes, and a witness's probe.
    uint64_t closed_rows_digest(const TradeLedger& rows) const;
    bool closed_rows_digest_holds(const TradeLedger& rows) const;
#ifndef NDEBUG
    // Per-thread count of actual six-field row folds, including pending
    // answers, verification and sealing. No counter or accessors in Release;
    // these static functions add no consumer state or layout difference.
    static std::uint64_t debug_closed_row_fold_work() noexcept;
    static void reset_debug_closed_row_fold_work() noexcept;
    // The inputs of declared series that took a whole step, per thread.
    static std::uint64_t debug_series_steps() noexcept;
#endif
    // NativeStrategyHost::native_closed_rows_amended: the rows from `first` on
    // changed after they were final; the next read folds them again.
    void closed_rows_amended(std::size_t first) { rewind_closed_rows(first); }
    // L8c: these are storage-boundary seeds of folds already represented by
    // the logical closed-row sequence, not additional decision/hash inputs.
    // The host supplies the phase digest. The kernel retains the two
    // signed sums at the boundary for amendments of the unsealed tail.
    struct ClosedTradePrefix {
        std::size_t base = 0;
        std::uint64_t rows_digest = 1469598103934665603ULL;
        std::uint64_t exit_phase_digest = 1469598103934665603ULL;
        double source_gains = 0.0;
        double source_losses = 0.0;
        double pnl = 0.0;
    };
    bool streams_closed_rows(const BacktestEngine& engine) const noexcept;
    const std::string& report_scratch_directory(const BacktestEngine& engine) const noexcept;
    // Once at each script bar. When every row that may go has been found, not again before
    // another trade has closed.
    bool begin_closed_row_seal(std::int64_t script_bar_open, std::size_t closed) noexcept {
        if (closed_trade_seal_bar_ == script_bar_open) return false;
        closed_trade_seal_bar_ = script_bar_open;
        return closed != closed_rows_searched_;
    }
    std::size_t closed_rows_final() const noexcept { return closed_rows_final_; }
    std::size_t resident_closed_row_checkpoints() const noexcept {
        return closed_row_prefix_.size();
    }
    const ClosedTradePrefix& closed_trade_prefix() const noexcept { return closed_trade_prefix_; }
    std::size_t closed_rows_sealable(const TradeLedger& rows, std::size_t phase_final,
        std::uint64_t money_folded, std::int64_t script_bar_open,
        std::optional<std::uint64_t> mutable_entry) const;
    // Publish immutable rows in wire order without retiring the ledger yet.
    void publish_closed_rows(BacktestEngine& engine, std::size_t global_end) const;
    // The caller has proved all five seal conditions and exit-phase finality.
    // L18 spills every reachable row BEFORE this call retires its storage.
    void seal_closed_rows(BacktestEngine& engine, std::size_t global_end,
                          std::uint64_t exit_phase_digest);
    // Older callers supplied the money seed. It now comes from the rows.
    void seal_closed_rows(BacktestEngine& engine, std::size_t global_end,
                          std::uint64_t exit_phase_digest, double, double) {
        seal_closed_rows(engine, global_end, exit_phase_digest);
    }
    // Complete report folds from the sealed prefix, resident rows and the
    // presented open-lot view. The engine owns the no-copy report path.
    void finish_streamed_trade_metrics(const BacktestEngine& engine, ReportC* out,
                                      const TradeC* open_rows, int count) const;
    pf_report_sink_summary_v1 finish_report_sink_summary(const BacktestEngine& engine,
        const TradeC* open_rows, int count, std::size_t trade_window = 0) const;
    // Non-FULL capture rebuilds terminal rows without an owning open-lot view.
    pf_report_sink_summary_v1 finish_report_sink_summary(const BacktestEngine& engine) const;
    void fold_sealed_exit_phase(std::uint8_t phase);
    std::uint64_t replay_sealed_exit_phases(std::uint64_t seed) const noexcept;
    void restart_exit_phases() noexcept { exit_phases_restarted_ = closed_trade_prefix_.base != 0; }
    void finish_exit_phase_restart() noexcept { exit_phases_restarted_ = false; }
    bool exit_phases_restarted() const noexcept { return exit_phases_restarted_; }
    uint64_t terminal_receipt_high_water() const noexcept {
        return terminal_receipt_high_water_;
    }
    void reserve_driver_log(std::size_t expected_points);
    int64_t decision_floor() const noexcept {
        return has_floor_ ? decision_floor_ms_ : std::numeric_limits<int64_t>::min();
    }
    uint64_t high_water() const noexcept { return consumed_high_water_; }
    void reject_inherited_on_bar(NativeStrategyHost& engine);
    // Report truth at the host's own cadence
    // (NativeReportPolicy::KernelRecordedAtHostMarks): the host marks the
    // script bar it has just published and the kernel records the point.
    // Reporting only; false outside a running HostMarks run.
    bool mark_script_report_point(NativeStrategyHost& engine, int64_t script_bar_ts) const;
    std::optional<Bar> series_bar(std::size_t subscription) const;
    struct SubscriptionBar {
        Bar bar;
        int input_count;
        BacktestEngine::SecurityEvalAmbient ambient;
    };
    // Removing or replacing a feed ends the previous writer's ownership.
    void forget_subscription_feed(const std::string& timeframe) noexcept;
    // NativeStrategyHost::declare_timeframe_subscriptions_result: replace the
    // staged list from inside on_native_run_begin, before the kernel
    // registers. The bool spelling on the host is this answer's status.
    NativeSetupResult declare_timeframe_subscriptions(
        std::vector<NativeTimeframeSubscription> declared);
    // NativeStrategyHost::declare_auxiliary_feed_result: replace the staged
    // feed from inside on_native_run_begin, before the kernel registers.
    NativeSetupResult declare_auxiliary_feed(std::optional<NativeAuxiliaryFeed> declared);
    // NativeStrategyHost::append_auxiliary_bars_result: a realtime stream's
    // later bars of the declared feed, queued for the next accepted input.
    // The bool spelling on the host is this answer's status.
    NativeAuxiliaryAppendResult append_auxiliary_bars(NativeStrategyHost& engine, const Bar* bars,
                                                      std::size_t n);
    // L5 calculation timing readbacks. The partial bar is the lookahead-free
    // bar so far at the current cursor; the two counters are observation of
    // the recalculation cadence, never matching state.
    std::optional<Bar> partial_bar() const;
    bool running_calculations() const noexcept { return running_calculations_.value_or(false); }
    bool has_stream_marks() const noexcept { return has_stream_marks_; }
    uint64_t recalculation_count() const noexcept { return recalculations_; }
    uint64_t recalculations_skipped() const noexcept { return recalculations_skipped_; }

    // The generic mark-to-market report producer: one row per open physical
    // lot at `mark_price`, dated `mark_time_ms` on `interval_index`, appended
    // to the engine's range-end row space through the same non-mutating row
    // builder every full close uses. Returns the summed NET row P&L.
    //
    // Reporting only: the live book, the realized sums, the equity curve and
    // every hash are left exactly as the run left them, so calling this can
    // never move a fill or a continuation. The caller owns the policy around
    // it — when to mark, what to clear first, and whether anything downstream
    // of the rows (an equity point, an extreme, a row order) is re-derived
    // from them. That is what lets the kernel's own run-end producer below
    // and a host with a different report shape share one loop instead of
    // each carrying its own (R5 audit lane Q6, first-round duplicate D5).
    //
    // The rows convert at `account_fx`, the rate the caller names for the
    // mark (a host whose mark is its own report point passes that point's
    // rate); nothing here reads the engine's presented clock.
    double append_open_position_report_rows(
        BacktestEngine& engine, double mark_price, int64_t mark_time_ms,
        int interval_index, double account_fx) const;

    // How an input span aggregates into this run's script bars, asked before
    // any of it is delivered: for each input bar, whether it completes a
    // script-timeframe bucket (`completes`) and whether that completion is
    // the previous bucket's, observed on this bucket's first bar
    // (`boundary_completes`). The answer is the kernel's timeframe aggregator
    // (TimeframeAggregator) fed
    // the span under the running spec's script and input timeframes, zone and
    // session -- the bucketing the kernel's own timeframe subscriptions use,
    // not the calendar's sealing instants, which may wait for a later
    // tradable opening. Const: nothing about the run moves. False, with the
    // vectors untouched, when no spec is configured.
    bool script_bucket_completions(const Bar* bars, std::size_t n,
                                   std::vector<unsigned char>& completes,
                                   std::vector<unsigned char>& boundary_completes) const;

    // match_path reuses the candidate rows it scanned instead of rescanning
    // the whole working book after an allowance refresh (the retained request-candidate index).
    // The reuse is exact, so it is not a run-spec choice: it is on unless
    // this turns it off, which restores the full rescan after every winner
    // and the core's handle lookup for the winner. The switch exists so
    // tests/test_native_match_row_reuse.cpp can hold the two computations
    // equal bit for bit; no host reaches it.
    void set_match_row_reuse(bool enabled) noexcept { match_row_reuse_ = enabled; }

    // match_path tests a priced trigger against the point's path before the
    // rest of its row (the trigger-band and scratch reuse): a request whose trigger the path
    // cannot reach is passed over without the eligibility read it would
    // otherwise take first. The pass-over is exact, so it is on unless this
    // turns it off, which restores the full evaluation of every row. The
    // switch exists so tests/test_native_match_band_precheck.cpp can hold the
    // two computations equal bit for bit; no host reaches it.
    void set_match_band_precheck(bool enabled) noexcept { match_band_precheck_ = enabled; }

    // The request core's mutations are applied in place by its direct forms
    // (WorkingRequestCore::apply_*, the direct request-core forms) wherever the consumer used to
    // install what it had just prepared. The direct forms are exact, so this
    // is not a run-spec choice: it is on unless this turns it off, which
    // restores every prepare/install pair. The switch exists so
    // tests/test_native_direct_mutation.cpp can hold the two paths equal bit
    // for bit; no host reaches it.
    void set_direct_mutation(bool enabled) noexcept { direct_mutation_ = enabled; }
    void set_dependency_scratch(detail::CommandScratchStore&);
    static detail::ScratchKeyOrder dependency_scratch_order() noexcept;

    // The per-point guards in front of drain_queued_notifications,
    // recalculate_at_modeled_point and the three margin check points skip
    // each body exactly where it would return on its first test (the
    // reused per-pump storage). Off, every guard calls its body, which makes that test itself:
    // the pre-lane computation, kept so tests/test_native_lean_path.cpp can
    // hold the two equal bit for bit. No host reaches it.
    void set_point_guards(bool enabled) noexcept { point_guards_ = enabled; }

    // Count the visits that skip order collection. Turning this off lets
    // the same prices run through the whole matcher for comparison.
    void set_quiet_point_match(bool enabled) noexcept { quiet_point_match_ = enabled; }
    bool quiet_point_match() const noexcept { return quiet_point_match_; }
    uint64_t quiet_points() const noexcept { return quiet_points_; }

    // The library's per-thread runtime state (runtime_ambient.hpp) for the
    // length of one pump (the per-pump state cache). The first call inside a pump makes
    // this consumer's block the calling thread's block in force, holding the
    // values that were in force, and the outermost pump's end hands it back
    // (PumpScope); outside a pump the answer is null. A host that sets the TA
    // bar context, the EMA seeding default or the chart day partition around
    // each calculation (internal::Ambient*Scope) then writes this block as
    // plain memory instead of reaching thread-local storage at every write;
    // every reader still finds the block through the thread, so it reads the
    // values it read before. Library state, not run state: folded into nothing.
    internal::RuntimeAmbient* pump_ambient() noexcept {
        if (!projection_deferred_ || !runtime_ambient_enabled_) return nullptr;
        if (!ambient_installed_) {
            ambient_covered_ = internal::install_runtime_ambient(ambient_);
            ambient_installed_ = true;
            ++ambient_installs_;
        }
        return &ambient_;
    }
    // Off, pump_ambient answers null and every scope reaches the thread's
    // state through the accessors, as before the block existed; the count is
    // the pumps that installed the block this run (reset at every begin). Both
    // exist so tests/test_native_runtime_ambient.cpp and
    // tests/test_adapter_runtime_ambient.cpp can hold the two paths equal and
    // see the block taken; no host reaches either.
    void set_runtime_ambient(bool enabled) noexcept { runtime_ambient_enabled_ = enabled; }
    uint64_t runtime_ambient_installs() const noexcept { return ambient_installs_; }
    // consume_matched_request's one-lot stage, carried from a fill's preview
    // to its settlement (the per-pump state cache: NativeStrategyHost::NativeSettlementStage::
    // OneLot::preview_keeping / settle_kept). Off, every settlement stages its
    // fill again, as before; the count is the settlements this run took from a
    // carried stage (reset at every begin). Both exist so
    // tests/test_native_settlement_carry.cpp can hold the two paths equal and
    // see the carry taken; no host reaches either.
    void set_settlement_carry(bool enabled) noexcept { settlement_carry_ = enabled; }
    uint64_t carried_settlements() const noexcept { return carried_settlements_; }

    // The request book and the replacement identity used for cohort membership.
    const native_order::WorkingRequestCore& request_core() const noexcept { return requests_; }
    const native_order::WorkingRequestCore* settlement_journal() const {
        const auto* spec = state_spec();
        return spec && spec->identity == requests_.identity() && requests_.instance_->windows
            ? &requests_ : nullptr;
    }
    const CacheDefaults::NativeWindows& host_windows() const {
        return requests_.instance_->configured;
    }
    detail::NativeWindowStats& host_peaks() { return requests_.instance_->peaks; }
    // Input owners may be installed outside a pump or by another host's
    // callback. Always register their bytes against this consumer's sink.
    detail::RunCacheDiagnosticsScope input_cache_scope() noexcept {
        return detail::RunCacheDiagnosticsScope(run_cache_diagnostics_);
    }
    const native_calendar::SessionCalendar& callback_calendar() const noexcept { return calendar_; }
    bool same_request_chain(const native_order::RequestHandle& a, const native_order::RequestHandle& b) const {
        const auto root = requests_.canonical_cohort_origin(a);
        return root && root == requests_.canonical_cohort_origin(b);
    }
    // Borrow the history owner for the current run.
    const detail::NativeHistoryOwner* managed_history_owner() const noexcept {
        return requests_.managed_history_owner();
    }
    detail::NativeHistoryRegistryStats managed_history_registry_stats() const;

    // The host's parked lookup cache (NativeHostCache), or null. A host adopts
    // one per run and it lives until the next run begin or the next adoption.
    // Off, the consumer holds none and refuses adoption, so a host that falls
    // back to its own scans without a cache scans everything: the switch
    // exists so tests/test_adapter_purge_index.cpp and
    // tests/test_adapter_exit_leg_index.cpp can hold the Pine adapter's
    // cached lookups equal to its scans bit for bit; no host reaches it.
    NativeHostCache* host_cache() const noexcept { return host_cache_.get(); }
    NativeHostCache* adopt_host_cache(std::unique_ptr<NativeHostCache> cache) noexcept {
        if (!host_cache_enabled_) return nullptr;
        host_cache_ = std::move(cache);
        return host_cache_.get();
    }
    void set_host_cache(bool enabled) noexcept {
        host_cache_enabled_ = enabled;
        if (!enabled) host_cache_.reset();
    }
    // The host's opaque state (NativeHostState), or null. A host adopts one per
    // run; it lives until the next adoption, the consumer's destruction, or the
    // reset in begin_ready. That reset runs only after the final pre-host
    // abort/projection check has passed, and before on_native_run_begin, so a
    // host adopts from the run-begin hook or later. A state adopted earlier,
    // including in prepare_native_begin, is dropped by that reset if the begin
    // reaches it. Independent of set_host_cache: no switch, no fallback, and
    // neither call allocates (the host allocates first, so a failure surfaces
    // there). The consumer never reads, hashes or records it.
    NativeHostState* host_state() const noexcept;
    NativeHostState* adopt_host_state(std::unique_ptr<NativeHostState> state) noexcept;
    // The open activation scope: a window inside one PreOpen callback, at an
    // Open current frame, in which every request a successful submit or replace
    // leaves live -- of any trigger kind -- is granted its activation at that
    // Open. The grant is explicit, per handle and per point: it lives from the
    // command that recorded it through the immediately following match of that
    // exact Open (match_discrete clears it at the match's end), and the helper
    // that reads it checks the exact handle, the point's ordinal and effective
    // time and the Open phase, so it never applies at a later point. A
    // successful replace outside the scope revokes the replaced handle's grant,
    // a kept handle's included; a refused replace leaves it. Nothing but this
    // consumer holds it: every core call that tests a birth gate is handed it
    // afresh as a trailing bool (open_activation_granted answers it), and no
    // installed member, vtable or epoch carries one.
    //
    // begin_open_activation answers false, and changes nothing, for anything
    // but a running consumer inside its own PreOpen callback at an Open current
    // frame, and for a scope already open: the caller turns that false into its
    // typed failure. It resets the grants of any earlier scope. The three
    // methods never dispatch to the host. end_open_activation closes the
    // capture scope and only that: the grants it recorded stay for the Open
    // match that follows. While the scope is open execute_current latches a
    // Contract failure of the Command operation (engine_invariant) and throws,
    // before it takes an ordinal or touches the book: a sequencing violation,
    // so that no caller can carry on past it.
    bool begin_open_activation(NativeStrategyHost& engine);
    void end_open_activation() noexcept;
    bool open_activation_active() const noexcept { return open_activation_scope_; }
    // V19-B: under NativeEventRetention::Window the journal retires what its
    // host acknowledged at every script-bar boundary. This switch retires at
    // every driver point instead -- the most any reader can lose -- so a run
    // whose trades match its Full twin's proves that no kernel read touches a
    // retired event (tests/test_native_event_retention.cpp, and the corpus
    // and battery under -DPINEFORGE_STRESS_RETIRE_EVERY_POINT). A choice of
    // how early the window closes, never run state; no host reaches it.
    void set_retire_every_point(bool enabled) noexcept { retire_every_point_ = enabled; }
    // V19-B: keep `retention` of the event record instead of what the spec
    // declares, from the next begin on (nullopt restores the spec's). For a
    // test that reads a whole run's events from a host whose spec it does not
    // write -- the Pine host declares Window -- a readback choice alone: the
    // spec, its digest and every decision are the spec's. The live runner calls it too.
    void set_retention_override(std::optional<NativeEventRetention> retention) noexcept {
        retention_override_ = retention;
    }
    // The ExecutionAppliedEvents this run committed, retained or retired: what
    // a host that counts its fills reads once the window has retired them.
    // Derived, folded into nothing.
    std::uint64_t applied_event_count() const noexcept { return applied_events_; }

private:
    struct CurrentExecutionFrame {
        NativeCurrentPointView point;
        uint64_t acceptance_cutoff;
        CurrentExecutionFrame() noexcept : point{}, acceptance_cutoff(0) {}
        CurrentExecutionFrame(const NativeCurrentPointView& at, uint64_t cutoff)
            : point(at), acceptance_cutoff(cutoff) {}
        // A callback's frame from its parts, so the optional that holds it
        // constructs it in place (the reused per-pump storage).
        CurrentExecutionFrame(const NativeDecisionContext& decision, double price,
                              NativeCurrentQuoteKind quote_kind, uint64_t quote_origin_ordinal,
                              uint64_t cutoff)
            : point{decision, price, quote_kind, quote_origin_ordinal},
              acceptance_cutoff(cutoff) {}
    };
    // Stable append-only history index, never a borrowed element reference.
    struct AppliedNotification {
        std::size_t history_index = 0;
        uint64_t ordinal = 0;
        NativeCurrentPointView point;
        // History index of the MarginCallEvent this fill recorded, when the
        // filled request was the kernel's own liquidation. Absent for every
        // host request, which is the whole population of a run without a
        // margin model.
        std::optional<std::size_t> margin_call_index;
    };
    // L9 generic risk ledger. Durable decision state, but only for a run that
    // declares NativeRunSpec::risk: it is folded into the continuation digest
    // exactly there, so a spec without the block keeps its pre-risk identity.
    // `run_block` latches to the end of the run (drawdown, consecutive loss
    // days); `day_block` lasts only while `day_ordinal` is still
    // `day_block_day` (intraday loss, fills per day).
    struct RiskLedger {
        std::int64_t day_ordinal = 0;
        bool has_day = false;
        std::uint64_t fills_today = 0;
        order_machine::LossStreak streak{0.0};
        double peak_equity = 0.0;
        bool has_peak = false;
        // The day counts fills before its first round has a closing balance.
        std::optional<double> day_open_equity;
        double day_close_equity = 0.0;
        std::optional<native_order::RiskLimitKind> run_block;
        std::optional<native_order::RiskLimitKind> day_block;
        std::int64_t day_block_day = 0;

        std::optional<native_order::NativeRiskEvent> loss(
            const NativeRiskLimits&, double equity) const;
        // Marks the peak and answers a breach of the drawdown limit.
        std::optional<native_order::NativeRiskEvent> drawdown(
            const NativeRiskLimits&, double equity);
        std::optional<native_order::NativeRiskEvent> reached(
            const NativeRiskLimits&, double equity);
    };
    struct ResolvedCandidate {
        native_order::ExecutionPlan physical = execution::Flatten{};
        native_order::ExecutionScope scope = execution::Book{};
        std::vector<std::uint64_t> selected;
        native_order::TargetObservation target;
        execution::Fill fill;
        execution::SettlementInspection inspect;
    };
    std::optional<NativeCurrentRefusal> validate_current_execution(
        const NativeStrategyHost& engine, const NativeCurrentExecution& command) const;
public:
    std::optional<NativeCurrentRefusal> activate_current_stop_limit(
        NativeStrategyHost& engine, const native_order::RequestHandle& target);
private:
    NativeCoordinate current_execution_coordinate(uint64_t ordinal) const;
    double current_price(const NativeStrategyHost& engine, const native_order::LiveRequest& live) const;
    using FillStage = BacktestEngine::NativeSettlementStage;
    std::uint64_t continuation_prefix(std::size_t deferred) const noexcept;
    void finish_script_hash() const noexcept;
    detail::LotTotals lot_totals(const BacktestEngine&) const;
    void update_lot_totals(const BacktestEngine&, detail::LotTotals) const;
    FillStage stage_cuts(const NativeStrategyHost&, const NativeOrderLink::Delivery&,
                         const native_order::ExecutionPlan&, double fx) const;
    void mark_fill(FillStage&, const NativeStrategyHost&, const NativeOrderLink::Delivery&,
                   const native_order::ExecutionPlan&, const execution::Fill&) const;
    FillStage stage_fill(const NativeStrategyHost&, const NativeOrderLink::Delivery&,
                         const native_order::ExecutionPlan&, const execution::Fill&, double fx) const;
    // The candidate's plan and its inspection at the account-currency rate
    // `fx` the execution converts at.
    ResolvedCandidate inspect_candidate(const NativeStrategyHost& engine,
        const native_order::LiveRequest& live, FillStage& stage,
        std::optional<NativeOrderLink::Delivery>& quote, double resolved, double fx,
        const native_order::ExecutionPlan* plan_override = nullptr,
        const NativeOrderLink::Delivery* delivery = nullptr) const;
    // Only the execution uses these counts. A scoped reduction measures
    // its members; margin still covers the entire position.
    struct ExecutionBooks {
        order_action::BookSteps position;
        order_action::BookSteps scope;
    };
    NativeExecutionTermsFacts build_terms_facts(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        const native_order::EvaluationContext& evaluation, ExecutionBooks& books,
        native_order::NativeCandidatePriceKind price_kind,
        NativeCurrentPriceRule price_rule, double raw_price,
        double default_resolved_price, bool shared_cursor_collision = false) const;
    static native_order::ExecutionPlan plan_from_terms(
        native_order::HostSizedKind kind, std::optional<native_order::Side> side,
        native_order::OpeningShape shape, double after,
        double opposite_book_units);
    // L3 kernel sizing bases. resolve_sized_units answers the units a Sized
    // opening or a ScopeFraction reduce claims at this candidate; nullopt is
    // the nonrepresentable basis the matching path reports as TermsUnresolved.
    std::optional<double> resolve_sized_units(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        const NativeExecutionTermsFacts& facts) const;
    // Whether `units` is a FIFO boundary of the request's scope -- the balance
    // of the scope's lots, in book order, through one of them: the head
    // lot's own size, a prefix, the whole scope -- or, with `or_whole_scope`,
    // at least the whole scope's held total. The scope is the book for an
    // Independent request and the bound openings' lots for BindOpening /
    // BindOpenings; any other owner has none here. The quantity grid admits
    // such a Reduce as it stands (the representable-quantity refusal change).
    bool scope_boundary_units(const NativeStrategyHost& engine,
                              const native_order::Request& request,
                              double units, bool or_whole_scope) const;
    // What an off-grid Reduce{ExplicitUnits} (admitted at submit as a FIFO
    // boundary of its scope) settles at this candidate still closes whole lots:
    // it is on the grid, a boundary of the scope as it stands, or at least the
    // scope's whole held total. Every other request, and any run without a
    // quantity grid, answers true (the representable-quantity refusal change).
    bool grid_boundary_holds(const NativeStrategyHost& engine,
                             const native_order::LiveRequest& live,
                             const native_order::MatchCursor& cursor) const;
    std::optional<double> unclaimed_units(const NativeStrategyHost& engine,
                                          const native_order::LiveRequest& live,
                                          double exposure, double basis) const;
    // L3b placement-time sizing. sizing_point_price answers the price a Sized
    // request's basis converts at when it is accepted; placement_scope_units
    // measures the exposure a ScopeBasis::AtAcceptance fraction freezes.
    double sizing_point_price(const NativeRunSpec& spec, const native_order::Sized& sized,
                              const native_order::Trigger& trigger, double decision_price) const noexcept;
    std::optional<double> placement_scope_units(
        const NativeStrategyHost& engine, const native_order::Request& request) const;
    std::optional<NativeCurrentExecutionResult> consume_matched_request(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& evaluation, double raw_price,
        double default_resolved_price, const NativeCurrentPointView& notification_point,
        native_order::NativeCandidatePriceKind price_kind,
        NativeCurrentPriceRule price_rule, bool shared_cursor_collision = false,
        const NativeOrderLink::Delivery* delivery = nullptr,
        const NativeOrderLink::Take& take = {});
    std::optional<NativeCurrentExecutionResult> finish_without_fill(
        NativeStrategyHost&, const native_order::RequestHandle&, const native_order::EvaluationContext&,
        std::optional<native_order::MatchRejectReason>, std::optional<native_order::ExecutionTerms> = {});
    native_order::CancelResult cancel_request(NativeStrategyHost&, const native_order::RequestHandle&);
    std::optional<NativeCurrentExecutionResult> terminal_from_history(
        NativeStrategyHost& engine, const native_order::RequestHandle& cause_handle,
        NativeFailureOperation operation);
    NativeCurrentPointView execution_anchor(const native_order::MatchCursor& cursor,
                                            double resolved, const NativeDecisionContext& clock) const;
    NativeAccountObservation record_execution_account(
        const NativeStrategyHost& engine, const native_order::ExecutionAppliedEvent& event,
        double marked_equity, double signed_units);
    void enqueue_applied_notification(AppliedNotification notification);
    // The FIFO holds each fill until the halt. Only the last fill
    // supplies the cause of the calculation.
    using FillReceipt = std::optional<native_order::ExecutionAppliedEvent>;
    using BeforeApplied = std::function<void(const native_order::ExecutionAppliedEvent&)>;
    void prepare_fill(const AppliedNotification&, const native_order::ExecutionAppliedEvent&,
                      const BeforeApplied& before = {});
    void finish_turn(NativeStrategyHost&, std::size_t first, const BeforeApplied&);
    void finish_fill_batch(std::size_t first);
    void notify_applied(NativeStrategyHost&, std::size_t prepared = 0,
                        const NativeCurrentPointView* halt = nullptr,
                        const SettlementWriter& write = {});
    std::size_t notification_count() const noexcept;
    void drain_applied_notifications(NativeStrategyHost& engine) {
        if (notification_head_ < notification_count() || !point_guards_)
            drain_queued_notifications(engine, notification_head_);
    }
    void drain_queued_notifications(NativeStrategyHost& engine, std::size_t first);
    void calculate_after_fill(NativeStrategyHost&, const NativeCurrentPointView&,
                              const native_order::ExecutionAppliedEvent&);
    void finish_leg(NativeStrategyHost&, const NativeDriverPoint&, std::size_t print_start,
                    FillReceipt* last = nullptr);
    void finish_fill_print(NativeStrategyHost& engine, FillReceipt* last = nullptr);
    void release_fill_print(FillReceipt* last = nullptr);
    void end_crossing(NativeStrategyHost& engine);
    void invoke_print_end(NativeStrategyHost& engine);
    void deliver_margin(NativeStrategyHost&, const AppliedNotification&);
    template<class Action>
    void invoke_applied_callback(NativeStrategyHost&, const AppliedNotification&, const Action&);
    void finish_callback(NativeStrategyHost& engine, uint64_t ordinal);
    std::vector<native_order::OpeningObservation> read_openings(
        const NativeStrategyHost& engine, const std::vector<native_order::RequestHandle>& handles,
        int64_t cycle) const;
    void refresh_openings(const NativeStrategyHost& engine,
        std::vector<native_order::OpeningObservation>& openings) const noexcept;
    struct ScriptBucket {
        int64_t key = 0;
        native_calendar::NativeInterval interval{};
        Bar agg{};
        bool has_data = false;
        int64_t first_open_ms = 0;
        int64_t first_source_time_ms = 0;
        int64_t latest_close_ms = 0;
        int script_index = 0;
        int first_index = 0;
        int last_index = 0;
        bool sealed = false;
        // False once a tick has contributed. Seal then
        // calculates without replaying modeled OHLC matching/excursion.
        bool modeled_ohlc = true;
    };

    // One declared higher-timeframe series, live for the length of a run.
    // The evaluator itself lives in NativeStrategyHost::security_eval_states_
    // under `sec_id`; this is the consumer's own delivery bookkeeping.
    struct TimeframeSubscription {
        std::size_t index = 0;   // NativeRunSpec::subscriptions index
        int sec_id = 0;
        native_calendar::Timeframe tf{};
        // The declared literal, kept so a later begin can recognize the
        // evaluator states this consumer registered before erasing them.
        std::string tf_literal;
        bool lookahead = false;
        // barmerge.gaps_on: clear `latest` on every accepted input this
        // series delivers nothing on. Off by default, and off is the whole
        // established surface.
        bool gaps = false;
        // NativeSeriesSource::AuxiliaryFeed: the series is built from the
        // run's auxiliary feed, and `auxiliary_cursor` is the first feed bar
        // it has not consumed. False, and the cursor inert, for every series
        // built from the input, which is the whole established surface.
        bool auxiliary = false;
        std::size_t auxiliary_cursor = 0;
        // NativeSeriesSource::InstrumentFeed: the series reads
        // NativeRunSpec::instrument_feeds[instrument_feed] bar for bar, and
        // `instrument_cursor` is the first feed bar not yet handed over. It
        // has no evaluator state (sec_id -1) and no bucket: the feed's bars
        // are delivered as they are. False, and both inert, for every other
        // series, which is the whole established surface.
        bool instrument = false;
        std::size_t instrument_feed = 0;
        std::size_t instrument_cursor = 0;
        // The latest delivered bucket, what native_series_bar() answers.
        std::optional<Bar> latest;
        // lookahead_off: the bucket being accumulated. -1 until an input
        // opens one.
        int bucket_first_index = -1;
        std::int64_t bucket_first_ms = 0;
        // How far the inputs to come only join that bucket, by the last whole
        // step. A spilled row doesn't carry it, and its next input asks again.
        MergeRange merges;
        // lookahead_on: the whole series, resolved at begin over the
        // historical input (a stream's is its warmup), each bucket keyed to
        // the input index it is delivered on.
        std::vector<Bar> projected_bars;
        std::vector<int> projected_first_index;
        std::vector<std::int64_t> projected_first_ms;
        std::vector<NativeCompletionKind> projected_completion;
        std::size_t projected_cursor = 0;
    };

    enum class InputContribution : std::uint8_t {
        ConfirmedBar = 0,
        ObservedTickSlot = 1,
    };

    enum class InputMode : std::uint8_t {
        Unselected = 0,
        ConfirmedBars = 1,
        ObservedTicks = 2,
    };

    enum class CallbackPhase : std::uint8_t {
        None = 0,
        PreOpen = 1,
        Bar = 2,
        Applied = 3,
        Tick = 4,
    };

    struct AppendDigest {
        uint64_t h = 1469598103934665603ULL;
        uint64_t count = 0;
        void reset() noexcept {
            h = 1469598103934665603ULL;
            count = 0;
        }
    };

    // Derived read-only observations for ordinary OHLC points. They are not
    // matching state: every request/position mutation clears this cache.
    struct CohortTargetCacheEntry {
        native_order::RequestHandle handle{};
        native_order::TargetObservation target{};
    };

    // Where the run stands on its calendar: the two intervals asked for last,
    // each with the stretch of bars alike that it belongs to, so that the next
    // bar's is an addition and not a question. It is the consumer's own, not
    // the thread's: two engines on one thread have calendars of their own. It
    // follows from the calendar and is never folded. Whoever rebuilds what the
    // answers came from clears it.
    struct RunClock {
        native_calendar::IntervalStretch input, script;
        // The script's answer before that one. An installed partition or clocks
        // that don't divide answer for one instant at a time, and a bar asks for
        // its own again after a look at the next one.
        native_calendar::IntervalStretch script_before;
        // An unbroken traded part of one session day. A bar between two others
        // in it neither opens nor closes the day (present_session_day).
        std::int64_t traded_from_ms = 0, traded_until_ms = 0;
        // How many questions went past the answers above: a cost reading.
        std::uint64_t asked = 0;
        // Unused. It keeps the members behind the clock where the live runner
        // reads them.
        std::int64_t spare[4]{};
        void clear() noexcept { *this = RunClock{}; }
    };

    bool failed() const noexcept;
    bool recoverable_abort() const noexcept;
    RunFailureValue recorded_cause(const NativeStrategyHost& engine) const;
    void latch_failure(NativeFailure failure) noexcept;
    void fail(NativeStrategyHost& engine, NativeFailure failure) noexcept;
    // Every failure text is written with its code (run_failure.hpp): a literal
    // refusal names its code at the call (engine_invariant unless said
    // otherwise), an exception is classified, a catch (...) is
    // engine_unclassified_error, and clearing the text clears the code.
    void render(NativeStrategyHost& engine, const char* text,
                RunFailureCode code = RunFailureCode::engine_invariant,
                const RunFailureArgs& args = {}) const;
    void render_exception(NativeStrategyHost& engine, const std::exception& error) const;
    void render_unclassified(NativeStrategyHost& engine, const char* text) const;
    void clear_rendered(BacktestEngine& engine) const noexcept;
    // The code, canonical arguments and text last rendered: presentation
    // state beside last_error_, never hashed and never read by a decision.
    struct RunFailureRecord : private detail::TextOwner {
        RunFailureCode code = RunFailureCode::none;
        std::shared_ptr<const std::string> args;
        std::string text;
        void remember(const std::string& error) {
            // Even if copying the mirror fails, the engine already owns
            // the new error and the old mirror still owns its buffer.
            set_text_bytes(detail::string_bytes(error) + detail::string_bytes(text));
            text = error;
            set_text_bytes(detail::string_bytes(error) + detail::string_bytes(text));
        }
        void release_text() noexcept {
            std::string().swap(text);
            set_text_bytes(0);
        }
    };
    mutable RunFailureRecord run_failure_;
    // Presentation/setup transport only, never broker or continuation state.
    // Cleared when prepare_public_begin refuses the next attempt, leaving its
    // status, code and text available until the following run's normal reset.
    bool setup_failure_pending_ = false;
    void store_rendered(NativeStrategyHost& engine, const char* text, RunFailureValue value) const;
    // The running spec while the run runs (cache_running_policy), else the
    // lifecycle probe: inline, so the per-point reads of the spec below cost
    // a load, not a call.
    const NativeRunSpec* spec_ptr() const {
        return running_spec_ ? running_spec_ : lifecycle_spec();
    }
    const NativeRunSpec* lifecycle_spec() const;
    bool commands_allowed() const;
    int latest_script_index() const noexcept {
        return script_.has_data ? script_.script_index : std::max(0, next_script_index_ - 1);
    }
    // A command takes both coordinates from the same decision. Between
    // callbacks it belongs to the latest input accepted by the running book.
    std::pair<int64_t, int> current_decision() const noexcept {
        if (!current_frame_) return {decision_floor_ms_, latest_script_index()};
        const auto& at = current_frame_->point.decision.coordinate;
        return {at.effective_time_ms, at.interval_index};
    }
    bool timeframe_args_ok(const std::string& input_tf, const std::string& script_tf) const;
    // The label policy: the running run's cached answers inline, the spec's
    // otherwise (cache_running_policy).
    bool has_undetected_timeframe() const noexcept {
        return running_spec_ ? running_undetected_ : spec_undetected_timeframe();
    }
    bool legacy_tolerant_slot_labels() const noexcept {
        return running_spec_ ? running_tolerant_labels_ : spec_tolerant_slot_labels();
    }
    bool uses_raw_label_partition() const noexcept {
        return running_spec_ ? running_raw_labels_ : spec_raw_label_partition();
    }
    bool spec_undetected_timeframe() const noexcept;
    bool spec_tolerant_slot_labels() const noexcept;
    bool spec_raw_label_partition() const noexcept;
    static native_calendar::NativeInterval timestamp_partition(std::int64_t timestamp) noexcept {
        // No duration is available in this state. Each boundary is the
        // current bar timestamp, so no inferred aggregation or clock grid is
        // introduced.
        return {timestamp, timestamp, timestamp, timestamp, timestamp};
    }
    // Writes the interval of an instant where it is wanted: the clock's answer
    // when it holds the instant, a raw partition, else a resolution -- inline
    // up to the last. False when there is none; `out` then stays as it is.
    bool read_input_interval(std::int64_t timestamp, native_calendar::NativeInterval& out) const {
        if (clock_.input.holds(timestamp)) {
            out = clock_.input.at(timestamp);
        } else if (uses_raw_label_partition()) {
            out = timestamp_partition(timestamp);
        } else {
            const auto resolved = input_interval_resolved(timestamp);
            if (!resolved) return false;
            out = *resolved;
        }
        return true;
    }
    bool read_script_interval(std::int64_t timestamp, native_calendar::NativeInterval& out) const {
        if (clock_.script.holds(timestamp)) {
            out = clock_.script.at(timestamp);
        } else if (uses_raw_label_partition()) {
            out = timestamp_partition(timestamp);
        } else {
            const auto resolved = script_interval_resolved(timestamp);
            if (!resolved) return false;
            out = *resolved;
        }
        return true;
    }
    std::optional<native_calendar::NativeInterval> input_interval_at(std::int64_t timestamp) const {
        native_calendar::NativeInterval interval;
        if (!read_input_interval(timestamp, interval)) return std::nullopt;
        return interval;
    }
    std::optional<native_calendar::NativeInterval> completion_input_interval(
        const native_calendar::NativeInterval& interval) const {
        const auto stamp = interval.open_ms;
        if (!uses_raw_label_partition() || interval.eligible_open_ms != stamp
            || interval.last_traded_close_ms != stamp
            || interval.next_period_open_ms != stamp
            || interval.next_input_open_ms != stamp) return interval;
        if (has_undetected_timeframe()) return std::nullopt;
        const auto resolved = native_calendar::interval_containing(
            calendar_, input_tf_, day_label_origin(stamp), calendar_memo_);
        // A raw out-of-session label has no positive completion span. Leave
        // its established transport intact without inventing one or aborting.
        if (!resolved || resolved->last_traded_close_ms <= stamp
            || resolved->next_period_open_ms <= stamp) return std::nullopt;
        return resolved;
    }
    std::optional<native_calendar::NativeInterval> script_interval_at(std::int64_t timestamp) const {
        native_calendar::NativeInterval interval;
        if (!read_script_interval(timestamp, interval)) return std::nullopt;
        return interval;
    }
    std::optional<native_calendar::NativeInterval> input_interval_resolved(
        std::int64_t timestamp) const;
    std::optional<native_calendar::NativeInterval> script_interval_resolved(
        std::int64_t timestamp) const;
    // The chart's own bars or the installed daily feed date the script's D bars
    // (prepare_day_labels, native_execution_consumer.cpp): per bar a stamp
    // labels, the bar's calendar open and that stamp, ascending in both. A bar of
    // several days made from smaller ones has a label when its first days do not
    // trade. Empty -- every label the calendar's -- in every other run. Derived
    // from the bars at begin and as a live bar opens, never folded, as the feed
    // store's own period stamps are not.
    DayLabels day_labels_;
    struct ScriptPeriod {
        std::shared_ptr<TimeframeAggregator::PeriodSource> source;
        std::int64_t first_ms = 0;
        std::int64_t last_ms = 0;
        std::uint64_t digest = 0;
    } script_period_;
    bool batch_script_tail_ = false;
    int batch_inputs_ = -1;  // every one that was handed in
    int batch_inputs(int n) const noexcept { return batch_inputs_ < 0 ? n : std::min(n, batch_inputs_); }
    void prepare_day_labels(const NativeStrategyHost& engine, const Bar* input_bars, int n_input);
    // The label of a live chart bar that the input at `input_ms` opens. Asked
    // before the first lookup of that bar, so its label never moves.
    void label_live_bar(std::int64_t input_ms);
    std::int64_t calendar_open_for(std::int64_t label) const;
    // The instant a lookup by `timestamp` reads the calendar at: a label a
    // stamp moved before its bar's calendar open names that bar, so it reads
    // at the bar's open; every other instant is itself.
    std::int64_t day_label_origin(std::int64_t timestamp) const;
    bool validate_undetected_begin(NativeStrategyHost& engine, const NativeBeginArgs& args);
    bool apply_spec(NativeStrategyHost& engine, const NativeRunSpec& spec);
    NativeSetupResult configure_spec(NativeStrategyHost& engine, const NativeRunSpec* borrowed,
                                     NativeRunSpec* owned, std::shared_ptr<NativeRunSpec> shared = {});
    bool projection_ok(const NativeStrategyHost& engine) const;
    // The string equality projection_ok compares with (the .cpp's same_text),
    // for tests/test_native_projection_compare.cpp to hold against
    // std::string's own.
    static bool same_bytes(const std::string& a, const std::string& b) noexcept;
    bool begin_ready(NativeStrategyHost& engine, NativeRunPhase phase, int64_t initial_floor_ms);
    class AttemptScope {  // opened first by every public run / stream_begin call
        NativeExecutionConsumer& c_; const bool nested_; const bool over_live_;
    public:
        explicit AttemptScope(NativeExecutionConsumer& c) noexcept;
        ~AttemptScope();
    };
    bool prepare_public_begin(NativeStrategyHost& engine, const NativeBeginArgs& args);
    bool apply_staged_ingress(NativeStrategyHost& engine);
    bool refuse_mixed_input_mode(NativeStrategyHost& engine, InputMode requested);
    void select_input_mode(InputMode requested);
    // Until when nothing traded, if the caller has said so since the last input.
    int64_t quiet_until() const noexcept {
        return time_said_ ? decision_floor_ms_ : std::numeric_limits<int64_t>::min();
    }
    bool admit_public_begin(NativeStrategyHost& engine, const char* not_ready_text);
    bool admit_public_stream_input(NativeStrategyHost& engine, NativeFailureOperation operation);
    bool admit_stream_bar(NativeStrategyHost& engine);
    bool preflight_bars(NativeStrategyHost& engine, const Bar* bars, int n, bool stream,
                        bool preserve_status = false);
    bool preflight_intrabar_path(NativeStrategyHost& engine);
    void pump_batch(NativeStrategyHost& engine, const Bar* bars, int n);
    int script_index_for_input(const native_calendar::NativeInterval& interval) const noexcept;
    bool consume_confirmed_input(NativeStrategyHost& engine, const Bar& bar, int index, bool last);
    bool contribute_input(NativeStrategyHost& engine, const Bar& bar,
                          const native_calendar::NativeInterval& interval,
                          int index, InputContribution kind);
    // Declared higher-timeframe series. Every one of these is a no-op for a
    // spec whose `subscriptions` are empty, which is every source-projected
    // spec, so the adapter pays nothing and cannot observe them.
    void clear_timeframe_subscriptions(NativeStrategyHost& engine);
    bool begin_timeframe_subscriptions(NativeStrategyHost& engine, const NativeRunSpec& spec,
                                       const Bar* input_bars, int n_input, bool is_stream);
    bool project_timeframe_subscription(NativeStrategyHost& engine,
                                        TimeframeSubscription& subscription,
                                        const Bar* input_bars, int n_input);
    bool pump_timeframe_subscriptions(NativeStrategyHost& engine, const Bar& bar, int index,
                                      const native_calendar::NativeInterval& input_interval);
    bool check_fixed_subscription_input(NativeStrategyHost& engine, int index);
    // The declared auxiliary feed followed by a stream's appended bars, read
    // as one sequence. Zero / never called for a run that declares no feed.
    std::size_t auxiliary_bar_count() const noexcept;
    const Bar& auxiliary_bar(std::size_t at, Bar& transfer) const;
    template <typename Completed>
    bool feed_aggregated_subscription(NativeStrategyHost&, TimeframeSubscription&, int index,
                                      const Bar&, std::optional<std::int64_t> next,
                                      Completed&& completed);
    // Fold every feed bar that opened before `input_period_end_ms` into one
    // AuxiliaryFeed series and hand each completed bucket to `completed`.
    template <typename Completed>
    bool feed_auxiliary_slice(NativeStrategyHost& engine, TimeframeSubscription& subscription,
                              int index, const native_calendar::NativeInterval& input_interval,
                              Completed&& completed);
    template <typename Completed>
    bool feed_fixed_subscription(NativeStrategyHost&, TimeframeSubscription&, int index,
                                 const Bar* feed_bar, std::int64_t eligible_open_ms,
                                 std::int64_t horizon_ms,
                                 std::optional<std::int64_t> next_feed_ms, Completed&& completed);
    // A declared series is fed by accepted CONFIRMED input only, because that
    // is the only input a batch of the same bars also has. True (refused)
    // exactly when a stream that declares one is asked for tick-driven input.
    bool refuse_subscription_tick_input(NativeStrategyHost& engine);
    // FP6: a declared FX curve converts on the clock confirmed input moves.
    // True (refused) exactly when a stream that declares one is asked for
    // tick-driven input, whose hooks and partial slots read a stale clock.
    bool refuse_fx_curve_tick_input(NativeStrategyHost& engine);
    bool deliver_timeframe_bar(NativeStrategyHost& engine, TimeframeSubscription& subscription,
                               const SubscriptionBar& completed, std::int64_t first_contributing_ms,
                               std::int64_t delivered_at_ms, NativeCompletionKind completion);
    // An InstrumentFeed series: every bar of its feed visible at this input
    // (NativeInstrumentFeed's delivery rule), handed over in feed order.
    bool pump_instrument_subscription(NativeStrategyHost& engine,
                                      TimeframeSubscription& subscription, const Bar& bar,
                                      const native_calendar::NativeInterval& input_interval);
    // The host half of a delivery, shared by both series kinds: the pull
    // accessor already answers `bucket`, the callback receives it.
    bool invoke_timeframe_callback(NativeStrategyHost& engine, const Bar& bucket,
                                   const NativeTimeframeBarContext& context);
    // The lazy seal: a still-open script bucket keyed to an interval other
    // than `script_key` is sealed LazyComplete and reset. True when nothing
    // was to seal or the sealed calculation succeeded.
    bool seal_stale_script(NativeStrategyHost& engine, std::int64_t script_key);
    void seal_script(NativeStrategyHost& engine, NativeCompletionKind kind);
    // Whether the hours and the days that the run lists leave no trading in a
    // chart bar behind `input`. `print`: the time of its only input.
    bool script_trading_ends(const native_calendar::NativeInterval& script,
                             const native_calendar::NativeInterval& input,
                             std::optional<std::int64_t> print) const;
    // The same for the bar that is still open and its last input. Without
    // `listed_days` the hours alone decide. `stamp`: of the last row, which can
    // reach behind its slot (ended_with_row).
    bool final_script_session_closed(bool listed_days = true,
                                     std::optional<std::int64_t> stamp = std::nullopt) const noexcept;
    // Whether the chart bar that holds a run's last input is calculated.
    bool last_script_runs(const native_calendar::NativeInterval& script,
                          const native_calendar::NativeInterval& input, std::int64_t stamp) const;
    // The chart bar that the start of a range cuts, by the stamps of its
    // inputs. None of them runs. A stream's warm-up has its own input contract.
    std::optional<native_calendar::NativeInterval> cut_start_period() const;
    // The selected window's consumption counts (pineforge/selected_window.h):
    // facts of the primary input and script callbacks that actually completed,
    // written into selected_epoch_.counts beside the two engine diagnostics they
    // mirror, and only for an admitted selected generation (an OFF handle reads
    // one flag and does nothing else). The input splits on the row's own
    // timestamp against T, the script bar on its published label against T.
    // Report bookkeeping like selected_epoch_: never hashed, never read by the
    // run, and no setter or host can reach them.
    bool selected_preroll(std::int64_t open_ms) const noexcept {
        return open_ms < selected_epoch_.admitted_window.start_ms;
    }
    void select_equity_window(NativeStrategyHost& engine, std::int64_t label) const noexcept;
    void count_selected_input(const Bar& bar) noexcept;
    void count_selected_script(const Bar& bar, std::int64_t label) noexcept;
    // The accepted pre-roll horizon of a selected batch: seals the last pending
    // script bucket whose label precedes T once, from the real aggregate its own
    // inputs left (LazyComplete, the native lazy seal), and resets it. A window
    // bucket is never forced and a natural seal that already ran is never
    // repeated. True when nothing was pending or the sealed calculation
    // succeeded.
    bool complete_selected_preroll_horizon(NativeStrategyHost& engine);
    void deliver_confirmed_script(NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& base);
    void deliver_intrabar_script(NativeStrategyHost& engine, const Bar& bar,
                                 const NativeCoordinate& base);
    void deliver_aggregate_calculation(NativeStrategyHost& engine, const Bar& bar,
                                       const NativeCoordinate& base);
    // Session-day facts (NativeDecisionContext, the kernel session-day integration) of the script bar
    // opening at `label`. When the script_ bucket is that bar, its input
    // indices place it in the run, and inside pump_batch its held neighbours
    // are the pumped inputs around it; everything else reads its neighbours
    // off the calendar's previous or next eligible input slot.
    void present_session_day(NativeDecisionContext& context, int64_t label) const;
    struct SessionPoint {
        bool in_session = false;
        std::optional<int64_t> ordinal;
    };
    // Through the memo of the last two instants answered (session_points_):
    // a bar's label is asked again as the next bar's "before", and the label
    // after it is the next bar's own (the reused per-pump storage).
    SessionPoint session_point(int64_t ms) const {
        for (const auto& entry : session_points_) {
            if (entry.held && entry.ms == ms) return entry.point;
        }
        return session_point_resolved(ms);
    }
    SessionPoint session_point_resolved(int64_t ms) const;
    // The session point of `ms`, or of the first eligible instant of the
    // script interval holding it when that is later (a bar opening in a
    // break): what present_session_day reads for an instant.
    SessionPoint eligible_session_point(int64_t ms) const;
    // A certified session day of calendar_
    // (native_calendar::cycle_certificate), whose instants present_session_day
    // reads off the day itself, or a stretch of instants read the exact way.
    struct CertifiedCycle {
        // [origin_ms, next_origin_ms); empty until something is read into it.
        int64_t origin_ms = 0;
        int64_t next_origin_ms = 0;
        bool certified = false;
        int64_t ordinal = 0;
        // native_calendar::fixed_bucket_ms(script_tf_).
        int64_t bucket_ms = 0;
        std::vector<std::pair<int64_t, int64_t>> spans;
    };
    // The certified cycle holding `ms`, or nullptr when it is not certified:
    // the entry asked last, else the last few, else a certificate.
    const CertifiedCycle* certified_cycle_of(int64_t ms) const {
        const CertifiedCycle& last = certified_cycles_[certified_cycle_last_];
        if (last.origin_ms <= ms && ms < last.next_origin_ms)
            return last.certified ? &last : nullptr;
        return certify_cycle(ms);
    }
    const CertifiedCycle* certify_cycle(int64_t ms) const;
    // The cycle alone answers for points in its spans and for cells wholly
    // outside them. A cell reaching a span defers to the exact calendar lookup.
    bool certified_point(const CertifiedCycle& cycle, int64_t ms, SessionPoint& point) const {
        for (const auto& span : cycle.spans) {
            if (span.first <= ms && ms < span.second) {
                point = {true, cycle.ordinal};
                return true;
            }
            // A shifted grid can reach a later span only if the reopening
            // is less than one bucket away. The right edge is exclusive.
            if (ms < span.first && span.first - ms < cycle.bucket_ms && calendar_.has_grid_marks())
                return false;
        }
        // With several entries a session day can hold dates without hours,
        // and the grid starts again on each: only the calendar knows the cell.
        if (calendar_.dated() || certified_interval_meets_span(cycle, ms)) return false;
        point = {false, cycle.ordinal};
        return true;
    }
    bool certified_interval_meets_span(const CertifiedCycle& cycle, int64_t ms) const;
    struct SessionPointMemo {
        bool held = false;
        int64_t ms = 0;
        SessionPoint point;
    };
    std::optional<int64_t> pumped_script_label(int index) const;
    int64_t calculation_time(const NativeCoordinate& base) const noexcept;
    // Report truth at the kernel's own cadence, one per script calculation.
    // Reporting-only throughout: these mark equity and synthesize report
    // rows, and never book cash, place an order or move the broker book.
    // Execution tracks account extremes and position peaks independently
    // of the policy that records the curve.
    void record_script_report_point(NativeStrategyHost& engine, int64_t script_open_ms);
    void record_report_point(NativeStrategyHost& engine, int64_t report_ts) const;
    void record_open_position_report_rows(NativeStrategyHost& engine) const;
    template<class Reserve, class Visit>
    bool merge_events_after(uint64_t after_ordinal, Reserve reserve, Visit visit) const;
    void match_point(NativeStrategyHost& engine, const NativeDriverPoint& point);
    // Returns whether the point reached its own margin check after matching.
    bool match_discrete(NativeStrategyHost& engine, const NativeDriverPoint& point, bool opening);
    using ReplyRange = std::pair<std::uint64_t, std::uint64_t>;
    FillReceipt match_segment(NativeStrategyHost& engine, const NativeDriverPoint& dest,
                              double from_price, ReplyRange reply);
    ReplyRange reached_waypoint(NativeStrategyHost&, const Bar&, const NativeDriverPoint&,
                                FillReceipt last = {});
    ReplyRange calculate_waypoint(NativeStrategyHost&, const Bar&, const NativeDriverPoint&,
                                  const FillReceipt& last = {});
    void look_at_point(const NativeDriverPoint&);
    bool evaluate_turn(NativeStrategyHost&, const native_order::RequestHandle&,
                       native_order::EvaluationContext&, const NativeOrderLink::Delivery* = nullptr);
    auto receive_turn(NativeStrategyHost&, const NativeDriverPoint&, double from, bool continuous,
                      BeforeApplied before = {});
    void deliver_turn(NativeStrategyHost&, const NativeDriverPoint&, double from, bool continuous,
                      NativeOrderLink::Activations&, const NativeOrderLink::Delivery*,
                      const NativeOrderLink::Take&, std::size_t first_activation = 0);
    void collect_waiting_margin(NativeStrategyHost&, const NativeDriverPoint&);
    void trade_waiting_margin(NativeStrategyHost&, const NativeDriverPoint&, FillReceipt* last = nullptr);
    // A driver point at a live bar's close: the caller's coordinate under a
    // fresh ordinal and the given provenance, matching, recorded as a driver.
    NativeDriverPoint live_close_point(NativeStrategyHost&, NativeCoordinate at,
                                       NativePriceProvenance provenance, double price);
    // A reply can reset the book at the departure price even after its last order is gone.
    static bool has_reply(ReplyRange reply) { return reply.first != reply.second; }
    using PieceValues = order_machine::Account::Values;
    bool quiet_piece(NativeStrategyHost&, const NativeDriverPoint&,
                     const order_machine::Machine::Prints&, PieceValues&);
    void keep_print(NativeStrategyHost&, const NativeDriverPoint&, double from,
                    std::optional<bool> print, const order_machine::Account::Value&);
    // The first receipt after the last crossing whose print hook ran.
    std::size_t match_path(NativeStrategyHost& engine, const NativeDriverPoint& point,
                           std::optional<bool> print, double from_price, ReplyRange reply = {},
                           FillReceipt* last = nullptr);
    void match_orders(NativeStrategyHost&, const NativeDriverPoint&, std::optional<bool> print,
                      double from_price, ReplyRange reply,
                      const std::function<bool()>& between);
    enum class Mark { Look, NewestLook, Fill, OpeningFill };
    void observe_halt(NativeStrategyHost& engine, const NativeDriverPoint& point) const;
    void apply_excursion(NativeStrategyHost& engine, double price, Mark kind = Mark::Look);
    void invoke_bar_open_callback(NativeStrategyHost& engine, const Bar& bar,
                                  const NativeDriverPoint& point);
    void deliver_bar_open_checks(NativeStrategyHost& engine, const Bar& bar,
                                 const NativeDriverPoint& point);
    // L5 calculation timing. Every calculation of the run is routed through
    // invoke_recalculation, whose BarClose reason is the script bar's own
    // calculation; the default host forwarding keeps on_native_bar exactly
    // what it was. A recalculation never records a report point: only the
    // script calculation does (record_script_report_point).
    void invoke_recalculation(NativeStrategyHost& engine, const Bar& bar,
                              NativeCalculationReason reason,
                              const native_order::ExecutionAppliedEvent* cause);
    // One Tick recalculation at a modeled path point / observed print, for a
    // spec that asked for EveryModeledPoint. Inert for every other spec.
    void recalculate_at_point(NativeStrategyHost& engine, const Bar& bar,
                              const NativeDriverPoint& point) {
        if (calculation_trigger() == NativeCalculationTrigger::EveryModeledPoint
            || !point_guards_)
            recalculate_at_modeled_point(engine, bar, point);
    }
    void recalculate_at_modeled_point(NativeStrategyHost& engine, const Bar& bar,
                                      const NativeDriverPoint& point);
    void invoke_sub_bar_callback(NativeStrategyHost& engine, const Bar& sub,
                                 const NativeDriverPoint& point);
    // Frame bookkeeping shared by the mid-path callbacks above and by
    // invoke_applied_callback: one owning current point, one decision
    // context, and the engine's callback timestamp.
    void enter_point_frame(NativeStrategyHost& engine, const NativeCurrentPointView& point,
                           CallbackPhase phase);
    NativeCurrentPointView point_frame_view(const NativeDriverPoint& point) const;
    const Bar& calculating_bar(const NativeStrategyHost& engine) const noexcept;
    NativeCalculationTrigger calculation_trigger() const noexcept {
        const auto* spec = spec_ptr();
        return spec ? spec->calculation : NativeCalculationTrigger::BarClose;
    }
    bool recalculates_on_fills() const noexcept {
        return running() && calculation_trigger() == NativeCalculationTrigger::BarCloseAndFills;
    }
    // The lookahead-free bar so far. Folded from the modeled points as they
    // are presented, keyed by the script bar's own open so a new script bar
    // always restarts it; `volume` accrues only activity actually consumed
    // (completed lower sub-bars, observed prints).
    void note_partial_point(int64_t script_open_ms, double price, double volume_delta);
    void clear_partial() noexcept;
    // One matching point's recalculation budget. Points are identified by a
    // monotone epoch raised whenever the consumer establishes a new cursor,
    // so executions a callback drives through execute_current at that same
    // cursor spend the same budget as the matched fill that started them.
    void open_point_epoch() noexcept;
    bool claim_recalculation() noexcept;
    bool invoke_input_callback(NativeStrategyHost& engine, const Bar& bar,
                               const NativeInputContext& context);
    bool invoke_tick_callback(NativeStrategyHost& engine, const Bar& bar,
                              const NativeTickContext& context);
    void invoke_callback(NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& coordinate);
    uint64_t take_ordinal(NativeStrategyHost&) {
        const uint64_t ordinal = next_timeline_ordinal_;
        if (ordinal == 0 || ordinal == std::numeric_limits<uint64_t>::max()) exhaust_ordinals();
        ++next_timeline_ordinal_;
        return ordinal;
    }
    [[noreturn]] static void exhaust_ordinals();
    void raise_floor(int64_t t);
    native_order::DriverEligibilityClass classify_driver(
            const NativeDriverPoint& point, bool continuous) const noexcept;
    native_order::MatchCursor make_cursor(const NativeDriverPoint& point, double t) const noexcept;
    native_order::PositionIdentity read_position(const NativeStrategyHost& engine) const;
    native_order::OpeningObservation read_opening(
            const NativeStrategyHost& engine, const native_order::RequestHandle& opening,
            int64_t cycle) const;
    native_order::TargetObservation read_target(
            const NativeStrategyHost& engine, const native_order::LiveRequest* live) const;
    void read_target_into(const NativeStrategyHost& engine, const native_order::LiveRequest* live,
                          native_order::TargetObservation& out,
                          std::vector<native_order::RequestHandle>& handles) const;
    void read_openings_into(const NativeStrategyHost& engine,
                            const std::vector<native_order::RequestHandle>& handles,
                            int64_t cycle, std::vector<native_order::OpeningObservation>& out,
                            const native_order::OpeningReadback* frozen = nullptr) const;
    std::optional<native_order::Side> scratch_cohort_side(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live);
    bool scratch_request_is_buy(const NativeStrategyHost& engine,
                                const native_order::LiveRequest& live);
    const native_order::TargetObservation* cached_cohort_target(
            const NativeStrategyHost& engine, const native_order::LiveRequest& live);
    void clear_cohort_target_cache() noexcept;
    void retarget_cohort_target_cache(const native_order::RequestHandle& predecessor,
                                      const native_order::RequestHandle& successor) noexcept;
    class CommandOpeningObservations;
    bool opens_under_block(
            const NativeStrategyHost&, const native_order::Request&, double units,
            const native_order::CommandContext&) const;
    native_order::CommandContext make_command_context(
            const NativeStrategyHost&, const native_order::Request&, native_order::CommandSurface,
            CommandOpeningObservations&, std::optional<NativeOrderLink::Quote>&,
            std::uint64_t previous = 0) const;
    void refresh_target_scalars(const NativeStrategyHost& engine,
                                native_order::TargetObservation& target) const noexcept;
    std::optional<native_order::Side> cohort_side(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live) const;
    bool request_is_buy(const NativeStrategyHost& engine,
                        const native_order::LiveRequest& live) const;
    bool admit_opening_inspect(const execution::SettlementInspection& inspect,
                               native_order::MatchRejectReason* reason) const;
    std::optional<native_order::MatchRejectReason> admission(
        std::uint64_t incarnation, double price, bool sells, bool opens, bool closes) const;
    double decision_rate(std::int64_t at) const;
    bool submit_account_order(NativeStrategyHost&, const native_order::Request&,
                              const NativeCoordinate&, native_order::RequestHandle&,
                              native_order::RequestOrigin);
    std::optional<std::size_t> record_margin_call(
        NativeStrategyHost&, const native_order::ExecutionAppliedEvent&,
        const native_order::MarginCallEvent&);
    // L9 generic risk limits. Every one of these is inert for a spec that
    // leaves `risk` unset, which is every source-projected spec.
    const NativeRiskLimits* risk_limits() const noexcept {
        const auto* spec = spec_ptr();
        return spec && spec->risk ? &*spec->risk : nullptr;
    }
    bool risk_blocked() const noexcept;
    // The risk day of an instant on the spec's own basis: the session day of
    // the run's calendar, or the civil day of the all-day calendar built for
    // the spec's timezone. nullopt where the calendar has no answer, which
    // leaves the ledger on the day it is already on. Every point of a script
    // bar is keyed on that bar's OWN open, so a bar never straddles two risk
    // days: its close point belongs to the day it opened in.
    std::optional<std::int64_t> risk_day(std::int64_t timestamp_ms) const;
    bool record_breach(NativeStrategyHost&, const native_order::NativeRiskEvent&);
    native_order::RequestHandle risk_close(const native_order::NativeRiskEvent&);
    void fail_preparation(NativeStrategyHost& engine, const native_order::PreparationError& error,
                          NativeFailureOperation operation);
    void catch_up_timeline() noexcept;
    bool install_mutation(NativeStrategyHost& engine, native_order::PreparedMutation&& prepared,
                          NativeFailureOperation operation, uint64_t ordinal);
    bool install_result(NativeStrategyHost&, const native_order::InstallResult&,
                        NativeFailureOperation, uint64_t ordinal);
    template<class... Events>
    bool install_events(NativeStrategyHost&, uint64_t ordinal, Events&&...);
    // One request-core mutation as a call site received it (the direct request-core forms):
    // applied by a direct form (Installed), or prepared to be installed here
    // (a token, with set_direct_mutation(false)), or neither. core_step
    // takes either answer; settle_step finishes it the way install_mutation
    // does -- a token is installed, an applied range is noted -- and answers
    // false when the run failed.
    using CoreStep = std::variant<native_order::Installed, native_order::PreparedMutation,
                                  native_order::NoChange, native_order::PreparationError>;
    static CoreStep core_step(native_order::Preparation<native_order::PreparedMutation>&& prepared);
    static CoreStep core_step(native_order::Preparation<native_order::Installed>&& applied);
    bool settle_step(NativeStrategyHost& engine, CoreStep&& step, NativeFailureOperation operation,
                     uint64_t ordinal);
    // One trigger transition handed to the request core with the run's
    // activation grid (R5 L8b), in the mutation mode above: the path matcher's
    // trigger step and the current stop-limit activation both take it, so the
    // core judges the reached price on the matcher's ladder at either one.
    CoreStep trigger_step(const native_order::RequestHandle& target,
                          const native_order::TriggerTransition& transition,
                          const native_order::EvaluationContext& context, bool open_grant,
                          std::optional<double> working_level = {});
    bool install_turn_step(NativeStrategyHost&, CoreStep, uint64_t ordinal);
    // What every install does once the core has committed: the committed
    // events noted, the cohort target cache cleared, the timeline caught up.
    void note_install(const native_order::EventRange& events) noexcept;
    bool install_execution(NativeStrategyHost& engine, native_order::PreparedExecution&& prepared,
                           const native_order::CommittedExecutionFacts& facts,
                           uint64_t ordinal);
    // install_execution for the core's direct form (the direct request-core forms): the second
    // half of check_execution, after the settlement, failing the run exactly
    // as an install that fails does. `open_activation_grant` is the one the
    // check was handed: the apply makes the same birth test.
    bool apply_execution(NativeStrategyHost& engine, const native_order::RequestHandle& target,
                         const native_order::ExecutionProposal& proposal,
                         const native_order::CommittedExecutionFacts& facts, uint64_t ordinal,
                         bool open_activation_grant);
    template<class Issue>
    void issue_at_call(NativeStrategyHost&, std::uint64_t previous, const Issue&);
    void place_installed(NativeStrategyHost&, const native_order::Request&,
                         const native_order::RequestHandle&, std::uint64_t previous,
                         std::optional<NativeOrderLink::Quote>&& quoted);
    native_order::SubmitResult submit_with_surface(
            NativeStrategyHost& engine, const native_order::Request& request,
            native_order::CommandSurface surface);
    native_order::ReplaceResult replace_with_surface(
            NativeStrategyHost& engine, const native_order::RequestHandle& target,
            const native_order::Request& request, native_order::CommandSurface surface,
            native_order::ReplaceOptions options = {});
    void queue_group_member(std::uint64_t incarnation);
    void drain_group(NativeStrategyHost& engine, const native_order::EventId& cause,
                     NativeFailureOperation operation,
                     std::optional<native_order::Side> closed = std::nullopt);
    void drain_after_applied(
            NativeStrategyHost& engine, const native_order::EventId& applied,
            const native_order::ExecutionAppliedEvent& fill, const NativeOrderLink::Delivery& delivery,
            const native_order::PositionIdentity& before, const native_order::EvaluationContext& evaluation);
    void cover_position(NativeStrategyHost& engine, native_order::EvaluationContext eval);
    void drain_parent_terminal(NativeStrategyHost& engine, const native_order::EventId& cause,
                               const native_order::RequestHandle& parent,
                               NativeFailureOperation operation);
    void drain_dependency_queue(
            NativeStrategyHost& engine,
            const std::vector<std::pair<native_order::EventId, native_order::RequestHandle>>& seeds,
            NativeFailureOperation operation, std::size_t pending_count = 0);
    detail::CommandScratchStore* dependency_scratch_ = nullptr;
    // Operation census only; neither scratch records nor these counters are
    // logical run state. The transaction is rolled back after every drain.
    struct DependencyScratchStats {
        std::uint64_t book_rows = 0, waiting_rows = 0, seed_rows = 0;
        std::uint64_t edge_rows = 0, queued_rows = 0, popped_rows = 0;
        std::uint64_t lookups = 0, max_lookup_reads = 0;
    } dependency_scratch_stats_;
    void observe_trails(NativeStrategyHost& engine, const NativeDriverPoint& point,
                        const native_order::MatchCursor& cursor, bool continuous,
                        double price);
    void record_driver(const NativeDriverPoint& point);
    // V19-B: the run's event retention (Window without a spec), and the
    // retirement itself: the acknowledged -- or, for a host that never
    // acknowledged, every -- journal event at or below the ordinal of the
    // oldest applied notification still queued, the kernel's own reader.
    NativeEventRetention retention() const noexcept;
    void retire_journal() noexcept;
    NativeCoordinate coordinate_from(const native_calendar::NativeInterval& interval,
                                     int script_index, int input_index, int64_t effective,
                                     NativePriceProvenance provenance,
                                     NativePathPhase phase) const;
    template<class Tick> bool preflight_ticks(NativeStrategyHost&, const Tick*, int);
    template<class Tick> bool push_tick_batch(NativeStrategyHost&, const Tick*, int);
    bool push_stream_price(NativeStrategyHost&, const TradeTick&, NativePriceProvenance);
    bool deliver_tick(NativeStrategyHost& engine, const TradeTick& tick);
    bool deliver_stream_calculation(NativeStrategyHost&, const TradeTick& quote);
    // The cooperative abort alone: check_abort_or_projection's first half, for
    // a boundary no host code has run since the last full check. Both answer
    // a boundary that passes inline and leave the failure to latch_abort and
    // latch_projection_mismatch (the reused per-pump storage).
    bool check_abort(NativeStrategyHost& engine, NativeFailureOperation operation,
                     uint64_t ordinal = 0) {
        if (failed()) return false;
        if (!engine.abort_requested_.load(std::memory_order_relaxed)) return true;
        latch_abort(engine, operation, ordinal);
        return false;
    }
    // The abort, then the projected engine fields against the applied spec
    // (projection_ok). Inside a pump (PumpScope) the second half is deferred to
    // the pump's own boundaries, so a callback or policy-hook boundary checks the
    // abort alone (v19, lane V19-C).
    bool check_abort_or_projection(NativeStrategyHost& engine, NativeFailureOperation operation,
                                   uint64_t ordinal = 0) {
        if (!check_abort(engine, operation, ordinal)) return false;
        return projection_deferred_ || check_projection(engine, operation, ordinal);
    }
    // The projection half alone, never deferred: an in-callback execution's own
    // precondition (execute_current).
    bool check_projection(NativeStrategyHost& engine, NativeFailureOperation operation,
                          uint64_t ordinal = 0) {
        if (projection_ok(engine)) return true;
        latch_projection_mismatch(engine, operation, ordinal);
        return false;
    }
    void latch_abort(NativeStrategyHost& engine, NativeFailureOperation operation, uint64_t ordinal);
    // SIGTERM is deliberately absent from the mid-bar abort checks above.
    // Called before the first host callback, between completed input bars,
    // or after all supplied inputs and the batch's natural final seal return.
    bool check_sigterm_abort(NativeStrategyHost& engine, bool strategy_started);
    void latch_projection_mismatch(NativeStrategyHost& engine, NativeFailureOperation operation,
                                   uint64_t ordinal);
    // One pump: a batch's whole input loop, or one public stream input. While
    // one is open, check_abort_or_projection defers its projection compare to
    // the pump's boundaries -- before its first input and after its last -- and
    // a host that writes a projected field inside the pump fails there, with
    // the pump's operation and ordinal 0. The outermost pump's end also hands
    // back the runtime block a call inside it installed (pump_ambient).
    // Derived call-stack state, never folded.
    class PumpScope {
    public:
        explicit PumpScope(NativeExecutionConsumer& consumer) noexcept
            : consumer_(consumer), prior_(consumer.projection_deferred_), risk_(consumer) {
            consumer_.projection_deferred_ = true;
        }
        ~PumpScope() {
            if (!prior_ && consumer_.ambient_installed_) {
                internal::uninstall_runtime_ambient(consumer_.ambient_,
                                                    consumer_.ambient_covered_);
                consumer_.ambient_installed_ = false;
            }
            consumer_.projection_deferred_ = prior_;
        }
        PumpScope(const PumpScope&) = delete;
        PumpScope& operator=(const PumpScope&) = delete;

    private:
        NativeExecutionConsumer& consumer_;
        bool prior_;
        NativeOrderLink::RiskRound risk_;
    };
    bool projection_deferred_ = false;
    void present_refusal(NativeStrategyHost& engine, const char* text,
                         RunFailureCode code = RunFailureCode::engine_invariant,
                         const RunFailureArgs& args = {});
    bool finalize_elapsed_input(NativeStrategyHost& engine, int64_t through_ms);
    bool finalize_last_bar(NativeStrategyHost& engine);
    bool finalize_observed_tick_slot(NativeStrategyHost& engine,
                                     const native_calendar::NativeInterval& interval,
                                     NativeCompletionKind kind);
    bool pre_open_birth_eligible(const native_order::RequestHandle&,
                                 const NativeDriverPoint&) const noexcept;
    void record_pre_open_birth(const native_order::Request&, const native_order::RequestHandle&);
    void grant_opening(const NativeCoordinate&, const native_order::RequestHandle&);
    // The open activation grant of one handle at one point (begin_open_
    // activation): true only for a handle recorded under the scope, at the
    // exact Open point the scope began at -- ordinal, effective time and phase.
    // It is separate from the pre-open market requests. The bool every core call that tests a
    // birth gate is handed; false whenever no scope ever recorded a handle.
    bool open_activation_granted(const native_order::RequestHandle&,
                                 const NativeCoordinate&) const noexcept;
    // Records the handle a submit or replace left live while the scope is open,
    // whatever its trigger kind; a no-op outside the scope.
    void record_activation_birth(NativeStrategyHost&, const native_order::RequestHandle&);
    void grant_delivery(NativeStrategyHost&, const native_order::RequestHandle&,
                        const NativeCoordinate&);
    // Drops one handle's grant; a no-op for a handle holding none.
    void revoke_activation_birth(const native_order::RequestHandle&);
    void note_committed_events(const native_order::EventRange& events) noexcept;
    void note_cohort_receipts() noexcept;
    // Advance only final rows. Debug notification checks need no digest
    // answer over the suffix whose applied callbacks have not returned.
    void advance_closed_rows_prefix(const TradeLedger& rows) const;
    void verify_closed_rows(const NativeStrategyHost& engine) const;
    void rewind_closed_rows(std::size_t first) const;
    void write_streamed_trade(const BacktestEngine& engine, std::size_t global,
                               const TradeC& row) const;
    void fill_streamed_report(const BacktestEngine& engine, ReportC* out) const;
    uint64_t spec_digest(const NativeRunSpec& spec, uint64_t run_base) const noexcept;
    std::optional<std::uint64_t> past_listed_days(const NativeRunSpec& spec) const;
    void forget_spec_digests() const noexcept;

    // Source services survive source-adapter destruction in the base consumer,
    // preserving the generated source-host layout. The typed workspaces release
    // their stores/backings at run end and keep only the final digest/status
    // for the existing post-run source hash until the next admitted reset.
    std::array<std::shared_ptr<void>,
               static_cast<std::size_t>(CommandScratchBinding::Count)> command_scratch_owners_;
    struct RunCommandScratch;
    std::array<std::shared_ptr<RunCommandScratch>, 3> run_command_scratch_;
    void release_run_command_scratch() noexcept;
    NativeLifecycle state_{NativeUnconfigured{}};
    // One native callback target, borrowed for the lifetime of this run.
    NativeStrategyHost* downcast_host_ = nullptr;
    // The running spec and the label policy the per-bar interval lookups
    // read, taken once per begin_ready (cache_running_policy). Non-null
    // exactly while state_ holds NativeRunning: that alternative's spec lives
    // in place in state_, no in-run path writes the fields the policy is
    // derived from (the begin-time declarations rewrite `subscriptions` and
    // `auxiliary_feed` alone, and pairing_ is only written before Running),
    // and every other write of state_ is preceded by leave_running(). While
    // it is null, spec_ptr() and the three predicates probe as they always
    // did. Derived, never folded.
    const NativeRunSpec* running_spec_ = nullptr;
    bool running_undetected_ = false;
    bool running_tolerant_labels_ = false;
    bool running_raw_labels_ = false;
    void cache_running_policy() noexcept;
    // Physical settings only. Each attempt snapshots before any host provider
    // can construct a run store; an idle replacement leaves that copy intact.
    // Layout 27 reserved three copies of the policy through ledger_cache_max_bytes.
    // Keep the hot settings inline. The temporary admission image and the
    // source link settings have stable owners outside the live reader's layout.
    struct AdmissionPolicies {
        CacheDefaults cache;
        TradeCachePolicy trade;
        CacheDefaults::LinkWindows link;
        std::size_t row_store_bytes = std::numeric_limits<std::size_t>::max();
        internal::RowStores rows;
    };
    CacheDefaults cache_policy_config_{}, cache_policy_run_{};
    TradeCachePolicy trade_cache_config_{}, trade_cache_run_{};
    std::unique_ptr<AdmissionPolicies> attempt_ = std::make_unique<AdmissionPolicies>();
    std::unique_ptr<detail::PendingWindows> link_config_ = std::make_unique<detail::PendingWindows>();
    std::unique_ptr<CacheDefaults::LinkWindows> link_run_ = std::make_unique<CacheDefaults::LinkWindows>();
    static_assert(2 * (sizeof(CacheDefaults) + sizeof(TradeCachePolicy))
                  + sizeof(attempt_) + sizeof(link_config_) + sizeof(link_run_)
                  == 3 * offsetof(CacheDefaults, order_cache_bytes));
    ScratchIoPolicy scratch_io_policy_config_{};
    ScratchIoPolicy scratch_io_policy_attempt_{};
    ScratchIoPolicy scratch_io_policy_run_{};
    bool cache_policy_preparing_ = false;
    void leave_running() noexcept { running_spec_ = nullptr; }
    // The caches beside the lookups they replace, compared bit for bit by
    // tests/test_native_callback_caches.cpp.
    friend struct NativeExecutionConsumerProbe;
    uint64_t consumed_high_water_ = 0;
    // The attempt ledger, report presentation only, never a run input, hashed
    // or reset by a run. rows_current_: the retained rows belong to the latest
    // attempt that could own them (set by begin_ready after the reset, cleared
    // by a call entered while nothing is live). batch_current_: the latest
    // call began (what fill_report gates on; cleared by a call over a live
    // attempt, restored by the outermost call's exit). in_attempt_call_: open.
    bool rows_current_ = true;
    bool batch_current_ = true;
    bool in_attempt_call_ = false;
    std::string bound_session_key_;
    native_order::WorkingRequestCore requests_{{"unbound", 1}};
    uint64_t next_timeline_ordinal_ = 1;
    int64_t decision_floor_ms_ = 0;
    bool has_floor_ = false;
    native_calendar::SessionCalendar calendar_{};
    native_calendar::Timeframe input_tf_{};
    native_calendar::Timeframe script_tf_{};
    std::optional<native_calendar::Timeframe> intrabar_tf_;
    native_calendar::TimeframeCompatibility pairing_{};
    // Representation-only bindings: continuation identity folds their logical
    // content through bound_bar_components_, never pointer addresses or tags.
    struct BarViewBinding {
        detail::ScratchArray<std::optional<NativeInstrumentFeedView>> descriptors;
        detail::ScratchArray<const NativeInstrumentFeedView*> slots;
        DayLabels chart_labels;
        // Ordered chart bars with no contributing input. Derived from the
        // host's recorded series; they never enter the lower feed.
        std::vector<Bar> chart_only;
        std::unique_ptr<NativeLowerPathSource> lower_path;
        NativeBarView lower_segment{nullptr, 0};
        std::size_t lower_count = 0; // represented by the lower component digest
        NativeBarViews context() const noexcept {
            return {slots.empty() ? nullptr : slots.data(), slots.size(),
                    lower_path.get(), lower_segment};
        }
        bool borrowed() const noexcept {
            if (lower_path) return true;
            for (const auto* slot : slots) if (slot != nullptr) return true;
            return false;
        }
    };
    BarViewBinding pending_bar_views_;
    BarViewBinding active_bar_views_;
    std::optional<SpecBarDigests> bound_bar_components_;
    bool detached_bar_views_ = false;
    void detach_bar_views() noexcept;
    std::optional<NativeFxCurve> staged_fx_curve_;
    bool staged_ingress_fx_ = false;
    bool in_callback_ = false;
    CallbackPhase callback_phase_ = CallbackPhase::None;
    bool preparing_begin_ = false;
    mutable bool consuming_request_ = false;
    bool draining_notifications_ = false;
    std::optional<CurrentExecutionFrame> current_frame_;
    const NativeCurrentPointView* published_point_ = nullptr; // borrowed during CalculationScope
    uint64_t pre_open_birth_point_ordinal_ = 0;
    int64_t pre_open_birth_time_ms_ = 0;
    std::vector<native_order::RequestHandle> pre_open_births_;
    // The open activation scope (begin_open_activation). open_activation_scope_
    // is call-stack state, never folded; the point and the handles recorded
    // under the scope are durable until the Open's match ends, and fold into
    // the continuation hash only while a handle is held.
    bool open_activation_scope_ = false;
    uint64_t activation_birth_point_ordinal_ = 0;
    int64_t activation_birth_time_ms_ = 0;
    std::vector<native_order::RequestHandle> activation_births_;
    std::vector<AppliedNotification> applied_notifications_;
    std::size_t notification_head_ = 0;
    bool processing_input_ = false;
    InputMode input_mode_ = InputMode::Unselected;
    // The decision floor is a time that the caller said, and no input has come since.
    bool time_said_ = false;
    int next_interval_index_ = 0;
    int next_script_index_ = 0;
    std::optional<int64_t> current_input_open_;
    std::optional<int64_t> observed_input_cursor_;
    std::optional<native_calendar::NativeInterval> last_accepted_input_;
    uint64_t last_tick_sequence_ = 0;
    bool has_tick_sequence_ = false;
    ScriptBucket script_{};
    // Declared higher-timeframe series: empty for every spec that declares
    // none, which is the whole source-projected population.
    std::vector<TimeframeSubscription> subscriptions_{};
    // Borrowed during subscription setup and pumping; cleared at each exit.
    // Transport, never continuation state. Live inputs have no successor.
    const Bar* subscription_input_bars_ = nullptr;
    int subscription_input_n_ = 0;
    std::optional<std::int64_t> subscription_next_input_ms(int index) const noexcept;

    // How many of the inputs the declared series were resolved over at begin
    // are warmup, i.e. where a stream's historical phase ends and its live
    // phase starts. -1 for a batch run, whose every input is historical.
    int subscription_warmup_inputs_ = -1;
    // Where this consumer's own evaluator states start in
    // NativeStrategyHost::security_eval_states_. Zero for every host that
    // registers none of its own, which is the whole established population.
    std::size_t subscription_states_base_ = 0;
    // The timeframe literals this consumer installed authoritative bars for.
    // Only these are removed at the next begin: a feed installed through the
    // engine's own public setter (the C ABI writes that same store) is host
    // ingress and survives.
    std::vector<std::string> subscription_feed_tfs_{};
    // The declared auxiliary feed's parsed timeframe, and the bars a realtime
    // stream appended to it with their running content digest. All three are
    // empty for every run that declares no feed.
    std::optional<native_calendar::Timeframe> auxiliary_tf_{};
    std::vector<Bar> auxiliary_appended_{};
    std::uint64_t auxiliary_appended_digest_ = 0;
    // True only inside the kernel's own registration of the declared series,
    // which runs after the run is Running and calls no host callback.
    bool wiring_subscriptions_ = false;
    // True only inside on_native_run_begin, where
    // declare_timeframe_subscriptions() is legal.
    bool in_run_begin_ = false;
    // Whether the trading hours end the bar of a declared series that they cut
    // (TimeframeAggregator::set_hours_end_bars). True: it comes with the last
    // input of the hours and holds nothing from behind the close. False: a bar
    // behind the close belongs to its cell of the grid. It stands before the
    // run's first input, so no hash folds it.
    bool hours_end_series_bars_ = true;
    // Borrowed begin arguments, valid only inside one public begin call.
    const Bar* begin_bars_ = nullptr;
    int begin_n_ = 0;
    bool begin_is_stream_ = false, run_is_stream_ = false;  // run_is_stream_ lasts the whole run
    // The input array pump_batch is consuming, borrowed for that call alone:
    // the bars a script bar's session-day facts read before and after it
    // (present_session_day). Input, not state, like the subscription view.
    const Bar* pump_bars_ = nullptr;
    int pump_n_ = 0;
    // The last script bar present_session_day read off the pumped array: its
    // final input's index and its label, which is the next bar's "before".
    mutable int pumped_last_index_ = -1;
    mutable int64_t pumped_last_label_ = 0;
    // The session day the facts were last read on: a memo over the run's
    // calendar, rebuilt whenever calendar_ is, so one session day is resolved
    // once rather than once per bar. Derived, never folded.
    mutable std::optional<native_calendar::NativeSessionDay> session_day_memo_;
    // Every session day read off calendar_, for every interval and in-session
    // lookup the consumer makes (native_calendar_memo.hpp): the few days a
    // run's bars fall in are resolved once, not once per lookup. A memo over
    // calendar_ alone, rebuilt whenever calendar_ is. Derived, never folded.
    mutable native_calendar::SessionDayMemo calendar_memo_;
    // The last two session points answered (session_point). Derived, never
    // folded; a point whose resolution threw is never held.
    mutable std::array<SessionPointMemo, 2> session_points_{};
    mutable std::size_t session_point_next_ = 0;
    // The last few entries certify_cycle made, certified or not (a bar asks
    // for its own day and its neighbours'), and the one asked last. Derived,
    // never folded.
    mutable std::array<CertifiedCycle, 4> certified_cycles_{};
    mutable std::size_t certified_cycle_next_ = 0;
    mutable std::size_t certified_cycle_last_ = 0;
    // Forget every memo over the calendar and the lookups it keys: called
    // wherever calendar_ is rebuilt.
    void reset_calendar_memos() const noexcept {
        session_day_memo_.reset();
        calendar_memo_.reset();
        session_points_ = {};
        session_point_next_ = 0;
        for (CertifiedCycle& cycle : certified_cycles_) cycle.origin_ms = cycle.next_origin_ms = 0;
        certified_cycle_next_ = 0;
        certified_cycle_last_ = 0;
        clock_.clear();
    }
    struct TickVolume {
        int64_t units = 0;
        double sum = 0.0;
        double compensation = 0.0;
        double divisor = 1.0;
        int decimal_places = 0;
        bool exact = false;

        void reset(const std::optional<double>& step) noexcept;
        void add(double quantity) noexcept;
        double value() const noexcept;
        double decimal_value(int64_t quantity_units) const noexcept;
    };
    TickVolume forming_tick_volume_{};
    TickVolume partial_tick_volume_{};
    Bar forming_{};
    bool has_forming_ = false;
    double last_price_ = 0.0;
    bool has_last_price_ = false;
    int64_t last_print_time_ms_ = 0;
    // Last queue place issued before the most recent calculation began.
    uint64_t last_place_before_calculation_ = 0;
    std::optional<bool> running_calculations_; // absent for a host without a schedule
    bool has_stream_marks_ = false;
    // How a period of a series ends whose last slots stay empty. True: as the
    // instrument's type says, with the last input it has for a listed type and
    // for none, and with the first input of the next period for forex, cfd and
    // crypto. False: a period within the day ends with its last input for every
    // type, and a longer one that has bars of its own waits for its scheduled
    // close where the hours run round the clock. It stands before the run's
    // first input, so no hash folds it.
    bool type_ends_short_periods_ = true;
    // How a week or a month of a series is dated. True: by its first day with a
    // bar, unless a list of dates names its first day. False: by the day on
    // which it opens, that is the first one of a run round the clock, and every
    // one in hours of several windows or of several weeks. Not hashed either.
    bool first_bar_dates_periods_ = true;
    // What counts for the largest position. True: the size held after every
    // fill. False: the size held at the host's own marks of the report, and
    // nothing between them. The report policy sets the default. Not hashed either.
    bool fills_raise_position_peaks_ = true;
    std::vector<NativeDriverPoint> driver_log_;
    std::vector<NativeAccountObservation> account_log_;
    // V19-B: the newest driver point and account observation the run
    // produced, retained or not -- the stream's high water, which
    // event_high_water() answers under every retention -- and the chart
    // opens of the last two walked points for FX rolls. The high waters are
    // readback state only.
    struct DriverMark {
        uint64_t ordinal = 0;
        int64_t fx_time_ms = 0;
    };
    uint64_t last_driver_ordinal_ = 0;
    uint64_t last_account_ordinal_ = 0;
    std::array<DriverMark, 2> driver_marks_{};
    std::size_t driver_mark_count_ = 0;
    std::uint64_t applied_events_ = 0;
    NativeDecisionContext callback_context_{};
    // Borrowed while the input is consumed. No callback can edit the stamp or the interval.
    struct AcceptedInput {
        const NativeInputContext& context;
        const Bar& bar;
        std::int64_t stamp;
        const native_calendar::NativeInterval& interval;
    };
    const AcceptedInput* accepted_input_ = nullptr;
    std::optional<NativeInputContext> input_callback_context_;
    std::optional<Bar> input_callback_bar_;
    std::optional<NativeTickContext> tick_callback_context_;
    std::optional<Bar> tick_callback_bar_;
    NativeDriverStatistics driver_statistics_{};
    std::optional<native_calendar::TimezoneIdentityDescriptor> tz_identity_{};
    // Derived receipt cursor: it can be reconstructed from the immutable
    // command history and only lets source projections skip empty polls.
    uint64_t terminal_receipt_high_water_ = 0;
    // V19-B: whether the host acknowledged at least once this run, and the
    // newest ordinal it acknowledged. Reader bookkeeping for the journal
    // window -- it decides which retained events a later boundary retires and
    // nothing else -- so, like the receipt watermark above, it is folded into
    // nothing. Reset at begin.
    bool events_acknowledged_ = false;
    uint64_t acknowledged_through_ = 0;
    // What the window let go unread, per kind (events_dropped). Reader
    // bookkeeping like the acknowledgement above: folded into nothing.
    uint64_t dropped_commands_ = 0;
    uint64_t dropped_drivers_ = 0;
    uint64_t dropped_accounts_ = 0;
    std::unique_ptr<NativeOrderLink> orders_;
    // L9: the risk ledger and the all-day calendar a CalendarDayInTimezone
    // basis keys on. The ledger folds into the continuation digest only under
    // a declared `risk` block; the calendar is derived from the already
    // hashed spec and folds nothing, exactly as `calendar_` does.
    RiskLedger risk_{};
    std::optional<native_calendar::SessionCalendar> risk_day_calendar_;
    std::array<CohortTargetCacheEntry, 16> cohort_target_cache_{};
    std::size_t cohort_target_cache_size_ = 0;
    // Cleared at staged ingress.
    mutable RunClock clock_{};
    static_assert(sizeof(RunClock) == 248);
    // The host excursion and bracket-cause integration: the spec's bar-array digests, taken once per staged spec.
    // A pure cache of values the continuation already folds -- configure and
    // the two run-begin declarations that rewrite an array clear it -- so a
    // continuation read at every report point is not linear in the feed.
    mutable std::optional<SpecBarDigests> spec_bar_digests_;
    const SpecBarDigests& spec_bar_digests(const NativeRunSpec& spec) const noexcept;
    // The spec as the continuation folds it, one word taken once per
    // applied spec and run generation (spec_digest). The same pure cache
    // discipline as spec_bar_digests_, cleared with it (forget_spec_digests).
    mutable std::optional<uint64_t> spec_digest_;
    mutable uint64_t spec_digest_run_base_ = 0;
    // Running digests of the order core's append-only rows, folded once
    // each at the commit that adds the row (note_committed_events,
    // note_cohort_receipts) and folded into the continuation as (count, h):
    // every committed event's compact record, the group-effect receipts and
    // the cohort receipts. Reset with the request core in begin_ready.
    AppendDigest event_records_{};
    AppendDigest group_receipts_{};
    AppendDigest cohort_receipts_{};
    // Closed rows: the running digest over
    // trades_[0, closed_rows_digested_), and the mark below which rows are
    // final -- every row an execution booked whose applied notification has
    // returned. Derived from the engine's rows; reset with them in begin_ready.
    mutable std::uint64_t closed_rows_digest_ = 1469598103934665603ULL;
    mutable std::size_t closed_rows_digested_ = 0;
    std::size_t closed_rows_final_ = 0;
    // Only the newest checkpoints stay resident. An older amendment restarts
    // at the sealed seed and replays exact rows from the external ledger.
    static constexpr std::size_t kClosedRowCheckpoints = 64;
    mutable std::vector<std::uint64_t> closed_row_prefix_ = [] {
        std::vector<std::uint64_t> values;
        values.reserve(kClosedRowCheckpoints);
        return values;
    }();
    ClosedTradePrefix closed_trade_prefix_;
    std::int64_t closed_trade_seal_bar_ = std::numeric_limits<std::int64_t>::min();
    // The size of the ledger when every row that may go had been found.
    mutable std::size_t closed_rows_searched_ = 0;
    // Report output only: neither this fold nor ClosedTradeReport participates
    // in StateFold, closed_rows_digest or the source host extension hash.
    // Persistent state advances at seal only; finalization folds a COPY.
    struct ReportTradeSummary {
        pf_report_sink_summary_v1 value{};
        double cumulative = 0.0;
        double peak = 0.0;
        bool has_trade = false;
        void fold(const TradeC& row) noexcept;
    };
    struct ClosedTradeReport {
        explicit ClosedTradeReport(double capital)
            : all(metrics::TradeFilter::ALL, capital),
              longs(metrics::TradeFilter::LONG, capital),
              shorts(metrics::TradeFilter::SHORT, capital) {}
        metrics::TradeStatsAccumulator all, longs, shorts;
        ReportTradeSummary summary;
        // Selected carry-in validation must still inspect sealed entry times.
        std::int64_t first_entry_time = std::numeric_limits<std::int64_t>::max();
    };
    std::unique_ptr<ClosedTradeReport> closed_trade_report_;
    // A phase is 0..4. Its u64 fold XORs only the low three bits; on each
    // residue modulo 8 the whole prefix is affine in the remaining bits.
    // Nine basis seeds replay that prefix for ANY incoming hash, preserving
    // the pre-refold hash's historical (0, initial_digest, all phases) shape
    // without keeping a phase per sealed row or changing a hash constant.
    std::array<std::uint64_t, 9> sealed_exit_phase_basis_{{0, 1, 2, 3, 4, 5, 6, 7, 8}};
    bool exit_phases_restarted_ = false;
    // A host-owned margin verdict is part of the continuation only when the
    // generic spec actually exposes an initial-margin gate.  Source specs do
    // not set that gate, preserving their established fingerprint while the
    // new generic authority remains hash-visible for native hosts.
    mutable AppendDigest precommit_digest_{};
    // L5 calculation timing. All of this is derived observation over the
    // already hashed driver/notification state: the partial bar is the fold
    // of points the driver log already holds, the epoch is a cursor counter,
    // and the two totals are readbacks. They fold into the continuation
    // digest only for a spec that actually opted into a non-default cadence,
    // so a default spec keeps the continuation identity it had before this
    // lane (the precommit_digest_ precedent).
    Bar partial_{};
    bool partial_has_ = false;
    // The bar a mid-path callback is calculating: the script bar under
    // delivery in batch, the print's value bar in a stream. Borrowed nowhere:
    // it is an owning copy taken when delivery begins.
    Bar calculating_bar_{};
    bool calculating_bar_has_ = false;
    int64_t partial_script_open_ms_ = 0;
    uint64_t point_epoch_ = 0;
    uint64_t recalc_epoch_ = 0;
    uint32_t recalc_epoch_count_ = 0;
    uint64_t recalculations_ = 0;
    uint64_t recalculations_skipped_ = 0;
    bool match_row_reuse_ = true;
    // The target a matcher read builds when the cohort cache does not answer
    // it (read_target_into), and the cohort's lot handles that read collects:
    // one read at a time, each consumed before the next.
    native_order::TargetObservation match_target_;
    std::vector<native_order::RequestHandle> match_target_handles_;
    // Whether match_path tests a priced trigger against the path before the
    // rest of its row (set_match_band_precheck). A choice between two
    // computations of the same values, so it is not run state either.
    bool match_band_precheck_ = true;
    // Sample workspace cleared at each script bar, never read across bars.
    std::vector<double> intrabar_samples_;
    // set_point_guards. Like match_row_reuse_, a choice between two
    // computations of the same values, not run state.
    bool point_guards_ = true;
    // The host's parked lookup cache (adopt_host_cache) and its switch.
    // Never read by the consumer, dropped at every run begin.
    std::unique_ptr<NativeHostCache> host_cache_;
    bool host_cache_enabled_ = true;
    // set_retire_every_point's switch; kRetireEveryPointDefault above.
    bool retire_every_point_ = kRetireEveryPointDefault;
    // set_retention_override's choice, when a test made one.
    std::optional<NativeEventRetention> retention_override_;
    // V19-B: the chain root of every replace successor, as the core's chain
    // index records it -- durable cohort state the continuation folds once
    // per replace (note_committed_events). Reset with the other digests.
    AppendDigest chain_roots_{};
    // Each gap finishes one range. Its endpoints fold once at installation;
    // the open range stays separate because later handles can extend it.
    AppendDigest issued_ranges_{};
    // set_direct_mutation's switch. Like match_row_reuse_, a choice between
    // two computations of the same values, not run state; declared last so no
    // member the consumer reads at every point changes offset.
    bool direct_mutation_ = true;
    // drain_after_applied's lists (the group recipients, the waiting
    // children, the bound closes), read one after another into this scratch:
    // capacity only between fills, never run state, folded into nothing. A
    // drain runs inside the settlement of one fill, where no host command can
    // start another.
    std::vector<native_order::RequestHandle> drain_handles_;
    // drain_after_applied's seeds for the dependency queue, the same kind of
    // scratch: cleared where the drain starts, read by the queue it hands
    // them to, capacity only between fills.
    std::vector<std::pair<native_order::EventId, native_order::RequestHandle>> drain_seeds_;
    // consume_matched_request's precommit view, written whole for each fill
    // and shown to the host only inside that fill's precommit call (which
    // cannot start another fill), so its closed-row vector keeps capacity
    // instead of being allocated at every closing fill.
    NativePrecommitView precommit_view_;
    // set_quiet_point_match's switch, a choice between two computations of
    // the same values, and the points the short-cut matched this run (reset
    // at every begin): a witness's probe, never read by the run, folded into
    // nothing.
    bool quiet_point_match_ = true;
    uint64_t quiet_points_ = 0;
    // The hooks the host declared it implements (declare_bar_open_hook,
    // declare_precommit_hook): both, until it declares otherwise.
    bool bar_open_hook_ = true;
    bool precommit_hook_ = true;
    // pump_ambient's block, the block it covers while it is installed, and
    // the switch and count (the per-pump state cache). Library state held for one pump,
    // never run state, folded into nothing.
    internal::RuntimeAmbient ambient_{};
    internal::RuntimeAmbient* ambient_covered_ = nullptr;
    bool ambient_installed_ = false;
    bool runtime_ambient_enabled_ = true;
    uint64_t ambient_installs_ = 0;
    // The settlement carry's switch and count (set_settlement_carry), and its
    // generation stamp: the fills this consumer has settled, advanced at each
    // settlement, so a stage carried across a precommit call settles only
    // when no fill settled inside the call. Library state, never run state,
    // folded into nothing.
    bool settlement_carry_ = true;
    uint64_t carried_settlements_ = 0;
    uint64_t settlement_generation_ = 0;

public:
    // The selected-window query fence (pineforge/query_refusal.hpp): whether
    // `engine` must refuse broker_state_hash(), stream_state_hash() and the two
    // C exports that wrap them. It reads the engine's execution slot and, for a
    // slot with selected provenance (`native` false), the open flag below --
    // nothing else: no bound(), no execution_consumer() (which would create a
    // consumer), no virtual, no hook, no allocation. `native` true is no
    // selected-run provenance and is never closed. A selected engine is closed
    // unless its current consumer holds positive open evidence, so a copy, which
    // loses the consumer, reads closed and never reopens as OFF. Query and
    // report-control eligibility only; no hash folds it.
    static bool selected_query_closed(const BacktestEngine& engine) noexcept;

    // The reentry barrier of a report read, asked by NativeStrategyHost::fill_report
    // BEFORE its rows_are_current gate. A report read from inside a capture or
    // an observer call (the epoch's `dispatching` is held) is refused: the
    // helper latches dispatch_reentry_refused, writes the empty report whole and
    // answers true, so no present_report recurses and the first cause stands. It
    // answers false for every other read, including every OFF engine and a
    // copied value. It reads the slot's pointer in place, allocates nothing and
    // never creates a consumer. The observation getter is not a report read and
    // stays allowed inside the dispatch.
    static bool refuse_report_in_dispatch(const BacktestEngine& engine,
                                          ReportC* out) noexcept;

    // The report router, asked by NativeStrategyHost::fill_report right after its
    // rows_are_current gate. A streamable sink uses its prefix/resident-tail
    // path even before a capture seals. Other reads return false for an OFF
    // engine, an admitted-open selected run, or a generation without a window
    // or observer. Remaining reads return true for a closed generation -- a
    // selected window that has sealed, or a generation admitted with an observer
    // (a window or not) that has sealed -- with `*out` written whole: the empty
    // report (every array NULL, every count zero, never freed) unless the
    // engine's own bound consumer holds a captured presentation whose results are
    // open, which a failed, aborted or observer-faulted generation never does, so
    // no present_report runs after any boundary. A local report receives the
    // capture's values; its output-only suffix runs (metrics, diagnostics,
    // trace and recorded hashes) without dispatching any host callback. A sink
    // uses scratch equity. The finished report is published by one assignment,
    // so a throw frees the local and leaves `*out` alone. Repeated reads reuse
    // the capture. The slot is read in place and no consumer is created; a
    // copied value, which lost its consumer, reads empty. All array storage
    // returned without a sink remains independently owned by the caller.
    static bool fill_selected_report(const BacktestEngine& engine, ReportC* out);
    // Borrow the captured open-lot view for T emission. Closed rows stay in
    // the ledger; the returned storage is never attached to a caller's report.
    static bool report_sink_open_trades(const BacktestEngine& engine,
                                        const TradeC*& rows, int& count) noexcept;
    // Final completed-bar boundary, before a success trailer commits the sink.
    // True means the invocation was aborted and the writer was abandoned.
    static bool abort_before_sink_trailer(BacktestEngine& engine);
    // Explicit ordinary-curve reconstruction for internal array consumers.
    // Sink removal refuses while scratch is live and never invokes this bridge.
    static void restore_report_sink_equity_curve(BacktestEngine& engine);

    // The private bridges behind the four C accessors of
    // pineforge/execution_observer.h and pineforge/selected_window.h. The free
    // functions native_set_execution_observer_v1, native_execution_observation_v1,
    // native_set_selected_window_v1 and native_selected_window_counts_v1 of this
    // epoch delegate here, so the C shims neither allocate nor catch. Each one
    // validates its raw pointers, struct_size and version before it reads
    // another field or changes anything, and answers -1 for a failure of that
    // kind: a null engine or output, a wrong size or version, a null
    // before_results, or window bounds outside T < E within +-(2^53 - 1).
    //
    // A getter reads the engine's execution slot in place: it creates no
    // consumer, calls no host code, builds its answer in a local and writes the
    // caller's output once, whole, on success; a refusal leaves that output
    // alone. execution_observation_v1 answers a fresh snapshot (struct_size and
    // version set, everything else zero) when no consumer is bound, and is
    // allowed inside a dispatch. selected_window_counts_v1 answers 0 only while
    // the latest attempt owns successful selected results, and -2 otherwise,
    // with no consumer bound included.
    //
    // A setter answers -2 for an execution contract other than the 2 that
    // NativeStrategyHost::execution_contract() reports (and, for a non-null observer
    // only, while the v1 report mode or the pending legacy equity mode is
    // SUMMARY_ONLY; that check precedes the -3 answer), -3 for a consumer that is
    // busy (selected_epoch_busy) and -4 when a descriptor needs a consumer and
    // none can be allocated. It copies or clears only its pending descriptor and
    // registration flag (never phase_observed or admitted_selected), and a
    // refusal changes nothing: the first cause, the run failure record and the
    // slot's provenance included. A null descriptor with no consumer bound is
    // accepted without allocating one. No exception leaves any of them.
    static int set_execution_observer_v1(BacktestEngine* engine,
                                         const pf_execution_observer_v1* observer) noexcept;
    static int execution_observation_v1(const BacktestEngine* engine,
                                        pf_execution_observation_v1* out) noexcept;
    static int set_selected_window_v1(BacktestEngine* engine,
                                      const pf_selected_window_config_v1* config) noexcept;
    static int selected_window_counts_v1(const BacktestEngine* engine,
                                         pf_selected_window_counts_v1* out) noexcept;

    // The source adapter's read of the selected window, never a C export: the
    // pending configuration (what the next admitted generation will take, read
    // at prepare_native_begin) and the admitted one (what the running generation
    // took, read inside the adapter's callbacks). Each reads the slot's pointer
    // in place and copies the configuration to *out only when it exists,
    // answering true; a null `out`, no consumer or an unset configuration
    // answers false and leaves *out alone. No allocation, callback, mint,
    // validation or mutation, and a true answer does not make a run admitted.
    static bool selected_window_pending(const BacktestEngine& engine,
                                        pf_selected_window_config_v1* out) noexcept;
    static bool observer_registered(const BacktestEngine& engine) noexcept;
    static bool selected_window_admitted(const BacktestEngine& engine,
                                         pf_selected_window_config_v1* out) noexcept;

    // Pending or admitted selected/observer capture needs a sink for non-FULL
    // reports until an exact omitted-sequence adapter exists. Reads only.
    static bool report_capture_needs_sink(const BacktestEngine& engine,
                                          bool include_pending = true) noexcept;

    // Frees the presentation capture (drop_presentation).
    ~NativeExecutionConsumer() override;

private:
    // The lifecycle primitives, called only on `engine`'s own bound consumer.
    // begin_admitted runs once admission has accepted the run and before its
    // first execution hook, writes the slot's provenance (`native` is
    // !selected) and this consumer's open flag together, and is never reached
    // by a refused begin or configure. seal runs when the run ends Completed,
    // Failed or Aborted: it clears the flag and leaves provenance alone, so a
    // selected engine reads closed from then on.
    void selected_query_begin_admitted(NativeStrategyHost& engine, bool selected) noexcept;
    void selected_query_seal() noexcept;
    // Positive evidence that this consumer's selected run is open. Never
    // hashed, never a broker or trading-state input. Declared last so no member
    // the consumer reads at every point changes offset.
    bool selected_open_ = false;
    // The presentation capture of a selected run. A selected success tail calls
    // capture_presentation once, before the seal: it builds a local report with
    // the trades, the nine diagnostic scalars and the independent equity view --
    // NativeStrategyHost::present_report takes, in the order fill_report gives it --
    // calls that virtual exactly once, frees the local if anything throws, and
    // moves it into presentation_ only on success (replacing, and so freeing, any
    // earlier capture), together with the equity length it took before that call
    // (presentation_metric_equity_len_). Nothing after present_report is
    // captured: the metrics, security diagnostics, trace and recorded hashes are
    // output-only and run after the seal, in fill_selected_report. The terminal
    // helper (terminal_success) is its one caller, under the epoch's dispatch
    // barrier.
    //
    // For a selected generation the equity view is the window's own curve, built
    // here before the one presentation hook: the engine's recorded observations
    // labelled in [T, E), in the order they were recorded, behind the anchor
    // (report::build_selected_equity_curve on sink OFF). With a sink, immutable
    // interior points stream to scratch and only the last min(W, M + 1) points
    // reach the hook, with that window length; the logical M + 1 stays private.
    // Their count M must equal the native window script
    // count, and a position, fill or account change before T is a failure, never
    // filtered out; each is a coded engine_invariant thrown before the hook.
    void capture_presentation(BacktestEngine& engine);
    // Frees and zeroes the capture and its metric equity length and closes both
    // flags. The destructor calls it, and the selected lifecycle will at
    // admission, so a new generation never inherits an old capture.
    void drop_presentation() noexcept;
    // Sink captures keep scalars and, for an ordinary observer capture, one
    // inline equity point. Closed rows live in the sealed prefix folds plus
    // the resident ledger; the editable open-lot view is owned separately.
    // Sink OFF keeps its original independently owned arrays.
    ReportC presentation_{};
    std::unique_ptr<TradeC[], internal::ReportTradeRows::Deleter> presentation_open_trades_;
    int presentation_open_trades_len_ = 0;
    bool presentation_sink_trades_ = false;
    pf_equity_point_t presentation_equity_tail_{};
    // The equity length the metrics read: the engine's recorded point count taken
    // before present_report ran (fill_metrics_section's `n`), which a
    // presentation may leave behind in presentation_.equity_curve_len, the length
    // a report reader sees. On the sink path this is also the logical M + 1,
    // hidden from the hook; the published count subtracts only the window points
    // the hook cut. Published with the capture, only once the capture
    // succeeded, and zeroed with it; the assembly never reads the engine's vector
    // for it. A selected capture's is M + 1: the window anchor and its M
    // observations. Its observation count, presentation_metric_observations_,
    // is declared with the selected report facts at the end of the members.
    int64_t presentation_metric_equity_len_ = 0;
    bool presentation_ready_ = false;
    // Whether the capture may be read: granted only after the execution observer
    // has validated, and only by the lifecycle that owns the seal. Report-control
    // state like selected_open_: never hashed, never a broker or trading-state
    // input. Declared last, like the members above, so no member the consumer
    // reads at every point changes offset.
    bool selected_results_open_ = false;
    // The setters' shared gate (set_execution_observer_v1 and
    // set_selected_window_v1), run once their descriptors validated: -2 for an
    // execution contract other than 2, then -3 when a bound consumer is busy.
    // With no consumer bound it binds one through the engine's own
    // execution_consumer() only when `bind_missing` (a descriptor is to be
    // stored), answering -4 if that allocation throws; without it the gate
    // answers 0 and leaves *out null, so a clear of nothing allocates nothing.
    // On 0 a nonnull *out is the consumer to write. Nothing is written here.
    static int gate_selected_setter(BacktestEngine* engine, bool bind_missing,
                                    NativeExecutionConsumer** out) noexcept;
    // Whether a setter must refuse as nonquiescent: the consumer is preparing a
    // begin, inside a callback or an input, in an attempt call, running, held
    // by a dispatch, or last observed Executing or Capturing (phase 1 or 2). A
    // persisted Sealed or Results phase alone is not busy. Reads only.
    bool selected_epoch_busy() const noexcept;
    // The observer and selected-window bookkeeping (native_selected_epoch.hpp).
    // Report and control state like selected_open_: never hashed, never a broker
    // or trading-state input. Declared last, like the members above, so no
    // member the consumer reads at every point changes offset.
    NativeSelectedEpoch selected_epoch_{};
    // The host's opaque state (adopt_host_state): dropped by the reset in
    // begin_ready, which a begin reaches only after its final pre-host check has
    // passed (see host_state()). Never read, hashed or recorded by the consumer.
    // Declared last, like the members above, so no member the consumer reads at
    // every point changes offset.
    std::unique_ptr<NativeHostState> host_state_;
    // The selected report's private facts, declared after every member above so
    // none of them changes offset. Report bookkeeping like selected_epoch_: never
    // hashed, never a broker or trading-state input, and no host can write them.
    // The observation count the equity block divides exposure by, held beside
    // presentation_metric_equity_len_ and apart from the presented report in the
    // same way: M for a selected capture, the length itself for every other.
    // Published and zeroed with the capture.
    int64_t presentation_metric_observations_ = 0;
    // A selected generation's buy-and-hold facts, reset at admission: the open of
    // the first chart bar at or after T, and the close of the latest one or of an
    // input behind it. A chart bar has its own prices, which can be others than
    // its inputs'. NaN until the window has one, so an empty selected coverage
    // never borrows a pre-roll price.
    bool selected_has_window_input_ = false;
    double selected_first_open_ = std::numeric_limits<double>::quiet_NaN();
    double selected_last_close_ = std::numeric_limits<double>::quiet_NaN();

    // The selected epoch's lifecycle: the admission, terminal and exit halves
    // that write selected_epoch_.observation. The nine public entries are their
    // only callers (run_simple, run_tf, run_rich, stream_begin, stream_push_bar,
    // stream_push_tick, stream_push_ticks, stream_advance_time, stream_end), and
    // begin_ready admits.
    //
    // A handle is tracked when a window or an observer is pending, or once it has
    // minted an attempt or a generation (a counter is nonzero, and stays so).
    // Every path below is gated on it: a handle that never was opted in keeps
    // its callbacks, their order and its rendered texts exactly as before.
    bool selected_epoch_tracked() const noexcept {
        return selected_epoch_.window_configured || selected_epoch_.observer_registered
            || selected_epoch_.attempt_counter != 0 || selected_epoch_.generation_counter != 0;
    }

    // The exit half, opened FIRST by every public entry, before AttemptScope, so
    // it is destroyed after the AttemptScope and every pump and callback frame
    // have unwound. The constructor records, before the entry runs anything,
    // whether the handle is tracked, whether this call is nested under an
    // attempt, a begin, a callback, an input or a dispatch, and (for a tracked
    // handle) std::uncaught_exceptions(). `allow_live` lets a
    // NORMAL return that leaves the run Running keep its generation open: true
    // for stream_begin and the pushes and the time advance, false for the batch
    // runs and stream_end. The destructor is noexcept and renders, dispatches,
    // allocates and moves a NativeRunSpec never. Its selected-epoch half does
    // nothing for an untracked handle or nested call; outer run exits always
    // detach borrowed bar bindings. Otherwise it closes an epoch that is STILL
    // Executing or Capturing (close_open_epoch_at_exit) and leaves a Sealed or
    // Results one alone, so a refused attempt that merely latched NativeFailed
    // before admission never rewrites an earlier generation.
    class EntryExitGuard {
        NativeExecutionConsumer& c_;
        NativeStrategyHost& engine_;
        const bool tracked_;
        const int uncaught_;
        const bool nested_;
        const bool allow_live_;
        detail::RunCacheDiagnosticsScope cache_diagnostics_scope_;
        detail::TaLookbackScope ta_lookback_scope_;
    public:
        // Inline: stream pushes are per-input entries. Keep the lifecycle
        // guard and the run's allocation-owner binding in the same scope.
        EntryExitGuard(NativeExecutionConsumer& c, NativeStrategyHost& engine,
                       bool allow_live) noexcept
            : c_(c), engine_(engine), tracked_(c.selected_epoch_tracked()),
              uncaught_(tracked_ ? std::uncaught_exceptions() : 0),
              nested_(c.in_attempt_call_ || c.preparing_begin_ || c.in_callback_
                         || c.processing_input_ || c.selected_epoch_.dispatching),
              allow_live_(allow_live), cache_diagnostics_scope_(c.run_cache_diagnostics_),
              ta_lookback_scope_(c.ta_lookback_limit_) {}
        ~EntryExitGuard() {
            if (nested_) return;
            if (tracked_)
                c_.close_open_epoch_at_exit(engine_, std::uncaught_exceptions() > uncaught_,
                                            allow_live_);
            if (!allow_live_ || !c_.running()) {
                engine_.runtime_contexts().end_run();
                if (c_.input_hooks_)
                    c_.input_hooks_->release(c_.host_cleanup_owner_);
                c_.detach_bar_views();
            }
            if (!c_.running()) c_.release_run_command_scratch();
        }
        EntryExitGuard(const EntryExitGuard&) = delete;
        EntryExitGuard& operator=(const EntryExitGuard&) = delete;
        bool nested() const noexcept { return nested_; }
    };
    // The reentry barrier of a public entry, checked after the guard and BEFORE
    // AttemptScope in the four begin entries and before stream admission in the
    // other five: while the epoch's `dispatching` is held (a capture or an
    // observer call) it latches dispatch_reentry_refused and answers true, and
    // the entry returns without an AttemptScope, a cache write, clear_rendered or
    // a provider callback. rows_current_ and batch_current_ are not touched.
    bool refuse_dispatch_reentry() const noexcept {
        if (!selected_epoch_.dispatching) return false;
        selected_epoch_.dispatch_reentry_refused = true;
        return true;
    }
    // Mints the latest attempt serial once per outermost batch-run or
    // stream-begin entry of a tracked handle, right after AttemptScope opens:
    // attempt_generation 0 and outcome Refused until admission, owner_serial
    // unchanged. A call over a live stream is a later attempt, not a new
    // generation. At UINT64_MAX it refuses (engine_invariant, rendered here)
    // before the provider is dispatched or anything is reset, and never wraps.
    // False means the entry must return.
    bool mint_attempt(NativeStrategyHost& engine, bool nested);
    // Admission, called by begin_ready right after reset_run_state and the
    // rows_current_/batch_current_ restore: drops the old capture, copies the
    // pending window and the observer flag into the admitted state, mints the
    // generation, makes the latest attempt its owner and opens the epoch
    // (Executing, fault None, Live, boundary not delivered, counts reset), then
    // tells the query fence. Only a tracked handle does anything.
    void admit_selected_generation(NativeStrategyHost& engine) noexcept;
    // The terminal-success helper: the last step of the four success tails
    // (run_simple, run_tf, run_rich, stream_end), after verify_closed_rows and
    // inside their try arms. Nothing for an epoch that is not Executing. For a
    // generation with a window or an observer it captures the presentation once
    // under the dispatch barrier, rechecks the abort, the first cause and the
    // reentry latch, seals, calls the observer once and validates its receipt;
    // only then does the phase become Results and the capture readable. A
    // failure at any step latches the run, closes the epoch (Execution before
    // the seal, AfterExecution after) and leaves no capture. `operation` is the
    // entry's own (Input for the batch runs, Stream for stream_end).
    void terminal_success(NativeStrategyHost& engine, NativeFailureOperation operation);
    // The observer call and its frozen receipt contract (execution_observer.h).
    // True when the receipt validated and boundary_delivered is 1. False after it
    // has latched the failure, closed the epoch AfterExecution and rendered; an
    // earlier cause keeps its code and text.
    bool call_execution_observer(NativeStrategyHost& engine, NativeFailureOperation operation);
    // Closes the open epoch as failed: query evidence sealed, capture dropped,
    // phase Sealed, `fault_stage`, boundary not delivered, and the latest
    // attempt's outcome Aborted (a recoverable abort) or Failed -- only when
    // that attempt owns the epoch. Never renders or allocates.
    void close_epoch_failed(std::uint32_t fault_stage) noexcept;
    // The destructor's work (EntryExitGuard), also noexcept. A defensive close
    // with no failure latched and no error text sets the run failure record to
    // engine_unclassified_error with empty text, which failure_code_of reads, so
    // the closed generation never reports success.
    void close_open_epoch_at_exit(NativeStrategyHost& engine, bool unwinding,
                                  bool allow_live) noexcept;
    // The std::exception catch arms of the nine entries restore processing_input_
    // (false at every try's entry) for tracked and untracked handles. A tracked
    // handle keeps an already latched failure's code and text; an untracked
    // handle runs the existing fail/render statements. fail_unclassified is the
    // catch (...) arm for a tracked handle: engine_unclassified_error. An
    // untracked handle's catch (...) rethrows.
    void fail_from_exception(NativeStrategyHost& engine, NativeFailureOperation operation,
                             const std::exception& error);
    void fail_unclassified(NativeStrategyHost& engine, NativeFailureOperation operation);
    // The two report-routing reads of fill_selected_report. A generation that
    // was admitted with an observer and has closed (Sealed or Results), and a
    // capture that may be read (Results, no fault, ready and open).
    bool observed_epoch_sealed() const noexcept;
    bool capture_readable() const noexcept;

public:
    // The named-stream schedule group (native_calc_plan.hpp): the optional
    // qualified bar-lifecycle key and the calculation schedule derived with it.
    // Opt-in and per run: the group is engaged from calc_group_enable until the
    // next run begin, and a consumer that never enables it keeps every
    // continuation value it had. Enable it at the admitted trace origin, before
    // the first event of the trace is planned.
    void calc_group_enable() noexcept;
    bool calc_group_engaged() const noexcept;
    // The calculations `events` make a binding with `cadence` perform, derived
    // from the group's state and this consumer's own calendar. The plan reads
    // and changes nothing; the apply commits the state a successful plan leaves.
    // Both answer NotEngaged until the group is enabled for the run.
    native_calc::Plan calc_schedule_plan(std::uint32_t cadence,
                                         const native_calc::Event* events,
                                         std::size_t count, bool want_points) const;
    native_calc::Plan calc_schedule_apply(std::uint32_t cadence,
                                          const native_calc::Event* events,
                                          std::size_t count);
    // native_continuation_hash's value: continuation_hash() while the group is
    // not engaged, that identity folded with the group's state once it is.
    std::uint64_t calc_continuation_hash() const noexcept;

private:
    struct CalcGroup {
        CalcGroup() noexcept : state{}, run_generation(0) {}

        native_calc::State state;
        std::uint64_t run_generation;
    };
    std::optional<CalcGroup> calc_group_;
    bool calc_slot_at(std::int64_t at_ms, native_calc::Slot& slot) const;

    // Transport lifetime only, not broker state: the attached host releases
    // its borrowed begin array at the outer public exit. Neither address nor
    // callback identity affects matching or the consumed-prefix hash. They
    // remain installed for the host lifetime; nested entries never call them.
    void* host_cleanup_owner_ = nullptr;
public:
    struct InputHooks {
        void (*release)(void*) noexcept;
        SettingEdits* (*settings)(void*);
        void (*memory)(const void*, const detail::MemoryRun&, detail::MemoryParts&);
    };
    SettingEdits* pending_settings() {
        return input_hooks_ ? input_hooks_->settings(host_cleanup_owner_) : nullptr;
    }
    // The smallest total for the stores, and the total that is set or the sum
    // of the sizes in force.
    std::pair<std::size_t, std::size_t> store_sizes() const;
    // What the next run holds outside its stores (memory_plan.cpp).
    detail::MemoryParts memory_parts(const BacktestEngine& engine, const detail::MemoryRun& run) const;
private:
    const InputHooks* input_hooks_ = nullptr;

    // Selected E records have already been emitted at capture.
    // Output bookkeeping, like presentation_ready_: not hashed and never read
    // by a broker decision, a continuation fold or the source adapter. Reset
    // with the presentation; appended so every pre-existing member keeps its
    // offset. The selected metrics source is the presented scratch region;
    // no captured equity array or per-read equity allocation is needed.
    bool presentation_sink_equity_written_ = false;
    bool capture_selected_sink(NativeStrategyHost& engine);
    bool selected_sink_equity_written(const NativeStrategyHost& engine) const noexcept;
    // Report-only ownership, like presentation_: never a broker decision or
    // continuation input. Admission/drop releases the previous run's file.
    std::unique_ptr<report_sink::ScratchCurveWriter> presentation_metric_curve_;
    metrics::SpillCurve make_selected_metric_curve() const;
    // Explicit release, separate from the input cleanup at run end.
    void (*host_results_release_)(void*) noexcept = nullptr;
    // The busy refusal belongs to the C call, not to the active run.
    mutable bool cabi_run_results_release_refused_ = false;
public:
    void set_host_cleanup(void* owner, const InputHooks& hooks,
                          void (*release_results)(void*) noexcept) noexcept {
        host_cleanup_owner_ = owner;
        input_hooks_ = &hooks;
        host_results_release_ = release_results;
    }

    // Projection judges the host's pending context without publishing it via
    // bar_views(), which is active-only. No installed host surface changes.
    NativeRunSpecValidation normalize_projected_spec(NativeRunSpec& spec) const noexcept {
        return native_bar_views_v1::normalize_native_run_spec(spec, pending_bar_views_.context());
    }

    // The V1/V2 amendment (10-18 19:24), changes 1-2:
    // staging only replaces pending descriptors/source. It never judges the
    // lifecycle or changes active state; only an applied configure binds and
    // judges pending data against candidate metadata. Refused configure or
    // unwound begin preparation discards it. No Ready restaging; all existing
    // lifecycle outcomes remain configure's responsibility.
    // Copy nullable descriptors/table, never bar/close arrays. Descriptor
    // allocation throws std::bad_alloc with the prior pending slot preserved.
    // Nonzero count with a null table throws coded engine_invariant.
    void stage_instrument_feed_views(const NativeInstrumentFeedView* const* views,
                                     std::size_t count);
    template<class Read>
    void stage_instrument_feed_rows(std::size_t count, Read read) {
        const auto budget = requests_.instance_->configured.feed_cache_bytes;
        detail::ScratchArray<std::optional<NativeInstrumentFeedView>> descriptors(
            count, budget, {}, {}, detail::Store::feeds);
        detail::ScratchArray<const NativeInstrumentFeedView*> slots(
            count, budget - descriptors.resident_bytes(), {}, {}, detail::Store::feeds);
        for (std::size_t i = 0; i < count; ++i) {
            descriptors[i] = read(i);
            slots[i] = descriptors[i] ? &*descriptors[i] : nullptr;
        }
        descriptors.discard_pages();
        slots.discard_pages();
        pending_bar_views_.descriptors.swap(descriptors);
        pending_bar_views_.slots.swap(slots);
    }
    // Transfer exclusive ownership to the pending slot; null clears it and
    // replacement destroys its old pending source, without touching active
    // bindings. Binding checks source metadata through the normalizer. A
    // lower-path source bound at stream_begin is engine_invariant.
    void stage_lower_path_source(std::unique_ptr<NativeLowerPathSource> source) noexcept;
    // Allocation-free query of the active binding in Ready/Running: bound
    // descriptors/source and the kernel's current segment. Empty when nothing
    // is bound and after detachment; the pending slot is never visible.
    // Borrowed pointers expire on replacement/detachment/destruction. A Ready
    // binding already detached is engine_invariant at admit_public_begin.
    NativeBarViews bar_views() const noexcept;

    // Internal live reader: same stream ownership/reentry gates, with owning
    // array suffixes and runner-owned folds instead of an owning full report.
    static report::LiveReportPatch fill_live_report_patch(
        const BacktestEngine& engine, LiveReportAccumulator& accumulator,
        std::uint64_t input_index, bool final_input);
    // Dormant matching computes the eager book's exact observable rows. These
    // switches/counters are internal witnesses, never run-spec or hash input.
    // Counters describe this run; dormant_rows counts successful new joins,
    // not attempts, and fast/eager_points count points that actually scan.
    void set_match_dormant(bool enabled) noexcept { match_dormant_ = enabled; }
    std::uint64_t scanned_rows() const noexcept { return match_dormant_counts_.scanned; }
    std::size_t spilled_rows() const noexcept { return requests_.spilled_count(); }
    std::uint64_t dormant_rows() const noexcept { return match_dormant_counts_.joined; }
    std::uint64_t fast_points() const noexcept { return match_dormant_counts_.fast; }
    std::uint64_t eager_points() const noexcept { return match_dormant_counts_.eager; }
    std::uint64_t projected_reads() const noexcept { return match_book_projected_reads(); }
    std::uint64_t wakes_by_price() const noexcept { return match_dormant_counts_.woken; }
    std::uint64_t grid_points() const noexcept { return match_dormant_counts_.grid; }
    std::uint64_t grid_active_points() const noexcept { return grid_points(); }
    std::uint64_t class_guard_failures() const noexcept { return match_book_class_guard_failures(); }
    std::uint64_t index_poisonings() const noexcept { return match_book_index_poisonings(); }
    std::uint64_t dormant_setup_failures() const noexcept { return match_book_setup_failed_ ? 1 : 0; }
    // Delegate to the production class predicate, including mutation builds.
    // Tests use real recorded contexts and the independent base policy oracle.
    bool dormant_driver_permitted(const native_order::EvaluationContext&, bool limit) const noexcept;
    // A per-run witness: nonzero means this run left an established fast path.
    std::uint64_t fast_path_exits() const noexcept { return match_dormant_counts_.exits; }
    // Observe the existing epoch through public-run actions; this internal
    // read-only seam exposes neither a token nor a mutation.
    std::uint64_t dormant_core_epoch() const noexcept { return requests_.epoch_; }
    // The transcript witness reads the Limit-class resident watermark only.
    std::uint64_t dormant_watermark_for_test() const noexcept;

    // Join and wake see the same oriented segment. The index orders levels
    // by level >= price (ge) or level <= price, respectively.
    struct DormantReach {
        double from, to;
        bool grid;
        bool indexed() const noexcept;
        bool operator()(bool ge, double level) const noexcept;
    };
    static bool dormant_segment_finite(double from, double to) noexcept;
    static bool dormant_wake_reachable(bool ge, double level, const DormantReach&) noexcept;

private:
    struct MatchDormantCounts {
        std::uint64_t scanned = 0;
        std::uint64_t joined = 0;
        std::uint64_t fast = 0;
        std::uint64_t eager = 0;
        std::uint64_t woken = 0;
        std::uint64_t grid = 0;
        std::uint64_t exits = 0;
    };
    // Borrowed resident metadata, index-aligned with requests_.live_. No row
    // is touched just to test dormancy. Refresh the view after every mutation.
    struct MatchDormantResident {
        const unsigned char* flags = nullptr;
        std::size_t stride = 0;
        std::size_t active = 0;
        std::uint64_t spilled = 0;  // awake rows in the file that a price finds by themselves
        bool dormant(std::size_t index) const noexcept {
            return flags && flags[index * stride] != 0;
        }
    };
    // One of those spilled rows, in the order of the queue. Past the last one
    // the place lies behind every other. A market order has to be read.
    struct MatchSpilledRow {
        std::uint64_t priority = std::numeric_limits<std::uint64_t>::max();
        std::uint64_t incarnation = 0;
        std::uint64_t at = 0;
        std::uint64_t seen = 0;
        bool market = false;
    };
    // Define these bridges beside BookSpill's implementation. Its archive
    // helpers stay private to native_order.cpp; no public ABI header changes.
    // Provision and release the store here; null its borrow before destruction.
    static detail::ScratchKeyOrder match_book_scratch_order() noexcept;
    void match_book_rebind_scratch() noexcept;
    detail::CommandScratchStore* match_book_scratch_ = nullptr;
    bool match_book_setup_failed_ = false;
    bool match_book_middle_spill_ = false;
    void prepare_match_book_scratch();
    void match_book_allocation_failure() noexcept;
    bool match_book_spill_scope(bool enabled) noexcept;
    class MatchBookSpillScope {
    public:
        MatchBookSpillScope(NativeExecutionConsumer& consumer, bool enabled) noexcept
            : consumer_(consumer), previous_(consumer.match_book_spill_scope(enabled)) {}
        ~MatchBookSpillScope() noexcept { consumer_.match_book_spill_scope(previous_); }
        MatchBookSpillScope(const MatchBookSpillScope&) = delete;
        MatchBookSpillScope& operator=(const MatchBookSpillScope&) = delete;
    private:
        NativeExecutionConsumer& consumer_;
        bool previous_;
    };
    bool match_book_fast_path_ok(const native_order::EvaluationContext&) const noexcept;
    MatchDormantResident match_book_resident() const noexcept;
    void match_book_next_spilled(MatchSpilledRow& row) const;
    std::uint64_t match_book_projected_reads() const noexcept;
    std::uint64_t match_book_class_guard_failures() const noexcept;
    std::uint64_t match_book_index_poisonings() const noexcept;
    void match_book_note_class_guard_failure(const native_order::EvaluationContext&) noexcept;
    bool match_book_join(const native_order::RequestHandle&,
                         const native_order::EvaluationContext&,
                         const DormantReach&);
    std::uint64_t match_book_wake_by_price(const native_order::EvaluationContext&,
                                          const DormantReach&);
    void match_book_begin(const native_order::EvaluationContext&);
    void match_book_advance(std::uint64_t priority);
    // false preserves the failed/unwinding point's partially refreshed book.
    void match_book_complete(bool finish_sweep);
    void provision_run_command_scratch_for_run();

    bool collect_match_trails(const NativeDriverPoint&, const native_order::MatchCursor&,
                              bool continuous);
    void reset_match_counters() noexcept;
    void open_match_point_epoch();
    bool match_dormant_ = true;
    // An eager pass can leave awake rows in the file. Plain orders go to sleep
    // at the next price. While a row stays there that takes the whole book
    // (BookSpill::asked_at_a_price), so does the eager way. Class guards are
    // checked anew per point; only the index poison lasts until the next run.
    bool match_dormant_was_fast_ = false;
    MatchDormantCounts match_dormant_counts_;

    // Disposable observations, never continuation state. Const reads and
    // invalidations belong to the run's single execution thread. No borrowed
    // pointer into this index survives a read. Its constant payload, at most
    // 64 KiB, is lazily reserved once and retained across commands and begin,
    // even for a handful of lots; it is not a lot or trade history.
    using CohortOpeningIndexRow = std::pair<std::uint64_t, std::uint64_t>;
    static constexpr std::size_t kCohortOpeningIndexBytes = 64 * 1024;
    // Test seam only; production uses the fixed payload budget.
    std::size_t cohort_opening_index_bytes_ = kCohortOpeningIndexBytes;
    // Allows extension witnesses to compile against the frozen previous headers;
    // the cost witness itself requires no new member or build definition.
#define PINEFORGE_HAS_COHORT_OPENING_INDEX 1
    mutable std::vector<CohortOpeningIndexRow> cohort_opening_index_;
    mutable bool cohort_opening_index_valid_ = false;
    mutable bool cohort_opening_index_attempted_ = false;
    mutable std::uint64_t cohort_opening_index_settlement_ = 0;
    mutable std::uint64_t cohort_opening_index_lots_ = 0;
    std::uint64_t cohort_lots_generation_ = 0;
    bool cohort_opening_index_current() const noexcept;
    bool read_indexed_cohort_target(const NativeStrategyHost&, native_order::CohortHandle,
                                   const native_order::PositionNonflat&, std::size_t limit,
                                   std::vector<native_order::OpeningObservation>&) const;
    // A source host may retire dust lots in its applied notification. Treat
    // the entire callback as a potential lot writer, including exception exits.
    // Reads inside that window use the complete reader.
    class CohortLotsWrite {
    public:
        explicit CohortLotsWrite(NativeExecutionConsumer& c) noexcept : consumer_(c) {
            ++consumer_.cohort_lots_generation_;
        }
        ~CohortLotsWrite() { ++consumer_.cohort_lots_generation_; }
        CohortLotsWrite(const CohortLotsWrite&) = delete;
        CohortLotsWrite& operator=(const CohortLotsWrite&) = delete;
    private:
        NativeExecutionConsumer& consumer_;
    };

    // The warning array as rendered each time a warning was first raised while
    // the run was executing (record_live_run_warning), oldest first. The array
    // rendered before the run stays in run_warnings_json_ and a deque never
    // moves a text it holds, so a pointer a caller read earlier keeps the
    // lifetime strategy_get_run_warnings states. Observational, like the
    // records: never an execution input or hash state. Cleared at every begin.
    std::deque<std::string> run_warnings_live_;
    const std::string& run_warnings_text() const noexcept {
        return run_warnings_live_.empty() ? run_warnings_json_ : run_warnings_live_.back();
    }

public:
    // A warning first raised while the run is executing: recorded under the
    // same site-and-code key as record_run_warning, so a repeat adds nothing,
    // and the array is rendered again when the key is new.
    void record_live_run_warning(int site_id, std::string code, std::string args_json);
    // The same for arguments that grow with the run. `arguments` writes them
    // in pieces of any size, straight to the warning's scratch file, and is
    // not called for a repeat.
    using RunWarningArguments =
        std::function<void(const std::function<void(std::string_view)>& write)>;
    void record_live_run_warning(int site_id, const std::string& code,
                                 const RunWarningArguments& arguments);
    // The last bar before the trading day of `stamp`: its opening, the end of its chart
    // bar, and its trading date in days from 1 January 1970. None on hours round the clock.
    // A reader with a history of its own names the bar it read before as `previous`.
    struct LastBar {
        std::int64_t open_ms, end_ms, date;
    };
    std::optional<LastBar> last_bar_before(const BacktestEngine& engine, std::int64_t stamp,
                                           std::optional<std::int64_t> previous = std::nullopt) const;
    // A request's bar was still open after the last bar of `date`, and came with the first
    // bar of the next day. The run counts such dates in one warning for each request.
    void count_late_end(int site_id, const std::string& timeframe, std::int64_t date);
    // Counts so if the bar at `stamp`, which a request's aggregator has just taken, was
    // that first bar. Looks nothing up unless it ended a requested bar it isn't in itself.
    void note_late_end(const BacktestEngine& engine, int site_id, const std::string& timeframe,
                       const TimeframeAggregator& aggregator, const AggregatedBar& result,
                       std::int64_t stamp, std::optional<std::int64_t> previous = std::nullopt) noexcept {
        if (result.earlier_completion
            || (result.is_complete && aggregator.is_active()
                && aggregator.current().timestamp != result.bar.timestamp))
            look_for_late_end(engine, site_id, timeframe, aggregator, stamp, previous);
    }
    // The instant a fixed clock observes an input at: its label `stamp_ms`, moved onto traded
    // time of this run's calendar and never past `horizon_ms`, the end of what the input is
    // accepted for. `eligible_open_ms` is the first traded instant of the input's slot. For a
    // host whose own series keep a fixed clock (defined at the end of the source file).
    std::int64_t fixed_clock_seat(std::int64_t stamp_ms, std::int64_t eligible_open_ms,
                                  std::int64_t horizon_ms) const;

    void set_scratch_live_order_ids_limit(std::uint64_t limit) noexcept {
        scratch_live_order_ids_limit_ = limit;
    }

    // How far this run's own lists may grow.
    const detail::ListLimits& list_limits() const noexcept { return *list_limits_; }
    // What this kind of host has where its caller chose nothing. The host's
    // constructor states it; a host that states nothing has no bounds.
    void set_usual_list_limits(std::uint64_t array, std::uint64_t matrix,
                               std::uint64_t map) noexcept {
        list_limits_->array.usual = array;
        list_limits_->matrix.usual = matrix;
        list_limits_->map.usual = map;
    }

private:
    void look_for_late_end(const BacktestEngine& engine, int site_id, const std::string& timeframe,
                           const TimeframeAggregator& aggregator, std::int64_t stamp,
                           std::optional<std::int64_t> previous) noexcept;
    // Brings the list of warnings up to the counted dates before somebody reads it.
    void tell_late_ends();
    // Starts the run's list of warnings with what its hours leave open.
    void begin_run_warnings() noexcept;
    std::uint64_t scratch_live_order_ids_limit_ = 0;
    const std::int64_t ta_lookback_limit_ = detail::ta_lookback_limit();
    // The admitted book keeps its cap when the host stages the next run.
    std::uint64_t run_live_order_ids_limit_ = 0;
};

// The same lazy backing used by RunCommandScratch's Book binding. Kept in
// this internal header so the empty-store digest contract can exercise its
// actual preparation without a product test switch or a second implementation.
class DormantBookScratchBacking final : public detail::ScratchBacking {
public:
    explicit DormantBookScratchBacking(std::size_t page_size) noexcept;
    DormantBookScratchBacking(std::size_t page_size, CacheCapacity capacity) noexcept;
    void prepare(detail::StoreLease* lease = nullptr);
    std::uint64_t page_count() const noexcept override;
    std::optional<std::uint64_t> arena_capacity_bytes() const noexcept override;
    const detail::ReportScratchIoError* carried_failure() const noexcept override;

protected:
    detail::ScratchStatus do_read_page(
        detail::ScratchPageId, detail::ScratchBuffer) const noexcept override;
    detail::ScratchStatus do_write_page(
        detail::ScratchPageId, detail::ScratchBytes) noexcept override;
    detail::ScratchStatus do_sync(detail::ScratchDurability) noexcept override;

private:
    CacheCapacity cache_capacity_;
    std::unique_ptr<detail::ScratchBacking> inner_;
};

// Selected-sink presentation borrows only this many final points. The logical
// metric length and the published count belong to the capture, never ReportC.
inline constexpr std::int64_t kSelectedPresentationWindowPoints =
    report::PresentationCaptureWindow::kPoints;

inline NativeExecutionConsumer& as_native_consumer(IExecutionConsumer& consumer) {
    return static_cast<NativeExecutionConsumer&>(consumer);
}

inline const NativeExecutionConsumer& as_native_consumer(const IExecutionConsumer& consumer) {
    return static_cast<const NativeExecutionConsumer&>(consumer);
}

// A forward walk of the kernel's script-bucket preview. Independent cursors
// let a scheduler consume inputs while a state hash follows a shorter prefix.
// The configuration and current aggregator are O(1); no input flags are held.
class ScriptBucketCursor {
public:
    // A generated period must open inside the supplied history. Use the
    // same admission for chart population, completion and execution.
    static bool includes_open(const std::shared_ptr<TimeframeAggregator::PeriodSource>& source,
                              std::int64_t first_ms, std::int64_t open_ms) noexcept {
        return !source || open_ms >= first_ms;
    }

    struct Flags {
        unsigned char complete = 1U;
        unsigned char boundary = 0U;
    };

    // What follows an input, as the cursor's holder knows it: the open of the input after the
    // one at `position`, if known. A cursor given one tells a fixed-width
    // aggregator that open, so a bucket no later input falls in ends at a session break while
    // one that still takes inputs after the break runs on to its own end. Without one the
    // aggregator is told nothing, as it was before, and waits in both cases.
    struct After {
        std::optional<std::int64_t> (*open)(const void* holder, std::size_t position);
        const void* holder;
    };

    explicit ScriptBucketCursor(const NativeRunSpec&,
        std::shared_ptr<TimeframeAggregator::PeriodSource> source = {},
        std::int64_t first_ms = 0, std::optional<std::int64_t> last_ms = std::nullopt,
        After after = {});
    Flags next(const Bar&);
    void reset();
    std::size_t position() const noexcept { return position_; }
    Flags last() const noexcept { return last_; }
    // Whether no flag has completed yet the bar of the last input, one within a day.
    bool pending() const { return aggregator_.has_pending_partial(); }

private:
    std::string script_tf_;
    std::string input_tf_;
    std::string timezone_;
    std::string session_;
    // The calendar of these hours. Each completed bucket asks it once more.
    internal::CalendarBinding calendar_;
    TimeframeAggregator aggregator_;
    // Which of the inputs to come only merge, as the last full step found it,
    // and what of the calendar that rests on.
    MergeRange merges_;
    internal::CalendarMark mark_;
    std::shared_ptr<TimeframeAggregator::PeriodSource> source_;
    std::int64_t first_ms_ = 0;
    std::optional<std::int64_t> last_ms_;
    After after_{};
    std::size_t position_ = 0;
    Flags last_{};
    bool several_ = false;  // a chart of several weeks or months
};

}  // inline namespace engine_script_run_v23
}  // namespace pineforge

// Runtime-private selected metric entry points. The two sources
// share the report fold; the source owns/borrows its storage for the whole call.
// equity_len is the pre-presentation M + 1, observation_count is M, even when
// the host publishes a shorter curve. No presentation or timezone lock is held
// by the caller. These overloads allocate no curve and retain no source state.
namespace pineforge::internal {

void compute_selected_report_metrics(
    pf_metrics_t& result, const TradeC* trades, int trades_len,
    const metrics::ArrayCurve& curve, std::int64_t equity_len,
    double net_profit, double initial_capital, const std::string& chart_timezone,
    double first_window_open, double last_window_close,
    std::int64_t bars_in_market, std::int64_t observation_count,
    const metrics::EquityExtremes* path = nullptr);

void compute_selected_report_metrics(
    pf_metrics_t& result, const TradeC* trades, int trades_len,
    const metrics::SpillCurve& curve, std::int64_t equity_len,
    double net_profit, double initial_capital, const std::string& chart_timezone,
    double first_window_open, double last_window_close,
    std::int64_t bars_in_market, std::int64_t observation_count,
    const metrics::EquityExtremes* path = nullptr, std::size_t trade_window = 0,
    const double* closing_equity = nullptr, const metrics::FirstFill* fill = nullptr);

}  // namespace pineforge::internal

// Admission reads a row. Waking reads the same level from the ordered index.
#define PINEFORGE_TEST_DORMANT_JOIN_REACHABLE(ge, level, from, to, grid) \
    (::pineforge::NativeExecutionConsumer::DormantReach{               \
        (from), (to), (grid).tick > 0.0}((ge), (level)))
#define PINEFORGE_TEST_DORMANT_WAKE_REACHABLE(ge, level, from, to, grid) \
    (::pineforge::NativeExecutionConsumer::dormant_wake_reachable(     \
        (ge), (level), {(from), (to), (grid).tick > 0.0}))
#define PINEFORGE_TEST_DORMANT_CORE_EPOCH(consumer) ((consumer).dormant_core_epoch())
#define PINEFORGE_TEST_DORMANT_DRIVER_PERMITTED(consumer, context, limit) \
    ((consumer).dormant_driver_permitted((context), (limit)))
