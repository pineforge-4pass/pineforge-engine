#pragma once

#include <pineforge/detail/scratch_store.hpp>
#include <pineforge/detail/native_rows.hpp>
#include <pineforge/detail/scratch_array.hpp>
#include <pineforge/detail/scratch_sequence.hpp>
#include <pineforge/detail/feed_projection.hpp>
#include <pineforge/aux_finer_feed.hpp>
#include <pineforge/owned_storage.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_scheduler.hpp>
#include <pineforge/source/pine_ticker_id.hpp>
#include <algorithm>
#include <array>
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
// The run-time symbol key overload of register_security_eval (lane XSYM-D):
// a request site of another symbol reads the feed installed for that symbol.
#define PINEFORGE_HAS_SYMBOL_SECURITY_EVAL_V1 1
#define PINEFORGE_HAS_SYMBOL_SECURITY_LOWER_TF_EVAL_V1 1
#define PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1 1
#define PINEFORGE_HAS_SYMBOL_PRO_NAME_V1 1
#define PINEFORGE_HAS_SERIES_SELECTED_TIMEFRAME_V1 1
#define PINEFORGE_HAS_TRADE_SCRATCH_V1 1
// StrategyOverrides and PineStrategyConfig carry the run's cap on unfilled
// orders (max_unfilled_orders); generated code sets it only behind this macro.
#define PINEFORGE_HAS_MAX_UNFILLED_ORDERS_V1 1
// The same for StrategyOverrides::backtest_fill_limits_assumption.
#define PINEFORGE_HAS_FILL_LIMITS_OVERRIDE_V1 1
#define PINEFORGE_HAS_RECORDED_READER_CHARGE 1
// strategy_exit_with_leg_comments borrows a maker for the call's four alert texts.
#define PINEFORGE_HAS_EXIT_ALERT_TEXTS_V1 1

namespace pineforge::internal { struct RequestedBar; }
namespace pineforge::source {

class PineStrategyHost;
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
    // The first completion for this historical finer ON caller. Only a cursor
    // reads on past it before the script runs; a registered request holds the
    // later bars back. eligible implies caller_valid, actual_complete and
    // slot >= 0.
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
    // compiled scripts that name them and for the stored digests.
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
    // Every row of the run is coarser: na or an empty array, as for a
    // registered request (PineSecurityEvalState::no_loaded_bars).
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
    // (PineStrategyHost::read_request_periods, feed_historical_request).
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
    // A request inside a registered one: the timeframe of the finer rows that it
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
inline constexpr char kSourceSecurityDomain[] = "pineforge-source-security/v8";

// Hash domain of the request data of other symbols (lane XSYM-D): the sites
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
    // evaluator is fed the finer slice there). Keyed by instant, not by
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
    // The saved input and the body that releases it are different ownership
    // facts on a deferred path. chart_caller restores the read binding after
    // the nested/deferred feed.
    std::uint64_t input_caller = 0;
    std::uint64_t release_after_body = 0;
    std::uint64_t chart_caller = 0;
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
    // lookahead it reads a longer bucket only on the chart bar that takes it first.
    bool gaps_on = false;
    // For that, the last requested slot that an earlier chart bar took
    // (scheduler_release_held_requests), or -1.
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
    // The label of the latest completed bucket this evaluator published
    // through its aggregator (pine_feed_security_eval_state), whatever the
    // state's current bucket is afterwards.
    int64_t last_published_label = 0;
    std::vector<DeferredAuxBar> deferred_aux;
    bool chart_tf_resolved = false;  // this run's validation gave an empty requested timeframe the chart's
    PineRequestDelivery last_request_delivery{};
};

class PineStrategyHost : public NativeStrategyHost, public BrokerStateHashProvider,
                         public StreamCalculationSchedule {
public:
    PineStrategyHost();

    std::uint64_t broker_state_hash_projection() const override;

    void prepare_native_begin(const NativeBeginArgs&) final;
    void on_native_run_begin() final;
    void on_native_input(const Bar&, const NativeInputContext&) final;
    void on_native_tick(const Bar&, const NativeTickContext&) final;
    bool accepts_running_calculation() final;
    void finish_stream_prices(const Bar&) final;
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) final;
    void on_native_bar(const Bar&, const NativeDecisionContext&) final;
    // The driver supplies chart bars and history ticks. The link runs
    // the script's fill calculations while playing a chart bar.
    void on_native_recalculate(const Bar&, const NativeDecisionContext&,
                               NativeCalculationReason,
                               const native_order::ExecutionAppliedEvent*) final;
    void on_native_applied(const native_order::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) final {}
    native_order::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts&) const override;
    // The order machine's account keeps every open trade's run-up and
    // drawdown. The kernel doesn't sample them a second time.
    bool owns_lot_excursions() const noexcept override { return true; }
    // The order link supplies every account look on its own price path.
    void observe_native_halt(double, double) override {}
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
    // Run-owner provisioned, exclusive scratch; use trade_scratch_order().
    // Borrowed through the run, empty outside a same-bar sort.
    void set_trade_scratch(detail::CommandScratchStore&);
    static detail::ScratchKeyOrder trade_scratch_order() noexcept;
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
    // callsite_token counts written closes from one in script order.
    // For a single written close, zero or the short form selects number zero
    // even when the entry id changes. Give each of several closes its place.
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
    void strategy_exit_cancel_bracket(const std::string& exit_id,
                                      const std::string& from_entry,
                                      const std::string& comment = {});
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
    void attach_pine_execution_adapter();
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
    // TradingView's session calendar for the chart's symbol (lane XAU-CAL):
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
    // siblings); see BacktestEngine for the contract (lane XSYM-D).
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

    // Fixture-only adapter projections retained for the L2 literal twins.
    // They are read-only and never participate in execution or matching.
    enum class FixtureIntentKind { MARKET, EXIT, ENTRY, RAW_ORDER };
    struct FixtureIntentRow {
        std::string id;
        FixtureIntentKind type = FixtureIntentKind::MARKET;
        double default_stop_sizing_price = std::numeric_limits<double>::quiet_NaN();
        double frozen_market_own_units = std::numeric_limits<double>::quiet_NaN();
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
        // The adapter currently has no pair-review receipt for this request;
        // an empty Draft truthfully represents that absence to a fixture.
        MarketAdmissionDraft market_admission{};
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
    bool set_realtime_tail(bool on, int horizon_bars) override {
        guard_native_mutation("set_realtime_tail");
        write_setting("realtime_tail", [this](bool enabled, int horizon) {
            realtime_tail_ = enabled;
            realtime_tail_horizon_bars_ = horizon;
        }, on, horizon_bars);
        return true;
    }
    bool realtime_tail() const { return realtime_tail_; }

    // Skip the last bar's close calculation. The link still plays the bar
    // and the scheduler publishes its history, fill calculations and report
    // point. This setting is independent of set_realtime_tail.
    bool set_probe_suppress_tail_logic(bool on) override {
        guard_native_mutation("set_probe_suppress_tail_logic");
        assign_setting("suppress_tail", probe_suppress_tail_logic_, on);
        return true;
    }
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
    // Narrow test-facade configuration slots keep the frozen L0 oracle bodies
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
    bool fixture_intraday_cap_latched();
    compat::pine::CapClock fixture_cap_clock() const;
    compat::pine::Calculation fixture_cap_calculation() const;
    BarTime fixture_chart_time(std::int64_t timestamp_ms) const;
    std::int64_t fixture_chart_day_key(std::int64_t timestamp_ms) const {
        return adapter_.chart_day_key(timestamp_ms);
    }
    std::uint64_t fixture_applied_receipt_count() const;
    bool fixture_cap_due_pending() const noexcept {
        return adapter_.cap.due_cause().has_value();
    }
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
    // commission when the entry fills, so the entry fees the open lots have
    // paid (the share still on each lot) are already out of net profit;
    // strategy.openprofit (open_profit) stays gross of them
    // (tests/fixtures/open_entry_fee_charged). The engine's own accessors
    // keep the closed trades' figures.
    double net_profit() const { return BacktestEngine::net_profit() - open_entry_fees_paid(); }
    double current_equity() const {
        return BacktestEngine::current_equity() - open_entry_fees_paid();
    }
    // Issue 1189: the script and its report use the declared tick at every
    // price. Keep the bands available for metadata queries and the state hash.
    double price_tick_at(double) const { return syminfo_.mintick; }
    double round_to_mintick(double price) const {
        return order_action::nearest_tick(price, price_tick_at(price), 0).mark;
    }
    double bar_fill_price(double price) const { return round_to_mintick(price); }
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
    // on the grid. The grid uses the symbol's declared tick.
    double open_profit(double current_price) const {
        return BacktestEngine::open_profit(script_mark_price(current_price));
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
    int open_trade_entry_bar_index(int idx) const;
    int closed_trade_entry_bar_index(int idx) const;
    int closed_trade_exit_bar_index(int idx) const;
    // Scripts read the fill bar's open. Report rows keep the execution time.
    std::int64_t open_trade_entry_time(int idx) const;
    std::int64_t closed_trade_entry_time(int idx) const;
    std::int64_t closed_trade_exit_time(int idx) const;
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
    double open_entry_fees_paid() const;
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
    // The close of the chart bar stamped `stamp`, as chart_time_close reads it.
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
        if (reads_requested_bar(bar_ms)
            && session == syminfo_.session && timezone == syminfo_.timezone)
            return session_ismarket_;
        return pineforge::pine_session_ismarket(session, timezone, bar_ms, session_timeframe());
    }
    bool pine_session_ispremarket(const std::string& session,
                                  const std::string& timezone,
                                  std::int64_t bar_ms) const {
        if (session.empty()) require_session_hours();
        return session_in_premarket(session, timezone, bar_ms, session_timeframe(), syminfo_.extended_hours);
    }
    bool pine_session_ispostmarket(const std::string& session,
                                   const std::string& timezone,
                                   std::int64_t bar_ms) const {
        if (session.empty()) require_session_hours();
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
    // request.security of ANOTHER symbol (lane XSYM-D): `symbol` is the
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
    // Issue precedes any cancellation or price refusal.
    virtual std::string margin_call_id(std::uint64_t number) const {
        return "Margin call " + std::to_string(number);
    }
    // The adapter's durable state rides the kernel's generic host seam.
    void hash_host_extension(BrokerStateHashSink&) const override;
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
    friend class PendingIntentView;
    friend class OrderLink;
    friend class PineRequestCallerScope;
    friend class PineRequestDeliveryScope;
    friend struct PineRuntimeSecurityCursor;
    friend struct PineOtherSymbolRequest;
    friend void PineSecurityEvalState::apply_heikin_ashi(Bar&, bool);
    friend struct ReportSinkEquityTestAccess;
    friend struct RequestTextTestAccess;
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
    struct RequestCallerKey {
        std::uint8_t kind = 0;
        std::int64_t first = 0;
        std::int64_t second = 0;
        std::int64_t third = 0;
        std::uint64_t occurrence = 0;
        // Borrowed for lookup. A nonempty suffix is copied to the
        // immutable scratch extent before insertion returns.
        std::string_view text{};
        bool operator<(const RequestCallerKey& other) const noexcept {
            if (kind != other.kind) return kind < other.kind;
            if (first != other.first) return first < other.first;
            if (second != other.second) return second < other.second;
            if (third != other.third) return third < other.third;
            if (occurrence != other.occurrence) return occurrence < other.occurrence;
            return text < other.text;
        }
    };
    struct RequestChartCaller {
        std::int64_t open_ms;
        std::uint64_t caller;
        int interval_index;
        int input_interval_index;
        std::int64_t close_ms;
    };
    class RequestCallerIds;
    // A new chart open and the input that introduced it take consecutive
    // ids. Keep one origin for both keys and the chart history. The newest
    // chart can still be revised, so seal it only at the next open.
    struct BarCallers {
        struct Row {
            RequestChartCaller chart;
            std::int64_t input_ms;
            int input, interval;
            bool tick;
            RequestCallerKey key(int kind) const noexcept {
                if (kind == 1)
                    return {1, input, input_ms, tick ? interval : chart.open_ms};
                return {2, chart.open_ms, tick ? interval : input, tick ? input : input_ms};
            }
        };
        struct Stretch {
            Row first;
            std::size_t begin;
            std::int64_t time_step;
            std::uint64_t id_step;
            int input_step;
            Row at(std::size_t offset) const noexcept;
            bool extend(const Row&, std::size_t offset) noexcept;
        };
        ::pineforge::detail::ScratchArray<Stretch> runs;
        std::size_t used = 0, count = 0;
        Row latest{};
        // Unpaired input and chart keys expire with the paired keys.
        // Keep them separate from the longer lived request sites.
        std::unique_ptr<RequestCallerIds> unpaired;
        struct Retired;
        std::shared_ptr<Retired> retired;
        std::size_t retired_keys() const noexcept;
        std::size_t retired_charts() const noexcept;
        std::optional<std::uint64_t> retired_id(const RequestCallerKey&) const noexcept;
        void apply_charts(BrokerStateHashSink&) const noexcept;
        void append(PineStrategyHost&, Row, const RequestChartCaller* prior);
        Row at(std::size_t position) const noexcept;
        std::optional<std::uint64_t> find(const RequestCallerKey&) const noexcept;

        template<class Visit>
        bool walk(std::size_t first, std::size_t past, Visit visit) const {
            for (std::size_t i = 0; i < used && first < past; ++i) {
                const auto until = std::min(past, i + 1 < used ? runs[i + 1].begin : count - 1);
                for (; first < until; ++first)
                    if (!visit(runs[i].at(first - runs[i].begin))) return false;
            }
            return first == past || visit(latest);
        }
    };
    // Consecutive slots share a row with their key's fixed fields as long as
    // every chart bar takes as many of them and as many IDs as the one before.
    // Keep those runs without discarding any logical dictionary row.
    // Runs remain disjoint in RequestCallerKey order, including when a later
    // insertion with different fixed fields splits an existing run.
    class RequestCallerIds {
    public:
        RequestCallerIds() noexcept = default;
        RequestCallerIds(const RequestCallerIds&) = delete;
        RequestCallerIds& operator=(const RequestCallerIds&) = delete;

        static constexpr std::size_t merge_rows = 64; // closed rows wait, so that one merge takes many
        // The last row of a request place or runtime instance can still grow: two for
        // each of them stay beside the window, and the closed rows of one merge.
        static constexpr std::size_t beside_window(std::uint64_t sites) noexcept {
            return sites ? std::min<std::uint64_t>(2 * sites, CacheDefaults::NativeWindows{}.caller_window_runs) + merge_rows : 0;
        }
        // In bytes, with the unpaired chart keys of one merge and, for each of the
        // two tables, its read buffer and two heads: the old and the merged one.
        static constexpr std::uint64_t bytes_beside_window(std::uint64_t sites) noexcept {
            return sites ? (beside_window(sites) + merge_rows) * ::pineforge::detail::StoreMemory::caller_bytes + 2 * 80 * 1024 : 0;
        }
        std::optional<std::uint64_t> find(const RequestCallerKey&) const noexcept;
        // Rows above `beside` and the window go to disk, first those that can't grow.
        void emplace(const RequestCallerKey&, std::uint64_t caller, std::size_t beside = 0);
        // Gives a static site's next slot the next caller in its last run,
        // exactly when find() would miss and emplace() would extend that run
        // by one. Otherwise it changes nothing and returns false.
        bool append_static_next(int sec_id, std::int64_t slot, std::int64_t phase, std::uint64_t caller) noexcept;
        // Bind the current site's last run once. A callback may clear this
        // catalog; validate the borrow's generation before reading it.
        // `left` slots of the run's present group can still follow.
        struct StaticTail {
            std::int64_t* last = nullptr;
            std::uint64_t left = 0;
            std::uint64_t generation = 0;
        };
        StaticTail static_run_tail(int site, std::int64_t slot, std::int64_t phase, std::uint64_t caller) noexcept;
        bool extend_static_tail(StaticTail& tail, std::int64_t slot) noexcept {
            if (tail.generation != generation_ || !tail.last || !tail.left
                || slot <= 0 || *tail.last != slot - 1) return false;
            *tail.last = slot;
            --tail.left;
            return true;
        }

        void set_limit(std::size_t limit) noexcept { limit_ = std::max<std::size_t>(2, limit); }
        std::size_t resident_runs() const noexcept { return runs_.size(); }
        std::size_t rows_on_disk() const noexcept { return frozen_size(); }
        bool full() const noexcept { return frozen_ || runs_.size() >= limit_ - 1; }
        std::int64_t last_input() const noexcept { return last_input_; }
        std::size_t chart_bytes_for_test() const noexcept;
        bool empty() const noexcept { return !bars_ && !frozen_ && runs_.empty(); }
        const std::shared_ptr<BarCallers>& bars() const noexcept { return bars_; }
        bool append_bar(PineStrategyHost&, BarCallers::Row, const RequestChartCaller* prior);
        void retire_before(PineStrategyHost&, const RequestChartCaller&, bool paired, BarCallers::Retired&);
        void hash(BrokerStateHashSink&) const;
        std::size_t size() const noexcept {
            if (!bars_) return other_size();
            return other_size() + 2 * bars_->count + bars_->retired_keys()
                + (bars_->unpaired ? bars_->unpaired->other_size() : 0);
        }
        void clear() noexcept {
            retire();
            runs_.clear();
            frozen_.reset();
            bars_.reset();
            last_input_ = last_open_ = std::numeric_limits<std::int64_t>::min();
        }

        template <typename Visit>
        void for_each(Visit&& emit) const {
            if (bars_) walk_bars(emit);
            walk_other(emit, 0);
        }

    private:
        std::size_t other_size() const noexcept {
            std::size_t rows = frozen_numbers();
            for (const auto& [first, run] : runs_)
                rows += static_cast<std::uint64_t>(run.last)
                    - static_cast<std::uint64_t>(first.kind == input_kind ? first.first : first.second) + 1;
            return rows;
        }
        void emplace_other(const RequestCallerKey&, std::uint64_t caller, std::size_t beside);
        template <typename Visit>
        void walk_bars(Visit&& emit) const {
            // Merge both projections with unpaired keys in dictionary order.
            // All request site kinds sort after these two kinds.
            int kind = 1;
            std::size_t position = 0, run = 0;
            const auto drain = [&](const RequestCallerKey* stop) {
                while (bars_->count && kind <= 2) {
                    if (run + 1 < bars_->used && position == bars_->runs[run + 1].begin) ++run;
                    const auto row = position + 1 == bars_->count ? bars_->latest
                        : bars_->runs[run].at(position - bars_->runs[run].begin);
                    const auto key = row.key(kind);
                    if (stop && !(key < *stop)) return;
                    emit(key, key.second, row.chart.caller + (kind == 1));
                    if (++position == bars_->count) {
                        ++kind;
                        position = run = 0;
                    }
                }
            };
            if (bars_->unpaired) {
                bars_->unpaired->walk_other([&](RequestCallerKey key, std::int64_t second, std::uint64_t caller) {
                    key.second = second;
                    drain(&key);
                    emit(key, second, caller);
                }, 0);
            }
            drain(nullptr);
        }

        std::shared_ptr<BarCallers> bars_;
        std::int64_t last_input_ = std::numeric_limits<std::int64_t>::min();
        std::int64_t last_open_ = std::numeric_limits<std::int64_t>::min();
        template <typename Visit>
        void walk_other(Visit&& emit, std::size_t skip) const {
            walk_rows([&](const RequestCallerKey& key, const Run& run) {
                for (auto second = key.second;; ++second) {
                    emit(key, second, caller_at(key, run, second));
                    if (second == run.last) return;
                }
            }, skip);
        }
        // The rows in the order of their keys, each one cut where a key of another row lies
        // inside it. Input keys come one by one, because two of their fields advance.
        template <typename Visit>
        void walk_rows(Visit&& emit, std::size_t skip) const {
            // The set bits of the frozen count name contiguous sorted
            // blocks, largest first. Merge just their cursors on the stack.
            struct Cursor { std::size_t row, end; RequestCallerKey key; Run run; };
            std::array<Cursor, std::numeric_limits<std::size_t>::digits> blocks;
            auto end = blocks.begin();
            const auto load = [&](Cursor& at) { const auto row = frozen_row(at.row); at.key = row.first; at.run = row.second; };
            for (auto last = frozen_size(); last > skip;) {
                // A previous flush can span several adjacent blocks. Use
                // one cursor while their boundary keys are already ordered.
                auto tail = frozen_row(last - 1);
                tail.first.second = tail.second.last;
                if (end == blocks.begin() || !(tail.first < (end - 1)->key)) (end++)->end = last;
                last = (end - 1)->row = std::max(skip, last & (last - 1));
                load(*(end - 1));
            }
            const auto later = [](const Cursor& a, const Cursor& b) { return b.key < a.key; };
            std::make_heap(blocks.begin(), end, later);
            const auto earlier = [&](const RequestCallerKey* stop) {
                std::pop_heap(blocks.begin(), end, later);
                auto& at = *--end;
                // Keep consuming the winning cursor until the next live key or another block wins.
                if (end != blocks.begin() && (!stop || blocks.front().key < *stop)) stop = &blocks.front().key;
                do {
                    const auto last = last_before(at.key, at.run.last, stop);
                    emit(at.key, Run{at.run.caller, last, at.run.stride});
                    if (!at.key.text.empty()) release_frozen_text();
                    if (last != at.run.last) cut(at.key, at.run, last);
                    else if (++at.row == at.end) return;
                    else load(at);
                } while (!stop || at.key < *stop);
                ++end;
                std::push_heap(blocks.begin(), end, later);
            };
            for (const auto& entry : runs_) {
                auto key = entry.first;
                auto run = entry.second;
                for (const bool input = key.kind == input_kind;;) {
                    while (end != blocks.begin() && blocks.front().key < key) earlier(&key);
                    const auto* stop = end == blocks.begin() ? nullptr : &blocks.front().key;
                    const auto last = input ? key.second : last_before(key, run.last, stop);
                    emit(key, Run{run.caller, last, input ? 0 : run.stride});
                    if ((input ? key.first : last) == run.last) break;
                    if (input) {
                        ++key.first;
                        key.second += static_cast<std::int64_t>(run.stride);
                        ++run.caller;
                    } else {
                        cut(key, run, last);
                    }
                }
            }
            while (end != blocks.begin()) earlier(nullptr);
        }

        static constexpr std::uint8_t input_kind = 1;
        struct Run {
            std::uint64_t caller = 0;
            // Input keys advance by index and caller together, with a
            // timestamp stride. Other keys advance by slot in groups, one for
            // each chart bar. The IDs of a group follow each other, and a
            // group begins `step` IDs after the one before it began.
            std::int64_t last = 0;
            std::uint64_t stride = 0; // of other keys: step, size and place, from the low bits up

            static constexpr std::uint64_t most_step = 0xffffffff, most_slots = 0xffff;
            std::uint64_t step() const noexcept { return stride & most_step; }
            std::uint64_t size() const noexcept { return stride >> 32 & most_slots; } // 0: the first group goes on
            std::uint64_t place() const noexcept { return stride >> 48; } // of the row's first slot in its group
            void set_groups(std::uint64_t step, std::uint64_t size, std::uint64_t place) noexcept {
                stride = step | size << 32 | place << 48;
            }

            std::int64_t input_time(const RequestCallerKey& first, std::int64_t index) const noexcept {
                const auto n = static_cast<std::uint64_t>(index) - static_cast<std::uint64_t>(first.first);
                return first.second + static_cast<std::int64_t>(n * stride);
            }
        };
        std::map<RequestCallerKey, Run> runs_;
        // Keep the last neighbours with their owner. A new row can
        // change the right neighbour; a flush releases both.
        struct Hint {
            static constexpr std::size_t entries = 13;
            static std::size_t entry(std::uint8_t kind, std::int64_t first) noexcept {
                return kind < 5 ? kind : 5 + (static_cast<std::uint64_t>(first) & 7);
            }
            using Position = decltype(runs_)::iterator;
            bool known[entries] = {};
            std::size_t rows[entries] = {};
            Position at[entries]{}, next[entries]{};
        };
        mutable Hint hint_;
        std::uint64_t generation_ = 1;
        void retire() noexcept { ++generation_; hint_ = Hint{}; }
        Hint* bracket(const RequestCallerKey&) const noexcept;
        static bool same_series(const RequestCallerKey&, const RequestCallerKey&) noexcept;
        static std::uint64_t caller_at(const RequestCallerKey&, const Run&, std::int64_t second) noexcept;
        // Takes the slot after the row's last one into the row, if its ID goes on in the same way.
        static bool extend(const RequestCallerKey&, Run&, std::int64_t second, std::uint64_t caller) noexcept;
        struct Frozen;
        std::shared_ptr<Frozen> frozen_;
        std::size_t limit_ = CacheDefaults::NativeWindows{}.caller_window_runs;
        void freeze(std::size_t beside, const RequestCallerKey* insert = nullptr, std::uint64_t caller = 0);
        // False when a key cut a row on disk in two. `total` is then the count for another pass.
        bool merge(std::size_t& total, const RequestCallerKey* insert, std::uint64_t caller);
        std::size_t frozen_size() const noexcept;
        std::size_t frozen_numbers() const noexcept;
        void release_frozen_text() const noexcept;
        std::pair<RequestCallerKey, Run> frozen_row(std::size_t) const;
        // The last slot of a row whose key lies before `stop`, and the rest of the row after it.
        static std::int64_t last_before(const RequestCallerKey&, std::int64_t last, const RequestCallerKey* stop) noexcept;
        static void cut(RequestCallerKey&, Run&, std::int64_t last) noexcept;
        std::optional<std::uint64_t> frozen_lookup(const RequestCallerKey&) const noexcept;
    };
    struct ChartCallerPrefix {
        ::pineforge::detail::ScratchArray<RequestChartCaller> rows;
        std::size_t count = 0;
        std::shared_ptr<BarCallers> bars;
        // A late open adds one chart, a revision replaces one. Neither
        // changes the keys which originally received the caller ids.
        struct Edit {
            std::size_t position, source;
            bool replaces;
            RequestChartCaller row;
        };
        ::pineforge::detail::ScratchArray<Edit> edits;
        std::size_t changed = 0;
        RequestChartCaller& edit(PineStrategyHost&, std::size_t position,
                                 const RequestChartCaller&, bool replaces);
        std::size_t edits_before(std::size_t position) const noexcept {
            if (!changed) return 0;
            return std::lower_bound(edits.begin(), edits.begin() + changed, position,
                [](const Edit& e, std::size_t n) { return e.position < n; }) - edits.begin();
        }
        std::size_t original(std::size_t index, std::size_t before) const noexcept {
            if (!before) return index;
            const auto& prior = edits[before - 1];
            return prior.source + prior.replaces + (index - prior.position - 1);
        }
        mutable RequestChartCaller read{};
        const RequestChartCaller& at(std::size_t index) const noexcept {
            if (!bars) return rows[index];
            const auto before = edits_before(index);
            if (before != changed && edits[before].position == index) return edits[before].row;
            read = bars->at(original(index, before)).chart;
            return read;
        }
        void reserve(PineStrategyHost&, std::size_t);
        // A complete walk must not bring the whole prefix back into memory.
        template<class Visit>
        void walk(Visit visit) const {
            if (bars) {
                std::size_t change = 0, pos = 0;
                const bool more = bars->walk(0, bars->count - 1, [&](const BarCallers::Row& row) {
                    while (change < changed && edits[change].position == pos) {
                        const auto& entry = edits[change++];
                        if (!visit(&entry.row, 1)) return false;
                        ++pos;
                        if (entry.replaces) return true;
                    }
                    ++pos;
                    return visit(&row.chart, 1);
                });
                if (more) {
                    while (change < changed && visit(&edits[change].row, 1)) ++change;
                }
                return;
            }
            constexpr auto block = 64 * 1024 / sizeof(RequestChartCaller);
            for (std::size_t i = 0; i < count;) {
                const auto n = std::min(block, count - i);
                const bool more = visit(rows.data() + i, n);
                rows.discard_pages(); // a read also maps pages of the blocks before it
                if (!more) return;
                i += n;
            }
        }
        static void discard(const RequestChartCaller*, std::size_t) noexcept;
    };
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
    void push_request_delivery(const PineRuntimeSecurityCursor&,
                               const PineRequestDelivery&, std::int64_t body_open_ms);
    void pop_request_delivery() noexcept;
    void set_request_caller_scope(std::uint64_t caller,
                                  std::uint64_t chart_caller) noexcept;
    void reset_request_delivery_state() noexcept;
    static bool same_requested_bucket(const SecurityEvalState&, const Bar&);
    // While the scope lives, a request in the expression belongs to this request.
    void scope_inner_requests(std::optional<RuntimeCallerScope>&, const SecurityEvalState&,
                              const PineSecurityEvalState&, bool complete);
    void dispatch_requested_slot(SecurityEvalState&, const PineSecurityEvalState&, const Bar&);
    void dispatch_pine_request(SecurityEvalState&, const Bar&, bool publication,
                               std::int64_t requested_slot, bool actual_complete);
    std::uint64_t request_caller_id(const RequestCallerKey&);
    static void hash_caller_key(BrokerStateHashSink&, const RequestCallerKey&,
                                std::int64_t second, std::uint64_t caller);
    static void hash_chart_caller(BrokerStateHashSink&, const RequestChartCaller&);
    void advance_chart_callers(std::int64_t open_ms);
    std::size_t chart_caller_position(std::int64_t open_ms) const noexcept;
    const RequestChartCaller* find_chart_caller(std::int64_t open_ms) const noexcept;
    RequestChartCaller& record_chart_caller(const RequestCallerKey&, int interval,
                                            int input, std::int64_t close_ms);
    std::uint64_t request_chart_caller_for(std::int64_t script_open_ms);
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
    struct SessionFlags {
        bool market = false;
        bool first = false, last = false;
        bool first_regular = false, last_regular = false;

        template<class Next, class Slot, class Edges>
        void update(const PineStrategyHost&, const NativeDecisionContext&,
                    const native_calendar::SessionCalendar*, int seconds,
                    std::optional<std::int64_t> before, Next next, Slot slot, Edges edges);
    };
    struct RequestedSession;
    std::uint64_t request_active_caller() const noexcept {
        return request_active_caller_;
    }
    std::uint64_t request_active_chart_caller() const noexcept {
        return request_active_chart_caller_;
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
        const SymbolFacts* facts = nullptr;  // The symbol's record; null when none was given.
        std::shared_ptr<const internal::TradingSessions> dates;
        // Derived on first read. The bar's opening identifies repeated reads.
        mutable std::shared_ptr<RequestedSession> session;
    };

    StagedConfiguration staged_configuration() const;
    void finish_settings();
    void restore_host_limits();
    void install_metadata(const std::string&, double);
    template<class Row, class Set, class Forward>
    void declare_risk(Row row, Set set, Forward forward);
    bool historical_tail_enabled() const noexcept { return realtime_tail_ || probe_suppress_tail_logic_; }
    void count_broker_fill();
    void record_settlement(const native_order::ExecutionAppliedEvent&, const NativeDecisionContext&);
    // Stores the run's timeframes, before the script answers anything by them.
    void scheduler_name_timeframes();
    void scheduler_prepare_script_run(PineScheduler::InputView,
                                      bool static_eligible, int expected_script_bars,
                                      bool script_bar_geometry);
    void scheduler_configure_security_evaluators();
    bool scheduler_uses_aux_security_feed() const noexcept;
    void scheduler_prepare_security_sequence(PineScheduler::InputView);
    // The source/kernel separation: the plain request.security sites of a batch run whose
    // input and script timeframes coincide are declared to the kernel as
    // NativeTimeframeSubscription series instances at the L6c begin-time hook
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
    // sec_ids that are not the registration order, or a declaration the
    // kernel refuses.
    bool declare_security_sites_to_kernel();
    // The same-symbol half of that predicate: true, with `declared` holding
    // one Input series per site, when every same-symbol site can be stepped
    // by the kernel; false (and `declared` untouched) otherwise.
    bool same_symbol_sites_routable(std::vector<NativeTimeframeSubscription>& declared);
    void prepare_foreign_security_sites();
    // Resolve a foreign site's feed and facts. A missing feed fails the run
    // with the requested symbol and timeframe. Sites that are opened together
    // share the trading dates of their symbols.
    using SymbolDates = std::map<std::string, std::shared_ptr<const internal::TradingSessions>>;
    void open_foreign_security_site(int sec_id, ForeignSecuritySite& site, SymbolDates& dates) const;
    // Refuses an array of a larger or a longer timeframe than the chart's, or on a
    // chart of unknown timeframe. Recorded on TradingView: a chart of five minutes
    // gives one element for five minutes, the chart bar itself, and refuses ten.
    void check_chart_bound(const std::string& tf) const;
    void validate_lower_tf_literal(const std::string& requested_tf,
                                   const std::string& input_tf) const;
    // The site's payload on the next bar of its feed, in the requested
    // context: `bar` and `close_ms` are that bar's own. The payload gets the
    // bar, its number in the requested series and whether the chart bar shows
    // it. False for a bar outside the request data, on which no payload runs.
    template<class Payload>
    bool run_foreign_site_bar(ForeignSecuritySite& site, const Bar& bar, std::int64_t close_ms,
                              const Payload& payload);
    // The merge of another symbol's bars into the chart bar that opens at
    // `chart_open_ms`, however the chart's own bars came in: every bar that
    // it is the first to show runs here, in feed order. Returns how many it
    // shows (pine_security_eval.cpp). `site_id` is the request's own number
    // for the run's warnings, or -1.
    template<class Payload>
    int merge_foreign_site(ForeignSecuritySite& site, int site_id, std::int64_t chart_open_ms,
                           std::optional<std::int64_t>& chart_close_ms, const Payload& payload);
    // The registered sites. A gaps_on site and an array without a new bar are
    // emptied.
    void merge_foreign_security_sites(std::int64_t chart_open_ms);
    // A request whose symbol is known only during the run: the same merge, for
    // the chart bar that the input at `input_ms` begins.
    void feed_other_symbol(PineRuntimeSecurityCursor&, std::int64_t input_ms,
                           const std::function<void()>& begin_chart,
                           const PineRuntimeSecurityCursor::Delivery&);
    // The last instant of a feed that this chart bar shows to the site: the
    // latest opening with lookahead, the latest close without it.
    // `chart_close_ms` keeps the chart bar's close between the sites.
    std::int64_t foreign_merge_limit(const ForeignSecuritySite& site, std::int64_t chart_open_ms,
                                     std::optional<std::int64_t>& chart_close_ms) const;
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
    std::optional<std::int64_t> last_period_open(const std::string& timeframe,
                                                 std::int64_t input_ms) const;
    // The run's own bar of the timeframe for this opening, where it was given
    // one, or else `bar`.
    const Bar& official_request_bar(const std::string& timeframe, const Bar& bar) const;
    // On single trades the run accepts a row only when it is over. This is the row
    // as far as it has come, when it belongs to the requested bar that calls, or null.
    const Bar* forming_row_of_calling_bar() const;
    // One event's step of a request inside a registered one, whose bar calls
    // it. Without lookahead a period is delivered with its last row, or with
    // the calling bar's end when that row is missing. With lookahead the
    // calling bar shows the period that is open when it begins: whole, or in a
    // live run as far as its rows have come. The periods that begin later wait
    // for the next calling bar.
    void feed_inner_request(PineRuntimeSecurityCursor&, const RuntimeContextEvent&,
                            const PineRuntimeSecurityCursor::Delivery&);
    // When the row of request_chart() that opens at `open` is over. The last chart
    // bar of a day can trade longer than its width.
    std::int64_t request_row_end(std::int64_t open) const;
    // A request chosen in the run that is finer than the chart's own bars is
    // cut from the feed beside them, if the run has one.
    bool reads_feed_beside_chart(const std::string& timeframe) const;
    void feed_rows_beside_chart(PineRuntimeSecurityCursor&, std::uint64_t chart_index,
                                const PineRuntimeSecurityCursor::Delivery&);
    void clear_historical_security_lookahead_projections();
    // An input that the engine cuts chart bars from: `chart_open_ms` is the opening of
    // its own chart bar, and `begins_chart_bar` says that it is the first one there.
    bool scheduler_feed_security_input(const Bar&, std::int64_t chart_open_ms, bool begins_chart_bar,
                                       std::optional<std::int64_t> next_input_ms,
                                       bool calling_bar_complete,
                                       bool defer_boundary_input);
    // `last_row_missing`: the last row of the chart bar never came.
    void scheduler_feed_chart_security(int chart_index, bool evaluates_chart, bool last_row_missing);
    // The requests whose rows are whole bars: official ones, or the chart's own.
    void publish_native_intrabar_requests(const Bar& chart);
    void feed_native_request_rows(SecurityEvalState&, PineSecurityEvalState&,
                                  const std::vector<Bar>&, int64_t boundary, bool inclusive);
    // Whether the request took the bar. One before its first bar is left out.
    bool feed_whole_request_row(SecurityEvalState&, PineSecurityEvalState&, Bar);
    void publish_lower_tf_arrays();
    bool missing_lower_tf_input(TimeframeAggregator&, const std::string& requested,
                                const std::string& input, const Bar* first, const Bar* end) const;
    // Return the number of consumed inputs. History can end a batch
    // with the beginning of a group that the next batch will finish.
    std::size_t publish_lower_tf_rows(SecurityEvalState&, PineSecurityEvalState&,
                                      const std::vector<Bar>& rows, bool publish = true);
    template<class Rows>
    std::size_t publish_lower_tf_range(SecurityEvalState&, PineSecurityEvalState&,
                                       const Rows&, bool publish);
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
    void feed_request_row(SecurityEvalState&, const Bar& row, bool calling_bar_complete,
                          std::optional<std::int64_t> next_ms,
                          std::optional<std::int64_t> close_ms = std::nullopt);
    void release_held_request_rows(SecurityEvalState&, bool body_has_run = true);
    // The end of the chart bar that opened at `chart_open`, also of one that opens in a
    // break, and up to when that bar is known: up to its end, or up to that of the last
    // input where the run's bars stop before it.
    std::optional<std::int64_t> chart_bar_end(std::int64_t chart_open) const;
    std::optional<std::int64_t> chart_bar_known_until(std::int64_t chart_open) const;
    // The end of a bar within a day that opens at `open`, where the hours say `close`. An
    // early or a late bar has no later close there: it lasts as long as its timeframe says,
    // but not beyond the next opening of the hours.
    std::int64_t end_of_bar(std::int64_t open, std::int64_t close, const std::string& timeframe) const;
    // The end of the bar that asks for a request: that of a registered request, or the chart's.
    std::int64_t calling_bar_end() const;
    // Whether the requested bar in progress is over by then.
    bool request_bar_ended(const TimeframeAggregator&, const std::string& timeframe,
                           std::int64_t chart_open) const;
    // The same for a bar longer than the chart's and for one of days, weeks or months,
    // where the last row of the chart bar is missing.
    bool request_ends_without_row(const SecurityEvalState&, std::int64_t chart_open) const;
    // Whether a row at `at` counts for a requested day, week or month. One before the open or
    // behind the close doesn't: Monday's early rows still lie in the week before.
    bool counts_for_request(const TimeframeAggregator&, std::int64_t at) const;
    // The row behind the one at `at`, which isn't the last, or nothing. Behind a row that
    // counts it is the next one that counts.
    std::optional<std::int64_t> next_request_row(const TimeframeAggregator&,
                                                 PineScheduler::InputView rows, std::size_t at) const;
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
        int64_t chart_row_ms = std::numeric_limits<int64_t>::min();  // the chart bar's first row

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
        state.current_bar = state.aggregator.merge(bar);
        state.current_sub_bar_count = state.aggregator.merged_bars();
        clear_gapped_request(state, *request.site);
        return true;
    }
    // With gaps on an input that completes no requested bar takes the value away. Where
    // a requested bar can close before the chart bar does, it is taken away when the
    // chart bar opens (begin_request_slice).
    void clear_gapped_request(const SecurityEvalState& state, const PineSecurityEvalState& pine) {
        if (pine.gaps_on && !pine.calling_close_completes_partial) clear_security(state.sec_id);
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
    // away what an earlier chart bar took first.
    void begin_request_chart_bar(SecurityEvalState&, std::int64_t first_row_ms);
    // Whether a longer bar has its value only on the chart bar that takes it first:
    // with lookahead and gaps on.
    bool shows_bar_once(const SecurityEvalState&) const;
    void dispatch_partial_request(SecurityEvalState&, Bar, bool ends_with_input = false);
    // A fixed request longer than the chart's timeframe and no multiple of it:
    // one of its periods can end inside a chart bar.
    bool straddles_chart_bars(const std::string& timeframe) const;
    bool straddles_chart_bars(std::int64_t seconds) const;
    // Whether such a request, registered or known only during the run, takes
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
    // do not divide it.
    const std::string& runtime_request_rows(const std::string& timeframe, bool lookahead) const;
    // One chart bar's step. Without lookahead it publishes the periods that
    // have ended by the chart bar's end. With lookahead it goes on to the
    // period that holds the chart bar's start, up to that period's last row.
    // The rows are the finest that the run has. Beside a second feed a chart bar
    // without a row there counts as one row, and where the run has no row at all
    // an official bar of the period stands. `stamp` is the time of the chart
    // bar's first input and `published` where the period opens that came last.
    // `site` is the request's own number for the run's warnings, or -1.
    // Returns how many rows it read.
    std::size_t read_request_periods(TimeframeAggregator&, int site, const std::string& timeframe,
                                     bool lookahead, std::size_t& next_row,
                                     std::optional<std::int64_t> published, std::int64_t stamp,
                                     const native_calendar::NativeInterval& chart,
                                     const std::function<void(const AggregatedBar&)>& publish);
    // The installed official bars of a timeframe, or null.
    const std::vector<Bar>* official_bars(const std::string& timeframe) const;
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
    std::shared_ptr<TimeframeAggregator::PeriodSource> counted_date_source(
        MultiDayFeeds& feeds, const std::string& timeframe) const;
    void install_trading_periods(TimeframeAggregator&, const std::string& timeframe) const;
    void set_request_data_start(std::int64_t origin);
    static int request_clock_seconds(const std::string& timeframe) noexcept;
    static void apply_heikin_ashi(Bar& bar, bool complete, bool& seeded,
                                  double& previous_open, double& previous_close);
    // Compare requested opens, never the closes or the timestamps of later
    // children.
    bool outside_request_data(int64_t open) const noexcept {
        return open < security_data_start_ms_;
    }
    int64_t requested_open_ms(const std::string& timeframe, int64_t input_ms,
                              const TimeframeAggregator* aggregator) const;
    bool request_input_excluded(const std::string& timeframe, int64_t input_ms,
                                const TimeframeAggregator* aggregator, bool begun) const;
    bool request_input_excluded(const SecurityEvalState&, int64_t input_ms) const;
    // The same for inputs that go forward in time: `excluded` keeps a yes for those
    // that surely belong to the same requested period.
    bool request_input_excluded(const SecurityEvalState&, int64_t input_ms, internal::BarGrid& excluded) const;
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
    // Pine presentation re-marks owning trade/equity arrays, including an
    // unbound host's future terminal quote. No bounded-state adapter exists.
    bool report_presenter_supports_non_full() const noexcept override { return false; }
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
    // Notes the script bar being published. SessionFlags::update answers its
    // flags, as those of a request, when a script first reads one; they are
    // kept until the next bar is noted.
    void scheduler_update_session_state();
    const SessionFlags& chart_session_flags() const;
    RequestedSession& requested_session() const;  // of the request being read
    void require_session_hours() const;  // refuses the session flags of a symbol without hours
    const SessionFlags& requested_session_flags(const internal::RequestedBar&) const;
    PineScheduler::InputView requested_input(const ForeignSecuritySite&) const;
    PineScheduler::InputView calendar_input() const;
    // The chart's bars that requests are cut by: the run's input, or, where a second
    // feed stands beside a finer input, the chart's own bars (set_chart_bars).
    bool cuts_requests_by_chart_bars() const;
    struct RequestChart {
        PineScheduler::InputView rows;
        const std::string& timeframe;
    };
    RequestChart request_chart() const;
    // The number that this chart bar has among them.
    int request_chart_index(const NativeDecisionContext&) const;
    const std::optional<native_calendar::SessionCalendar>& calendar_hours() const;
    std::optional<native_calendar::Timeframe> calendar_frame() const;
    void scheduler_seal_closed_rows(std::int64_t global_end, std::int64_t position_open);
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
    void withdraw_exit(const std::string& exit_id, const std::string& from_entry,
                       const std::string& comment);
    detail::CommandScratchStore* trade_scratch_ = nullptr;
    bool scheduler_coof_enabled() const noexcept {
        return config_.calc_on_order_fills && !config_.calc_on_every_history_tick;
    }
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    bool install_aux_security_feed(const Bar*, int, const std::string&, bool copy);
    void clear_aux_security_chart_ranges();
    void prepare_aux_security_chart_ranges(const Bar*, int, const std::string&);
    std::int64_t aux_security_last_period_ms(std::int64_t open) const;
    std::optional<std::int64_t> aux_security_calling_close_ms() const;
    void feed_aux_history(const ::pineforge::detail::AuxBars& bars, int64_t first_chart_open);
    void feed_aux_security_for_chart_bar(int);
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
    class SourceCloseObligationView {
    public:
        explicit SourceCloseObligationView(const PineExecutionAdapter& adapter) noexcept
            : adapter_(&adapter) {}
        bool pending() const noexcept {
            return adapter_ && adapter_->cap.due_cause().has_value();
        }
    private:
        const PineExecutionAdapter* adapter_ = nullptr;
    };
    // Retained protected spelling for source fixtures/generated code.  The
    // authoritative due request lives in IntradayCap; this read-only facade
    // prevents a second mutable close-obligation owner.
    SourceCloseObligationView position_close_obligation_{adapter_};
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
    std::uint64_t source_callback_count_ = 0;
    // The declaration owns calculation timing across runs.
    struct SourceConfiguration {
        bool configured : 1;
        bool history_ticks_set_aside : 1;  // by a live run where its live bars begin; the next run has them back
    };
    static_assert(sizeof(SourceConfiguration) == sizeof(bool) && alignof(SourceConfiguration) == alignof(bool));
    SourceConfiguration source_configuration_{};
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
    void prepare_aux_security_feed_ranges(const Bar*, int, const std::string&);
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
    // Lane XSYM-D: other symbols' data, installed before a run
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
    // The foreign sites in sec_id order. Generated
    // configure_security_evaluators() registers the sites; on_native_run_begin
    // starts the table over.
    RequestSites<ForeignSecuritySite> foreign_security_sites_;
    // Source-owned caller catalog. Keys are actual producer coordinates
    // (input/body/foreign/runtime); no pointer, label, or rescan-cache
    // position is used as a caller identity.
    RequestCallerIds request_caller_ids_;
    ChartCallerPrefix request_chart_prefix_;
    std::vector<RequestChartCaller> request_chart_callers_;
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
    struct BorrowedFeedSlot { const Bar* bars = nullptr; const std::int64_t* close_ms = nullptr; std::size_t size = 0; bool present = false; };
    ::pineforge::detail::NativeRows<BorrowedFeedSlot> symbol_feed_views_{
        CacheDefaults::NativeWindows{}.feed_window_bytes, {}, {}};
    void prepare_symbol_view();
    const ForeignSecuritySite* foreign_context_ = nullptr;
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

    // Retain the host layout. The kernel now samples the original series
    // at chart opens, so the former magnifier scratch stays empty.
    std::vector<std::int64_t> caller_fx_timestamps_;
    std::vector<double> caller_fx_rates_;
    std::vector<std::int64_t> chart_bar_fx_timestamps_;
    std::vector<double> chart_bar_fx_rates_;
    [[maybe_unused]] bool chart_bar_fx_staged_ = false;
    // The order machine's account tracks open trades' run-up and drawdown.
    // The host resets this unused rate to NaN at the start of a run.
    double lot_excursion_fx_ = std::numeric_limits<double>::quiet_NaN();

    // Live tail overrides are provider configuration consumed at begin and by the
    // scheduler's publication of the last script bar, never by broker
    // settlement. See set_realtime_tail / set_probe_suppress_tail_logic.
    bool realtime_tail_ = false;
    int realtime_tail_horizon_bars_ = 0;
    bool probe_suppress_tail_logic_ = false;

    // A request reads its own bar and neighbours without overwriting the chart.
    // The first read of a bar works out all five flags.
    template<bool SessionFlags::*Value>
    struct SessionFlag {
        const PineStrategyHost& host;
        operator bool() const {
            const auto* bar = host.running_request();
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
        internal::CalendarBinding symbol, staged, flags;
        compat::pine::IntradayCap::DayCursor risk_day, flag_day;
        std::optional<native_calendar::Timeframe> frame;
        std::optional<CalendarPeriod> period;
        // Early or late bars came in this run.
        bool extended = false;
        bool warned_outside_hours = false;
        // For requests of the chart's own symbol and the time of its other bars; made on first read.
        std::shared_ptr<RequestedSession> request;
    };
    mutable ChartClock chart_clock_;
    // The chart's own bars, empty when the input alone builds them.
    ::pineforge::detail::AuxBars chart_bars_;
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
    // requested session, including for another symbol. Other timeframes keep the
    // namespace-level answer, which reads a calendar timeframe's unit alone ("2D"
    // as "D").
    // The partitions behind N-day periods (N trading dates counted from the year's
    // first, src/source/multi_day_periods.hpp) are no member of this class, whose
    // layout is the generated script's ABI: they are parked with the consumer that
    // serves the run (TimeframeChangeState, src/source/pine_host_reads.hpp).
    bool tf_change(std::int64_t prev_ms, std::int64_t curr_ms, const std::string& tf,
                   const std::string& tz, const std::string& session) const;
    // A class-scope name hides every namespace-level overload: the UTC form
    // stays the namespace's.
    bool tf_change(std::int64_t prev_ms, std::int64_t curr_ms, const std::string& tf) const {
        internal::require_timeframe(tf);
        if (is_na(prev_ms) || on_first_bar()) return false;
        return pineforge::tf_change(prev_ms, curr_ms, tf);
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
    // run keep the namespace-level answer.
    std::int64_t pine_time(std::int64_t bar_ms, const std::string& tf, const std::string& session,
                           const std::string& tz, const std::string& chart_tf,
                           const std::string& sym_tz, const std::string& sym_session) const;
    std::int64_t pine_time_close(std::int64_t bar_ms, const std::string& tf,
                                 const std::string& session, const std::string& tz,
                                 const std::string& chart_tf, const std::string& sym_tz,
                                 const std::string& sym_session) const;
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
    // `value` stays NaN. t is the chart bar's open. The evaluation's Pine time,
    // at_ms, still identifies diagnostics and dates a direct query when there
    // is no chart bar.
    //
    // A refusal throws the coded run failure currency_conversion_rate_unavailable,
    // whose arguments name the function, the currencies and `at_ms`; it stops
    // the run. request_currency_rate with `ignore_invalid_currency` returns NaN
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
    // requested symbol's currency (syminfo.currency); t is its own open. An
    // empty text, "NONE" and that currency itself leave the bar as it is. Before
    // the first rate of the pair the four prices are NaN, with a run warning;
    // without a pair the run stops.
    Bar request_bar_in_currency(const Bar& bar, const std::string& wanted,
                                const std::string& account_currency);
    // The chart symbol's currency, inside a request as well: the account's
    // currency of a script that declares none.
    const std::string& chart_currency() const noexcept {
        return foreign_context_ ? foreign_context_->syminfo.currency : syminfo_.currency;
    }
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
    double closed_trade_profit(int idx) const;
    double closed_trade_profit_percent(int idx) const;
    double open_trade_commission(int idx) const;
    double closed_trade_commission(int idx) const;
    double open_trade_entry_price(int idx) const;
    double closed_trade_entry_price(int idx) const;
    double closed_trade_exit_price(int idx) const;
    double open_trade_size(int idx) const;
    double closed_trade_size(int idx) const;
    double open_trade_max_runup(int idx) const;
    double open_trade_max_drawdown(int idx) const;
    double closed_trade_max_runup(int idx) const;
    double closed_trade_max_drawdown(int idx) const;
    // Open lots can carry separate price samples. Closed percentages use
    // the account amounts stored on each settled slice.
    double open_trade_max_runup_percent(int idx) const;
    double open_trade_max_drawdown_percent(int idx) const;
    double closed_trade_max_runup_percent(int idx) const;
    double closed_trade_max_drawdown_percent(int idx) const;
    // A script asks for these on every bar, so the open lots' fees come from
    // open_entry_fees_paid(). The engine's own reads walk over the lots, because
    // a C++ host may change them by hand.
    double gross_loss() const { return open_entry_fees_paid() - closed_profit_sums().losses; }
    double grossloss_percent() const {
        return initial_capital_ > 0.0 ? gross_loss() / initial_capital_ * 100.0 : 0.0;
    }
    double marked_equity_at(double price, double fx) const {
        if (!std::isfinite(price) || !std::isfinite(fx))
            return std::numeric_limits<double>::quiet_NaN();
        return closed_trade_equity() + (open_profit_at(price, fx) - open_entry_fees_paid());
    }

private:
    // Resolve an index before choosing any field. Closed reads must still
    // observe the ledger's release and history-retirement rules.
    const PyramidEntry* open_sample(int idx) const;
    // The fee of an order that would close this lot alone at the current price.
    double lot_closing_fee(const PyramidEntry* lot) const {
        return lot ? calc_commission(chart_close_mark(), lot->qty) : na<double>();
    }
    std::optional<std::size_t> closed_sample(int idx) const;
    ClosedLotExcursion open_excursion_percent(int idx) const;
    ClosedLotExcursion closed_excursion_percent(int idx) const;
    // One conversion decided under the rule above: the supplied rate it reads,
    // or the refusal it ends in (pine_strategy_host.cpp). `rate_ms` is the time
    // of the rate where it isn't the chart bar's open.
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
    static bool ordered_sessions(const internal::TradingSessions& sessions);
    // The bar whose request expression is running, null on the chart's own
    // bars. The script's clock and session words speak of it.
    const internal::RequestedBar* running_request() const noexcept;
    // The bar of a registered request on the chart's symbol, when the request
    // asked for now is in its expression.
    const internal::RequestedBar* calling_request() const noexcept;
    // The timeframe of the bar that asks for a request now.
    const std::string& calling_timeframe() const noexcept;
    bool reads_requested_bar(std::int64_t open_ms) const;  // whether it opens there
    bool on_first_bar() const;  // of the series being read
    void evaluate_runtime_request(const PineRuntimeSecurityCursor&, const Bar&, bool complete,
                                  const PineRuntimeSecurityCursor::Delivery&) const;
    // The rows a request's bars are cut from. They name the requested bar
    // before an opening (na before the first bar, empty where the rows end
    // before that opening) and the first row past the bar being read. `counting`
    // walks the whole series, also from behind its last row.
    struct RequestRows;
    std::array<RequestRows, 3> request_rows(const internal::RequestedBar&) const;
    std::optional<std::int64_t> requested_open_before(const internal::RequestedBar&,
                                                      std::int64_t open_ms, bool counting = false) const;
    std::optional<std::int64_t> requested_row_after(const internal::RequestedBar&) const;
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
    // A list of trading days says when each day ends. Without one the type of the symbol says
    // whether an early end completes a requested bar: not for forex, cfd and crypto.
    bool hours_end_requests() const noexcept override { return lists_trading_days() || !data_end_days(); }
    // `keep`: the caller asks on every bar, so the answers are kept for it.
    internal::EarlyOpenings* early_openings(bool keep = false) const;
    internal::TradingCalendarScope scoped_trading_days(bool keep = false) const;
    // Whether a clock word has to put the hours and lists of the chart's symbol in
    // force itself: some of its requests run outside a calculation, where nobody has.
    bool lacks_own_days() const {
        return !foreign_context_ && (lists_trading_days() || running_request())
            && !internal::TradingCalendarScope::symbol_in_force(syminfo_.timezone, syminfo_.session);
    }
    // Where a live run's next input is due after the one at `open_ms`, by the hours
    // and the dates the symbol lists. None without such a list.
    std::optional<std::int64_t> due_after(std::int64_t open_ms) const;
    // The one count of an N-day timeframe's periods, for tf_change, pine_time
    // and pine_time_close: the run's partition, or with `scheduled_from` the
    // scheduled periods around that instant, which need no bar. With one day
    // every trading date is a period.
    std::shared_ptr<TimeframeAggregator::PeriodSource> counted_periods(
        const std::string& tf, int days,
        std::optional<std::int64_t> scheduled_from = std::nullopt) const;
    struct CountedPeriods;
    // Whether time() with these arguments shows the period that holds `ms`. Only a
    // call that wrote its hours itself skips one.
    bool shows_text_period(std::int64_t ms, const std::string& tf, const std::string& session,
                           const std::string& tz) const;
    // Whether time() without such hours reads the symbol's own days at `ms`.
    bool reads_own_days(std::int64_t ms, const std::string& session, const std::string& tz) const;
    // The opening or the close of the N-day period `steps` periods on from the
    // one that holds `ms`, as pine_time and pine_time_close read them, na where
    // there is none. Empty where the count does not apply.
    std::optional<std::int64_t> counted_time(std::int64_t ms, const std::string& tf,
                                             const std::string& session, const std::string& tz,
                                             const std::string& chart_tf,
                                             std::int64_t steps, bool close) const;
    // Puts kScriptListLimits in force where the caller chose nothing, and
    // keeps the array's bound here, so that a push reads one plain number.
    std::size_t adopt_list_limits();
    std::size_t array_elements_limit_ = adopt_list_limits();
    // A script bar that ends with more rows than this in the event journal
    // lets go of them all. So the journal never holds more than 1,024 rows
    // and those of one bar, however long no order fills. Only what the kernel
    // or an order reader still has to read stays longer.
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
