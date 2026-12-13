#include <pineforge/source/pine_strategy_host.hpp>
/*
 * engine_aux_security.cpp — native-chart / request.security feed separation
 */

#include "../engine_internal.hpp"
#include "../native_execution_consumer.hpp"
#include <pineforge/run_failure.hpp>

#include <pineforge/source/pine_security_timeframe.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <vector>

namespace pineforge {
using namespace source;

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1

bool source::PineStrategyHost::set_aux_security_feed(const Bar* bars, int n,
                                           const std::string& input_tf) {
    guard_native_mutation("set_aux_security_feed");
    if (n == 0) {
        aux_security_bars_.clear();
        aux_security_input_tf_.clear();
        release_aux_security_chart_ranges();
        return true;
    }
    if (n < 0 || bars == nullptr || input_tf.empty()) {
        note_run_failure(
            *this, "auxiliary request.security feed requires bars, a positive count, and input_tf",
            RunFailureCode::security_feed_refused, {{"reason", "aux_feed_shape"}});
        return false;
    }
    int seconds = 0;
    try {
        seconds = internal::tf_to_clock_seconds(input_tf);
    } catch (...) {
        seconds = 0;
    }
    if (seconds <= 0) {
        note_run_failure(*this, "auxiliary request.security feed requires a fixed positive input_tf",
                         RunFailureCode::security_feed_refused,
                         {{"reason", "aux_feed_timeframe"}});
        return false;
    }
    for (int i = 1; i < n; ++i) {
        if (bars[i].timestamp <= bars[i - 1].timestamp) {
            note_run_failure(
                *this, "auxiliary request.security feed timestamps must be strictly increasing",
                RunFailureCode::security_feed_refused, {{"reason", "aux_feed_order"}});
            return false;
        }
    }
    aux_security_bars_.assign(bars, bars + n);
    aux_security_input_tf_ = input_tf;
    clear_aux_security_chart_ranges();
    clear_run_failure(*this);
    return true;
}

void source::PineStrategyHost::refresh_aux_security_digest() noexcept {
    BrokerStateHashSink f;
    f.u(aux_security_bars_.size());
    for (const auto& bar : aux_security_bars_) {
        f.d(bar.open); f.d(bar.high); f.d(bar.low); f.d(bar.close);
        f.d(bar.volume); f.i(bar.timestamp);
    }
    f.s(aux_security_input_tf_);
    f.u(aux_security_chart_begin_.size());
    for (const auto value : aux_security_chart_begin_) f.u(value);
    f.u(aux_security_chart_end_.size());
    for (const auto value : aux_security_chart_end_) f.u(value);
    aux_security_digest_ = f.h;
}

bool source::PineStrategyHost::source_aux_security_feed_enabled() const {
    return !aux_security_bars_.empty();
}

void source::PineStrategyHost::source_aux_security_input_view(
        const Bar*& bars, int& n) const {
    bars = aux_security_bars_.data();
    n = static_cast<int>(aux_security_bars_.size());
}

void source::PineStrategyHost::clear_aux_security_chart_ranges() {
    aux_security_chart_begin_.clear();
    aux_security_chart_end_.clear();
    refresh_aux_security_digest();
}

void source::PineStrategyHost::prepare_aux_security_chart_ranges(
        const Bar* chart_bars, int n_chart, const std::string& chart_tf) {
    // However it leaves -- ranges prepared, none needed, or a refused feed --
    // the digest follows what it left.
    struct Refresh {
        PineStrategyHost& host;
        ~Refresh() { host.refresh_aux_security_digest(); }
    } refresh{*this};
    clear_aux_security_chart_ranges();
    if (!aux_security_feed_enabled()) return;
    if (chart_bars == nullptr || n_chart <= 0) {
        throw coded<std::runtime_error>(
            RunFailureCode::security_feed_refused, {{"reason", "aux_feed_no_chart"}},
            "auxiliary request.security feed requires at least one native chart bar");
    }

    int chart_seconds = 0;
    int aux_seconds = 0;
    try {
        chart_seconds = internal::tf_to_clock_seconds(chart_tf);
        aux_seconds = internal::tf_to_clock_seconds(aux_security_input_tf_);
    } catch (...) {
        chart_seconds = 0;
        aux_seconds = 0;
    }
    if (chart_seconds <= 0 || aux_seconds <= 0
        || aux_seconds >= chart_seconds) {
        throw coded<std::runtime_error>(
            RunFailureCode::security_feed_refused, {{"reason", "aux_feed_not_finer"}},
            "auxiliary request.security feed input_tf must be fixed and strictly finer than the native chart timeframe");
    }
    if (chart_seconds % aux_seconds != 0) {
        throw coded<std::runtime_error>(
            RunFailureCode::security_feed_refused, {{"reason", "aux_feed_not_divisor"}},
            "auxiliary request.security feed input_tf must evenly divide the native chart timeframe");
    }
    for (int i = 1; i < n_chart; ++i) {
        if (chart_bars[i].timestamp <= chart_bars[i - 1].timestamp) {
            throw coded<std::runtime_error>(
                RunFailureCode::security_feed_refused, {{"reason", "aux_chart_order"}},
                "native chart feed timestamps must be strictly increasing with an auxiliary security feed");
        }
    }

    const std::size_t missing = std::numeric_limits<std::size_t>::max();
    aux_security_chart_begin_.assign(static_cast<std::size_t>(n_chart), missing);
    aux_security_chart_end_.assign(static_cast<std::size_t>(n_chart), missing);
    TimeframeAggregator chart_router(chart_tf, aux_security_input_tf_,
                                     syminfo_.timezone, syminfo_.session);
    const CalendarPeriod chart_period = calendar_period_for(chart_tf);
    const bool calendar_chart = chart_period != CalendarPeriod::NONE;
    // Calendar chart timestamps are the ACTUAL exchange bar opens and define
    // the authoritative partition.  A native daily bar may begin at a shifted
    // special-session open (NSE Muhurat), or may coalesce more than one
    // nominal session key (the CME Labor-Day Sunday/Monday sessions).  Route
    // each auxiliary bar through [chart_ts[i], chart_ts[i + 1]) while retaining
    // the native label for chart and broker semantics.  Nominal calendar keys
    // remain useful only for ignoring wider leading/trailing feed coverage.
    std::vector<int64_t> chart_route_keys;
    chart_route_keys.reserve(static_cast<std::size_t>(n_chart));
    for (int i = 0; i < n_chart; ++i) {
        // Key each native bar by the session it COVERS: OANDA stamps daily
        // bars at the 17:00 ET break, one hour before the 1800-1700 session
        // the bar actually carries, and the raw stamp would key one session
        // too early -- the tail prefilter below would then drop the last
        // bar's entire slice as beyond last_chart_key.
        const int64_t key = calendar_chart
            ? session_period_open_ms(
                  session_covered_instant_ms(chart_bars[i].timestamp,
                                             syminfo_.timezone,
                                             syminfo_.session),
                  syminfo_.timezone, syminfo_.session, chart_period)
            : chart_bars[i].timestamp;
        // A calendar bar may share its covered-session key with the native
        // bar after it: an NSE Muhurat session held after the regular close
        // (Sunday 2023-11-12 18:15 IST, Monday 2022-10-24 18:15 IST on the
        // nifty-1d lane) covers the NEXT regular session. The calendar route
        // below partitions by the native timestamps, which are strictly
        // increasing (checked above), so the two keep their own slices; only
        // a key that runs backwards is refused there. Intraday slices start
        // at the native opens, which serve as their keys.
        if (!chart_route_keys.empty()
            && (calendar_chart ? key < chart_route_keys.back()
                               : key <= chart_route_keys.back())) {
            throw coded<std::runtime_error>(
                RunFailureCode::security_feed_refused, {{"reason", "aux_chart_period_identity"}},
                "native chart feed trading-period identities must be unique and strictly increasing with an auxiliary security feed");
        }
        chart_route_keys.push_back(key);
    }
    const int64_t first_chart_key = chart_route_keys.front();
    const int64_t last_chart_key = chart_route_keys.back();
    std::size_t chart_index = 0;
    auto record_aux = [&](std::size_t aux_index) {
        if (aux_security_chart_begin_[chart_index] == missing) {
            aux_security_chart_begin_[chart_index] = aux_index;
        }
        aux_security_chart_end_[chart_index] = aux_index + 1;
    };
    if (calendar_chart) {
        const int64_t first_chart_timestamp = chart_bars[0].timestamp;
        const bool daily_range = security_range_start_na_warmup_
            && chart_period == CalendarPeriod::DAY && chart_seconds == 86400;
        const int64_t first_request_timestamp = daily_range
            ? session_period_open_ms(first_chart_timestamp, "UTC", "24x7", CalendarPeriod::DAY)
            : first_chart_timestamp;
        for (std::size_t aux_index = 0;
             aux_index < aux_security_bars_.size(); ++aux_index) {
            const int64_t aux_timestamp =
                aux_security_bars_[aux_index].timestamp;
            const int64_t period_key = session_period_open_ms(
                aux_timestamp, syminfo_.timezone, syminfo_.session,
                chart_period);
            // The earlier part of this UTC date can belong to the previous
            // session. It is history for finer requests on chart bar zero.
            if (aux_timestamp < first_request_timestamp || period_key > last_chart_key
                || (aux_timestamp >= first_chart_timestamp && period_key < first_chart_key)) {
                continue;
            }
            while (chart_index + 1 < static_cast<std::size_t>(n_chart)
                   && chart_bars[chart_index + 1].timestamp <= aux_timestamp) {
                ++chart_index;
            }
            record_aux(aux_index);
        }
    } else {
        const uint64_t chart_ms = static_cast<uint64_t>(chart_seconds) * 1000;
        for (std::size_t aux_index = 0;
             aux_index < aux_security_bars_.size(); ++aux_index) {
            const int64_t aux_timestamp = aux_security_bars_[aux_index].timestamp;
            // Route from the latest native open for at most one chart interval.
            // Ignore wider coverage before or after the chart span, and
            // refuse a finer bar in a gap inside it.
            if (aux_timestamp < first_chart_key) continue;
            while (chart_index + 1 < chart_route_keys.size()
                   && chart_route_keys[chart_index + 1] <= aux_timestamp) {
                ++chart_index;
            }
            if (static_cast<uint64_t>(aux_timestamp)
                - static_cast<uint64_t>(chart_route_keys[chart_index]) >= chart_ms) {
                if (chart_index + 1 == chart_route_keys.size()) continue;
                throw coded<std::runtime_error>(
                    RunFailureCode::engine_invariant, {},
                    "auxiliary request.security bar does not map to a native chart bar");
            }
            record_aux(aux_index);
        }
    }
    // Keep the sentinel for a chart interval with no finer bars. Each
    // request can then distinguish an empty slice from a missing chart bar.
}

int64_t source::PineStrategyHost::aux_security_calling_close_ms() const {
    const CalendarPeriod chart_period = calendar_period_for(input_tf_);
    if (chart_period != CalendarPeriod::NONE) {
        return session_period_last_traded_close_ms(
            session_covered_instant_ms(current_bar_.timestamp,
                                       syminfo_.timezone, syminfo_.session),
            syminfo_.timezone, syminfo_.session, chart_period);
    }
    int chart_seconds = 0;
    try {
        chart_seconds = internal::tf_to_clock_seconds(input_tf_);
    } catch (...) {
        chart_seconds = 0;
    }
    return chart_seconds > 0
        ? current_bar_.timestamp + static_cast<int64_t>(chart_seconds) * 1000
        : 0;
}

void source::PineStrategyHost::feed_aux_security_for_chart_bar(int chart_index) {
    const std::size_t idx = static_cast<std::size_t>(chart_index);
    if (idx >= aux_security_chart_begin_.size()
        || idx >= aux_security_chart_end_.size()) {
        throw coded<std::runtime_error>(
            RunFailureCode::engine_invariant, {},
            "auxiliary request.security chart routing is not initialized");
    }
    const std::size_t begin = aux_security_chart_begin_[idx];
    const std::size_t end = aux_security_chart_end_[idx];
    const Bar* calling_bar = scheduler_.current_script_bar();
    if (calling_bar == nullptr) {
        throw coded<std::runtime_error>(
            RunFailureCode::engine_invariant, {},
            "auxiliary request.security routing requires a calling chart bar");
    }
    const auto chart_timeframe = native_calendar::parse_timeframe(script_tf_);
    const auto input_timeframe = native_calendar::parse_timeframe(input_tf_);
    const bool native_calendar_input = chart_timeframe && input_timeframe
        && same_calendar_timeframe(*input_timeframe, *chart_timeframe);
    std::vector<bool> uses_native_chart;
    uses_native_chart.reserve(security_eval_states_.size());
    for (const auto& state : security_eval_states_) {
        const auto& pine = pine_security_state(state.sec_id);
        const auto requested_timeframe = native_calendar::parse_timeframe(state.tf);
        uses_native_chart.push_back(native_calendar_input && requested_timeframe
            && same_calendar_timeframe(*requested_timeframe, *chart_timeframe)
            && !pine.heikinashi && !pine.lower_tf_array_requested);
    }
    // Earlier inputs belong to each selected timeframe's history. Feed them
    // in time order before publishing even the first native chart value.
    // On a chart that takes the chart-start rules, this interval starts at the
    // first chart input.
    const bool chart_start = chart_takes_pre_chart_rules();
    if (idx == 0 && (!chart_start || security_first_chart_bar_ms_ < calling_bar->timestamp)
        && std::any_of(pine_security_states_.begin(), pine_security_states_.end(),
            [](const auto& entry) { return entry.second.series_selected_timeframe; })) {
        const auto next = security_next_input_ms_;
        auto it = !chart_start ? aux_security_bars_.begin()
            : std::lower_bound(aux_security_bars_.begin(), aux_security_bars_.end(),
                security_first_chart_bar_ms_, [](const Bar& b, int64_t t) { return b.timestamp < t; });
        for (; it != aux_security_bars_.end() && it->timestamp < calling_bar->timestamp; ++it) {
            security_next_input_ms_ = it + 1 == aux_security_bars_.end() ? 0 : (it + 1)->timestamp;
            for (auto& state : security_eval_states_)
                if (pine_security_state(state.sec_id).series_selected_timeframe)
                    pine_feed_security_eval_state(state, *it, false);
        }
        security_next_input_ms_ = next;
    }
    const std::size_t missing = std::numeric_limits<std::size_t>::max();
    const bool empty_slice = begin == missing || end == missing;
    // The chart supplies its own intraday candle even inside a finer-feed gap. Longer
    // fixed periods, and a coarser request's bucket, take it only before the feed starts.
    const bool use_chart_for_empty_slice = empty_slice && script_tf_seconds_ > 0
        && calendar_period_for(script_tf_) == CalendarPeriod::NONE
        && !aux_security_bars_.empty()
        && (script_tf_seconds_ < kSecPerDay
            || calling_bar->timestamp < aux_security_bars_.front().timestamp);
    const bool before_feed = use_chart_for_empty_slice
        && calling_bar->timestamp < aux_security_bars_.front().timestamp;
    for (std::size_t state_index = 0; state_index < security_eval_states_.size();
         ++state_index) {
        auto& state = security_eval_states_[state_index];
        bool chart_series = uses_native_chart[state_index];
        bool chart_bucket_input = false;
        if (use_chart_for_empty_slice && !chart_series) {
            const auto& site = pine_security_state(state.sec_id);
            if (!state.tf.empty() && !site.heikinashi
                && !site.lower_tf_array_requested) {
                int requested_seconds = 0;
                try {
                    requested_seconds = internal::tf_to_clock_seconds(state.tf);
                } catch (...) {
                    requested_seconds = 0;
                }
                chart_series = requested_seconds == script_tf_seconds_
                    && calendar_period_for(state.tf) == CalendarPeriod::NONE;
                if (before_feed && requested_seconds > script_tf_seconds_ && !site.lookahead_on) {
                    const auto period = calendar_period_for(state.tf);
                    chart_bucket_input = period == CalendarPeriod::NONE
                        || period == CalendarPeriod::DAY;
                }
            }
        }
        if ((!chart_series && !chart_bucket_input)
            || security_input_precedes_range_start(state, calling_bar->timestamp)) {
            continue;
        }
        auto& pine = pine_security_state(state.sec_id);
        if (pine.no_loaded_bars
            || (state.eval_complete_count > 0
                && state.current_bar.timestamp == calling_bar->timestamp)) {
            continue;
        }
        if (chart_bucket_input) {
            // This candle covers the whole slice. Its end is the next input
            // boundary for a daily bucket, even when the feed starts days later.
            const auto next = security_next_input_ms_;
            const auto close = security_calling_close_ms_;
            security_calling_close_ms_ = aux_security_calling_close_ms();
            security_next_input_ms_ = security_calling_close_ms_;
            pine_feed_security_eval_state(state, *calling_bar, true);
            security_next_input_ms_ = next;
            security_calling_close_ms_ = close;
            continue;
        }
        state.current_bar = *calling_bar;
        state.current_sub_bar_count = 1;
        ++state.feed_count;
        ++state.eval_complete_count;
        pine.last_published_label = calling_bar->timestamp;
        internal::AmbientEmaSeedingScope warmup_scope(
            NativeExecutionConsumer::bound(*this).pump_ambient(),
            security_ema_na_warmup(state));
        dispatch_pine_request(state, *calling_bar, true,
                              state.eval_complete_count - 1, true);
    }
    if (empty_slice) return;

    security_calling_close_ms_ = aux_security_calling_close_ms();
    // The calling chart bar's time, where TradingView merges a finer
    // lookahead_on request (calling_open_latches_first).
    const int64_t calling_open_ms = calling_bar->timestamp;
    std::size_t chart_begin = begin;
    // Preserve the original session slice for chart and coarser requests.
    if (idx == 0 && security_range_start_na_warmup_ && script_tf_seconds_ == 86400
        && calendar_period_for(script_tf_) == CalendarPeriod::DAY
        && aux_security_bars_[begin].timestamp < security_first_chart_bar_ms_) {
        const auto& tz = syminfo_.timezone;
        const auto& session = syminfo_.session;
        const auto first_key = session_period_open_ms(
            session_covered_instant_ms(security_first_chart_bar_ms_, tz, session),
            tz, session, CalendarPeriod::DAY);
        while (chart_begin < end) {
            const auto stamp = aux_security_bars_[chart_begin].timestamp;
            if (stamp >= security_first_chart_bar_ms_
                && session_period_open_ms(stamp, tz, session, CalendarPeriod::DAY) >= first_key)
                break;
            ++chart_begin;
        }
    }

    // A first-bucket-latched evaluator (calling_open_latches_first) starts
    // every chart bar's slice live and is deferred once its first bucket of
    // the slice has been published.
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        pine.first_bucket_published = false;
        pine.deferred_aux.clear();
        pine.slice_open_label = chart_begin < end
            ? state.aggregator.bucket_open_ms(aux_security_bars_[chart_begin].timestamp)
            : 0;
    }

    // Lower-TF arrays belong to the native chart slice, not a raw UTC bucket.
    // Accumulate the entire symbol-clock-aligned slice here and publish it only
    // after its final auxiliary bar. This keeps an overnight 17:00-17:00 daily
    // bar as one array even though its raw timestamps cross UTC midnight.
    for (std::size_t i = begin; i < end; ++i) {
        const Bar& aux_bar = aux_security_bars_[i];
        const bool calling_bar_complete = (i + 1 == end);
        // The auxiliary bar after this one, across chart bars (0 at the
        // feed's end): a calendar bucket completes on the period's actual
        // last bar (security_next_input_ms_).
        security_next_input_ms_ = (i + 1 < aux_security_bars_.size())
            ? aux_security_bars_[i + 1].timestamp : 0;
        for (std::size_t state_index = 0; state_index < security_eval_states_.size();
             ++state_index) {
            auto& state = security_eval_states_[state_index];
            if (uses_native_chart[state_index]) continue;
            PineSecurityEvalState& pine = pine_security_state(state.sec_id);
            if (i < chart_begin) {
                if (chart_start && aux_bar.timestamp < security_first_chart_bar_ms_) continue;
                // A marked request has already consumed these earlier inputs.
                if (pine.series_selected_timeframe) continue;
                const int seconds = state.tf.empty() ? 0 : internal::tf_to_clock_seconds(state.tf);
                if (seconds <= 0 || seconds >= script_tf_seconds_) continue;
                // History warms a finer series before lookahead chooses the
                // first bucket of the chart session.
                if (!pine.lower_tf_array_requested)
                    pine_feed_security_eval_state(state, aux_bar, calling_bar_complete);
                continue;
            }
            if (!pine.lower_tf_array_requested) {
                // TradingView merges the requested bar opening at or before
                // the calling bar's time. When none does -- OANDA stamps its
                // daily bars at 17:00 ET, inside the break before the 18:00
                // session they carry -- it reads the one before, the previous
                // slice's last bucket, so the chart body runs before this
                // slice is fed (lab tv w8c-ltfon-xau1d: 278/278 daily bars
                // read the 16:45 ET bucket, or Friday's on the Sunday stamp).
                // A last bucket no rule completed (the Thanksgiving "3"
                // singleton) is that bar too (lab tv w8c-ltfon-3m-xau1d, the
                // Black Friday bar): finalize and publish it first; lookahead_on
                // evaluated it on its sub-bars, so it rewrites that slot.
                // Heikin-Ashi sites keep the path below.
                if (pine.calling_open_latches_first && !pine.heikinashi
                    && !pine.first_bucket_published
                    && state.aggregator.bucket_open_ms(aux_bar.timestamp)
                           > calling_open_ms) {
                    if (state.aggregator.has_pending_partial()) {
                        AggregatedBar tail = state.aggregator.complete_pending_partial();
                        if (tail.is_complete) {
                            state.current_sub_bar_count =
                                std::max(tail.sub_bar_count, 2);
                            substitute_native_security_bar(state, tail.bar);
                            state.current_bar = tail.bar;
                            state.eval_complete_count++;
                            pine.last_published_label = tail.bar.timestamp;
                            internal::AmbientEmaSeedingScope tail_warmup_scope(
                                NativeExecutionConsumer::bound(*this).pump_ambient(),
                                security_ema_na_warmup(state));
                            const std::uint64_t prior_caller =
                                pine.last_request_delivery.caller;
                            PineRequestCallerScope tail_scope(
                                *this,
                                prior_caller != 0 ? prior_caller
                                                  : request_active_caller_,
                                prior_caller != 0 ? prior_caller
                                                  : request_active_chart_caller_);
                            dispatch_pine_request(state, tail.bar, true,
                                                  state.eval_complete_count - 1,
                                                  true);
                        }
                    }
                    pine.first_bucket_published = true;
                }
                if (pine.calling_open_latches_first
                    && pine.first_bucket_published) {
                    // The latch is closed (the slice's first bucket is
                    // published, or none opens at or before the calling
                    // bar's time): the rest of the slice follows the chart
                    // body (feed_deferred_aux_security_for_chart_bar).
                    pine.deferred_aux.push_back(
                        {aux_bar, security_next_input_ms_,
                         calling_bar_complete, request_active_caller_,
                         request_active_chart_caller_,
                         request_active_chart_caller_});
                    continue;
                }
                const int64_t published_before = state.eval_complete_count;
                pine_feed_security_eval_state(
                    state, aux_bar, calling_bar_complete);
                // The slice's first bucket is published: a completion
                // labelled at or after the slice's first bucket open. An
                // older label is the previous slice's pending tail emitted
                // on this boundary (the Thanksgiving 21:57 singleton on
                // Black Friday's first minute): it precedes this bar's
                // first bucket in the requested series and does not latch.
                if (pine.calling_open_latches_first
                    && state.eval_complete_count > published_before
                    && pine.last_published_label >= pine.slice_open_label) {
                    pine.first_bucket_published = true;
                }
                continue;
            }
            if (security_input_precedes_range_start(state, aux_bar.timestamp)) {
                continue;
            }
            if (pine.lower_tf_use_input) {
                pine.lower_tf_input_buffer.push_back(aux_bar);
            } else if (pine.lower_tf_emulation) {
                std::vector<Bar> synthetic = internal::synthesize_lower_tf_bars(
                    aux_bar, pine.lower_tf_ratio, pine.lower_tf_seconds);
                if (synthetic.empty()) {
                    throw coded<std::runtime_error>(
                        RunFailureCode::engine_invariant, {},
                        "request.security_lower_tf could not synthesize auxiliary sub-bars");
                }
                pine.lower_tf_input_buffer.insert(
                    pine.lower_tf_input_buffer.end(),
                    synthetic.begin(), synthetic.end());
            } else {
                throw coded<std::runtime_error>(
                    RunFailureCode::engine_invariant, {},
                    "request.security_lower_tf auxiliary routing is not initialized");
            }
        }
    }

    security_calling_close_ms_ = 0;

    // On the pump's runtime block when it has one (the per-pump state cache).
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        if (!pine.lower_tf_array_requested) continue;
        internal::AmbientEmaSeedingScope warmup_scope(
            NativeExecutionConsumer::bound(*this).pump_ambient(),
            chart_start ? security_ema_na_warmup(pine.series_selected_timeframe)
                : security_range_start_na_warmup_);
        int aggregate_ratio = pine.lower_tf_emulation
            ? 1 : pine.lower_tf_input_aggregation_ratio;
        if (aggregate_ratio < 1) aggregate_ratio = 1;
        const int count = static_cast<int>(pine.lower_tf_input_buffer.size());
        std::vector<Bar> requested_bars;
        requested_bars.reserve(
            static_cast<std::size_t>(count / aggregate_ratio + 1));
        if (aggregate_ratio == 1) {
            requested_bars.assign(pine.lower_tf_input_buffer.begin(),
                                  pine.lower_tf_input_buffer.end());
        } else {
            for (int i = 0; i + aggregate_ratio <= count;
                 i += aggregate_ratio) {
                Bar aggregate = pine.lower_tf_input_buffer[
                    static_cast<std::size_t>(i)];
                double volume = aggregate.volume;
                for (int j = 1; j < aggregate_ratio; ++j) {
                    const Bar& next = pine.lower_tf_input_buffer[
                        static_cast<std::size_t>(i + j)];
                    aggregate.high = std::max(aggregate.high, next.high);
                    aggregate.low = std::min(aggregate.low, next.low);
                    aggregate.close = next.close;
                    volume += next.volume;
                }
                aggregate.volume = volume;
                requested_bars.push_back(aggregate);
            }
        }

        pine.lower_tf_sub_bar_index = 0;
        const double series_end = get_syminfo_metadata(series_end_key());
        for (const Bar& bar : requested_bars) {
            if (past_request_end(bar.timestamp, series_end, script_tf_, state.tf)) break;
            state.feed_count++;
            state.current_bar = bar;
            state.current_sub_bar_count = 1;
            state.eval_complete_count++;
            dispatch_pine_request(state, bar, true,
                                  state.eval_complete_count - 1, true);
            pine.lower_tf_sub_bar_index++;
        }
        pine.lower_tf_input_buffer.clear();
    }
}

void source::PineStrategyHost::feed_deferred_aux_security_for_chart_bar(int chart_index) {
    (void)chart_index;
    bool any = false;
    for (const auto& entry : pine_security_states_) {
        if (entry.second.calling_open_latches_first && !entry.second.deferred_aux.empty()) {
            any = true;
            break;
        }
    }
    if (!any) return;
    security_calling_close_ms_ = aux_security_calling_close_ms();
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        if (!pine.calling_open_latches_first || pine.deferred_aux.empty()) {
            continue;
        }
        // Move the slice out first: feeding never re-enters the deferral
        // (first_bucket_published stays set until the next chart bar's
        // slice resets it), but the buffer must not be appended to while
        // it is walked.
        std::vector<DeferredAuxBar> held;
        held.swap(pine.deferred_aux);
        for (const auto& d : held) {
            security_next_input_ms_ = d.next_input_ms;
            PineRequestCallerScope caller_scope(
                *this,
                d.input_caller != 0 ? d.input_caller : request_active_caller_,
                d.chart_caller != 0 ? d.chart_caller
                                    : request_active_chart_caller_);
            pine_feed_security_eval_state(state, d.bar,
                                          d.calling_bar_complete);
        }
    }
    security_calling_close_ms_ = 0;
}

void source::PineStrategyHost::release_aux_security_chart_ranges() {
    clear_aux_security_chart_ranges();
    std::vector<std::size_t>().swap(aux_security_chart_begin_);
    std::vector<std::size_t>().swap(aux_security_chart_end_);
}

#endif  // PINEFORGE_HAS_AUX_SECURITY_FEED_V1

} // namespace pineforge
