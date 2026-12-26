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
// host (run_aggregates_input_bars).
// N-day partitions are cached in the consumer's host-state slot.
// Not installed API.

#include "../native_execution_consumer.hpp"
#include "../setting_edits.hpp"
#include "pine_intent_state.hpp"
#include "multi_day_periods.hpp"

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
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

// A digest that grows with every bar takes each number as one word. The multiply carries a changed
// bit only upward, so the upper half comes down behind it. Without that the highest bit would reach
// no other one, and the same change in the next number would undo it.
inline std::uint64_t with_word(std::uint64_t digest, std::uint64_t word) noexcept {
    digest = (digest ^ word) * 0x9E3779B97F4A7C15ULL;
    return digest ^ (digest >> 32);
}

// Both zeros are one number and every na is the same one, as in BrokerStateHashSink::d.
inline std::uint64_t with_number(std::uint64_t digest, double number) noexcept {
    if (number == 0.0) number = 0.0;
    if (number != number) number = std::numeric_limits<double>::quiet_NaN();
    std::uint64_t word;
    std::memcpy(&word, &number, sizeof word);
    return with_word(digest, word);
}

inline std::uint64_t with_bar(std::uint64_t digest, const Bar& bar) noexcept {
    digest = with_number(digest, bar.open);
    digest = with_number(digest, bar.high);
    digest = with_number(digest, bar.low);
    digest = with_number(digest, bar.close);
    digest = with_number(digest, bar.volume);
    return with_word(digest, static_cast<std::uint64_t>(bar.timestamp));
}

// NativeStrategyHost::execution_consumer(), as the native consumer it is.
inline NativeExecutionConsumer& run_consumer(const NativeStrategyHost& host) {
    return NativeExecutionConsumer::bound(host);
}

// The same consumer for a read that a quiet bar can't change. A calculation
// that makes no others leaves the driver's stretch of quiet bars going.
inline NativeExecutionConsumer::Unmoved quiet_reads(const NativeStrategyHost& host) {
    return NativeExecutionConsumer::Unmoved(host);
}

// native_state().kind / .spec / .phase alone.
inline NativeLifecycleKind run_kind(const NativeStrategyHost& host) {
    return quiet_reads(host).state_kind();
}
inline const NativeRunSpec* run_spec(const NativeStrategyHost& host) {
    return quiet_reads(host).state_spec();
}
inline NativeRunPhase run_phase(const NativeStrategyHost& host) {
    return quiet_reads(host).state_phase();
}

// physical_position().
inline NativePhysicalPosition run_position(const NativeStrategyHost& host) {
    return run_consumer(host).position(host);
}

// current_execution_point(), by reference: null where it answers nullopt.
// Valid inside the callback that asked.
inline const NativeCurrentPointView* live_callback_point(const NativeStrategyHost& host) {
    return quiet_reads(host).current_point();
}

inline const NativeCurrentPointView* callback_point(const NativeStrategyHost& host) {
    return live_callback_point(host);
}

// Whether the callback under way is that of a whole chart bar, and not of one that only the end of a live run ends.
inline bool on_whole_bar(const NativeStrategyHost& host) {
    const auto* const point = live_callback_point(host);
    return point && point->decision.coordinate.completion != NativeCompletionKind::PartialFinalized;
}

// The requests read rows that came in with their closes for stamps at the openings of these bars, and so they ask
// about times. The script asks with the stamps, and so does a request of the chart's own length while its expression
// runs. Round the clock an opening is also the stamp of the row before it, so only who asks tells which one it is.
class RequestTimes {
public:
    RequestTimes(const NativeStrategyHost& host, bool openings) noexcept
        : before_(std::exchange(asking(), openings ? &host : nullptr)) {}
    ~RequestTimes() { asking() = before_; }
    RequestTimes(const RequestTimes&) = delete;
    RequestTimes& operator=(const RequestTimes&) = delete;
    static bool are_openings(const NativeStrategyHost& host) noexcept { return asking() == &host; }

private:
    static const NativeStrategyHost*& asking() noexcept {
        static thread_local const NativeStrategyHost* host = nullptr;
        return host;
    }
    const NativeStrategyHost* const before_;
};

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

// The symbol with `dates` behind the hours of single dates that the run has listed. One without hours is a
// day off (EarlyOpenings::bars_of). Null without any.
inline std::shared_ptr<const SymInfo> with_dates(const SymInfo& symbol, const SessionCorrections& dates) {
    if (dates.empty()) return nullptr;
    auto dated = std::make_shared<SymInfo>(symbol);
    for (const auto& date : dates) {
        if (date.second.empty()) dated->session_holidays.push_back(date.first);
        else dated->session_corrections.push_back(date);
    }
    return dated;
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
        SessionPeriod asked{};  // of the bars with this answer: a period, or one of its days (SteppedDays)
        std::optional<SessionPeriod> reached;  // where the steps end
        std::optional<std::int64_t> last;
        bool last_by_hours = false;  // whether the days on file have no bar of that date
        SessionPeriod period{};              // the one of these bars
        std::optional<SessionPeriod> along;  // `steps` periods on from it
        int missing = 0;                     // the days that a year's end takes from the periods on that way
    };
    std::array<CountedAnswer, 8> answers;
    std::size_t next_answer = 0;
    // The same for openings that the rows of the history move (PineStrategyHost::read_opening), and for those
    // of the chart's bars (opening_behind_stamp).
    enum class OpeningOf : std::uint8_t { period, chart_bar };
    struct ReadOpening {
        std::int64_t open = 0, shown = 0;  // by the hours, and by these rows
        std::size_t rows = 0;
        OpeningOf of = OpeningOf::period;
        std::size_t series = 0;
    };
    std::array<ReadOpening, 32> read_openings;
    std::size_t next_read_opening = 0;
    // The outer bars whose end a request inside of them asked for last, each with the first row behind it
    // (PineStrategyHost::row_behind_calling_bar).
    struct OuterBar {
        std::int64_t opened = 0;
        std::uint64_t instance = 0;  // of a request that is made while the script runs, else 0
        int sec_id = 0;
        std::string rows;  // the timeframe of the rows, and these from the first one on
        const Bar* first = nullptr;
        std::size_t count = 0;
        std::optional<std::int64_t> behind;
    };
    static constexpr std::size_t kOuterBars = 32;
    std::vector<OuterBar> outer_bars;
    std::size_t next_outer_bar = 0;  // the row to replace once all are in use
    // The last steps of time() and time_close() over the periods of a timeframe, as timeframe_bars_back
    // counts them. `open` and `end` are those of the period that they began from; a step back has no
    // `end` of its own. `inside` is the chart bar that the last step found in the period it led to,
    // `bar` the chart bar that asked last, and `close` what time_close() says, once it has asked.
    struct SteppedPeriod {
        std::string timeframe;
        int steps = 0;
        std::int64_t open = 0, end = 0, reached = 0, inside = 0, bar = 0;
        std::optional<std::int64_t> close;
        internal::CalendarMark mark;
    };
    static constexpr std::size_t kSteppedPeriods = 32;
    std::vector<SteppedPeriod> stepped;
    std::size_t next_stepped = 0;  // the row to replace once all are in use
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
    // What time() and time_close() of days, weeks and months have said over history. On a chart within the day
    // the bars of one window of the hours lie in one trading day and share it. On a longer one the bars up to
    // the last day of a week or a month, or of several, share theirs, and `bar` is the one that was asked for.
    struct WindowTime {
        std::string timeframe, chart;
        bool closes = false;
        std::int64_t from = 0, until = 0, time = 0;
        std::int64_t bar = std::numeric_limits<std::int64_t>::min();
    };
    std::array<WindowTime, 16> window_times;
    std::size_t next_window_time = 0;
    bool in_window_time = false;  // while one of them is worked out
    // The last bar of such a longer chart that asked: its stamp, an instant inside its session, and whether
    // the list of all trading days has that one.
    struct DatedBar {
        std::int64_t stamp = std::numeric_limits<std::int64_t>::min(), inside = 0;
        bool listed = false;
    } dated_bar;
    // What the chart's bars tell about openings that the hours leave open.
    std::optional<internal::EarlyOpenings> openings;
    // A live run doesn't keep its rows. For the print at the close of a day it notes the newest one,
    // the end of its session day and of that day's hours, and the last row of the day before, all
    // of them without early trading. Also whether the rows so far have shown trading outside the
    // hours (TradingCalendarScope::first_outside), and each close whose row belongs to the day that
    // ended there. And the first row of the newest day: behind the hours it says that this date trades in
    // the evening alone. And whether the first night of a Monday lay on Friday's evening or on the one right
    // in front of that Monday (PineStrategyHost::evening_on_file).
    struct LiveCloses {
        static constexpr auto none = std::numeric_limits<std::int64_t>::min();
        std::int64_t newest = none, close = none, until = none, day_before = none, first = none;
        bool outside = false;
        std::vector<std::int64_t> prints;
        std::optional<bool> mondays_on_friday;
        // From `same_from` to `same_until` each row lies in the day of the newest one and in the same part of the usual
        // hours. So its day closes at the same time, and it is no print. Up to `ahead_until` it also ends ahead of that
        // part's end.
        std::int64_t same_from = none, same_until = none, ahead_until = none;
    } live_closes;
    // The newest live row, one of a day as well (PineStrategyHost::hear_of_untold_day).
    std::int64_t newest_row = std::numeric_limits<std::int64_t>::min();
    // The bars of a chart beside a finer input, once a request takes them or a second feed is cut by them
    // (PineStrategyHost::chart_bar_rows). Empty if they are the ones that were handed in.
    std::vector<Bar> chart_rows;
    std::vector<Bar> chart_openings;  // these with other stamps (PineStrategyHost::chart_bar_openings), if they differ
    bool knows_chart_rows = false;  // whether anybody has asked
    // The rows of a second feed together with the chart bars for which it has none, once a request reads
    // them ahead (PineStrategyHost::rows_ahead). It is empty where each chart bar has rows.
    // It can be as long as that feed, so what finds no room under the run's limit lies in the work file.
    std::optional<std::vector<Bar, ::pineforge::detail::Live<Bar>>> rows_ahead;
    // Reapplying a clamped order term on a declaration emits a warning.
    bool pending_clamp = false;
    // What the script declares as calc_on_every_tick, once a calculation of a live run has asked.
    std::optional<bool> every_tick;
    SettingEdits next;
};

// The outer exit still owns the slot after the running spec has gone. No quiet bar
// changes it.
inline TimeframeChangeState* held_host_run(const NativeStrategyHost& host) noexcept {
    auto* held = quiet_reads(host).host_state();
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
    const auto consumer = quiet_reads(host);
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

// The source layer's state parked with the consumer for one run. The consumer
// drops it at every run begin and never reads
// it. `owner` and `run` are the adapter and run counter it was adopted for;
// the facts below are the running spec's, taken once at the run's begin
// (take_run_facts) and fixed with the spec for the run.
extern const char kPineRunCacheKind;
struct PineRunCache : NativeHostCache {
    PineRunCache() noexcept : NativeHostCache(&kPineRunCacheKind) {}
    const void* owner = nullptr;
    std::uint64_t run = 0;
    std::optional<bool> aggregates_input_bars;
    // How many reads the facts have answered. Only a test asks.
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
// Calls of set_static_request_delivery.
extern thread_local std::uint64_t static_delivery_sets_for_test;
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

}  // namespace detail

// A request of the chart's own bars inside one of another symbol. It has the chart's symbol, hours
// and days, as around the script's own calculation (PineScheduler::publish_calculation). The bar of
// the other symbol still asks, and brings its own end.
struct PineStrategyHost::ChartContext {
    explicit ChartContext(PineStrategyHost& host)
        : facts_(host),
          days_(detail::quiet_reads(host).pump_ambient(),
                host.chart_day_partition_.empty() ? nullptr : &host.chart_day_partition_),
          trading_days_(host.scoped_trading_days()), asks_(facts_.bar_that_asks()) {}
    ChartContext(const ChartContext&) = delete;
    ChartContext& operator=(const ChartContext&) = delete;

private:
    // Requests of other symbols can lie one inside the other. The facts go back from the innermost
    // one on, and return in the opposite order.
    struct Facts {
        PineStrategyHost& host;
        ForeignSecuritySite& site;

        explicit Facts(PineStrategyHost& of) noexcept : host(of), site(*of.foreign_context_) {
            for (auto* from = &site; from; from = from->around) host.exchange_facts(*from);
            host.foreign_context_ = nullptr;
        }
        ~Facts() {
            take_again(&site);
            host.foreign_context_ = &site;
        }
        Facts(const Facts&) = delete;
        Facts& operator=(const Facts&) = delete;

        void take_again(ForeignSecuritySite* from) noexcept {
            if (!from) return;
            take_again(from->around);
            host.exchange_facts(*from);
        }
        internal::RequestedBar bar_that_asks() const {
            auto bar = *host.running_request();
            bar.end_ms = site.close_ms;
            return bar;
        }
    } facts_;
    const internal::AmbientDayPartitionScope days_;
    const internal::TradingCalendarScope trading_days_;
    const internal::RequestedBarScope asks_;
};

}  // namespace pineforge::source
