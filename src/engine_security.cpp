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
#include <limits>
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
        } else if (ratio == -1 || (ratio == 1 && joined_by_calendar(requested_tf, evaluator_input_tf))) {
            state.aggregator = TimeframeAggregator(requested_tf, evaluator_input_tf,
                syminfo_.timezone, syminfo_.session);
        }
    }
    apply_request_calendar(state.aggregator);
    security_eval_states_.push_back(std::move(state));
}

void BacktestEngine::dispatch_security_eval(SecurityEvalState& state,
                                            const Bar& bar, bool publish,
                                            int64_t bar_index) {
    if (bar_index != state.ta_bar_index) state.previous_close = state.latest_close;
    state.latest_close = bar.close;
    state.ta_bar_index = bar_index;
    // The requested context starts at its own bar 0 (origin 0): its TA members
    // warm up there. On the pump's runtime block when it has one.
    AmbientBarContextScope bar_scope(NativeExecutionConsumer::bound(*this).pump_ambient(),
                                     static_cast<long long>(bar_index), 0, state.previous_close);
    // The host answers for the clock of this bar while its expression runs.
    const RequestedBarScope requested(*this, state, bar_index, bar.timestamp);
    evaluate_security(state.sec_id, bar, publish);
}

bool BacktestEngine::native_fixed_security_clock(const SecurityEvalState& state) const {
    if (state.native_feed_index < 0 || !state.aggregator.supports_fixed_completion())
        return false;
    const auto requested = state.aggregator.target_seconds();
    if (requested % state.aggregator.input_seconds() != 0) return true;
    // Fine input can divide the request while its observable chart does not.
    // Ordinary divisible and calendar subscriptions keep their old step.
    const auto& consumer = NativeExecutionConsumer::bound(*this);
    const auto* chart = consumer.running_chart_timeframe();
    std::optional<native_calendar::Timeframe> read;
    if (!chart) {
        const auto view = consumer.view();
        read = native_calendar::parse_timeframe(view.spec ? view.spec->script_tf : script_tf_);
        if (read) chart = &*read;
    }
    if (!chart || !chart->is_fixed()) return false;
    const auto chart_seconds = static_cast<std::int64_t>(chart->count())
        * (chart->unit() == native_calendar::TimeframeUnit::Minute ? 60 : 1);
    return chart_seconds > 0 && requested > chart_seconds && requested % chart_seconds != 0;
}

void BacktestEngine::feed_security_eval_state(
        SecurityEvalState& state, const Bar& input_bar, bool confirmed, std::optional<int64_t> next) {
    feed_security_eval_state(state, input_bar,
        security_input_tf_.empty() ? input_tf_ : security_input_tf_, confirmed, next);
}

AggregatedBar BacktestEngine::aggregate_request_input(TimeframeAggregator& aggregator,
        const Bar& bar, const std::string& input, const std::string& target,
        std::optional<int64_t> next, std::optional<int64_t> caller_close,
        bool confirmed, const SessionDates& dates,
        const std::string& timezone, const std::string& session, bool open_is_held,
        internal::KeptPeriods* kept) {
    // Until when the hours hold the openings of later inputs as they hold this one's.
    auto held_until = std::numeric_limits<int64_t>::max();
    // An intraday chart contributes whole bars to a request in days.
    // Finer observations inherit their caller's open, even at the final
    // traded instant of a clipped bar. Extended charts retain their own
    // pre- and post-market observations.
    if (!open_is_held && aggregator.calendar_period() == CalendarPeriod::DAY
        && script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay) {
        const auto width = script_tf_seconds_ * int64_t{1000};
        const auto& frame = aggregator.request_frames(target, input).input;
        const auto step = frame ? native_calendar::fixed_bucket_ms(*frame) : 0;
        std::optional<int64_t> open = bar.timestamp;
        if (step > 0 && step < width) {
            if (caller_close) {
                open = *caller_close - width;
            } else if (const auto chart = NativeExecutionConsumer::bound(*this)
                                              .script_calendar_interval(bar.timestamp)) {
                open = chart->eligible_open_ms;
                if (next && chart->open_ms <= std::numeric_limits<int64_t>::max() - width)
                    caller_close = chart->open_ms + width;
            } else {
                open.reset();
            }
        }
        if (open && !TradingCalendarScope::holds_chart_open(*open, timezone, session))
            return {aggregator.current(), false, 0};
        held_until = open ? TradingCalendarScope::chart_open_until(*open, timezone, session) : bar.timestamp;
    }
    // A finer input stands for the chart bar that holds it: where no other whole one fits
    // behind it, the day is over, although an input of its own width would still fit.
    const bool gap = next && aggregator.is_active()
        && *next - aggregator.input_seconds() * 1000 > bar.timestamp;
    const auto* chart_tf = gap ? NativeExecutionConsumer::bound(*this).running_chart_timeframe() : nullptr;
    const int input_width = chart_tf ? internal::tf_to_clock_seconds(input) : 0;
    const int chart_width = input_width > 0 ? tf_to_seconds(chart_tf->literal()) : 0;
    const bool finer = input_width > 0 && chart_width > input_width;
    const auto slot_close = finer ? last_chart_slot_close(bar.timestamp, chart_width, timezone, session)
                                  : std::nullopt;
    // The listed day of the input is looked up once for all the questions below.
    const auto* day = dates.empty() || !aggregator.is_active() ? nullptr
        : kept ? kept->day_of(dates, bar.timestamp) : dated_session(dates, bar.timestamp);
    if (day) {
        const auto& frames = aggregator.request_frames(target, input);
        const auto& requested = frames.target;
        // A kept grid answers until the calendar can say something else.
        const auto period_at = [&](internal::BarGrid* grid, const native_calendar::Timeframe& tf,
                                   int64_t ms) -> std::optional<SessionPeriod> {
            if (grid && grid->holds(ms)) return grid->at(ms);
            return dated_period(dates, *day, ms, tf, timezone, session, grid);
        };
        auto* const periods = kept ? &kept->target : nullptr;
        const auto period = requested ? period_at(periods, *requested, bar.timestamp) : std::nullopt;
        if (period) {
            // While the next bar opens before the end of the period and of the
            // listed day, a bar can only merge: its horizon is that opening.
            MergeRange merges;
            if (periods && periods->holds(bar.timestamp) && frames.input && frames.input->is_fixed())
                merges.until = std::min({period->close, periods->until, day->second, held_until});
            const auto child = frames.input
                ? period_at(kept ? &kept->input : nullptr, *frames.input, bar.timestamp) : std::nullopt;
            if (child) {
                // An input ends at its opening plus its length, wherever it stands on the grid
                // of the hours. Only the end of its day cuts it.
                const auto input_end = std::max(child->close, std::min(day->second,
                    internal::row_end(bar.timestamp, *child, *frames.input, timezone, session)));
                // The caller may close beyond its final print. Do not spend
                // that close while another input before it can still come.
                auto horizon = caller_close ? std::max(input_end, *caller_close) : input_end;
                if (day->second == period->close && next && *next >= day->second) {
                    // When this was the last whole slot of the chart, the next input shows that
                    // the clipped one is empty. An unknown next can still be in it.
                    const auto slot = finer ? period_at(nullptr, *chart_tf, bar.timestamp) : child;
                    if (slot && day->second - slot->close < slot->close - slot->open)
                        horizon = std::max(horizon, day->second);
                }
                if (next && *next > bar.timestamp) {
                    horizon = std::min(horizon, *next);
                    // The day can end a chart bar early, so the next day can open
                    // inside its width. After the last listed day the hours say it.
                    const auto next_day_begins = [&] {
                        return day + 1 != dates.end() ? day[1].first <= *next
                            : crosses_boundary(bar.timestamp, *next, CalendarPeriod::DAY, timezone, session);
                    };
                    // A raw input off the regular grid can still belong to
                    // this period. Include it before publishing the close.
                    if (horizon >= period->close && requested->unit() == native_calendar::TimeframeUnit::Day
                        && caller_close && *next < *caller_close && !next_day_begins()) {
                        horizon = bar.timestamp;
                    } else if (horizon >= period->close && *next < day->second) {
                        // It lies in the same listed day.
                        const auto after = period_at(periods, *requested, *next);
                        if (after && after->open == period->open
                            && (requested->unit() != native_calendar::TimeframeUnit::Day
                                || TradingCalendarScope::holds_chart_open(*next, timezone, session)))
                            horizon = bar.timestamp;
                    }
                }
                auto result = aggregator.feed(bar, *period, horizon);
                result.merges = merges;
                return result;
            }
        }
    }
    // The hours end each requested bar, one within a day too: a list those of the
    // days it names, the usual ones the others. Where the chart's bars stop before
    // that end, the bar stays open until the first one of the next day.
    if (next && hours_end_requests()) {
        const auto step = internal::tf_to_clock_seconds(input) * int64_t{1000};
        bool ahead = false;
        if (step > 0 && *next - step > bar.timestamp) {
            // A finer input stands for the chart bar that holds it.
            auto end = caller_close.value_or(bar.timestamp + step);
            if (const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(bar.timestamp))
                end = std::max(end, chart->last_traded_close_ms);
            if (slot_close) end = std::max(end, *slot_close);
            ahead = aggregator.close_ahead(bar.timestamp, end);
        }
        aggregator.set_early_close_completes(!ahead);
        // Several days end at their own close, not where the next bar leaves them.
        if (ahead && aggregator.counts_days()) next.reset();
    } else if (next && !data_end_days()) {
        // A program's bar waits by the type of the symbol. On hours that begin at night the last
        // whole slot ends a day all the same, once the next input lies behind the day.
        const auto slot = last_chart_slot_close(bar.timestamp, aggregator.input_seconds(), timezone, session);
        aggregator.set_early_close_completes(slot && *next >= *slot
                                             && !aggregator.close_ahead(bar.timestamp, *slot));
    }
    const bool within_day = aggregator.calendar_period() == CalendarPeriod::NONE;
    auto confirmation = within_day ? NativeCloseConfirmation{confirmed}
        : aggregator.native_period_confirmation(target, input, confirmed);
    const auto& consumer = NativeExecutionConsumer::bound(*this);
    confirmation.waits_round_the_clock = !consumer.type_ends_short_periods();
    confirmation.dated_by_first_bar = consumer.first_bar_dates_periods();
    confirmation.slot_close = slot_close;
    auto result = within_day ? aggregator.feed(bar, next, caller_close, confirmation)
        : aggregator.feed(bar, next, caller_close, input, target, confirmation);
    // Between the listed days the next input can lie on one of them, and is asked for there.
    if (!dates.empty()) result.merges = {};
    result.merges.until = std::min(result.merges.until, held_until);
    return result;
}

void BacktestEngine::feed_security_eval_state(
        SecurityEvalState& state, const Bar& input_bar, const std::string& feed_tf,
        bool confirmed, std::optional<int64_t> next) {
    const auto result = aggregate_security_input(state, input_bar, feed_tf, confirmed, next);
    if (result.earlier_completion)
        evaluate_security_completion(state, result.earlier_completion->bar,
                                     result.earlier_completion->sub_bar_count,
                                     security_eval_ambient(state));
    if (result.is_complete)
        evaluate_security_completion(state, result.bar, result.sub_bar_count,
                                     security_eval_ambient(state));
}

void BacktestEngine::evaluate_security_completion(
        SecurityEvalState& state, const Bar& bucket, int input_count, SecurityEvalAmbient asked) {
    state.current_bar = bucket;
    state.current_sub_bar_count = input_count;
    const auto index = state.eval_complete_count++;
    const auto scope = AmbientEmaSeedingScope::raise(
        NativeExecutionConsumer::bound(*this).pump_ambient(), asked.ema_na_warmup);
    dispatch_security_eval(state, bucket, true, index);
}

AggregatedBar BacktestEngine::aggregate_security_input(
        SecurityEvalState& state, const Bar& input_bar, const std::string& feed_tf,
        bool confirmed, std::optional<int64_t> next, const internal::EarlyOpenings* keeper) {
    // With lookahead a value shows from its bar's first input on and never waits for the last.
    const bool waits = confirmed;
    // An input on a finer feed cannot confirm the chart's own end.
    if (confirmed && state.aggregator.supports_fixed_completion())
        confirmed = script_tf_seconds_ > 0
            && (feed_tf == script_tf_ || (feed_tf == state.evaluator_input_tf ? state.aggregator.input_seconds()
                                                                              : internal::tf_to_clock_seconds(feed_tf))
                                         == script_tf_seconds_);
    // A directly subscribed series runs outside the host's calculation
    // scope. Its own symbol supplies the schedule, not any enclosing run.
    TradingCalendarScope trading_days(nullptr, &daily_stamp_calendar_, &syminfo_, nullptr, keeper);
    // Only the word "regular" keeps a bar out of a day.
    if (syminfo_.session_kind != "regular") trading_days.count_every_bar();
    // A known successor can identify the last input of a short session.
    AggregatedBar ab = aggregate_request_input(state.aggregator, input_bar, feed_tf, state.tf,
        next, std::nullopt, confirmed, daily_stamp_calendar_, syminfo_.timezone, syminfo_.session);
    if (waits)
        NativeExecutionConsumer::bound(*this).note_late_end(*this, state.sec_id, state.tf, state.aggregator,
                                                            ab, input_bar.timestamp);
    if (!ab.sub_bar_count && state.aggregator.calendar_period() == CalendarPeriod::DAY) return ab;
    // The consumer owns the chart pairing, including for a native host
    // without a source adapter. Only a primary chart input closes both.
    if (ab.current_reached_end && feed_tf == security_input_tf_
        && !NativeExecutionConsumer::bound(*this).aggregates_input()) {
        ab = state.aggregator.complete_boundary_input(ab);
    }
    state.feed_count++;
    if (ab.earlier_completion) substitute_native_security_bar(state, ab.earlier_completion->bar);
    if (ab.is_complete) {
        substitute_native_security_bar(state, ab.bar);
    } else {
        state.current_bar = ab.bar;
        state.current_sub_bar_count = ab.sub_bar_count;
    }
    return ab;
}

}  // namespace pineforge
