#pragma once

#include <pineforge/detail/native_rows.hpp>
#include <pineforge/detail/scratch_sequence.hpp>
#include <pineforge/detail/feed_projection.hpp>
#include <pineforge/aux_finer_feed.hpp>
#include <pineforge/owned_storage.hpp>
#include <pineforge/native_bar_views.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_scheduler.hpp>
#include <pineforge/source/pine_ticker_id.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Generated strategies require this switched source-host surface. There is
// intentionally no compatibility execution path behind the capability gate.
#define PINEFORGE_HAS_EXPLICIT_PINE_EXECUTION_ADAPTER_V1 1
#define PINEFORGE_HAS_NATIVE_LOWERING_V1 1
// The run-time symbol key overload of register_security_eval:
// a request site of another symbol reads the feed installed for that symbol.
#define PINEFORGE_HAS_SYMBOL_SECURITY_EVAL_V1 1
#define PINEFORGE_HAS_SYMBOL_SECURITY_LOWER_TF_EVAL_V1 1
#define PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1 1
#define PINEFORGE_HAS_SYMBOL_PRO_NAME_V1 1
#define PINEFORGE_HAS_SERIES_SELECTED_TIMEFRAME_V1 1
// StrategyOverrides and PineStrategyConfig carry the run's cap on unfilled
// orders (max_unfilled_orders); generated code sets it only behind this macro.
#define PINEFORGE_HAS_MAX_UNFILLED_ORDERS_V1 1
// The same for StrategyOverrides::backtest_fill_limits_assumption.
#define PINEFORGE_HAS_FILL_LIMITS_OVERRIDE_V1 1
#define PINEFORGE_HAS_RECORDED_READER_CHARGE 1
// strategy_exit_with_leg_comments borrows a maker for the call's four alert texts.
#define PINEFORGE_HAS_EXIT_ALERT_TEXTS_V1 1

namespace pineforge::internal {
struct RequestedBar;
// With three trades, an na index read the first id and entry time on
// TradingView. With no trades the same index had no entry time.
inline int sample_index(int index) { return is_na(index) ? 0 : index; }
}
namespace pineforge::source {

class PineStrategyHost;
class SessionWords;
struct MultiDayFeeds;

// The alert texts of one strategy.exit call: the call's own, and one for each kind of leg.
struct ExitAlertTexts {
    std::string message, profit, loss, trailing;
};

// The callable only needs to live until the exit call returns.
class ExitAlertMaker {
public:
    ExitAlertMaker() noexcept = default;

    template<class F, std::enable_if_t<!std::is_same_v<std::decay_t<F>, ExitAlertMaker>
                                      && std::is_invocable_r_v<ExitAlertTexts, F&>, int> = 0>
    ExitAlertMaker(F&& make) noexcept
        : function_(const_cast<void*>(static_cast<const void*>(std::addressof(make)))),
          call_([](void* function) -> ExitAlertTexts {
              return (*static_cast<std::remove_reference_t<F>*>(function))();
          }) {}

    explicit operator bool() const noexcept { return call_ != nullptr; }
    ExitAlertTexts operator()() const {
        if (!call_) throw std::bad_function_call();
        return call_(function_);
    }

private:
    void* function_ = nullptr;
    ExitAlertTexts (*call_)(void*) = nullptr;
};

// The source adapter's by-value request facts. Generated code copies these
// records during a callback/read and never retains a callback-scope pointer.
struct PineRequestDelivery {
    // Explicit source provenance; generated code must not infer it from a key.
    bool caller_valid = false;
    // The first completion for this historical finer ON caller. The later bars
    // are held back until the script has run. Only a cursor in a run that keeps
    // no rows for it (RuntimeContextService::enable_history) reads on past it.
    // eligible implies caller_valid, actual_complete and slot >= 0.
    bool eligible = false;
    bool actual_complete = false;
    bool publication = false;
    // Runtime cursor delivery has no BASE publication producer.
    bool publication_present = false;
    std::uint64_t caller = 0;
    // Signed until eligibility is granted. Negative means no requested slot
    // and must never be converted into a selected-cell slot identity.
    std::int64_t requested_slot = -1;
    // No delivery repeats an earlier one any more. The three fields stay for
    // compiled scripts that name them, and the state hash leaves them out.
    bool replay = false;
    std::uint64_t replay_caller = 0;
    std::int64_t replay_slot = -1;
};

enum class PineRequestReadAction : std::uint8_t {
    BaseCurrent = 0,
    Selected = 1,
    BaseCarry = 2,
};

struct PineRequestReadBinding {
    bool caller_valid = false;
    std::uint64_t caller = 0;
    // Only Selected grants a selected-cell read; both BASE actions read CURRENT.
    PineRequestReadAction action = PineRequestReadAction::BaseCurrent;
};

class PineRequestCallerScope;
class PineRequestDeliveryScope;
struct PineOtherSymbolRequest;

// Language publication policy for one runtime context. The generic engine
// owns its history/handle; the source adapter owns only this request's clock.
// Late/live/nested language acceptance remains subject to the #310 A-D tapes.
struct PineRuntimeSecurityCursor {
    TimeframeAggregator aggregator;
    std::string timeframe, chart_timeframe, timezone, session;
    bool lookahead_on = false, gaps_on = false, lower_array = false;
    bool heikinashi = false, ha_seeded = false;
    // Every row of the run is coarser. An array is empty then, and a value is na unless the
    // exchange's own bars of this timeframe serve it (PineStrategyHost::reads_file_alone), as
    // for a registered request (PineSecurityEvalState::no_loaded_bars).
    bool no_loaded_bars = false;
    bool series_selected_timeframe = false;
    double ha_open = 0, ha_close = 0, latest_close = na<double>(), previous_close = na<double>();
    bool slot_new = true;
    int sub_bar_index = 0;
    std::int64_t requested_index = -1;
    std::int64_t slot_open = std::numeric_limits<std::int64_t>::min();
    std::int64_t chart_open = std::numeric_limits<std::int64_t>::min();
    // The chart bar that took the requested bar in progress first. With gaps on
    // a later chart bar of a longer period has no value.
    std::int64_t slot_chart = std::numeric_limits<std::int64_t>::min();
    std::int64_t prior_input = std::numeric_limits<std::int64_t>::min();
    // The first of the run's rows that this request has not read yet
    // (PineStrategyHost::read_request_periods, feed_historical_request), or of
    // the exchange's own bars (feed_from_file).
    std::size_t next_row = 0;
    // The opening of the first bar the request reads (PineStrategyHost::limit_security_bars).
    std::int64_t first_bar_ms = std::numeric_limits<std::int64_t>::min();
    // Runtime caller identity is source-owned and deterministic within a run.
    // It is separate from RuntimeContextEvent::index/frontier and from the
    // requested slot, which are validation and aggregation coordinates.
    std::uint64_t caller = 0;
    std::uint64_t chart_caller = 0;
    std::uint64_t parent_caller = 0;
    std::uint64_t request_instance = 0;
    bool request_selection_enabled = false;
    bool selected_request_available = false;
    PineRequestDelivery last_request_delivery{};
    PineRequestDelivery selected_request_delivery{};
    using Delivery = std::function<void(const Bar&, bool)>;
    void feed(const RuntimeContextEvent&, const Delivery&, const std::function<void()>& begin_chart);
    // Generated owners fold this for each LIVE instance, beside its selected
    // scalar cell, in stable owner/site order. No address or run generation
    // is a semantic hash identity.
    void hash_request_state(BrokerStateHashSink&) const;
private:
    friend class PineStrategyHost;
    // One event's step. A row can wait for the next chart bar (PineStrategyHost::waits_for_chart_bar).
    // It then only opens its own chart bar, and comes once more, `waited`, before the next one opens.
    // One that still `trades` (PineStrategyHost::trading_row) is shown, but the requested bar so far
    // doesn't keep it. It comes once more, too, when it is over.
    void feed_row(const RuntimeContextEvent&, const Delivery&, const std::function<void()>& begin_chart,
                  bool waited, bool trades = false);
    // Operational bindings established before feed(), which generated code
    // calls outside PineRuntimeSecurityScope. Copies transfer the same cursor
    // lifetime; only a fresh factory call creates a new logical instance.
    PineStrategyHost* request_owner_ = nullptr;
    std::uint64_t request_run_ = 0;
    internal::CalendarBinding calendar_;
    std::optional<native_calendar::Timeframe> requested_;
    int seconds_ = 0;
    int warned_site_ = -1;  // the request's number for the run's warnings; -1: it has none
    CalendarPeriod period_ = CalendarPeriod::NONE;
    // Whether the request has taken a bar. The bars behind it belong to periods that count,
    // as for a registered request, also on a day that the list of days does not name.
    bool begun() const { return requested_index >= 0 || aggregator.merged_bars() > 0; }
    // What the calendar has answered for the last inputs, as RequestInputs holds it for a
    // registered request, and the cells of the chart's bars around them.
    internal::KeptPeriods periods_;
    struct ChartCells {
        internal::CalendarMark mark;
        internal::BarGrid cells;
    } chart_;
    int chart_seconds_ = 0;  // the width of these cells, 0 on a chart of days or longer
    // PineStrategyHost::longer_timeframe, reads_request_periods and finer_timeframe, one answer for
    // the run.
    std::optional<bool> longer_, reads_periods_, finer_;
    // What PineStrategyHost::waits_behind_first_bar has found for the chart bar whose first row this
    // is: up to when the rows surely lie in the bar that it reads, and from which one on they wait.
    struct FirstBar {
        std::int64_t row_ms = std::numeric_limits<std::int64_t>::min();
        std::int64_t same_until = row_ms;
        std::int64_t waits_from = std::numeric_limits<std::int64_t>::max();
    } first_bar_;
    // Whether two inputs lie in different bars of a chart, by the hours alone.
    bool changes_chart_cell(std::int64_t from, std::int64_t to);
    // A request inside another one: the timeframe of the finer rows that it
    // groups, if it does (security_input_tf_, or the second feed's own), and
    // whether a row can end behind the requested bar that asks.
    const std::string* finer_rows_ = nullptr;
    bool rows_outlast_ = false;
    // Set for a request of another symbol. Copies read on from the same bar.
    std::shared_ptr<PineOtherSymbolRequest> other_;
};

// Language context metadata only. No result is published through this scope;
// it lets an empty nested timeframe inherit the enclosing requested clock.
class PineRuntimeSecurityScope {
public:
    PineRuntimeSecurityScope(const PineStrategyHost&, PineRuntimeSecurityCursor&) noexcept;
    ~PineRuntimeSecurityScope();
    PineRuntimeSecurityScope(const PineRuntimeSecurityScope&) = delete;
    PineRuntimeSecurityScope& operator=(const PineRuntimeSecurityScope&) = delete;
    static const PineRuntimeSecurityCursor* current(const PineStrategyHost&) noexcept;
    static PineStrategyHost* current_owner() noexcept;
private:
    // One record, so that a call asks the thread for it only once.
    struct Running {
        const PineStrategyHost* owner; PineStrategyHost* mutable_owner; PineRuntimeSecurityCursor* cursor;
    };
    static thread_local Running running_;
    const Running previous_;
};

// Hash domain of the per-site request.security semantics below. Folded into
// the source extension only when a site is registered, so a run without
// request.security hashes exactly as before; bumped whenever the folded
// field set changes.
inline constexpr char kSourceSecurityDomain[] = "pineforge-source-security/v9";

// Hash domain of the request data of other symbols: the sites
// that read another symbol's feed, and the facts and recorded series the run
// was handed. Folded only when one is present, so every other run hashes as
// before.
inline constexpr char kSourceSymbolDataDomain[] = "pineforge-source-symbol-data/v3";

// A request reads missing text as empty and missing numbers as NaN.
struct SymbolFacts {
    std::string canonical;
    std::optional<bool> valid;
    std::string type;
    std::string country;
    SessionCorrections session_corrections;
    SessionHolidays session_holidays;
    std::string timezone;
    std::string session;         // The hours; empty when not given. Their kind is in `others`.
    std::string regular_hours;   // The hours of the "regular" kind; empty when not given.
    std::string extended_hours;  // The hours of the "extended" kind; empty when not given.
    std::string currency;
    double mintick = std::numeric_limits<double>::quiet_NaN();
    double pointvalue = std::numeric_limits<double>::quiet_NaN();
    std::string pro_name;  // The full id of its ticker's pro_name listing; empty when not set.
    std::map<std::string, std::string> others;  // Every other field, a number as its decimal text.
    std::shared_ptr<const internal::TradingSessions> calendar;
};

// A recorded request series (strategy_set_recorded_series): exact values in
// increasing chart-open order, read by logical bar index.
struct RecordedSeriesRow {
    std::int64_t open_ms = 0;
    double value = 0.0;
};

struct RecordedSeries {
    pineforge::detail::FeedProjection<RecordedSeriesRow> rows;
    // Physical setup only: an omitted capacity follows the admitted run policy.
    // Explicit zero and an explicit internal-default value are both overrides.
    std::optional<std::size_t> cache_capacity_override;
};

// One higher-timeframe bucket that a request with lookahead reads to its end
// from the bucket's first chart bar on (PineSecurityEvalState below).
struct HistoricalSecurityProjection {
    Bar bar{};
    // The instant the projection is dispatched on: the first retained
    // child's timestamp on the single-feed path (a chart bar, or a finer
    // input), the first auxiliary bar of the first chart bar on the
    // split-feed path (the requested-context
    // evaluator is fed the finer slice there). A bucket of the regular hours
    // alone has their opening (takes_regular_hours). Keyed by instant, not by
    // feed-call index, so both paths consume one projection per bucket.
    int64_t first_child_ms = 0;
    bool is_complete = false;
};

// One bar a site holds back (PineSecurityEvalState::deferred_aux) until the
// chart body has run or, from trades, until the bar is over, with the cursor
// values it would have been fed under.
struct DeferredAuxBar {
    Bar bar;
    std::optional<int64_t> next_input_ms;  // none for the last bar of its feed
    bool calling_bar_complete = false;
    // chart_caller restores the read binding after the nested/deferred feed.
    std::uint64_t input_caller = 0;
    std::uint64_t chart_caller = 0;
};

// The requested bar of a row that opens behind the early close of its date
// (PineStrategyHost::late_request_bar).
struct LateRequestBar {
    std::int64_t open = 0, close = 0;
    std::int64_t rows_end = 0;  // each of its rows opens before this
    bool goes_on = false;       // with a later day, as a week can that takes none of this day's late rows
    bool own = false;           // it has late rows alone, and the last one of its day ends it
    bool takes(std::int64_t row_ms) const noexcept { return row_ms < rows_end; }
    // It opened before that close, which ends it, whatever comes for it later.
    bool ended_early() const noexcept { return close < rows_end; }
};

// What a request asks about such rows. Empty where its run has none.
struct LateRequestRows {
    std::function<std::optional<LateRequestBar>(std::int64_t)> bar;  // late_request_bar
    // A longer row, given with its timeframe (up_to_early_close).
    std::function<Bar(const Bar&, const std::string&)> early_part;
    std::function<bool(std::int64_t)> beside;  // beside_the_hours, which every run answers
    explicit operator bool() const noexcept { return static_cast<bool>(bar); }
};

// Pine's publication semantics for ONE request.security site, kept beside the
// kernel's generic evaluator state of the same sec_id
// (BacktestEngine::SecurityEvalState: aggregator, current bar, feed counts,
// native feed routing). The kernel evaluator knows none of these rules; this
// host composes them around the kernel's aggregation, substitution and
// dispatch primitives (src/source/pine_security_eval.cpp).
struct PineSecurityEvalState {
    // barmerge.lookahead_on: the site reads the in-progress requested bucket.
    // A peek opens the requested slot. Later deliveries for that slot
    // recompute it, even when the completing bucket held only one input.
    bool lookahead_on = false;
    // barmerge.gaps_on: the site reads na where no requested bucket completes
    // (clear_gapped_request, clear_security on the generated series). With
    // lookahead it reads a longer or a finer bucket only on the chart bar that takes it first.
    bool gaps_on = false;
    // For both, the last requested slot that an earlier chart bar took, or -1
    // (begin_request_chart_bar, scheduler_release_held_requests).
    std::int64_t slot_before_chart = -1;
    // Each timeframe chosen per bar uses the same feed as its fixed counterpart.
    bool series_selected_timeframe = false;
    // How many of its last bars the request asks for, 0 for all of them, and
    // where the first one it reads opens. A run works that out at its start.
    double bar_limit = 0;
    std::int64_t first_bar_ms = std::numeric_limits<std::int64_t>::min();
    // Native fixed-period publication clears once per observable chart,
    // independently of how many finer evaluator inputs that chart contains.
    std::optional<std::int64_t> native_gap_chart_open;
    // The first of the run's rows that this site has not read yet
    // (PineStrategyHost::read_request_periods).
    std::size_t next_row = 0;
    // Plain ``request.security`` with a requested TF strictly finer than
    // script_tf, under ``lookahead_off``: TradingView surfaces the LAST
    // requested bar that is over by the calling chart bar's close, whatever
    // the bucket's sub-bar count -- on the OANDA:XAUUSD 1D chart the
    // last 3m bucket of a daily bar, even if it holds only
    // the last minute before the session close, is the
    // value ``request.security(tickerid, "3", ta.rsi(close, 14))``
    // reads at the daily close (synthetic RSI 60.00), where
    // the aggregator's count / real-end /
    // session-close rules leave that bucket partial until the next
    // chart bar's first sub-bar and the close read the preceding bucket
    // (synthetic RSI 40.00). When set, the pending partial bucket is
    // finalized and published at the calling bar's end if it is over by
    // then (request_bar_ended), once: the next chart bar's first sub-bar
    // resets the bucket without re-emitting it. A bucket that goes on
    // behind that end belongs to the chart bar in which it closes, as a
    // week on a chart of months belongs to the month in which it ends
    // (recorded, 131 of 131 months). Dense
    // feeds whose final bucket completes on its count are untouched (no
    // partial is pending), and so are lower-TF arrays and calendar /
    // same-TF requests. A live run takes a longer bar that can end inside
    // a chart bar the same way (straddles_chart_bars). False (the default)
    // means "not applicable".
    bool calling_close_completes_partial = false;
    // A request strictly finer than the finest bars the host supplied (the
    // chart's own bars, a finer input or the auxiliary slice), e.g. "5S" or
    // "15S" when the finest bars are 1m: no bar of the requested
    // timeframe is loaded, so the site is never fed. ``request.security``
    // reads na on every chart bar, ``request.security_lower_tf`` an empty
    // array, whichever way the bars came in, and the run names the site in
    // the warning ``request_bars_not_loaded``.
    // As recorded on TradingView, only the last 2,000,000 bars of the
    // lower timeframe are available. On 24x7 charts of 15m and 1D over
    // 2025-04-01..2026-05-01, ``request.security(tickerid, "5S", close)``
    // reads na up to 2026-01-04 22:45 UTC and ``"15S"`` up to 2025-05-18
    // 03:15 UTC. With gaps_on, chart bars holding no 5S bar read na.
    // On a 1D chart of 2,581 bars, 1,191 precede the first "1" bar.
    // On those bars ``request.security_lower_tf(sym, "1", close)``
    // returns an array of size 0, not na. The script continues to run.
    //
    // False (the default) means "loaded".
    bool no_loaded_bars = false;
    // Such a site that the second auxiliary feed serves instead
    // (pine_aux_finer_security.cpp).
    bool finer_feed_served = false;
    // Heikin-Ashi same-symbol read: request.security(ticker.heikinashi(
    // syminfo.tickerid), ...). When set, the completed (aggregated) bar's
    // OHLC is replaced by its Heikin-Ashi candle before the security
    // expression is evaluated, so close/open/high/low inside the call see
    // HA values. HA is stateful (ha_open depends on the prior HA bar), so
    // the running state lives here per sec_id.
    bool heikinashi = false;
    double ha_prev_open = 0.0;
    double ha_prev_close = 0.0;
    bool ha_seeded = false;
    void apply_heikin_ashi(Bar& bar, bool complete);
    // With lookahead on, the longer buckets around the present input, each read to its
    // end. A forming last child gets its own partial update. The cursor counts from the
    // run's first bucket. A live run reads its warmup so. Its live bars read the
    // bucket's value so far, and no entry is left when they begin.
    PeriodsInHand<HistoricalSecurityProjection> historical_projections;
    std::size_t historical_projection_cursor = 0;
    // Dispatch only on the first input named by each entry.
    bool historical_projection_dispatched = false;
    // The evaluator's input geometry.
    bool lower_tf_requested = false;
    int lower_tf_ratio = 0;
    int lower_tf_seconds = 0;
    // The index advances once per published bar, starting at zero in
    // each chart interval.
    bool lower_tf_array_requested = false;
    int lower_tf_sub_bar_index = 0;
    // Buffer the supplied rows for this chart bar. The ratio counts rows
    // for fixed intervals only. Calendar periods end by their trading dates.
    bool lower_tf_use_input = false;
    // A scalar taking its own rows needs no grouping.
    bool uses_native_intrabar_feed() const noexcept {
        return lower_tf_use_input && !lower_tf_array_requested;
    }
    // Over history a request of the chart's own timeframe has the chart's bars, whichever
    // way they came in: each is one row, and it comes with the chart bar's own calculation.
    // An array has them in a live run too. Such a site joins no rows (lower_tf_seconds).
    bool takes_chart_bar() const noexcept {
        return lower_tf_use_input && lower_tf_ratio == 1 && lower_tf_seconds == 0;
    }
    int lower_tf_input_aggregation_ratio = 1;
    std::vector<Bar> lower_tf_input_buffer;
    // Plain ``request.security`` with a requested TF strictly finer than
    // script_tf, under ``lookahead_on``: hold the requested bar that opens
    // at or just before the calling bar's time. As recorded on TradingView,
    // on a 24x7 daily chart over 2025-04-01..20,
    // ``request.security(tickerid, "15", ta.rsi(close, 14)[1], lookahead_on)``
    // reads the 15m RSI of the previous day's last bucket. The first bar
    // of the range reads na because there is no previous bucket.
    //
    // The offset counts bars of the requested timeframe. A plain ``expr``
    // reads the day's first bucket and ``expr[k]`` the k-th bucket before it.
    // When set, the evaluator publishes EVERY completed requested bucket
    // (the exposed history advances per bucket, as under lookahead_off),
    // and feed_request_row takes the calling bar's finer bars, however
    // they came in, only up to the one completing its FIRST bucket before
    // the chart body runs; the rest of the slice is held in
    // ``deferred_aux`` and fed by release_held_request_rows right after
    // the chart body (PineScheduler::bar), so the body reads the
    // first-bucket evaluation while the TA state still sees every
    // sub-bar, in order, before the next chart bar. A live run takes a
    // longer bar that can end inside a chart bar the same way. False (the
    // default) means "not applicable".
    bool calling_open_latches_first = false;
    // Per calling chart bar: whether this state's first bucket of the
    // slice has been published (the deferral point), and the finer
    // bars held back until after the chart body, each with the
    // successor and calling_bar_complete it was fed with.
    bool first_bucket_published = false;
    // The label (bucket open) of the slice's first requested bucket:
    // a completion published by this slice's first finer bars that
    // carries an OLDER label is the boundary emission of the previous
    // slice's still-pending bucket (a tail the count / real-end /
    // session-close rules left partial), not this bar's first bucket.
    int64_t slice_open_label = 0;
    // The chart bar's first row. A later one is asked against it whether another requested bar
    // has opened (opens_later_period), so a saved run keeps it.
    int64_t chart_row_ms = std::numeric_limits<int64_t>::min();
    // The label of the latest completed bucket this evaluator published
    // through its aggregator (pine_feed_security_eval_state), whatever the
    // state's current bucket is afterwards.
    int64_t last_published_label = 0;
    std::vector<DeferredAuxBar> deferred_aux;
    bool chart_tf_resolved = false;  // this run's validation gave an empty requested timeframe the chart's
    PineRequestDelivery last_request_delivery{};
};

class PineStrategyHost : public NativeStrategyHost, public BrokerStateHashProvider {
public:
    PineStrategyHost();
    // In the library: a strategy does not compile the teardown of the whole host again.
    ~PineStrategyHost() override;

    std::uint64_t broker_state_hash_projection() const override;

    void prepare_native_begin(const NativeBeginArgs&) final;
    void on_native_run_begin() final;
    void on_native_input(const Bar&, const NativeInputContext&) final;
    void on_native_tick(const Bar&, const NativeTickContext&) final;
    // The link walks its orders at every mark. The script calculates there if it declares
    // calc_on_every_tick.
    NativeStreamMarks native_stream_marks() final;
    void finish_stream_prices(const Bar&) final;
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) final;
    void on_native_bar(const Bar&, const NativeDecisionContext&) final;
    // The driver supplies chart bars and history ticks. The link runs
    // the script's fill calculations while playing a chart bar.
    void on_native_recalculate(const Bar&, const NativeDecisionContext&,
                               NativeCalculationReason,
                               const native_order::ExecutionAppliedEvent*) final;
    // Every fill comes here, of a script's call and of a native order that the host has sent. The
    // host hears of it in on_native_applied_event.
    void on_native_applied(const native_order::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) final;
    // The order machine's account keeps every open trade's run-up and
    // drawdown. The kernel doesn't sample them a second time.
    bool owns_lot_excursions() const noexcept override { return true; }
    ClosedLotExcursion closed_lot_excursion(const ClosedLotExcursionFacts&) const override;

    virtual void on_source_bar(const Bar&) = 0;
    // How many of the chart's last bars the script runs on, 0 for all of them.
    // A script says so in its requests of the chart's own bars. The same
    // number in its declaration alone changes nothing. In a run with a
    // stated end (series_end_ms) they are the last ones that open before it.
    virtual int last_chart_bars() const { return 0; }
    // One request.security of the script, with its calc_bars_count if it has one.
    struct BarsAsked {
        bool chart_symbol;
        std::string timeframe;  // as the script gives it
        std::optional<std::int64_t> count;
    };
    // What a script with these requests answers above; `declared` is the
    // number in its declaration, 0 without one. The largest number in a
    // request of the chart's own bars holds, unless one of these requests has
    // none or the declaration has more. A number below one stops the run.
    int chart_bars_asked_for(const std::vector<BarsAsked>& requests, std::int64_t declared) const;
    // Checked setters refuse while a batch or stream owns its settings,
    // including warmup and the time between pushes.
    bool settings_in_use() const;
    void configure_pine_strategy(const PineStrategyConfig&);
    PineStrategyConfig order_configuration(const PineStrategyConfig& declaration) const {
        return declaration.with_margins(&syminfo_metadata_);
    }
    void set_strategy_override(const StrategyOverrides&);
    void set_syminfo_session(const std::string&);
    void set_pine_risk_direction(int);
    void set_pine_risk_max_cons_loss_days(int);
    // An unbounded count must reach the adapter before conversion to int.
    template<class Number, std::enable_if_t<std::is_floating_point_v<Number>, int> = 0>
    void set_pine_risk_max_cons_loss_days(Number days) {
        set_pine_risk_max_cons_loss_days(OrderLink::losing_day_count(days));
    }
    void set_pine_risk_max_drawdown(double, bool);
    void set_pine_risk_max_intraday_loss(double, bool);
    void set_pine_risk_max_intraday_filled_orders(int);
    void set_pine_risk_max_position_size(double);

    void strategy_entry(const std::string& id, bool is_long,
                        double limit_price = std::numeric_limits<double>::quiet_NaN(),
                        double stop_price = std::numeric_limits<double>::quiet_NaN(),
                        double qty = std::numeric_limits<double>::quiet_NaN(),
                        const std::string& comment = {},
                        const std::string& oca_name = {}, int oca_type = 0,
                        int qty_type = -1);
    // callsite_token counts written closes from one in script order: one number for all closes of one line.
    // With zero, or in the short form, each entry has a close of its own, and a second one of the same entry
    // takes the place of the first as long as that one waits. Number all closes of a program or none.
    void strategy_close(const std::string& id, const std::string& comment = {},
                        double qty = std::numeric_limits<double>::quiet_NaN(),
                        double qty_percent = std::numeric_limits<double>::quiet_NaN(),
                        bool immediately = false);
    void strategy_close(const std::string& id, const std::string& comment,
                        double qty, double qty_percent, bool immediately,
                        std::uint64_t callsite_token);
    void strategy_close_all(const std::string& comment = {}, bool immediately = false);
    void strategy_exit(const std::string& id, const std::string& from_entry,
                       double limit_price, double stop_price,
                       double trail_points = std::numeric_limits<double>::quiet_NaN(),
                       double trail_offset = std::numeric_limits<double>::quiet_NaN(),
                       double trail_price = std::numeric_limits<double>::quiet_NaN(),
                       double qty_percent = std::numeric_limits<double>::quiet_NaN(),
                       const std::string& comment = {},
                       double qty = std::numeric_limits<double>::quiet_NaN(),
                       const std::string& oca_name = {},
                       double profit_ticks = std::numeric_limits<double>::quiet_NaN(),
                       double loss_ticks = std::numeric_limits<double>::quiet_NaN());
    void strategy_exit_with_leg_comments(
        const std::string& id, const std::string& from_entry, double limit_price, double stop_price,
        double trail_points = std::numeric_limits<double>::quiet_NaN(),
        double trail_offset = std::numeric_limits<double>::quiet_NaN(),
        double trail_price = std::numeric_limits<double>::quiet_NaN(),
        double qty_percent = std::numeric_limits<double>::quiet_NaN(),
        const std::string& comment = {},
        double qty = std::numeric_limits<double>::quiet_NaN(), const std::string& oca_name = {},
        double profit_ticks = std::numeric_limits<double>::quiet_NaN(),
        double loss_ticks = std::numeric_limits<double>::quiet_NaN(),
        const std::optional<std::string>& comment_profit = std::nullopt,
        const std::optional<std::string>& comment_loss = std::nullopt,
        const std::optional<std::string>& comment_trailing = std::nullopt,
        ExitAlertMaker alerts = {});
    // strategy_exit without a price: it never trades, and it holds the units of this
    // call against later exits. With neither size it holds the whole lot.
    void strategy_exit_cancel_bracket(const std::string& exit_id,
                                      const std::string& from_entry,
                                      const std::string& comment = {},
                                      double qty_percent = std::numeric_limits<double>::quiet_NaN(),
                                      double qty = std::numeric_limits<double>::quiet_NaN());
    void strategy_cancel(const std::string& id);
    void strategy_cancel_all();
    void strategy_order(const std::string& id, bool is_long, double qty,
                        double limit_price = std::numeric_limits<double>::quiet_NaN(),
                        double stop_price = std::numeric_limits<double>::quiet_NaN(),
                        const std::string& oca_name = {}, int oca_type = 0);
    // The same order with the script's comment, the eighth argument of
    // strategy.order: the Signal text of the order's fills in the trade list.
    // The call above is this one with an empty comment.
    void strategy_order(const std::string& id, bool is_long, double qty, double limit_price,
                        double stop_price, const std::string& oca_name, int oca_type,
                        const std::string& comment);

    int pine_bar_index() const;
    int pine_last_bar_index() const;
    double prev_chart_close() const;
    bool is_first_tick() const noexcept;
    bool is_last_tick() const noexcept;
    bool history_advances_new_bar() const noexcept;
    bool security_series_slot_is_new(int) const noexcept;
    // By-value source facts for the generated scalar CURRENT/SELECTED path.
    // The delivery record is meaningful during an evaluator callback; the
    // read binding resolves the current chart/requested body on every use.
    // A qualifying runtime read without a bound caller key stays invalid /
    // BaseCarry; a matching timestamp cannot grant Selected.
    PineRequestDelivery current_request_delivery(int sec_id) const noexcept;
    PineRequestReadBinding current_request_read(int sec_id) const noexcept;
    PineRequestDelivery current_request_delivery(
        const PineRuntimeSecurityCursor&) const noexcept;
    PineRequestReadBinding current_request_read(
        const PineRuntimeSecurityCursor&) const noexcept;
    // `count` is the request's own calc_bars_count (limit_security_bars).
    PineRuntimeSecurityCursor make_runtime_security_cursor(
        const std::string& timeframe, bool lookahead, bool gaps, bool lower_array,
        bool heikinashi = false, double count = 0) const;
    // The same for a request that names its symbol only during the run. The
    // chart's own symbol, also as an empty text, is the call above. Any other
    // text reads the bars installed for that symbol, and a chart bar shows what
    // a registered request of that symbol shows on it. Without such bars the
    // run stops where the request is first read, not here. For an array the
    // cursor hands the bars before the chart bar over as incomplete: they move
    // the expression's history on and are no elements.
    PineRuntimeSecurityCursor make_runtime_security_cursor(
        const std::string& symbol, const std::string& timeframe, bool lookahead, bool gaps,
        bool lower_array, bool heikinashi = false, bool ignore_invalid_symbol = false,
        double count = 0) const;
    // Two quoted texts would reach the first call: a quoted text turns into a
    // bool sooner than into a string.
    PineRuntimeSecurityCursor make_runtime_security_cursor(
        const std::string& symbol, const char* timeframe, bool lookahead, bool gaps,
        bool lower_array, bool heikinashi = false, bool ignore_invalid_symbol = false,
        double count = 0) const {
        return make_runtime_security_cursor(symbol, std::string(timeframe), lookahead, gaps,
                                            lower_array, heikinashi, ignore_invalid_symbol, count);
    }
    // The cursor of a request in a live run that is saved, and the same cursor made anew where
    // the state is loaded. Nobody asks for the request then, so all that the cursor has from
    // the bar that asked first comes from the file.
    void save_runtime_security_cursor(save::Writer&, const PineRuntimeSecurityCursor&) const;
    PineRuntimeSecurityCursor load_runtime_security_cursor(save::Reader&) const;
    std::uint64_t runtime_security_frontier() const;
    std::string runtime_security_timeframe(const std::string& selected) const;
    // Whether an array request can have this timeframe: it is no larger than that of the bar
    // that asks, or than the chart's before the run. A text that is none stops the run. A
    // script that wants na for a larger one asks here and makes no request then.
    bool lower_timeframe_fits(const std::string& timeframe) const;
    int last_bar_dual_entry_path() const;
    double live_position_size() const override;
    NativePhysicalPosition physical_position() const;
    int pending_order_count() const;
    int probe_fill_qty(int index, double fill_price, double* qty,
                       int* close_only, int* partition) const;
    int pending_order_level_resolved(int index) const;
    int pending_order_effective_levels(int index, double* stop, double* limit,
                                       double* trail_activation) const;
    const PendingIntentView& pending_intent_view() const noexcept;
    // Generated constructors call this. It does nothing: every script's run has its
    // limits and the order of its fills without it.
    void attach_pine_execution_adapter() {}
    // The report-only terminal quote has three
    // writers, and none stores once a selected-window run has sealed
    // (selected_window.h; the fence of query_refusal.hpp): set_syminfo_metadata,
    // for the two reserved keys report_terminal_quote_time_ms and
    // report_terminal_quote_close, and clear_report_terminal_quote throw
    // pineforge::SelectedWindowQueryAfterSeal before any store, and
    // set_report_terminal_quote returns false. The C export
    // strategy_set_syminfo_metadata is void and swallows the throw, so its
    // refusal is read through strategy_state_query_status_v1. The refusal latches
    // no run failure and leaves the error, the status, the first cause and the
    // captured report alone. A preset before the first admitted begin, and every
    // handle without selected-window provenance, keep their original behaviour.
    void set_syminfo_metadata(const std::string&, double) override;
    bool set_report_terminal_quote(std::int64_t time_ms, double close);
    void clear_report_terminal_quote();
    bool report_terminal_quote_applied(const ReportC&) const;
    // TradingView's session calendar for the chart's symbol:
    // per session day, its open and its close, ascending, each day opening
    // before it closes and no later than the next opens. Where it holds a
    // chart bar, the bar after it is the calendar's -- the next slot of an
    // intraday chart's timeframe in the day, else the next day's open; a 1D
    // chart's next day -- for time() / time_close() reading a later bar, as
    // TradingView reads them; everywhere else (a W, M or multi-day chart's own
    // bars among them), and with no calendar (the default), the feed's own bars
    // answer, with one slot more: a session slot between two feed bars of one
    // session day, or any that they lack where the run lists its days off. False, and nothing
    // installed, for sessions out of order; an empty list removes the calendar. The C ABI carries
    // it as syminfo metadata ("symbol_calendar_*", set_syminfo_metadata), installed at run begin.
    // For session.islastbar / islastbar_regular its close ends the regular day,
    // ahead of the recurring hours. A session correction goes before both.
    bool set_symbol_calendar(SessionDates sessions);
    const SessionDates& symbol_calendar() const noexcept {
        static const internal::TradingSessions empty;
        const auto* days = trading_dates();
        return days ? *days : empty;
    }
    bool set_aux_security_feed(const Bar* bars, int n,
                               const std::string& input_tf) override;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    bool set_aux_security_feed_borrowed(const Bar* bars, int n,
                                        const std::string& input_tf) override;
    bool set_aux_security_finer_feed(const Bar* bars, int n,
                                     const std::string& input_tf) override;
#endif
    // The request-data doors (pineforge.h strategy_set_symbol_feed and its
    // siblings); see BacktestEngine for the contract.
    bool set_symbol_feed(const std::string& key, const std::string& timeframe,
                         const Bar* bars, const int64_t* close_ms, int n) override; bool set_symbol_feed_borrowed(const std::string& key, const std::string& timeframe, const Bar* bars, const int64_t* close_ms, int n) override;
    bool set_symbol_feed_column(const std::string& key, const std::string& timeframe,
                                const std::string& name, const double* values,
                                int n) override;
    bool set_symbol_facts(const std::string& key, const std::string& field,
                          const std::string& value) override; bool set_host_symbol_string(const std::string& key, const std::string& value) override;  // the chart's "pro_name"
    bool set_recorded_series(const std::string& key, const int64_t* chart_open_ms,
                             const double* values, int n) override;
    // The raw-array setter still copies before returning. This overload
    // selects optional resident bytes for that tape, including page tags,
    // in preference to the run policy. The four-argument overload follows
    // the run policy.
    bool set_recorded_series(const std::string& key, const int64_t* chart_open_ms,
                             const double* values, int n, std::size_t cache_capacity_bytes);
    // The provider is a retained immutable snapshot with copy-out random
    // reads. A miss reads the provider even with zero resident bytes.
    // Omitting capacity follows the run policy; an explicit value overrides it.
    bool set_recorded_series_reader(
        const std::string& key, std::shared_ptr<const FeedReader<RecordedSeriesRow>> reader);
    bool set_recorded_series_reader(
        const std::string& key, std::shared_ptr<const FeedReader<RecordedSeriesRow>> reader,
        std::size_t cache_capacity_bytes);
    // The host knows the storage behind an opaque reader. Include its
    // exclusive resident bytes in the live charge, separate from page bytes.
    bool set_recorded_series_reader_with_bytes(
        const std::string& key, std::shared_ptr<const FeedReader<RecordedSeriesRow>> reader,
        std::uint64_t reader_bytes, std::optional<std::size_t> cache_capacity_bytes = std::nullopt);
    // The chart's own bars, for a run whose input is finer than the chart
    // (pineforge.h strategy_set_chart_bars).
    bool set_chart_bars(const Bar* bars, int n) override;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    bool source_aux_security_feed_enabled() const override;
    void source_aux_security_input_view(const Bar*&, int&) const override;
#endif
    int observe_last_bar_dual_entry_path_v1() const override;
    int observe_pending_count_v1() const override;
    int observe_pending_copy_v1(int, pf_pending_order_v1_t*) const override;
    int observe_probe_fill_qty(int, double, double*, int*, int*) const override;
    int observe_pending_level_resolved(int) const override;
    int observe_pending_effective_levels(int, double*, double*, double*) const override;
    double observe_trail_best_price_v1() const override;

    // Adapter projections that only test fixtures read.
    // They are read-only and never participate in execution or matching.
    enum class FixtureIntentKind { MARKET, EXIT, ENTRY, RAW_ORDER };
    struct FixtureIntentRow {
        std::string id;
        FixtureIntentKind type = FixtureIntentKind::MARKET;
        double default_stop_sizing_price = std::numeric_limits<double>::quiet_NaN();
        double frozen_market_transaction_units = std::numeric_limits<double>::quiet_NaN();
        // These are immutable adapter placement facts, exposed only to test
        // facades which formerly read the retired source PendingOrder owner.
        std::string from_entry;
        bool is_long = true;
        double qty = std::numeric_limits<double>::quiet_NaN();
        double qty_percent = std::numeric_limits<double>::quiet_NaN();
        std::int64_t created_bar = -1;
        std::int64_t created_seq = 0;
        std::uint64_t incarnation = 0;
        bool over_pyramiding_cap_at_placement = false;
        std::int64_t paired_flat_market_peer_seq = 0;
        double paired_flat_market_transaction_qty = std::numeric_limits<double>::quiet_NaN();
        // Units a cash or equity default bought at the call, for every order.
        double frozen_default_qty = std::numeric_limits<double>::quiet_NaN();
        double default_stop_placement_equity = std::numeric_limits<double>::quiet_NaN();
        double default_stop_placement_signal_close = std::numeric_limits<double>::quiet_NaN();
        double affordability_placement_equity = std::numeric_limits<double>::quiet_NaN();
    };

public:
    // Raw level from the account that decides this run's margin calls.
    std::optional<double> native_liquidation_price() const;

    // When the live tail is enabled, treat the final bar
    // as still forming and skip the range-end row until the flag is cleared.
    // In a chart callback barstate.islast tests bar_index == last_bar_index.
    // Pine adds bar_index_offset to horizon_bars - 1 for a positive horizon,
    // or to the expected last script index otherwise. A positive horizon also
    // fixes last_bar_time_ at the horizon. The session last-bar flags do not
    // read this setting: no bar comes after the forming bar, so it has one only
    // where it ends its session, by the end in a list or by the usual hours.
    // On an extended chart session.islastbar is on the bar that reaches the end
    // of the late trading instead.
    //
    // The source-runtime extraction: this and probe tail suppression used to be BacktestEngine
    // state. Both are the live runner's probe / settle protocol expressed in
    // Pine language state (barstate, session flags, the range-end row), so
    // they belong to the host that implements that protocol; the frozen C
    // setters reach them through the kernel's virtual seams.
    bool set_realtime_tail(bool on, int horizon_bars) override;
    bool realtime_tail() const { return realtime_tail_; }

    // Skip the last bar's close calculation. The link still plays the bar
    // and the scheduler publishes its history, fill calculations and report
    // point. This setting is independent of set_realtime_tail.
    bool set_probe_suppress_tail_logic(bool on) override;
    bool probe_suppress_tail_logic() const { return probe_suppress_tail_logic_; }

    // A fixture that reads the whole native event journal asks for full
    // retention before the run.
    void fixture_retain_all_events();
    const HistoryTickRows& history_tick_coverage() const noexcept {
        return adapter_.history_tick_coverage();
    }

protected:
    struct BorrowedFeedSlot;
    // The link calls this observer once the execution's rows are complete.
    // It observes; it does not admit, price or seal anything.
    virtual void on_native_applied_event(const native_order::ExecutionAppliedEvent&,
                                         const NativeDecisionContext&) {}
    // A new batch run (including stream_begin's historical warmup) starts a
    // fresh script lifecycle. Called once after broker reset, before any
    // requested/chart computation or per-bar checkpoint. Generated subclasses
    // reset their own persistent state here, then optionally prepare the
    // current run's static TA cache. Config/inputs/feeds belong to the engine
    // and survive. Streaming ticks and fill recalculations never call this.
    virtual void prepare_script_run(const Bar*, int, bool) {}
    // What a script keeps from bar to bar, set aside and put back where a bar
    // is calculated more than once: behind a fill, at every tick of the
    // history or at a live trade. Snapshot comes ahead of the first
    // calculation of a bar before its close, with the requested values of
    // that bar in place already, and on a live bar ahead of each such one.
    // Restore comes behind every calculation before the close; its orders and
    // their fills stay. The calculation at the close is the last of its bar.
    // Neither call comes for it, so a bar without any other copies nothing.
    // Commit comes at the end of each historical bar of a run that calculates
    // behind fills or at every tick: nobody goes back to that bar's opening
    // any more, and the copy can go. A script without these hooks keeps what
    // a calculation before the close has written.
    virtual void snapshot_script_state() {}
    virtual void restore_script_state() {}
    virtual void commit_script_state() {}
    // Narrow test-facade configuration slots keep the frozen oracle bodies
    // unchanged while routing their setup through the source configuration
    // projected at the native begin boundary.
    PineStrategyConfig& fixture_configuration() noexcept { return config_; }
    const PineStrategyConfig& fixture_configuration() const noexcept { return config_; }
#ifdef PINEFORGE_VALUE_INVALID_SIZING_MARGIN_FIXTURES
    // Stateless test injection at the derived sizing tuple, inside a real
    // source callback. Absent from normal builds; no layout or kernel seam.
    double fixture_default_sizing_units(const PineSizingSnapshot& sizing) const {
        return adapter_.default_sizing_units(sizing);
    }
#endif
    BarTime fixture_chart_time(std::int64_t timestamp_ms) const;
    std::uint64_t fixture_applied_receipt_count() const;
    class FixtureQtyTypeSlot {
    public:
        explicit FixtureQtyTypeSlot(PineStrategyHost& host) noexcept : host_(host) {}
        FixtureQtyTypeSlot& operator=(QtyType value) noexcept {
            host_.config_.default_qty_type = static_cast<int>(value);
            return *this;
        }
        operator QtyType() const noexcept {
            return static_cast<QtyType>(host_.config_.default_qty_type);
        }
    private:
        PineStrategyHost& host_;
    };
    FixtureQtyTypeSlot fixture_default_qty_type_slot() noexcept {
        return FixtureQtyTypeSlot(*this);
    }
    class FixtureCommissionTypeSlot {
    public:
        explicit FixtureCommissionTypeSlot(PineStrategyHost& host) noexcept : host_(host) {}
        FixtureCommissionTypeSlot& operator=(CommissionType value) noexcept {
            host_.config_.commission_type = static_cast<int>(value);
            return *this;
        }
        operator CommissionType() const noexcept {
            return static_cast<CommissionType>(host_.config_.commission_type);
        }
    private:
        PineStrategyHost& host_;
    };
    FixtureCommissionTypeSlot fixture_commission_type_slot() noexcept {
        return FixtureCommissionTypeSlot(*this);
    }
    class FixtureRiskDirectionSlot {
    public:
        explicit FixtureRiskDirectionSlot(PineStrategyHost& host) noexcept : host_(host) {}
        FixtureRiskDirectionSlot& operator=(int value) noexcept {
            host_.adapter_.set_risk_direction(value);
            return *this;
        }
    private:
        PineStrategyHost& host_;
    };
    FixtureRiskDirectionSlot fixture_risk_direction_slot() noexcept {
        return FixtureRiskDirectionSlot(*this);
    }
    class SourceIdLedgerView {
    public:
        struct value_type { double second = 0.0; };
        class const_iterator {
        public:
            const value_type* operator->() const noexcept { return &value_; }
            bool operator==(const const_iterator& other) const noexcept {
                return present_ == other.present_;
            }
            bool operator!=(const const_iterator& other) const noexcept {
                return !(*this == other);
            }
        private:
            friend class SourceIdLedgerView;
            bool present_ = false;
            value_type value_{};
        };
        const_iterator find(const std::string& id) const noexcept {
            const double units = host_ ? host_->adapter_.source_unclosed_qty_for(id) : 0.0;
            const_iterator result;
            result.present_ = units > 0.0;
            result.value_.second = units;
            return result;
        }
        const_iterator end() const noexcept { return {}; }
    private:
        friend class PineStrategyHost;
        explicit SourceIdLedgerView(const PineStrategyHost* host) noexcept : host_(host) {}
        const PineStrategyHost* host_ = nullptr;
    };
    SourceIdLedgerView source_id_ledger_view() const noexcept {
        return SourceIdLedgerView(this);
    }
    // strategy.netprofit and, through current_equity(), strategy.equity and
    // the netprofit/openprofit percentages. TradingView charges an entry's
    // commission when the entry fills: what the open lots have paid counts
    // among the losses, until each trade takes its share into its own result.
    // strategy.openprofit (open_profit) stays gross of those fees
    // (tests/fixtures/open_entry_fee_charged). The engine's own accessors
    // keep the closed trades' figures.
    double net_profit() const { return closed_profit_sums().net(open_entry_fees_paid()); }
    double current_equity() const { return initial_capital_ + net_profit(); }
    // strategy.grossloss is an amount and holds those fees as well.
    double gross_loss() const { return open_entry_fees_paid() - closed_profit_sums().losses; }
    double grossloss_percent() const {
        return (initial_capital_ > 0.0) ? (gross_loss() / initial_capital_) * 100.0 : 0.0;
    }
    // Issue 1189: the script and its report use the declared tick at every
    // price. Keep the bands available for metadata queries and the state hash.
    double price_tick_at(double) const { return syminfo_.mintick; }
    // math.round_to_mintick. Whole units come off the price first, only the rest is divided by the
    // tick, and up to 1e-10 of a tick short of a half counts as the half, which goes away from
    // zero: 2.005 goes to 2.01, though 2.005 / 0.01 is a last bit below 200.5.
    double round_to_mintick(double price) const {
        const double tick = price_tick_at(price);
        if (!std::isfinite(price) || !(tick > 0.0) || tick == std::floor(tick)) return bar_fill_price(price);
        const double size = std::abs(price), per_block = std::max(1.0, std::floor(1.0 / tick + 0.5));
        const double blocks = std::floor(size / (per_block * tick));
        const double rest = (size - blocks * (per_block * tick)) / tick, whole = std::floor(rest);
        const double ticks = blocks * per_block + whole + (rest - whole >= 0.5 - 1e-10 ? 1.0 : 0.0);
        return (std::copysign(ticks, price) + 0.0) * tick; // no minus sign on a zero
    }
    double bar_fill_price(double price) const { // at once, a half away from zero
        return order_action::nearest_tick(price, price_tick_at(price), 0, price_tick_at(price)).mark;
    }
    double tick_grid_price(double price) const {
        return internal::nearest_grid_price(price, price_tick_at(price));
    }
    // strategy.openprofit and the open part of strategy.equity, as generated
    // code reads them (open_profit(current_bar_.close)). TradingView marks the
    // open position at the tick-built close floor(close / mintick + 0.5) *
    // mintick, not at an off-grid close: NYSE:US_EQ_B 15m closes on half cents
    // (synthetic 35.035 marks 35.03, 25.005 marks 25.01;
    // tests/fixtures/explicit_qty_floor). An on-grid close is read as it is.
    // A close within 1e-9 of a tick (relative to the tick count) counts as
    // on the grid. The grid uses the symbol's declared tick. On the tick of
    // zero nothing of what is open counts, recorded for strategy.equity; the
    // fees that the open lots have paid are still taken off it.
    double open_profit(double current_price) const {
        const double mark = script_mark_price(current_price);
        return mark == 0 ? 0.0 : BacktestEngine::open_profit(mark);
    }
    // The price open_profit marks the position at: `price` itself, or its
    // tick when it lies off the mintick grid.
    double script_mark_price(double price) const;
    // Initial capital plus the closed trades' net profit: current_equity()
    // before the open lots' paid entry fees are charged.
    double closed_trade_equity() const { return BacktestEngine::current_equity(); }
    double avg_trade() const;
    double avg_winning_trade() const;
    double avg_losing_trade() const;
    double avg_trade_percent() const;
    double avg_winning_trade_percent() const;
    double avg_losing_trade_percent() const;
    // The broker keeps its feed indices; scripts read indices from the chart origin.
    int open_trade_entry_bar_index(int idx) const {
        const auto* lot = open_sample(idx);
        return lot ? lot->entry_bar_index - scheduler_.chart_prefix_bars() : na<int>();
    }
    int closed_trade_entry_bar_index(int idx) const {
        const int index = closed_number<&ClosedNumbers::entry_bar_index>(idx, na<int>());
        return is_na(index) ? index : index - scheduler_.chart_prefix_bars();
    }
    int closed_trade_exit_bar_index(int idx) const {
        const int index = closed_number<&ClosedNumbers::exit_bar_index>(idx, na<int>());
        return is_na(index) ? index : index - scheduler_.chart_prefix_bars();
    }
    // Scripts read the fill bar's open. Report rows keep the execution time.
    std::int64_t open_trade_entry_time(int idx) const;
    std::int64_t closed_trade_entry_time(int idx) const {
        return closed_trade_at_hand(idx) && fills_open_their_bars() ? closed_numbers_at_hand(idx).entry_time
                                                                    : closed_entry_bar_time(idx);
    }
    std::int64_t closed_trade_exit_time(int idx) const {
        return closed_trade_at_hand(idx) && fills_open_their_bars() ? closed_numbers_at_hand(idx).exit_time
                                                                    : closed_exit_bar_time(idx);
    }
    // The texts of the trades, lent (lent_text.hpp). A script that only looks at one, compares it or
    // searches it makes no text anew. An index without a trade has the empty text.
    LentText closed_trade_entry_id_text(int idx) const { return closed_text(idx, ClosedText::EntryId); }
    LentText closed_trade_entry_comment_text(int idx) const {
        // Without a comment an entry shows its name.
        std::string_view text;
        if (closed_text_at_hand(idx, ClosedText::EntryComment, text) && !text.empty()) return LentText(text);
        return lend_closed_text(idx, ClosedText::EntryComment);
    }
    LentText closed_trade_exit_id_text(int idx) const { return closed_text(idx, ClosedText::ExitId); }
    LentText closed_trade_exit_comment_text(int idx) const { return closed_text(idx, ClosedText::ExitComment); }
    LentText open_trade_entry_id_text(int idx) const {
        const auto* lot = open_text_lot(idx);
        return lot ? LentText(lot->entry_id) : LentText();
    }
    LentText open_trade_entry_comment_text(int idx) const;
    LentText position_entry_name_text() const {
        const auto& lots = pyramid_entries_.raw();
        return position_side_ == PositionSide::FLAT || lots.empty() ? LentText() : LentText(lots.back().entry_id);
    }
    // The same as texts of their own, for programs that were made with an earlier version.
    std::string open_trade_entry_id(int idx) const;
    std::string open_trade_entry_comment(int idx) const;
    std::string closed_trade_entry_id(int idx) const;
    std::string closed_trade_entry_comment(int idx) const;
    std::string closed_trade_exit_comment(int idx) const;
    bool closed_trade_entry_id_equals(int idx, std::string_view rhs) const;
    bool closed_trade_entry_comment_equals(int idx, std::string_view rhs) const;
    bool closed_trade_exit_comment_equals(int idx, std::string_view rhs) const;
    // Scripts read the display text for a targeted close. The ledger keeps its raw id.
    std::string closed_trade_exit_id(int idx) const;
    bool closed_trade_exit_id_equals(int idx, std::string_view rhs) const;
    double open_entry_fees_paid() const { return paid_entry_fees(); }
    double signed_position_size() const;
    const Series<double>& source_series(const std::string&) const;
    const Series<double>& source_input_series(const std::string& key,
                                              const Series<double>& fallback) const;
    // Generated input.source() calls retain this established surface spelling.
    const Series<double>& get_input_source(const std::string& key,
                                           const Series<double>& fallback) const {
        return source_input_series(key, fallback);
    }
    // strategy.margin_liquidation_price rounds down to a tick for longs and up for shorts.
    double margin_liquidation_price() const;
    void fixture_publish_source_series(const Bar& bar, bool new_history_slot) {
        scheduler_.fixture_publish_source_series(bar, new_history_slot);
    }
    int64_t time_close() const;  // of the bar being read, a request's or the chart's
    int64_t chart_time_close() const;  // the chart bar's own (pine_strategy_host.cpp)
    int64_t chart_time_close(int64_t stamp) const;  // the same for any chart bar, by its stamp
    // The close of the chart bar stamped `stamp`, by which the run goes. chart_time_close starts from it.
    int64_t chart_bar_close_ms(int64_t stamp) const;
    // Pine v6 time() / time_close() reading another bar: bars_back and
    // timeframe_bars_back (pine_strategy_host.cpp). From the chart bar opening
    // at `bar_open_ms` (the current one), `bars_back` chart bars back -- na
    // before the first -- or, when negative, forward; then the `tf` bar (on
    // `session` / `tz`, as time() reads them) holding that chart bar, stepped
    // `timeframe_bars_back` of its own bars: back when positive, forward when
    // negative. Returns its open, or its close with `close`.
    int64_t pine_time_offset(int64_t bar_open_ms, int bars_back, const std::string& tf,
                             const std::string& session, const std::string& tz,
                             int timeframe_bars_back, bool close) const;
    // The symbol calendar's session day holding `ms` (open <= ms < close), or
    // null: no calendar, or an instant outside its days.
    const std::pair<std::int64_t, std::int64_t>* symbol_calendar_day(std::int64_t ms) const;
    // The first chart bar the symbol calendar opens at or after `at` -- a
    // slot of the chart's timeframe from its day's open, or the day's open on
    // a D/W/M chart -- or na outside the calendar's span.
    std::int64_t symbol_calendar_open_from(std::int64_t at) const;
    // The last chart bar the symbol calendar opens before `before`, or na
    // outside the calendar's span.
    std::int64_t symbol_calendar_open_before(std::int64_t before) const;
    // The timeframe of the bar being read: the requested one while a request's
    // expression runs, whichever symbol it asks for, else the chart's. It
    // determines whether the session spans whole days.
    const std::string& session_timeframe() const;
    bool pine_session_ismarket(const std::string& session,
                               const std::string& timezone,
                               std::int64_t bar_ms) const {
        if (session.empty()) require_session_hours();
        if (const auto own = words_at(session, timezone, bar_ms)) return own->market;
        return pineforge::pine_session_ismarket(session, timezone, bar_ms, session_timeframe());
    }
    bool pine_session_ispremarket(const std::string& session,
                                  const std::string& timezone,
                                  std::int64_t bar_ms) const {
        if (session.empty()) require_session_hours();
        if (const auto own = words_at(session, timezone, bar_ms)) return own->early;
        return session_in_premarket(session, timezone, bar_ms, session_timeframe(), syminfo_.extended_hours);
    }
    bool pine_session_ispostmarket(const std::string& session,
                                   const std::string& timezone,
                                   std::int64_t bar_ms) const {
        if (session.empty()) require_session_hours();
        if (const auto own = words_at(session, timezone, bar_ms)) return own->late;
        return session_in_postmarket(session, timezone, bar_ms, session_timeframe(), syminfo_.extended_hours);
    }
    const std::vector<FixtureIntentRow>& source_pending_view() const;
    // request.security registration, as generated configure_security_evaluators()
    // spells it. The kernel registers the aggregating evaluator; Pine's
    // publication semantics for the site (barmerge.lookahead, barmerge.gaps,
    // ticker.heikinashi, the lower-timeframe emulation a finer request
    // selects) are this host's, recorded for the sec_id it just registered.
    void register_security_eval(int sec_id, const std::string& requested_tf,
                                const std::string& input_tf, bool lookahead_on,
                                bool gaps_on = false, bool heikinashi = false);
    // Generated code marks each timeframe choice immediately after registration.
    void mark_security_series_selected(int sec_id);
    // calc_bars_count, given right after the registration: the request reads only the last
    // `count` bars of its series, the one that forms on the last chart bar among them. In a run
    // with a stated end (series_end_ms) they are the last ones that open before it. The
    // first of them is bar 0 of its expression. Before it a value is na and an array empty.
    // Requests of one symbol and timeframe read the same bars: as many as the largest count
    // asks for, and all of them where one request gives no count. A count that is missing or
    // below 1 asks for all. A request that isn't registered, for want of data, is left alone.
    // A request.security of the chart's own bars reads those that the script runs on (last_chart_bars).
    void limit_security_bars(int sec_id, double count);
    // Two other spellings of the same registration, for generated code that still
    // has them. The arguments of the script's call alone say how a request is read.
    void register_security_eval(int sec_id, const std::string& requested_tf,
                                const std::string& input_tf, bool lookahead_on, bool gaps_on,
                                bool heikinashi, bool historical_lookahead_projection);
    void register_security_chart_eval(int sec_id, const std::string& requested_tf,
                                      const std::string& input_tf, bool lookahead_on,
                                      bool gaps_on, bool heikinashi);
    // request.security of ANOTHER symbol: `symbol` is the
    // run-time string the script passes. The site reads the feed installed
    // for (symbol, requested_tf): its
    // expression runs on each admitted feed bar, in order -- history offsets
    // and TA state over the context's own bars, bar_index the context's,
    // time_close the bar's own close, syminfo.* the symbol's facts -- and the
    // chart bar reads the last bar that it shows
    // (lookahead_on: open by the chart bar's open; otherwise closed by its
    // close). gaps_on reads na on a chart bar that received no new bar. A
    // symbol whose facts say it is invalid reads na with
    // ignore_invalid_symbol, and fails the run closed without it; so does a
    // site whose feed was not installed, naming the symbol and timeframe.
    void register_security_eval(int sec_id, const std::string& symbol,
                                const std::string& requested_tf, const std::string& input_tf,
                                bool lookahead_on, bool gaps_on = false,
                                bool ignore_invalid_symbol = false);
    // A string literal where input_tf stands, in five or six arguments, would
    // bind the same-symbol overload above (a pointer converts to bool ahead of
    // std::string) and read the symbol as its timeframe; it does not compile.
    void register_security_eval(int sec_id, const std::string& symbol,
                                const std::string& requested_tf, const char* input_tf,
                                bool lookahead_on, bool gaps_on = false) = delete;
    // With all seven foreign arguments a literal input_tf was valid before the site option.
    void register_security_eval(int sec_id, const std::string& symbol,
                                const std::string& requested_tf, const char* input_tf,
                                bool lookahead_on, bool gaps_on, bool ignore_invalid_symbol);
    // The named column (strategy_set_symbol_feed_column) of the context bar a
    // foreign site is evaluating, or last evaluated; NaN when the site, the
    // column or the bar is unknown. Generated payload code reads it.
    double security_column_value(int sec_id, const std::string& name) const;
    // The recorded request series `key` on the current chart bar: the value
    // recorded for the bar that opened at current_bar_.timestamp, NaN where
    // the tape has no row. A key nobody installed fails the read closed,
    // naming it.
    double recorded_series_value(const std::string& key) const;
    // An array of the chart's own timeframe has one element, the chart bar itself.
    void register_security_lower_tf_eval(int sec_id, const std::string& requested_tf,
                                         const std::string& input_tf);
    // A named feed supplies its own bars inside each chart bar. Ignoring an
    // invalid symbol gives the same empty array as an interval without bars.
    void register_security_lower_tf_eval(int sec_id, const std::string& symbol,
                                         const std::string& requested_tf,
                                         const std::string& input_tf,
                                         bool ignore_invalid_symbol = false);
    // Sub-bar index (0-based) of the current ``request.security_lower_tf``
    // evaluation within the current chart bar. Used to clear the vector at
    // sub-bar 0 and push one element per sub-bar after.
    int security_lower_tf_sub_bar_index(int sec_id) const;
    // TradingView's request.security / request.security_lower_tf timeframe
    // rules for the registered sites against the run's evaluator input
    // timeframe: the diagnostics a script author reads, the input feed
    // each array site selects, and the publication gates a
    // finer-than-chart site runs under.
    void validate_security_timeframes(const std::string& input_tf);
    void source_stream_entry_comment(const PyramidEntry&, std::string&) const override;
    Trade presented_closed_trade(std::size_t index) const override;
    void visit_presented_closed_text(std::size_t index, report::TradeTextV1 field,
            const std::function<void(std::string_view)>& emit, std::size_t window) const;
    // Borrow the host until the reader has emitted the settled row.
    Trade prepare_sink_trade(std::size_t index, report_sink::TradeFieldReader& fields) const;
    // A setting that comes during a run waits for its end, or its setter answers false. The
    // run goes on either way.
    void guard_native_mutation(const char*) override {}
    SuppliedRates supplied_rates() noexcept override {
        if (!unused_rates_) return NativeStrategyHost::supplied_rates();
        auto& [scalar, curve] = *unused_rates_;
        return {scalar, curve.effective_from_ms, curve.account_per_quote};
    }
    // Issue precedes any cancellation or price refusal. The account is in the middle of its step, so native
    // orders are refused here. on_native_margin_call comes behind the sale and takes them.
    virtual void margin_call_issued(std::uint64_t /*number*/) {}
    // The adapter's durable state rides the kernel's generic host seam.
    void hash_host_extension(BrokerStateHashSink&) const override;
    bool save_host_state(save::Writer&) const override;
    bool load_host_state(save::Reader&, const Bar* history, int n) override;
    // Makes a request that the script made while it ran anew, from what its save_state has
    // written. `request` is the template_id of its key. A script without such requests has none.
    virtual std::unique_ptr<RuntimeContextEvaluator> load_runtime_request(std::uint64_t request, save::Reader&);
    // Deprecated spelling, kept forwarding so a caller written against it
    // still reads this host's fold. final: the kernel folds
    // hash_host_extension, so an override of this name would never be folded.
    void hash_source_extension(BrokerStateHashSink& sink) const final {
        hash_host_extension(sink);
    }

private:
    friend class PineScheduler;
    friend class PineExecutionAdapter;
    std::optional<Bar> recorded_chart_bar(std::int64_t stamp) const;
    // The chart's own bar for the one that the run opens at `open`. It shows that
    // time: a range can leave out the bar's own stamp (merge_day_labels).
    std::optional<Bar> own_chart_bar(std::int64_t open) const;
    // The unit of the bars in calendar_input, where they are a day or longer.
    CalendarPeriod row_unit() const;
    // Where these bars are stamped, as at the close of their own day (internal::row_stamps). The second one asks
    // only for the chart's own bars, once a run.
    internal::RowStamps row_stamps() const;
    internal::RowStamps own_row_stamps() const;
    // The instant at which the week and the month of a bar are read. A bar that came as a day,
    // or as a longer one, has the ones of the session that its label stands for. Round the clock a closing print
    // has those of the day that ended (TradingCalendarScope::within_ended_day). `asked`: which of them.
    std::int64_t dated_instant(std::int64_t bar_ms, const std::string& tz, const std::string& session,
                               CalendarPeriod asked = CalendarPeriod::NONE) const;
    // The same for the day of a bar. The day that a daily bar stands for can open behind the bar's stamp, but not
    // ahead of it, unless the file stamps its bars where they end.
    std::int64_t day_instant(std::int64_t bar_ms, const std::string& tz, const std::string& session) const;
    // Where the bar at `stamp` is one of a file's weeks or months and opens another one than the hours say: the
    // opening by the hours of the one that it counts for (EarlyOpenings::own_periods). A bar that the run joins
    // can have a first date without a day on file, such as a Monday off that nobody told. Then this is the opening
    // of the day on file behind it, unless an `asked` week or month began ahead of that date and still holds it.
    std::optional<std::int64_t> own_period(std::int64_t stamp, CalendarPeriod asked = CalendarPeriod::NONE) const;
    // A requested week or month that the exchange's days make can begin behind days off that nobody told. The stamp
    // of its first day, that of the run's row, can lie on the evening ahead of them, and by the hours that is the
    // first day off. But the file names the day where it stamps it at midnight or at its close, and the week goes by
    // that date (native_feed_periods). Then this is an instant of the day. `bar_ms`: the opening of such a bar.
    std::optional<std::int64_t> date_on_file(std::int64_t bar_ms) const;
    // One of the two for a call of time() or time_close() that asks for a day or longer by the chart's own hours.
    std::optional<std::int64_t> own_period_asked(std::int64_t bar_ms, const std::string& timeframe,
                                                 const std::string& session, const std::string& sym_tz,
                                                 const std::string& sym_session) const;
    // The instant by which days are counted for such a bar. A day's bar that is stamped at the close of a day
    // counts for the session that opens next, although its own times are those of the day that ends there.
    std::int64_t counting_instant(std::int64_t bar_ms) const;
    // A chart counts its bars from the usual opening. Where the list of all trading days opens the date later,
    // inside this bar, the bar counts for that date and not for the day before it: from the listed opening on.
    // Any other bar has its own time. The second one asks only for a chart bar of a day or longer that the run
    // joins from shorter ones: a bar that came as a day tells its opening by its stamp.
    std::int64_t listed_opening_in(std::int64_t bar_ms) const;
    std::int64_t joined_day_instant(std::int64_t bar_ms) const;
    // The exchange's own daily bar at `bar_ms` can be that of a date which the hours leave out, as a Saturday
    // that trades to make up for a day off. With a night ahead of the day its stamp is Friday's evening, which
    // the hours count for Monday. The time of the next bar tells, since that one opens before the hours end
    // this one, or with Monday off a stamp at midnight, which is only a date, and one by day in a file whose days
    // end at their stamps. Then the night and the day part of that date. Nothing without a next bar, as at the end
    // of the file and live, where the hours decide, nor where a list of the run names the date and says it already.
    // `on_file`: a bar of the exchange's daily file beside a chart of shorter rows.
    std::optional<native_calendar::NativeSessionDay> left_out_day(
        std::int64_t bar_ms, std::optional<std::int64_t> next_ms = std::nullopt, bool on_file = false) const;
    // Such dates among these daily bars, with the usual hours, as if the run had listed them. What it says of a
    // date itself comes first. `rows`: those of the run, where the bars are those of the exchange's file beside them.
    // One of these shows the date, too, by day or as the row of a whole day: a file can stamp each bar on the day
    // before, Monday's on the Sunday. Without them the bars are those of the chart. There a date in front of one that
    // has a bar, too, isn't among these, since it counts for that one.
    SessionCorrections left_out_dates(PineScheduler::InputView days, const PineScheduler::InputView* rows) const;
    // The evening with which the day of the bar at `bar_ms` opens, if the one before it is of such a date.
    std::optional<std::int64_t> evening_behind_left_out(std::int64_t bar_ms) const;
    // A chart bar that shorter rows make can show the earlier stamp of a file, even one at which the day
    // before ends. It counts from its own opening. Any other instant is itself.
    std::int64_t joined_opening(std::int64_t stamp) const;
    // timeframe_time_close() with the symbol's hours. Where the exchange's daily file ends inside a week or a
    // month, a chart of days doesn't read its end from later rows.
    std::int64_t close_beside_file(std::int64_t bar_ms, const std::string& tf, const std::string& session,
                                   const std::string& tz, const std::string& chart) const;
    // Where `count` weeks or months that end at `end` by the hours close with a later date that has a row and that
    // the hours leave out, such as a Saturday.
    std::int64_t close_with_left_out_dates(std::int64_t end, CalendarPeriod unit, int count) const;
    // Whether `ms` opens the running request's own bar of several days, at a time that trades. Such a
    // bar counts with the day that trades there, whatever date its stamp names.
    bool opens_counted_request(std::int64_t ms, const std::string& tf) const;
    friend class PendingIntentView;
    friend class OrderLink;
    friend class SessionWords;
    friend class PineRequestCallerScope;
    friend class PineRequestDeliveryScope;
    friend struct PineRuntimeSecurityCursor;
    friend struct PineOtherSymbolRequest;
    friend void PineSecurityEvalState::apply_heikin_ashi(Bar&, bool);
    friend struct ReportSinkEquityTestAccess;
    friend struct PineMemoryPlan;
    enum class SlotWrite : std::uint8_t { Append, Rewrite };

    struct RequestDeliveryFrame {
        int sec_id = -1;
        // Exact operational identity, never a wildcard static sec_id and never
        // folded as an address. The logical identity is body_caller.
        const PineRuntimeSecurityCursor* runtime_cursor = nullptr;
        PineRequestDelivery delivery{};
        std::uint64_t body_caller = 0;
        std::int64_t body_open_ms = std::numeric_limits<std::int64_t>::min();
        // The live index of the site already resolved by the synthesis loop.
        // Borrowed only for that batch's delivery scope.
        const int* synthesized_index = nullptr;
        // Static evaluator callbacks can open a slot after several inputs
        // or finish a slot that only ever saw one.
        SlotWrite slot_write = SlotWrite::Append;
        // The first row that the bar has this time and the one behind its last, where the hours
        // don't tell them (note_rows_of_calling_bar).
        static constexpr std::int64_t untold = std::numeric_limits<std::int64_t>::min();
        mutable std::int64_t rows_from_ms = untold, rows_until_ms = untold;
    };
    class DeliveryStack {
        struct Spill;
        std::shared_ptr<Spill> older_;
        std::vector<RequestDeliveryFrame> frames_;
        std::size_t depth_ = 0;
        RequestDeliveryFrame at(std::size_t) const noexcept;
    public:
        std::size_t size() const noexcept { return depth_; }
        bool empty() const noexcept { return !depth_; }
        std::size_t capacity() const noexcept { return frames_.capacity(); }
        RequestDeliveryFrame& back() noexcept { return frames_.back(); }
        const RequestDeliveryFrame& back() const noexcept { return frames_.back(); }
        void push(PineStrategyHost&, const RequestDeliveryFrame&);
        void pop_back() noexcept;
        void clear() noexcept;
        struct Reverse {
            const DeliveryStack* owner;
            std::size_t remaining;
            mutable RequestDeliveryFrame row{};
            const RequestDeliveryFrame* operator->() const noexcept {
                row = owner->at(remaining - 1);
                return &row;
            }
            Reverse& operator++() noexcept { --remaining; return *this; }
            bool operator!=(const Reverse& rhs) const noexcept { return remaining != rhs.remaining; }
        };
        Reverse rbegin() const noexcept { return {this, depth_}; }
        Reverse rend() const noexcept { return {this, 0}; }
    };
    // What a run gives a number to: an input (kind 1), a bar of another symbol's feed (3), a
    // request made at run time for the body that asks it (4), and the body of a request for one
    // of its own bars: of a registered one (5) or of one made at run time (6). `kind` and
    // `first` say whose turn it is, the rest says which one.
    struct RequestCallerKey {
        std::uint8_t kind = 0;
        std::int64_t first = 0;
        std::int64_t second = 0;
        std::int64_t third = 0;
        std::uint64_t occurrence = 0;
        bool operator==(const RequestCallerKey& other) const noexcept {
            return kind == other.kind && first == other.first && second == other.second
                && third == other.third && occurrence == other.occurrence;
        }
    };
    // A bar of the chart takes a number, too.
    struct RequestChartCaller {
        std::int64_t open_ms;
        std::uint64_t caller;
        int interval_index;
        int input_interval_index;
        std::int64_t close_ms;
    };
    // The numbers that the run can still ask for: the newest one of each place. A place takes
    // its turns one after the other and comes back only to the last one, as when a bar is
    // calculated again. So the next turn gets the row of the one before, and the table stays as
    // short in a long run as in a short one.
    class RequestCallerIds {
    public:
        struct Row {
            RequestCallerKey key;
            std::uint64_t caller = 0;
        };
        std::optional<std::uint64_t> find(const RequestCallerKey&) const noexcept;
        // The row of the key's place, whichever turn it holds. A new place gets one without a number.
        Row& row(const RequestCallerKey&);
        // A place that takes many turns at once looks for its row only with the first of them. The
        // row moves when another place is added or a run begins, and `turn` then says no.
        struct Place {
            std::size_t row = 0;
            std::uint64_t generation = 0;
        };
        Place place(const RequestCallerKey&) const noexcept;
        bool turn(const Place& place, std::int64_t second, std::uint64_t caller) noexcept {
            if (place.generation != generation_) return false;
            rows_[place.row].key.second = second;
            rows_[place.row].caller = caller;
            return true;
        }
        const std::vector<Row>& rows() const noexcept { return rows_; }
        void clear() noexcept {
            rows_.clear();
            ++generation_;
        }
        // The most bytes of a run with so many requests. Each has up to two places, and a list
        // that grows holds its old block beside one of twice the size.
        static constexpr std::uint64_t bytes(std::uint64_t requests) noexcept {
            return requests ? 3 * (2 * requests + 1) * sizeof(Row) : 0;
        }

    private:
        std::size_t position(const RequestCallerKey&) const noexcept;
        std::vector<Row> rows_; // by kind, then by `first`
        std::uint64_t generation_ = 1;
        std::size_t last_ = 0; // the row behind the front that was asked for last
    };
    // The chart bar at work, and the one that the next input opens before the script has run on
    // the bar at work. Nobody asks for one that lies further back (record_chart_caller).
    static constexpr std::size_t kept_chart_callers = 2;
    struct RequestParentBinding {
        std::uint64_t caller = 0;
        std::int64_t open_ms = std::numeric_limits<std::int64_t>::min();
        std::int64_t close_ms = 0;
        bool requested_body = false;
        // Borrowed only for the synchronous feed/read. It qualifies selection
        // against the actual parent without changing BASE's aggregation clock.
        const std::string* timeframe = nullptr;
    };

    void set_static_request_delivery(RequestDeliveryFrame&, int sec_id, const PineRequestDelivery&,
                                     std::int64_t body_open_ms);
    // In a live run the request's next bar asks for this one (requested_session_flags).
    void note_requested_bar(const RequestDeliveryFrame&);
    void push_request_delivery(const PineRuntimeSecurityCursor&,
                               const PineRequestDelivery&, std::int64_t body_open_ms);
    void pop_request_delivery() noexcept;
    void set_request_caller_scope(std::uint64_t caller,
                                  std::uint64_t chart_caller) noexcept;
    void reset_request_delivery_state() noexcept;
    void save_request_callers(save::Writer&) const;
    void load_request_callers(save::Reader&);
    void save_runtime_requests(save::Writer&) const;
    void load_runtime_requests(save::Reader&);
    static bool same_requested_bucket(const SecurityEvalState&, const Bar&);
    // While the scope lives, a request in the expression belongs to this request.
    void scope_inner_requests(std::optional<RuntimeCallerScope>&, const SecurityEvalState&,
                              const PineSecurityEvalState&, bool complete);
    // `shown_ms` is the bar's time as the expression sees it.
    void dispatch_requested_slot(SecurityEvalState&, const PineSecurityEvalState&, const Bar&,
                                 std::int64_t shown_ms);
    // Beside official bars that open with their sessions (open_native_feeds) the bars of a chart of
    // days or longer can carry other stamps, those that they came with. A requested bar of such a
    // length shows the stamp of the chart bar that opens with it (chart_stamp), and the requests
    // inside of it count from its opening (calling_open_ms). The exchange has no bars of several days,
    // so these show their opening (shown_time), unless they are the chart's own bars (carries_stamps).
    // So does a week or a month that goes on behind the exchange's last day (goes_on_behind_file).
    bool shows_chart_stamps(const std::string& timeframe) const;
    // Whether the bars of this timeframe are those of a day or longer that came in for the chart itself.
    bool has_rows_of(const std::string& timeframe) const;
    bool carries_stamps(const std::string& timeframe) const;
    std::int64_t chart_stamp(const std::string& timeframe, std::int64_t open) const;
    bool goes_on_behind_file(const std::string& timeframe, std::int64_t open) const;
    std::int64_t shown_time(const std::string& timeframe, std::int64_t open, std::int64_t stamp) const;
    std::int64_t opening_of_stamp(const std::string& timeframe, std::int64_t stamp) const;  // the way back
    // Where a chart bar opens that can be stamped ahead of that. The usual hours tell it, but not of a Saturday
    // that trades and comes first in a bar of several days: there its first row does.
    std::int64_t opening_behind_stamp(const native_calendar::NativeInterval& chart) const;
    std::int64_t calling_open_ms(const internal::RequestedBar& calling) const;
    // Where the trading day opens that the usual hours open at `open`. With a night ahead of the day they
    // put that of a Monday on Friday's evening, and a market can trade it on Sunday's. The first row from
    // `open` on that lies in the hours, on whatever date, shows it: one on file or the one at `row_ms`.
    std::int64_t opening_by_rows(std::int64_t open, std::optional<std::int64_t> row_ms = std::nullopt,
                                 bool read_by_script = false) const;
    // The same, or none where no row tells it.
    std::optional<std::int64_t> evening_on_file(std::int64_t open, std::optional<std::int64_t> row_ms,
                                                bool read_by_script) const;
    // The same as a script reads it. The exchange's own daily bar shows the evening, too, if it is stamped
    // where that opens. And where no row shows this night, the market's other Mondays tell on which evening
    // it trades. Another symbol's times stay. Worked out once for each opening.
    std::int64_t read_opening(std::int64_t open) const;
    // Whether the rows show that the market trades the nights of its Mondays on Friday's evening. None where
    // they have no Monday's night. `ms` lies in the week before the nearest one that is asked for.
    std::optional<bool> mondays_open_on_friday(std::int64_t ms) const;
    // The last row that the run knows, or the bar at work, if that is later.
    std::int64_t newest_row_ms() const;
    // The time of a requested bar as a script reads it.
    std::int64_t read_stamp(const std::string& timeframe, std::int64_t stamp) const;
    void dispatch_pine_request(SecurityEvalState&, const Bar&, bool publication,
                               std::int64_t requested_slot, bool actual_complete);
    std::uint64_t request_caller_id(const RequestCallerKey&);
    const RequestChartCaller* find_chart_caller(std::int64_t open_ms) const noexcept;
    RequestChartCaller& record_chart_caller(std::int64_t open_ms, int interval,
                                            int input, std::int64_t close_ms);
    std::uint64_t request_chart_caller_for(std::int64_t script_open_ms) const noexcept;
    std::uint64_t input_and_chart(int index, std::int64_t input_ms,
                                  std::int64_t open, std::int64_t end, int interval, bool tick);
    std::uint64_t request_input_caller(const NativeInputContext&);
    std::uint64_t request_input_caller(const NativeDecisionContext&);
    std::uint64_t request_body_caller(const NativeDecisionContext&);
    std::uint64_t request_foreign_caller(int sec_id, std::int64_t delivered);
    std::uint64_t request_runtime_caller(std::uint64_t instance,
                                         std::uint64_t parent_caller);
    RequestCallerKey request_runtime_caller_key(std::uint64_t instance,
                                               std::uint64_t parent_caller) const noexcept;
    RequestParentBinding request_runtime_parent(
        const PineRuntimeSecurityCursor&) const noexcept;
    bool request_cursor_is_current(const PineRuntimeSecurityCursor&) const noexcept;
    bool request_historical_selection_allowed() const noexcept;
    bool request_runtime_selection_allowed(const PineRuntimeSecurityCursor&,
                                           const RequestParentBinding&) const noexcept;
    // Whether the hours of the symbol being read hold the early and the late trading as well, with its
    // regular ones beside them. The market words and the _regular pair go by these then.
    bool has_regular_hours() const noexcept {
        return syminfo_.session_kind == "extended" && !syminfo_.regular_hours.empty();
    }
    struct RegularHours;
    RegularHours& regular_hours() const;  // of the symbol being read
    // What the words of the session say of a bar (src/source/session_words.hpp).
    struct SessionFlags {
        bool market = false, early = false, late = false;
        bool first = false, last = false;
        bool first_regular = false, last_regular = false;
        // The first one that came of its session. A second bar can be `first` as well, but no session begins with it.
        bool begins = false;
    };
    // Those of the bar that opens at `ms` in the timeframe being read. None for any other hours than the symbol's
    // own ones, and for bars of a day or longer.
    std::optional<SessionFlags> words_at(const std::string& session, const std::string& timezone,
                                         std::int64_t ms) const;
    struct RequestedSession;
    std::uint64_t request_active_caller() const noexcept {
        return request_active_caller_;
    }
    // One request.security site of ANOTHER symbol (register_security_eval with a
    // symbol key). Its payload runs in the requested context: on every admitted bar of the
    // symbol's feed, in order, on the first chart bar that shows it
    // (merge_foreign_security_sites). The registration fields are the
    // site's; the rest is per run.
    struct ForeignSecuritySite {
        // A scalar reads the last bar that the chart bar shows; an array reads
        // those that close inside it.
        enum class Kind : std::uint8_t { Scalar, IntrabarArray };
        Kind kind = Kind::Scalar;
        std::string symbol;         // the run-time key, exactly as the script passes it
        std::string requested_tf;   // the literal as registered ("" = the chart's)
        bool lookahead = false;       // barmerge.lookahead_on
        bool gaps = false;            // barmerge.gaps_on
        bool ignore_invalid = false;  // ignore_invalid_symbol
        bool series_selected_timeframe = false;
        double bar_limit = 0;  // as in PineSecurityEvalState, with first_bar_ms below
        // Per run: the feed key's timeframe (canonical spelling), whether the
        // symbol is invalid (the site reads na or an empty array), its feed (an
        // index into the installed feeds), the feed position just
        // past the last consumed row (including excluded rows),
        // and the close of the bar it ran on last. `eval` carries the
        // requested-context bar index into the payload's TA members; `syminfo`
        // is the context's SymInfo.
        std::string tf;
        bool invalid = false;
        std::size_t feed = 0;
        std::int64_t first_bar_ms = std::numeric_limits<std::int64_t>::min();
        std::int64_t delivered = 0;
        std::int64_t column_row = -1;  // Last admitted row in the physical feed.
        std::int64_t close_ms = 0;
        SecurityEvalState eval{};
        SymInfo syminfo{};
        // The texts that are other ones than the chart's, by their places in the list of all, and
        // the engine call that compared them (ForeignContext).
        std::array<std::uint8_t, 13> differing{};
        std::size_t differences = 0;
        std::uint64_t compared_in = 0;
        const SymbolFacts* facts = nullptr;  // The symbol's record; null when none was given.
        std::shared_ptr<const internal::TradingSessions> dates;
        // The trading days that the symbol's own daily bars give to the bars inside them. The
        // chart bar behind a pause can take bars of several days, and each request takes them all.
        struct Days {
            struct Day {
                std::uint64_t generation = 0;  // of the calendar that built it; 0: none is built
                SessionPeriod held{};
                NativeDayPartition partition;
            };
            std::int64_t feed = -1;  // these daily bars, -1 without any
            // The closes of each file that a site reads, by its place, if the hours give one to a bar that came without.
            // Else empty.
            std::vector<std::pair<std::int64_t, std::vector<std::int64_t>>> closes;
            Day kept[5];             // as many as a long weekend with a day on either side
            std::size_t next = 0;
            // The last two stamps that a site asked about (session_at), with the answer and the engine call. All sites
            // of the symbol ask about the same bar and the next one, one behind the other.
            struct Asked {
                std::uint64_t in = 0;
                std::int64_t stamp = 0;
                std::optional<std::int64_t> opens;
            };
            Asked asked[2];
            std::size_t next_asked = 0;
            bool dated = false;  // whether they are whole days that are stamped with their dates (inner_stamps)
        };
        std::shared_ptr<Days> days;
        // The feed's next bar opens (with lookahead) or closes then. A chart bar that
        // doesn't reach it has nothing to merge.
        std::int64_t due_ms = std::numeric_limits<std::int64_t>::min();
        // The close from which on the chart bar before has left bars to this one (closed_alike). They
        // are of this one, although they closed ahead of its opening.
        std::int64_t left_from_ms = std::numeric_limits<std::int64_t>::max();
        // What the stamps of the file stand for that lie inside a session, behind its opening (inner_stamps). Looked up
        // for the first such bar.
        enum class InnerStamps : std::uint8_t { Openings, Dates, Untold };
        std::optional<InnerStamps> inner;
        std::optional<bool> with_days;  // begins_with_days, once a bar with such a stamp has asked
        // When the feed's next bar opens by the symbol's hours, if it shows only from its later stamp on, due_ms, and
        // nothing says that it opens there. A chart bar between the two shows the bar before it.
        std::int64_t late_from_ms = std::numeric_limits<std::int64_t>::max();
        // Derived on first read. The bar's opening identifies repeated reads.
        mutable std::shared_ptr<RequestedSession> session;
        // While its bar runs: the request of another symbol around it, or null.
        ForeignSecuritySite* around = nullptr;
    };

    StagedConfiguration staged_configuration() const;
    // For which dates the exchange's own daily file has no bar, though rows shorter than a day trade on them, in a run
    // over history that nobody has told of a day off (internal::dates_without_bar). It only names them.
    void look_for_dates_without_bar(const std::string& rows_tf);
    void warn_of_dates_without_bar() const noexcept;
    void finish_settings();
    void install_metadata(const std::string&, double);
    template<class Row, class Set, class Tighten>
    void declare_risk(Row row, Set set, Tighten tighten);
    bool historical_tail_enabled() const noexcept { return realtime_tail_ || probe_suppress_tail_logic_; }
    void count_broker_fill();
    // Stores the run's timeframes, before the script answers anything by them.
    void scheduler_name_timeframes();
    void scheduler_prepare_script_run(PineScheduler::InputView,
                                      bool static_eligible, int expected_script_bars,
                                      bool script_bar_geometry);
    void scheduler_configure_security_evaluators();
    bool scheduler_uses_aux_security_feed() const noexcept;
    void prepare_chart_days(PineScheduler::InputView);
    void lend_days_on_file();
    void scheduler_prepare_security_sequence(PineScheduler::InputView);
    // The source/kernel separation: the plain request.security sites of a batch run whose
    // input and script timeframes coincide are declared to the kernel as
    // NativeTimeframeSubscription series instances at the begin-time hook
    // -- one per site, sec_id by index, barmerge.gaps_on as the kernel's
    // `gaps` -- and the kernel's own pump steps them; this host's evaluator
    // registration, per-run preparation and pump stand down for that run.
    // False, keeping this host's own drive, when the run or any site needs a
    // Pine-only rule the kernel step does not have: a stream (the kernel
    // takes confirmed bars only), the bar magnifier or an aggregated chart
    // (the calling-bar deferrals), the auxiliary feed, an input whose
    // requested period lies outside the run's data window, a script on
    // the chart's last bars alone, the historical lookahead projection,
    // barmerge.lookahead_on, ticker.heikinashi, request.security_lower_tf,
    // a requested bar that opens in a break and needs the rows behind it,
    // sec_ids out of registration order, or a declaration the kernel refuses.
    bool declare_security_sites_to_kernel();
    // The same-symbol half of that predicate: true, with `declared` holding
    // one Input series per site, when every same-symbol site can be stepped
    // by the kernel; false (and `declared` untouched) otherwise.
    bool same_symbol_sites_routable(std::vector<NativeTimeframeSubscription>& declared);
    void prepare_foreign_security_sites();
    // Resolve a foreign site's feed and facts. A missing feed fails the run
    // with the requested symbol and timeframe. Sites that are opened together
    // share the trading dates of their symbols and the days of their last bars.
    struct SymbolDays {
        std::shared_ptr<const internal::TradingSessions> dates;
        std::shared_ptr<ForeignSecuritySite::Days> days;
    };
    using SymbolDates = std::map<std::string, SymbolDays>;
    void open_foreign_security_site(int sec_id, ForeignSecuritySite& site, SymbolDates& dates) const;
    // Says once a run where the chart's own bars can show such a site prices from behind their end.
    void warn_beside_other_symbol(const ForeignSecuritySite& site) const noexcept;
    // Whether daily bars that end at midnight, because nobody gave the chart's hours, show it so.
    bool midnight_is_late(const ForeignSecuritySite& site) const;
    // One line for bars that carry the time of their end, whatever has shown it: the `first` row of a day beside
    // the hours, or null for the prices of a finer feed. The last one that is told stands.
    void warn_of_ended_bars(const internal::EndedRow* first) const noexcept;
    // Refuses an array of a larger or a longer timeframe than the chart's, or on a
    // chart of unknown timeframe. Recorded on TradingView: a chart of five minutes
    // gives one element for five minutes, the chart bar itself, and refuses ten.
    void check_chart_bound(const std::string& tf) const;
    void validate_lower_tf_literal(const std::string& requested_tf,
                                   const std::string& input_tf) const;
    // While it lives, the site's symbol answers in place of the chart's.
    struct ForeignContext;
    // The facts in force and those that the site holds change places.
    void exchange_facts(ForeignSecuritySite& site) noexcept;
    // While it lives, the chart's symbol answers again inside a request of another symbol, for
    // one of the chart's own bars there (pine_host_reads.hpp).
    struct ChartContext;
    // The chart's symbol, also inside a request of another one.
    const SymInfo& chart_syminfo() const noexcept {
        const auto* site = foreign_context_;
        if (!site) return syminfo_;
        while (site->around) site = site->around;
        return site->syminfo;  // it holds what was in force before the first of them
    }
    // The site's payload on the next bar of its feed, in the requested
    // context: `bar` and `close_ms` are that bar's own. The payload gets the
    // bar, its number in the requested series and whether the chart bar shows
    // it. False for a bar outside the request data, on which no payload runs.
    // `context` stays for the site's next bar.
    template<class Payload>
    bool run_foreign_site_bar(ForeignSecuritySite& site, const Bar& bar, std::int64_t close_ms,
                              std::optional<ForeignContext>& context, const Payload& payload);
    // The chart bar that takes the bars of other symbols. Its bounds are worked
    // out when the first site needs them, and all sites share them.
    struct MergingChartBar {
        std::int64_t open_ms;
        // Its own stamp, by which the hours and the lists say where it ends. That is open_ms unless rows_at_openings
        // has moved the bar.
        std::int64_t stamp_ms;
        bool calendar;  // of a day or longer
        bool ends_at_stamp = false;
        // Nothing tells whether it does (NativeExecutionConsumer::ends_untold). Then stamp_ms is the end in front of
        // the one that the run reads, also of the bar of another request.
        bool ends_untold = false;
        bool asked = false, end_asked = false;
        std::optional<std::int64_t> usual_close_ms;  // by the usual hours
        std::optional<std::int64_t> shown_close_ms;  // where time_close shows it: within the day, or of ends_at_stamp
        // Of a day or longer, by the list of all trading days or by the rows (end_by_rows). Else na.
        std::optional<std::int64_t> listed_close_ms;
        // Of joined weeks and months: by the last date that has a row, and by the hours alone if a day off follows it.
        std::optional<std::int64_t> rows_end_ms;
        std::int64_t hours_end_ms = 0;
        bool leaves_night = false;  // whether the last site asked leaves the night behind that date to the next bar
        std::optional<native_calendar::NativeInterval> interval, end_interval;  // at open_ms, and at another stamp_ms
        // Behind the chart's last bar of an earlier date: up to when its hours don't trade,
        // and that date. None in a day, before the first bar and on hours round the clock.
        struct Pause {
            std::int64_t until, date;
        };
        bool looked_back = false;
        std::optional<Pause> pause;
        // The close of the bar of another request, where that one takes them in its place.
        std::optional<std::int64_t> asks_until;
    };
    MergingChartBar merging_chart_bar(std::int64_t open_ms) const;
    // Where a day, a week or a month of another symbol opens beside the chart. A stamp that is only a date stands for
    // the opening of that date's trading. But a file can also cut its days at that very time, as at midnight UTC, and
    // only its closes tell the two apart (opens_with_its_session). So beside a chart with real times the later one
    // counts: by then the day before is over. One whose own rows are stamped with dates (rows_of_dates_) goes by the
    // dates of both files.
    // A bar that is cut while the hours of that symbol are shut, as at midnight of a Sunday, opens when they open next,
    // if it ends behind that. A stamp at an hour at which they open or close on any date is the bar's own opening or
    // its close, and the bar keeps it. `before` is the bar in front, where it is known. It tells how the file stamps
    // its bars, and which of the two has the night ahead of a pause inside a date.
    struct FiledBar {
        std::int64_t stamp, close;  // as handed in
    };
    std::int64_t opens_beside_chart(FiledBar bar, const std::optional<FiledBar>& before, CalendarPeriod unit) const;
    // The day at `at` of that symbol's file of days, for which the function above says `opens`. Where the bars in front
    // show that the session in which it is stamped is off (untraded_session, pine_security_eval.cpp), it opens with the
    // next one, never earlier. Where the bar in front ends with a night, whose date was off by day, it opens by day
    // (opens_by_day).
    std::int64_t behind_day_off(const NativeInstrumentFeedReadView& file, std::size_t at, std::int64_t opens) const;
    // A week, a month or several days, for which opens_beside_chart says `opens`, begin with the first of their days
    // that trades. The usual hours don't know a day off that nobody told, but the file of that symbol's days has no row
    // for it. So where that file lies beside the bar and lacks its first dates, the bar opens as its first day on file.
    std::int64_t opens_with_its_days(const ForeignSecuritySite& site, FiledBar bar, std::int64_t opens) const;
    void look_back(MergingChartBar& chart) const;
    // Whether this chart bar can have its first price as late as `ms`. A day, a week or a month is stamped at its
    // opening by the usual hours. But behind a day off, told or not, its market can open later, as on the evening of
    // New Year's Day, and nothing tells how late. The first chart bar has nothing in front of it that tells it, either.
    bool can_begin_at(MergingChartBar& chart, std::int64_t ms) const;
    // Whether the script sees ahead of `ms` what a bar takes that opens at `opens`. A chart bar within the day shows it
    // from its opening on. One of a day or longer is over before the script runs, and so is the bar of a request around
    // this one, unless each of those looks ahead. Then the first chart bar inside it shows it.
    bool seen_ahead_of(const MergingChartBar& chart, std::int64_t opens, std::int64_t ms) const;
    // The opening of the trading day that is under way at `ms`, by the hours and the dates of the symbol in force, also
    // in a pause of that day. None where one opens at that very time, outside the hours, and round the clock.
    std::optional<std::int64_t> session_under_way(std::int64_t ms) const;
    // The same for a stamp on file, kept for the other sites of that symbol.
    std::optional<std::int64_t> session_at(const ForeignSecuritySite& site, std::int64_t stamp) const;
    // The midnight of some place can lie inside a session. A file can cut its bars there, and each opens at its stamp
    // (Openings). Or it stamps whole trading days, weeks or months with their dates (Dates). The closes tell: in a file
    // that is cut the bar in front goes on up to the stamp, in the other one it ends ahead of the opening. A close that
    // is made up from the stamp lies at the next one, too, and tells nothing (Untold). But only a file that cuts its
    // days has one for a piece of a session alone, as for a Sunday's evening, or one that ends with the night in front
    // of a pause. It looks at that symbol's file of days, too, and keeps whether these are whole ones (Days::dated).
    ForeignSecuritySite::InnerStamps inner_stamps(const ForeignSecuritySite& site) const;
    // Whether the weeks, months or bars of several days of this file begin with the whole days beside them. One that is
    // cut at a midnight has the same stamp as a whole one, but it begins inside the session. So it opens at the price
    // of that moment, and the day with this stamp at that of the session's opening. A single such bar shows that the
    // file is cut. The first one doesn't count, for it can begin with the data. Where no bar has the stamp of a day,
    // nothing tells it, and they don't.
    bool begins_with_days(const ForeignSecuritySite& site) const;
    // So a whole day opens with the session in which its date's midnight lies, by the exchange's clock or by UTC, and
    // beside a chart with real times it shows from there on as well. The same holds for a week, a month or several days
    // that begin with that day (begins_with_days): `stamp` is the one of this day, and `own_stamp` that of the bar.
    // `shows`: with a night apart from the day that is the stamp behind a day off, for nobody knows whether the night
    // has traded there, and a chart bar of a day or longer goes by `opens` (can_begin_at). None for any other stamp,
    // such as the midnight of a third place: a file can have the hours of the day alone, and some place's midnight lies
    // where they open. None at an hour at which the hours open or close, either.
    struct DatedOpening {
        std::int64_t opens, shows;
    };
    std::optional<DatedOpening> opens_with_its_session(ForeignSecuritySite& site, std::int64_t own_stamp,
                                                       std::int64_t stamp) const;
    // late_from_ms of a bar that shows from this stamp on.
    std::int64_t late_from(ForeignSecuritySite& site, std::int64_t stamp) const;
    // A chart bar showed the bar in front of that one, or perhaps this one ahead of its opening, in a pause. The run
    // says so once.
    void warn_of_late_bar(ForeignSecuritySite& site) const noexcept;
    // The merge of another symbol's bars into this chart bar, however the
    // chart's own bars came in: every bar that it is the first to show runs
    // here, in feed order. Returns how many it shows (pine_security_eval.cpp).
    // `site_id` is the request's own number for the run's warnings, or -1.
    template<class Payload>
    int merge_foreign_site(ForeignSecuritySite& site, int site_id, MergingChartBar& chart,
                           const Payload& payload);
    // The registered sites. A gaps_on site and an array without a new bar are
    // emptied.
    void merge_foreign_security_sites(std::int64_t chart_open_ms);
    // A request whose symbol is known only during the run: the same merge, for
    // the chart bar that the input at `input_ms` begins. A chart bar without any
    // input (`own_bar`) opens there itself. Inside another request it is for the bar
    // of that one, and without lookahead up to the end of the chart bar that gives it out.
    void feed_other_symbol(PineRuntimeSecurityCursor&, std::int64_t input_ms, bool own_bar,
                           const std::function<void()>& begin_chart,
                           const PineRuntimeSecurityCursor::Delivery&);
    // The last instant of a feed that this chart bar shows to the site: the
    // latest opening with lookahead, the latest close without it.
    std::int64_t foreign_merge_limit(const ForeignSecuritySite& site, MergingChartBar& chart) const;
    // The same by the hours and the lists alone. The file of a chart that the run joins from bars at their closes can
    // show that the last day of this chart bar has closed early.
    std::int64_t foreign_limit_by_hours(const ForeignSecuritySite& site, MergingChartBar& chart) const;
    // Whether the other symbol's own bars say that its market was closed between two closes of the chart's. On hours
    // with a night apart from the day it has at most the night in front of such a date, and no bar by day. That night
    // counts for the next date that trades, so later bars have to follow.
    bool closed_alike(const ForeignSecuritySite& site, std::int64_t from, std::int64_t until) const;
    // Where a chart bar of a day or longer opens whose stamp is only a date. The list of all trading days leaves no
    // doubt of it. `by_hours`: where the usual hours have that opening.
    std::int64_t opening_by_date(const MergingChartBar& chart, std::int64_t by_hours) const;
    // Where a chart bar of several days ends by the rows from which the run joins it: with the last date that has one.
    // `next_open` is where the count opens the next bar, and `usual` this one's close by the count. A bar of the
    // exchange's own ends by them where the next one opens ahead of `usual`: with the last day before that in a run
    // that is told of its days, else with this opening.
    std::optional<std::int64_t> end_by_rows(std::int64_t open, std::int64_t next_open, std::int64_t usual) const;
    std::int64_t find_symbol_feed(const std::string& key, const std::string& tf) const;
    bool set_recorded_series_impl(const std::string& key, const int64_t* chart_open_ms,
                                 const double* values, int n,
                                 std::optional<std::size_t> cache_capacity_bytes);
    bool set_recorded_series_reader_impl(
        const std::string& key, std::shared_ptr<const FeedReader<RecordedSeriesRow>> reader,
        std::optional<std::size_t> cache_capacity_bytes, std::uint64_t reader_bytes = 0);
    struct SeriesAccounting;
    struct InstalledSeries : RecordedSeries {
        std::uint64_t external_bytes = 0;
    };
    using SeriesAllocator = OwnedAllocator<std::pair<const std::string, InstalledSeries>>;
    void publish_recorded_series(const std::string&, RecordedSeries&&, std::uint64_t external_bytes);
    std::uint64_t recorded_series_resident_bytes() const noexcept;
    void refresh_symbol_data_digest();
    std::uint64_t calculate_symbol_data_digest(
        const std::string* replacement_key = nullptr,
        const RecordedSeries* replacement = nullptr) const;
    // Names and data belong to the same list, wherever it is held.
    const std::vector<NativeInstrumentFeed>& installed_symbol_feeds() const;
    const NativeInstrumentFeed& installed_symbol_feed(std::size_t i) const;
    // Its bars as the sites of that symbol read them, the days with the closes that these sites share.
    NativeInstrumentFeedReadView feed_for_sites(const ForeignSecuritySite::Days& days, std::size_t at) const;
    // Copies lent bytes back from the kernel's spec, which keeps its own.
    void restore_symbol_feeds(std::int64_t replaced = -1, const BorrowedFeedSlot* view = nullptr);
    void stage_symbol_feed_views();
    // The same for a request-data door: the reason it failed, or empty.
    std::string restore_symbol_feeds_reason(std::int64_t replaced = -1,
                                          const BorrowedFeedSlot* view = nullptr);
    // True while the running spec names this host's sites: the kernel steps
    // them and the scheduler feeds nothing.
    bool security_sites_kernel_routed() const noexcept;
    void init_security_eval_states_for_run(const std::string& effective_input_tf);
    // With lookahead on, the script reads a period longer than the chart's to its
    // end, from the first chart bar that opens in it, whichever way the bars came
    // in. The first two prepare that for a registered request and the third is the
    // step of one chosen in the run. A batch run reads a period that no whole number
    // of chart bars fills row by row (read_request_periods).
    void prepare_historical_security_lookahead_projections();
    void read_projected_periods(SecurityEvalState&, PineSecurityEvalState&, bool start);
    bool feed_historical_request(PineRuntimeSecurityCursor&, const RuntimeContextEvent&,
                                 const PineRuntimeSecurityCursor::Delivery&);
    // The opening of the chart bar that holds the input at `input_ms`, for a timeframe
    // whose bars can open inside a chart bar of a live run: with lookahead the script
    // reads the bar that holds it, and one that opens behind it on the next chart bar.
    // Bars of the regular hours can do so in any run (takes_regular_hours).
    std::optional<std::int64_t> last_period_open(const std::string& timeframe,
                                                 std::int64_t input_ms) const;
    // The run's own bar of the timeframe for this opening, where it was given
    // one, or else `bar`.
    const Bar& official_request_bar(const std::string& timeframe, const Bar& bar) const;
    // On single trades the run accepts a row only when it is over. This is the row as far as it
    // has come, or null: while a trade is given to the requests, and where the script calculates
    // before the end of its chart bar.
    const Bar* trading_row() const;
    // Whether the script says that it calculates there: with calc_on_every_tick.
    bool declares_every_tick() const;
    // That row, when it belongs to the requested bar that calls, or null.
    const Bar* forming_row_of_calling_bar() const;
    // One event's step of a request inside another one, whose bar calls
    // it. Without lookahead a period is delivered with its last row, or with
    // the calling bar's end when that row is missing. With lookahead the
    // calling bar shows the period that is open when it begins: whole, or in a
    // live run as far as its rows have come. The periods that begin later wait
    // for the next calling bar.
    void feed_inner_request(PineRuntimeSecurityCursor&, const RuntimeContextEvent&,
                            const PineRuntimeSecurityCursor::Delivery&);
    struct RequestChart;
    // When the row of `bars` that opens at `open` is over. The last
    // chart bar of a day can trade longer than its width. The chart bar that holds the last
    // warmup row of a live run can still take a later one beside the day's close
    // (due_after). A requested bar that ends with this chart bar isn't over then, and
    // the answer is the lowest number.
    std::int64_t request_row_end(const RequestChart& bars, std::int64_t open) const;
    // A request chosen in the run that is finer than the chart's own bars is
    // cut from the feed beside them, if the run has one. So is a longer one without lookahead
    // whose bars end inside the chart's (cuts_chart_bars). With lookahead that one reads the
    // feed ahead (rows_ahead). The last rows of a chart
    // bar can wait for the next one (waits_for_chart_bar). `waited` brings these
    // alone, and the answer is whether there were any. Else it is whether the
    // chart bar has rows at all, or stands for itself.
    bool reads_feed_beside_chart(const std::string& timeframe, bool lookahead) const;
    // Of two feeds beside the chart it reads the finer one where the first has no bar for it, as a request does that
    // was known before the run (route_site_to_aux_security_finer_feed). And the timeframe of the feed that it reads.
    bool reads_finer_feed(const std::string& timeframe) const;
    const std::string& rows_beside_chart(const std::string& timeframe) const;
    bool feed_rows_beside_chart(PineRuntimeSecurityCursor&, std::uint64_t chart_index,
                                const PineRuntimeSecurityCursor::Delivery&, bool waited);
    // A chart bar that was handed in and has no input brings a request chosen in the run
    // no row. It is one row itself there, as for a request that was known before the run
    // (feed_chart_bar_without_rows).
    void feed_chart_only_bar(PineRuntimeSecurityCursor&, std::int64_t open,
                             const std::function<void()>& begin_chart,
                             const PineRuntimeSecurityCursor::Delivery&);
    void clear_historical_security_lookahead_projections();
    // An input that the engine cuts chart bars from: `chart_open_ms` is the opening of
    // its own chart bar, and `begins_chart_bar` says that it is the first one there.
    // `next_input_ms` is when the next one comes, if that is known, and `next_opening_ms`
    // when the hours alone open it (next_row_for).
    void scheduler_feed_security_input(const Bar&, std::int64_t chart_open_ms, bool begins_chart_bar,
                                       std::optional<std::int64_t> next_input_ms,
                                       std::optional<std::int64_t> next_opening_ms,
                                       bool calling_bar_complete);
    // `last_row_missing`: the last row of the chart bar never came. `no_row`: none came.
    void scheduler_feed_chart_security(int chart_index, bool last_row_missing, bool no_row);
    // The chart bar's step of the requests that take the chart's bars as they are
    // (RequestInputs::by_chart_bars). One that the run left out comes before it.
    void feed_chart_bar_rows();
    // Up to where a request that isn't longer than the chart's bars reads the exchange's own bars of its timeframe
    // on the chart bar that opens at `chart_open`: with lookahead those that open by then, else those that open
    // before it. `chart_end` keeps the end of that chart bar for the next request.
    std::int64_t reads_file_until(NativeSecurityFeed&, const std::string& timeframe, bool lookahead,
                                  std::int64_t chart_open, const internal::TradingCalendarScope& trading_days,
                                  std::optional<std::int64_t>& chart_end) const;
    // The requests whose rows are whole bars: official ones, or the chart's own.
    void publish_native_intrabar_requests(const Bar& chart);
    void feed_native_request_rows(SecurityEvalState&, PineSecurityEvalState&,
                                  const std::vector<Bar>&, int64_t boundary, bool inclusive);
    // Where such a file lacks a bar, a request that is shorter than the chart's bars has one of the rows
    // (rows_beside_file) in its place.
    void feed_file_and_rows(SecurityEvalState&, PineSecurityEvalState&, NativeSecurityFeed&,
                            int64_t boundary, bool inclusive);
    // The bars of a file with the stamps that tell their dates (TradingPeriod::file_instant). Beside rows of a
    // day these are the file's own, whatever stamps the bars have taken from the rows, unless prices have told
    // which rows they are. In a file that stamps its bars where they end the openings tell them.
    const std::vector<Bar>& dated_bars(const NativeSecurityFeed&) const;
    // Of days, weeks and months a file lacks those in front of its first bar and behind its last one:
    // when they open. A session without a bar between two bars isn't missing. The bar before it lasts
    // over it, as one of the exchange does over a holiday that it joins with the next day.
    const std::vector<int64_t>& openings_beside(NativeSecurityFeed&) const;
    // Within the day also those between two bars: the next one that comes by `boundary`, if there is one.
    // The rows have to divide it, and `next_row` of the request goes on over them.
    std::optional<Bar> bar_beside_file(PineSecurityEvalState&, const std::string& timeframe, NativeSecurityFeed&,
                                       int64_t boundary, bool inclusive);
    // The first instant from `ms` on at which a file within the day can have a bar, by the times of day of
    // all its bars: `ms` itself or later, at most where the clocks change next.
    int64_t opens_from(NativeSecurityFeed&, int64_t ms) const;
    // Whether a file within the day has bars at this time of day at all. One of the regular hours has
    // none of a chart's early and late bars, and these aren't missing.
    bool opens_at(NativeSecurityFeed&, int64_t ms) const;
    // Whether a file of the chart's own timeframe lacks a chart bar in the same sense.
    bool lacks_chart_bar(NativeSecurityFeed&, const Bar& chart) const;
    // The chart bar of a date that trades behind its hours alone, such as the evening of a Saturday or of a
    // holiday, on a chart of days that the run joins from its rows. `on_file` is its bar among the exchange's
    // own days, stamped anywhere on that date, or null. Nothing for any other chart bar, nor outside the file.
    struct EveningBar {
        native_calendar::NativeInterval bar;
        const Bar* on_file;
    };
    std::optional<EveningBar> evening_bar(int64_t chart_open, const std::vector<Bar>& file) const;
    // Where the file lacks that date, a requested day is the chart bar itself. With lookahead it stays the one
    // before.
    static constexpr bool reads_evening(bool lookahead) { return !lookahead; }
    // Whether the request took the bar. One before its first bar is left out.
    bool feed_whole_request_row(SecurityEvalState&, PineSecurityEvalState&, Bar);
    // The exchange's days, weeks or months in which the run has no row, as while a share is halted. Each of them
    // is a bar of the request, too. They lie behind `given`, the opening of the last bar that the request has
    // given out, and in front of the one that holds the run's first row from `from` on. A bar that the exchange
    // joins from a holiday and the day behind it has the rows of that day, and so it is none of them.
    std::vector<Bar> bars_without_rows(const TimeframeAggregator& request, const std::string& timeframe,
                                       std::int64_t given, std::int64_t from) const;
    // Whether no row from `from` on and before `until` counts for a day. On a chart within the day an early or
    // a late one doesn't.
    bool lacks_rows(std::int64_t from, std::int64_t until) const;
    // The run's first row from `ms` on. A chart bar for which the run has no finer row is one itself.
    std::optional<std::int64_t> first_row_from(std::int64_t ms) const;
    // Whether a file of days, weeks or months has any between the run's first row and its last one.
    bool has_bars_without_rows(const NativeSecurityFeed&) const;
    // Gives them out to a request without lookahead that is written in the script, and to one that is made
    // during the run. Written with lookahead it has them among its periods (read_projected_periods).
    void feed_bars_without_rows(SecurityEvalState&, PineSecurityEvalState&, std::int64_t from);
    void feed_bars_without_rows(const PineRuntimeSecurityCursor&, std::int64_t from,
                                const PineRuntimeSecurityCursor::Delivery& publish) const;
    // What a row brings to a request that is made during the run: the bar that it ends, those of the exchange
    // behind that one, and the bar that the row opens if it is over, too.
    void publish_request_bars(const PineRuntimeSecurityCursor&, const AggregatedBar&, std::int64_t row_ms,
                              const PineRuntimeSecurityCursor::Delivery& publish) const;
    void publish_lower_tf_arrays();
    // Return the number of consumed inputs. A requested bar that is not over yet keeps its
    // own for the next call. Rows before the chart are known up to `before_chart`: the bars
    // that are over by then only move the expression's history on.
    std::size_t publish_lower_tf_rows(SecurityEvalState&, PineSecurityEvalState&, const std::vector<Bar>& rows,
                                      std::optional<std::int64_t> before_chart = std::nullopt);
    template<class Rows>
    std::size_t publish_lower_tf_range(SecurityEvalState&, PineSecurityEvalState&, const Rows&,
                                       std::optional<std::int64_t> before_chart);
    // The same for an array's rows from before the chart, up to `known`. A requested bar that goes
    // on behind the chart's beginning belongs to the chart bar in which it ends.
    void pass_rows_before_chart(SecurityEvalState&, std::int64_t known);
    // The input that trades make is over, or the chart body has run: each request takes what it held back.
    void scheduler_release_held_requests(bool body_has_run);
    void scheduler_finish_security_sequence();
    static bool finer_timeframe(const std::string& timeframe, const std::string& than);
    // Recorded on TradingView for arrays: the unit decides before the count, so 14 days are
    // smaller than a week, and a day is larger than 1440 minutes.
    static bool larger_timeframe(const std::string& timeframe, const std::string& than);
    // Whether a requested bar is put together from the chart's: it is longer, or the
    // calendar joins it from a chart in minutes, however long the chart's bars are.
    static bool longer_timeframe(const std::string& timeframe, const std::string& chart);
    // How a request finer than the chart takes the bars of one chart bar, whichever
    // way they came in (PineSecurityEvalState::calling_open_latches_first). The
    // first call opens the chart bar, with the opening of the requested bar that
    // holds its first row, the second takes its bars one by one and the third what
    // the second held back; the third comes before the next chart bar opens.
    void begin_request_slice(SecurityEvalState&, std::int64_t opening_ms,
                             std::int64_t chart_open_ms);
    // That opening, by the dates and hours that cut the requested bars over history: a listed day
    // can open at another time than the usual hours say. With `until` also up to when the later
    // rows surely lie in the same requested bar.
    std::int64_t slice_opening(const SecurityEvalState&, std::int64_t first_row_ms,
                               std::int64_t* until = nullptr) const;
    // Whether the requested bar that opens at `opening_ms` opens behind the chart bar that opens at
    // `chart_open_ms`. That one keeps the requested bar before it then. So it does where the list opens a
    // day inside of it and the first requested bar of that day goes on behind it.
    bool opens_behind_chart_bar(const std::string& timeframe, std::int64_t opening_ms,
                                std::int64_t chart_open_ms, std::int64_t first_row_ms) const;
    // The opening that a finer request takes for the chart bar that the run opens at `open_ms`.
    std::int64_t shown_chart_open(std::int64_t open_ms, std::int64_t first_row_ms) const;
    // Whether the run joins the chart bar that opens at `open_ms`, beside a second feed: nobody has handed it in.
    bool joins_chart_bar(std::int64_t open_ms) const;
    // The same beside a second feed of `rows_tf`, whose first row there is `first_row_ms`. A chart bar that stands at
    // the stamp with which it was handed in opens there. Any other one, or one whose stamp is only a date, opens with
    // the first date that traded, not with a day off ahead of it. The first of the days of a feed always opens with
    // such a bar, however the file stamps it.
    std::int64_t chart_open_beside_feed(std::int64_t open_ms, std::int64_t first_row_ms,
                                        const std::string& rows_tf) const;
    struct RowPeriods;  // what these and opens_later_period ask (pine_scheduler.cpp)
    void feed_request_row(SecurityEvalState&, const Bar& row, bool calling_bar_complete,
                          std::optional<std::int64_t> next_ms,
                          std::optional<std::int64_t> close_ms = std::nullopt);
    void release_held_request_rows(SecurityEvalState&, bool body_has_run = true);
    // Whether a row lies in a later requested bar than the chart bar's first row, by the
    // dates and hours that cut the requested bars over history.
    bool opens_later_period(SecurityEvalState&, std::int64_t row_ms);
    // The end of the chart bar that opened at `chart_open`, also of one that opens in a
    // break, and up to when that bar is known: up to its end, or up to that of the last
    // input where the run's bars stop before it.
    std::optional<std::int64_t> chart_bar_end(std::int64_t chart_open) const;
    std::optional<std::int64_t> chart_bar_known_until(std::int64_t chart_open) const;
    // The chart bar at `ms` on a date that opens inside one of them, by the list of all trading days or by the
    // exchange's own bars, as far as they are in force. time() and time_close() of a timeframe count from that
    // opening then. The chart bars that the run joins from its rows count from the usual one. Nothing on any
    // other date.
    std::optional<native_calendar::NativeInterval> bar_by_usual_opening(std::int64_t ms) const;
    // The end of that bar, if `close`, which time_close() gives for it, is another one.
    std::optional<std::int64_t> end_by_usual_opening(std::int64_t ms, std::int64_t close) const;
    // Over history a request of the chart's own length has the chart's bars (takes_chart_bar). A live run joins it
    // from the rows. On such a date of the list this takes a row into the bar that the chart has then, which is over
    // if the rows are known up to its end. On any date of the list it does so within the day for a row in front of the
    // close whose `next` one lies behind it in the same chart bar, such as the print there. Nothing for any other row.
    std::optional<AggregatedBar> feed_by_usual_opening(
        TimeframeAggregator&, const Bar& row, const std::string& timeframe, std::int64_t until,
        std::optional<std::int64_t> next) const;
    // The end of a bar within a day that opens at `open`, where the hours say `close`. An
    // early or a late bar has no later close there: it lasts as long as its timeframe says,
    // but not beyond the next opening of the hours.
    std::int64_t end_of_bar(std::int64_t open, std::int64_t close, const std::string& timeframe) const;
    // Up to when a bar of `timeframe` that opens at `open` takes its rows. time_close() can show an
    // earlier end inside a long listed day (shown_close), and for 1440 minutes one that lies a moment
    // behind the day's close (part_close).
    std::int64_t own_close(std::int64_t open, const std::string& timeframe) const;
    // What time_close() shows for the bar of `timeframe`, shorter than a day, that holds `ms`, where the
    // hours say `close`. They have none, or an earlier one, for a bar outside of them and for one in a
    // break: it shows the end by which the run goes there. The bar that is being read opens at `ms`.
    std::int64_t shown_end(std::int64_t ms, std::int64_t close, const std::string& timeframe) const;
    // The end of the bar that asks for a request: that of a registered request, or the chart's.
    std::int64_t calling_bar_end() const;
    // When the last day in the bar of the running request opens: that of its last row, or the running one as long as
    // the bar isn't over.
    std::int64_t last_day_of_calling_bar() const;
    // A requested bar can come once more behind a later one. The trading of a day off can count for a later date, and
    // the week of that date opens with it. A Saturday behind that goes back to the week before, and the later week
    // goes on behind the Saturday. What the expression asks reads the rows of each of them only once. So this notes
    // which ones the bar has this time, where they don't lie between its opening and `end`, and says whether it did.
    // A row of another bar in front of `end` ends it, too.
    bool note_rows_of_calling_bar(const internal::RequestedBar& calling, std::int64_t end) const;
    // What was noted of the bar that asks: its first row, and the one behind its last (RequestDeliveryFrame::untold).
    std::pair<std::int64_t, std::int64_t> noted_rows() const;
    // The first row, or the stamp, of the chart bar that gives that bar out with the last of its rows. None where
    // it comes ahead of them: with lookahead, but for one shorter than the chart's and, by `own_bars`, one in the
    // chart's own timeframe, and in a request of another symbol, which runs as the chart bar opens.
    std::optional<std::int64_t> chart_row_of_calling(bool own_bars) const;
    // Up to when the inputs of that bar open, and those of a chart bar that is over at `end`. The
    // chart bar that reaches the close of a date's own hours holds the inputs of its cell behind
    // that close, too, and any other that ends with a day those of the moment for which the hours
    // go on (last_moment). `rows` is the timeframe of the rows that a request inside of the bar reads:
    // over history they say it themselves (row_behind_calling_bar).
    std::int64_t calling_inputs_end(const std::string* rows = nullptr) const;
    // The same for a bar that is over at `end`, the usual close. One within the day whose cell goes on behind that
    // has the rows there, too, up to where the next one opens, like the chart's. A day, a week or a month has the
    // print at the close (TradingCalendarScope::closing_print).
    std::int64_t inputs_end_at_usual_close(const internal::RequestedBar& calling, std::int64_t end,
                                           const std::string* rows) const;
    // Over history the opening of the first row that a request inside of that bar doesn't read, if the bar
    // has lookahead: the one behind the last row that the bar took, by the question that put it together, or
    // the greatest time where the data end with it. None in a live run, for a bar that is made of no rows,
    // and where a chart bar that still forms can go on with it.
    std::optional<std::int64_t> row_behind_calling_bar(const std::string& rows) const;
    std::int64_t chart_inputs_end(std::int64_t end) const;
    // Whether the requested bar in progress is over by then. One of days, weeks or months counts if asked for.
    bool request_bar_ended(const TimeframeAggregator&, const std::string& timeframe, std::int64_t chart_open,
                           bool calendar_too = false) const;
    // The same for a bar longer than the chart's and for one of days, weeks or months,
    // where the last row of the chart bar is missing.
    bool request_ends_without_row(const SecurityEvalState&, std::int64_t chart_open) const;
    // Whether such a bar, with a row at `ms`, still trades behind `end` (TimeframeAggregator::close_ahead).
    bool requested_close_ahead(const TimeframeAggregator&, const std::string& timeframe, std::int64_t ms,
                               std::int64_t end) const;
    // The first one that counts for the request among the rows of history from `at` on, or
    // nothing (counts_for_request).
    const Bar* history_row_from(const TimeframeAggregator&, std::int64_t at) const;
    // Whether a requested bar that opens at `open` lies behind the early close of its day, or is the
    // print at a close. Recorded on TradingView for days that closed early: such a bar is in no array
    // of that day, while the last one before the close keeps the rows behind it. Behind the usual close
    // an array has every bar. A chart bar that opens behind the early one itself has all of its own, and
    // so has a day that trades only there. The bar that asks opens at `calling_open`: its stamp, or the
    // first of the rows that the run joins. It can come after the one that holds the requested bar. Where
    // that lies before the day, `row_from` finds the array's first row from a time on, or nothing.
    bool behind_days_close(const std::string& timeframe, std::int64_t open, std::int64_t calling_open,
                           const std::function<std::optional<std::int64_t>(std::int64_t)>& row_from) const;
    // That row for an array made during the run.
    std::optional<std::int64_t> array_row_from(const std::string& timeframe, std::int64_t at) const;
    // Whether `ms` lies in a chart bar, or in a bar of the request around, that doesn't exist because nothing has
    // traded in it: behind the one that holds `before`, and ahead of the next one there is, with its first row at
    // `next`. An array has the bars that close in its chart bar. So one that closes there is in none, as recorded on
    // TradingView for a chart of 15 minutes, and it only moves the expression's history on. Ahead of the first bar
    // that asks, where `before` is the smallest number, none is missing.
    bool between_calling_bars(std::int64_t ms, std::int64_t before, std::int64_t next) const;
    // The row that tells whether the requested bar goes on behind the one at `at`: `next`, which
    // follows it, or a later one of the run's history (next_for_request). Beside a finer feed
    // the chart's bars answer for the rows that lie in them.
    std::optional<std::int64_t> next_request_row(const TimeframeAggregator&, const std::string& timeframe,
                                                 std::int64_t at, std::optional<std::int64_t> next) const;
    // The requested bar of a row that opens behind the early close of its date, while the usual
    // hours go on. Recorded on TradingView for two shares on two such days: the chart bar that
    // reaches the close ends every requested bar that opened before it, and the length of the bar
    // says which of these rows it has. One of whole hours has every row of its hours, and later
    // ones follow on its grid, each over at the end of its hours. So do those of 15 minutes, and
    // shorter ones go with them. A bar of 30, 45 or 90 minutes, or of any other length within the
    // day, has only rows from before the close, and none follows. The same goes for a day, a week
    // or a month that isn't made of whole chart bars. Nothing for every other row, and for bars of
    // the chart's own timeframe or of the rows' own. Inside another request the bar of that one
    // stands for the chart bar in all of this, as on a chart of its timeframe. Both shares had
    // regular hours in one piece within one date. On an extended chart and on hours over midnight,
    // with a break or with a night apart the close ends a bar of whole hours as well: no bar has the
    // rows in the rest of its hours, and later ones have bars of their own (LateRequestBar::own).
    // With lookahead (`ahead`) a bar of whole hours has every row of these on all hours.
    std::optional<LateRequestBar> late_request_bar(const TimeframeAggregator&, const std::string& timeframe,
                                                   std::int64_t row_ms, bool ahead = false) const;
    std::optional<LateRequestBar> late_request_bar(const std::string& timeframe, std::int64_t seconds,
                                                   std::int64_t row_ms, bool ahead = false) const;
    // The same for every row that comes to a request. A chart bar that the run joins can go on behind the
    // usual close, too, or over a break of the hours, and it keeps all of its rows. A requested day, week or
    // month has none of those (beside_the_hours), as on a chart of the rows' own length, and goes on over them.
    std::optional<LateRequestBar> late_request_row(const TimeframeAggregator&, const std::string& timeframe,
                                                   std::int64_t row_ms, bool ahead = false) const;
    // Whether the hours don't hold a row whose chart bar counts for a requested day, week or month
    // (counts_for_request). A chart bar in which a listed date opens counts with the rows ahead of that, too
    // (TradingCalendarScope::opens_inside). One that isn't made of finer rows is always whole.
    bool beside_the_hours(const TimeframeAggregator&, std::int64_t row_ms) const;
    // Whether a requested bar of days or longer is made of whole bars of a chart of days or longer,
    // with all rows that these have. It is not where it, or a request around it, is finer than the
    // bar that asks for it. None: the bar that asks itself.
    bool made_of_chart_days(const std::string* requested = nullptr) const;
    // A bar of the timeframe `rows` can open before that close and go on behind it, as the chart's
    // own does. This is what a request takes of it whose bars have none of the rows from there: the
    // prices up to the close, where finer rows of the run tell them, else the whole bar.
    Bar up_to_early_close(const Bar& row, const std::string& rows, const TimeframeAggregator& requested,
                          const std::string& timeframe) const;
    // Both questions for all rows of a request, empty where none of them can lie there.
    LateRequestRows late_request_rows(const TimeframeAggregator&, const std::string& timeframe, bool ahead) const;
    // Whether the run can have such a row, and whether the next one of its history from `ms` on is one.
    bool has_late_rows(bool by_hours = false) const;
    bool goes_on_from(std::int64_t ms) const;
    // Whether passed_early_close is known to have nothing for a row of the history, without a look at the calendar.
    bool ahead_of_early_close(std::int64_t row_ms) const noexcept;
    // The early close that a row lies behind, also one at that close itself. Nothing for the print
    // there, which belongs to its day and to the bars that this close cuts short, as at the usual one
    // (TradingCalendarScope::closing_print), nor on an extended chart, whose days have every row. To a
    // bar of whole hours the latter are late rows as well, and it asks with `by_hours`, here and in has_late_rows.
    std::optional<std::int64_t> passed_early_close(std::int64_t row_ms, bool by_hours = false) const;
    // aggregate_request_input for the requests of a script. A row behind an early close goes by
    // late_request_bar. Over history the chart bar that reaches that close shows a bar of whole
    // hours with all of its rows, as recorded on TradingView: its last row brings the later ones
    // along, and they are passed over in their own turn. A live run doesn't know them. It gives
    // the bar out at the close, and with each of them once more. `ahead`: a request with lookahead.
    AggregatedBar take_request_input(TimeframeAggregator&, const Bar& row, const std::string& input,
                                     const std::string& target, bool ahead, std::optional<int64_t> next,
                                     std::optional<int64_t> caller_close, bool confirmed,
                                     const SessionDates& dates, const std::string& timezone,
                                     const std::string& session, bool open_is_held = false,
                                     internal::KeptPeriods* kept = nullptr,
                                     const CallingBar* calling = nullptr);
    // Whether a row of a request finer than the chart waits until the script has run on the chart
    // bar that opens at `chart_open`. One that opens before an early close reads only finer bars
    // that open before it, too, as recorded on TradingView on a chart of 60 minutes with rows of
    // 15. The later ones only move the request's own history on.
    bool waits_for_chart_bar(const TimeframeAggregator&, const std::string& timeframe,
                             std::int64_t row_ms, std::int64_t chart_open) const;
    // The same for a row that the run feeds now or has held back.
    bool waits_for_chart_bar(const SecurityEvalState&, std::int64_t row_ms) const;
    // The same for a request made during the run, on the chart bar that holds the row if none is
    // named. The rows of an array wait whose bars it doesn't show, and `chart_open` is what
    // behind_days_close takes for the bar that asks. With lookahead it is the chart bar's first row.
    bool waits_for_chart_bar(PineRuntimeSecurityCursor&, std::int64_t row_ms,
                             std::optional<std::int64_t> chart_open = std::nullopt) const;
    // Whether the row is one of an evening alone (evening_bar) that the exchange's own days stamp behind the
    // hours. A chart of weeks or months that the run joins from its rows is over with these hours, so a requested
    // day of that date comes with the next chart bar.
    bool evening_waits(const PineRuntimeSecurityCursor&, std::int64_t row_ms) const;
    // With lookahead a chart bar reads one bar of a finer request, the one that holds its opening. The
    // rows behind that bar wait, as feed_request_row holds back those of a registered request, and
    // where none holds the opening all rows do. `chart_stamp` names a chart bar beside a second feed.
    bool waits_behind_first_bar(PineRuntimeSecurityCursor&, std::int64_t row_ms, std::int64_t first_row_ms,
                                std::optional<std::int64_t> chart_stamp = std::nullopt) const;
    // The rows of history that a request of this input takes, without those of a forming chart
    // bar: the bars before that one don't know them. Beside a finer input the chart's timeframe
    // means the bars that were handed in (chart_bar_rows).
    PineScheduler::InputView known_request_rows(const std::string& input) const;
    // The first of them behind `row_ms`, none if there is no later one. Beside a feed a chart bar that
    // has no row there counts as one itself in a request that isn't finer (feed_chart_bar_without_rows).
    const Bar* known_row_behind(const std::string& input, const std::string& timeframe, std::int64_t row_ms) const;
    // Whether the bar that asks, with the row at `row_ms`, reaches `close` and doesn't hold the row at
    // `next_ms`: the chart bar, or inside another request the bar of that one.
    bool chart_bar_ends_between(std::int64_t row_ms, std::int64_t next_ms, std::int64_t close,
                                std::optional<std::int64_t> caller_close) const;
    // Recorded on TradingView, on a chart within the day with early and late bars: a requested
    // day, week or month holds the regular hours alone. It opens with them and ends with its last
    // late bar. A run without `regular_hours` doesn't know them, and every bar counts there. A
    // request inside one of minutes is on a chart within the day, whatever the run's own chart is.
    // `asks` is the timeframe of the bar that asks for it. None: the one that asks now.
    bool takes_regular_hours(CalendarPeriod period, const std::string* asks = nullptr) const;
    bool on_chart_within_day(const std::string* asks) const;
    // A run that doesn't know them can have the exchange's own bars, stamped where they open and so behind
    // the first rows of their day. The requested bar that holds `ms` then shows from this stamp on, or
    // from `ms` on if that is later. None where the stamp is only a date, the opening itself or that of a
    // later part of the hours, and where it lies between two sessions or on a date without trading before.
    // None in a file, either, whose bars open ahead of their stamps (NativeSecurityFeed::ahead_of_stamps).
    // On a chart of days first_day_on_file answers alone.
    std::optional<std::int64_t> shown_by_stamp(CalendarPeriod period, std::int64_t ms,
                                               const std::string* asks = nullptr) const;
    // The same for a week or a month that begins with dates for which the file of days has no bar
    // (NativeSecurityFeed::alone). They are in it, so the one before is over by then. But its own first bar on file
    // opens behind them, and it shows from there on. None for any other week or month, and none where the file cuts
    // these at its stamps (NativeSecurityFeed::own_periods).
    std::optional<std::int64_t> first_day_on_file(CalendarPeriod period, std::int64_t ms) const;
    // The same on any chart and in any run. On a chart of several days, of weeks or of months the last
    // requested bar shows that isn't stamped behind the chart bar's own opening.
    std::optional<std::int64_t> opened_by_stamp(CalendarPeriod period, std::int64_t ms) const;
    std::optional<std::int64_t> inner_stamp(const NativeSecurityFeed& feed, std::size_t at) const;
    // Where the requested bar counts as open from that opens at `opening`: at its stamp, if that lies
    // behind `chart_open`, where the chart bar opens.
    std::int64_t stamped_opening(const SecurityEvalState& state, std::int64_t opening,
                                 std::int64_t chart_open) const;
    bool shows_by_stamps() const;  // whether a bar on the run's own chart can do so
    // Says once a run that the file from which a request of this timeframe takes its bars cuts its days, weeks or
    // months at another place's midnight, or writes their dates by that place's clock (internal::file_cut). The run
    // dates each bar by the hours of its own market, so the request can show it before its last price was there. And so
    // it can with weeks and months of other days than the exchange's (NativeSecurityFeed::made_of_openings).
    void warn_of_days_cut_elsewhere(const std::string& timeframe) const noexcept;
    // The same of a file whose bars the run counts for another trading day than the one with whose first price they
    // open (NativeSecurityFeed::elsewhere).
    void warn_of_other_openings(const NativeSecurityFeed& file) const;
    // The same on a chart of days where the prices show that the exchange's own weeks or months end inside these days,
    // each behind the stamp of the next one (internal::bar_behind_next_stamp). Without lookahead they show a day too
    // early.
    void warn_of_bars_inside_days(const std::string& timeframe, bool lookahead) const noexcept;
    // Says once a run that a request for days with lookahead can show the day before the chart bar: a week or a month
    // that came in goes by its stamp, and these lie in the pause ahead of the session with which the exchange's own day
    // opens.
    void warn_of_chart_stamps_ahead(const std::string& timeframe) const noexcept;
    // Says once a run that weeks or months which came in bear dates without times and that the run takes some of them
    // for the week or the month behind their date (internal::dated_ahead_of_their_period). Beside the exchange's own
    // bars every request, also one without lookahead, can show prices of that one then.
    void warn_of_chart_dated_by_last_days(const std::string& timeframe) const noexcept;
    // The opening that such a request shows for a bar that opens at `open` by the chart's hours.
    // With lookahead the bar shows from the first chart bar on that opens then or later.
    std::int64_t shown_opening(CalendarPeriod period, std::int64_t open, const std::string* asks = nullptr) const;
    // The same for the bar that `requested` still puts together and that opens at `open`. Beside the regular
    // hours it shows with the day of its first row, as over history: a day off can lie in front of it.
    std::int64_t shown_while_forming(const TimeframeAggregator& requested, std::int64_t open) const;
    // Up to when the inputs open that belong to such a bar of one or several days, from `open` to `end`,
    // for what is asked inside it. Its last date can have none of the regular hours, as a Saturday that
    // trades and that they don't name. That one counts as a day, but has no input in the bar. A date that
    // trades in the evening alone (TradingCalendarScope::holds_evening) ends with that.
    std::int64_t regular_days_end(std::int64_t open, std::int64_t end) const;
    // Where the inputs end of several days with lookahead whose bar is over at `end`. The regular hours can
    // name the last date, and all its rows lie beside them, as a late one alone. It has no input in the bar
    // either, which shows ahead of it.
    std::int64_t before_late_dates(std::int64_t end) const;
    // The same for a bar of weeks or months, whose `end` is the last close by the hours. A date behind it
    // that these leave out, such as a Saturday, belongs to the bar as well if it trades, also in the evening
    // alone. One that goes on into the next date belongs to the bar behind where dates_go_on(), and beside
    // the exchange's own bar. With lookahead no date of a later week or month does, also where the exchange's
    // bars leave it out and so count its rows for this one. Its own weeks from Sunday on have all their dates.
    // On an extended chart that goes by these bars none does without lookahead either. The exchange's own weeks
    // can say otherwise.
    std::int64_t weeks_end(std::int64_t open, std::int64_t end) const;
    // Whether the request whose bar runs now has lookahead, and so shows that bar ahead of its end.
    bool calling_looks_ahead() const;
    // Whether a date that goes on into the next one (TradingPeriod::ExtraDay) counts for that one's week and
    // month in what runs now. On a chart of days, weeks or months it does, as the chart's own bar goes on. A
    // request inside another one is on a chart of that one's timeframe: a requested day goes on as well, and
    // a week or a month does so with lookahead or in the timeframe of its own chart, if that one does.
    bool dates_go_on() const;
    // So where they do, a bar at `bar_ms` that opens with such a date is the next one's, for its day, its week and
    // its month. A week and a month open with the dates ahead of their first one that go on into it, and they
    // close with the last date that doesn't go on.
    std::int64_t counted_as_next(std::int64_t bar_ms, const std::string& tz, const std::string& session) const;
    std::int64_t weeks_opening(std::int64_t open) const;
    std::int64_t weeks_close(std::int64_t close) const;
    // Where the chart bar opens that reads it now. The bar's first rows can be missing.
    std::int64_t chart_opening(const SecurityEvalState&) const;
    // The step of a row that such a request takes no price from. Behind the bar's first row it
    // becomes one at the last price without volume, which tells how far the bar has come. Before
    // that the answer is what it comes to instead: nothing, or the end of the bar before.
    std::optional<AggregatedBar> beside_regular_hours(
        TimeframeAggregator&, Bar& row, const std::string& rows, const std::string& timeframe,
        int warned_site, std::optional<std::int64_t> previous = std::nullopt);
    // Of the rows in such a range those that the regular hours hold, or leave out, as they do the
    // one at `row_ms`. A requested bar only counts the ones that they leave out.
    MergeRange within_regular_hours(MergeRange range, CalendarPeriod period, std::int64_t row_ms,
                                    const std::string& rows) const;
    // Completes the requested bar that its last input left open or, from trades, has ended.
    void finish_pending_request_bar(SecurityEvalState&, bool ended = false);
    // Pine's evaluator step for one request.security site and one evaluator
    // input bar: the kernel's aggregation, native-bar substitution and
    // dispatch primitives, composed under TradingView's publication rules
    // (src/source/pine_security_eval.cpp).
    void pine_feed_security_eval_state(SecurityEvalState& state, const Bar& input_bar,
                                       bool calling_bar_complete, std::optional<int64_t> next_ms,
                                       std::optional<int64_t> close_ms = std::nullopt, bool input_runs = false);
    // Whether a request steps by the days of the chart's own bars at `ms`.
    bool chart_dates_requests(const internal::TradingCalendarScope& trading_days, int64_t ms) const;
    // Whether these days are in force all the same, and a bar of this request has to leave them out.
    bool leaves_out_chart_days(const TimeframeAggregator& requested, int64_t ms) const;
    // What the calendar answered for the last inputs of a request, and what
    // holds for all the finer bars of one chart bar.
    struct RequestInputs {
        // What a whole step has settled for the bars that follow, up to `rest_until`: each
        // asks for itself, is only counted, joins an array's rows, or does nothing. For
        // finer bars it ends with the chart bar in any case.
        enum class Rest { ask, count, collect, nothing };

        internal::KeptPeriods periods;
        PineSecurityEvalState* site = nullptr;
        bool served = false;   // the bars that come now are this request's
        bool stepped = false;  // the last whole step got as far as `periods`, and they still stand
        Rest rest = Rest::ask;
        std::int64_t rest_until = 0;
        std::optional<bool> reads_periods;  // reads_request_periods, one answer for the run
        // Where the bucket opens that holds the first finer bar of a chart bar,
        // and up to when that stands for later chart bars.
        int64_t opening = 0, opening_until = std::numeric_limits<int64_t>::min();
        // Later rows before this surely lie in the same requested bar (opens_later_period).
        int64_t same_bar_until = std::numeric_limits<int64_t>::min();
        // The request takes the chart's bars as they are, and none of the run's inputs
        // (takes_whole_chart_bars). The second one is the first of them that is still to come.
        bool by_chart_bars = false;
        std::size_t next_chart_bar = 0;

        // A bar from here on takes a whole step in any case.
        int64_t settled_until() const {
            if (rest != Rest::ask) return rest_until;
            return site->lookahead_on ? std::numeric_limits<int64_t>::min() : periods.merges.until;
        }
    };
    RequestInputs& request_inputs(const SecurityEvalState& state) {
        const auto at = static_cast<std::size_t>(&state - security_eval_states_.data());
        if (at >= request_inputs_.size()) request_inputs_.resize(security_eval_states_.size());
        return request_inputs_[at];
    }
    // Whether an input only merges into the bucket in progress.
    static bool joins_bucket(const SecurityEvalState& state, const RequestInputs& request, const Bar& bar,
                             std::optional<int64_t> next) {
        return next && *next > bar.timestamp && state.aggregator.merges(request.periods.merges, *next);
    }
    // The step of an input that only merges into the bucket in progress. False,
    // and nothing done, when the input takes the whole step. With lookahead it
    // always does: the expression reads the bucket after each input.
    bool merge_request_input(SecurityEvalState& state, const RequestInputs& request, const Bar& bar,
                             bool calling_bar_complete, std::optional<int64_t> next) {
        if (request.site->lookahead_on || !joins_bucket(state, request, bar, next)
            || (calling_bar_complete && request.site->calling_close_completes_partial)) return false;
        ++state.feed_count;
        state.current_bar = request.periods.merges.counted ? state.aggregator.count_bars(1)
                                                           : state.aggregator.merge(bar);
        state.current_sub_bar_count = state.aggregator.merged_bars();
        clear_gapped_request(state, *request.site);
        return true;
    }
    // With gaps on an input that completes no requested bar takes the value away, but not
    // one that an earlier input of the same chart bar has brought. Where a requested bar can
    // close before the chart bar does, it is taken away when the chart bar opens
    // (begin_request_slice).
    void clear_gapped_request(const SecurityEvalState& state, const PineSecurityEvalState& pine) {
        if (pine.gaps_on && !pine.calling_close_completes_partial && !brought_by_chart_bar(pine))
            clear_security(state.sec_id);
    }
    // Whether an earlier input of the chart bar has brought the value of a request with gaps.
    static bool brought_by_chart_bar(const PineSecurityEvalState& pine) {
        const auto& last = pine.last_request_delivery;
        return pine.gaps_on && !pine.lookahead_on && last.actual_complete
            && last.requested_slot > pine.slot_before_chart;
    }
    // merge_request_input for a later bar of a chart bar, or for the chart's next one, with
    // all that an earlier one has settled.
    bool feed_settled_input(SecurityEvalState& state, const RequestInputs& request, const Bar& bar,
                            bool calling_bar_complete, std::optional<int64_t> next) {
        switch (request.rest) {
        case RequestInputs::Rest::ask:
            return request.stepped && merge_request_input(state, request, bar, calling_bar_complete, next);
        case RequestInputs::Rest::count:
            if (bar.timestamp >= request.rest_until) return false;
            ++state.feed_count;
            ++state.current_sub_bar_count;
            return true;
        case RequestInputs::Rest::collect:
            request.site->lower_tf_input_buffer.push_back(bar);
            return true;
        case RequestInputs::Rest::nothing:
            return bar.timestamp < request.rest_until;
        }
        return false;
    }
    // Hands over several finer bars at once: those from `first` on, up to `last`, that no
    // request needs a whole step for. Returns the first one that is left.
    std::size_t feed_settled_inputs(const Bar* bars, std::size_t first, std::size_t last);
    // A chart bar opens with the row at `first_row_ms`. The period that holds this
    // row is the one that a longer request with lookahead reads on the whole chart
    // bar. With gaps on its value is taken away here, and dispatch_pine_request takes
    // away what an earlier chart bar took first. So it does without lookahead, where the
    // same bar can come again with a later row. A finer bar keeps its value here if no
    // chart bar has shown it yet: it is the last one before the opening of this one.
    void begin_request_chart_bar(SecurityEvalState&, std::int64_t first_row_ms);
    // Whether a longer or a finer bar has its value only on the chart bar that takes it
    // first: with lookahead and gaps on.
    bool shows_bar_once(const SecurityEvalState&) const;
    void dispatch_partial_request(SecurityEvalState&, Bar, bool ends_with_input = false);
    // A fixed request longer than the chart's timeframe and no multiple of it:
    // one of its periods can end inside a chart bar.
    bool straddles_chart_bars(const std::string& timeframe) const;
    bool straddles_chart_bars(std::int64_t seconds) const;
    // Whether a longer bar can open inside a chart bar: one of such a request, or any on a
    // chart of several days, weeks or months.
    bool opens_inside_chart_bars(const std::string& timeframe) const;
    // Whether the chart's bars are part of a longer one of this timeframe. As recorded on
    // TradingView, seven days on a chart of weeks are read as a longer timeframe, too: they last
    // as long as the chart bar and begin inside it. The run has to know the days for that.
    bool longer_than_chart(const std::string& timeframe) const;
    // Whether such a longer bar can end inside a chart bar of several days, weeks or months, as a
    // month does in a week, and a second feed has the rows that tell where. Two weeks end with a
    // week, and a chart bar of a day or less lies in one day, in one week and in one month.
    bool cuts_chart_bars(const std::string& timeframe) const;
    // Whether the run has the chart's own bars beside a finer input (has_chart_bars) and
    // whole ones fill each bar of this timeframe. They have the chart's prices, and the input
    // only the way inside them. So a request takes them, as on a chart whose bars are the input.
    bool takes_whole_chart_bars(const std::string& timeframe) const;
    // Whether a request that straddles chart bars, registered or known only during the run, takes
    // its periods from the run's finer rows through read_request_periods.
    bool reads_request_periods(const std::string& timeframe, bool lookahead) const;
    // The same for a registered request, worked out once a run. Inside another request's
    // delivery, or once a native feed has changed, the answer can differ and isn't kept.
    bool reads_request_periods(const SecurityEvalState& state, RequestInputs& request) const {
        if (!request_delivery_stack_.empty() || native_security_feeds_changed_)
            return reads_request_periods(state.tf, request.site->lookahead_on);
        if (!request.reads_periods) request.reads_periods = reads_request_periods(state.tf, request.site->lookahead_on);
        return *request.reads_periods;
    }
    // The timeframe of the rows that a request known only during the run groups.
    // Inside a registered request these are the finer rows where the run's own
    // do not divide it. The chart's own bars go first (takes_whole_chart_bars).
    const std::string& runtime_request_rows(const std::string& timeframe, bool lookahead) const;
    // One chart bar's step. Without lookahead it publishes the periods that
    // have ended by the chart bar's end. With lookahead it goes on to the
    // period that holds the chart bar's start, up to that period's last row.
    // The rows are the finest that the run has. A chart bar without a row there
    // counts as one row, and where the run has no row at all an official bar of
    // the period stands. `stamp` is the time of the chart
    // bar's first input and `published` where the period opens that came last.
    // `site` is the request's own number for the run's warnings, or -1.
    // Returns how many rows it read.
    std::size_t read_request_periods(TimeframeAggregator&, int site, const std::string& timeframe,
                                     bool lookahead, std::size_t& next_row,
                                     std::optional<std::int64_t> published, std::int64_t stamp,
                                     const native_calendar::NativeInterval& chart,
                                     const std::function<void(const AggregatedBar&)>& publish);
    // That chart bar, up to its last input (NativeExecutionConsumer::script_inputs). The chart's own
    // bars can lie off the grid of the usual hours, by which the run's calendar goes: as they come, or
    // on a day that a list of all trading days opens at another time. Each of them opens at its stamp.
    std::optional<native_calendar::NativeInterval> chart_bar_inputs(std::int64_t stamp) const;
    // The installed official bars of a timeframe, or null.
    const std::vector<Bar>* official_bars(const std::string& timeframe) const;
    // Up to when the official bar that opens at `open` has the run's rows: where the next one opens. Behind
    // the last one the rows themselves show that (open_native_feeds), if they are shorter than a day.
    std::int64_t official_bar_until(const std::string& timeframe, std::int64_t open) const;
    bool pine_native_fixed_security_clock(const SecurityEvalState&) const;
    void pine_begin_native_fixed_chart(SecurityEvalState&, std::int64_t chart_open);
    void pine_drain_native_fixed_security(SecurityEvalState&, std::int64_t horizon_ms,
        std::int64_t input_ms = 0, std::optional<std::int64_t> next_input_ms = std::nullopt);
    void scheduler_finish_native_fixed_security(const Bar& chart_bar);
    // The site's Pine semantics; a sec_id registered outside this host's
    // register_security_eval (none today) reads as a plain site.
    PineSecurityEvalState& pine_security_state(int sec_id) {
        return pine_security_states_[sec_id];
    }
    const PineSecurityEvalState& pine_security_state(int sec_id) const {
        static const PineSecurityEvalState plain{};
        const auto found = pine_security_states_.find(sec_id);
        return found == pine_security_states_.end() ? plain : found->second;
    }
    // Drops the entries of sec_ids the evaluator registry no longer holds.
    void prune_pine_security_states();
    // True if a native request feed with bars has the daily period.
    bool has_native_daily_feed() const;
    // The days by which weeks and months go beside that feed, or null where these are the chart's days
    // (NativeSecurityFeed::days_of_weeks).
    const NativeDayPartition* days_of_weeks() const;
    // Whether a file of the exchange gives this timeframe its prices: its own bars, or those of days for a
    // week or a month. So do single months for several of them (joined_months), if the file lacks none ahead of the
    // last such bar. Several days are counted from the run's rows alone.
    bool prices_on_file(const std::string& timeframe) const;
    std::shared_ptr<TimeframeAggregator::PeriodSource> counted_date_source(
        MultiDayFeeds& feeds, const std::string& timeframe) const;
    // Where the last bar ends that was handed in for a chart of so many days, if it is out of step with the count
    // `dates`, and where the one behind it does if that isn't for the count to say.
    std::pair<std::int64_t, std::optional<std::int64_t>> end_of_given_chart(
        TimeframeAggregator::PeriodSource& dates, int days) const;
    // Whether each of these bars has the first rows of one of the periods of this count.
    bool fits_given_chart(TimeframeAggregator::PeriodSource& count) const;
    void install_trading_periods(TimeframeAggregator&, const std::string& timeframe) const;
    // The exchange's own bars say how far each day, week or month goes, for a request known only
    // during the run as for the others (prepare_native_security_feeds).
    void install_official_periods(PineRuntimeSecurityCursor&) const;
    // Without lookahead a week or a month on file that closes with trading on a date told as off is over with that
    // trading, and not with the day before (NativeSecurityFeed::late_ends). With lookahead the lists alone say to
    // which week a date belongs.
    void install_late_ends(TimeframeAggregator&, const std::string& timeframe) const;
    // And a bar that the rows of such a request have made takes the prices of the exchange's own one, or for
    // a week or a month without any those of its days (substitute_native_security_bar). In the chart's own
    // timeframe those count that open in the chart bar (publish_native_intrabar_requests).
    void take_official_prices(const PineRuntimeSecurityCursor&, Bar& bar) const;
    // The bar of this file that a request of the chart's own timeframe shows with lookahead on the chart bar that opens
    // at `chart_open`: the one that holds its first row (NativeSecurityFeed::lasting). Null where the hours end them.
    const SessionDates::value_type* shown_ahead_on_file(const NativeSecurityFeed&, std::int64_t chart_open) const;
    // The bars on file for the chart's own week or month with this stamp, where the file stamps it at another time. The
    // dates tell which belong together. Stamps at closes leave that open, so there is none. Nothing for other charts.
    std::optional<std::pair<const Bar*, const Bar*>> own_period_on_file(const std::vector<Bar>& file,
                                                                        std::int64_t stamp) const;
    // The bar on file for this day of the chart, where the file stamps it behind the chart bar. The night of a day can
    // open ahead of a day off that nobody told, and by the hours it counts for that one. Then the day's own bar opens
    // on a later evening by them, at the price of the chart bar and ahead of the next one. Null for other chart bars.
    const Bar* own_day_on_file(const std::vector<Bar>& file, const Bar& chart) const;
    // From when on the exchange's daily bars are still to come, where they go on behind the last row of a replay: from
    // the end of that row's own day. None where the file ends with the data, in a live run and beside longer rows. No
    // request shows a day that opens there, but for a week or a month with lookahead, which the data end inside.
    std::optional<std::int64_t> data_end_on_file(const std::vector<Bar>& days) const;
    // So far a request for a day reads the file at most, which it would read up to `until` by the hours. By them the
    // last chart bar can last beyond the data, as a Saturday that nobody told does to Monday's close.
    std::int64_t within_data(const std::vector<Bar>& file, const std::string& timeframe, bool lookahead,
                             std::int64_t until) const;
    // And a finished week or month without lookahead ends with the last day before that. By the hours the week of a
    // Friday is over, and a Saturday on file behind it can be one of its days.
    void leave_out_later_days(const SecurityEvalState&, Bar& bar) const;
    // Whether these daily bars can have such a day: the data end with the last day of a week or a month by the hours,
    // and the file goes on ahead of the next one.
    bool holds_later_day(const std::string& timeframe, const std::vector<Bar>& days) const;
    // On a chart of days beside a finer second feed, a finished bar of several days has the prices of the
    // chart's own days, as a week and a month have them. Recorded on TradingView.
    void take_chart_days(const SecurityEvalState&, Bar& bar) const;
    // Whether such a request of the chart's own timeframe reads this chart bar beside a file within the day: one
    // that is in the file or that it lacks (lacks_chart_bar), but no other one, such as a late bar beside a file
    // of the regular hours. There `chart` becomes the file's last bar before it, if that hasn't been read yet.
    bool reads_beside_file(const PineRuntimeSecurityCursor&, Bar& chart);
    // The exchange's own bars from before the run's first row come first.
    void feed_earlier_official_bars(PineRuntimeSecurityCursor&, const PineRuntimeSecurityCursor::Delivery&);
    // Whether such bars of its very timeframe are all that a request known only during the run has: every row of
    // the run is longer. Then it reads them as a registered one does (reads_file_until), for the chart bar that
    // the input at `input_ms` begins. A chart bar without any input (`own_bar`) opens there itself.
    bool reads_file_alone(const PineRuntimeSecurityCursor&) const;
    void feed_from_file(PineRuntimeSecurityCursor&, std::int64_t input_ms, bool own_bar,
                        const std::function<void()>& begin_chart, const PineRuntimeSecurityCursor::Delivery&);
    // On a chart of days, weeks or months that the run joins, a bar on file can last to the next stamp, inside the next
    // chart bar (NativeSecurityFeed::own_periods and cut_days), or a day over the chart bar of a holiday to the end of
    // the next one (late_ends). There a request of the chart's own timeframe shows it, as a registered one does
    // (publish_native_intrabar_requests). False for any other request, and where the chart bar that opens at
    // `chart_open` reads itself. The input at `row_ms` is one of it.
    bool feed_own_periods(PineRuntimeSecurityCursor&, std::int64_t row_ms, std::int64_t chart_open,
                          const PineRuntimeSecurityCursor::Delivery&);
    // The exchange's own week or month in the chart's timeframe that isn't over with the chart bar which the run joins
    // up to `until`. The file's next one opens behind a date that the hours leave out then, such as a Saturday that
    // nobody told, or behind one that the run was told is off and that trades all the same. The run counts this date
    // for its next chart bar. A request without lookahead shows the file's bar with that chart bar, ahead of that one's
    // own. Null for any other bar, also for one without another high, low or close than the chart bar has.
    const Bar* goes_on_behind_chart_bar(const NativeSecurityFeed&, std::int64_t until) const;
    // Whether such a bar keeps a request known only during the run from showing anything new on the chart bar from
    // `open` to `until`. One that has waited for this chart bar comes first, with the input at `row_ms` that begins it.
    bool waits_beside_file(PineRuntimeSecurityCursor&, std::int64_t row_ms, std::int64_t open, std::int64_t until,
                           const PineRuntimeSecurityCursor::Delivery&);
    // All that a request known only during the run has from its timeframe and from the run.
    // `rows` is the timeframe of the rows that it groups; without it each row is one of its bars.
    void bind_runtime_security_cursor(PineRuntimeSecurityCursor&, const std::string* rows) const;
    // Notes the date of a live row that trades although the hours or a list leave it
    // out. True if it is new: it can open a period of several days early.
    bool note_live_date(std::int64_t ms) const;
    void set_request_data_start(std::int64_t origin);
    void begin_data_with_their_date_on_file();
    static int request_clock_seconds(const std::string& timeframe) noexcept;
    static void apply_heikin_ashi(Bar& bar, bool complete, bool& seeded,
                                  double& previous_open, double& previous_close);
    // Compare requested opens, never the closes or the timestamps of later
    // children.
    bool outside_request_data(int64_t open) const noexcept {
        return open < security_data_start_ms_;
    }
    // `ahead`: with lookahead, or the chart's own bar. Then a date can go on into the next one (ExtraDay)
    // on a chart of days or longer.
    int64_t requested_open_ms(const std::string& timeframe, int64_t input_ms,
                              const TimeframeAggregator* aggregator, bool ahead) const;
    bool request_input_excluded(const std::string& timeframe, int64_t input_ms,
                                const TimeframeAggregator* aggregator, bool ahead, bool begun) const;
    bool request_input_excluded(const SecurityEvalState&, int64_t input_ms) const;
    // The same for inputs that go forward in time: `excluded` keeps a yes for those
    // that surely belong to the same requested period.
    bool request_input_excluded(const SecurityEvalState&, int64_t input_ms, internal::BarGrid& excluded) const;
    bool request_input_excluded(const std::string& timeframe, int64_t input_ms, const TimeframeAggregator* aggregator,
                                bool ahead, bool begun, internal::BarGrid& excluded) const;
    bool request_input_excluded(PineRuntimeSecurityCursor&, int64_t input_ms) const;
    int64_t same_period_until(const std::string& timeframe, int64_t input_ms, int64_t open) const;
    // However it is written: "D" and "1D" are one timeframe. An empty text is the chart's.
    bool is_chart_timeframe(const std::string& timeframe) const;
    // A request of the chart's own bars has no bar before the script's first one.
    bool request_waits_for_script(const SecurityEvalState&) const;
    // Requests stepped by the kernel use the same EMA seed as those stepped here.
    SecurityEvalAmbient security_eval_ambient(const SecurityEvalState&) const override;
    void scheduler_record_range_end(const Bar&);
    void record_applied_range_end();
    void present_report(ReportC*) const override;
    void present_metrics(pf_metrics_t&) const override;
    // Pine presentation re-marks owning trade/equity arrays, including an
    // unbound host's future terminal quote. No bounded-state adapter exists.
    // Only in a running run does it present the held point alone.
    bool report_presenter_supports_non_full() const noexcept override;
    bool report_terminal_quote_eligible() const;
    std::int64_t report_quote_time_ms_ = -1;
    double report_quote_close_ = std::numeric_limits<double>::quiet_NaN();
    // One report point per published source slot. The kernel records it
    // (NativeReportPolicy::KernelRecordedAtHostMarks); this host owns only
    // the Pine cadence that says where the points fall.
    void scheduler_mark_report_point(std::int64_t script_bar_ts);
    // A closing calculation marks the curve after the bar's orders settle.
    void scheduler_mark_curve_point(std::int64_t script_bar_ts);
    void scheduler_record_broker_hash();
    void capture_script_continuation_hash();
    // Notes the script bar being published. SessionWords answers its
    // flags, as those of a request, when a script first reads one; they are
    // kept until the next bar is noted.
    void scheduler_update_session_state();
    // Keeps the first date with bars in the hours that these don't name, and warns of it once the
    // script requests a day or several, or with hours of several entries a week or a month, too.
    void note_unnamed_day(std::int64_t at);
    void warn_of_unnamed_day(bool live = false) const noexcept;
    bool hears_of_unnamed_day(CalendarPeriod period) const noexcept;
    // Says the same code where the data end on such a date and a night stands apart from the day. No row tells yet for
    // which date its bars count. So a requested week or month that looks `ahead` can hold the last prices too early:
    // those of a night in front of days off without a row, which the hours give to the first of these, or those of the
    // date itself, if the exchange's own last bar of days can be its bar as well as the next one's.
    void warn_of_open_end(const std::string& timeframe, bool ahead) const noexcept;
    // Warns once where the run makes weeks or months of this timeframe from daily bars, and one of these can be that of
    // a day off that nobody told or of the day behind it, in two different ones. Only the user knows which. So it does
    // on a chart of weeks or months that is run from such bars, if a request for days that doesn't look `ahead` shows
    // the exchange's daily bar at the end of the one, and that one doesn't close with it.
    void warn_of_open_days(const std::string& timeframe, bool ahead = false) const noexcept;
    // Warns once where the list of all trading days begins behind the first bar and the chart or a request has several
    // days, weeks or months. The dates ahead of it count by the hours, also one that was off, unless somebody named it.
    void warn_of_late_list(const std::string& timeframe) const noexcept;
    // Warns once where that list leaves out a trading day between two others, and the run's bars show it, or the
    // exchange's days beside bars of several days, weeks or months. Where nothing asks for days it isn't called.
    void warn_of_unlisted_days() const noexcept;
    // Warns once of the dates that the hours name, on which no row came by day and of which nobody has spoken, as far
    // as something that the script asks for can be wrong there (look_for_untold_days has the rule). Called with every
    // timeframe that it asks for and how it asks (`by`): a request and the chart count alike, by_clock is for time()
    // and time_close(), and 0 for timeframe.change(). Each one of a day or longer takes one look, with all that were
    // asked before it, and every other question costs no more than this test.
    void warn_of_untold_days(const std::string& timeframe, int by = ChartClock::by_request) const noexcept {
        const bool first = !chart_clock_.asked_days && !chart_clock_.asked_months;
        if (foreign_context_ || !asks_anew(timeframe, by)) return;
        if (first) {
            warn_of_ended_list();
            look_for_holidays_with_bars();
        }
        look_for_untold_days();
    }
    void warn_of_untold_days() const noexcept {  // the script asks for a day
        if (!(chart_clock_.asked_days & ChartClock::one_day)) warn_of_untold_days("D");
    }
    void look_for_untold_days() const noexcept;
    // Warns once where the chart's bars came in as several days each, the script requests a day or longer, and nobody
    // has named the days off. Such a bar doesn't show one inside it.
    void warn_of_unnamed_days_off(const std::string& timeframe) const noexcept;
    // Warns once where dates of the history look like holidays whose bars the exchange counts for its next trading day,
    // and nobody has named them.
    void look_for_holidays_with_bars() const noexcept;
    // Warns once where the list of all trading days ends ahead of the newest row: the one that opens `live`, or else the
    // last one of the history. Behind that list the dates count by the usual hours.
    void warn_of_ended_list(std::optional<std::int64_t> live = std::nullopt) const noexcept;
    // A live row opens at `ms`. If it is the first one behind such a date, the run says so, unless it has already.
    void hear_of_untold_day(std::int64_t ms) const noexcept;
    // Or on a date that the hours leave out, such as a Saturday, and nobody has said that it trades.
    void hear_of_unnamed_day(std::int64_t ms) const noexcept;
    bool profile_tells_of(std::int64_t date) const;  // whether a market profile's list of days off reaches this date
    // The other way out where a warning asks for all days off. Nothing for a run that has the days of a profile.
    const char* or_by_profile() const {
        return is_na(get_syminfo_metadata("days_off_until"))
            ? ", or take a market profile that has them (--market-profile)" : "";
    }
    // Keeps a timeframe of a day or longer among those that the script has asked for. True where it wasn't yet.
    bool asks_anew(const std::string& timeframe, int by) const noexcept {
        int count = 0;
        for (const char sign : timeframe) {
            if (sign == 'D' || sign == 'W' || sign == 'M') {
                const int place = std::min(std::max(count, 1), 12) - 1;
                int days = by;
                if (sign == 'D') days = count > 1 ? ChartClock::several_days : ChartClock::one_day;
                if (sign == 'W') days |= ChartClock::one_week << place;
                const int months = sign == 'M' ? 1 << place : 0;
                auto& kept = chart_clock_;
                if ((kept.asked_days & days) == days && (kept.asked_months & months) == months) return false;
                kept.asked_days = static_cast<std::uint16_t>(kept.asked_days | days);
                kept.asked_months = static_cast<std::uint16_t>(kept.asked_months | months);
                return true;
            }
            if (sign < '0' || sign > '9') break;
            count = std::min(10 * count + (sign - '0'), 1000);
        }
        return false;
    }
    // Warns once where the run was told that the chart has early and late trading and its file shows none: on twenty
    // days or more no bar opens outside the regular hours. Where nobody knows these hours it says nothing.
    void warn_of_regular_bars_alone() const noexcept;
    // Warns once where the script reads session.islastbar and a day that nobody has named has no bar with it, since
    // its bars stop ahead of the end. Behind the last row of a history it looks through all days that are over.
    // `live`: at the one before the bar at work, if that begins another date.
    void warn_of_days_without_last_bar(bool live = false) const noexcept;
    // Warns once where the script has asked for the date or the clock of a chart bar of days, weeks or months, and by
    // the exchange's clock most of these bars are stamped on another date than the one on which they open.
    void warn_of_stamps_on_another_date() const noexcept;
    // Says once that a file of weeks or months bears dates and no times, and not that of the first day of what each bar
    // holds (NativeSecurityFeed::dated_elsewhere).
    void warn_of_dated_periods(const NativeSecurityFeed& feed) const noexcept;
    // Warns once of dates on which the chart can have shown another symbol from after its own market had closed, since
    // nobody told the run of an early close or a day off that the rows show.
    void warn_beside_untold_days(const ForeignSecuritySite& site) const noexcept;
    const SessionFlags& chart_session_flags() const;
    // The words of any chart bar, with the bar in front of it, and those of any bar of the timeframe being read.
    SessionFlags words_of_chart_bar(const NativeDecisionContext& bar, std::optional<std::int64_t> before) const;
    SessionFlags words_of_bar(SessionWords&, std::int64_t open, std::int64_t width, std::optional<std::int64_t> before,
                              bool of_chart) const;
    // The number of the day that the three daily limits count for this bar: one more where the bar has
    // session.isfirstbar. Ask once a bar.
    std::int64_t limits_day(const NativeDecisionContext& bar) const;
    RequestedSession& requested_session() const;  // of the request being read
    void require_session_hours() const;  // refuses the session flags of a symbol without hours
    const SessionFlags& requested_session_flags(const internal::RequestedBar&) const;
    PineScheduler::InputView requested_input(const ForeignSecuritySite&) const;
    PineScheduler::InputView calendar_input() const;
    // The run's input as the requests read it. A chart bar of a day or longer that came in can be stamped where it
    // ends, or with a date whose trading has begun on the evening before. For the requests it counts from the
    // opening of its trading up to its close (NativeExecutionConsumer::rows_for_requests), and only the word `time`
    // shows the stamp. So all that they compare a row or the chart bar with is read by these three. The
    // second one tells the opening of the row with this stamp, and an opening stays itself.
    PineScheduler::InputView rows_at_openings() const;
    std::int64_t opening_of_row(std::int64_t stamp) const;
    // The opening of the trading for which a stamp at midnight stands, by the hours, the days off and the list of the
    // symbol being read. Beside another symbol the time up to it counts, too: that one can trade then. The days of
    // another symbol with early and late trading have its regular hours alone. Any other stamp stays, and so does one
    // of a symbol without hours.
    std::int64_t opening_of_date(std::int64_t stamp, CalendarPeriod unit) const;
    std::optional<Bar> chart_bar_at_opening() const;  // the one at work, or none before the first
    // The symbol by which these rows are dated: with a date that only they show, such as a Saturday that trades.
    const SymInfo& symbol_of_rows() const;
    // The opening of the chart bar at work where `stamp` is its own, any other time as it is, and that of the row at
    // this place of the history.
    std::int64_t opening_of_script_bar(std::int64_t stamp, std::uint64_t place) const;
    // How the rows that the requests read are stamped.
    internal::RowStamps request_row_stamps() const;
    // The stamp of the row or the chart bar that opens at `open`, where rows_at_openings has moved it, else `open`.
    std::int64_t stamp_of_row(std::int64_t open) const;
    // Where the chart bar that opens at `open` ends, if it is one of several days, weeks or months that came in with
    // its close for a stamp (NativeExecutionConsumer::several_end_at_stamps). A file can count these otherwise than the
    // calendar does, or have a day off at their edge that nobody told. Nothing for any other chart bar.
    std::optional<std::int64_t> stamped_end(std::int64_t open) const;
    // Whether the auxiliary feed has single days, and whether these end at their stamps, beside hours within one date
    // (MultiDayFeeds::aux_days_end).
    bool feed_has_days() const;
    bool feed_days_end_at_stamps() const;
    // The chart's bars that requests are cut by: the run's input, or, where a second
    // feed stands beside a finer input, the chart's own bars (has_chart_bars).
    bool cuts_requests_by_chart_bars() const;
    // Whether the run has these beside a finer input: they were handed in (set_chart_bars), or they cut a second
    // feed. Then the run joins them itself where nobody has handed them in.
    bool has_chart_bars() const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        if (!aux_security_bars_.empty() && cuts_requests_by_chart_bars()) return true;
#endif
        return !chart_bars_.empty();
    }
    struct RequestChart {
        PineScheduler::InputView rows;
        const std::string& timeframe;
    };
    RequestChart request_chart() const;
    // The bars that a request of this timeframe is put together from: the chart's own where it
    // takes them whole (takes_whole_chart_bars), else those of request_chart().
    RequestChart request_chart(const std::string& timeframe) const;
    // The rows that make the bars which a file of the exchange lacks: those of a second feed if the run
    // has one, as for every other request.
    RequestChart rows_beside_file() const;
    // The rows from which a request with lookahead reads a bar of this timeframe to its end: those of
    // request_chart(), or those of the second feed where the bar ends inside a chart bar (cuts_chart_bars).
    // A chart bar for which that feed has no row stands for itself there.
    RequestChart rows_ahead(const std::string& timeframe) const;
    // The rows of rows_beside_file() up to the end of the last chart bar. A second feed can go on behind it.
    PineScheduler::InputView rows_in_chart() const;
    // How many of these rows the chart bars before a forming last one know. That bar is one row of the
    // chart's own, and a second feed (`of_feed`) can have several in it.
    std::size_t known_ahead(PineScheduler::InputView rows, bool of_feed) const;
    // The first of these rows in the chart bar that opens at `chart_open`.
    std::int64_t first_row_ahead(std::int64_t chart_open) const;
    // On a chart of weeks or months several days can last longer than the chart bar in which they begin,
    // as five days do in a week with a day off. With lookahead the script reads them whole, as recorded on
    // TradingView. This is the requested bar in progress with the rows that come for it behind the one at
    // `newest_ms`, over history alone. It is empty where none comes.
    std::optional<Bar> whole_bar_ahead(const TimeframeAggregator&, const std::string& timeframe,
                                       std::int64_t newest_ms) const;
    // The chart's bars over history where the run has them beside a finer input (has_chart_bars). One that
    // nobody handed in is made from its inputs, as the run makes it. But beside a second feed that is done only
    // behind the last one that was handed in: the one that the data leave unfinished has the feed's rows there.
    // Such a bar is stamped with the first date that traded (shown_chart_open), and so is a week or a month that was
    // handed in beside rows of days with another stamp than the opening of its first one.
    PineScheduler::InputView chart_bar_rows() const;
    // The same bars with the openings that the calendar gives them. A second feed is cut there: it can trade on a day
    // that is off for the run's own rows.
    PineScheduler::InputView chart_bar_openings() const;
    // The first ones, or nothing where the bars that were handed in are all of them, and the second ones in
    // `openings`, or nothing where they are the same.
    std::vector<Bar> join_chart_bars(std::vector<Bar>& openings) const;
    // Each week or month that was handed in is the one that opens at its stamp. But rows of days don't show when the
    // market opens a day. So the stamp can also lie inside the first day that the input has for the bar, as midnight of
    // its date does, or Sunday's evening where the hours open a Monday on Friday's. And the night in front of a day off
    // can open it. Gives such bars the times of joined ones in both lists, and answers with the last one's opening.
    std::int64_t place_chart_bars(std::vector<Bar>& rows, std::vector<Bar>& openings) const;
    // The one without any input that the run plays at `open`.
    Bar chart_only_bar(std::int64_t open) const;
    // The number that this chart bar has among them.
    int request_chart_index(const NativeDecisionContext&) const;
    const std::optional<native_calendar::SessionCalendar>& calendar_hours() const;
    std::optional<native_calendar::Timeframe> calendar_frame() const;
    // The selected window's pre-roll capture hooks (src/source/pine_intent_state.hpp):
    // nonvirtual, and no member of this class; the state is the consumer's host
    // state. Begin resets the buffer to the evaluation labelled `label_ms` and
    // opens its capture bracket; it answers false, doing nothing, unless the run is
    // selected and the label precedes the window. Finish records the evaluation's
    // end configuration and closes the bracket. A suppressed pre-roll tail runs no
    // body and clears the buffer to an empty evaluation.
    bool selected_begin_evaluation(std::int64_t label_ms);
    void selected_finish_evaluation() noexcept;
    void selected_clear_suppressed_evaluation(std::int64_t label_ms);
    auto& orders() noexcept { return link_; }
    bool begin_order_command();
    void send_entry(const std::string& id, bool is_long, double limit_price, double stop_price,
                    double qty, const std::string& comment, const std::string& oca_name,
                    int oca_type, int qty_type);
    void send_order(const std::string& id, bool is_long, double qty, double limit_price,
                    double stop_price, const std::string& oca_name, int oca_type,
                    const std::string& comment);
    void send_exit(const std::string& id, const std::string& from_entry, double limit_price,
                   double stop_price, double trail_points, double trail_offset, double trail_price,
                   double qty_percent, const std::string& comment, double qty,
                   const std::string& oca_name, double profit_ticks, double loss_ticks,
                   const std::optional<std::string>& comment_profit,
                   const std::optional<std::string>& comment_loss,
                   const std::optional<std::string>& comment_trailing,
                   const ExitAlertTexts* alerts);
    bool scheduler_coof_enabled() const noexcept {
        return config_.calc_on_order_fills && !config_.calc_on_every_history_tick;
    }
    // The last sentence of a hint about prices from behind an early close, where an order can fill in the chart bar
    // whose calculation sent it, else nothing. Nobody knows ahead of the run whether a script closes with
    // `immediately`, so that doesn't count.
    std::string hint_of_fills_in_own_bar() const;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    bool install_aux_security_feed(const Bar*, int, const std::string&, bool copy);
    void clear_aux_security_chart_ranges();
    // `cuts` are the same chart bars, each with the time from which on the finer rows are its own. `rows_end` is the
    // one from which on they lie behind the last chart bar, where their dates have told it (cut_by_dates).
    void prepare_aux_security_chart_ranges(const Bar*, int, const std::string&, const Bar* cuts,
                                           std::optional<std::int64_t> rows_end);
    // The rows of a feed of days, weeks or months belong to the chart bars by their dates. A file can stamp them at
    // midnight, by the exchange's clock or by UTC, at the opening, also on the evening before, or at the close, and
    // the chart's own bars can have stamps of another kind: no time of day tells whose a row is.
    struct DatedCuts {
        std::vector<Bar> bars;         // the chart's, each with the stamp of its first row
        std::int64_t end;              // the stamp of the first row behind the last of them
        internal::RowStamps stamps;    // how the feed stamps its rows
    };
    DatedCuts cut_by_dates(const ::pineforge::detail::AuxBars& rows, const std::string& rows_tf,
                           const Bar* chart_bars, int n_chart) const;
    // The first trading date of the chart bar that opens at `open`.
    std::int64_t chart_bar_date(std::int64_t open) const;
    std::int64_t aux_security_last_period_ms(std::int64_t open) const;
    // A feed can go on behind the run's own data. Up to when its rows belong to the last chart bar, which opens at
    // `open`: a bar within the day ends where the hours open the next one, also behind a break, and one that the run
    // joins where they open the next row of the run. The days, weeks or months of any other bar tell it.
    std::int64_t last_chart_rows_end(std::int64_t open) const;
    // How many rows of a feed the chart bar with this number knows, whose own ones end before the row `end`. The next
    // one says whether a requested bar is over. Where the run's data end inside that chart bar, nobody knows it yet.
    std::size_t known_feed_rows(const ::pineforge::detail::AuxBars& rows, std::size_t chart_index,
                                std::size_t end) const;
    // The end of the chart bar that opens at `open`, by which its rows end a requested bar.
    std::optional<std::int64_t> aux_security_close_ms(std::int64_t open) const;
    std::optional<std::int64_t> aux_security_calling_close_ms() const;
    // Up to when a row of this feed can open and be the first one of the chart bar that opens at `open`. The first of
    // its rows is at `first_row_ms`. Where a file of days, or the chart's own, stamps dates or closes, a day with the
    // chart bar's first date opens with it, so that with lookahead a week shows its first day. So does the first row
    // of a bar that the run joins (chart_open_beside_feed).
    std::int64_t aux_security_first_row_ms(std::int64_t open, std::int64_t first_row_ms) const;
    // Up to when the rows of a feed come before the first chart bar, which opens at `open` and has the row at
    // `first_row_ms` for its first one. A day at its own close can have the time of that opening for its stamp.
    static std::int64_t rows_before_chart(const std::string& rows_tf, std::int64_t open, std::int64_t first_row_ms) {
        return internal::tf_is_shorter_than_day(rows_tf) ? std::min(open, first_row_ms) : first_row_ms;
    }
    void feed_aux_history(const ::pineforge::detail::AuxBars& bars, int64_t first_chart_open);
    void feed_aux_security_for_chart_bar(int);
    // A chart bar without finer bars counts as one bar, for every kind of request but one that is
    // finer than the chart. `next_open` is where the next chart bar opens.
    void feed_chart_bar_without_rows(std::optional<std::int64_t> next_open);
#endif

    // Registration owns the ordered rows. After pruning, give each site
    // a place in a directory of exactly that many entries. Consecutive
    // numbers land directly on their row. Sparse numbers can share a
    // place; link them through the same entries, without sizing by id.
    template<class Value>
    class RequestSites {
        using Table = std::map<int, Value>;
        using Iterator = typename Table::iterator;
        struct Place {
            Iterator row;
            std::size_t head = 0, next = 0;
        };
        Table rows_;
        std::vector<Place> places_;
        std::size_t bucket(int id) const noexcept {
            const auto key = static_cast<unsigned>(id);
            return key < places_.size() ? key : key % places_.size();
        }
        const Iterator* placed(int id) const noexcept {
            for (auto n = places_[bucket(id)].head; n; n = places_[n - 1].next) {
                const auto& it = places_[n - 1].row;
                if (it->first == id) return &it;
            }
            return nullptr;
        }
    public:
        void prepare() {
            places_.clear();
            places_.resize(rows_.size());
            std::size_t n = 0;
            for (auto it = rows_.begin(); it != rows_.end(); ++it) {
                auto& head = places_[bucket(it->first)].head;
                auto& entry = places_[n++];
                entry.row = it;
                entry.next = head;
                head = n;
            }
        }
        Iterator find(int id) noexcept {
            if (places_.empty()) return rows_.find(id);
            const auto* at = placed(id);
            return at ? *at : rows_.end();
        }
        typename Table::const_iterator find(int id) const noexcept {
            if (places_.empty()) return rows_.find(id);
            if (const auto* at = placed(id)) return *at;
            return rows_.end();
        }
        std::pair<Iterator, bool> try_emplace(int id) {
            auto result = rows_.try_emplace(id);
            if (result.second && !places_.empty()) prepare();
            return result;
        }
        Value& operator[](int id) {
            if (!places_.empty()) {
                if (const auto* at = placed(id)) return (*at)->second;
            }
            return try_emplace(id).first->second;
        }
        Value& at(int id) {
            if (!places_.empty()) {
                if (const auto* pos = placed(id)) return (*pos)->second;
            }
            return rows_.at(id);
        }
        const Value& at(int id) const { return rows_.at(id); }
        Iterator begin() noexcept { return rows_.begin(); }
        typename Table::const_iterator begin() const noexcept { return rows_.begin(); }
        Iterator end() noexcept { return rows_.end(); }
        typename Table::const_iterator end() const noexcept { return rows_.end(); }
        bool empty() const noexcept { return rows_.empty(); }
        std::size_t size() const noexcept { return rows_.size(); }
        std::size_t count(int id) const noexcept { return find(id) != end(); }
        Iterator erase(Iterator it) { places_.clear(); return rows_.erase(it); }
        void clear() noexcept { places_.clear(); rows_.clear(); }
    };

protected:
    // @source-state begin
    PineExecutionAdapter adapter_;
    OrderLink link_{*this};
    PineStrategyConfig config_{};
    StrategyOverrides override_{};
    PineScheduler scheduler_{};
    // Generated strategies use this spelling. The noncopyable host binds
    // it to the symbol itself, including while a requested symbol is active.
    double& syminfo_mintick_ = syminfo_.mintick;
    // Generated strategies still use this source-series spelling directly.
    // The state remains scheduler-owned and is hashed by PineScheduler.
    bool& _src_series_active_;
    Series<double>& _src_open_;
    Series<double>& _src_high_;
    Series<double>& _src_low_;
    Series<double>& _src_close_;
    Series<double>& _src_volume_;
    Series<double>& _src_hl2_;
    Series<double>& _src_hlc3_;
    Series<double>& _src_ohlc4_;
    Series<double>& _src_hlcc4_;
    // Scripts that read the field directly see the same barstate.isconfirmed.
    struct BarConfirmation {
        const PineStrategyHost& host;
        operator bool() const noexcept { return host.is_last_tick(); }
    };
    const BarConfirmation is_last_tick_{*this};
    int source_bar_index_ = -1;
    int source_last_bar_index_ = -1;
    // The last bar of the run's feed, and whether the script stands on it.
    int64_t last_bar_time_ = 0;
    int last_bar_index_ = 0;
    bool barstate_islast_ = false;
    std::uint64_t source_callback_count_ = 0;
    bool history_ticks_set_aside_ = false;  // by a live run where its live bars begin; the next run has them back
    bool source_prepare_failed_ = false;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    ::pineforge::detail::AuxBars aux_security_bars_;
    std::string aux_security_input_tf_;
    ::pineforge::detail::AuxOffsets aux_security_chart_begin_;
    ::pineforge::detail::AuxOffsets aux_security_chart_end_;
    // One word over the four above, so that a state hash doesn't read every
    // auxiliary bar. The first hash after one of them was set takes it (0: not
    // taken), and most runs have no hash. None of the four changes during a run.
    mutable std::uint64_t aux_security_digest_ = 0;
    std::uint64_t aux_security_digest() const;
    // The second, finer feed (pine_aux_finer_security.cpp): the feed, and
    // whether its slice is the one being fed.
    std::shared_ptr<AuxFinerFeed> aux_security_finer_feed_;
    bool aux_security_finer_feeding_ = false;
    bool aux_security_finer_feed_enabled() const noexcept;
    std::uint64_t aux_security_finer_feed_digest() const noexcept;
    bool route_site_to_aux_security_finer_feed(PineSecurityEvalState&,
                                               int requested_seconds) const;
    const std::string& security_site_input_tf(int sec_id,
                                              const std::string& run_input_tf) const;
    // Whether the run can say which rows of the feed each of these bars has, which it plays from days. Not where it
    // counts another number of joined ones than there are, nor where it plays one of them twice.
    bool knows_rows_of_chart_bars(PineScheduler::InputView openings) const;
    // A daily file can stamp the first day of a chart bar inside the hours of the day before. That day has ended the
    // bar in front, and the run plays this bar once more, for the later day alone.
    bool plays_a_bar_twice() const;
    // In hours with a night in front of the day part, one in front of a day off trades right behind the last day of a
    // chart bar. It counts for the next day that trades, so for the next bar, and nobody has to tell the run of the
    // day off. And a bar of several days that was handed in begins with its first day, of which the feed can have rows
    // ahead of its stamp. Gives these bars with such openings, or nothing where the feed has none.
    std::vector<Bar> bars_with_nights_ahead(PineScheduler::InputView openings) const;
    // Rows of weeks or months don't show which days have traded. Those of a feed within the day do, in hours with a
    // night in front of the day part: a night counts for the next day part that has a row, so the one in front of a
    // day off opens the day behind it. A chart within the day has these days from its own rows
    // (prepare_chart_day_partition). Empty where the run's rows are shorter or the feed's as long as a day.
    NativeDayPartition days_on_feed() const;
    // The days by which a request of `timeframe` counts the rows that it is put together from: those that the feed
    // shows, if it reads that one, else the chart's.
    const NativeDayPartition& days_of_rows(const std::string& timeframe) const;
    // Where a feed has days, weeks or months, the answer is the stamp of the first one that the chart holds.
    std::optional<std::int64_t> prepare_aux_security_feed_ranges(const Bar*, int, const std::string&);
    void feed_aux_security_feeds_for_chart_bar(int);
    void feed_aux_security_finer_for_chart_bar(int);
    void release_aux_security_feed_ranges();
#endif
    // Per-sec_id request.security semantics (PineSecurityEvalState), keyed and
    // folded in sec_id order. An entry lives exactly as long as the kernel
    // evaluator state registered under the same sec_id: generated
    // configure_security_evaluators() opens with security_eval_states_.clear(),
    // so the first registration into an empty registry starts this table over.
    RequestSites<PineSecurityEvalState> pine_security_states_;
    // One for each of security_eval_states_, empty when a run begins. Losing
    // them asks the calendar again.
    std::vector<RequestInputs> request_inputs_;
    // What the calendar's answers rested on when the last chart bar, or its
    // finer bars, went to the requests.
    internal::CalendarMark slice_calendar_;
    // Other symbols' data, installed before a run
    // (strategy_set_symbol_feed / _column / _facts, strategy_set_recorded_series)
    // and read by the foreign request sites. The feeds become the projected
    // spec's instrument feeds (keyed by the run-time symbol string and the
    // canonical timeframe spelling), so the kernel digests their bars; the
    // facts and tapes are this host's alone and fold through the digest
    // below, taken whenever they are set (never during a run).
    // AR-R4: one copy of the bytes. A configure the kernel applies takes each
    // feed's bars, closes and column values into its run spec (lent, below);
    // while lent, the directory travels with the bytes. Read both through
    // installed_symbol_feed(i). A door or the next begin copies them back.
    std::vector<NativeInstrumentFeed> symbol_feeds_;
    bool symbol_feeds_lent_ = false;
    std::map<std::string, SymbolFacts> symbol_facts_;
    std::map<std::string, InstalledSeries, std::less<std::string>, SeriesAllocator> recorded_series_;
    std::uint64_t symbol_data_digest_ = 1469598103934665603ULL;
    // The rate and the curve that were supplied for an account in the chart's
    // own currency. A run goes without them, and each begin looks again.
    std::optional<std::pair<double, NativeFxCurve>> unused_rates_;
    // The foreign sites in sec_id order. Generated
    // configure_security_evaluators() registers the sites; on_native_run_begin
    // starts the table over.
    RequestSites<ForeignSecuritySite> foreign_security_sites_;
    // Source-owned caller catalog. Keys are actual producer coordinates
    // (input/body/foreign/runtime); no pointer, label, or rescan-cache
    // position is used as a caller identity.
    RequestCallerIds request_caller_ids_;
    std::vector<RequestChartCaller> request_chart_callers_; // the last two, by opening
    std::uint64_t request_next_caller_ = 1;
    mutable std::uint64_t request_next_runtime_instance_ = 1;
    std::uint64_t request_active_caller_ = 0;
    std::uint64_t request_active_chart_caller_ = 0;
    DeliveryStack request_delivery_stack_;
    // @source-state end
    // Physical input storage outlives a run. Detach before the map dies.
    std::shared_ptr<SeriesAccounting> series_accounting_;
    // Physical copy of names already included in the feed digest.
    using FeedNames = ::pineforge::detail::ScratchSequence<char>;
    std::unique_ptr<FeedNames> lent_names_;
    static bool visit_feed_names(const std::vector<NativeInstrumentFeed>&, FeedNames&, bool recording);
    // The foreign site whose payload is being evaluated: its requested
    // context answers pine_bar_index(), time_close() and syminfo_ for the
    // length of the dispatch, and nothing outside one. Never durable.
    std::string resolve_symbol_key(const std::string& written) const; bool chart_reads_bare_ticker() const;  // pine_security_eval.cpp
    std::string request_symbol_key(const std::string& written) const; std::string listing_in_other_case(const std::string& key) const; std::string chart_pro_name_;  // the site's step; the doors' fold; the chart's "pro_name", empty when not set
    // Whether a request's text names the chart's own symbol. An empty text does.
    bool names_chart_symbol(const std::string& written) const;
    // Every text and every number of the symbol being read, by name: the
    // chart's, or inside a request of another symbol that symbol's. Missing
    // where it has none.
    std::string get_syminfo_text(const std::string& key) const;
    double get_syminfo_metadata(const std::string& key) const;
    std::map<std::string, std::string> chart_texts_;  // the chart's texts that the kernel keeps no member for
    // The run's rows within the day are stamped where they end: the first one that shows it, until the run has told
    // it. Only a run that has bars of another symbol asks, at its begin, while the rows are as they were handed in.
    mutable std::optional<internal::EndedRow> ended_row_;
    // They are days, weeks or months that carry their dates alone, as at midnight (internal::stamps_are_dates). Asked
    // at the same place.
    bool rows_of_dates_ = false;
    internal::DatesWithoutBar without_bar_;  // what look_for_dates_without_bar has found for this run
    struct BorrowedFeedSlot { const Bar* bars = nullptr; const std::int64_t* close_ms = nullptr; std::size_t size = 0; bool present = false; };
    ::pineforge::detail::NativeRows<BorrowedFeedSlot> symbol_feed_views_{
        CacheDefaults::NativeWindows{}.feed_window_bytes, {}, {}};
    void prepare_symbol_view();
    ForeignSecuritySite* foreign_context_ = nullptr;
    // The pairs of currencies in the order they were handed in: one unit of
    // `from` in units of `to`, each rate from its time on.
    struct CurrencyPair {
        std::string from, to;
        NativeFxCurve rates;
        std::uint64_t digest = 0;
    };
    std::vector<CurrencyPair> currency_pairs_;
    // The account's rates of the last run were worked out of those pairs.
    bool account_rates_from_pairs_ = false;

    // Live tail overrides are provider configuration consumed at begin and by the
    // scheduler's publication of the last script bar, never by broker
    // settlement. See set_realtime_tail / set_probe_suppress_tail_logic.
    bool realtime_tail_ = false;
    int realtime_tail_horizon_bars_ = 0;
    bool probe_suppress_tail_logic_ = false;

    // A request reads its own bar and neighbours without overwriting the chart.
    // The first read of a bar works out all of them.
    template<bool SessionFlags::*Value>
    struct SessionFlag {
        const PineStrategyHost& host;
        operator bool() const {
            const auto* bar = host.running_request();
            if constexpr (Value == &SessionFlags::last)
                if (!host.foreign_context_) host.chart_clock_.read_last_bar = true;
            return (bar ? host.requested_session_flags(*bar) : host.chart_session_flags()).*Value;
        }
    };
    SessionFlag<&SessionFlags::market> session_ismarket_{*this};
    SessionFlag<&SessionFlags::first> session_isfirstbar_{*this};
    SessionFlag<&SessionFlags::last> session_islastbar_{*this};
    SessionFlag<&SessionFlags::first_regular> session_isfirstbar_regular_{*this};
    SessionFlag<&SessionFlags::last_regular> session_islastbar_regular_{*this};
    // The chart's bar as it was published, and its flags once one was read.
    struct ChartFlags {
        NativeDecisionContext bar{};
        std::optional<std::int64_t> before;  // the open of the bar before it
        bool unread = false;
        SessionFlags flags{};
    };
    mutable ChartFlags chart_flags_;
    // The run's syminfo session and timezone, parsed at begin for the flag
    // lookup. Derived from the run inputs, so it folds into no hash.
    std::optional<native_calendar::SessionCalendar> session_flag_calendar_;
    struct ChartClock {
        internal::CalendarBinding symbol;
        // The day of the last chart bar whose words were asked for; made on first read.
        std::shared_ptr<SessionWords> words;
        std::optional<native_calendar::Timeframe> frame;
        std::optional<CalendarPeriod> period;
        bool warned_outside_hours = false;
        // The script has read session.islastbar, of the chart or in a request of its symbol.
        bool read_last_bar = false;
        // The script has asked for the date or the clock of a chart bar of a day or longer.
        bool asked_for_date = false;
        // The script picked a timeframe while it ran that hears of the date below
        // (hears_of_unnamed_day).
        bool picked_days = false;
        // Whether history goes on behind the early close of a date (has_late_rows).
        enum class LateRows : std::uint8_t { not_asked, none, some } late_rows = LateRows::not_asked;
        // The chart's hours and dates have no use for early_openings().
        bool no_openings = false;
        // The timeframes of a day or longer that the script has asked for (asks_anew). Weeks have a place each, from
        // one to twelve, and more stand with twelve. Weeks or months were asked `by_clock`, with time() or
        // time_close(), or `by_request`.
        enum Asked : std::uint16_t { one_day = 1, several_days = 2, by_clock = 4, by_request = 8, one_week = 16 };
        std::uint16_t asked_days = 0;
        // The run's files of days and nothing else (lend_days_on_file). A scope lends these where it has no others.
        internal::EarlyOpenings files;
        // Whether the rows show a market that is shut at night, where nobody gave its hours (midnight_is_late).
        std::optional<bool> shut_at_night;
        // Where no early close is passed: around the row of the history that asked last (passed_early_close).
        internal::KeptAnswers::Stretch no_early_close;
        // Where trading goes on, from the end of the chart bar that asked last (trades_on_over).
        internal::KeptAnswers::Stretch trades_on;
        // What the run has read out of its hours when it began, for the scopes that it installs.
        std::optional<internal::DaysMeet> days_meet;
        // The first date with bars in the hours that these don't name, as yyyymmdd.
        std::int32_t unnamed_day = 0;
        // Its bars lie in a bar of days that opened with trading on a day off, so they count for the next day.
        bool unnamed_goes_on = false;
        std::uint16_t asked_months = 0;  // beside asked_days: a place each for one to twelve of them
        // The opening and the stamp of the row that the requests read, where rows_at_openings moves it (stamp_of_row).
        std::pair<std::int64_t, std::int64_t> moved_row{std::numeric_limits<std::int64_t>::min(),
                                                        std::numeric_limits<std::int64_t>::min()};
        // The chart's bars with the times from which on the rows of a finer feed are theirs, where these aren't their
        // stamps (internal::bars_from_their_nights, cut_by_dates) or the openings of joined ones
        // (bars_with_nights_ahead). The second feed reads them as long as the run plays.
        std::vector<Bar> from_nights;
        // The trading days that the rows of a finer feed show beside rows of weeks or months (days_on_feed).
        NativeDayPartition feed_days;
        // How the first feed beside the chart stamps its days, weeks or months (cut_by_dates).
        internal::RowStamps feed_stamps = internal::RowStamps::plain;
        // The two dates of each daily bar that can be that of a day off or of the day behind it (warn_of_open_days).
        std::optional<std::vector<std::pair<std::int64_t, std::int64_t>>> open_days;
        // Whether the exchange's own weeks and its months have been asked (warn_of_bars_inside_days).
        std::array<bool, 2> own_bars_asked{};
        // For requests of the chart's own symbol and the time of its other bars; made on first read.
        std::shared_ptr<RequestedSession> request;
        // The input of the run, asked for by rows_of_run().
        internal::RowsOfRun rows;
    };
    mutable ChartClock chart_clock_;
    // The chart's own bars, empty when the input alone builds them: as they were handed in, and those of the run. A bar
    // of several days opens there with its first day (NativeExecutionConsumer::date_rows).
    ::pineforge::detail::AuxBars given_chart_bars_, chart_bars_;
    // TradingView's session calendar for the chart's symbol
    // (set_symbol_calendar), and the days the C ABI's syminfo metadata has
    // named since the last run began (index -> open / close,
    // "symbol_calendar_*"), installed and consumed when a run begins. Run
    // inputs, as the feed is: they fold into no hash.
    SessionDates symbol_calendar_;
    struct CalendarField {
        long long index;
        double value;
        bool operator<(CalendarField other) const { return index < other.index; }
        bool operator==(CalendarField other) const { return index == other.index; }
    };
    using CalendarFields = ::pineforge::detail::NativeRows<CalendarField>;
    std::unique_ptr<CalendarFields> symbol_calendar_opens_;
    std::unique_ptr<CalendarFields> symbol_calendar_closes_;
    long long symbol_calendar_days_ = -1;
    void install_symbol_calendar_metadata();
    SessionDates named_symbol_calendar() const;
    // Whether the run that begins now will have such a calendar. The named days are
    // installed only once its specification stands.
    bool next_run_has_calendar() const noexcept {
        return symbol_calendar_days_ < 0 ? !symbol_calendar_.empty() : symbol_calendar_days_ > 0;
    }

    // For a live tail, set last_bar_index_ and last_bar_time_
    // to the horizon. pine_last_bar_index() adds the configured
    // bar_index_offset when it reads that index. No-op unless
    // realtime_tail_ is on and realtime_tail_horizon_bars_ > 0.
    //
    // `script_bar_geometry` says whether `bars` is script-bar geometry:
    //   true  -- every run without aggregation (input_tf == script_tf, the
    //            single-TF run(bars, n) included: PineScheduler::run_begin
    //            passes !needs_aggregation), where the horizon
    //            indexes `bars` directly; last_bar_time_ is the EXACT
    //            timestamp of bars[horizon_bars - 1] when that bar exists,
    //            else extrapolated from the array's actual final bar.
    //   false -- `bars` is the *input* array under aggregation
    //            (needs_aggregation, input_tf < script_tf): indexing it by
    //            a script-bar horizon would land on the wrong input bar.
    //            Instead extrapolate from the
    //            first input bar's timestamp, one script-TF step per
    //            horizon bar (the pre-fix formula, restored for this path
    //            only).
    void apply_realtime_tail_horizon(const Bar* bars, int n, bool script_bar_geometry);

    // The date that series_origin_ms gives the requests. An explicit request
    // start takes precedence. It neither clips a chart candle nor changes
    // trade dates.
    int64_t security_range_start_ms_ = 0;
    int64_t security_data_start_ms_ = std::numeric_limits<int64_t>::min();

    // Historical-only request.security lookahead projection:
    // TradingView reads the requested bucket's final value on historical bars
    // on both its regular chart and Deep Backtesting routes. The warmup of a
    // stream is history too. Its live bars never have it, and the warmup knows
    // no bar behind its own last one. This says whether a site of the run has one.
    bool historical_security_lookahead_projection_active_ = false;

    // Read-only test projection cache; no future execution can observe it.
    mutable std::vector<FixtureIntentRow> source_pending_view_cache_;

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    void release_aux_security_chart_ranges();
#endif
    // Pine's timeframe.change(tf), as the generated class-scope call spells
    // it: tf_change(prev_bar_timestamp_, current_bar_.timestamp, tf,
    // syminfo_.timezone, syminfo_.session). True when the series bar opening at
    // `curr_ms` begins a new `tf` period, `prev_ms` being the bar before it
    // (no prior bar in that series: false). A day, or several ("2D", "3D", ...),
    // begins where pine_time() gives the bar another opening than the one before.
    // A bar outside the hours has none and begins nothing; behind it a day is new
    // if it opened since. Weeks and months are counted by the trading dates of the
    // requested session, including for another symbol. A timeframe in minutes goes by
    // pine_time(), too, on a day that the list of all trading days names. Other
    // timeframes keep the namespace-level answer, which reads a calendar timeframe's
    // unit alone ("2D" as "D").
    // The partitions behind N-day periods (N trading dates counted from the year's
    // first, src/source/multi_day_periods.hpp) are no member of this class, whose
    // layout is the generated script's ABI: they are parked with the consumer that
    // serves the run (TimeframeChangeState, src/source/pine_host_reads.hpp).
    bool tf_change(std::int64_t prev_ms, std::int64_t curr_ms, const std::string& tf,
                   const std::string& tz, const std::string& session) const;
    // A class-scope name hides every namespace-level overload: the UTC form
    // stays the namespace's, but a bar at the instant 0 has a known time.
    bool tf_change(std::int64_t prev_ms, std::int64_t curr_ms, const std::string& tf) const {
        internal::require_timeframe(tf);
        if (is_na(prev_ms) || on_first_bar()) return false;
        return internal::timeframe_changes(prev_ms, curr_ms, tf, "UTC", "");
    }
    // Pine's time(tf, session, tz) and time_close(tf, session, tz), as the
    // generated class-scope calls spell them. An N-day timeframe reads the
    // period that tf_change compares: the opening of its first trading date.
    // time_close is the next period's opening on a chart shorter than a day,
    // and the end of the last date's session on a daily or longer one. The word
    // "extended" moves both ends to its own hours. A session argument with
    // hours of its own counts the days that it names instead. Over several
    // days, a week or a month such a call is na in a period that it skips
    // (shows_text_period). Every other timeframe and a call outside a running
    // run keep the namespace-level answer. On a chart of days that the run joins,
    // time() of the chart's own timeframe is the time of the bar at work.
    // With a timezone and no hours the symbol's usual hours stand in the call
    // (internal::hours_beside_zone).
    std::int64_t pine_time(std::int64_t bar_ms, const std::string& tf, const std::string& session,
                           const std::string& tz, const std::string& chart_tf,
                           const std::string& sym_tz, const std::string& sym_session) const;
    // The same by the openings alone, for which the engine itself asks.
    std::int64_t time_by_openings(std::int64_t bar_ms, const std::string& tf, const std::string& session,
                                  const std::string& tz, const std::string& chart_tf,
                                  const std::string& sym_tz, const std::string& sym_session) const;
    // The instant by which such hours read the chart bar at `bar_ms` for a call of `timeframe`. A chart of days or
    // longer can stamp its bars outside the hours, as at midnight. There it lies inside the session of the bar.
    std::int64_t instant_in_session(std::int64_t bar_ms, const std::string& timeframe, const std::string& chart_tf,
                                    const std::string& sym_tz, const std::string& sym_session) const;
    std::int64_t pine_time_close(std::int64_t bar_ms, const std::string& tf,
                                 const std::string& session, const std::string& tz,
                                 const std::string& chart_tf, const std::string& sym_tz,
                                 const std::string& sym_session) const;
    // The same where the engine itself asks, as for the day that cuts a bar of minutes. The script hasn't asked then.
    std::int64_t time_close_by_openings(std::int64_t bar_ms, const std::string& tf, const std::string& session,
                                        const std::string& tz, const std::string& chart_tf,
                                        const std::string& sym_tz, const std::string& sym_session) const;
    // As above: the forms without the symbol's session stay the namespace's.
    std::int64_t pine_time(std::int64_t bar_ms, const std::string& tf, const std::string& session,
                           const std::string& tz, const std::string& chart_tf,
                           const std::string& syminfo_tz = {}) const {
        return pineforge::pine_time(bar_ms, tf, session, tz, chart_tf, syminfo_tz);
    }
    std::int64_t pine_time_close(std::int64_t bar_ms, const std::string& tf,
                                 const std::string& session, const std::string& tz,
                                 const std::string& chart_tf,
                                 const std::string& syminfo_tz = {}) const {
        return pineforge::pine_time_close(bar_ms, tf, session, tz, chart_tf, syminfo_tz);
    }

public:
    // During a source calculation, query the configured default entry units
    // at the supplied fill price, using the current sizing equity, FX, point
    // value, fee policy and quantity grid. Fixed sizing ignores the supplied
    // price; money sizing returns zero for NaN or zero and signed grid units
    // for a negative price. Observation only: no order is placed and no driver
    // point advances.
    double default_entry_qty(double fill_price) const;

    // The script's currency conversions -- strategy.convert_to_account,
    // strategy.convert_to_symbol, request.currency_rate and a request with
    // `currency =` -- answered from the rates the embedding host supplied and
    // from nothing else. One question stands behind them all: how much is one
    // unit of A in B at time t.
    //
    //   A and B are the same code: 1. The codes decide it, never a rate equal
    //     to 1, and no rate is needed.
    //   The pair A to B was handed in: its rate at t.
    //   The pair B to A was handed in: 1 / its rate at t.
    //   Otherwise there is no answer: two pairs with a third currency never
    //     make one. A missing or invalid code has none either.
    //
    // Pairs come from strategy_set_currency_rate_series. A rate handed in
    // without names (strategy_set_account_currency_fx_scalar and _fx_series) is
    // the pair from the chart symbol's currency to `account_currency`, the
    // script's resolved account currency, which the generated code passes on
    // every call; it goes before the same pair handed in by name. The pair found
    // decides: before its first rate there is no answer.
    //
    // The two conversions of `strategy` join the account's currency and that of
    // the symbol being evaluated (syminfo.currency). An amount is multiplied by
    // the rate of a pair and divided by the rate of a pair turned round; a NaN
    // `value` stays NaN. t is the chart bar's open, and in the expression of a
    // request the requested bar's. The evaluation's Pine time, at_ms, still
    // identifies diagnostics and dates a direct query when there is no chart
    // bar.
    //
    // A refusal throws the coded run failure currency_conversion_rate_unavailable,
    // whose arguments name the function, the currencies and `at_ms`; it stops
    // the run. request_currency_rate with `ignore_invalid_currency`, or for a
    // requested bar that opens before the pair's first rate, returns NaN
    // instead and records that code with those arguments as a run warning
    // (strategy_get_run_warnings), once per run. The members are not const
    // because of that record.
    double strategy_convert_to_account(double value, const std::string& account_currency,
                                       std::int64_t at_ms);
    double strategy_convert_to_symbol(double value, const std::string& account_currency,
                                      std::int64_t at_ms);
    double request_currency_rate(const std::string& from, const std::string& to,
                                 const std::string& account_currency, std::int64_t at_ms,
                                 bool ignore_invalid_currency = false);

    // A bar of the running request with its open, high, low and close in the
    // currency `wanted`, for a request with `currency =`. The generated code
    // calls it before the request's expression reads the bar. The bar is in the
    // requested symbol's currency (syminfo.currency); t is its own open. The
    // prices take the rate of that time, but the close of a week or a month on
    // a shorter chart takes the one that stood when its last day opened. An
    // empty text, "NONE" and that currency itself leave the bar as it is. Before
    // the first rate of the pair the prices are NaN, with a run warning;
    // without a pair the run stops.
    Bar request_bar_in_currency(const Bar& bar, const std::string& wanted,
                                const std::string& account_currency);
    // The chart symbol's currency, inside a request as well: the account's
    // currency of a script that declares none.
    const std::string& chart_currency() const noexcept { return chart_syminfo().currency; }
    // The rates of one pair (strategy_set_currency_rate_series in pineforge.h).
    bool set_currency_rate_series(const std::string& from, const std::string& to,
                                  const std::int64_t* times, const double* rates,
                                  std::int64_t count) override;
    // A pair handed in by name counts as well, for the account's currency that
    // the script declares.
    bool has_account_currency_fx_at(std::int64_t at_ms) const noexcept override;

    // strategy.convert_to_account / strategy.convert_to_symbol where generated
    // code finds no rate of the chart's currency and the account's. When the
    // rule above has an answer for the call, the amount is converted. When it
    // has none (no pair, an invalid code), `value` comes back as it is, or NaN
    // on a bar before the first rate of the pair, and the run records
    // currency_conversion_rate_unavailable with the refusal's arguments as a
    // run warning instead of stopping, once per `call_site` per run (the first
    // executed bar that lacked a rate). The same currency or a supplied rate
    // records nothing. `call_site` is the generated code's ordinal (>= 0) of
    // this conversion call in the script.
    enum class CurrencyConversionDirection : int { to_account = 0, to_symbol = 1 };
    double strategy_convert_identity_or_warn(double value,
                                             CurrencyConversionDirection direction,
                                             int call_site,
                                             const std::string& account_currency,
                                             std::int64_t at_ms);
    // UTC midnight of the trading date. A served daily feed dates the bars it covers.
    // Other bars take the date of their listed day's local close, or their session date
    // if no listed day holds them. Behind an early close a bar shorter than a day has na.
    // A bar of several days, the chart's or a requested one, has the date of the last one in it.
    std::int64_t pine_time_tradingday_calendar(std::int64_t bar_ms) const;

    // A sum of zero has no average, even with lots still open.
    double position_avg_price() const {
        return position_side_ == PositionSide::FLAT || position_qty_ == 0.0
            ? na<double>() : BacktestEngine::position_avg_price();
    }

    // The most elements that an array of this script can have. The generated
    // code compares with it before an array grows. Without a bound it is the
    // largest number.
    std::size_t array_elements_limit() const noexcept { return array_elements_limit_; }
    // The bounds on the script's lists that aren't the default, as a JSON
    // member with its comma: "list_limits":{"map_pairs":0}, -- empty when all are.
    std::string list_limits_receipt() const;

protected:
    double open_trade_profit(int idx) const;
    double open_trade_profit_percent(int idx) const;
    // A script may ask for every trade on every bar, so what it only fetches stands here.
    double closed_trade_profit(int idx) const { return closed_number<&ClosedNumbers::pnl>(idx, 0.0); }
    double closed_trade_profit_percent(int idx) const {
        // Only a zero can stand for a missing divisor.
        const double percent = closed_trade_at_hand(idx) ? closed_numbers_at_hand(idx).pnl_pct : 0.0;
        return percent != 0 ? percent : closed_return_percent(idx);
    }
    double open_trade_commission(int idx) const {
        const auto* lot = open_sample(idx);
        return lot ? open_entry_commission(*lot) : 0.0;
    }
    double closed_trade_commission(int idx) const {
        return closed_number<&ClosedNumbers::commission>(idx, na<double>());
    }
    double open_trade_entry_price(int idx) const {
        const auto* lot = open_sample(idx);
        return lot ? lot->price : na<double>();
    }
    double closed_trade_entry_price(int idx) const {
        return closed_number<&ClosedNumbers::entry_price>(idx, na<double>());
    }
    double closed_trade_exit_price(int idx) const {
        return closed_number<&ClosedNumbers::exit_price>(idx, na<double>());
    }
    double open_trade_size(int idx) const;
    double closed_trade_size(int idx) const;
    double open_trade_max_runup(int idx) const;
    double open_trade_max_drawdown(int idx) const;
    double closed_trade_max_runup(int idx) const { return closed_number<&ClosedNumbers::max_runup>(idx, 0.0); }
    double closed_trade_max_drawdown(int idx) const { return closed_number<&ClosedNumbers::max_drawdown>(idx, 0.0); }
    // Open lots can carry separate price samples. Closed percentages use
    // the account amounts stored on each settled slice.
    double open_trade_max_runup_percent(int idx) const;
    double open_trade_max_drawdown_percent(int idx) const;
    double closed_trade_max_runup_percent(int idx) const;
    double closed_trade_max_drawdown_percent(int idx) const;
    // The script's largest percentages: a rise is a part of the equity it
    // ends at, a drop a part of the best equity.
    double max_runup_percent() const { return max_runup_pct_; }
    double max_drawdown_percent() const { return max_drawdown_pct_; }
    // Generated code writes these two names into any expression, so here they are plain
    // numbers. A script's account takes its own looks: no point of the curve waits for them.
    const double& max_drawdown_ = taken_extremes().drawdown;
    const double& max_runup_ = taken_extremes().runup;

private:
    // Resolve an index before choosing any field. Closed reads must still
    // observe the ledger's release and history-retirement rules.
    const PyramidEntry* open_sample(int idx) const { return open_trade_lot(internal::sample_index(idx)); }
    // The same lot for its texts alone: its best and its worst price aren't worked out for that.
    // A script holds these texts where they lie, until its calculation ends. That is right because
    // no order call changes the list of lots: orders fill between two calculations. If one ever
    // does, the texts of the open lots have to be copies here and in position_entry_name_text().
    const PyramidEntry* open_text_lot(int idx) const {
        const auto index = static_cast<std::size_t>(internal::sample_index(idx));
        const auto& lots = pyramid_entries_.raw();
        return position_side_ != PositionSide::FLAT && index < lots.size() ? &lots[index] : nullptr;
    }
    std::optional<std::size_t> closed_sample(int idx) const;
    // The index na is below zero and names no row at hand, so nobody has to ask for it before.
    const ClosedNumbers* closed_sample_numbers(int idx) const {
        return closed_trade_at_hand(idx) ? &closed_numbers_at_hand(idx)
                                         : closed_trade_numbers(internal::sample_index(idx));
    }
    // One number of a closed trade, or `missing` for an index without one.
    template<auto Number, class T>
    T closed_number(int idx, T missing) const {
        if (closed_trade_at_hand(idx)) return closed_numbers_at_hand(idx).*Number;
        const auto* row = closed_trade_numbers(internal::sample_index(idx));
        return row ? row->*Number : missing;
    }
    LentText closed_text(int idx, ClosedText field) const {
        std::string_view text;
        return closed_text_at_hand(idx, field, text) ? LentText(text) : lend_closed_text(idx, field);
    }
    LentText lend_closed_text(int idx, ClosedText field) const;
    // Until an observed print comes, a bar opens at the time of its first fill. A trade that the
    // host has booked itself can have any time (OrderLink::fill_bar_open).
    bool fills_open_their_bars() const noexcept {
        return !scheduler_.input_is_observed_ticks() && direct_trade_count() == 0;
    }
    std::int64_t closed_entry_bar_time(int idx) const;
    std::int64_t closed_exit_bar_time(int idx) const;
    double closed_return_percent(int idx) const;
    ClosedLotExcursion open_excursion_percent(int idx) const;
    ClosedLotExcursion closed_excursion_percent(int idx) const;
    // Whether the file's bar with this stamp still goes on at `ms`, where a bar of the run is over. For files within
    // the day (internal::goes_on_behind).
    bool goes_on_behind(const NativeSecurityFeed& file, std::int64_t stamp, std::int64_t ms) const;
    // Whether it goes on behind the chart bar that is over at `end` by the hours.
    bool outlasts(const NativeSecurityFeed& file, std::int64_t stamp, std::int64_t end) const;
    // One conversion decided under the rule above: the supplied rate it reads,
    // or the refusal it ends in (pine_strategy_host.cpp). `rate_ms` is the time
    // of the rate where it isn't the opening of the bar that is running.
    struct CurrencyConversion;
    CurrencyConversion currency_conversion(const char* function, const char* spelling,
                                           const std::string& from, const std::string& to,
                                           const std::string& account_currency,
                                           std::int64_t at_ms,
                                           std::optional<std::int64_t> rate_ms = {}) const;
    // The rates of one pair of currencies, and the one function that finds them.
    struct PairRates;
    std::optional<PairRates> pair_rates(const std::string& from, const std::string& to,
                                        const std::string& account_currency) const;
    std::optional<PairRates> rates_without_names() const;
    // From the chart symbol's currency to the one the script declares.
    std::optional<PairRates> account_rates() const;
    void take_account_rates();
    // Warns once, at the start, where the script's account is in another currency than the chart's
    // symbol and nobody handed in a rate between the two. The broker counts 1 to 1 then.
    void warn_of_missing_account_rate() const noexcept;
    static bool ordered_sessions(const internal::TradingSessions& sessions);
    // The bar whose request expression is running, null on the chart's own
    // bars. The script's clock and session words speak of it.
    const internal::RequestedBar* running_request() const noexcept;
    // The bar of the request in whose expression another one is asked for now, if there is
    // one. Null while a request of another symbol runs, but not for one of the chart's
    // symbol in its expression (ChartContext).
    const internal::RequestedBar* calling_request() const noexcept;
    // The timeframe of the bar that asks for a request now.
    const std::string& calling_timeframe() const noexcept;
    // The timeframe of the one that has asked for the request whose expression runs now.
    const std::string& asking_timeframe() const noexcept;
    bool reads_requested_bar(std::int64_t open_ms) const;  // whether it opens there
    bool on_first_bar() const;  // of the series being read
    void evaluate_runtime_request(const PineRuntimeSecurityCursor&, const Bar&, bool complete,
                                  const PineRuntimeSecurityCursor::Delivery&);
    // The rows a request's bars are cut from. They name the requested bar
    // before an opening (na before the first bar, empty where the rows end
    // before that opening). `counting` walks the whole series, also from behind
    // its last row.
    struct RequestRows;
    std::array<RequestRows, 3> request_rows(const internal::RequestedBar&) const;
    std::optional<std::int64_t> requested_open_before(const internal::RequestedBar&,
                                                      std::int64_t open_ms, bool counting = false) const;
    // The opening of a request's first bar (limit_security_bars): the `count`th from the end of
    // the chart, set for every registered request when a run starts, and the one a running
    // request has. The smallest instant stands for a request without a count, the next one for
    // a count that takes in all bars.
    std::int64_t first_of_last_bars(const internal::RequestedBar&, double count) const;
    std::int64_t first_of_last_rows(const ForeignSecuritySite&, double count) const;  // of another symbol
    void begin_requests_at_last_bars();
    std::int64_t own_first_bar(const internal::RequestedBar&) const;
    // Where the run's last chart bar closes, or its stated end if that is earlier.
    std::int64_t chart_end_ms() const;
    std::int64_t stated_end_ms() const;  // series_end_ms, or the largest instant without one
    // Whether a bar that opens at `open` comes too late for a request with this first bar. A
    // request with a count has no bar from the stated end on.
    bool behind_last_bars(std::int64_t open, std::int64_t first_bar_ms) const;
    // A request without dates uses its own repeating hours.
    const internal::TradingSessions* trading_dates() const noexcept {
        return foreign_context_ ? foreign_context_->dates.get() : &symbol_calendar_;
    }
    // Whether the symbol being read, the chart's or a requested one, lists
    // trading days: hours or holidays by date, or a trading calendar.
    bool lists_trading_days() const noexcept {
        return !syminfo_.session_corrections.empty() || !syminfo_.session_holidays.empty()
            || !symbol_calendar().empty();
    }
    // The days off that the run was told. The chart's own list goes without one that trades in its evening alone or has
    // a daily bar of its own on file. It says all the same that the other dates trade.
    const SessionHolidays& told_days_off() const noexcept {
        return foreign_context_ ? syminfo_.session_holidays : adapter_.staged_.syminfo.session_holidays;
    }
    // Whether several days count each date of the hours, with a bar or without. A day off that is named, by its date or
    // by the list of all trading days, says that the others trade. Hours for a single date name none. Without a day
    // off the bars tell the dates, but not for forex, cfd and crypto, nor where the hours leave no close between two
    // days.
    bool hours_count_dates() const {
        return !told_days_off().empty() || !symbol_calendar().empty() || !data_end_days() || days_meet();
    }
    // Whether TradingView goes by the hours alone, also where no bar comes: on forex and cfd. Crypto trades round the
    // clock. Beside other hours it is the type of a run that nobody has told one (SymInfo), and its market can be any.
    bool hours_stand_alone() const noexcept {
        return !data_end_days() && syminfo_.type.size() != std::string_view("crypto").size();
    }
    // The rows of the symbol that is read, with those that came live.
    internal::RowsOfRun& rows_of_run() const;
    // `keep`: the caller asks on every bar, so the answers are kept for it.
    internal::EarlyOpenings* early_openings(bool keep = false) const;
    // Adds the dates that only these bars show, if they are days and the file stamps each where the one before it
    // closes (TradingCalendarScope::name_dates_behind_days_off). True if there is one.
    bool name_dates_behind_days_off(PineScheduler::InputView bars, internal::EarlyOpenings& openings) const;
    // The symbol as a scope lends it: with the dates that only its bars show.
    const SymInfo& dated_symbol(const internal::EarlyOpenings* openings) const noexcept {
        return openings && openings->dated ? *openings->dated : syminfo_;
    }
    // Whether these show one, such as a Saturday that trades (EarlyOpenings::bars_of). On other charts
    // than one of days that takes a listed day off.
    bool shows_left_out_dates() const {
        const bool shorter = script_tf_seconds_ > 0 && script_tf_seconds_ < 86'400;
        if (foreign_context_ || (shorter && syminfo_.session_holidays.empty())) return false;
        const auto* const openings = early_openings();
        // On a chart of weeks or months the bars can show a day off, too (own_period).
        return openings && (openings->dated || !openings->own_periods.empty());
    }
    internal::TradingCalendarScope scoped_trading_days(bool keep = false) const;
    // Whether the row that holds `ms` is the print at the close `close` of a day, for the
    // PineStrategyHost `host` (TradingCalendarScope::AskPrint). History tells it by its rows
    // (TradingCalendarScope::has_print), or where the chart's own bars have none at that time by
    // those of a feed beside them. In a live run nobody knows yet what follows on the newest day,
    // so the rows before it answer by the same rule. A print can also still have to come: the feed
    // has announced them, or it ended the day before with one.
    static bool print_at(const void* host, std::int64_t close, std::int64_t ms);
    // The instant that the bar of `host` with this stamp stands for (TradingCalendarScope::AskInstant).
    // It can open behind the stamp, but not ahead of it.
    static std::int64_t stands_for(const void* host, std::int64_t stamp);
    // A chart bar of a live run that opens ahead of one which the script has had, so the script doesn't get it. A run
    // over history shows it. The run names the first of them.
    void name_unseen_bar(const Bar& chart) noexcept;
    // Once, when a live run begins: where it can part from a backtest over the same bars, as far as its start shows it.
    void name_partings() noexcept;
    // A live row opens at `ms`, behind the last day's close: the run says it if a day off holds it that it was told.
    void name_traded_day_off(std::int64_t ms) const noexcept;
    // A live row that opens at `ms` has begun.
    void note_live_close(std::int64_t ms) const;
    // Where a date's own hours stop from `ms` up to `until`, if they begin days ahead of it, such as on a day off, and
    // the feed of a live run sends a print at each break. The usual hours don't know that one.
    std::optional<std::int64_t> own_part_ends(std::int64_t ms, std::int64_t until) const;
    // Whether the print at `close` has come to a live run, or can still come, and has a chart bar
    // of its own or, inside another request, lies behind the bar of that one. A requested day, week
    // or month goes on until that print is over. A `request` for the chart's own days doesn't, if
    // these leave the print apart (TimeframeAggregator::leave_prints_apart).
    bool print_follows(std::int64_t close, const TimeframeAggregator* request = nullptr) const;
    // That close behind the live row at `at`, if it is the last one before it. It is that of the day, or the end of
    // a part in front of a break if the feed sends one there as well.
    std::optional<std::int64_t> print_behind(std::int64_t at, const TimeframeAggregator* request = nullptr) const;
    // Whether the print that follows at `close` ends the requested bars within the day that this close cuts short: at
    // the last close of a trading day, an early one too, and in front of a break if the feed has announced one there as
    // well. Such a break is also the weekend behind Friday's night, where Monday's day begins with it.
    bool ends_with_print(std::int64_t close) const;
    // The close behind the live row at `at` (print_behind) at which a print is due that such bars wait for. The feed
    // has announced it, or it is an early close and the day before ended with one.
    std::optional<std::int64_t> print_due_behind(std::int64_t at, const TimeframeAggregator* request = nullptr) const;
    // Whether the requested bar in progress still waits for the print at `close`, behind the chart bar that ends there:
    // a day, a week and a month do, and so does a bar within the day that this close cuts short. A live run can take
    // it by print_follows. Over history the rows tell it.
    bool waits_for_print(const TimeframeAggregator& requested, std::int64_t close) const;
    // Whether trading goes on over this moment, in a run that is told of no date. So no row there is a print at a
    // close. Where a requested bar doesn't end with the chart's, as one of 10 minutes on a chart of 15, each chart bar
    // asks, and the answer stays up to the end of that part of the day.
    bool trades_on_over(std::int64_t ms) const;
    // Whether a clock word has to put the hours and lists of the chart's symbol in
    // force itself: some of its requests run outside a calculation, where nobody has.
    bool lacks_own_days() const {
        return !foreign_context_ && (lists_trading_days() || running_request() || shows_left_out_dates())
            && !internal::TradingCalendarScope::symbol_in_force(syminfo_.timezone, syminfo_.session);
    }
    // Where a live run's next input is due after the one at `open_ms`, by the hours
    // and the dates the symbol lists. None without such a list, unless a break inside
    // the trading day lies ahead (opening_behind_break) or the feed has
    // announced closing prints: one is due at a close that the chart bar holds. Beside a
    // date's own hours none is due, but one can still come and join the chart bar that opens
    // at `chart_open_ms`. The requests wait for either, and `beside` tells of it. A chart
    // bar that these hours cut short has ended there, and only a closing print joins it.
    // While trades still make that bar, it `runs`, and a later trade can join it, too.
    // A list of all trading days gives the ends of its days. With one, this tells only of a
    // closing print or of an input behind the early end of such a day, and sets `beside`.
    std::optional<std::int64_t> due_after(std::int64_t open_ms, std::int64_t chart_open_ms,
                                          bool* beside = nullptr, bool runs = false) const;
    // The next row with which a request takes the one of a live run at `row_ms`. Where none is known to be `due`, a bar
    // within the day goes by the next `opening` of the hours: with it they tell that nothing more trades on that day.
    // A day, a week or a month ends by its own close. That opening doesn't tell it, for in front of a Monday the hours
    // can leave two evenings open. But a week or a month goes on over each later day of its own on the list of all
    // trading days.
    std::optional<std::int64_t> next_row_for(const SecurityEvalState& state, std::int64_t row_ms,
                                             std::optional<std::int64_t> due,
                                             std::optional<std::int64_t> opening) const {
        if (due || state.aggregator.calendar_period() == CalendarPeriod::NONE) return due ? due : opening;
        return listed_day_ahead(state.aggregator, row_ms);
    }
    // Behind the last row of a day in a live run: when the next day on the list of all trading days opens, if the week
    // or the month of `request` holds it, too.
    std::optional<std::int64_t> listed_day_ahead(const TimeframeAggregator& request, std::int64_t row_ms) const;
    // The chart's own bar at `ms`, for a live request of the chart's very day, week or month. A finished run gives it
    // that bar. The list of all trading days can have another: one that opens later, or a Saturday by itself that the
    // chart has in Friday's bar. Nothing where the two agree, and for every other request.
    std::optional<SessionPeriod> own_bar_beside_list(const TimeframeAggregator& request, const std::string& timeframe,
                                                     std::int64_t ms) const;
    // Such a request takes `row` with that bar. `next` is the next row, where that is known. Each live row of every
    // request comes by here, and most runs have no such list.
    std::optional<AggregatedBar> take_own_bar(TimeframeAggregator& request, const Bar& row,
                                              const std::string& timeframe, std::optional<std::int64_t> next) const {
        if (symbol_calendar_.empty()) return std::nullopt;
        return take_bar_beside_list(request, row, timeframe, next);
    }
    std::optional<AggregatedBar> take_bar_beside_list(TimeframeAggregator& request, const Bar& row,
                                                      const std::string& timeframe,
                                                      std::optional<std::int64_t> next) const;
    // Where a live row lies in front of a break inside its trading day, the opening behind that break. A row can be
    // longer than what trades there. By its length alone it reaches the day's close then, and a day, a week or a month
    // would end with it.
    std::optional<std::int64_t> opening_behind_break(std::int64_t row_ms) const;
    // The opening at which such a bar goes on behind that row, for a request that the script makes while it runs.
    std::optional<std::int64_t> bar_goes_on_at(const TimeframeAggregator& request, std::int64_t row_ms) const {
        const auto opens = opening_behind_break(row_ms);
        return opens ? opens : listed_day_ahead(request, row_ms);
    }
    // The one count of an N-day timeframe's periods, for tf_change, pine_time
    // and pine_time_close: the run's partition, or with `scheduled_from` the
    // scheduled periods around that instant, which need no bar. With one day
    // every trading date is a period.
    std::shared_ptr<TimeframeAggregator::PeriodSource> counted_periods(
        const std::string& tf, int days,
        std::optional<std::int64_t> scheduled_from = std::nullopt) const;
    struct CountedPeriods;
    struct SteppedDays;  // the steps over them
    // Whether time() with these arguments shows the period that holds `ms`. Only a
    // call that wrote its hours itself skips one.
    bool shows_text_period(std::int64_t ms, const std::string& tf, const std::string& session,
                           const std::string& tz) const;
    // Whether a call of time() or time_close() asks for a day, a week, a month or several of them by the chart's
    // own hours, in a calculation of the chart over history. Then one window of the hours has one answer.
    bool asks_for_window_time(const std::string& tf, const std::string& session, const std::string& tz,
                              const std::string& sym_tz, const std::string& sym_session) const;
    // Whether time() without such hours reads the symbol's own days at `ms`.
    bool reads_own_days(std::int64_t ms, const std::string& session, const std::string& tz) const;
    // The opening or the close of the N-day period `steps` periods on from the
    // one that holds `ms`, as pine_time and pine_time_close read them, na where
    // there is none. Empty where the count does not apply.
    std::optional<std::int64_t> counted_time(std::int64_t ms, const std::string& tf,
                                             const std::string& session, const std::string& tz,
                                             const std::string& chart_tf,
                                             std::int64_t steps, bool close) const;
    // The opening of the trading day that lies `steps` of them from the one of the chart bar at `ms`, na where
    // there is none. Empty where the run counts no days.
    std::optional<std::int64_t> trading_day_from(std::int64_t ms, std::int64_t steps) const;
    // Whether a bar of `days` dates of the exchange's own, which opens at `first`, goes on behind `until`, where the
    // chart bar of `chart_open` ends. The exchange doesn't count a day off that nobody has told the run, and behind
    // one its bars open with other dates than the run's own count does. So the bar has its dates from its own on, up
    // to the `next` one on file and never beyond its year. Empty where a date up to `next` has to be such a day off,
    // or where the file or the year ends: the dates don't tell then which of them the bar holds.
    std::optional<bool> several_days_go_on(std::int64_t first, std::optional<std::int64_t> next, int days,
                                           std::int64_t chart_open, std::int64_t until) const;
    // Puts kScriptListLimits in force where the caller chose nothing, and
    // keeps the array's bound here, so that a push reads one plain number.
    std::size_t adopt_list_limits();
    std::size_t array_elements_limit_ = adopt_list_limits();
    // A script bar that ends with more rows than this in the event journal
    // lets go of them all. So the journal never holds more than 1,024 rows
    // and those of one bar, however long no order fills. Fewer rows wait in
    // memory for the next fill, which saves a step at every bar. In the
    // journal's work file none waits: one row there keeps the whole file.
    // Only what the kernel or an order reader still has to read stays longer.
    static constexpr std::size_t kept_journal_rows = 1024;
};

// Where a script's own lists end when its caller chose no bound: TradingView's
// ends. A native host has none.
struct ScriptListLimits {
    std::uint64_t array_elements, matrix_elements, map_pairs;
};
inline constexpr ScriptListLimits kScriptListLimits{100000, 100000, 50000};

// What a cursor keeps for a request of another symbol.
struct PineOtherSymbolRequest {
    PineStrategyHost::ForeignSecuritySite site;
};

class PineRequestCallerScope {
public:
    PineRequestCallerScope(PineStrategyHost&, std::uint64_t caller,
                           std::uint64_t chart_caller) noexcept;
    ~PineRequestCallerScope();
    PineRequestCallerScope(const PineRequestCallerScope&) = delete;
    PineRequestCallerScope& operator=(const PineRequestCallerScope&) = delete;
private:
    PineStrategyHost& host_;
    std::uint64_t previous_caller_;
    std::uint64_t previous_chart_caller_;
};

class PineRequestDeliveryScope {
public:
    PineRequestDeliveryScope(PineStrategyHost&, int sec_id,
                             const PineRequestDelivery&, std::int64_t body_open_ms);
    PineRequestDeliveryScope(PineStrategyHost&, const PineRuntimeSecurityCursor&,
                             const PineRequestDelivery&, std::int64_t body_open_ms);
    ~PineRequestDeliveryScope();
    PineRequestDeliveryScope(const PineRequestDeliveryScope&) = delete;
    PineRequestDeliveryScope& operator=(const PineRequestDeliveryScope&) = delete;
private:
    PineStrategyHost& host_;
};

using PineNativeHost = PineStrategyHost;
using FixtureIntentRow = PineStrategyHost::FixtureIntentRow;
using FixtureIntentKind = PineStrategyHost::FixtureIntentKind;

// A second base that generated hosts can still name. Nothing calls it: every
// request with lookahead gets a period's final value through evaluate_security.
class PineSecurityChartPublisher {
public:
    virtual void publish_security_chart(int sec_id, const Bar& projected) = 0;
protected:
    ~PineSecurityChartPublisher() = default;
};

} // namespace pineforge::source

// This header declares PineStrategyHost's host-input currency conversions
// (strategy_convert_to_account, strategy_convert_to_symbol and
// request_currency_rate). The macro states that the declarations are present
// and nothing else: a host without a supplied rate refuses those calls, so it
// never selects an identity or any other substitute implementation.
#define PINEFORGE_HAS_HOST_CURRENCY_CONVERSION_V1 1
// PineStrategyHost::strategy_convert_identity_or_warn is declared (#376).
#define PINEFORGE_HOST_CONVERT_IDENTITY_OR_WARN 1
#define PINEFORGE_HAS_SECURITY_CHART_PUBLICATION_V1 1
// PineStrategyHost::pine_time_tradingday_calendar is declared.
#define PINEFORGE_HAS_TIME_TRADINGDAY_CALENDAR_V1 1
// The library of this host has the code of a script's drawings (pineforge/drawing.hpp).
#define PINEFORGE_DRAWINGS_IN_LIBRARY 1
