/*
 * engine_security.cpp — the generic higher-timeframe evaluator: registration,
 * the aggregate / substitute / dispatch step, the dispatch into
 * evaluate_security(). Publication semantics are not here: a native
 * subscription's are the consumer's delivery rules, TradingView's are the
 * source host's (src/source/pine_security_eval.cpp).
 */

#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"

#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace pineforge {

using namespace internal;

std::optional<RuntimeSubdivision> runtime_subdivision(
        const std::string& input_timeframe, const std::string& requested_timeframe) {
    int ratio = 0, seconds = 0;
    if (!internal::supports_lower_tf_emulation(
            input_timeframe, requested_timeframe, &ratio, &seconds)) return std::nullopt;
    return RuntimeSubdivision{ratio, seconds};
}

std::vector<Bar> runtime_subdivide(const Bar& bar, RuntimeSubdivision subdivision) {
    if (subdivision.ratio <= 0 || subdivision.seconds <= 0)
        throw std::invalid_argument("invalid runtime bar subdivision");
    return internal::synthesize_lower_tf_bars(bar, subdivision.ratio, subdivision.seconds);
}

// Internal to native_calendar.cpp and declared by this one caller: see its definition there.
namespace native_calendar { inline namespace native_calendar_v2 { void forget_interval_days() noexcept; } }
// --- register_security_eval ---
void BacktestEngine::register_security_eval(int sec_id, const std::string& requested_tf,
                                             const std::string& input_tf) {
    native_calendar::forget_interval_days();  // this thread's kept session days end here
    SecurityEvalState state;
    state.sec_id = sec_id;
    state.tf = requested_tf;

    const std::string& evaluator_input_tf =
        security_input_tf_.empty() ? input_tf : security_input_tf_;
    state.evaluator_input_tf = evaluator_input_tf;
    if (!evaluator_input_tf.empty()) {
        int ratio = tf_ratio(evaluator_input_tf, requested_tf);
        if (ratio > 1) {
            state.aggregator = TimeframeAggregator(requested_tf, evaluator_input_tf,
                syminfo_.timezone, syminfo_.session);
        } else if (ratio == -1) {
            state.aggregator = TimeframeAggregator(requested_tf, evaluator_input_tf,
                syminfo_.timezone, syminfo_.session);
        }
        // ratio <= 0: passthrough (same or finer timeframe)
    }
    security_eval_states_.push_back(std::move(state));
}

void BacktestEngine::dispatch_security_eval(SecurityEvalState& state,
                                            const Bar& bar, bool publish,
                                            int64_t bar_index) {
    state.ta_bar_index = bar_index;
    // The requested context starts at its own bar 0 (origin 0): its TA members
    // warm up over the first `length` evaluated bars, exactly as before. On the
    // pump's runtime block when it has one (the per-pump state cache).
    AmbientBarContextScope bar_scope(NativeExecutionConsumer::bound(*this).pump_ambient(),
                                     static_cast<long long>(bar_index), 0);
    evaluate_security(state.sec_id, bar, publish);
}


bool BacktestEngine::native_fixed_security_clock(const SecurityEvalState& state) const {
    if (state.native_feed_index < 0 || !state.aggregator.supports_fixed_completion())
        return false;
    const auto requested = internal::tf_to_clock_seconds(state.tf);
    const auto input = internal::tf_to_clock_seconds(state.evaluator_input_tf);
    if (input > 0 && requested % input != 0) return true;
    // Fine input can divide the request while its observable chart does not.
    // Ordinary divisible and calendar subscriptions keep their old step.
    const auto view = NativeExecutionConsumer::bound(*this).view();
    const auto chart = native_calendar::parse_timeframe(
        view.spec ? view.spec->script_tf : script_tf_);
    if (!chart || !chart->is_fixed()) return false;
    const auto chart_seconds = static_cast<std::int64_t>(chart->count())
        * (chart->unit() == native_calendar::TimeframeUnit::Minute ? 60 : 1);
    return chart_seconds > 0 && requested > chart_seconds && requested % chart_seconds != 0;
}

std::optional<AggregatedBar> BacktestEngine::next_native_fixed_security_bar(
        SecurityEvalState& state, int64_t horizon_ms,
        int64_t input_ms, int64_t next_input_ms) {
    while (auto completed = state.aggregator.next_fixed_completion(
               state.fixed_clock, horizon_ms, input_ms, next_input_ms, &daily_stamp_calendar_)) {
        const bool native = substitute_native_security_bar(
            state, completed->bar, completed->sub_bar_count > 0);
        if (native || completed->sub_bar_count > 0) return completed;
        // An unobserved period with no authoritative row has no payload.
    }
    return std::nullopt;
}

void BacktestEngine::feed_security_eval_state(
        SecurityEvalState& state, const Bar& input_bar, bool confirmed) {
    feed_security_eval_state(state, input_bar,
        security_input_tf_.empty() ? input_tf_ : security_input_tf_, confirmed);
}

AggregatedBar BacktestEngine::aggregate_request_input(TimeframeAggregator& aggregator,
        const Bar& bar, const std::string& input, const std::string& target,
        int64_t next, int64_t caller_close, bool confirmed, const SessionDates& dates,
        const std::string& timezone, const std::string& session) {
    if (!dates.empty() && aggregator.is_active()) {
        const auto requested = native_calendar::parse_timeframe(target);
        const auto period = requested
            ? dated_period(dates, bar.timestamp, *requested, timezone, session) : std::nullopt;
        if (period) {
            const auto step = native_calendar::parse_timeframe(input);
            const auto child = step
                ? dated_period(dates, bar.timestamp, *step, timezone, session) : std::nullopt;
            if (child) {
                // The caller may close beyond its final print. Do not spend
                // that close while another input before it is still to come.
                auto horizon = caller_close ? std::max(child->close, caller_close) : child->close;
                const auto* day = dated_session(dates, bar.timestamp);
                if (day && day->second == period->close && child->close < day->second
                    && day->second - child->close < child->close - child->open
                    && (!next || next >= day->second)) {
                    // This was the last whole slot. A print in the clipped
                    // slot, when present, must be included before closing.
                    horizon = std::max(horizon, day->second);
                }
                if (next > bar.timestamp) {
                    horizon = std::min(horizon, next);
                    // A raw input off the regular grid can still belong to
                    // this period. Include it before publishing the close.
                    if (horizon >= period->close && (!day || next < day->second)) {
                        const auto after = dated_period(dates, next, *requested, timezone, session);
                        if (after && after->open == period->open) horizon = bar.timestamp;
                    }
                }
                return aggregator.feed(bar, *period, horizon);
            }
        }
    }
    return aggregator.feed(bar, next, caller_close, input, target,
        aggregator.native_period_confirmation(target, input, confirmed));
}

void BacktestEngine::feed_security_eval_state(
        SecurityEvalState& state, const Bar& input_bar, const std::string& feed_tf,
        bool confirmed) {
    // The next input bar's timestamp (0 when unknown) lets a calendar
    // bucket complete on the period's actual last input bar -- see
    // security_next_input_ms_.
    AggregatedBar ab = aggregate_request_input(state.aggregator, input_bar, feed_tf, state.tf,
        security_next_input_ms_, 0, confirmed, daily_stamp_calendar_, syminfo_.timezone, syminfo_.session);
    if (ab.current_reached_end && feed_tf == input_tf_ && feed_tf == script_tf_) {
        ab = state.aggregator.complete_boundary_input(ab);
    }
    state.feed_count++;
    const auto evaluate = [&](Bar& bucket, int input_count) {
        // The aggregator decided WHEN the bucket completes; a native feed for
        // this timeframe decides WHAT it closed at (the settlement / official
        // print).
        substitute_native_security_bar(state, bucket);
        state.current_bar = bucket;
        state.current_sub_bar_count = input_count;
        state.eval_complete_count++;
        // The host's ambient settings for this evaluation
        // (security_eval_ambient; none by default), on the pump's runtime
        // block when it has one. The EMA seeding default is raised only: with
        // no answer the value in force stands, and a scope that already holds
        // it raised is never lowered.
        RuntimeAmbient* const ambient = NativeExecutionConsumer::bound(*this).pump_ambient();
        const SecurityEvalAmbient asked = security_eval_ambient(state);
        const bool ema_na_warmup_in_force =
            ambient ? ambient->ema_na_warmup : ta::ema_na_warmup_flag();
        AmbientEmaSeedingScope seeding_scope(
            ambient, ema_na_warmup_in_force || asked.ema_na_warmup);
        dispatch_security_eval(state, bucket, true, state.eval_complete_count - 1);
    };
    if (ab.earlier_completion) {
        auto& earlier = *ab.earlier_completion;
        evaluate(earlier.bar, earlier.sub_bar_count);
    }
    if (ab.is_complete) {
        evaluate(ab.bar, ab.sub_bar_count);
    } else {
        state.current_bar = ab.bar;
        state.current_sub_bar_count = ab.sub_bar_count;
    }
    // Dated fixed cells have already tested the input and caller horizons,
    // including a new cell opened on the previous cell's lazy completion.
    if (dated_session(daily_stamp_calendar_, input_bar.timestamp)) return;
    // An input bar that opens its intraday bucket can also end it: the
    // bucket's earlier slots hold no bar and this bar's end reaches the
    // bucket's end. The aggregator's real-end rule runs only on a merge, and
    // an input that first closes the previous, lazily held bucket returns
    // that bucket, so this one is finalized here, as one more completed
    // bar on the same input (#1423). Requests of a day or longer (D, W, M,
    // "1440") keep their own rules. Only an input that is the script's own
    // bar (as wide as it) ends a chart bar here; on a chart aggregated from
    // finer inputs, or a run that declares no script timeframe, the bucket
    // keeps its lazy seal at the next input. The session-day's close caps the
    // end of its last bucket, as the boundary writer caps it: a close off the
    // bucket grid falls inside that bucket's grid cell, so the next bucket's
    // open cannot show that this bar reaches it (#1466).
    const int64_t width = internal::tf_to_clock_seconds(feed_tf) * int64_t{1000};
    const int own_bucket_seconds = internal::tf_to_clock_seconds(state.tf);
    const auto input_ends = [&] {
        const int64_t input_end = input_bar.timestamp + width;
        if (state.aggregator.bucket_open_ms(input_end)
                != state.aggregator.bucket_open_ms(input_bar.timestamp)) {
            return true;
        }
        const int64_t grid_close = internal::aggregate_grid_close_ms(
            input_bar.timestamp, own_bucket_seconds, syminfo_.timezone, syminfo_.session);
        return input_bar.timestamp < grid_close && input_end >= grid_close;
    };
    if (confirmed && width > 0 && own_bucket_seconds > 0 && own_bucket_seconds < kSecPerDay
        && script_tf_seconds_ > 0 && width == int64_t{script_tf_seconds_} * 1000
        && state.aggregator.has_pending_partial() && input_ends()) {
        AggregatedBar own = state.aggregator.complete_pending_partial();
        if (own.is_complete) {
            state.current_sub_bar_count = own.sub_bar_count;
            substitute_native_security_bar(state, own.bar);
            state.current_bar = own.bar;
            state.eval_complete_count++;
            RuntimeAmbient* const ambient = NativeExecutionConsumer::bound(*this).pump_ambient();
            const SecurityEvalAmbient asked = security_eval_ambient(state);
            const bool ema_na_warmup_in_force =
                ambient ? ambient->ema_na_warmup : ta::ema_na_warmup_flag();
            AmbientEmaSeedingScope seeding_scope(
                ambient, ema_na_warmup_in_force || asked.ema_na_warmup);
            dispatch_security_eval(state, own.bar, true,
                                   state.eval_complete_count - 1);
        }
    }
}

}  // namespace pineforge
