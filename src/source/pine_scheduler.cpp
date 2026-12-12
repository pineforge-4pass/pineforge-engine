#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <limits>

namespace pineforge::source {

void PineStrategyHost::init_security_eval_states_for_run(
        const std::string& effective_input_tf) {
    security_next_input_ms_ = 0;
    security_calling_close_ms_ = 0;
    for (auto& state : security_eval_states_) {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        state.evaluator_input_tf = security_site_input_tf(state.sec_id, effective_input_tf);
#else
        state.evaluator_input_tf = effective_input_tf;
#endif
        state.fixed_clock = FixedPeriodClock{};
        state.feed_count = 0;
        state.eval_complete_count = 0;
        state.eval_partial_count = 0;
        state.current_bar = Bar{};
        state.current_sub_bar_count = 0;
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        pine.lower_tf_sub_bar_index = 0;
        pine.lower_tf_input_buffer.clear();
        pine.first_bucket_published = false;
        pine.deferred_aux.clear();
        pine.slice_open_label = 0;
        pine.last_published_label = 0;
        pine.native_gap_chart_open.reset();
        pine.historical_projections.clear();
        pine.historical_projection_cursor = 0;
        pine.historical_projection_dispatched = false;
        state.native_feed_index = -1;
        state.native_bars_by_label.clear();
        state.aggregator = TimeframeAggregator();
        if (pine.lower_tf_emulation || pine.lower_tf_use_input) continue;
        const int ratio = tf_ratio(state.evaluator_input_tf, state.tf);
        if (ratio > 1 || ratio == -1)
            state.aggregator = TimeframeAggregator(
                state.tf, state.evaluator_input_tf, syminfo_.timezone, syminfo_.session);
        apply_request_calendar(state.aggregator, state.tf);
    }
}

void PineStrategyHost::prepare_historical_security_lookahead_projections(
        const Bar* input_bars, int n_input, const std::string& effective_input_tf) {
    clear_historical_security_lookahead_projections();
    const int input_seconds = internal::tf_to_clock_seconds(effective_input_tf);
    const int script_seconds = script_tf_seconds_;
    if (stream_warmup_mode_ || effective_input_tf != script_tf_ || input_bars == nullptr
        || n_input <= 0 || input_seconds <= 0 || script_seconds <= 0) {
        return;
    }

    const bool explicit_projection_on = historical_security_lookahead_projection_explicit_
        && historical_security_lookahead_projection_;
    const bool default_projection_on = !historical_security_lookahead_projection_explicit_
        && historical_security_lookahead_projection_
        && !realtime_tail_ && !probe_suppress_tail_logic_;

    const std::int64_t input_ms = static_cast<std::int64_t>(input_seconds) * 1000;
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        // The default is decided per site, from this site's own mark, the run
        // options and its feed: another site's mark never changes its values.
        // Historical daily bars read their week's final close from the first day,
        // including when a native feed supplies the calendar week.
        const bool site_default_projection = default_projection_on
            && !pine.historical_lookahead_projection
            && (state.native_feed_index < 0
                || (script_seconds == kSecPerDay
                    && calendar_period_for(script_tf_) == CalendarPeriod::DAY
                    && state.aggregator.calendar_period() == CalendarPeriod::WEEK
                    && internal::tf_to_clock_seconds(state.tf) == 7 * kSecPerDay));
        if (!explicit_projection_on && !pine.historical_lookahead_projection
            && !site_default_projection)
            continue;
        const int requested_seconds = internal::tf_to_clock_seconds(state.tf);
        const auto period = calendar_period_for(state.tf);
        const bool calendar_month = requested_seconds == -1 && period == CalendarPeriod::MONTH;
        const bool eligible = !pine.lower_tf_requested && !pine.lower_tf_emulation
            && !pine.lower_tf_use_input && pine.lookahead_on && !pine.gaps_on
            && !pine.heikinashi
            && (calendar_month || requested_seconds > script_seconds);
        if (!eligible) continue;

        // Without a native clock, a chart bar straddling two fixed periods cannot
        // supply their closes. With that clock, a per-site projection fills only
        // missing rows. Explicit option 1 keeps main's pre-straddle-gate behaviour;
        // the default projection applies only when requested_tf is a whole multiple
        // of script_tf.
        if (!explicit_projection_on
            && period == CalendarPeriod::NONE
            && calendar_period_for(script_tf_) == CalendarPeriod::NONE
            && requested_seconds % script_seconds != 0
            && (site_default_projection || !pine_native_fixed_security_clock(state))) {
            continue;
        }

        auto child_instant_ms = [&](int child) -> std::int64_t {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
            if (aux_security_feed_enabled()) {
                const std::size_t index = static_cast<std::size_t>(child);
                if (index < aux_security_chart_begin_.size()
                    && aux_security_chart_begin_[index] < aux_security_bars_.size()) {
                    const std::int64_t begin_ms =
                        aux_security_bars_[aux_security_chart_begin_[index]].timestamp;
                    return chart_takes_pre_chart_rules()
                        ? std::max(security_first_chart_bar_ms_, begin_ms) : begin_ms;
                }
            }
#endif
            return input_bars[child].timestamp;
        };
        int projection_begin = 0;
        while (projection_begin < n_input
               && security_input_precedes_range_start(
                   state, child_instant_ms(projection_begin))) {
            ++projection_begin;
        }
        if (projection_begin >= n_input) continue;
        historical_security_lookahead_projection_active_ = true;
        const bool forming_tail = pine.historical_lookahead_projection
            && (realtime_tail_ || probe_suppress_tail_logic_);
        const int projection_count = n_input - projection_begin;
        const int expected_children = std::max(
            1, (calendar_month ? 31 * 86400 : requested_seconds) / input_seconds);
        pine.historical_projections.reserve(
            static_cast<std::size_t>(projection_count / expected_children) + 1 + forming_tail);
        pine.historical_projection_cursor = 0;
        pine.historical_projection_dispatched = false;
        // The ordinary evaluator uses counted calendar intervals for nD/nW/nM.
        // Keep the separate chart value on its slot even across a unit boundary.
        const auto counted = pine.separate_chart_publication && period != CalendarPeriod::NONE
            && !state.aggregator.has_native_periods()
            ? native_calendar::parse_timeframe(state.tf) : std::nullopt;
        const auto calendar = counted && counted->count() > 1
            ? native_calendar::parse_session(syminfo_.session, syminfo_.timezone) : std::nullopt;
        // Both times are known. The session-day ordinal keeps even the last millisecond of a day.
        const auto requested = symbol_calendar_.empty() ? std::nullopt
            : native_calendar::parse_timeframe(state.tf);
        const auto scheduled = [&](std::int64_t at) {
            return requested ? dated_period(symbol_calendar_, at, *requested,
                syminfo_.timezone, syminfo_.session) : std::nullopt;
        };
        auto crosses_requested_boundary = [&](std::int64_t from_ms, std::int64_t to_ms) {
            if (requested) {
                const auto a = scheduled(from_ms), b = scheduled(to_ms);
                if (a && b) return a->open != b->open;
            }
            if (state.aggregator.has_native_periods())
                return state.aggregator.period_changes(from_ms, to_ms);
            if (calendar) {
                const auto key = [&](std::int64_t ms) {
                    return native_calendar::period_key(*calendar, *counted,
                        session_covered_instant_ms(ms, syminfo_.timezone, syminfo_.session));
                };
                const auto first = key(from_ms), next = key(to_ms);
                if (first && next) return *first != *next;
            }
            if (period == CalendarPeriod::DAY)
                return session_day_index(from_ms, syminfo_.timezone, syminfo_.session)
                    != session_day_index(to_ms, syminfo_.timezone, syminfo_.session);
            if (period != CalendarPeriod::NONE)
                return crosses_boundary(from_ms, to_ms, period, syminfo_.timezone, syminfo_.session);
            return internal::intraday_bucket_changes(from_ms, to_ms, requested_seconds,
                                                     syminfo_.timezone, syminfo_.session);
        };
        auto merge = [](Bar& aggregate, const Bar& child) {
            aggregate.high = std::max(aggregate.high, child.high);
            aggregate.low = std::min(aggregate.low, child.low);
            aggregate.close = child.close;
            aggregate.volume += child.volume;
        };
        auto publish_group = [&](int begin, const Bar& aggregate, bool complete) {
            Bar projected = aggregate;
            if (site_default_projection && period != CalendarPeriod::NONE)
                projected.timestamp = state.aggregator.bar_label_ms(aggregate.timestamp);
            const auto bounds = scheduled(aggregate.timestamp);
            if (bounds) projected.timestamp = bounds->open;
            pine.historical_projections.push_back(
                HistoricalSecurityProjection{projected, child_instant_ms(begin), complete});
            // Resolve the chart's official OHLCV once. Live substitutions and
            // their diagnostic counts still belong to the real completion.
            if (pine.separate_chart_publication && state.native_feed_index >= 0
                && (!forming_tail || complete)) {
                const auto native = state.native_bars_by_label.find(bounds ? bounds->open
                    : state.aggregator.bar_label_ms(aggregate.timestamp));
                if (native != state.native_bars_by_label.end()) {
                    auto& bar = pine.historical_projections.back().bar;
                    bar = native->second;
                    bar.timestamp = bounds ? bounds->open : aggregate.timestamp;
                }
            }
        };

        int group_begin = projection_begin;
        Bar aggregate = input_bars[projection_begin];
        for (int i = projection_begin + 1; i < n_input; ++i) {
            const bool new_period =
                crosses_requested_boundary(aggregate.timestamp, input_bars[i].timestamp);
            // Publish the confirmed prefix before including a forming child. Within the
            // same period that child's update still needs the prefix's open, range and volume.
            if (new_period || (forming_tail && i == n_input - 1)) {
                publish_group(group_begin, aggregate, new_period);
                group_begin = i;
            }
            if (new_period) {
                aggregate = input_bars[i];
            } else {
                merge(aggregate, input_bars[i]);
            }
        }
        bool final_complete = false;
        const std::int64_t last_timestamp = input_bars[n_input - 1].timestamp;
        if (!forming_tail && last_timestamp <= std::numeric_limits<std::int64_t>::max() - input_ms)
            final_complete = crosses_requested_boundary(last_timestamp, last_timestamp + input_ms);
        if (!forming_tail) {
            if (const auto bounds = scheduled(last_timestamp))
                final_complete = bounds->close - last_timestamp <= input_ms;
        }
        publish_group(group_begin, aggregate, final_complete);
    }
}

void PineStrategyHost::clear_historical_security_lookahead_projections() {
    historical_security_lookahead_projection_active_ = false;
    for (auto& entry : pine_security_states_) {
        entry.second.historical_projections.clear();
        entry.second.historical_projection_cursor = 0;
        entry.second.historical_projection_dispatched = false;
    }
}

} // namespace pineforge::source
