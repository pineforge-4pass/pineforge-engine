/*
 * engine_security.cpp — the generic higher-timeframe evaluator: registration,
 * the aggregate / substitute / dispatch step, the dispatch into
 * evaluate_security(). Publication semantics are not here: a native
 * subscription's are the consumer's delivery rules, TradingView's are the
 * source host's (src/source/pine_security_eval.cpp).
 */

#include "engine_internal.hpp"
#include "native_execution_consumer.hpp"
#include "session_grid_policy.hpp"
#include "trading_day_of_row.hpp"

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
    if (!evaluator_input_tf.empty() && joins_rows(requested_tf, evaluator_input_tf))
        state.aggregator = TimeframeAggregator(requested_tf, evaluator_input_tf,
            syminfo_.timezone, syminfo_.session, native_calendar::as_written);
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

// How many seconds the bars last that a request in days, weeks or months takes one by one: those of
// a chart within the day, or the inputs of a program that names no chart. 0 for any other request.
// A chart of months has no width in seconds.
static int64_t counted_bar_seconds(const TimeframeAggregator& aggregator, int chart_seconds) {
    const auto input = aggregator.input_seconds();
    if (aggregator.calendar_period() == CalendarPeriod::NONE || chart_seconds < 0
        || chart_seconds >= kSecPerDay || input <= 0 || input >= kSecPerDay) return 0;
    return chart_seconds > 0 ? chart_seconds : input;
}

// The instant that answers for the chart bar of an input at `at`: its first trading. A closing print can open one in a
// break that goes on behind it, and answers for itself.
static int64_t counting_open(const native_calendar::NativeInterval& chart, int64_t at, const std::string& timezone,
                             const std::string& session) {
    return at < chart.eligible_open_ms && TradingCalendarScope::closing_print(at, timezone, session)
        ? at : chart.eligible_open_ms;
}

bool BacktestEngine::counts_for_request(const TimeframeAggregator& aggregator, int64_t at) const {
    using Hours = TradingCalendarScope;
    if (aggregator.takes_whole_days() || Hours::every_bar_counts()) return true;
    const auto &timezone = syminfo_.timezone, &session = syminfo_.session;
    // A chart with early and late bars holds them all, also those outside its hours.
    if (const auto seconds = counted_bar_seconds(aggregator, script_tf_seconds_)) {
        // The opening of a chart bar answers for all of its inputs.
        const auto chart = seconds > aggregator.input_seconds()
            ? NativeExecutionConsumer::bound(*this).script_calendar_interval(at) : std::nullopt;
        const auto open = chart ? counting_open(*chart, at, timezone, session) : at;
        return Hours::takes_bar(aggregator, open, seconds, timezone, session, aggregator.holds_every_date());
    }
    // One of a day or longer asks for the hours themselves. A date that trades behind them alone has a chart
    // bar of its own, and it counts, also for several days and beside early and late trading. So does one that
    // the list of all days leaves out. A requested day needs it among the exchange's own ones.
    const bool of_days = script_tf_seconds_ < 0 || script_tf_seconds_ >= kSecPerDay;
    return (syminfo_.session_kind != "extended"
            && Hours::holds_bar(at, aggregator.input_seconds(), timezone, session, false, true))
        || Hours::opens_in_own_day(at, aggregator.input_seconds(), timezone, session)
        || session_covered_instant_ms(at, timezone, session) == at
        || (Hours::evening_until(at, timezone, session, of_days) && !aggregator.lacks_date(at));
}

// A chart can lack a day between two of its rows, at `at` and at `next`, and the exchange's `days` on file have it. A
// week or a month goes on with that day, so the row at `at` doesn't end it. Gives the place of the first such day that
// trades. Each row holds a day (`held`), or it is a part of one, with 0.
//
// By the hours alone each row and each bar on file has a date. The file has a bar for the first row and one for the
// next, and only one more between them is a day that the chart lacks. But those two can have other dates than their
// rows. The evening in front of a day off that nobody has told opens the day behind it, and by the hours the day off.
// So does the evening of a Saturday that trades. And a file can give each day the date in front. So where no bar has
// the first row's date, its own is the first one behind that, and the next row's is the last one up to its date. More
// than one can count for the next row's day by the hours, as a Sunday's evening that is cut off at midnight does, or
// two bars with a Monday's date. None of these is a day that the chart lacks.
static std::optional<std::size_t> day_without_row(const std::vector<Bar>& days, RowStamps day_stamps, int64_t held,
                                                  int64_t at, int64_t next, RowStamps row_stamps,
                                                  const std::string& timezone, const std::string& session) {
    const TradingCalendarScope usual(nullptr, nullptr, nullptr);
    const NativeDayPartitionScope by_hours(nullptr);
    const auto date_of = [&](int64_t stamp) -> std::optional<int64_t> {
        if (held) return date_named(stamp, row_stamps, timezone, session);
        const auto day = trading_day_of_row(stamp, RowStamps::plain, timezone, session);
        return day ? std::optional(day->date) : std::nullopt;
    };
    const auto first = date_of(at), behind = date_of(next);
    if (!first || !behind) return std::nullopt;
    const auto dated = [&](const Bar& day) { return date_named(day.timestamp, day_stamps, timezone, session); };
    auto day = std::lower_bound(days.begin(), days.end(), at,
                                [](const Bar& one, int64_t stamp) { return one.timestamp < stamp; });
    while (day != days.begin() && dated(day[-1]) >= first) --day;
    while (day != days.end() && dated(*day) < first) ++day;
    bool own = false;  // whether the first row's bar is behind us
    std::optional<std::size_t> found;
    for (; day != days.end() && dated(*day) <= behind; ++day) {
        if (dated(*day) == first) {
            own = true;
        } else if (day->volume > 0) {
            if (found) return found;
            const auto its = own ? trading_day_of_row(day->timestamp, day_stamps, timezone, session) : std::nullopt;
            if (its && its->date < behind) found = static_cast<std::size_t>(day - days.begin());
            own = true;
        }
    }
    return std::nullopt;
}

// The same between rows of several days each, by the bars on file where the run opens them (`opened`): from the one row
// to the next more of them open than it holds. The dates don't tell it there. A row says when its first day is, but not
// its last one, and where the file has the days' closes or the dates in front, a bar beside a day off has another date.
static std::optional<std::size_t> day_without_row_of_several(const std::vector<Bar>& opened, RowStamps day_stamps,
                                                             int64_t held, int64_t at, int64_t next,
                                                             RowStamps row_stamps, const std::string& timezone,
                                                             const std::string& session) {
    const auto from = [&](int64_t ms) {
        return std::lower_bound(opened.begin(), opened.end(), ms,
                                [](const Bar& day, int64_t stamp) { return day.timestamp < stamp; });
    };
    const auto opens = [&](int64_t stamp, RowStamps how) {
        return TradingPeriod::row_instant(stamp, CalendarPeriod::DAY, timezone, session, how);
    };
    const auto behind = from(next);
    auto day = from(at);
    if (behind - day <= held) return std::nullopt;
    // The file can stamp the first day of a row ahead of it, as at midnight, and that of the next row, too.
    const auto first = opens(at, row_stamps), until = opens(next, row_stamps);
    while (day != opened.begin() && first <= opens(day[-1].timestamp, day_stamps)) --day;
    for (day += std::min<std::ptrdiff_t>(held, behind - day); day != behind; ++day) {
        const auto its = opens(day->timestamp, day_stamps);
        if (day->volume > 0 && first <= its && its < until) return static_cast<std::size_t>(day - opened.begin());
    }
    return std::nullopt;
}

std::optional<int64_t> BacktestEngine::next_for_request(const TimeframeAggregator& aggregator, int64_t at,
        std::optional<int64_t> next, const std::function<std::optional<int64_t>()>& later) const {
    // The next row lies further off than a day mostly over a weekend alone. Rows of weeks and months hold no fixed number
    // of days.
    const int64_t width = aggregator.input_seconds();
    const bool fixed = width < kSecPerDay ? width > 0 : width % kSecPerDay == 0 && width % (7 * kSecPerDay) != 0;
    if (next && fixed && *next - at > std::max<int64_t>(width, kSecPerDay) * 1000
        && aggregator.calendar_period() >= CalendarPeriod::WEEK) {
        if (const int file = days_on_file_for(CalendarPeriod::WEEK); file >= 0) {
            const auto& feed = native_security_feeds_[static_cast<std::size_t>(file)];
            const auto days = feed.ends_at_stamps ? RowStamps::own_close : RowStamps::plain;
            const auto &tz = syminfo_.timezone, &session = syminfo_.session;
            const auto& run = NativeExecutionConsumer::bound(*this);
            const auto rows = run.read_row_stamps().value_or(RowStamps::plain);
            const int64_t held = width / kSecPerDay;
            // Single days that have come with their closes are at their openings here.
            const auto day = held > 1
                ? day_without_row_of_several(feed.rows(), days, held, at, *next, rows, tz, session)
                : day_without_row(feed.bars, days, held, at, *next, run.rows_end_at_stamps() ? RowStamps::plain : rows,
                                  tz, session);
            if (day)
                return TradingPeriod::row_instant(feed.rows()[*day].timestamp, CalendarPeriod::DAY, tz, session, days);
        }
    }
    if (!next || counts_for_request(aggregator, *next)) return next;
    if (!counted_bar_seconds(aggregator, script_tf_seconds_)) {
        // A chart bar of a day or more goes on over the inputs outside the hours that it holds.
        const auto& run = NativeExecutionConsumer::bound(*this);
        const auto chart = run.script_calendar_interval(at), other = run.script_calendar_interval(*next);
        if (!chart || (other && other->open_ms == chart->open_ms)) return next;
        at = chart->open_ms;
    }
    if (!counts_for_request(aggregator, at)) return next;
    do next = later();
    while (next && !counts_for_request(aggregator, *next));
    return next;
}

AggregatedBar BacktestEngine::aggregate_request_input(TimeframeAggregator& aggregator,
        const Bar& fed_bar, const std::string& input, const std::string& target,
        std::optional<int64_t> next, std::optional<int64_t> caller_close,
        bool confirmed, const SessionDates& listed_days,
        const std::string& timezone, const std::string& session, bool open_is_held,
        internal::KeptPeriods* kept, const CallingBar* calling) {
    // A bar on file that lasts to the next stamp takes every input up to there, and no hours and no list end it.
    if (aggregator.own_period(fed_bar.timestamp))
        return aggregator.feed(fed_bar, next, caller_close, input, target, NativeCloseConfirmation{confirmed});
    // The exchange's own file can end a listed day inside the next session.
    const auto& dates = aggregator.days_on(listed_days);
    // Several days, a week or a month read a bar of a day or longer in the session that its stamp stands for. A
    // request within the day reads each input where it is stamped.
    const bool within_day = aggregator.calendar_period() == CalendarPeriod::NONE;
    std::optional<Bar> dated;
    if (!within_day) {
        if (const auto at = aggregator.input_instant_ms(fed_bar.timestamp, input); at != fed_bar.timestamp) {
            dated = fed_bar;
            dated->timestamp = at;
        }
        // Behind a day that is stamped at its close the bar of the next one is due, also where none is known.
        next = next ? std::optional<int64_t>(aggregator.input_instant_ms(*next, input))
                    : aggregator.next_due(dated ? dated->timestamp : fed_bar.timestamp, input);
        next = aggregator.behind_short_day(fed_bar.timestamp, next, input);
    }
    const Bar& bar = dated ? *dated : fed_bar;
    const auto& consumer = NativeExecutionConsumer::bound(*this);
    // The listed day of the input is looked up once for all the questions below.
    const bool listed = !dates.empty() && aggregator.is_active();
    const auto day_of = [&](int64_t ms) { return kept ? kept->day_of(dates, ms) : dated_session(dates, ms); };
    const auto* day = listed ? day_of(bar.timestamp) : nullptr;
    // A requested bar takes whole chart bars, up to the one that reaches its end. On a date that
    // ends early a chart bar can open behind that end. It comes too late: it only shows that the
    // requested bar is over.
    const bool no_early_end = !TradingCalendarScope::lists_days(timezone, session);
    internal::KeptAnswers::Stretch quiet;  // one look at the lists mostly serves the next input as well
    const auto counts = [&](int64_t ms) {
        return no_early_end || consumer.chart_bar_counts(aggregator, ms, timezone, session,
                                                         day && day->first <= ms && ms < day->second, &quiet);
    };
    if (!counts(bar.timestamp))
        return aggregator.has_pending_bucket() ? aggregator.complete_pending_bucket()
                                               : AggregatedBar{aggregator.current(), false, 0};
    // Until when the hours hold the openings of later inputs as they hold this one's.
    auto held_until = std::numeric_limits<int64_t>::max();
    // An intraday chart contributes whole bars to a request in days, weeks or months, as
    // counts_for_request says. Finer observations inherit their caller's open, even at the
    // final traded instant of a clipped bar. Extended charts retain their own
    // pre- and post-market observations.
    if (const auto seconds = open_is_held ? 0 : counted_bar_seconds(aggregator, script_tf_seconds_)) {
        const auto width = seconds * 1000;
        const auto& frame = aggregator.request_frames(target, input).input;
        const auto step = frame ? native_calendar::fixed_bucket_ms(*frame) : 0;
        std::optional<int64_t> open = bar.timestamp;
        if (step > 0 && step < width) {
            if (caller_close) {
                open = *caller_close - width;
            } else if (const auto chart = NativeExecutionConsumer::bound(*this)
                                              .script_calendar_interval(bar.timestamp)) {
                open = counting_open(*chart, bar.timestamp, timezone, session);
                if (next && aggregator.calendar_period() == CalendarPeriod::DAY
                    && chart->open_ms <= std::numeric_limits<int64_t>::max() - width)
                    caller_close = calling ? calling->end_ms : chart->open_ms + width;
            } else {
                open.reset();
            }
        }
        if (open && !TradingCalendarScope::takes_bar(aggregator, *open, seconds, timezone, session,
                                                     aggregator.holds_every_date()))
            return {aggregator.current(), false, 0};
        held_until = open ? TradingCalendarScope::chart_open_until(*open, timezone, session) : bar.timestamp;
    }
    // Behind a closing print nothing comes before the hours open again. Where the count of the bars goes on over a
    // break, each keeps its full length, and the chart bar that holds the print in front of it reaches that far. A
    // request of the chart's own length joins no bars. Each comes as it is, and none waits for a print.
    if (within_day && !calling && next && aggregator.is_active()
        && *next - aggregator.input_seconds() * 1000 > bar.timestamp
        && script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay) {
        const auto print = TradingCalendarScope::ended_by_print(bar.timestamp, timezone, session);
        const auto chart = print && print->in_day ? consumer.script_calendar_interval(bar.timestamp) : std::nullopt;
        if (chart) caller_close = std::max(caller_close.value_or(bar.timestamp),
                                           chart->open_ms + int64_t{1000} * script_tf_seconds_);
    }
    // Where the chart bar ends that holds this input. A finer input stands for all of it.
    const auto chart_end = [&] {
        auto end = caller_close.value_or(bar.timestamp + internal::tf_to_clock_seconds(input) * int64_t{1000});
        if (calling) return std::max(end, calling->end_ms);
        if (const auto chart = consumer.script_calendar_interval(bar.timestamp))
            end = std::max(end, chart->last_traded_close_ms);
        // The calendar knows no trading beside a date's own hours.
        const auto* frame = consumer.running_chart_timeframe();
        if (const auto close = frame ? TradingCalendarScope::close_beside(
                bar.timestamp, frame->literal(), timezone, session) : std::nullopt)
            end = std::max(end, *close);
        return end;
    };
    // Where the next input comes too late, the requested bar ends with the chart bar that reaches
    // its end, and this is that one's last input. It can end the bar before as well.
    const bool last = next && !counts(*next) && !aggregator.takes(*next, chart_end());
    const auto ended = [&](AggregatedBar result) {
        if (!last || !aggregator.has_pending_bucket()) return result;
        auto current = aggregator.complete_pending_bucket();
        if (result.is_complete)
            current.earlier_completion = AggregatedBar::Completion{result.bar, result.sub_bar_count};
        return current;
    };
    // A finer input stands for the chart bar that holds it: where no other whole one fits
    // behind it, the day is over, although an input of its own width would still fit.
    const bool gap = next && aggregator.is_active()
        && *next - aggregator.input_seconds() * 1000 > bar.timestamp;
    const auto* chart_tf = !gap ? nullptr
        : calling ? &calling->timeframe : NativeExecutionConsumer::bound(*this).running_chart_timeframe();
    const int input_width = chart_tf ? internal::tf_to_clock_seconds(input) : 0;
    const int chart_width = input_width > 0 ? tf_to_seconds(chart_tf->literal()) : 0;
    const bool finer = input_width > 0 && chart_width > input_width;
    const auto slot_close = finer ? last_chart_slot_close(bar.timestamp, chart_width, timezone, session)
                                  : std::nullopt;
    // The chart bar that reaches the close of a listed day can bring inputs from behind it. They
    // are of that day, too, and go by its last instant.
    auto at = bar.timestamp;
    if (listed && !day) {
        at = consumer.listed_instant(aggregator, at, aggregator.input_seconds(), timezone, session);
        if (at != bar.timestamp) day = day_of(at);
    }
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
        // Such a bar can be the last one on file and end inside this day.
        const auto requested_at = [&](int64_t ms) -> std::optional<SessionPeriod> {
            if ((!aggregator.has_own_periods() && !aggregator.cut_days()) || (periods && periods->holds(ms)))
                return period_at(periods, *requested, ms);
            return internal::requested_period(aggregator, listed_days, ms, *requested, timezone, session, periods);
        };
        const auto period = requested ? requested_at(at) : std::nullopt;
        // Behind the close a bar within the day ends by its width, and then comes one of its own. The first bar of a
        // day can count from ahead of its opening, as the "180" of 0930-1200A0900 does, which is full at 12:00.
        const auto in_period = [&](int64_t ms) {
            if (ms < day->second || !requested->is_fixed()) return true;
            const auto width = native_calendar::fixed_bucket_ms(*requested);
            if (ms - period->open >= width) return false;
            internal::BarGrid cells;
            dated_period(dates, *day, at, *requested, timezone, session, &cells);
            return !cells.width || ms - (cells.origin + (at - cells.origin) / width * width) < width;
        };
        if (period && in_period(bar.timestamp)) {
            // While the next bar opens before the end of the period and of the
            // listed day, a bar can only merge: its horizon is that opening.
            MergeRange merges;
            if (periods && periods->holds(bar.timestamp) && frames.input && frames.input->is_fixed())
                merges.until = std::min({period->close, periods->until, day->second, held_until});
            auto child = frames.input
                ? period_at(kept ? &kept->input : nullptr, *frames.input, at) : std::nullopt;
            // Between two dates of a long listed day the hours have no cell for an input, such as an
            // early one of the second date. It is of that day all the same, and lasts its own length.
            if (!child && frames.input && frames.input->is_fixed())
                child = SessionPeriod{at, at + native_calendar::fixed_bucket_ms(*frames.input)};
            if (child) {
                // An input ends at its opening plus its length, wherever it stands on the grid
                // of the hours. Only the end of its day cuts it.
                const auto input_end = std::max(child->close, std::min(day->second,
                    internal::row_end(bar.timestamp, *child, *frames.input, timezone, session)));
                // The caller may close beyond its final print. Do not spend
                // that close while another input before it can still come.
                auto horizon = caller_close ? std::max(input_end, *caller_close) : input_end;
                if (day->second == period->close && next && *next >= day->second) {
                    // Nothing more trades on this day. The chart bar that reaches the close ends
                    // it, also without its own last inputs. Where that bar is missing, the day
                    // comes with the next one's first bar. Only on hours that begin at night the
                    // last whole bar before a shorter rest ends it. An unknown next can still be
                    // in that rest. A chart bar of a day or longer holds all of the day. The list
                    // can't say how long one of several days is, where it begins inside the year.
                    const bool holds_day = finer && !chart_tf->is_fixed();
                    const auto slot = holds_day ? std::nullopt : finer ? period_at(nullptr, *chart_tf, at) : child;
                    const auto rest = slot ? day->second - slot->close : int64_t{0};
                    if (holds_day || (slot && rest < slot->close - slot->open
                        && (rest <= 0 || chart_end() >= day->second
                            || session_grid_policy::night_leg_first(session, timezone, at))))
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
                        horizon = at;
                    } else if (horizon >= period->close && *next < day->second) {
                        // It lies in the same listed day.
                        const auto after = requested_at(*next);
                        if (after && after->open == period->open
                            && (requested->unit() != native_calendar::TimeframeUnit::Day
                                || TradingCalendarScope::holds_chart_open(*next, timezone, session)))
                            horizon = bar.timestamp;
                    } else if (horizon >= period->close && in_period(*next)
                               && consumer.listed_instant(aggregator, *next, aggregator.input_seconds(),
                                                          timezone, session) < *next) {
                        // The chart bar that reaches the close goes on behind it.
                        horizon = at;
                    }
                }
                auto result = aggregator.feed(bar, *period, horizon);
                result.merges = merges;
                return ended(result);
            }
        }
    }
    // A bar that waits for its close, one within a day too, ends there: a list gives
    // that of the days it names, the usual hours those of the others. On the grid of a
    // chart the chart's bar has to reach it. Where the chart's bars stop before that,
    // the bar stays open until the first one of the next day.
    // Mostly the next input follows at once and none is missing in between. A bar that can end with its last input
    // then stays so, and nothing is asked.
    const bool follows = next && aggregator.early_close_completes() && consumer.series_on_chart_grid()
        && aggregator.reaches(bar.timestamp, *next, input);
    const bool waits = next && !follows && requests_wait_for_close();
    if (waits && !consumer.series_on_chart_grid()) {
        // Off that grid the input has to reach it. On hours that begin at night the last whole
        // slot does, once the next input lies behind the day.
        const auto slot = last_chart_slot_close(bar.timestamp, aggregator.input_seconds(), timezone, session);
        aggregator.set_early_close_completes(slot && *next >= *slot
                                             && !aggregator.close_ahead(bar.timestamp, *slot));
    } else if (waits) {
        const auto step = internal::tf_to_clock_seconds(input) * int64_t{1000};
        // A bar of several days takes the next ones that trade, also over a weekend or a day off.
        // It goes on until the next bar opens, so none is missing between the two.
        const auto& frame = aggregator.request_frames(target, input).input;
        const bool several_days = frame && frame->unit() == native_calendar::TimeframeUnit::Day && frame->count() > 1;
        bool ahead = false;
        if (!several_days && step > 0 && *next - step > bar.timestamp) {
            auto end = chart_end();
            if (slot_close) end = std::max(end, *slot_close);
            // The print at the close of a listed day is the last input of a chart bar that has opened before it, and
            // of a calling bar of a day or longer.
            if (within_day && at != bar.timestamp) {
                const auto chart = calling ? std::nullopt : consumer.script_calendar_interval(bar.timestamp);
                if (chart && chart->open_ms < bar.timestamp) end = std::max(end, chart->next_period_open_ms);
                if (calling && !calling->timeframe.is_fixed()) end = std::max(end, *next);
            }
            ahead = aggregator.close_ahead(bar.timestamp, end);
        }
        aggregator.set_early_close_completes(!ahead);
        // Several days end at their own close, not where the next bar leaves them.
        if (ahead && aggregator.counts_days()) next.reset();
    }
    auto confirmation = within_day ? NativeCloseConfirmation{confirmed}
        : aggregator.native_period_confirmation(target, input, confirmed);
    confirmation.waits_round_the_clock = consumer.series_on_chart_grid();
    confirmation.dated_by_first_bar = !consumer.series_on_chart_grid();
    confirmation.waits_behind_the_close = true;
    confirmation.slot_close = slot_close;
    auto result = ended(within_day ? aggregator.feed(bar, next, caller_close, confirmation)
        : aggregator.feed(bar, next, caller_close, input, target, confirmation));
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
    // Trading on a listed day off opens the day, the week or the month behind it.
    const bool within_day = state.aggregator.calendar_period() == CalendarPeriod::NONE;
    TradingCalendarScope trading_days(nullptr, &daily_stamp_calendar_, &syminfo_, within_day ? nullptr : keeper,
                                      keeper, &NativeExecutionConsumer::print_at, this, nullptr,
                                      &NativeExecutionConsumer::row_before);
    // Only the word "regular" keeps a bar out of a day.
    if (syminfo_.session_kind != "regular") trading_days.count_every_bar();
    // On the grid of a chart a night apart from the day counts on every date.
    if (!NativeExecutionConsumer::bound(*this).series_on_chart_grid()) trading_days.keep_to_named_days();
    // A known successor can identify the last input of a short session.
    AggregatedBar ab = aggregate_request_input(state.aggregator, input_bar, feed_tf, state.tf,
        next, std::nullopt, confirmed, daily_stamp_calendar_, syminfo_.timezone, syminfo_.session);
    if (waits)
        NativeExecutionConsumer::bound(*this).note_late_end(*this, state.sec_id, state.tf, state.aggregator,
                                                            ab, input_bar.timestamp);
    if (!ab.sub_bar_count) return ab;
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
