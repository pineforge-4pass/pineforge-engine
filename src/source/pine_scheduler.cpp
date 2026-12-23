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

// Historical lookahead on reads the requested bar, including its period count,
// on the first chart child. A later child does not advance requested history.
class HistoricalPeriods {
public:
    // `chart_of` finds the chart bar of a row that is finer than the chart's bars.
    HistoricalPeriods(const TimeframeAggregator& buckets, int seconds, CalendarPeriod period,
                      const std::optional<native_calendar::Timeframe>& requested,
                      const std::string& chart, const SessionDates& dates, const std::string& tz,
                      const std::string& session, const NativeExecutionConsumer* chart_of = nullptr)
        : buckets_(buckets), dates_(dates), tz_(tz), session_(session),
          seconds_(seconds), period_(period), requested_(requested),
          calendar_(period_ != CalendarPeriod::NONE
              ? native_calendar::kept_calendar(session, tz) : nullptr), chart_of_(chart_of),
          every_bar_(period_ != CalendarPeriod::DAY || !internal::tf_is_shorter_than_day(chart)) {}

    std::optional<SessionPeriod> scheduled(std::int64_t at) const {
        return requested_ && !dates_.empty()
            ? dated_period(dates_, at, *requested_, tz_, session_) : std::nullopt;
    }

    // Where the period opens whose first row is `first`, also when that row comes later.
    std::int64_t label(std::int64_t first) const {
        const auto bounds = scheduled(first);
        return bounds ? bounds->open : buckets_.bar_label_ms(first);
    }

    // A day takes whole chart bars, by their opening, as aggregate_request_input does.
    bool holds(std::int64_t at) const {
        if (every_bar_) return true;
        if (chart_of_) {
            const auto bar = chart_of_->script_calendar_interval(at);
            if (!bar) return true;
            at = bar->eligible_open_ms;
        }
        return internal::TradingCalendarScope::holds_chart_open(at, tz_, session_);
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

    // The instants from `at` on that surely lie in its period. Others are compared.
    internal::BarGrid same_period(std::int64_t at) const {
        internal::BarGrid same;
        same.from = same.until = at;
        if (!dates_.empty()) {
            const auto* day = requested_ ? dated_session(dates_, at) : nullptr;
            internal::BarGrid cells;
            if (!day || !dated_period(dates_, *day, at, *requested_, tz_, session_, &cells) || !cells.holds(at))
                return same;
            same.until = std::min(day->second, cells.width ? std::min(cells.until, cells.at(at).close) : cells.until);
        } else if (buckets_.has_native_periods()) {
            return same;
        } else if (period_ == CalendarPeriod::NONE) {
            same.until = internal::intraday_bucket_until(at, seconds_, tz_, session_);
        } else {
            internal::FeedCalendar clock;
            internal::period_open_until(at, tz_, session_, period_, clock, same.until);
            if (!requested_ || requested_->count() == 1) return same;
            // A counted period holds the whole trading day, one window from its open to its close.
            if (calendar_ && !calendar_->dated() && calendar_->windows().size() < 2
                && session_covered_instant_ms(at, tz_, session_) == at)
                same.until = std::min(same.until, session_period_close_ms(at, tz_, session_, CalendarPeriod::DAY));
            else same.until = at;
        }
        return same;
    }

    // Whether the period ends with the row that opens at `last` and is over at `end`.
    bool closes(std::int64_t last, std::int64_t end) const {
        if (end < last) return false;
        if (const auto bounds = scheduled(last)) return end >= bounds->close;
        // Hours of single dates and days off can end a period at another time than the usual hours.
        std::optional<std::int64_t> listed;
        if (requested_ && requested_->count() == 1 && period_ == CalendarPeriod::DAY) {
            if (const auto day = internal::TradingCalendarScope::corrected_day(last, tz_, session_))
                listed = day->bounds.close;
        } else if (requested_ && requested_->count() == 1) {
            listed = internal::TradingPeriod::dated_close(last, tz_, session_, period_);
        }
        if (listed) return end >= *listed;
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
    Bar collect(PineScheduler::InputView bars, std::size_t& at, std::size_t& last) const {
        last = at++;
        Bar aggregate = bars[last];
        auto same = same_period(aggregate.timestamp);
        while (at < bars.size()) {
            const auto next = bars[at].timestamp;
            if (!holds(next)) {
                ++at;
                continue;
            }
            if (!same.holds(next)) {
                if (changes(bars[last].timestamp, next)) break;
                same = same_period(next);
            }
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
    const NativeExecutionConsumer* chart_of_;
    bool every_bar_;  // else the hours have to hold a bar's opening
};

// The place of the last chart bar that has opened by `ms`.
std::size_t chart_bar_at(PineScheduler::InputView bars, std::int64_t ms) {
    return static_cast<std::size_t>(std::upper_bound(bars.begin(), bars.end(), ms,
        [](std::int64_t at, const Bar& bar) { return at < bar.timestamp; }) - bars.begin()) - 1;
}

// Where the chart bar opens that has an input at `stamp`. A listed day can open later than
// the chart's usual first bar.
std::int64_t chart_bar_start(const native_calendar::NativeInterval& chart, const SessionDates& dates,
                             std::int64_t stamp) {
    const auto* day = dated_session(dates, stamp);
    return day ? std::max(chart.open_ms, day->first) : chart.open_ms;
}

} // namespace

std::optional<std::int64_t> PineStrategyHost::last_period_open(
        const std::string& timeframe, std::int64_t input_ms) const {
    if (!scheduler_.retains_stream() || !straddles_chart_bars(timeframe)) return std::nullopt;
    const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(input_ms);
    if (!chart) return std::nullopt;
    return chart_bar_start(*chart, symbol_calendar_, input_ms);
}

const std::vector<Bar>* PineStrategyHost::official_bars(const std::string& timeframe) const {
    if (native_security_feeds_.empty()) return nullptr;
    const auto key = internal::native_feed_period(timeframe);
    for (const auto& feed : native_security_feeds_)
        if (internal::native_feed_period(feed.tf) == key) return &feed.bars;
    return nullptr;
}

std::size_t PineStrategyHost::read_request_periods(
        TimeframeAggregator& aggregator, int site, const std::string& timeframe, bool lookahead,
        std::size_t& next_row, std::optional<std::int64_t> published, std::int64_t stamp,
        const native_calendar::NativeInterval& chart,
        const std::function<void(const AggregatedBar&)>& publish) {
    const auto requested = native_calendar::parse_timeframe(timeframe);
    const HistoricalPeriods periods(aggregator, request_clock_seconds(timeframe),
                                    CalendarPeriod::NONE, requested, script_tf_, symbol_calendar_,
                                    syminfo_.timezone, syminfo_.session);
    const auto start = chart_bar_start(chart, symbol_calendar_, stamp);
    // A chart bar before the forming one does not know the forming one's rows.
    const auto input = scheduler_.retained_input();
    const bool tail = historical_tail_enabled() && !input.empty();
    const bool forming = tail && input.back().timestamp < chart.next_period_open_ms;
    // With lookahead an earlier chart bar has read the same period to its end.
    const auto opening = periods.label(start);
    if (lookahead && !forming && published && opening <= *published) return 0;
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

    // An official bar can stand in a period without a row. It keeps its turn.
    auto last = published.value_or(opening - 1);
    const auto publish_official = [&](const auto& due) {
        // An evaluation can change the feeds, so each bar is looked up anew.
        for (;;) {
            const auto* bars = official_bars(timeframe);
            if (!bars) return;
            auto bar = std::upper_bound(bars->begin(), bars->end(), last,
                [](std::int64_t ms, const Bar& at) { return ms < at.timestamp; });
            while (bar != bars->end() && periods.label(bar->timestamp) <= last) ++bar;
            if (bar == bars->end() || outside_request_data(bar->timestamp)) return;
            AggregatedBar period{*bar, true, 0};
            period.bar.timestamp = periods.label(bar->timestamp);
            if (!due(period.bar.timestamp)) return;
            last = period.bar.timestamp;
            publish(period);
        }
    };
    const auto publish_in_turn = [&](const AggregatedBar& period) {
        publish_official([&](std::int64_t label) { return label < period.bar.timestamp; });
        last = period.bar.timestamp;
        publish(period);
    };

    // The rows in their order. Beside a second feed a chart bar without a row there is
    // one itself. A request that begins late reads the earlier ones too.
    auto rows = input;
    const auto charts = request_chart();
    auto whole = charts.rows.size();
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    const auto& slices = aux_security_chart_begin_;
    if (aux_security_feed_enabled()) {
        rows = {aux_security_bars_.data(), aux_security_bars_.size()};
        whole = published || aggregator.has_pending_partial() ? chart_bar_at(charts.rows, stamp) : 0;
    }
#endif
    struct Row { const Bar* bar = nullptr; bool whole = false; };
    const auto peek = [&] {
        Row row;
        if (next_row < rows.size()) row.bar = &rows[next_row];
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        for (; whole < charts.rows.size() && whole < slices.size(); ++whole) {
            const Bar& bar = charts.rows[whole];
            if (row.bar && bar.timestamp >= row.bar->timestamp) break;
            if (slices[whole] == std::numeric_limits<std::size_t>::max()) return Row{&bar, true};
        }
#endif
        return row;
    };

    bool taken = false, later = false;
    std::size_t read = 0;
    int count = 0;
    auto row_ms = next_row ? rows[next_row - 1].timestamp : aggregator.current().timestamp;
    for (auto row = peek(); row.bar && row.bar->timestamp < known; row = peek()) {
        const Bar bar = *row.bar;
        later = lookahead ? bar.timestamp > start && periods.changes(start, bar.timestamp)
            : bar.timestamp >= chart.next_period_open_ms && (row.whole || !ended(bar.timestamp));
        if (later) break;
        ++(row.whole ? whole : next_row);
        ++read;
        row_ms = bar.timestamp;
        if (outside_request_data(row_ms)
            || request_input_excluded(timeframe, row_ms, &aggregator, taken)) continue;
        taken = true;
        std::optional<std::int64_t> next, close;
        if (const auto after = peek(); after.bar) next = after.bar->timestamp;
        if (row.whole) {
            close = row_ms + script_tf_seconds_ * std::int64_t{1000};
            if (!next) {
                const auto hours = NativeExecutionConsumer::bound(*this).script_calendar_interval(row_ms);
                next = hours ? hours->next_period_open_ms : *close;
            }
        }
        const auto result = aggregate_request_input(aggregator, bar,
            row.whole ? charts.timeframe : security_input_tf_, timeframe, next, close, true,
            symbol_calendar_, syminfo_.timezone, syminfo_.session);
        if (!lookahead && site >= 0)
            NativeExecutionConsumer::bound(*this).note_late_end(*this, site, timeframe, aggregator,
                                                                result, row_ms);
        if (result.earlier_completion)
            publish_in_turn({result.earlier_completion->bar, true,
                             result.earlier_completion->sub_bar_count});
        if (result.is_complete) publish_in_turn(result);
        count = result.is_complete ? 1 : result.sub_bar_count;
    }
    if (aggregator.has_pending_partial()) {
        // The last row of a period can be missing. The period is over all the
        // same when a row of a later one is known, or the next chart bar opens in one.
        if (lookahead ? later : !forming && (periods.changes(row_ms, chart.next_period_open_ms)
                                             || (later && ended(row_ms))))
            publish_in_turn(aggregator.complete_pending_partial());
        else if (lookahead && taken)
            publish_in_turn({aggregator.current(), false, count});
    }
    publish_official([&](std::int64_t label) {
        // That of a forming period is not known yet.
        if (tail && !periods.changes(label, input.back().timestamp)) return false;
        return lookahead ? label <= start : label < chart.next_period_open_ms
                                                && periods.changes(label, chart.next_period_open_ms);
    });
    return read;
}

std::int64_t PineStrategyHost::request_row_end(std::int64_t open) const {
    const auto& timeframe = request_chart().timeframe;
    const auto width = std::max(0, internal::tf_to_clock_seconds(timeframe)) * std::int64_t{1000};
    if (open > std::numeric_limits<std::int64_t>::max() - width)
        return std::numeric_limits<std::int64_t>::min();
    return std::max(open + width, is_chart_timeframe(timeframe)
        ? chart_bar_close_ms(open)
        : timeframe_time_close(open, timeframe, "", "", timeframe, syminfo_.timezone, syminfo_.session));
}

const Bar& PineStrategyHost::official_request_bar(const std::string& timeframe, const Bar& bar) const {
    const auto* official = official_bars(timeframe);
    if (!official) return bar;
    const auto it = std::lower_bound(official->begin(), official->end(), bar.timestamp,
        [](const Bar& row, std::int64_t stamp) { return row.timestamp < stamp; });
    return it != official->end() && it->timestamp == bar.timestamp && !outside_request_data(it->timestamp)
        ? *it : bar;
}

const Bar* PineStrategyHost::forming_row_of_calling_bar() const {
    const auto* row = scheduler_.forming_row();
    return row && row->timestamp < calling_bar_end() ? row : nullptr;
}

void PineStrategyHost::feed_inner_request(PineRuntimeSecurityCursor& cursor,
        const RuntimeContextEvent& event, const PineRuntimeSecurityCursor::Delivery& publish) {
    const bool ahead = cursor.lookahead_on;
    if (ahead && event.has_row) return;  // it takes them when all of them have been given
    const auto* const calling = calling_request();
    const auto& tz = cursor.timezone;
    const auto& session = cursor.session;
    const auto close_of = [&](std::int64_t stamp, const std::string& timeframe) {
        return end_of_bar(stamp, pine_time_close(stamp, timeframe, "", "", timeframe, tz, session), timeframe);
    };
    const bool stream = scheduler_.retains_stream();
    const bool live = stream || historical_tail_enabled();  // rows still to come don't count
    // With lookahead a live run gives the calling bar out on its first warmup row, made of
    // all the warmup rows in it. The run has not accepted those behind the first one yet.
    const bool warmup_ahead = stream && !event.has_row
        && pine_security_state(calling->sec_id).historical_projection_dispatched;
    const std::string& rows_tf = cursor.finer_rows_ ? *cursor.finer_rows_ : input_tf_;
    auto rows = scheduler_.retained_input();
    std::size_t end = warmup_ahead ? rows.size() : event.frontier;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (cursor.finer_rows_) {
        const auto& finer = cursor.finer_rows_ == &security_input_tf_
            ? aux_security_bars_ : aux_security_finer_feed_->rows();
        // An input brings the finer rows up to its end, also those before the first input.
        if (!event.has_row && !live) end = finer.size();
        else end = finer.lower_bound_time(end ? close_of(rows[end - 1].timestamp, input_tf_)
                                              : rows.front().timestamp);
        rows = {finer.data(), finer.size()};
    }
#endif
    // The row at `index`, if the run knows it. A stream keeps only its first ones here.
    const auto known = [&](std::size_t index) -> std::optional<Bar> {
        if (index < rows.size()) return rows[index];
        if (stream) return runtime_contexts().row(index);
        return std::nullopt;
    };
    const auto trading_days = scoped_trading_days();
    const HistoricalPeriods periods(cursor.aggregator, cursor.seconds_, cursor.period_, cursor.requested_,
                                    rows_tf, symbol_calendar_, tz, session);
    const auto open = calling->open_ms;
    auto start = open;
    if (ahead)  // a listed day can open later than its hours say
        if (const auto* day = dated_session(symbol_calendar_, cursor.chart_open)) start = std::max(start, day->first);
    // The calling bar's end already bounds the run's own rows, unless they can go beyond it.
    const bool bounded = !ahead && (cursor.finer_rows_ || cursor.rows_outlast_ || warmup_ahead);
    const auto limit = !bounded ? std::numeric_limits<std::int64_t>::max()
        : cursor.chart_open < open ? open : calling_bar_end();
    const auto readable = [&](std::int64_t stamp) {
        if (ahead) return stamp <= start || (cursor.aggregator.is_active() && !periods.changes(start, stamp));
        return !bounded || (stamp < limit && (!cursor.rows_outlast_ || close_of(stamp, rows_tf) <= limit));
    };
    const auto left_out = [&](std::int64_t stamp) {
        return request_input_excluded(cursor.timeframe, stamp, &cursor.aggregator, cursor.requested_index >= 0)
            || (ahead && !periods.holds(stamp));
    };
    const auto deliver = [&](const Bar& bar, bool complete) {
        // The official prices of a bar that is still forming are not known yet.
        publish(complete || !live ? official_request_bar(cursor.timeframe, bar) : bar, complete);
    };

    auto& at = cursor.next_row;
    if (ahead && !live) {
        while (at < rows.size() && readable(rows[at].timestamp)) {
            if (left_out(rows[at].timestamp)) {
                ++at;
            } else if (!cursor.aggregator.is_active()) {
                const Bar& row = rows[at++];
                deliver(row, true);  // each row is a bar of the request
            } else {
                std::size_t last = at;
                Bar whole = periods.collect(rows, at, last);
                whole.timestamp = periods.label(whole.timestamp);
                const auto end_of_last = close_of(rows[last].timestamp, rows_tf);
                deliver(whole, at < rows.size() || periods.closes(rows[last].timestamp, end_of_last));
            }
        }
        return;
    }

    // `over`: the row is complete. The period of one that still forms goes on.
    const auto take = [&](TimeframeAggregator& into, const Bar& row, std::optional<std::int64_t> next, bool over) {
        if (!into.is_active()) {
            deliver(row, over);
            return;
        }
        auto result = aggregate_request_input(into, row, rows_tf, cursor.timeframe, next, std::nullopt,
                                              !ahead, symbol_calendar_, tz, session);
        if (result.current_reached_end) result = into.complete_boundary_input(result);
        if (result.earlier_completion) deliver(result.earlier_completion->bar, true);
        if (result.is_complete) deliver(result.bar, over || result.bar.timestamp != into.current().timestamp);
    };
    auto row = known(at);
    while (row && at < end && readable(row->timestamp)) {
        const auto next = known(++at);
        if (!left_out(row->timestamp))
            take(cursor.aggregator, *row, next ? std::optional<std::int64_t>(next->timestamp) : std::nullopt, true);
        row = next;
    }
    if (event.has_row) return;

    const auto* forming = forming_row_of_calling_bar();
    if (ahead && forming && !row && readable(forming->timestamp) && !left_out(forming->timestamp)) {
        // Nothing is kept of it here: the row itself comes once it is over.
        auto with_forming = cursor.aggregator;
        take(with_forming, *forming, std::nullopt, false);
        if (with_forming.has_pending_bucket()) deliver(with_forming.current(), false);
        return;
    }
    if (!cursor.aggregator.has_pending_bucket()) return;
    // The last row of a period can be missing. The period is over all the same when a row of
    // a later one has come, or with the calling bar.
    const Bar bar = cursor.aggregator.current();
    bool over = ahead && row && at < end;
    if (!over && !forming && request_delivery_stack_.back().delivery.actual_complete
        && (!row || periods.changes(bar.timestamp, row->timestamp))) {
        const auto close = close_of(bar.timestamp, cursor.timeframe);
        over = !is_na(close) && close <= calling_bar_end();
    }
    if (over) deliver(cursor.aggregator.complete_pending_bucket().bar, true);
    else if (ahead) deliver(bar, false);
}

bool PineStrategyHost::feed_historical_request(PineRuntimeSecurityCursor& cursor,
        const RuntimeContextEvent& event, const PineRuntimeSecurityCursor::Delivery& publish) {
    const auto input = scheduler_.retained_input();
    if (event.index >= input.size() || input[event.index].timestamp != event.bar.timestamp)
        return false;
    if (is_chart_timeframe(cursor.timeframe) && native_aggregates_input_bars() && !scheduler_.retains_stream()) {
        // The chart's own bar comes with the first of its inputs (takes_chart_bar). It is
        // the one handed in, or else all of its inputs together.
        const auto hours = NativeExecutionConsumer::bound(*this).script_calendar_interval(event.bar.timestamp);
        if (!hours || cursor.slot_open == hours->open_ms) return true;
        const auto own = own_chart_bar(hours->open_ms);
        Bar bar = own ? *own : event.bar;
        for (auto at = event.index + 1; !own && at < input.size()
                 && input[at].timestamp < hours->next_period_open_ms; ++at)
            HistoricalPeriods::merge(bar, input[at]);
        bar.timestamp = hours->open_ms;
        publish(bar, true);
        return true;
    }
    if (cursor.lower_array || !longer_timeframe(cursor.timeframe, script_tf_)) return false;
    const bool reads_periods = reads_request_periods(cursor.timeframe, cursor.lookahead_on);
    if (!reads_periods && !cursor.lookahead_on && (cursor.gaps_on || cursor.heikinashi || scheduler_.retains_stream()
        || historical_tail_enabled() || NativeExecutionConsumer::bound(*this).joins_input())) return false;
    const auto chart_rows = request_chart();
    const auto& bars = chart_rows.rows;

    const auto deliver = [&](const Bar& bar, bool complete) {
        publish(official_request_bar(cursor.timeframe, bar), complete);
    };

    const auto trading_days = scoped_trading_days();
    std::size_t at = event.index;
    const bool begun = cursor.slot_open != std::numeric_limits<std::int64_t>::min();
    if (reads_periods) {
        // The first input of a chart bar reads all of its periods.
        if (cursor.chart_open != event.bar.timestamp) return true;
        std::optional<std::int64_t> published;
        if (begun) published = cursor.slot_open;
        const auto chart = NativeExecutionConsumer::bound(*this)
                               .script_calendar_interval(cursor.chart_open);
        if (chart)
            read_request_periods(cursor.aggregator, cursor.warned_site_, cursor.timeframe, cursor.lookahead_on,
                cursor.next_row, published, cursor.chart_open, *chart, [&](const AggregatedBar& period) {
                    // The official prices of a forming period are not known yet.
                    if (period.is_complete || !historical_tail_enabled())
                        deliver(period.bar, period.is_complete);
                    else
                        publish(period.bar, false);
                });
        return true;
    }
    if (!cursor.lookahead_on) {
        std::optional<std::int64_t> next;
        if (at + 1 < bars.size()) next = bars[at + 1].timestamp;
        auto result = aggregate_request_input(cursor.aggregator, bars[at], chart_rows.timeframe,
            cursor.timeframe, next, std::nullopt, true, symbol_calendar_, cursor.timezone, cursor.session);
        if (cursor.warned_site_ >= 0) {
            std::optional<std::int64_t> previous_input;
            if (at) previous_input = bars[at - 1].timestamp;
            NativeExecutionConsumer::bound(*this).note_late_end(*this, cursor.warned_site_, cursor.timeframe,
                cursor.aggregator, result, bars[at].timestamp, previous_input);
        }
        if (result.current_reached_end)
            result = cursor.aggregator.complete_boundary_input(result);
        if (result.earlier_completion) deliver(result.earlier_completion->bar, true);
        if (result.is_complete) deliver(result.bar, true);
        return true;
    }

    const HistoricalPeriods periods(cursor.aggregator, cursor.seconds_, cursor.period_, cursor.requested_,
        script_tf_, symbol_calendar_, cursor.timezone, cursor.session,
        is_chart_timeframe(chart_rows.timeframe) ? nullptr : &NativeExecutionConsumer::bound(*this));
    // A chart bar reads the period that holds its opening row to the period's end.
    auto opening = chart_bar_at(bars, cursor.chart_open);
    if (bars.data() != input.data()) at = opening;
    if (at >= bars.size() || !periods.holds(bars[at].timestamp)) return true;
    // A forming last row counts for itself alone. The chart bars before it don't know it.
    const bool tail = historical_tail_enabled();
    if (tail && at + 1 == bars.size()) {
        if (bars.data() != input.data() && cursor.chart_open != event.bar.timestamp) return true;
        auto first = at;
        while (first && (!periods.holds(bars[first - 1].timestamp)
                         || !periods.changes(bars[first - 1].timestamp, bars[at].timestamp))) --first;
        while (!periods.holds(bars[first].timestamp)) ++first;
        if (opening < first) return true;  // The chart bar opened in the period before.
        std::size_t last;
        Bar forming = periods.collect(bars, first, last);
        forming.timestamp = periods.label(forming.timestamp);
        publish(forming, false);
        return true;
    }
    if (!begun) cursor.next_row = opening = at;
    const PineScheduler::InputView known(bars.data(), bars.size() - tail);
    while (cursor.next_row <= opening && cursor.next_row < known.size()) {
        const auto last_open = last_period_open(cursor.timeframe, cursor.chart_open);
        if (last_open && periods.label(bars[cursor.next_row].timestamp) > *last_open) {
            // The chart bar opened in the period before and has no row of it.
            if (!begun) cursor.slot_open = *last_open;
            break;
        }
        std::size_t last;
        Bar whole = periods.collect(known, cursor.next_row, last);
        whole.timestamp = periods.label(whole.timestamp);
        const auto end = bars[last].timestamp;
        const bool complete = cursor.next_row < known.size()
            || (tail && periods.holds(bars[known.size()].timestamp)
                ? periods.changes(end, bars[known.size()].timestamp)
                : periods.closes(end, request_row_end(end)));
        // The official prices of a forming period are not known yet.
        if (complete || !(tail || scheduler_.retains_stream())) deliver(whole, complete);
        else publish(whole, false);
    }
    return true;
}

bool PineStrategyHost::reads_feed_beside_chart(const std::string& timeframe) const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    return !foreign_context_ && aux_security_feed_enabled() && finer_timeframe(timeframe, script_tf_);
#else
    (void)timeframe;
    return false;
#endif
}

void PineStrategyHost::feed_rows_beside_chart(PineRuntimeSecurityCursor& cursor, std::uint64_t chart_index,
        const PineRuntimeSecurityCursor::Delivery& publish) {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (chart_index >= aux_security_chart_begin_.size()) return;
    // Both are the greatest number where the chart bar has no finer row.
    auto at = aux_security_chart_begin_[chart_index];
    const auto end = aux_security_chart_end_[chart_index];
    while (at < end) {
        const Bar row = aux_security_bars_[at++];
        if (request_input_excluded(cursor.timeframe, row.timestamp, &cursor.aggregator,
                                   cursor.requested_index >= 0)) continue;
        std::optional<std::int64_t> next;
        if (at < aux_security_bars_.size()) next = aux_security_bars_.timestamp(at);
        const auto result = aggregate_request_input(cursor.aggregator, row, security_input_tf_,
            cursor.timeframe, next, std::nullopt, true, symbol_calendar_, cursor.timezone, cursor.session);
        if (!cursor.lookahead_on && cursor.warned_site_ >= 0) {
            const auto trading_days = scoped_trading_days();
            NativeExecutionConsumer::bound(*this).note_late_end(*this, cursor.warned_site_, cursor.timeframe,
                cursor.aggregator, result, row.timestamp);
        }
        const auto deliver_group = [&](const Bar& bar, int count) {
            if (cursor.lower_array && count > 1 && cursor.aggregator.calendar_period() != CalendarPeriod::NONE) {
                const auto after = at - (bar.timestamp != cursor.aggregator.current().timestamp);
                const auto* last = aux_security_bars_.data() + after;
                if (static_cast<std::size_t>(count) <= after
                    && missing_lower_tf_input(cursor.aggregator, cursor.timeframe, security_input_tf_,
                                              last - count, last)) return;
            }
            publish(bar, true);
        };
        if (result.earlier_completion)
            deliver_group(result.earlier_completion->bar, result.earlier_completion->sub_bar_count);
        if (result.is_complete) deliver_group(result.bar, result.sub_bar_count);
    }
    // A requested bar can be over by the chart bar's end without its last row.
    if (!cursor.lower_array && request_bar_ended(cursor.aggregator, cursor.timeframe,
                                                 request_chart().rows[chart_index].timestamp))
        publish(cursor.aggregator.complete_pending_partial().bar, true);
#else
    (void)cursor; (void)chart_index; (void)publish;
#endif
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
        state.current_bar = Bar{}; state.latest_close = state.previous_close = na<double>();
        state.current_sub_bar_count = 0;
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        pine.lower_tf_sub_bar_index = 0;
        pine.lower_tf_input_buffer.clear();
        pine.first_bucket_published = false;
        pine.deferred_aux.clear();
        pine.slice_open_label = 0;
        pine.last_published_label = 0;
        pine.native_gap_chart_open.reset();
        pine.slot_before_chart = -1;
        pine.next_row = 0;
        pine.historical_projections = {};
        pine.historical_projection_cursor = 0;
        pine.historical_projection_dispatched = false;
        state.native_feed_index = -1;
        state.native_bars_by_label.clear();
        state.aggregator = TimeframeAggregator();
        // Each of its rows is a whole bar. The chart's can be cut from finer ones.
        if (pine.takes_chart_bar()) state.evaluator_input_tf = request_chart().timeframe;
        else if (pine.uses_native_intrabar_feed()) state.evaluator_input_tf = state.tf;
        if (pine.lower_tf_array_requested && !pine.lower_tf_use_input) continue;
        const int ratio = tf_ratio(state.evaluator_input_tf, state.tf);
        // Rows shorter than the requested bar are put together, also where they don't divide it.
        // The calendar puts rows in minutes together to days, however long they are.
        if (ratio > 1 || ratio == -1 || finer_timeframe(state.evaluator_input_tf, state.tf)
            || (ratio == 1 && internal::joined_by_calendar(state.tf, state.evaluator_input_tf)))
            state.aggregator = TimeframeAggregator(
                state.tf, state.evaluator_input_tf, syminfo_.timezone, syminfo_.session,
                native_calendar::as_written);
        state.aggregator.set_week_count(internal::WeekCount::each_year);
        apply_request_calendar(state.aggregator);
    }
}

void PineStrategyHost::prepare_historical_security_lookahead_projections() {
    clear_historical_security_lookahead_projections();
    const auto rows = request_chart().rows.size();
    if (rows == 0) return;

    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        if (!pine.lookahead_on || pine.lower_tf_requested || pine.lower_tf_use_input
            || !longer_timeframe(state.tf, script_tf_)) continue;

        // A chart bar can hold the end of one fixed period and the start of the
        // next. read_request_periods reads the rows of such a period one by one.
        if (reads_request_periods(state.tf, true)) continue;

        // An evaluation installs a day partition of its own, and the host can
        // change its feeds during the run. Every period is cut on these two.
        auto& held = pine.historical_projections;
        held.active_days = active_native_day_partition();
        held.daily_feed = has_native_daily_feed() ? &chart_day_partition_ : nullptr;
        held.confirmed = rows - historical_tail_enabled();
        read_projected_periods(state, pine, true);
    }
}

// Read periods until the present one and the next are held. `start` first
// looks for the input that opens the run's first period.
void PineStrategyHost::read_projected_periods(
        SecurityEvalState& state, PineSecurityEvalState& pine, bool start) {
    auto& held = pine.historical_projections;
    const auto chart = request_chart();
    const auto& input = chart.rows;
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
    const auto period = calendar_period_for(state.tf);
    // A daily period asks for each bar of the chart whether its hours hold it.
    const internal::TradingCalendarScope trading_days(held.daily_feed, &symbol_calendar_, &syminfo_, nullptr,
                                                      early_openings(period == CalendarPeriod::DAY));
    const native_calendar::CalendarUse use(chart_clock_.symbol, syminfo_.session, syminfo_.timezone);
    const auto requested = native_calendar::parse_timeframe(state.tf);
    const HistoricalPeriods periods(state.aggregator, internal::tf_to_clock_seconds(state.tf), period,
        requested, script_tf_, symbol_calendar_, syminfo_.timezone, syminfo_.session,
        is_chart_timeframe(chart.timeframe) ? nullptr : &NativeExecutionConsumer::bound(*this));
    const PineScheduler::InputView confirmed(input.data(), held.confirmed);
    const bool forming_tail = confirmed.size() < input.size();
    if (start) {
        internal::BarGrid excluded;
        while (at < input.size()
               && (!periods.holds(input[at].timestamp)
                   || request_input_excluded(state, child_instant_ms(at), excluded))) {
            ++at;
        }
        if (at == input.size()) return;
        historical_security_lookahead_projection_active_ = true;
        held.first_child_ms = child_instant_ms(at);
        held.holds_tail = forming_tail && periods.holds(input.back().timestamp);
        held.reads_tail = held.holds_tail
            && !request_input_excluded(state, child_instant_ms(input.size() - 1));
    }

    const auto publish_group = [&](std::size_t begin, const Bar& aggregate, bool complete) {
        Bar projected = aggregate;
        projected.timestamp = periods.label(aggregate.timestamp);
        held.push_back(HistoricalSecurityProjection{projected, child_instant_ms(begin), complete});
    };

    while (held.size() < 2 && at < input.size()) {
        Bar tail = input.back();
        if (at < confirmed.size()) {
            const auto begin = at;
            std::size_t last;
            Bar aggregate = periods.collect(confirmed, at, last);
            const auto end = confirmed[last].timestamp;
            const bool continues = held.holds_tail && at == confirmed.size()
                && !periods.changes(end, tail.timestamp);
            const bool complete = at < confirmed.size()
                || (held.holds_tail ? !continues : periods.closes(end, request_row_end(end)));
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
    // A request that only counts its inputs does so up to the end of such a period.
    for (auto& request : request_inputs_) request.stepped = false;
    for (auto& entry : pine_security_states_) {
        entry.second.historical_projections = {};
        entry.second.historical_projection_cursor = 0;
        entry.second.historical_projection_dispatched = false;
    }
}

} // namespace pineforge::source
