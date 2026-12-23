#pragma once

// The per-pump state cache: the source layer's reads of the run it serves, taken in place.
//
// NativeStrategyHost answers its reads of kernel state out of line and by
// value: native_state() builds a whole NativeStateView -- the failure record
// and its context included -- for the one field a caller wants,
// current_execution_point() copies the callback's point, execution_consumer()
// is a call, and the Pine layer asks them some fifteen times a bar before it
// places an order. The consumer already holds each answer for as long as it
// cannot change: the run's lifecycle, spec and phase for the run, the
// callback's point for the callback, the book until the next settlement. So
// the layer reads them there, through these inline forms, each answering
// exactly what the accessor it stands for answers at the same moment
// (tests/test_adapter_in_place_reads.cpp holds them to the accessors at every
// callback). One fact derived from the spec -- whether the chart aggregates
// its input bars -- is taken once per run and kept with the consumer for the
// host (run_aggregates_input_bars, the host cache of the host bookkeeping index cache).
// N-day partitions are cached in the consumer's host-state slot.
// Not installed API.

#include "../native_execution_consumer.hpp"
#include "pine_intent_state.hpp"
#include "multi_day_periods.hpp"

#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::source {

class PineExecutionAdapter;
void fold_setting(BrokerStateHashSink&, const PineStrategyConfig&);
void fold_setting(BrokerStateHashSink&, const StrategyOverrides&);

namespace detail {

void fold_setting(BrokerStateHashSink&, const PineIntentPayload&);

// NativeStrategyHost::execution_consumer(), as the native consumer it is.
inline NativeExecutionConsumer& run_consumer(const NativeStrategyHost& host) {
    return NativeExecutionConsumer::bound(host);
}

// native_state()'s kind, spec and phase: the view's fields the source layer
// reads, filled as view() fills them.
struct RunState {
    NativeLifecycleKind kind = NativeLifecycleKind::Unconfigured;
    const NativeRunSpec* spec = nullptr;
    NativeRunPhase phase = NativeRunPhase::Batch;
};
inline RunState run_state(const NativeStrategyHost& host) {
    const NativeExecutionConsumer& consumer = NativeExecutionConsumer::bound(host);
    if (consumer.running())
        return {NativeLifecycleKind::Running, consumer.state_spec(), consumer.state_phase()};
    const NativeStateView view = consumer.view();
    return {view.kind, view.spec, view.phase};
}

// native_state().kind / .spec / .phase alone.
inline NativeLifecycleKind run_kind(const NativeStrategyHost& host) {
    return run_consumer(host).state_kind();
}
inline const NativeRunSpec* run_spec(const NativeStrategyHost& host) {
    return run_consumer(host).state_spec();
}
inline NativeRunPhase run_phase(const NativeStrategyHost& host) {
    return run_consumer(host).state_phase();
}

// physical_position().
inline NativePhysicalPosition run_position(const NativeStrategyHost& host) {
    return run_consumer(host).position(host);
}

// current_execution_point(), by reference: null where it answers nullopt.
// Valid inside the callback that asked.
inline const NativeCurrentPointView* live_callback_point(const NativeStrategyHost& host) {
    return run_consumer(host).current_point();
}

inline const NativeCurrentPointView* callback_point(const NativeStrategyHost& host) {
    return live_callback_point(host);
}

// The latest open that a chart bar of this run can have, from the symbol's
// "series_end_ms". A live run and a run over a range have an end of their own.
inline std::int64_t last_chart_open(double series_end_ms, bool own_end) {
    return !own_end && series_end_ms > 0.0 && series_end_ms < 0x1p63
        ? static_cast<std::int64_t>(std::llround(series_end_ms)) : std::numeric_limits<std::int64_t>::max();
}

// The timeframe of bars that came without one, for a chart of `chart_tf`. They
// are the chart's own when more of their first 100 distances are as long as its
// bars than shorter. Otherwise the distance between them is their timeframe.
inline std::string timeframe_of_rows(const Bar* bars, int n, const std::string& chart_tf) {
    using Unit = native_calendar::TimeframeUnit;
    constexpr std::uint64_t second = 1'000, minute = 60 * second, hour = 60 * minute, day = 24 * hour;
    const auto chart = native_calendar::parse_timeframe(chart_tf);
    if (!chart) return detect_timeframe(bars, n);
    const auto unit = chart->unit();
    const auto length = static_cast<std::uint64_t>(chart->count())
        * (unit == Unit::Second ? second : unit == Unit::Minute ? minute : unit == Unit::Day ? day
           : unit == Unit::Week ? 7 * day : 28 * day);
    // A clock change moves the open of a day by an hour. Days without trading put
    // bars of days, weeks or months further apart, though not twice as far.
    const auto shortest = chart->is_fixed() ? length : length - hour;
    const auto longest = chart->is_fixed() ? length : 2 * length - 1;
    int own = 0;
    for (int i = 1; i < n && i <= 100; ++i) {
        const auto earlier = bars[i - 1].timestamp, later = bars[i].timestamp;
        if (later <= earlier) continue;
        const auto distance = static_cast<std::uint64_t>(later) - static_cast<std::uint64_t>(earlier);
        if (distance <= longest) own += distance < shortest ? -1 : 1;
    }
    return own > 0 ? chart_tf : detect_timeframe(bars, n);
}

// A null source is also a cacheable answer.
struct TimeframeChangePeriods {
    std::pair<std::size_t, int> key;  // series (chart 0, instrument feed i + 1), days
    std::shared_ptr<TimeframeAggregator::PeriodSource> periods;
    std::size_t charge = 0;
    std::uint64_t last_read = 0;
};

// The state's kind tag (identity only, never read for its value).
inline const char kTimeframeChangeStateKind = 0;

// Keep recent N-day partitions for the current run. The consumer has
// one such slot. In a selected run the capture state holds it
// (PineIntentState, pine_intent_state.hpp) and this state is parked inside
// that one (PineIntentState::timeframe_change); in every other run it is the
// slot's own. A partition is derived from the run's bars and instrument
// facts alone. The host folds only the caller's edits parked beside it.
struct TimeframeChangeState : NativeHostState {
    // The source allocates its walk on the first stamp read.
    static constexpr auto generator = std::max(sizeof(multi_day_detail::Stamps),
                                                sizeof(multi_day_detail::RescannedStamps));
    TimeframeChangeState(const NativeStrategyHost* owner_host, std::uint64_t native_run,
                         const CacheDefaults::LinkWindows& policy) noexcept
        : NativeHostState(&kTimeframeChangeStateKind), owner(owner_host), run(native_run),
          budget(policy.partition_cache_bytes) {}

    const NativeStrategyHost* owner = nullptr;
    std::uint64_t run = 0;
    std::size_t budget;
    std::size_t used = 0;
    ::pineforge::detail::StoreLease lease;
    std::uint64_t reads = 0;
    std::vector<TimeframeChangePeriods> partitions;
    std::size_t resident_bytes() const noexcept {
        return used + partitions.capacity() * sizeof(TimeframeChangePeriods);
    }
    // The last answers of time() and time_close() in N-day timeframes: every
    // bar of a period asks the same again. Here a period ends where the next
    // one opens; `last` is the opening of its last trading date, once read.
    struct CountedAnswer {
        std::size_t series = 0;
        int days = 0;  // 0: not used yet
        std::int64_t steps = 0;
        SessionPeriod asked{};
        std::optional<SessionPeriod> reached;  // `steps` periods on from `asked`
        std::optional<std::int64_t> last;
    };
    std::array<CountedAnswer, 8> answers;
    std::size_t next_answer = 0;
    // The input shared by requests and time() beyond a stream's warmup.
    multi_day_detail::SessionReader live_reader;
    multi_day_detail::LiveDays live_days;
    // The last period of each call that wrote its hours itself, up to where
    // the next one opens, and whether the call shows it. The bars before it
    // decide that, so the next period asks here first.
    struct TextPeriod {
        std::size_t series = 0;
        std::string chart, timeframe, session, zone;
        SessionPeriod period{};
        bool shown = false;
    };
    static constexpr std::size_t kTextPeriods = 32;
    std::vector<TextPeriod> text_periods;
    std::size_t next_text_period = 0;  // the row to replace once all are in use
    // What the chart's bars tell about openings that the hours leave open.
    std::optional<internal::EarlyOpenings> openings;
    std::optional<PineReplayRiskConfig> initial_limits;
    // Reapplying a clamped order term on a declaration emits a warning.
    bool pending_clamp = false;
    SettingEdits next;
};

// The outer exit still owns the slot after the running spec has gone.
inline TimeframeChangeState* held_host_run(const NativeStrategyHost& host) noexcept {
    auto* held = run_consumer(host).host_state();
    if (held && held->kind() == &kPineIntentStateKind)
        held = static_cast<PineIntentState*>(held)->timeframe_change.get();
    if (!held || held->kind() != &kTimeframeChangeStateKind) return nullptr;
    auto* state = static_cast<TimeframeChangeState*>(held);
    return state->owner == &host ? state : nullptr;
}

// The timeframe.change state of the run `host` is running, parked for it on
// the first call: null only when no run is running, where there is no run to
// keep a partition for. A state of another kind, owner or native run is never
// read. This run's capture state keeps the slot and takes the new state
// inside it; anything else the slot holds is replaced, as the capture state
// replaces whatever the slot held at a selected run's begin. The state is
// allocated before it is parked (parking cannot fail), so an allocation
// failure propagates to the caller and nothing is dropped silently.
inline TimeframeChangeState* timeframe_change_state(const NativeStrategyHost& host) {
    NativeExecutionConsumer& consumer = run_consumer(host);
    const NativeRunSpec* const spec = consumer.running() ? consumer.state_spec() : nullptr;
    if (spec == nullptr) return nullptr;
    const std::uint64_t run = spec->identity.run_number;
    if (auto* state = held_host_run(host); state && state->run == run) return state;
    NativeHostState* const parked = consumer.host_state();
    // This run's capture state, when it holds the slot.
    PineIntentState* intents = nullptr;
    if (parked != nullptr && parked->kind() == &kPineIntentStateKind) {
        intents = static_cast<PineIntentState*>(parked);
        if (intents->owner != &host || intents->run != run) intents = nullptr;
    }
    auto fresh = std::make_unique<TimeframeChangeState>(&host, run, consumer.link_windows());
    auto* const state = fresh.get();
    if (intents != nullptr) {
        intents->timeframe_change = std::move(fresh);
    } else {
        consumer.adopt_host_state(std::move(fresh));
    }
    return state;
}

// The caller owns the active plan through both stamp reads, including a
// cache bypass. An oversize plan never forces other entries out.
template <class Plan>
std::shared_ptr<TimeframeAggregator::PeriodSource> timeframe_change_periods(
        TimeframeChangeState& state, int days, Plan&& plan, std::size_t series = 0) {
    auto& rows = state.partitions;
    const auto key = std::make_pair(series, days);
    // Keep the original binary search on a hit. Only a miss that needs
    // space has to walk the directory to choose the oldest plan.
    const auto position = [&] {
        return std::lower_bound(rows.begin(), rows.end(), key,
            [](const auto& row, const auto& wanted) { return row.key < wanted; });
    };
    const auto hit = position();
    if (hit != rows.end() && hit->key == key) {
        hit->last_read = ++state.reads;
        return hit->periods;
    }
    auto periods = plan();
    constexpr auto width = sizeof(TimeframeChangePeriods);
    if (state.budget < width) return periods;
    OwnedStorage observation;
    if (periods) {
        periods->observe_owned_storage(observation);
        observation.metadata(TimeframeChangeState::generator);
    }
    const auto usage = observation.usage();
    if (!usage.complete() || usage.resident_bytes() > state.budget - width) return periods;
    const auto charge = static_cast<std::size_t>(usage.resident_bytes());
    const auto free_bytes = state.budget - state.resident_bytes();
    // During growth the old and new directory coexist. Otherwise reuse
    // a slot by eviction, including for zero-cost null plans.
    if (rows.size() == rows.capacity() && charge <= free_bytes
        && rows.size() + 1 <= (free_bytes - charge) / width) {
        try {
            std::vector<TimeframeChangePeriods> grown;
            grown.reserve(rows.size() + 1);
            if (grown.capacity() > (free_bytes - charge) / width) return periods;
            for (auto& row : rows) grown.push_back(std::move(row));
            rows.swap(grown);
        } catch (const std::bad_alloc&) {
            return periods;
        }
    }
    if (rows.capacity() > (state.budget - charge) / width) return periods;
    while (rows.size() == rows.capacity() || state.resident_bytes() > state.budget - charge) {
        const auto oldest = std::min_element(rows.begin(), rows.end(),
            [](const auto& a, const auto& b) { return a.last_read < b.last_read; });
        state.used -= oldest->charge;
        rows.erase(oldest);
    }
    rows.insert(position(), TimeframeChangePeriods{key, periods, charge, ++state.reads});
    state.used += charge;
    state.lease.resize(::pineforge::detail::Store::partitions, state.resident_bytes());
    return periods;
}

// The source layer's state parked with the consumer for one run (the
// host bookkeeping index cache's NativeHostCache: the adapter's lookup index derives from this,
// pine_adapter.cpp). The consumer drops it at every run begin and never reads
// it. `owner` and `run` are the adapter and run counter it was adopted for;
// the facts below are the running spec's, taken once at the run's begin
// (take_run_facts) and fixed with the spec for the run.
extern const char kPineRunCacheKind;
struct PineRunCache : NativeHostCache {
    PineRunCache() noexcept : NativeHostCache(&kPineRunCacheKind) {}
    const void* owner = nullptr;
    std::uint64_t run = 0;
    std::optional<bool> aggregates_input_bars;
    // Reads the facts answered (the witness's probe), apart from the
    // lookups the index answers.
    std::uint64_t fact_answers = 0;
};

// The consumer's PineRunCache for the adapter at `owner` in run `run`, or null.
inline PineRunCache* run_cache(const NativeExecutionConsumer& consumer, const void* owner,
                               std::uint64_t run) noexcept {
    NativeHostCache* const cache = consumer.host_cache();
    if (cache == nullptr || cache->kind() != &kPineRunCacheKind) return nullptr;
    auto* facts = static_cast<PineRunCache*>(cache);
    return facts->owner == owner && facts->run == run ? facts : nullptr;
}

// Whether a script bar of the chart gathers several input bars -- the
// kernel's answer (NativeStrategyHost::native_aggregates_input_bars) -- for the
// adapter at `owner` in run `run`: while the run runs, the answer taken at its
// begin; otherwise, or when the consumer keeps no host cache
// (set_host_cache(false), the reference tests/test_adapter_in_place_reads.cpp
// compares against), asked of the consumer.
inline bool run_aggregates_input_bars(const NativeExecutionConsumer& consumer,
                                      const void* owner, std::uint64_t run) {
    if (consumer.running()) {
        if (PineRunCache* facts = run_cache(consumer, owner, run);
            facts != nullptr && facts->aggregates_input_bars) {
            ++facts->fact_answers;
            return *facts->aggregates_input_bars;
        }
    }
    return consumer.aggregates_input();
}

// Takes the facts above for the run that has just begun (on_native_run_begin).
void take_run_facts(NativeExecutionConsumer& consumer, const PineExecutionAdapter& adapter,
                    std::uint64_t run);

#ifndef NDEBUG
// Debug-only counts on this thread: ordered searches of the request caller
// catalog, and rows it was asked to add. Defined in pine_strategy_host.cpp
// and read by tests/test_lower_tf_caller_work.cpp. Nothing else reads them.
extern thread_local std::uint64_t request_caller_lookups_for_test;
extern thread_local std::uint64_t request_caller_insertions_for_test;
// Function entries (including unsuccessful appends), not map searches.
extern thread_local std::uint64_t static_delivery_sets_for_test;
extern thread_local std::uint64_t static_caller_appends_for_test;
extern thread_local bool force_static_delivery_setter_for_test;
// Ordered site lookups made by security_lower_tf_sub_bar_index.
extern thread_local std::uint64_t lower_tf_index_lookups_for_test;
extern thread_local bool force_lower_tf_index_lookup_for_test;
// Bars that a request took with a whole step.
extern thread_local std::uint64_t request_steps_for_test;
// How often the finer bars of a chart bar went round its requests, one or several at a time.
extern thread_local std::uint64_t request_rounds_for_test;
#endif

// The chart's native day partition around one requested evaluation of the
// chart's own symbol. TradingView restarts a default-anchored ta.vwap inside
// request.security(syminfo.tickerid, ...) where the chart's own ta.vwap
// restarts: on the trade day of the chart's native daily bars, so a session a
// holiday halted and the reopen after it are one day in both contexts. The
// chart context reads that partition for the length of its publication
// (scheduler_publish_source_bar); this is the same value for the length of a
// requested evaluation, written the way internal::AmbientDayPartitionScope
// writes it (the pump's block when it has one, the accessor otherwise) and
// given back when the evaluation returns.
// A request for another symbol already scopes its own partition around
// dispatch, so this scope must leave that value in force.
class RequestedDayPartitionScope {
public:
    RequestedDayPartitionScope(::pineforge::internal::RuntimeAmbient* block,
                               const NativeDayPartition& chart, bool own_symbol) noexcept
        : block_(block), active_(own_symbol && !chart.empty()),
          prior_(active_ ? exchange(block, &chart) : nullptr) {}
    ~RequestedDayPartitionScope() {
        if (active_) exchange(block_, prior_);
    }

private:
    // Not copyable: declared here and defined nowhere.
    RequestedDayPartitionScope(const RequestedDayPartitionScope&);
    RequestedDayPartitionScope& operator=(const RequestedDayPartitionScope&);

    static const NativeDayPartition* exchange(::pineforge::internal::RuntimeAmbient* block,
                                              const NativeDayPartition* value) noexcept {
        if (block == nullptr) return ::pineforge::set_active_native_day_partition(value);
        const NativeDayPartition* prior = block->day_partition;
        block->day_partition = ::pineforge::internal::active_day_partition_value(value);
        return prior;
    }

    ::pineforge::internal::RuntimeAmbient* block_;
    bool active_;
    const NativeDayPartition* prior_;
};

// The last slot of each request site among the caller rows on disk. A site
// counts its slots upward, so its next slot is in none of those rows and
// needs no search, which would read them from disk. The first site to take a
// place keeps it. A site without a place is searched.
class LastSlots {
    struct Place {
        std::int64_t site_id, last_slot;
        bool known;
    } places_[256]{};

    template<class Key>
    static std::size_t index(const Key& key) noexcept {
        return static_cast<std::size_t>(key.kind - 3) * 64 + (static_cast<std::uint64_t>(key.first) & 63);
    }

public:
    // Feed bars (3), runtime instances (4), static bodies (5), runtime bodies (6).
    template<class Key>
    static bool counted(const Key& key) noexcept { return key.kind >= 3 && key.kind <= 6; }

    template<class Key>
    void note(const Key& key) noexcept {
        if (!counted(key)) return;
        auto& place = places_[index(key)];
        if (!place.known) {
            place.site_id = key.first;
            place.last_slot = key.second;
            place.known = true;
        } else if (place.site_id == key.first) {
            place.last_slot = std::max(place.last_slot, key.second);
        }
    }

    // No noted row holds this slot of the site or a later one.
    template<class Key>
    bool before(const Key& key) const noexcept {
        if (!counted(key)) return false;
        const auto& place = places_[index(key)];
        return !place.known || (place.site_id == key.first && place.last_slot < key.second);
    }
};

// Rows of a table on disk, all read through this one buffer of 64 KiB. A
// mapped file would keep the pages around every address that a reader touches.
template<class Row>
class RowBuffer {
    static constexpr std::size_t kRows = 64, kBlocks = 64 * 1024 / (kRows * sizeof(Row));
    std::array<Row, kRows * kBlocks> rows_;
    std::array<std::size_t, kBlocks> held_{}; // the block in each place, counted from 1
    std::array<std::uint64_t, kBlocks> used_{};
    std::uint64_t clock_ = 0;
    std::size_t place_ = 0;

public:
    // `read` brings a block of rows from the file: read(first row, rows, out).
    template<class Read>
    const Row& at(std::size_t index, const Read& read) {
        const auto block = index / kRows + 1;
        if (held_[place_] != block) {
            place_ = std::find(held_.begin(), held_.end(), block) - held_.begin();
            if (place_ == kBlocks) {
                place_ = std::min_element(used_.begin(), used_.end()) - used_.begin();
                held_[place_] = 0; // also when the read fails
                read((block - 1) * kRows, kRows, rows_.data() + place_ * kRows);
                held_[place_] = block;
            }
            used_[place_] = ++clock_;
        }
        return rows_[place_ * kRows + index % kRows];
    }
    void clear() noexcept { held_ = {}; }
};

// The last row of each request site can still grow. Up to `most` of these rows
// step aside while the others are written out, and come back even if that fails.
template<class Rows>
class GrowingRows {
    Rows& live_;
    Rows aside_;

public:
    GrowingRows(Rows& live, std::size_t most) : live_(live) {
        for (auto next = live.begin(); most && next != live.end();) {
            const auto row = next++;
            if (next == live.end() || next->first.kind != row->first.kind
                || next->first.first != row->first.first)
                aside_.insert(aside_.end(), live.extract(row));
        }
        if (aside_.size() > most) live.merge(aside_);
    }
    ~GrowingRows() { live_.merge(aside_); }
    GrowingRows(const GrowingRows&) = delete;
    GrowingRows& operator=(const GrowingRows&) = delete;
};

}  // namespace detail
}  // namespace pineforge::source
