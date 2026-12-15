#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>
#include "../native_feed_period.hpp"

#include <algorithm>
#include <limits>

namespace pineforge::source {

namespace {

bool higher_request(int requested_seconds, CalendarPeriod period, int chart_seconds) {
    return chart_seconds > 0
        && (requested_seconds > chart_seconds
            || (requested_seconds == -1 && period == CalendarPeriod::MONTH));
}

bool straddles_fixed_periods(int requested_seconds, CalendarPeriod period,
                             int chart_seconds, const std::string& chart) {
    return period == CalendarPeriod::NONE && calendar_period_for(chart) == CalendarPeriod::NONE
        && requested_seconds % chart_seconds != 0;
}

// Historical lookahead on reads the requested bar, including its period count,
// on the first chart child. A later child does not advance requested history.
class HistoricalPeriods {
public:
    HistoricalPeriods(const TimeframeAggregator& buckets, const std::string& tf,
                      const SessionDates& dates, const std::string& tz,
                      const std::string& session)
        : buckets_(buckets), dates_(dates), tz_(tz), session_(session),
          seconds_(internal::tf_to_clock_seconds(tf)), period_(calendar_period_for(tf)),
          requested_(native_calendar::parse_timeframe(tf)),
          calendar_(period_ != CalendarPeriod::NONE
              ? native_calendar::parse_session(session, tz) : std::nullopt) {}

    std::optional<SessionPeriod> scheduled(std::int64_t at) const {
        return requested_ && !dates_.empty()
            ? dated_period(dates_, at, *requested_, tz_, session_) : std::nullopt;
    }

    bool changes(std::int64_t from, std::int64_t to) const {
        if (!dates_.empty()) {
            const auto a = scheduled(from), b = scheduled(to);
            if (a && b) return a->open != b->open;
        }
        if (buckets_.has_native_periods()) return buckets_.period_changes(from, to);
        if (calendar_ && requested_ && requested_->count() > 1) {
            const auto key = [&](std::int64_t ms) {
                return native_calendar::period_key(*calendar_, *requested_,
                    session_covered_instant_ms(ms, tz_, session_));
            };
            const auto first = key(from), next = key(to);
            if (first && next) return *first != *next;
        }
        if (period_ == CalendarPeriod::DAY)
            return session_day_index(from, tz_, session_) != session_day_index(to, tz_, session_);
        if (period_ != CalendarPeriod::NONE) return buckets_.period_changes(from, to);
        return internal::intraday_bucket_changes(from, to, seconds_, tz_, session_);
    }

    bool closes(std::int64_t last, std::int64_t input_ms) const {
        if (const auto bounds = scheduled(last)) return bounds->close - last <= input_ms;
        if (last > std::numeric_limits<std::int64_t>::max() - input_ms) return false;
        if (calendar_ && requested_) {
            const auto interval = native_calendar::interval_containing(*calendar_, *requested_,
                session_covered_instant_ms(last, tz_, session_));
            if (interval) return last + input_ms >= interval->last_traded_close_ms;
        }
        return changes(last, last + input_ms);
    }

    static void merge(Bar& aggregate, const Bar& child) {
        aggregate.high = std::max(aggregate.high, child.high);
        aggregate.low = std::min(aggregate.low, child.low);
        aggregate.close = child.close;
        aggregate.volume += child.volume;
    }

    Bar collect(PineScheduler::InputView bars, std::size_t& at) const {
        Bar aggregate = bars[at++];
        while (at < bars.size() && !changes(aggregate.timestamp, bars[at].timestamp))
            merge(aggregate, bars[at++]);
        return aggregate;
    }

private:
    const TimeframeAggregator& buckets_;
    const SessionDates& dates_;
    const std::string& tz_;
    const std::string& session_;
    int seconds_;
    CalendarPeriod period_;
    std::optional<native_calendar::Timeframe> requested_;
    std::optional<native_calendar::SessionCalendar> calendar_;
};

} // namespace

bool PineStrategyHost::feed_historical_request(PineRuntimeSecurityCursor& cursor,
        const RuntimeContextEvent& event, std::int64_t previous_input,
        const PineRuntimeSecurityCursor::Delivery& publish) {
    if (cursor.lower_array || cursor.gaps_on || cursor.heikinashi || scheduler_.retains_stream()
        || historical_tail_enabled() || !scheduler_.retained_input_is_chart()) return false;
    const auto bars = scheduler_.retained_input();
    if (event.index >= bars.size() || bars[event.index].timestamp != event.bar.timestamp)
        return false;
    const int seconds = internal::tf_to_clock_seconds(cursor.timeframe);
    const auto period = calendar_period_for(cursor.timeframe);
    if (!higher_request(seconds, period, script_tf_seconds_)) return false;

    const auto deliver = [&](Bar bar, bool complete) {
        if (!native_security_feeds_.empty()) {
            const auto key = internal::native_feed_period(cursor.timeframe);
            for (const auto& feed : native_security_feeds_) {
                if (internal::native_feed_period(feed.tf) != key) continue;
                const auto it = std::lower_bound(feed.bars.begin(), feed.bars.end(), bar.timestamp,
                    [](const Bar& row, std::int64_t stamp) { return row.timestamp < stamp; });
                if (it != feed.bars.end() && it->timestamp == bar.timestamp
                    && (!chart_takes_pre_chart_rules() || it->timestamp >= security_first_chart_bar_ms_))
                    bar = *it;
                break;
            }
        }
        publish(bar, complete);
    };

    const auto trading_days = scoped_trading_days();
    std::size_t at = event.index;
    if (!cursor.lookahead_on) {
        const auto next = at + 1 < bars.size() ? bars[at + 1].timestamp : 0;
        auto result = aggregate_request_input(cursor.aggregator, event.bar, input_tf_,
            cursor.timeframe, next, 0, true, symbol_calendar_, cursor.timezone, cursor.session);
        if (result.current_reached_end)
            result = cursor.aggregator.complete_boundary_input(result);
        if (result.earlier_completion) deliver(result.earlier_completion->bar, true);
        if (result.is_complete) deliver(result.bar, true);
        return true;
    }

    if (!historical_security_lookahead_projection_
        || (!historical_security_lookahead_projection_explicit_
            && straddles_fixed_periods(seconds, period, script_tf_seconds_, script_tf_)))
        return false;
    const HistoricalPeriods periods(cursor.aggregator, cursor.timeframe, symbol_calendar_,
                                    cursor.timezone, cursor.session);
    if (cursor.requested_index >= 0 && !periods.changes(previous_input, bars[at].timestamp))
        return true;
    Bar projected = periods.collect(bars, at);
    if (const auto bounds = periods.scheduled(projected.timestamp))
        projected.timestamp = bounds->open;
    else if (period != CalendarPeriod::NONE)
        projected.timestamp = cursor.aggregator.bar_label_ms(projected.timestamp);
    const auto step = static_cast<std::int64_t>(script_tf_seconds_) * 1000;
    deliver(projected, at < bars.size() || periods.closes(bars.back().timestamp, step));
    return true;
}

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
        if (pine.uses_native_intrabar_feed()) state.evaluator_input_tf = state.tf;
        if (pine.lower_tf_array_requested && !pine.lower_tf_use_input) continue;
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

    if (!historical_security_lookahead_projection_) return;
    const bool explicit_projection_on = historical_security_lookahead_projection_explicit_;
    const bool forming_tail = realtime_tail_ || probe_suppress_tail_logic_;

    const std::int64_t input_ms = static_cast<std::int64_t>(input_seconds) * 1000;
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        const bool site_default_projection = !explicit_projection_on
            && !pine.historical_lookahead_projection;
        const int requested_seconds = internal::tf_to_clock_seconds(state.tf);
        const auto period = calendar_period_for(state.tf);
        const bool calendar_month = requested_seconds == -1 && period == CalendarPeriod::MONTH;
        const bool eligible = !pine.lower_tf_requested && !pine.lower_tf_emulation
            && !pine.lower_tf_use_input && pine.lookahead_on && !pine.gaps_on
            && !pine.heikinashi && higher_request(requested_seconds, period, script_seconds);
        if (!eligible) continue;

        // Without a native clock, a chart bar straddling two fixed periods cannot
        // supply their closes. With that clock, a per-site projection fills only
        // missing rows. Explicit option 1 keeps main's pre-straddle-gate behaviour;
        // the default projection applies only when requested_tf is a whole multiple
        // of script_tf.
        if (!explicit_projection_on
            && straddles_fixed_periods(requested_seconds, period, script_seconds, script_tf_)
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
        const int projection_count = n_input - projection_begin;
        const int expected_children = std::max(
            1, (calendar_month ? 31 * 86400 : requested_seconds) / input_seconds);
        pine.historical_projections.reserve(
            static_cast<std::size_t>(projection_count / expected_children) + 1 + forming_tail);
        pine.historical_projection_cursor = 0;
        pine.historical_projection_dispatched = false;
        const HistoricalPeriods periods(state.aggregator, state.tf, symbol_calendar_,
                                        syminfo_.timezone, syminfo_.session);
        auto publish_group = [&](int begin, const Bar& aggregate, bool complete) {
            Bar projected = aggregate;
            if (site_default_projection && period != CalendarPeriod::NONE)
                projected.timestamp = state.aggregator.bar_label_ms(aggregate.timestamp);
            const auto bounds = periods.scheduled(aggregate.timestamp);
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

        const PineScheduler::InputView confirmed(input_bars,
            static_cast<std::size_t>(n_input - forming_tail));
        Bar tail = input_bars[n_input - 1];
        for (std::size_t at = projection_begin; at < confirmed.size();) {
            const int begin = static_cast<int>(at);
            Bar aggregate = periods.collect(confirmed, at);
            const bool continues = forming_tail && at == confirmed.size()
                && !periods.changes(aggregate.timestamp, tail.timestamp);
            const bool complete = at < confirmed.size() || (forming_tail
                ? !continues : periods.closes(confirmed.back().timestamp, input_ms));
            publish_group(begin, aggregate, complete);
            if (continues) {
                periods.merge(aggregate, tail);
                tail = aggregate;
            }
        }
        if (forming_tail) publish_group(n_input - 1, tail, false);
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
