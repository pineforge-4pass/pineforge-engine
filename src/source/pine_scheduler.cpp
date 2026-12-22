#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>
#include "../engine_internal.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_feed_period.hpp"
#include "../native_calendar_memo.hpp"

#include <algorithm>
#include <limits>

namespace pineforge::source {

namespace {

bool higher_request(int requested_seconds, CalendarPeriod period, int chart_seconds, const std::string& chart) {
    return chart_seconds > 0
        && (requested_seconds > chart_seconds || (period != CalendarPeriod::NONE && !tf_is_daily_or_higher(chart))
            || (requested_seconds == -1 && period == CalendarPeriod::MONTH));
}

// Historical lookahead on reads the requested bar, including its period count,
// on the first chart child. A later child does not advance requested history.
class HistoricalPeriods {
public:
    HistoricalPeriods(const TimeframeAggregator& buckets, int seconds, CalendarPeriod period,
                      const std::optional<native_calendar::Timeframe>& requested,
                      const SessionDates& dates, const std::string& tz,
                      const std::string& session)
        : buckets_(buckets), dates_(dates), tz_(tz), session_(session),
          seconds_(seconds), period_(period), requested_(requested),
          calendar_(period_ != CalendarPeriod::NONE
              ? native_calendar::kept_calendar(session, tz) : nullptr) {}

    std::optional<SessionPeriod> scheduled(std::int64_t at) const {
        return requested_ && !dates_.empty()
            ? dated_period(dates_, at, *requested_, tz_, session_) : std::nullopt;
    }

    bool holds(std::int64_t at, const std::string& chart) const {
        return period_ != CalendarPeriod::DAY || !internal::tf_is_shorter_than_day(chart)
            || internal::TradingCalendarScope::holds_chart_open(at, tz_, session_);
    }

    bool changes(std::int64_t from, std::int64_t to) const {
        if (!dates_.empty()) {
            const auto a = scheduled(from), b = scheduled(to);
            if (a && b) return a->open != b->open;
        }
        if (buckets_.has_native_periods()) return buckets_.period_changes(from, to);
        if (calendar_ && requested_ && requested_->count() > 1) {
            const auto key = [&](std::int64_t ms) -> std::optional<std::int64_t> {
                const auto covered = session_covered_instant_ms(ms, tz_, session_);
                if (period_ < CalendarPeriod::WEEK)
                    return native_calendar::period_key(*calendar_, *requested_, covered);
                const bool weeks = period_ == CalendarPeriod::WEEK;
                const auto held = weeks ? native_calendar::session_week_ordinal(*calendar_, covered)
                                        : native_calendar::session_month_ordinal(*calendar_, covered);
                if (!held) return std::nullopt;
                // Week 0 began on Monday, day -3.
                const auto first = weeks ? *held * 7 - 3 : internal::month_begins(*held);
                return internal::joined_period(first, period_, requested_->count()).first;
            };
            const auto first = key(from), next = key(to);
            if (first && next) return *first != *next;
        }
        if (period_ == CalendarPeriod::DAY)
            return session_day_index(from, tz_, session_) != session_day_index(to, tz_, session_);
        if (period_ != CalendarPeriod::NONE) return buckets_.period_changes(from, to);
        return internal::intraday_bucket_changes(from, to, seconds_, tz_, session_);
    }

    // Whether the period ends with the chart bar opening at `last`. A day's last bar can
    // trade longer than its width: `chart_close` is where the chart itself ends that bar.
    bool closes(std::int64_t last, std::int64_t input_ms, std::int64_t chart_close) const {
        if (last > std::numeric_limits<std::int64_t>::max() - input_ms) return false;
        const auto end = std::max(last + input_ms, chart_close);
        if (const auto bounds = scheduled(last)) return end >= bounds->close;
        if (calendar_ && requested_) {
            // The default week dates periods without a bar. When only this default
            // leaves out the last bar, its period ends by the same hours on any day.
            const auto own = native_calendar::day_at_hand(*calendar_, last);
            const auto& hours = own ? *own->hours : native_calendar::schedule_at(*calendar_, last);
            std::optional<native_calendar::SessionCalendar> any_day;
            if (!hours.declared_days() && !native_calendar::in_session(*calendar_, last)
                && passes_session_filter(session_, tz_, last)) any_day = hours.without_day_mask();
            const auto interval = native_calendar::interval_containing(any_day ? *any_day : *calendar_,
                *requested_, *requested_, session_covered_instant_ms(last, tz_, session_),
                internal::WeekCount::each_year);
            if (interval) return end >= interval->last_traded_close_ms;
        }
        return changes(last, end);
    }

    static void merge(Bar& aggregate, const Bar& child) {
        aggregate.high = std::max(aggregate.high, child.high);
        aggregate.low = std::min(aggregate.low, child.low);
        aggregate.close = child.close;
        aggregate.volume += child.volume;
    }

    // Start on a held child. Leave at on the first held child of the
    // next group, and last on the last contributor, even across a gap.
    Bar collect(PineScheduler::InputView bars, std::size_t& at, std::size_t& last,
                const std::string& chart) const {
        last = at++;
        Bar aggregate = bars[last];
        while (at < bars.size()) {
            if (!holds(bars[at].timestamp, chart)) {
                ++at;
                continue;
            }
            if (changes(bars[last].timestamp, bars[at].timestamp)) break;
            last = at++;
            merge(aggregate, bars[last]);
        }
        return aggregate;
    }

private:
    const TimeframeAggregator& buckets_;
    const SessionDates& dates_;
    const std::string& tz_;
    const std::string& session_;
    int seconds_;
    CalendarPeriod period_;
    const std::optional<native_calendar::Timeframe>& requested_;
    const native_calendar::SessionCalendar* calendar_;
};

} // namespace

void PineStrategyHost::read_request_periods(
        TimeframeAggregator& aggregator, const std::string& timeframe, bool lookahead,
        std::size_t& next_row, std::int64_t stamp, bool has_rows,
        const native_calendar::NativeInterval& chart,
        const std::function<void(const AggregatedBar&)>& publish) {
    const auto requested = native_calendar::parse_timeframe(timeframe);
    const HistoricalPeriods periods(aggregator, request_clock_seconds(timeframe),
                                    CalendarPeriod::NONE, requested, symbol_calendar_,
                                    syminfo_.timezone, syminfo_.session);
    // A listed day can open later than the chart's usual first bar.
    auto start = chart.open_ms;
    if (const auto* day = dated_session(symbol_calendar_, stamp)) start = std::max(start, day->first);
    // A chart bar before the forming one does not know the forming one's rows.
    const auto input = scheduler_.retained_input();
    const bool tail = historical_tail_enabled() && !input.empty();
    const bool forming = tail && input.back().timestamp < chart.next_period_open_ms;
    auto known = std::numeric_limits<std::int64_t>::max();
    if (tail && !forming) {
        const auto last = NativeExecutionConsumer::bound(*this)
                              .script_calendar_interval(input.back().timestamp);
        if (last) known = last->open_ms;
    }
    // A period can open in a break and trade only behind it. If its label still ends it
    // by this chart bar's end, with the period before it, the chart bar reads both.
    const auto ended = [&](std::int64_t row) {
        const auto& tz = syminfo_.timezone;
        const auto& session = syminfo_.session;
        const auto open = aggregator.bucket_open_ms(row);
        return session_trades_at(session, tz, row) && !session_trades_at(session, tz, open)
            && session_intraday_bucket_end_ms(open, request_clock_seconds(timeframe), tz, session)
                <= chart.next_period_open_ms;
    };

    const auto read = [&](const auto& source) {
        bool taken = false, later = false;
        int count = 0;
        while (next_row < source.size()) {
            const Bar row = source[next_row];
            if (row.timestamp >= known) break;
            later = !has_rows ? row.timestamp >= stamp
                : lookahead ? row.timestamp > start && periods.changes(start, row.timestamp)
                            : row.timestamp >= chart.next_period_open_ms && !ended(row.timestamp);
            if (later) break;
            ++next_row;
            if (outside_request_data(row.timestamp)
                || request_input_excluded(timeframe, row.timestamp, &aggregator, taken)) continue;
            taken = true;
            std::optional<std::int64_t> next;
            if (next_row < source.size()) next = source[next_row].timestamp;
            const auto result = aggregate_request_input(aggregator, row, security_input_tf_,
                timeframe, next, std::nullopt, true, symbol_calendar_,
                syminfo_.timezone, syminfo_.session);
            if (result.earlier_completion)
                publish({result.earlier_completion->bar, true,
                         result.earlier_completion->sub_bar_count});
            if (result.is_complete) publish(result);
            count = result.is_complete ? 1 : result.sub_bar_count;
        }
        if (!aggregator.has_pending_partial()) return;
        // The last row of a period can be missing. The period is over all the
        // same when a row of a later one is known, or the next chart bar opens in one.
        if (has_rows && (lookahead ? later : !forming && (periods.changes(source[next_row - 1].timestamp,
                chart.next_period_open_ms) || (later && ended(source[next_row - 1].timestamp)))))
            publish(aggregator.complete_pending_partial());
        else if (lookahead && taken)
            publish({aggregator.current(), false, count});
    };
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) return read(aux_security_bars_);
#endif
    read(input);
}

bool PineStrategyHost::feed_historical_request(PineRuntimeSecurityCursor& cursor,
        const RuntimeContextEvent& event, std::int64_t previous_input,
        const PineRuntimeSecurityCursor::Delivery& publish) {
    const bool reads_periods = !cursor.lower_array
        && reads_request_periods(cursor.timeframe, cursor.lookahead_on);
    if (!reads_periods && (cursor.lower_array || cursor.gaps_on || cursor.heikinashi
        || scheduler_.retains_stream() || historical_tail_enabled()
        || !scheduler_.retained_input_is_chart())) return false;
    const auto bars = scheduler_.retained_input();
    if (event.index >= bars.size() || bars[event.index].timestamp != event.bar.timestamp)
        return false;
    const int seconds = cursor.seconds_;
    const auto period = cursor.period_;
    if (!higher_request(seconds, period, script_tf_seconds_, script_tf_)) return false;

    const auto deliver = [&](Bar bar, bool complete) {
        if (!native_security_feeds_.empty()) {
            const auto key = internal::native_feed_period(cursor.timeframe);
            for (const auto& feed : native_security_feeds_) {
                if (internal::native_feed_period(feed.tf) != key) continue;
                const auto it = std::lower_bound(feed.bars.begin(), feed.bars.end(), bar.timestamp,
                    [](const Bar& row, std::int64_t stamp) { return row.timestamp < stamp; });
                if (it != feed.bars.end() && it->timestamp == bar.timestamp
                    && !outside_request_data(it->timestamp))
                    bar = *it;
                break;
            }
        }
        publish(bar, complete);
    };

    const auto trading_days = scoped_trading_days();
    std::size_t at = event.index;
    std::optional<std::int64_t> next, close;
    if (reads_periods) {
        // The first input of a chart bar reads all of its periods.
        if (cursor.chart_open != event.bar.timestamp) return true;
        bool stands_in = false;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        // A chart bar without finer rows stands in for them, unless lookahead
        // has already read past it.
        const auto& slices = aux_security_chart_begin_;
        const bool has_rows = !aux_security_feed_enabled() || at >= slices.size()
            || slices[at] != std::numeric_limits<std::size_t>::max();
        stands_in = !has_rows && (cursor.next_row == 0
            || aux_security_bars_.timestamp(cursor.next_row - 1) < cursor.chart_open);
#else
        const bool has_rows = true;
#endif
        const auto chart = NativeExecutionConsumer::bound(*this)
                               .script_calendar_interval(cursor.chart_open);
        if (chart)
            read_request_periods(cursor.aggregator, cursor.timeframe, cursor.lookahead_on,
                cursor.next_row, cursor.chart_open, has_rows, *chart, [&](const AggregatedBar& period) {
                    // The official prices of a forming period are not known yet.
                    if (period.is_complete || !historical_tail_enabled())
                        deliver(period.bar, period.is_complete);
                    else
                        publish(period.bar, false);
                });
        if (!stands_in) return true;
        close = cursor.chart_open + static_cast<std::int64_t>(script_tf_seconds_) * 1000;
        next = chart ? chart->next_period_open_ms : *close;
    }
    if (reads_periods || !cursor.lookahead_on) {
        if (at + 1 < bars.size()) next = bars[at + 1].timestamp;
        auto result = aggregate_request_input(cursor.aggregator, event.bar, input_tf_,
            cursor.timeframe, next, close, true, symbol_calendar_, cursor.timezone, cursor.session);
        if (result.current_reached_end)
            result = cursor.aggregator.complete_boundary_input(result);
        if (result.earlier_completion) deliver(result.earlier_completion->bar, true);
        if (result.is_complete) deliver(result.bar, true);
        else if (cursor.lookahead_on) publish(cursor.aggregator.current(), false);
        return true;
    }

    if (!historical_security_lookahead_projection_
        || (!historical_security_lookahead_projection_explicit_
            && straddles_chart_bars(cursor.timeframe)))
        return false;
    const HistoricalPeriods periods(cursor.aggregator, seconds, period, cursor.requested_, symbol_calendar_,
                                    cursor.timezone, cursor.session);
    if (!periods.holds(bars[at].timestamp, script_tf_)) return true;
    if (cursor.requested_index >= 0) {
        auto before = at;
        while (before && !periods.holds(previous_input, script_tf_))
            previous_input = bars[--before].timestamp;
        if (periods.holds(previous_input, script_tf_) && !periods.changes(previous_input, bars[at].timestamp))
            return true;
    }
    std::size_t last;
    Bar projected = periods.collect(bars, at, last, script_tf_);
    if (const auto bounds = periods.scheduled(projected.timestamp))
        projected.timestamp = bounds->open;
    else
        projected.timestamp = cursor.aggregator.bar_label_ms(projected.timestamp);
    const auto step = static_cast<std::int64_t>(script_tf_seconds_) * 1000;
    deliver(projected, at < bars.size() || periods.closes(bars[last].timestamp, step,
                                                          chart_bar_close_ms(bars[last].timestamp)));
    return true;
}

void PineStrategyHost::init_security_eval_states_for_run(
        const std::string& effective_input_tf) {
    request_inputs_.clear();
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
        pine.next_row = 0;
        pine.historical_projections = {};
        pine.historical_projection_cursor = 0;
        pine.historical_projection_dispatched = false;
        state.native_feed_index = -1;
        state.native_bars_by_label.clear();
        state.aggregator = TimeframeAggregator();
        if (pine.uses_native_intrabar_feed()) state.evaluator_input_tf = state.tf;
        if (pine.lower_tf_array_requested && !pine.lower_tf_use_input) continue;
        const int ratio = tf_ratio(state.evaluator_input_tf, state.tf);
        if (ratio > 1 || ratio == -1 || (ratio == 1 && internal::joined_by_calendar(state.tf, state.evaluator_input_tf))
            || reads_request_periods(state.tf, pine.lookahead_on))
            state.aggregator = TimeframeAggregator(
                state.tf, state.evaluator_input_tf, syminfo_.timezone, syminfo_.session);
        state.aggregator.set_week_count(internal::WeekCount::each_year);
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

    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        const bool site_default_projection = !explicit_projection_on
            && !pine.historical_lookahead_projection;
        const int requested_seconds = internal::tf_to_clock_seconds(state.tf);
        const auto period = calendar_period_for(state.tf);
        const bool eligible = !pine.lower_tf_requested && !pine.lower_tf_emulation
            && !pine.lower_tf_use_input && pine.lookahead_on && !pine.gaps_on
            && !pine.heikinashi && higher_request(requested_seconds, period, script_seconds, script_tf_);
        if (!eligible) continue;

        // Without a native clock, a chart bar straddling two fixed periods cannot
        // supply their closes. With that clock, a per-site projection fills only
        // missing rows. Explicit option 1 keeps main's pre-straddle-gate behaviour;
        // the default projection applies only when requested_tf is a whole multiple
        // of script_tf.
        if (!explicit_projection_on
            && straddles_chart_bars(state.tf)
            && (site_default_projection || !pine_native_fixed_security_clock(state))) {
            continue;
        }

        // An evaluation installs a day partition of its own, and the host can
        // change its feeds during the run. Every period is cut on these two.
        auto& held = pine.historical_projections;
        held.active_days = active_native_day_partition();
        held.daily_feed = has_native_daily_feed() ? &chart_day_partition_ : nullptr;
        held.confirmed = static_cast<std::size_t>(n_input - forming_tail);
        held.by_default = site_default_projection;
        read_projected_periods(state, pine, true);
    }
}

// Read periods until the present one and the next are held. `start` first
// looks for the input that opens the run's first period.
void PineStrategyHost::read_projected_periods(
        SecurityEvalState& state, PineSecurityEvalState& pine, bool start) {
    auto& held = pine.historical_projections;
    const auto input = scheduler_.retained_input();
    auto& at = held.next_input;
    if (held.size() > 1 || at >= input.size()) return;

    const auto child_instant_ms = [&](std::size_t child) -> std::int64_t {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        if (aux_security_feed_enabled() && child < aux_security_chart_begin_.size()
            && aux_security_chart_begin_[child] < aux_security_bars_.size()) {
            // The caller holds the present row by reference. Reading the row
            // itself would move that feed's walk under it; its time doesn't.
            return aux_security_bars_.timestamp(aux_security_chart_begin_[child]);
        }
#endif
        return input[child].timestamp;
    };
    const NativeDayPartitionScope active_days(held.active_days);
    const internal::TradingCalendarScope trading_days(held.daily_feed, &symbol_calendar_, &syminfo_, nullptr,
                                                      early_openings());
    const native_calendar::CalendarUse use(chart_clock_.symbol, syminfo_.session, syminfo_.timezone);
    const auto period = calendar_period_for(state.tf);
    const auto requested = native_calendar::parse_timeframe(state.tf);
    const HistoricalPeriods periods(state.aggregator, internal::tf_to_clock_seconds(state.tf), period,
                                    requested, symbol_calendar_, syminfo_.timezone, syminfo_.session);
    const PineScheduler::InputView confirmed(input.data(), held.confirmed);
    const bool forming_tail = confirmed.size() < input.size();
    if (start) {
        while (at < input.size()
               && (!periods.holds(input[at].timestamp, script_tf_)
                   || request_input_excluded(state, child_instant_ms(at)))) {
            ++at;
        }
        if (at == input.size()) return;
        historical_security_lookahead_projection_active_ = true;
        held.first_child_ms = child_instant_ms(at);
        held.holds_tail = forming_tail && periods.holds(input.back().timestamp, script_tf_);
        held.reads_tail = held.holds_tail
            && !request_input_excluded(state, child_instant_ms(input.size() - 1));
    }

    const auto publish_group = [&](std::size_t begin, const Bar& aggregate, bool complete) {
        Bar projected = aggregate;
        // It opens where its timeframe does, also when the first chart bar in it comes later.
        if (held.by_default) projected.timestamp = state.aggregator.bar_label_ms(aggregate.timestamp);
        const auto bounds = periods.scheduled(aggregate.timestamp);
        if (bounds) projected.timestamp = bounds->open;
        held.push_back(HistoricalSecurityProjection{projected, child_instant_ms(begin), complete});
        // Resolve the chart's official OHLCV once. Live substitutions and
        // their diagnostic counts still belong to the real completion.
        if (pine.separate_chart_publication && state.native_feed_index >= 0
            && (!forming_tail || complete)) {
            const auto native = state.native_bars_by_label.find(bounds ? bounds->open
                : state.aggregator.bar_label_ms(aggregate.timestamp));
            if (native) {
                auto& bar = held.back().bar;
                bar = *native;
                bar.timestamp = bounds ? bounds->open : aggregate.timestamp;
            }
        }
    };

    const std::int64_t input_ms =
        static_cast<std::int64_t>(internal::tf_to_clock_seconds(script_tf_)) * 1000;
    while (held.size() < 2 && at < input.size()) {
        Bar tail = input.back();
        if (at < confirmed.size()) {
            const auto begin = at;
            std::size_t last;
            Bar aggregate = periods.collect(confirmed, at, last, script_tf_);
            const bool continues = held.holds_tail && at == confirmed.size()
                && !periods.changes(confirmed[last].timestamp, tail.timestamp);
            const bool complete = at < confirmed.size() || (held.holds_tail
                ? !continues : periods.closes(confirmed[last].timestamp, input_ms,
                                              chart_bar_close_ms(confirmed[last].timestamp)));
            publish_group(begin, aggregate, complete);
            if (continues) {
                periods.merge(aggregate, tail);
                tail = aggregate;
            }
        }
        if (at == confirmed.size()) {
            if (held.reads_tail) publish_group(input.size() - 1, tail, false);
            at = input.size();
        }
    }
}

void PineStrategyHost::clear_historical_security_lookahead_projections() {
    historical_security_lookahead_projection_active_ = false;
    for (auto& entry : pine_security_states_) {
        entry.second.historical_projections = {};
        entry.second.historical_projection_cursor = 0;
        entry.second.historical_projection_dispatched = false;
    }
}

} // namespace pineforge::source
