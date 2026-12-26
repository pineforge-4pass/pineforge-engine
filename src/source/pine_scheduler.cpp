#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>
#include "../engine_internal.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_feed_period.hpp"
#include "../native_calendar_memo.hpp"
#include "../canonical_json.hpp"
#include "../timezone.hpp"
#include "pine_host_reads.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::source {

namespace {

// The regular hours of the date of `ms` where they leave out its weekday, such as a Saturday, and the
// lists of the run say that it trades, or a daily bar of the exchange does, which has these hours alone.
// They have their usual times of day there, and end as much earlier as the listed day does. None on any
// other date. The run's days are in force.
std::vector<std::pair<std::int64_t, std::int64_t>> regular_on_listed_date(std::int64_t ms, const SymInfo& symbol) {
    using Days = internal::TradingCalendarScope;
    using Periods = internal::TradingPeriod;
    const auto &tz = symbol.timezone, &session = symbol.session, &regular = symbol.regular_hours;
    if (!Days::lists_days(tz, session) && !Periods::has_dates(tz, session)) return {};
    const auto* hours = native_calendar::kept_calendar(regular, tz);
    if (!hours || !native_calendar::within_one_date(*hours)) return {};
    std::tm local{};
    decompose_ms_local(ms, tz, local);
    if (hours->trading_days() & (1u << (local.tm_wday + 1))) return {};
    const auto own = Days::corrected_day(ms, tz, session);
    const auto* const days = Days::days_in_force();
    const auto* const listed = own || !days ? nullptr : dated_session(*days, ms);
    if (own ? own->carried : !listed && !Periods::has_own_bar(ms, tz, session)) return {};

    // Another text of hours can end the loan of these, so ask for them again.
    hours = native_calendar::kept_calendar(regular, tz);
    const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
    const auto date = native_calendar::native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const auto day = native_calendar::session_day_at(
        any_day.calendar, wall_minute_ms(date * 1440 + hours->origin_minutes(), tz), any_day.memo);
    if (!day || day->spans.empty()) return {};
    auto parts = day->spans;
    // A bar of the exchange tells no early end.
    if (!own && !listed) return parts;
    const auto whole = Days::usual_day(parts.front().first, tz, session);
    const auto ends = own ? own->bounds.close : listed->second;
    auto close = parts.back().second + std::min<std::int64_t>(whole ? ends - whole->close : 0, 0);
    if (close <= parts.front().first) close = ends;
    while (!parts.empty() && parts.back().first >= close) parts.pop_back();
    if (!parts.empty()) parts.back().second = std::min(parts.back().second, close);
    return parts;
}

// `ms` itself inside the regular hours, else where they open next.
std::int64_t regular_opening(std::int64_t ms, const SymInfo& symbol) {
    for (const auto& [opens, closes] : regular_on_listed_date(ms, symbol))
        if (ms < closes) return std::max(ms, opens);
    return session_covered_instant_ms(ms, symbol.timezone, symbol.regular_hours);
}

// Where a period begins to trade that opens at `open` and has its first row at `first`: with the day of that
// row. The period's first date can be without trading, and the run need not know it.
std::int64_t opening_of_first_day(std::int64_t open, std::int64_t first, const std::string& tz,
                                  const std::string& session) {
    return std::max(open, std::min(first, session_period_open_ms(first, tz, session, CalendarPeriod::DAY)));
}

// Whether a bar of `timeframe` that opens at `ms` trades in the hours behind the word "regular", as
// time() tells a script: not behind an early close. They can open inside the bar. time() has none on
// a listed day off, but what trades there does so in the usual hours and counts for the next day. Nor
// has it any on a listed Saturday beside hours from Monday to Friday, and that one trades as well.
// The later bars of its length that open before `until` have the same answer.
internal::HeldHours held_regular_hours(std::int64_t ms, const std::string& timeframe, const std::string& tz,
                                       const std::string& session) {
    using Days = internal::TradingCalendarScope;
    const auto* symbol = Days::symbol_in_force(tz, session);
    const auto hours = [&](std::int64_t at) -> internal::HeldHours {
        const auto day = symbol ? Days::corrected_day(at, tz, session) : std::nullopt;
        if (day && day->carried) return {passes_session_filter(symbol->regular_hours, tz, at), at};
        auto own = internal::regular_hours_at(at, tz, session);
        // A listed day can begin on the evening before its date, and each of its bars is asked for.
        const auto quiet = Days::quiet_around(at, tz, session);
        own.until = quiet.holds(at) ? std::min(own.until, quiet.until) : at;
        if (own.held || !symbol) return own;
        for (const auto& [opens, closes] : regular_on_listed_date(at, *symbol)) {
            if (closes <= at) continue;
            own.held = opens <= at;
            own.until = std::min(own.until, own.held ? closes : opens);
            break;
        }
        return own;
    };
    const auto opening = hours(ms);
    if (opening.held) return opening;
    const auto end = ms + std::int64_t{1000} * internal::tf_to_clock_seconds(timeframe);
    if (ms < end && end <= opening.until) return {false, opening.until - (end - ms) + 1};
    if (ms < end && hours(end - 1).held) return {true, ms};
    // A long bar can hold them whole.
    const auto next = symbol ? regular_opening(ms, *symbol) : ms;
    return {next < end && hours(next).held, ms};
}

// While no requested day, week or month is in progress, a row beside the regular hours is in none of
// them, and neither are the rows behind it up to these hours. They are left out without a question.
void leave_out_beside(internal::KeptPeriods& kept, std::int64_t row_ms, const std::string& rows,
                      const std::string& tz, const std::string& session) {
    const auto hours = held_regular_hours(row_ms, rows, tz, session);
    if (hours.held) return;
    kept.excluded.from = row_ms;
    kept.excluded.until = hours.until;
}

// The day of `ms` among those that the chart's own bars show, and its place there, or -1.
std::pair<const NativeDayPartition*, int> charted_day(std::int64_t ms, const std::string& tz,
                                                      const std::string& session) {
    const auto* days = internal::TradingPeriod::charted_days(tz, session);
    return {days, days ? native_day_partition_index(*days, ms) : -1};
}

// Whether that day is a date that goes on into the next one (TradingPeriod::ExtraDay). It stands apart where the
// next day with bars isn't the one into which it would go on: the bars show that one as a day off then.
bool goes_on(const std::pair<const NativeDayPartition*, int>& day) {
    using Shown = internal::TradingPeriod;
    if (day.second < 0) return false;
    const auto at = static_cast<std::size_t>(day.second);
    return Shown::extra_day(*day.first, at) == Shown::ExtraDay::goes_on
        && (at + 1 >= day.first->trade_day.size() || Shown::first_requested_day(*day.first, at + 1) <= at);
}

// The trading date for which the run counts the row at `ms`. Its lists and the exchange's daily bars say so, or the
// days that the chart's own bars show. Without them a date that the hours leave out leads behind a night into the next
// one (TradingPeriod::goes_into).
std::int64_t counted_date(std::int64_t ms, const std::string& tz, const std::string& session) {
    const auto shift = internal::session_trading_date_shift_days(session);
    if (const auto held = internal::TradingCalendarScope::held_in_force(ms, tz, session)) return *held;
    const auto day = charted_day(ms, tz, session);
    if (day.second >= 0) return day.first->trade_day[static_cast<std::size_t>(day.second)] + shift;
    const auto date = internal::session_trading_day_index(ms, tz, session) + shift;
    return internal::TradingPeriod::goes_into(date, tz, session).value_or(date);
}

// Whether that is a later date than the row's own, which the hours leave out.
bool leads_on(std::int64_t ms, const std::string& tz, const std::string& session) {
    return counted_date(ms, tz, session) > internal::session_trading_day_index(ms, tz, session)
        + internal::session_trading_date_shift_days(session);
}

// Where the date opens into which the one at `ms` goes on, else `ms`.
std::int64_t behind_extra_dates(std::int64_t ms, const std::string& tz, const std::string& session) {
    auto at = ms;
    for (auto day = charted_day(at, tz, session); goes_on(day); day = charted_day(at, tz, session))
        at = day.first->stamps[static_cast<std::size_t>(day.second) + 1];
    // Behind the last bar that the run knows, the hours open it.
    return at == ms ? ms : session_covered_instant_ms(at, tz, session);
}

// The end of a week or a month without the last dates in it that go on into the next one, else `end`.
std::int64_t before_extra_dates(std::int64_t end, const std::string& tz, const std::string& session) {
    if (is_na(end)) return end;
    for (auto day = charted_day(end - 1, tz, session); goes_on(day); day = charted_day(end - 1, tz, session))
        end = day.first->stamps[static_cast<std::size_t>(day.second)];
    return end;
}

// Historical lookahead on reads the requested bar, including its period count,
// on the first chart child. A later child does not advance requested history.
class HistoricalPeriods {
public:
    // The run of `host` finds the chart bar of a row. Of rows that are `finer` than the chart's
    // bars the hours have to hold the opening of that bar, else their own. `rows` is their timeframe.
    // `late` knows the rows behind an early close (PineStrategyHost::late_request_rows). With
    // `regular` a period takes the rows in the regular hours alone (takes_regular_hours). With
    // `by_chart` a week or a month counts the dates as the chart's own bars do (dates_go_on).
    HistoricalPeriods(const TimeframeAggregator& buckets, int seconds, CalendarPeriod period,
                      const std::optional<native_calendar::Timeframe>& requested,
                      const std::string& chart, const std::string& rows, const SessionDates& dates,
                      const std::string& tz, const std::string& session, const PineStrategyHost& host,
                      LateRequestRows late, bool finer = false, bool regular = false, bool by_chart = false)
        : buckets_(buckets), rows_(rows), listed_(dates), dates_(buckets.days_on(dates)), tz_(tz),
          session_(session), late_(std::move(late)),
          seconds_(seconds), period_(period), requested_(requested),
          calendar_(period_ != CalendarPeriod::NONE
              ? native_calendar::kept_calendar(session, tz) : nullptr),
          host_(host), run_(NativeExecutionConsumer::bound(host)), finer_(finer),
          every_bar_(period_ == CalendarPeriod::NONE || !internal::tf_is_shorter_than_day(chart)),
          dated_((period_ >= CalendarPeriod::WEEK || buckets.dates_inputs()) && tf_is_daily_or_higher(rows)),
          regular_(regular),
          by_chart_(by_chart && period_ >= CalendarPeriod::WEEK && !buckets.has_native_periods()) {}

    // The instant at which several days, a week or a month read a row, as aggregate_request_input
    // does, and where the days meet a single day as well. All the questions below take the stamps of rows.
    std::int64_t instant(std::int64_t stamp) const {
        return dated_ || buckets_.days_meet() ? buckets_.input_instant_ms(stamp, rows_) : stamp;
    }

    // The instant that tells the week or the month of a row. On hours that name their days, with a night
    // apart, a date that they leave out has bars of its own on a chart within the day. On one of days,
    // weeks or months it goes on into the next date that they name, with the bar that holds it. Then the
    // end of its own day tells them. The exchange's own weeks and months say it themselves.
    std::int64_t counted(std::int64_t at) const {
        return by_chart_ ? behind_extra_dates(at, tz_, session_) : at;
    }

    // Whether the bar of a day counts by the date of that day, also where it is stamped at its close: for one
    // week and one month. Several of them go by the session behind such a stamp.
    bool by_own_date() const { return dated_ && requested_ && requested_->count() == 1; }

    // Whether this is a day's row that lies in no day of the list, as one that is stamped at a close. The session
    // behind it does. A date with hours of its own counts by itself, also at the end of these hours.
    bool counts_behind(std::int64_t at) const {
        return dated_ && !dates_.empty() && !dated_session(dates_, at)
            && !internal::TradingCalendarScope::corrected_day(at, tz_, session_);
    }

    std::optional<SessionPeriod> scheduled(std::int64_t at) const {
        if (const auto* const own = buckets_.own_period(at)) return SessionPeriod{own->first, own->second};
        if (const auto late = late_bar(at); late && late->takes(at)) return SessionPeriod{late->open, late->close};
        if (!requested_ || dates_.empty()) return std::nullopt;
        const auto on_list = [&](std::int64_t ms) {
            return internal::requested_period(buckets_, listed_, ms, *requested_, tz_, session_);
        };
        if (const auto listed = on_list(at)) return listed;
        // The chart bar that reaches the close of a listed day can hold rows behind it. They go on
        // with the period of that day, one within the day by its width (aggregate_request_input).
        const auto within = run_.listed_instant(buckets_, at, internal::tf_to_clock_seconds(rows_), tz_, session_);
        if (within == at) return std::nullopt;
        const auto period = on_list(within);
        return period && requested_->is_fixed()
            && at - period->open >= native_calendar::fixed_bucket_ms(*requested_) ? std::nullopt : period;
    }

    // Where the period opens whose first row is `first`, also when that row comes later.
    std::int64_t label(std::int64_t first) const {
        first = instant(first);
        if (!by_own_date() && counts_behind(first))
            first = internal::TradingCalendarScope::counted_at(first, tz_, session_);
        if (const auto bounds = scheduled(first)) return bounds->open;
        // A date that goes on opens the next period with its own day.
        return counted(first) == first ? buckets_.bar_label_ms(first)
                                       : session_period_open_ms(first, tz_, session_, CalendarPeriod::DAY);
    }

    // The opening from which on the period with this first row shows (shown_opening). Beside rows within the
    // day it is the one of the row's day: the period can hold no row of its first date (holds).
    std::int64_t shown_from(std::int64_t first) const {
        const auto open = label(first);
        return period_ == CalendarPeriod::NONE || dated_ ? open : opening_of_first_day(open, first, tz_, session_);
    }

    // Where the period opens that holds this row, whichever of its rows it is. Up to `until` the
    // later rows surely have the same opening.
    std::int64_t opening(std::int64_t at, std::int64_t* until) const {
        at = instant(at);
        if (const auto bounds = scheduled(at)) {
            if (until) *until = bounds->close;
            return bounds->open;
        }
        return until ? buckets_.bucket_open_ms(at, *until) : buckets_.bucket_open_ms(at);
    }

    // A period takes whole chart bars, as aggregate_request_input does: none that opens behind the
    // end of a date that ends early, and in days, weeks and months only those whose opening the
    // hours hold, and an evening alone. Of the rows behind such an end the request says which ones it
    // has, and one that is finer than the chart's bars has to lie in the hours itself (beside_the_hours).
    // A date that the exchange's daily bars leave out can lie behind the period, in front of the
    // next one.
    bool holds(std::int64_t at) const {
        using Days = internal::TradingCalendarScope;
        at = instant(at);
        if (const auto late = late_bar(at)) return late->takes(at);
        if (buckets_.leaves_out(at)) return false;
        // Rows come in order, so the listed day of one mostly holds the next one, too.
        if (!dates_.empty() && !(day_ && day_->first <= at && at < day_->second)) day_ = dated_session(dates_, at);
        if (!run_.chart_bar_counts(buckets_, at, tz_, session_, day_ != nullptr)) return false;
        if (regular_) {
            // So do the regular hours.
            if (at < hours_from_ || hours_.until <= at) {
                hours_ = held_regular_hours(at, rows_, tz_, session_);
                hours_from_ = at;
            }
            return hours_.held;
        }
        if (every_bar_) return true;
        if (late_.beside && late_.beside(at)) return false;
        if (finer_) {
            // One can open in a break of the hours and trade behind it. On a date that these leave out the
            // calendar doesn't know from when on it trades.
            const auto bar = run_.script_calendar_interval(at);
            return !bar || Days::takes_bar(buckets_, bar->eligible_open_ms,
                                           (bar->next_period_open_ms - bar->eligible_open_ms) / 1000, tz_, session_);
        }
        const auto width = buckets_.input_seconds();
        const auto held = [&](std::int64_t ms) { return Days::takes_bar(buckets_, ms, width, tz_, session_); };
        // Behind an early close a row still counts if its chart bar reaches that close. The hours hold
        // nearly every row, and only for the others that is looked up.
        return held(at) || held(run_.listed_instant(buckets_, at, width, tz_, session_));
    }

    bool changes(std::int64_t from, std::int64_t to) const {
        from = instant(from);
        to = instant(to);
        // A period that takes no row behind an early close is over there, unless it goes on.
        if (const auto after = late_bar(to); after && !after->goes_on)
            return !after->takes(to) || label(from) != label(to);
        if (late_bar(from)) return label(from) != label(to);
        // The exchange's bars that last up to the next stamp come first, as without lookahead, also those that make a
        // longer one while no days are on file.
        if (buckets_.own_period(from) || buckets_.own_period(to)) return buckets_.period_changes(from, to);
        if (!dates_.empty()) {
            const auto a = scheduled(from), b = scheduled(to);
            if (a && b) return a->open != b->open;
        }
        if (buckets_.has_native_periods()) return buckets_.period_changes(from, to);
        from = counted(from);
        to = counted(to);
        if (calendar_ && requested_ && requested_->count() > 1) {
            // A daily feed, a list, the chart's own bars or the hours of a single date can date the days. They
            // come before the usual hours, as without lookahead and for one week or month.
            const auto key = [&](std::int64_t ms) -> std::optional<std::int64_t> {
                const auto covered = internal::TradingCalendarScope::counted_at(ms, tz_, session_);
                if (counts_behind(ms)) ms = covered;
                if (const auto group = internal::TradingPeriod::at(ms, tz_, session_, period_, requested_->count()))
                    return group->first_date;
                if (period_ < CalendarPeriod::WEEK)
                    return native_calendar::period_key(*calendar_, *requested_, covered);
                // Hours of its own can open a date where the usual ones still have the date before. So a listed
                // date counts by itself, and the bar of a day that is stamped at a close for the session behind it.
                const auto at = dated_ ? covered : ms;
                if (const auto day = internal::TradingCalendarScope::corrected_day(at, tz_, session_))
                    return internal::joined_period(day->date, period_, requested_->count()).first;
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
        if (period_ == CalendarPeriod::DAY) return day_number(from) != day_number(to);
        if (period_ != CalendarPeriod::NONE) return buckets_.period_changes(from, to);
        return internal::intraday_bucket_changes(from, to, seconds_, tz_, session_);
    }

    // The instants from `at` on that surely lie in its period. Others are compared.
    internal::BarGrid same_period(std::int64_t at) const {
        at = instant(at);
        internal::BarGrid same;
        same.from = same.until = at;
        if (!dates_.empty()) {
            const auto* day = requested_ ? dated_session(dates_, at) : nullptr;
            internal::BarGrid cells;
            if (!day || !internal::requested_period(buckets_, listed_, at, *requested_, tz_, session_, &cells)
                || !cells.holds(at)) return same;
            same.until = std::min(day->second, cells.width ? std::min(cells.until, cells.at(at).close) : cells.until);
        } else if (buckets_.has_native_periods() || buckets_.own_period(at)) {
            // Up to the next stamp the rows lie in one period. What trades on a listed day off can count
            // for a later one. Within the day it is one bar of the day's grid, and behind an early close each row
            // is asked for.
            if (period_ == CalendarPeriod::NONE && late_bar(at)) return same;
            same.until = std::min(buckets_.native_index_until(at),
                                  internal::TradingCalendarScope::unchanged_until(at, tz_, session_));
            return same;
        } else if (period_ == CalendarPeriod::NONE) {
            same.until = internal::intraday_bucket_until(at, seconds_, tz_, session_);
        } else {
            internal::FeedCalendar clock;
            internal::period_open_until(at, tz_, session_, period_, clock, same.until);
            if (!requested_ || requested_->count() == 1) {
                // Where the hours name their days, one that counts for the next period can be the last here.
                const auto* days = calendar_ && calendar_->declared_days() ? shown_days() : nullptr;
                if (days) same.until = std::min(same.until, native_day_partition_until(*days, at));
                return same;
            }
            // A counted period holds the whole trading day: one that the chart's own bars show, or one
            // window from its open to its close.
            if (const auto* days = shown_days())
                same.until = native_day_partition_until(*days, at);
            else if (calendar_ && !calendar_->dated() && calendar_->windows().size() < 2
                && session_covered_instant_ms(at, tz_, session_) == at)
                same.until = std::min(same.until, session_period_close_ms(at, tz_, session_, CalendarPeriod::DAY));
            else same.until = at;
        }
        return same;
    }

    // The row that tells how far the rows have come behind the one at `place`, the last that its
    // period takes: that one itself, or beside the regular hours a later one.
    std::int64_t newest_row(PineScheduler::InputView rows, std::size_t place) const {
        return regular_ ? rows.back().timestamp : rows[place].timestamp;
    }

    // Whether the period ends with the row at `place` and is over at `end`, when the newest row
    // ends. In a live run the chart bar that reaches the close can still get a closing print.
    bool closes(PineScheduler::InputView rows, std::size_t place, std::int64_t end) const {
        const auto last = counted(instant(rows[place].timestamp));
        const auto stamp = newest_row(rows, place), newest = instant(stamp);
        if (newest != last && changes(last, newest)) return true;
        // A day that is stamped at its close ends there, and the next one tells whether the period goes on.
        if (const auto due = newest == last ? buckets_.next_due(last, rows_) : std::nullopt) return changes(last, *due);
        // Behind the print itself, by its own stamp, none is due.
        if (end < newest || ((regular_ || place + 1 == rows.size())
                             && run_.closing_print_due(host_, dated_ ? newest : stamp))) return false;
        if (const auto bounds = scheduled(last)) return end >= bounds->close;
        // Several days are the next ones that trade, and the aggregator counts them.
        if (buckets_.counts_days()) return !buckets_.close_ahead(last, end);
        // Hours of single dates and days off can end a period at another time than the usual hours.
        std::optional<std::int64_t> listed;
        if (requested_ && requested_->count() == 1 && period_ == CalendarPeriod::DAY) {
            if (const auto day = internal::TradingCalendarScope::corrected_day(last, tz_, session_))
                listed = day->bounds.close;
        } else if (requested_) {
            listed = internal::TradingPeriod::dated_close(last, tz_, session_, period_, requested_->count());
        }
        if (listed) return end >= *listed;
        if (calendar_ && requested_) {
            // A last bar on a date that the hours leave out ends its period by the same
            // hours on any day. Where the hours name their days, those end a week or a month.
            // Behind a night they end any period into which such a date goes on.
            const auto own = native_calendar::day_at_hand(*calendar_, last);
            const auto& hours = own ? *own->hours : native_calendar::schedule_at(*calendar_, last);
            std::optional<native_calendar::SessionCalendar> any_day;
            if ((period_ == CalendarPeriod::DAY || !hours.declared_days())
                && !native_calendar::in_session(*calendar_, last) && !leads_on(last, tz_, session_)
                && internal::TradingCalendarScope::holds_extra_date(last, tz_, session_)) {
                // The chart's own bar of such a day ends by the same answer.
                using Instants = std::numeric_limits<std::int64_t>;
                const auto close = period_ == CalendarPeriod::DAY
                    ? native_calendar::close_on_any_day(hours, last, Instants::min(), Instants::max(),
                                                        native_calendar::window_calendar_memo(hours)) : std::nullopt;
                if (close) return end >= *close;
                any_day = hours.without_day_mask();
            }
            const auto interval = native_calendar::interval_containing(any_day ? *any_day : *calendar_,
                *requested_, *requested_, internal::TradingCalendarScope::counted_at(last, tz_, session_),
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

    // What the period takes of a row that it holds.
    Bar taken(const Bar& row) const { return late_ ? late_.early_part(row, rows_) : row; }

    // Start on a held child. Leave at on the first held child of the
    // next group, and last on the last contributor, even across a gap.
    Bar collect(PineScheduler::InputView bars, std::size_t& at, std::size_t& last) const {
        last = at++;
        Bar aggregate = taken(bars[last]);
        auto same = same_period(aggregate.timestamp);
        while (at < bars.size()) {
            const auto next = instant(bars[at].timestamp);
            if (!holds(next)) {
                ++at;
                continue;
            }
            if (const auto behind = next_period_behind(bars, last, at)) {
                at = *behind;
                break;
            }
            if (!same.holds(next)) {
                if (changes(bars[last].timestamp, next)) break;
                same = same_period(next);
            }
            last = at++;
            merge(aggregate, taken(bars[last]));
        }
        return aggregate;
    }

    // The place of the first row that a request inside a period doesn't read, where the rows at `begins` and at
    // `last` are the first and the last one that the period took. On the regular hours the late rows of its day lie
    // beside the period, and the request reads them as well, up to the chart bar that reaches the close of that day.
    // A week or a month has those of each of its days, also of a last one that has no other rows.
    std::size_t behind(PineScheduler::InputView bars, std::size_t begins, std::size_t last) const {
        // Both the usual hours and the run's days have to say so. For the day before, the hours count the early rows
        // of a listed day that opens ahead of them, and the days an evening alone that nobody told.
        const auto dates = [&](std::size_t at) {
            const auto ms = bars[at].timestamp;
            return std::pair{internal::session_trading_day_index(ms, tz_, session_)
                                 + internal::session_trading_date_shift_days(session_),
                             internal::TradingCalendarScope::date_in_force(ms, tz_, session_)};
        };
        const auto too_late = [&](std::int64_t ms) {
            const auto close = internal::TradingCalendarScope::passed_close(ms, tz_, session_);
            return close && run_.chart_bar_opening(ms, buckets_.input_seconds()) >= *close;
        };
        const bool one_day = period_ < CalendarPeriod::WEEK;
        const auto first = [&](std::int64_t date) {
            return internal::joined_period(date, period_, requested_->count(), buckets_.week_count()).first;
        };
        // The exchange's file can lack a date that the list of all trading days has. The day in front of it lasts on
        // in that file, and a week or a month goes by the file. There the list alone says whose those rows are, unless
        // the file's bars last from stamp to stamp.
        const auto* const listed = one_day || !requested_ || buckets_.own_period(bars[begins].timestamp)
            ? nullptr : dated_session(dates_, bars[begins].timestamp);
        const auto of_later = [&](std::size_t at) {
            const auto* const day = listed ? dated_session(dates_, bars[at].timestamp) : nullptr;
            return day && first(internal::session_trading_date(day->second, tz_, session_))
                > first(internal::session_trading_date(listed->second, tz_, session_));
        };
        if (last > begins && of_later(last))
            do --last;
            while (last > begins && (of_later(last) || !holds(bars[last].timestamp)));
        auto behind = last + 1;
        if (!regular_) return behind;
        const auto own = dates(last);
        const auto inside = [&](std::size_t at) {
            if (of_later(at)) return false;
            const auto its = dates(at);
            if (its == own) return true;
            if (one_day || !requested_ || changes(bars[last].timestamp, bars[at].timestamp)) return false;
            return first(its.first) == first(own.first) && first(its.second) == first(own.second);
        };
        for (auto at = behind; at < bars.size() && inside(at); ++at) {
            if (!too_late(bars[at].timestamp)) behind = at + 1;
            else if (one_day) break;
        }
        return behind;
    }

private:
    std::optional<LateRequestBar> late_bar(std::int64_t at) const {
        return late_ ? late_.bar(at) : std::nullopt;
    }

    // For a week, a month or several of them: the days that the chart's own bars show. Else null.
    const NativeDayPartition* shown_days() const {
        return period_ < CalendarPeriod::WEEK ? nullptr : internal::TradingPeriod::charted_days(tz_, session_);
    }

    // The number of the requested day that holds `ms`.
    std::int64_t day_number(std::int64_t ms) const {
        const auto number = session_day_index(ms, tz_, session_);
        const auto [days, held] = charted_day(ms, tz_, session_);
        const auto place = static_cast<std::size_t>(std::max(held, 0));
        // A date on the run's list has its number from there.
        return held >= 0 && number == days->trade_day[place]
            ? internal::TradingPeriod::requested_day(*days, place) : number;
    }

    // A chart bar of a day or more that the run joins can have no row inside the hours, such as
    // the one of a Monday's early rows. It lies between two dates and keeps no period open
    // (next_for_request). Where the row at `at` begins such a bar in the period of `last`, and this
    // doesn't go on behind it, the answer is the first row of the next period.
    std::optional<std::size_t> next_period_behind(PineScheduler::InputView bars, std::size_t last,
                                                  std::size_t at) const {
        if (!finer_ || !every_bar_ || dated_ || period_ == CalendarPeriod::NONE) return std::nullopt;
        // But a date that trades behind its hours alone has such a bar, and it counts. So does one that the
        // list of all trading days leaves out.
        const auto counts = [&](const Bar& row) {
            using Days = internal::TradingCalendarScope;
            return Days::holds_bar(row.timestamp, buckets_.input_seconds(), tz_, session_, false, true)
                || Days::opens_in_own_day(row.timestamp, buckets_.input_seconds(), tz_, session_)
                || Days::holds_evening(row.timestamp, tz_, session_);
        };
        if (counts(bars[at])) return std::nullopt;
        const auto from = bars[last].timestamp, to = bars[at].timestamp;
        const auto own = run_.script_calendar_interval(from), other = run_.script_calendar_interval(to);
        if (!own || !other || own->open_ms == other->open_ms || changes(from, to)) return std::nullopt;
        const auto* next = std::find_if(bars.begin() + at, bars.end(), counts);
        if (next == bars.end() || !changes(from, next->timestamp)) return std::nullopt;
        return static_cast<std::size_t>(next - bars.begin());
    }

    const TimeframeAggregator& buckets_;
    const std::string& rows_;
    const SessionDates& listed_;  // the list of all trading days
    const SessionDates& dates_;   // the same as the request counts it (TimeframeAggregator::days_on)
    const std::string& tz_;
    const std::string& session_;
    LateRequestRows late_;
    int seconds_;
    CalendarPeriod period_;
    const std::optional<native_calendar::Timeframe>& requested_;
    const native_calendar::SessionCalendar* calendar_;
    const PineStrategyHost& host_;
    const NativeExecutionConsumer& run_;
    bool finer_;
    bool every_bar_;  // else the hours have to hold a bar's opening
    bool dated_;      // each row is a day or longer, and so is read by its date
    bool regular_;    // a row beside the regular hours isn't taken
    bool by_chart_;   // a date that goes on into the next one counts for that one's week or month
    mutable const SessionDates::value_type* day_ = nullptr;  // that holds the last row asked for
    // Whether the regular hours hold the rows from here on.
    mutable std::int64_t hours_from_ = 0;
    mutable internal::HeldHours hours_{false, std::numeric_limits<std::int64_t>::min()};
};

// The place of the last chart bar that has opened by `ms`.
std::size_t chart_bar_at(PineScheduler::InputView bars, std::int64_t ms) {
    return static_cast<std::size_t>(std::upper_bound(bars.begin(), bars.end(), ms,
        [](std::int64_t at, const Bar& bar) { return at < bar.timestamp; }) - bars.begin()) - 1;
}

// With which day a chart bar begins whose first row opens at `row_ms`, by the list of all trading days. A week or a
// month that a file stamps at its close has the opening that the hours give it, and its first listed day can open
// later: behind a Monday off, on Sunday's evening instead of Friday's, or where the list begins with the data.
// With rows from ahead of the list the week in which it begins keeps the opening of the hours.
std::int64_t first_listed_opening(const SessionDates& list, std::int64_t row_ms, std::int64_t until) {
    const auto day = std::upper_bound(list.begin(), list.end(), row_ms,
        [](std::int64_t ms, const auto& one) { return ms < one.second; });
    if (day == list.begin() && list.rows_ahead()) return row_ms;
    return day != list.end() && day->first < until ? std::max(row_ms, day->first) : row_ms;
}

// Where the chart bar opens that has an input at `stamp`. A listed day can open later than
// the chart's usual first bar.
std::int64_t chart_bar_start(const native_calendar::NativeInterval& chart, const SessionDates& dates,
                             std::int64_t stamp) {
    const auto* day = dates.empty() ? nullptr : dated_session(dates, stamp);
    return day ? std::max(chart.open_ms, day->first) : chart.open_ms;
}

// Of a file's bars behind days off that they leave out (NativeSecurityFeed::behind_days_off): when the session of the
// one opens on whose days off `ms` lies, or at whose opening.
std::optional<std::int64_t> session_behind_days_off(
        const std::vector<std::pair<std::int64_t, std::int64_t>>& bars, std::int64_t ms) {
    const auto next = std::upper_bound(bars.begin(), bars.end(), ms,
        [](std::int64_t at, const auto& bar) { return at < bar.first; });
    return next != bars.begin() && ms <= next[-1].second ? std::optional(next[-1].second) : std::nullopt;
}

} // namespace

// The stamp of an exchange's bar in its file, where it lies inside the hours and behind the opening that
// the bar has among the run's rows (opened_rows). None where it is only a date, where a part of the hours
// opens, as the one behind a night, and between two sessions, as on the evening before a Monday whose night
// traded on Friday. Nor in a file that stamps its bars where they end, also those of its short days, or whose bars
// hold their rows from the opening on, as whole days that are stamped at the midnight of another place. A Saturday
// can trade in the hours, too, although they don't name it. A bar without the trading on a day off in front of it opens
// with its own session in any file. But on a chart of days or longer the run's bar of that date holds both.
std::optional<std::int64_t> PineStrategyHost::inner_stamp(const NativeSecurityFeed& feed, std::size_t at) const {
    const auto opened = feed.rows()[at].timestamp;
    if (!feed.behind_days_off.empty() && on_chart_within_day(nullptr))
        if (const auto own = session_behind_days_off(feed.behind_days_off, opened)) return own;
    if (feed.ends_at_stamps || feed.ahead_of_stamps) return std::nullopt;
    const auto stamp = feed.bars[at].timestamp;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    if (stamp <= opened || internal::TradingPeriod::only_a_date(stamp, tz)) return std::nullopt;
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours) return std::nullopt;
    auto& memo = native_calendar::window_calendar_memo(*hours);
    if (!native_calendar::in_session_by_clock(*hours, stamp - 1, memo)
        || !native_calendar::in_session_by_clock(*hours, stamp, memo)) return std::nullopt;
    if (!native_calendar::has_split_night(*hours)) return stamp;
    // A file that stamps its bars inside the evenings before has that Monday's bar in the hours of the Sunday.
    // Nobody trades in them: the next row of the bar comes only behind them.
    const auto any_day = native_calendar::hours_on_any_day(*hours, memo);
    const auto date = native_calendar::session_day_at(any_day.calendar, stamp, any_day.memo);
    const auto rows = calendar_input();
    const auto* const row = std::lower_bound(rows.begin(), rows.end(), stamp,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    if (!date || date->spans.empty() || row == rows.end() || row->timestamp < date->spans.back().second) return stamp;
    const auto next = at + 1 < feed.opened.size() ? feed.opened[at + 1].timestamp
        : feed.behind.empty() ? std::numeric_limits<std::int64_t>::max() : feed.behind.front();
    return row->timestamp < next ? std::nullopt : std::optional(stamp);
}

bool PineStrategyHost::takes_regular_hours(CalendarPeriod period, const std::string* asks) const {
    return period != CalendarPeriod::NONE && has_regular_hours() && !foreign_context_ && on_chart_within_day(asks);
}

bool PineStrategyHost::on_chart_within_day(const std::string* asks) const {
    return (script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay)
        || internal::tf_is_shorter_than_day(asks ? *asks : calling_timeframe());
}

std::optional<std::int64_t> PineStrategyHost::shown_by_stamp(CalendarPeriod period, std::int64_t ms,
                                                             const std::string* asks) const {
    if (native_security_feeds_.empty() || has_regular_hours()) return std::nullopt;
    return on_chart_within_day(asks) ? opened_by_stamp(period, ms) : first_day_on_file(period, ms);
}

std::optional<std::int64_t> PineStrategyHost::first_day_on_file(CalendarPeriod period, std::int64_t ms) const {
    const auto* const days = period < CalendarPeriod::WEEK || foreign_context_ ? nullptr : days_of_weeks();
    const int held = days ? native_day_partition_index(*days, ms) : -1;
    // Weeks or months that their file cuts at the stamps open there, whatever days are on file.
    if (held < 0 || std::any_of(native_security_feeds_.begin(), native_security_feeds_.end(), [&](const auto& one) {
            return one.own_periods && calendar_period_for(one.tf) == period;
        })) return std::nullopt;
    const auto& openings = period == CalendarPeriod::WEEK ? days->week_open : days->month_open;
    const std::int64_t opens = openings[static_cast<std::size_t>(held)];
    const auto feed = std::find_if(native_security_feeds_.begin(), native_security_feeds_.end(),
                                   [](const auto& one) { return one.days_of_weeks != nullptr; });
    const auto& file = feed->rows();
    const auto first = std::lower_bound(file.begin(), file.end(), opens,
                                        [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
    if (first == file.end() || first->timestamp == opens) return std::nullopt;
    // Its stamp can lie in the pause ahead of that opening. A chart of days has the same one.
    const auto stamp = feed->bars[static_cast<std::size_t>(first - file.begin())].timestamp;
    return std::max(ms, std::min(first->timestamp, stamp));
}

std::optional<std::int64_t> PineStrategyHost::opened_by_stamp(CalendarPeriod period, std::int64_t ms) const {
    if (period == CalendarPeriod::NONE || foreign_context_) return std::nullopt;
    if (const auto first = first_day_on_file(period, ms)) return first;
    std::optional<std::int64_t> shown;
    const bool within_day = on_chart_within_day(nullptr);
    // The bars of the request's own unit come first. Else those of the days say it.
    for (const auto unit : {period, CalendarPeriod::DAY}) {
        for (const auto& feed : native_security_feeds_) {
            // Rows of a day open where they are stamped, and the official bars with them (stamped_as_rows).
            if ((feed.opened.empty() && feed.behind_days_off.empty()) || calendar_period_for(feed.tf) != unit
                || !internal::tf_is_shorter_than_day(input_tf_)) continue;
            // Trading on a day off counts for the bar behind it, also where that one lies at its own session.
            const auto own = within_day ? session_behind_days_off(feed.behind_days_off, ms) : std::nullopt;
            if (own && *own > ms) return own;
            const auto& rows = feed.rows();
            const auto next = std::upper_bound(rows.begin(), rows.end(), ms,
                [](std::int64_t at, const Bar& bar) { return at < bar.timestamp; });
            if (next == rows.begin()) continue;
            const auto held = static_cast<std::size_t>(next - rows.begin()) - 1;
            const auto stamp = inner_stamp(feed, held);
            if (!stamp) continue;
            if (*stamp > ms) return stamp;
            shown = ms;
        }
    }
    return shown;
}

std::int64_t PineStrategyHost::stamped_opening(
        const SecurityEvalState& state, std::int64_t opening, std::int64_t chart_open) const {
    if (!pine_security_state(state.sec_id).calling_open_latches_first) return opening;
    const auto stamp = opened_by_stamp(state.aggregator.calendar_period(), opening);
    return stamp && *stamp > chart_open ? *stamp : opening;
}

bool PineStrategyHost::shows_by_stamps() const {
    if (has_regular_hours() || !on_chart_within_day(&script_tf_)) return false;
    return std::any_of(native_security_feeds_.begin(), native_security_feeds_.end(), [&](const auto& feed) {
        for (std::size_t i = 0; i < feed.opened.size(); ++i)
            if (inner_stamp(feed, i)) return true;
        return !feed.behind_days_off.empty();
    });
}

static std::string time_of_day(std::int64_t ms, const std::string& zone) {
    std::tm local{};
    decompose_ms_local(ms, zone, local);
    char text[48];
    std::snprintf(text, sizeof text, "%02d:%02d", local.tm_hour, local.tm_min);
    return text;
}

static std::string quoted(const std::string& text) {
    std::string out;
    internal::canonical_json::append_json_string(out, text);
    return out;
}

void PineStrategyHost::warn_of_other_openings(const NativeSecurityFeed& file) const {
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto time_of = [](std::int64_t ms, const std::string& zone) {
        std::tm local{};
        decompose_ms_local(ms, zone, local);
        char text[80];
        std::snprintf(text, sizeof text, "%04d-%02d-%02d %02d:%02d", local.tm_year + 1900, local.tm_mon + 1,
                      local.tm_mday, local.tm_hour, local.tm_min);
        return std::string(text);
    };
    const auto unit = calendar_period_for(file.tf);
    const std::string name = unit == CalendarPeriod::DAY ? "day" : unit == CalendarPeriod::WEEK ? "week" : "month";
    const auto stamp = file.bars[file.elsewhere->bar].timestamp, opens = file.elsewhere->opens;
    const auto minutes = std::abs(stamp - opens) / 60'000, hours = minutes / 60;
    std::string apart = hours ? std::to_string(hours) + (hours == 1 ? " hour" : " hours") : "";
    if (minutes % 60) apart += (hours ? " and " : "") + std::to_string(minutes % 60) + " minutes";
    const auto opening = time_of(opens, tz);
    const auto hint = "These results can't be trusted. The exchange's file of " + name + "s stamps the " + name
        + " that opens at " + opening + " at " + time_of(stamp, tz) + ", " + apart
        + (stamp < opens ? " ahead of" : " behind") + " that, and the run counts it from "
        + time_of(file.elsewhere->counted, tz)
        + " on. So the script could see prices too early or too late. Leave the file out, and the run makes days, weeks"
          " and months of the chart's own bars. Or stamp each " + name + " where "
        + (unit == CalendarPeriod::DAY ? "the hours open" : "its first day opens") + ", at " + opening.substr(11)
        + " in " + (tz.empty() ? "UTC" : tz) + '.';
    NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "days_cut_elsewhere",
        "{\"cut_at\":" + quoted(time_of(stamp, "UTC").substr(11) + " UTC") + ",\"hint\":" + quoted(hint)
            + ",\"session\":" + quoted(session) + ",\"timeframe\":" + quoted(file.tf) + '}');
}

void PineStrategyHost::warn_of_days_cut_elsewhere(const std::string& timeframe) const noexcept {
    using internal::FileCut;
    try {
        const auto unit = calendar_period_for(timeframe);
        if (native_security_feeds_.empty() || foreign_context_ || unit == CalendarPeriod::NONE) return;
        const auto asked = internal::native_feed_period(timeframe);
        const NativeSecurityFeed* file = nullptr;
        for (const auto& feed : native_security_feeds_) {
            const auto period = internal::native_feed_period(feed.tf);
            // A week or a month without bars of its own is made of the exchange's days.
            if (period == asked || (!file && unit > CalendarPeriod::DAY && period == internal::daily_feed_period))
                file = &feed;
            if (period == asked) break;
        }
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        if (unit == CalendarPeriod::MONTH) {
            // Several months are made of the single ones on file, if it has none of their own length.
            const bool own_length = file && internal::native_feed_period(file->tf) == asked;
            const auto months = std::find_if(native_security_feeds_.begin(), native_security_feeds_.end(),
                [&](const NativeSecurityFeed& feed) {
                    return own_length ? &feed == file
                        : internal::native_feed_period(feed.tf) == internal::native_feed_period("M");
                });
            const auto trading_days = scoped_trading_days();
            // A file whose own dates have given way to those of its openings is read by its prices (lay_by_dates).
            const bool asked_already = months == native_security_feeds_.end() || months->ends_at_stamps
                || months->elsewhere || !months->given.empty() || months->cut != FileCut::none;
            const auto bar = asked_already ? std::nullopt
                : internal::months_from_last_days(months->bars, months->rows(), tz, session);
            if (bar) {
                const auto opens = session_period_open_ms(
                    session_covered_instant_ms(months->rows()[*bar].timestamp, tz, session), tz, session,
                    CalendarPeriod::DAY);
                const auto hint = "These results can't be trusted. The exchange's file of months carries dates and no"
                    " times, and by these the run takes two months or more from the last trading day of a calendar"
                    " month on. No month begins there. So the script could see prices too early or too late. Leave the"
                    " file out, and the run makes days, weeks and months of the chart's own bars. Or stamp each month"
                    " where its first day opens, at " + time_of_day(opens, tz) + " in " + (tz.empty() ? "UTC" : tz)
                    + '.';
                NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "days_cut_elsewhere",
                    "{\"cut_at\":" + quoted(time_of_day(months->bars[*bar].timestamp, "UTC") + " UTC") + ",\"hint\":"
                        + quoted(hint) + ",\"session\":" + quoted(session) + ",\"timeframe\":" + quoted(months->tf)
                        + '}');
                return;
            }
        }
        if (!file || file->own_periods) return;  // with these each bar lasts to its last price, and none comes early
        const auto* const hours = native_calendar::kept_calendar(session, tz);
        const auto& bars = file->bars;
        const auto file_unit = calendar_period_for(file->tf);
        if (file->made_of_openings) {
            const std::string name = file_unit == CalendarPeriod::WEEK ? "week" : "month";
            const auto stamp = file->given.empty() ? bars.front().timestamp : file->given.front();
            const auto hint = "These results can't be trusted. The exchange's file of " + name + "s puts each " + name
                + " together by the dates on which its days open, and not by their trading dates. The first day of a "
                + name + " can open on an evening before, and the file has it in the " + name + " before then. So the"
                  " script could see the close of a " + name + " too early or too late. Put each " + name + " together"
                  " by the trading dates, or leave the file out, and the run makes days, weeks and months of the"
                  " chart's own bars.";
            NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "days_cut_elsewhere",
                "{\"cut_at\":" + quoted(time_of_day(stamp, "UTC") + " UTC") + ",\"hint\":" + quoted(hint)
                    + ",\"session\":" + quoted(session) + ",\"timeframe\":" + quoted(file->tf) + '}');
            return;
        }
        const bool by_volumes = file->cut == FileCut::by_volumes, untold = file->cut == FileCut::untold;
        const bool cuts = by_volumes || file->cut == FileCut::at_stamps;
        const auto at = std::lower_bound(bars.begin(), bars.end(), file->cut_stamp,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; }) - bars.begin();
        // Bars on Sundays can show that these stamps stand for the next date (opened_rows). Then nothing comes early.
        const bool moved = (cuts || file->cut == FileCut::next_date)
            && file->rows()[static_cast<std::size_t>(at)].timestamp > file->cut_stamp;
        if (!cuts && !untold && (moved || file->cut != FileCut::next_date)) {
            if (file->elsewhere) warn_of_other_openings(*file);
            return;
        }
        if (moved) return;
        if (file->cut == FileCut::at_stamps && hours && (hours->all_day() || native_calendar::fills_the_day(*hours))
            && (file->cut_days || !lists_trading_days())) {
            // Without a close between two days each bar lasts to the next stamp, also beside a list where the run has
            // the days as this file cuts them. There the last day goes on to the same time, too. Any other last bar
            // ends by the hours.
            if (file->cut_days && file_unit == CalendarPeriod::DAY) return;
            const NativeDayPartitionScope by_hours(nullptr);
            const auto ends = session_period_close_ms(session_covered_instant_ms(bars.back().timestamp, tz, session),
                                                      tz, session, file_unit);
            const auto rows = scheduler_.retained_input();
            if (rows.empty() || rows.back().timestamp < ends) return;
        }
        const bool of_days = file_unit == CalendarPeriod::DAY, of_weeks = file_unit == CalendarPeriod::WEEK;
        const std::string verb = cuts ? "cut" : "stamp", name = of_days ? "day" : of_weeks ? "week" : "month";
        // The run ends such a day with its date, by the hours. In truth it goes on up to the next stamp, a day behind
        // its own. A year of them has the hours of winter and of summer.
        const auto hours_ahead = [&] {
            constexpr std::int64_t hour = 3'600'000, whole_day = 24 * hour;
            if (!cuts) return std::int64_t{24};
            const auto trading_days = scoped_trading_days();
            std::int64_t most = 0;
            for (auto bar = bars.begin() + at; bar != bars.end() && bar - bars.begin() - at < 366; ++bar) {
                const auto close = session_period_close_ms(bar->timestamp, tz, session, CalendarPeriod::DAY);
                if ((bar->timestamp - file->cut_stamp) % whole_day == 0 && close > bar->timestamp)
                    most = std::max(most, bar->timestamp + whole_day - close);
            }
            return most ? (most + hour - 1) / hour : std::int64_t{24};
        };
        const auto number = of_days ? hours_ahead() : 0;
        const std::string ahead = of_weeks ? "7 days" : !of_days ? "a month"
            : std::to_string(number) + (number == 1 ? " hour" : " hours");
        const auto cut_at = time_of_day(file->cut_stamp, "UTC") + " UTC";
        const auto opens = time_of_day(session_period_open_ms(file->cut_stamp, tz, session, CalendarPeriod::DAY), tz);
        const std::string opening = of_days ? "the hours open" : "its first day opens";
        auto hint = "The exchange's file of " + name + "s " + verb + "s each " + name + " at " + cut_at;
        if (untold) {
            // Where the hours leave no close between two days, the run has cut them at these stamps (days_cut_by_file).
            const std::string read_as = of_days && file->cut_days ? "hours from that stamp to the next one"
                : (of_days ? "trading day" : name) + " of that stamp";
            hint = "These results may be wrong. " + hint + ", not where " + opening + ", and no price or volume in it"
                   " shows which hours such a " + name + " holds, as in a file from another source. The run reads it"
                   " as the " + read_as + ". If that is right, so are the results. If not, the script could see";
        } else {
            hint = "These results can't be trusted. " + hint
                + (by_volumes ? ", as its volumes show" : cuts ? ", inside the trading hours"
                   : ", on the date before it") + ". So the script could see";
        }
        hint += " prices up to " + ahead + " too early. Leave the file out, and the run makes days, weeks and months of"
                " the chart's own bars. Or " + (untold ? "cut and stamp" : verb) + " each " + name + " where "
            + opening + ", at " + opens + " in " + (tz.empty() ? "UTC" : tz) + '.';
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "days_cut_elsewhere",
            "{\"cut_at\":" + quoted(cut_at) + ",\"hint\":" + quoted(hint) + ",\"session\":" + quoted(session)
                + ",\"timeframe\":" + quoted(file->tf) + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

void PineStrategyHost::warn_of_bars_inside_days(const std::string& timeframe, bool lookahead) const noexcept {
    try {
        const auto unit = calendar_period_for(timeframe);
        if (lookahead || foreign_context_ || unit < CalendarPeriod::WEEK) return;
        const auto single_days = [](const std::string& of) {
            return internal::native_feed_period(of) == internal::daily_feed_period;
        };
        const auto file = std::find_if(native_security_feeds_.begin(), native_security_feeds_.end(),
            [&, asked = internal::native_feed_period(timeframe)](const NativeSecurityFeed& feed) {
                return internal::native_feed_period(feed.tf) == asked;
            });
        if (file == native_security_feeds_.end() || tf_multiplier(file->tf) != 1 || !single_days(script_tf_)) return;
        // The days and the file stay as they are for the whole run, and so does the answer.
        const auto months = std::size_t{unit == CalendarPeriod::MONTH};
        if (std::exchange(chart_clock_.own_bars_asked[months], true)) return;
        const auto given = rows_beside_file();
        // A list of all trading days names the last one of a week, unless the run goes by the stamps.
        const bool by_stamps = file->own_periods || file->among_days;
        if (!single_days(given.timeframe) || (!by_stamps && !symbol_calendar_.empty())) return;
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const auto late = internal::bar_behind_next_stamp(file->rows(), unit, given.rows.data(), given.rows.size(),
                                                          by_stamps, tz, session);
        if (!late) return;
        const std::string name = months ? "month" : "week";
        const auto cut_at = time_of_day(late->stamp, "UTC") + " UTC";
        const auto hint = "These results can't be trusted. The days of this run begin at " + cut_at + ", inside the"
              " trading hours, and the exchange's file of " + name + "s has bars that end behind that, with the close"
              " at " + time_of_day(late->closes, tz) + ". The run takes such a " + name + " as over with the day"
              " before, so the"
              " script could see its last price too early. Hand in days, weeks and months that begin where the hours"
              " open, at " + time_of_day(late->opens, tz) + " in " + (tz.empty() ? "UTC" : tz) + '.';
        NativeExecutionConsumer::bound(*this).record_live_run_warning(-1, "days_cut_elsewhere",
            "{\"cut_at\":" + quoted(cut_at) + ",\"hint\":" + quoted(hint) + ",\"session\":" + quoted(session)
                + ",\"timeframe\":" + quoted(file->tf) + '}');
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<PineStrategyHost&>(*this));
    }
}

std::int64_t PineStrategyHost::shown_opening(CalendarPeriod period, std::int64_t open,
                                             const std::string* asks) const {
    if (!takes_regular_hours(period, asks)) return shown_by_stamp(period, open, asks).value_or(open);
    const auto trading_days = scoped_trading_days();
    return regular_opening(open, syminfo_);
}

std::int64_t PineStrategyHost::shown_while_forming(const TimeframeAggregator& requested, std::int64_t open) const {
    const auto period = requested.calendar_period();
    if (!takes_regular_hours(period)) return shown_opening(period, open);
    const auto trading_days = scoped_trading_days();
    return shown_opening(period, opening_of_first_day(open, requested.first_input_ms(), syminfo_.timezone,
                                                      syminfo_.session));
}

std::int64_t PineStrategyHost::regular_days_end(std::int64_t open, std::int64_t end) const {
    const auto trading_days = scoped_trading_days();
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    if (!takes_regular_hours(CalendarPeriod::DAY, &asking_timeframe())) {
        // The hours know nothing of a date that trades in the evening alone. They end its bar ahead of that, and
        // one that the exchange stamps with the evening on the next date. A live row stands in no list. Several
        // days leave such an evening out.
        const auto& requested = calling_request()->aggregator;
        if (requested.several_days()) return end;
        const auto rows = rows_at_openings();
        const auto* const row = std::lower_bound(rows.begin(), rows.end(), open,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        const auto first = row != rows.end() ? row->timestamp
                                             : std::max(open, opening_of_row(current_bar_.timestamp));
        if (requested.period_changes(open, first)) return end;
        return internal::TradingCalendarScope::evening_until(
            first, tz, session, !internal::tf_is_shorter_than_day(script_tf_)).value_or(end);
    }
    if (is_na(end)) return end;
    static const std::string date = "1D";
    for (;;) {
        const auto day = session_period_open_ms(end - 1, tz, session, CalendarPeriod::DAY);
        if (day <= open || day >= end || held_regular_hours(day, date, tz, session).held) return end;
        end = day;
    }
}

bool PineStrategyHost::calling_looks_ahead() const {
    if (request_delivery_stack_.empty()) return false;
    const auto& bar = request_delivery_stack_.back();
    return bar.runtime_cursor ? bar.runtime_cursor->lookahead_on : pine_security_state(bar.sec_id).lookahead_on;
}

std::int64_t PineStrategyHost::before_late_dates(std::int64_t end) const {
    const auto* const calling = calling_request();
    if (is_na(end) || !calling->aggregator.several_days() || !calling_looks_ahead()
        || !takes_regular_hours(CalendarPeriod::DAY, &asking_timeframe())) return end;
    const auto open = calling_open_ms(*calling);
    const auto trading_days = scoped_trading_days();
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto& timeframe = scheduler_.retained_input_is_chart() ? script_tf_ : input_tf_;
    const auto rows = rows_at_openings();
    const auto from = [&](const Bar* row, std::int64_t at) {
        return std::lower_bound(row, rows.end(), at,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    };
    // As long as the regular hours can still come, nobody knows that the date from `day` on has none.
    const auto trades_beside = [&](std::int64_t day) {
        std::optional<std::int64_t> last;
        const auto* row = from(rows.begin(), day);
        while (row != rows.end() && row->timestamp < end) {
            const auto hours = held_regular_hours(row->timestamp, timeframe, tz, session);
            if (hours.held) return false;
            last = row->timestamp;
            row = from(row + 1, hours.until);
        }
        return last && (row != rows.end() || regular_opening(*last, syminfo_) >= end);
    };
    for (;;) {
        const auto day = session_period_open_ms(end - 1, tz, session, CalendarPeriod::DAY);
        if (day <= open || day >= end || !trades_beside(day)) return end;
        end = day;
    }
}

bool PineStrategyHost::dates_go_on() const {
    for (auto bar = request_delivery_stack_.rbegin(); bar != request_delivery_stack_.rend(); ++bar) {
        const auto* const made = bar->runtime_cursor;
        const auto state = std::find_if(security_eval_states_.begin(), security_eval_states_.end(),
            [&](const SecurityEvalState& one) { return !made && one.sec_id == bar->sec_id; });
        // The bar of another symbol knows nothing of the chart's dates.
        if (made ? made->other_ != nullptr : state == security_eval_states_.end()) return false;
        const auto period = calendar_period_for(made ? made->timeframe : state->tf.empty() ? script_tf_ : state->tf);
        if (period < CalendarPeriod::WEEK) return period == CalendarPeriod::DAY;
        // A week or a month counts such a date as its chart does, or keeps it.
        const bool as_chart = made
            ? made->lookahead_on || internal::same_timeframe(made->timeframe, made->chart_timeframe)
            : pine_security_state(state->sec_id).lookahead_on || is_chart_timeframe(state->tf);
        if (!as_chart || (made ? made->aggregator : state->aggregator).has_native_periods()) return false;
    }
    const auto* const chart = NativeExecutionConsumer::bound(*this).running_chart_timeframe();
    return chart && chart->is_calendar();
}

std::int64_t PineStrategyHost::counted_as_next(std::int64_t bar_ms, const std::string& tz,
                                               const std::string& session) const {
    // The chart has days of its own only where a night lies apart from the day.
    if (chart_day_partition_.empty() || foreign_context_ || tz != syminfo_.timezone || session != syminfo_.session
        || !dates_go_on()) return bar_ms;
    if (!lacks_own_days()) return behind_extra_dates(bar_ms, tz, session);
    const auto trading_days = scoped_trading_days();
    return behind_extra_dates(bar_ms, tz, session);
}

std::int64_t PineStrategyHost::weeks_opening(std::int64_t open) const {
    if (chart_day_partition_.empty() || foreign_context_ || !dates_go_on()) return open;
    const auto held = charted_day(open, syminfo_.timezone, syminfo_.session);
    auto first = held;
    while (first.second > 0 && goes_on({first.first, first.second - 1})) --first.second;
    return first == held ? open : first.first->stamps[static_cast<std::size_t>(first.second)];
}

std::int64_t PineStrategyHost::weeks_close(std::int64_t close) const {
    if (is_na(close) || chart_day_partition_.empty() || foreign_context_ || !dates_go_on()) return close;
    const auto held = charted_day(close - 1, syminfo_.timezone, syminfo_.session);
    auto last = held;
    while (goes_on(last)) --last.second;
    return last == held || last.second < 0
        ? close : internal::partition_day_close_ms(*last.first, static_cast<std::size_t>(last.second));
}

std::int64_t PineStrategyHost::weeks_end(std::int64_t open, std::int64_t end) const {
    const auto& requested = calling_request()->aggregator;
    const auto period = requested.calendar_period();
    if (is_na(end) || period < CalendarPeriod::WEEK) return end;
    const auto trading_days = scoped_trading_days();
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const bool by_chart = dates_go_on();
    if (const auto next = by_chart ? behind_extra_dates(open, tz, session) : open; next != open) {
        // The bar opens with a date that goes on. In its own week or month that one ends the bar before.
        open = next;
        end = own_close(open, calling_timeframe());
    }
    // The exchange's own bar ends with the last one that it covers, ahead of a date that goes on, too.
    const bool own_bars = official_bars(calling_timeframe()) != nullptr;
    const bool without = by_chart || own_bars;
    if (without) end = before_extra_dates(end, tz, session);
    const auto& hours = takes_regular_hours(period, &asking_timeframe()) ? syminfo_.regular_hours : session;
    const auto rows = rows_at_openings();
    const auto* row = std::lower_bound(rows.begin(), rows.end(), end,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    // The exchange's bars can leave out the date behind this week, such as a Monday that trades late alone, and
    // count its rows for the last day before it. By its date that one is in the next week. A bar with lookahead
    // shows ahead of these rows, and on an extended chart a bar that is the exchange's, or is made of its days,
    // has none of them. Only the exchange's own weeks can go by other dates, as from Sunday on. Such a bar opens with
    // the last date of a week. Any other one ends with the week that it opens in. A file that stamps its weeks at the
    // close of their first day opens each a day late, and that day of the next week is not in this one. Nor is the
    // evening on which that day opens, also where it is a Friday's.
    const auto date_of = [&](std::int64_t at) {
        return internal::session_trading_day_index(at, tz, session)
            + internal::session_trading_date_shift_days(session);
    };
    const auto first_date = [&](std::int64_t date) {
        return internal::joined_period(date, period, tf_multiplier(calling_timeframe()), requested.week_count()).first;
    };
    const auto in_later_one = [&](std::int64_t at) {
        const auto date = own_bars ? counted_date(at, tz, session) : date_of(at);
        return first_date(date) > first_date(date_of(end - 1));
    };
    const bool by_file = own_bars || requested.has_native_periods();
    const bool other_dates = own_bars && period == CalendarPeriod::WEEK && date_of(end - 1) <= date_of(open);
    const bool by_date = (by_file && syminfo_.session_kind == "extended") || (calling_looks_ahead() && !other_dates);
    std::optional<std::int64_t> last, midnight;
    const bool of_days = !internal::tf_is_shorter_than_day(script_tf_);
    for (; row != rows.end() && !requested.period_changes(open, row->timestamp)
             && !(by_date && in_later_one(row->timestamp))
             && !(without && goes_on(charted_day(row->timestamp, tz, session))); ++row) {
        const auto at = requested.input_instant_ms(row->timestamp);
        const auto evening = internal::TradingCalendarScope::evening_until(at, tz, session, of_days);
        if (!evening && !internal::TradingCalendarScope::holds_extra_date(at, tz, hours, true)) continue;
        last = at;
        midnight = evening;
    }
    if (!last) return end;
    // Behind a night apart from the day such a date can go on into the next one, which is not in this bar.
    static const std::string date = "1D";
    const auto close = std::max(end, midnight ? *midnight : own_close(*last, date));
    return row != rows.end() ? std::min(close, std::max(row->timestamp, *last + 1)) : close;
}

std::int64_t PineStrategyHost::chart_opening(const SecurityEvalState& state) const {
    const auto first_row_ms = pine_security_state(state.sec_id).chart_row_ms;
    return last_period_open(state.tf, first_row_ms).value_or(first_row_ms);
}

std::optional<AggregatedBar> PineStrategyHost::beside_regular_hours(
        TimeframeAggregator& aggregator, Bar& row, const std::string& rows, const std::string& timeframe,
        int warned_site, std::optional<std::int64_t> previous) {
    if (!takes_regular_hours(aggregator.calendar_period())) return std::nullopt;
    const auto trading_days = scoped_trading_days();
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    if (held_regular_hours(row.timestamp, rows, tz, session).held) return std::nullopt;
    const Bar begun = aggregator.current();
    if (!aggregator.has_pending_bucket()) return AggregatedBar{begun, false, 0};
    // The list of all trading days cuts its periods itself, and one can begin on a day off.
    const auto listed = [&](std::int64_t at) {
        const auto requested = symbol_calendar_.empty() ? std::nullopt : native_calendar::parse_timeframe(timeframe);
        return requested ? internal::requested_period(aggregator, symbol_calendar_, at, *requested, tz, session)
                         : std::nullopt;
    };
    // The first week or month has the usual opening, also where its first date opens later. No day on the list or
    // on file holds that one, but the first row lies in the period.
    const auto inside = std::max(begun.timestamp, aggregator.first_input_ms());
    const auto own = listed(inside), other = own ? listed(row.timestamp) : std::nullopt;
    if (other ? own->open != other->open : aggregator.period_changes(inside, row.timestamp)) {
        const auto ended = aggregator.complete_pending_bucket();
        if (warned_site >= 0) {
            AggregatedBar late{begun, false, 0};
            late.earlier_completion = AggregatedBar::Completion{ended.bar, ended.sub_bar_count};
            NativeExecutionConsumer::bound(*this).note_late_end(*this, warned_site, timeframe, aggregator,
                                                                late, row.timestamp, previous);
        }
        return ended;
    }
    row.open = row.high = row.low = row.close = begun.close;
    row.volume = 0;
    return std::nullopt;
}

MergeRange PineStrategyHost::within_regular_hours(MergeRange range, CalendarPeriod period,
                                                  std::int64_t row_ms, const std::string& rows) const {
    if (!takes_regular_hours(period)) return range;
    const auto hours = held_regular_hours(row_ms, rows, syminfo_.timezone, syminfo_.session);
    range.until = std::min(range.until, hours.until);
    range.counted = !hours.held;
    return range;
}

std::optional<std::int64_t> PineStrategyHost::last_period_open(
        const std::string& timeframe, std::int64_t input_ms) const {
    const auto period = calendar_period_for(timeframe);
    const bool regular = takes_regular_hours(period) || shown_by_stamp(period, input_ms);
    if (!regular && (!scheduler_.retains_stream() || !opens_inside_chart_bars(timeframe))) return std::nullopt;
    // A chart bar of several days is dated by the first of them that traded.
    if (!regular && period != CalendarPeriod::NONE) {
        const auto trading_days = scoped_trading_days();
        return session_period_open_ms(dated_instant(input_ms, syminfo_.timezone, syminfo_.session),
                                      syminfo_.timezone, syminfo_.session, CalendarPeriod::DAY);
    }
    const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(input_ms);
    if (!chart) return std::nullopt;
    return chart_bar_start(*chart, symbol_calendar_, input_ms);
}

// The periods of a request with lookahead while the run's days are in force, as its rows will be put
// together, for a question ahead of a row. `rows` is their timeframe.
struct PineStrategyHost::RowPeriods {
    const internal::TradingCalendarScope trading_days;
    const detail::RequestedDayPartitionScope chart_days;
    std::optional<NativeDayPartitionScope> by_hours;
    const std::optional<native_calendar::Timeframe> requested;
    const HistoricalPeriods periods;

    RowPeriods(const PineStrategyHost& host, const SecurityEvalState& state, std::int64_t row_ms)
        : RowPeriods(host, state.aggregator, state.tf, state.evaluator_input_tf, row_ms) {}
    RowPeriods(const PineStrategyHost& host, const TimeframeAggregator& buckets, const std::string& timeframe,
               const std::string& rows, std::int64_t row_ms)
        : trading_days(host.scoped_trading_days()),
          chart_days(NativeExecutionConsumer::bound(host).pump_ambient(), host.days_of_rows(timeframe),
                     host.chart_dates_requests(trading_days, row_ms)),
          requested(native_calendar::parse_timeframe(timeframe)),
          periods(buckets, request_clock_seconds(timeframe), calendar_period_for(timeframe), requested,
                  host.script_tf_, rows, host.symbol_calendar_, host.syminfo_.timezone,
                  host.syminfo_.session, host, host.late_request_rows(buckets, timeframe, true)) {
        // The script reads the chart's days while it asks.
        if (host.leaves_out_chart_days(buckets, row_ms)) by_hours.emplace(nullptr);
    }
    // Those of the requested bar that is being read, as it was put together itself: on the chart
    // (read_projected_periods, feed_historical_request) or inside another request (feed_inner_request). `rows`
    // are the ones that a request inside of it reads.
    RowPeriods(const PineStrategyHost& host, const internal::RequestedBar& bar, const std::string& rows,
               std::int64_t row_ms)
        : trading_days(host.scoped_trading_days()),
          chart_days(NativeExecutionConsumer::bound(host).pump_ambient(),
                     host.days_of_rows(host.calling_timeframe()), host.chart_dates_requests(trading_days, row_ms)),
          requested(native_calendar::parse_timeframe(host.calling_timeframe())),
          periods(bar.aggregator, request_clock_seconds(host.calling_timeframe()),
                  calendar_period_for(host.calling_timeframe()), requested,
                  inside_another(host) ? rows : host.script_tf_, rows, host.symbol_calendar_,
                  host.syminfo_.timezone, host.syminfo_.session, host,
                  host.late_request_rows(bar.aggregator, host.calling_timeframe(), true),
                  !inside_another(host) && !host.is_chart_timeframe(rows),
                  host.takes_regular_hours(calendar_period_for(host.calling_timeframe()), &host.asking_timeframe()),
                  host.dates_go_on()) {
        // The script reads the chart's days now. A registered request was put together ahead of it.
        if (bar.sec_id < 0 ? host.leaves_out_chart_days(bar.aggregator, row_ms)
                           : !host.chart_dates_requests(trading_days, row_ms)) by_hours.emplace(nullptr);
    }
    static bool inside_another(const PineStrategyHost& host) { return host.request_delivery_stack_.size() > 1; }

    // Whether the row at `row_ms` lies in a later requested bar than the one at `first_ms`. If not,
    // `same_until` tells up to when the rows behind it need no question, unless they are stamped
    // outside their session.
    bool later(std::int64_t first_ms, std::int64_t row_ms, std::int64_t& same_until) const {
        if (row_ms != first_ms && periods.changes(first_ms, row_ms)) return true;
        if (periods.instant(row_ms) == row_ms) same_until = periods.same_period(row_ms).until;
        return false;
    }
};

std::optional<std::int64_t> PineStrategyHost::row_behind_calling_bar(const std::string& rows_tf) const {
    // Without lookahead the chart bar that gives the bar out ends it (calling_inputs_end).
    const auto* const bar = calling_request();
    if (!bar || !bar->aggregator.is_active() || scheduler_.retains_stream() || !calling_looks_ahead())
        return std::nullopt;
    const auto& asks = request_delivery_stack_.back();
    const auto opened = asks.body_open_ms;
    const auto rows = known_request_rows(rows_tf);
    // Each request inside a bar asks for its end, and on a longer chart again on every row of the chart bar.
    auto* const run = detail::timeframe_change_state(*this);
    const auto instance = asks.runtime_cursor ? asks.runtime_cursor->request_instance : 0;
    if (run)
        for (const auto& kept : run->outer_bars)
            if (kept.opened == opened && kept.sec_id == asks.sec_id && kept.instance == instance
                && kept.first == rows.data() && kept.count == rows.size() && kept.rows == rows_tf) return kept.behind;
    // Several days in the chart's own length can have the stamp of the day before for their name. Their rows come
    // behind it.
    const auto first = bar->aggregator.days_by_own_date() ? opened + 1 : opened;
    const auto behind = [&]() -> std::optional<std::int64_t> {
        auto at = static_cast<std::size_t>(std::lower_bound(rows.begin(), rows.end(), first,
            [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; }) - rows.begin());
        if (at == rows.size()) return std::nullopt;
        const RowPeriods own(*this, *bar, rows_tf, rows[at].timestamp);
        const auto& periods = own.periods;
        while (at < rows.size() && !periods.holds(rows[at].timestamp)) ++at;
        // A bar of the exchange can lie where the run has no row, and the next row is one of a later bar then.
        if (at == rows.size() || periods.label(rows[at].timestamp) > opened) return std::nullopt;
        const auto begins = at;
        auto last = at;
        (void)periods.collect(rows, at, last);
        const auto next = periods.behind(rows, begins, last);
        if (next < rows.size()) return rows[next].timestamp;
        // The data end with this bar, or inside of it. A chart bar that still forms can go on with it.
        if (historical_tail_enabled()) return std::nullopt;
        return std::numeric_limits<std::int64_t>::max();
    }();
    if (run) {
        constexpr auto limit = detail::TimeframeChangeState::kOuterBars;
        if (run->outer_bars.size() < limit) run->outer_bars.emplace_back();
        run->outer_bars[run->next_outer_bar++ % limit] =
            {opened, instance, asks.sec_id, rows_tf, rows.data(), rows.size(), behind};
    }
    return behind;
}

std::pair<std::int64_t, std::int64_t> PineStrategyHost::noted_rows() const {
    constexpr auto untold = RequestDeliveryFrame::untold;
    if (foreign_context_ || request_delivery_stack_.empty()) return {untold, untold};
    const auto& asks = request_delivery_stack_.back();
    return {asks.rows_from_ms, asks.rows_until_ms};
}

bool PineStrategyHost::note_rows_of_calling_bar(const internal::RequestedBar& calling, std::int64_t end) const {
    constexpr auto untold = RequestDeliveryFrame::untold;
    if (is_na(end) || !is_na(calling.end_ms) || !calling.aggregator.is_active() || request_delivery_stack_.empty()
        || row_unit() != CalendarPeriod::NONE || noted_rows() != std::pair(untold, untold)) return false;
    const auto& contexts = runtime_contexts();
    const auto& asks = request_delivery_stack_.back();
    auto come = contexts.active_context().serial ? contexts.callback_frontier() : contexts.accepted_frontier();
    // One that has waited comes with a row of its own, not with the later one that brings it.
    if (asks.runtime_cursor) come = std::min(come, contexts.frontier_before(asks.runtime_cursor->prior_input + 1));
    if (come < 2) return false;
    const auto time_of = [&](std::uint64_t place) {
        const auto row = contexts.row(place);
        return row ? row->timestamp : untold;
    };
    // The bar comes with its last row or with the first one of another bar, and with lookahead with its first one.
    const auto newest = time_of(come - 1);
    const bool ahead = calling_looks_ahead(), passed = newest >= end;
    if (ahead && !passed) return false;
    const auto open = calling_open_ms(calling);
    if (end <= open) return false;
    const auto began = ahead ? open : calling.aggregator.first_input_ms();
    // In nearly every run all rows of a bar lie between its opening and that end, and no other ones do.
    const auto in_front = passed ? time_of(come - 2)
        : began > open ? time_of(contexts.frontier_before(began) - 1) : untold;
    if (in_front < (passed ? end : open)) return false;
    const RowPeriods bar(*this, calling, input_tf_, newest);
    const auto opening = bar.periods.opening(asks.body_open_ms, nullptr);
    const auto holds = [&](std::int64_t at) { return at >= open && bar.periods.opening(at, nullptr) == opening; };
    const bool by_other = !holds(newest);
    if (!passed && !by_other) {
        if (holds(in_front)) return false;
        asks.rows_from_ms = began;  // the rows between its opening and this one are another bar's
        return true;
    }
    auto behind = by_other ? come - 1 : come;  // the place behind the newest row of its own
    auto last = time_of(behind - 1);
    if (!holds(last)) return false;
    auto first = last, other = last;
    for (auto at = behind - 1;; --at) {
        other = at ? time_of(at - 1) : untold;
        if (!holds(other)) break;
        if (passed && other < end) return false;  // it goes on behind an early close
        first = other;
    }
    if (passed && other < open) return false;
    if (other >= open) asks.rows_from_ms = first;
    auto next = time_of(behind);
    for (; ahead && holds(next); next = time_of(++behind)) last = next;
    asks.rows_until_ms = next != untold ? next : end_of_bar(last, own_close(last, input_tf_), input_tf_);
    return true;
}

std::int64_t PineStrategyHost::slice_opening(
        const SecurityEvalState& state, std::int64_t first_row_ms, std::int64_t* until) const {
    // Without lookahead it is only a label in the state number, by the usual hours.
    if (!pine_security_state(state.sec_id).calling_open_latches_first)
        return until ? state.aggregator.bucket_open_ms(first_row_ms, *until)
                     : state.aggregator.bucket_open_ms(first_row_ms);
    return RowPeriods(*this, state, first_row_ms).periods.opening(first_row_ms, until);
}

bool PineStrategyHost::opens_later_period(SecurityEvalState& state, std::int64_t row_ms) {
    auto& same_until = request_inputs(state).same_bar_until;
    if (row_ms < same_until) return false;
    return RowPeriods(*this, state, row_ms).later(pine_security_state(state.sec_id).chart_row_ms, row_ms, same_until);
}

bool PineStrategyHost::waits_behind_first_bar(
        PineRuntimeSecurityCursor& cursor, std::int64_t row_ms, std::int64_t first_row_ms,
        std::optional<std::int64_t> chart_stamp) const {
    if (!cursor.finer_) cursor.finer_ = finer_timeframe(cursor.timeframe, script_tf_);
    if (!*cursor.finer_) return false;
    const auto rows = [&]() -> const std::string& {
        return chart_stamp ? rows_beside_chart(cursor.timeframe) : input_tf_;
    };
    auto& first = cursor.first_bar_;
    if (first.row_ms != first_row_ms) {
        first = {first_row_ms, first_row_ms, std::numeric_limits<std::int64_t>::max()};
        // As for a registered request: a day, a week or a month has opened by the first row that it
        // holds, unless the exchange's bar is stamped behind the chart bar's opening (stamped_opening).
        // Beside a second feed the chart bar has a stamp of its own, which answers for them, too.
        const bool opened = !chart_stamp && cursor.period_ != CalendarPeriod::NONE;
        if (!opened || !native_security_feeds_.empty()) {
            const auto opening = RowPeriods(*this, cursor.aggregator, cursor.timeframe, rows(), first_row_ms)
                .periods.opening(first_row_ms, nullptr);
            const auto stamp = opened_by_stamp(cursor.period_, opening);
            if (!opened || stamp) {
                const auto chart = chart_stamp ? std::nullopt
                    : detail::quiet_reads(*this).script_calendar_interval(first_row_ms);
                const auto chart_open = chart_stamp ? *chart_stamp
                    : shown_chart_open(chart ? chart->open_ms : first_row_ms, first_row_ms);
                if (opens_behind_chart_bar(cursor.timeframe, stamp.value_or(opening), chart_open, first_row_ms))
                    first.waits_from = first_row_ms;
            }
        }
    }
    if (row_ms >= first.waits_from) return true;
    // Rows that are days, weeks or months of the request themselves aren't grouped. The next one is another bar of it.
    const bool own_rows = cursor.period_ != CalendarPeriod::NONE && !cursor.aggregator.is_active();
    if (own_rows ? row_ms == first_row_ms
            : row_ms < first.same_until || !RowPeriods(*this, cursor.aggregator, cursor.timeframe, rows(), row_ms)
                  .later(first_row_ms, row_ms, first.same_until)) return false;
    first.waits_from = row_ms;
    return true;
}

const std::vector<Bar>* PineStrategyHost::official_bars(const std::string& timeframe) const {
    if (native_security_feeds_.empty()) return nullptr;
    const auto key = internal::native_feed_period(timeframe);
    for (const auto& feed : native_security_feeds_)
        if (feed.cut != internal::FileCut::left_out && internal::native_feed_period(feed.tf) == key)
            return &feed.rows();
    return nullptr;
}

std::int64_t PineStrategyHost::official_bar_until(const std::string& timeframe, std::int64_t open) const {
    const auto key = internal::native_feed_period(timeframe);
    for (const auto& feed : native_security_feeds_) {
        if (feed.cut == internal::FileCut::left_out || internal::native_feed_period(feed.tf) != key) continue;
        const auto& bars = feed.rows();
        const auto next = std::upper_bound(bars.begin(), bars.end(), open,
            [](std::int64_t ms, const Bar& bar) { return ms < bar.timestamp; });
        if (next != bars.end()) return next->timestamp;
        if (!feed.behind.empty()) return feed.behind.front();
        return internal::tf_is_shorter_than_day(input_tf_) ? std::numeric_limits<std::int64_t>::max() : open;
    }
    return open;
}

std::optional<std::int64_t> PineStrategyHost::first_row_from(std::int64_t ms) const {
    const auto rows = request_chart().rows;
    const auto* const row = std::lower_bound(rows.begin(), rows.end(), ms,
        [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
    std::optional<std::int64_t> first;
    if (row != rows.end()) first = row->timestamp;
    const auto alone = NativeExecutionConsumer::bound(*this).chart_only_after(ms - 1);
    if (alone && (!first || *alone < *first)) first = alone;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) {
        const auto finer = aux_security_bars_.lower_bound_time(ms);
        if (finer < aux_security_bars_.size() && (!first || aux_security_bars_.timestamp(finer) < *first))
            first = aux_security_bars_.timestamp(finer);
    }
#endif
    return first;
}

bool PineStrategyHost::lacks_rows(std::int64_t from, std::int64_t until) const {
    using Days = internal::TradingCalendarScope;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto counts = [&](std::int64_t row) {
        if (row == from || script_tf_seconds_ <= 0 || script_tf_seconds_ >= kSecPerDay) return true;
        if (has_regular_hours()) return held_regular_hours(row, input_tf_, tz, session).held;
        return Days::holds_bar(row, script_tf_seconds_, tz, session, true, true)
            || Days::holds_evening(row, tz, session);
    };
    auto row = first_row_from(from);
    while (row && *row < until && !counts(*row)) row = first_row_from(*row + 1);
    return !row || *row >= until;
}

bool PineStrategyHost::has_bars_without_rows(const NativeSecurityFeed& feed) const {
    const auto& file = feed.rows();
    const auto rows = rows_at_openings();
    if (calendar_period_for(feed.tf) == CalendarPeriod::NONE || file.empty() || rows.empty()) return false;
    const auto trading_days = scoped_trading_days();
    const auto opens_behind = [](std::int64_t ms, const Bar& bar) { return ms < bar.timestamp; };
    // Those in front of the run's first row and behind its last one don't count.
    const Bar* const end = file.data() + file.size();
    const Bar* bar = std::upper_bound(file.data(), end, rows.front().timestamp, opens_behind);
    const Bar* const last = std::upper_bound(bar, end, rows.back().timestamp, opens_behind);
    for (; last - bar > 1; ++bar)
        if (lacks_rows(bar->timestamp, bar[1].timestamp)) return true;
    return false;
}

std::vector<Bar> PineStrategyHost::bars_without_rows(
        const TimeframeAggregator& request, const std::string& timeframe, std::int64_t given,
        std::int64_t from) const {
    std::vector<Bar> found;
    const auto unit = request.calendar_period();
    if (native_security_feeds_.empty() || foreign_context_ || unit == CalendarPeriod::NONE) return found;
    const auto feed_of = [&](const std::string& asked) -> const NativeSecurityFeed* {
        const auto key = internal::native_feed_period(asked);
        for (const auto& feed : native_security_feeds_)
            if (feed.cut != internal::FileCut::left_out && internal::native_feed_period(feed.tf) == key)
                return &feed;
        return nullptr;
    };
    const auto* feed = feed_of(timeframe);
    // A week or a month without bars of its own is made of the exchange's days, but not the chart's own one.
    const bool of_days = !feed && unit >= CalendarPeriod::WEEK && !is_chart_timeframe(timeframe);
    if (of_days && days_on_file_for(unit) >= 0) feed = feed_of("D");
    auto row = feed ? first_row_from(from) : std::nullopt;
    if (!row) return found;
    // `from` can be the opening of a period whose first row is stamped ahead of it, as a share's week is at midnight.
    if (*row != from) {
        const auto rows = request_chart().rows;
        const auto* const later = std::lower_bound(rows.begin(), rows.end(), from,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        if (later != rows.begin() && request.input_instant_ms(later[-1].timestamp) >= from) row = later[-1].timestamp;
    }
    const Bar* const begin = feed->rows().data();
    const Bar* const end = begin + feed->rows().size();
    // A bar on file ends where the next one opens, also one that the run's rows make behind the file.
    const auto until = [&](const Bar* bar) {
        if (bar + 1 != end) return bar[1].timestamp;
        return feed->behind.empty() ? std::numeric_limits<std::int64_t>::max() : feed->behind.front();
    };
    const Bar* last = std::upper_bound(begin, end, *row,
        [](std::int64_t ms, const Bar& bar) { return ms < bar.timestamp; });
    if (last != begin && *row < until(last - 1)) --last;  // that one holds the row
    if (last == begin || last[-1].timestamp <= given) return found;
    const auto trading_days = scoped_trading_days();
    const Bar* first = last;
    while (first != begin && given < first[-1].timestamp && lacks_rows(first[-1].timestamp, until(first - 1)))
        --first;
    if (!of_days) {
        found.assign(first, last);
        return found;
    }
    // Some of these days can lie in the week or the month before them, and some in the one behind them. The list tells
    // the opening of a period, or else the exchange's own bars do. A row and a day on file can have different stamps,
    // and one of them alone can lie in a listed day. Then these openings of one period differ, and the exchange's bars
    // say that it is one (take_official_prices has the same rule).
    struct Label {
        std::int64_t at, open;
        bool listed;
    };
    const auto requested = native_calendar::parse_timeframe(timeframe);
    const auto label = [&](std::int64_t at) -> Label {
        const auto listed = symbol_calendar_.empty() || !requested ? std::nullopt
            : internal::requested_period(request, symbol_calendar_, at, *requested, syminfo_.timezone,
                                         syminfo_.session);
        return {at, listed ? listed->open : request.bar_label_ms(at), listed.has_value()};
    };
    const auto same_period = [&](const Label& one, const Label& other) {
        return one.open == other.open || (one.listed != other.listed
            && request.bucket_open_ms(one.at) == request.bucket_open_ms(other.at));
    };
    const auto inputs = rows_at_openings();
    const auto label_of = [&](const Bar* day) {
        return label(counted_from(request, *feed, static_cast<std::size_t>(day - begin), inputs.data(), inputs.size()));
    };
    const auto next = label(*row);
    // Ahead of the file only the opening of the period before is known.
    auto before = first == begin ? std::nullopt : std::optional(label_of(first - 1));
    while (first != last) {
        const auto its = label_of(first);
        auto now = its;
        Bar bar = *first;
        bar.timestamp = its.open;
        for (; ++first != last; HistoricalPeriods::merge(bar, *first)) {
            const auto later = label_of(first);
            if (!same_period(now, later)) break;
            now = later;
        }
        const bool goes_on = before ? same_period(*before, its) : its.open == given;
        if (!goes_on && !same_period(now, next)) found.push_back(bar);
        before = now;
    }
    return found;
}

std::optional<native_calendar::NativeInterval> PineStrategyHost::chart_bar_inputs(std::int64_t stamp) const {
    const auto& run = NativeExecutionConsumer::bound(*this);
    auto bar = run.script_inputs(stamp);
    if (!bar || bar->open_ms == stamp || run.joins_input()) return bar;
    const auto* day = dated_session(symbol_calendar_, stamp);
    if (!day && bar->open_ms > stamp) return bar;
    bar->open_ms = stamp;
    bar->next_period_open_ms = stamp + script_tf_seconds_ * std::int64_t{1000};
    if (day && ++day != symbol_calendar_.end())
        bar->next_period_open_ms = std::min(bar->next_period_open_ms, day->first);
    // The next one can open sooner, as behind a bar that is stamped with its first trade.
    const auto rows = request_chart().rows;
    const auto next = std::upper_bound(rows.begin(), rows.end(), stamp,
        [](std::int64_t ms, const Bar& row) { return ms < row.timestamp; });
    if (next != rows.end()) bar->next_period_open_ms = std::min(bar->next_period_open_ms, next->timestamp);
    return bar;
}

std::size_t PineStrategyHost::read_request_periods(
        TimeframeAggregator& aggregator, int site, const std::string& timeframe, bool lookahead,
        std::size_t& next_row, std::optional<std::int64_t> published, std::int64_t stamp,
        const native_calendar::NativeInterval& chart,
        const std::function<void(const AggregatedBar&)>& publish) {
    const auto requested = native_calendar::parse_timeframe(timeframe);
    const HistoricalPeriods periods(aggregator, request_clock_seconds(timeframe),
                                    CalendarPeriod::NONE, requested, script_tf_, security_input_tf_,
                                    symbol_calendar_, syminfo_.timezone, syminfo_.session, *this,
                                    late_request_rows(aggregator, timeframe, lookahead));
    const auto start = chart_bar_start(chart, symbol_calendar_, stamp);
    // A chart bar before the forming one does not know the forming one's rows.
    const auto input = rows_at_openings();
    const bool tail = historical_tail_enabled() && !input.empty();
    const bool forming = tail && input.back().timestamp < chart.next_period_open_ms;
    // With lookahead an earlier chart bar has read the same period to its end.
    const auto opening = periods.label(start);
    if (lookahead && !forming && published && opening <= *published) return 0;
    auto known = std::numeric_limits<std::int64_t>::max();
    if (tail && !forming) {
        const auto last = chart_bar_inputs(input.back().timestamp);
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

    // The rows in their order. A chart bar without a row there is one itself, beside a second
    // feed and where it was handed in beside a finer input. A request that begins late reads the
    // earlier ones too.
    const auto charts = request_chart(timeframe);
    auto rows = charts.rows;
    const std::string* rows_tf = &charts.timeframe;
    const bool begun = published || aggregator.has_pending_partial();
    auto whole = charts.rows.size();
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    const auto& slices = aux_security_chart_begin_;
    if (aux_security_feed_enabled()) {
        rows = {aux_security_bars_.data(), aux_security_bars_.size()};
        rows_tf = &security_input_tf_;
        // The requests can have a later stamp of a joined bar than the one with which it came.
        const auto opened = cuts_requests_by_chart_bars() ? chart_bar_openings() : charts.rows;
        whole = begun ? chart_bar_at(opened, stamp) : 0;
    }
#endif
    // Among the run's inputs these are the chart bars without any (chart_only_bar), `alone_ms`
    // the last of them that has been read.
    const bool among_inputs = rows.data() == input.data();
    auto alone_ms = begun ? stamp - 1 : std::numeric_limits<std::int64_t>::min();
    Bar alone{};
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
        const auto open = among_inputs ? NativeExecutionConsumer::bound(*this).chart_only_after(alone_ms)
                                       : std::nullopt;
        if (!open || (row.bar && *open >= row.bar->timestamp)) return row;
        alone = chart_only_bar(*open);
        return Row{&alone, true};
    };

    std::size_t read = 0;
    const auto pass = [&](const Row& row) {
        if (!row.whole) ++next_row;
        else if (among_inputs) alone_ms = row.bar->timestamp;
        else ++whole;
        ++read;
    };
    // The exchange's own bars end with the hours. Beside them a row without any trading in the hours, such as
    // a late one, is in no requested bar. It only shows that no more rows of the last one come.
    const bool own_bars = official_bars(timeframe) != nullptr;
    const auto beside_hours = [&](const Row& row) {
        if (!own_bars) return false;
        const auto at = row.bar->timestamp;
        return internal::TradingCalendarScope::trades_from(at, syminfo_.timezone, syminfo_.session)
            >= at + internal::tf_to_clock_seconds(row.whole ? script_tf_ : *rows_tf) * std::int64_t{1000};
    };
    bool passed = false;  // whether such a row lies behind the last one that was taken
    const auto next_inside = [&] {
        auto row = peek();
        for (; row.bar && beside_hours(row); row = peek()) {
            pass(row);
            passed = true;
        }
        return row;
    };

    bool taken = false, later = false;
    int count = 0;
    auto row_ms = next_row && !beside_hours({&rows[next_row - 1], false}) ? rows[next_row - 1].timestamp
                                                                         : aggregator.current().timestamp;
    for (auto row = next_inside(); row.bar && row.bar->timestamp < known; row = next_inside()) {
        const Bar bar = up_to_early_close(*row.bar, row.whole ? script_tf_ : *rows_tf, aggregator, timeframe);
        later = lookahead ? bar.timestamp > start && periods.changes(start, bar.timestamp)
            : bar.timestamp >= chart.next_period_open_ms && (row.whole || !ended(bar.timestamp));
        if (later) break;
        pass(row);
        passed = false;
        row_ms = bar.timestamp;
        if (outside_request_data(row_ms)
            || request_input_excluded(timeframe, row_ms, &aggregator, lookahead, taken)) continue;
        taken = true;
        std::optional<std::int64_t> next, close;
        if (const auto after = next_inside(); after.bar) next = after.bar->timestamp;
        if (row.whole) {
            close = row_ms + script_tf_seconds_ * std::int64_t{1000};
            if (!next) {
                const auto hours = NativeExecutionConsumer::bound(*this).script_inputs(row_ms);
                next = hours ? hours->next_period_open_ms : *close;
            }
        }
        const auto result = take_request_input(aggregator, bar, row.whole ? script_tf_ : *rows_tf,
            timeframe, lookahead, next, close, true, symbol_calendar_, syminfo_.timezone, syminfo_.session);
        if (!lookahead && site >= 0)
            NativeExecutionConsumer::bound(*this).note_late_end(*this, site, timeframe, aggregator,
                                                                result, row_ms);
        if (result.earlier_completion)
            publish_in_turn({result.earlier_completion->bar, true,
                             result.earlier_completion->sub_bar_count});
        if (result.is_complete) publish_in_turn(result);
        count = result.is_complete ? 1 : result.sub_bar_count;
    }
    // Whether the period of `at` is over by this chart bar's end. Mostly the next chart bar opens
    // there and tells it. Ahead of a break none does: a period that the break cuts short ends with
    // this chart bar, once a later row shows that no more of it comes. The last chart bar of the data
    // has no later row, and the hours alone tell.
    const auto over = [&](std::int64_t at) {
        if (periods.changes(at, chart.next_period_open_ms)) return true;
        const auto behind = next_inside();
        const bool ends = passed || !behind.bar;
        if (!ends && chart.next_input_open_ms <= chart.next_period_open_ms) return false;
        const auto end = chart_bar_end(stamp);
        return (ends || periods.changes(at, behind.bar->timestamp))
            && end && end_of_bar(at, own_close(at, timeframe), timeframe) <= *end;
    };
    if (aggregator.has_pending_partial()) {
        // The last row of a period can be missing. With lookahead the period is over all the same
        // when a row of a later one is known, without it by the end of its last chart bar.
        // One that opened behind an early close lasts to its own end.
        const auto late = late_request_bar(aggregator, timeframe, aggregator.current().timestamp);
        const bool goes_on = late && chart_bar_end(chart.open_ms).value_or(chart.next_period_open_ms) < late->close;
        if (lookahead ? later || passed : !forming && !goes_on && (over(row_ms) || (later && ended(row_ms))))
            publish_in_turn(aggregator.complete_pending_partial());
        else if (lookahead && taken)
            publish_in_turn({aggregator.current(), false, count});
    }
    publish_official([&](std::int64_t label) {
        // That of a forming period is not known yet.
        if (tail && !periods.changes(label, input.back().timestamp)) return false;
        return lookahead ? label <= start : label < chart.next_period_open_ms && over(label);
    });
    return read;
}

std::int64_t PineStrategyHost::request_row_end(const RequestChart& bars, std::int64_t open) const {
    const auto& timeframe = bars.timeframe;
    const auto width = std::max(0, internal::tf_to_clock_seconds(timeframe)) * std::int64_t{1000};
    bool goes_on = false;
    if (scheduler_.retains_stream() && bars.rows.back().timestamp == open)
        if (const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(open))
            (void)due_after(open, chart->open_ms, &goes_on);
    if (goes_on || open > std::numeric_limits<std::int64_t>::max() - width)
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

const Bar* PineStrategyHost::trading_row() const {
    if (const auto* const given = scheduler_.forming_row()) return given;
    // Every row of a chart bar is over at its end.
    return scheduler_.retains_stream() && !scheduler_.is_last_tick()
        ? detail::run_consumer(*this).forming_input() : nullptr;
}

const Bar* PineStrategyHost::forming_row_of_calling_bar() const {
    const auto* const row = trading_row();
    return row && row->timestamp < calling_inputs_end() ? row : nullptr;
}

void PineStrategyHost::feed_inner_request(PineRuntimeSecurityCursor& cursor,
        const RuntimeContextEvent& event, const PineRuntimeSecurityCursor::Delivery& publish) {
    const bool ahead = cursor.lookahead_on;
    if (ahead && event.has_row) return;  // it takes them when all of them have been given
    const auto* const calling = calling_request();
    const bool registered = calling->sec_id >= 0;  // else it was made during the run as well
    const auto& tz = cursor.timezone;
    const auto& session = cursor.session;
    const auto close_of = [&](std::int64_t stamp, const std::string& timeframe) {
        return end_of_bar(stamp, own_close(stamp, timeframe), timeframe);
    };
    const bool stream = scheduler_.retains_stream();
    const bool live = stream || historical_tail_enabled();  // rows still to come don't count
    // With lookahead a live run gives the calling bar out on its first warmup row, made of
    // all the warmup rows in it. The run has not accepted those behind the first one yet.
    const bool warmup_ahead = stream && !event.has_row
        && (!registered || pine_security_state(calling->sec_id).historical_projection_dispatched);
    const std::string& rows_tf = cursor.finer_rows_ ? *cursor.finer_rows_ : input_tf_;
    auto rows = rows_at_openings();
    std::size_t end = event.frontier;
    if (warmup_ahead) end = std::max(end, rows.size());
    if (cursor.finer_rows_) {
        PineScheduler::InputView others;
        if (cursor.finer_rows_ == &script_tf_) others = chart_bar_rows();
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        else {
            const auto& finer = cursor.finer_rows_ == &security_input_tf_
                ? aux_security_bars_ : aux_security_finer_feed_->rows();
            others = {finer.data(), finer.size()};
        }
#endif
        // An input brings the other rows up to its end, also those before the first input.
        const auto until = event.has_row || live
            ? end ? close_of(rows[end - 1].timestamp, input_tf_) : rows.front().timestamp
            : std::numeric_limits<std::int64_t>::max();
        end = static_cast<std::size_t>(std::lower_bound(others.begin(), others.end(), until,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; }) - others.begin());
        rows = others;
    }
    // Inside another request a week or a month with lookahead, and one in the timeframe of that request,
    // counts the dates as the bar around it does.
    const bool by_chart = cursor.period_ >= CalendarPeriod::WEEK
        && (ahead || internal::same_timeframe(cursor.timeframe, cursor.chart_timeframe))
        && !cursor.aggregator.has_native_periods() && dates_go_on();
    // The row at `index`, if the run knows it. A stream keeps only its first ones here.
    const auto known = [&](std::size_t index) -> std::optional<Bar> {
        if (index < rows.size()) return rows[index];
        if (stream) return runtime_contexts().row(index);
        return std::nullopt;
    };
    const auto trading_days = scoped_trading_days();
    const HistoricalPeriods periods(cursor.aggregator, cursor.seconds_, cursor.period_, cursor.requested_,
                                    rows_tf, rows_tf, symbol_calendar_, tz, session, *this,
                                    late_request_rows(cursor.aggregator, cursor.timeframe, ahead), false,
                                    takes_regular_hours(cursor.period_), by_chart);
    const auto open = calling_open_ms(*calling);
    // Several days begin with the row in front of their opening where a file stamps each day at its end. It
    // counts for the date that opens there, and with lookahead the inner request shows the period of that row.
    const auto begins = [&]() -> std::int64_t {
        if (!ahead || !calling->aggregator.several_days() || row_unit() != CalendarPeriod::DAY) return open;
        const auto days = rows_at_openings();
        const auto* const next = std::lower_bound(days.begin(), days.end(), open,
            [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; });
        return next != days.begin() && calling->aggregator.input_instant_ms(next[-1].timestamp) == open
            ? next[-1].timestamp : open;
    };
    auto start = begins();
    // Where the calling bar counts each day by its own date, its first day is the first row behind that opening.
    if (ahead && calling->aggregator.days_by_own_date() && calling->aggregator.several_days()) {
        const auto days = rows_at_openings();
        const auto* const row = std::upper_bound(days.begin(), days.end(), open,
            [](std::int64_t ms, const Bar& day) { return ms < day.timestamp; });
        if (row != days.end()) start = row->timestamp;
    }
    if (ahead && start == open)  // a listed day can open later than its hours say
        if (const auto* day = dated_session(symbol_calendar_, cursor.chart_open)) start = std::max(start, day->first);
    // Ahead of the regular hours the calling bar shows the period before. A week or a month has
    // begun with those of its first day.
    const bool by_opening = takes_regular_hours(cursor.period_) || shown_by_stamp(cursor.period_, start);
    const bool begun = !ahead || !by_opening
        || shown_opening(cursor.period_, periods.label(start)) <= start
        || (cursor.period_ >= CalendarPeriod::WEEK && shown_opening(cursor.period_,
                timeframe_time(start, cursor.timeframe, "", "", "1", tz, session)) <= start);
    // A chart bar within the day reads the period that holds its opening row, and so does the calling bar. A row
    // that the hours leave out opens none, although the next period can hold its time by the clock: ahead of the
    // trading a date with hours of its own does, and the week that begins behind a day off.
    const bool opens_none = [&] {
        if (!ahead || by_opening || cursor.period_ == CalendarPeriod::NONE
            || !internal::tf_is_shorter_than_day(calling_timeframe()) || periods.holds(start)) return false;
        const auto* const row = std::lower_bound(rows.begin(), rows.end(), start,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        return row != rows.end() && !periods.holds(row->timestamp);
    }();
    // The calling bar's end already bounds the run's own rows, unless they can go beyond it.
    const bool bounded = !ahead && (cursor.finer_rows_ || cursor.rows_outlast_ || warmup_ahead);
    const auto limit = !bounded ? std::numeric_limits<std::int64_t>::max()
        : cursor.chart_open < open ? open
        : calling_inputs_end(cursor.rows_outlast_ ? nullptr : &rows_tf);  // a row that outlasts it ends by the hours
    // An array goes by the hours. The days of the exchange's file can end a week or a month inside a date that counts
    // in the next one. When that date opens: its rows come in the next array, also those from before the cut.
    const auto next_date = [&]() -> std::optional<std::int64_t> {
        const auto& outer = calling->aggregator;
        const auto* const own = cursor.lower_array && cursor.period_ == CalendarPeriod::NONE
            && !official_bars(calling_timeframe()) ? outer.own_period(open) : nullptr;
        if (!own) return std::nullopt;
        const auto row_from = [&](std::int64_t ms) {
            return std::lower_bound(rows.begin(), rows.end(), ms,
                [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
        };
        const auto* const behind = row_from(own->second);
        if (behind == rows.begin()) return std::nullopt;
        const auto last = behind[-1].timestamp;
        const auto period_of = [&](std::int64_t ms) {
            const auto date = internal::session_trading_day_index(ms, tz, session)
                + internal::session_trading_date_shift_days(session);
            return internal::joined_period(date, outer.calendar_period(), tf_multiplier(calling_timeframe()),
                                           outer.week_count()).first;
        };
        if (period_of(last) <= period_of(own->first + (own->second - own->first) / 2)) return std::nullopt;
        const auto opens = session_period_open_ms(last, tz, session, CalendarPeriod::DAY);
        // A bar without other rows keeps them.
        return row_from(open)->timestamp < opens ? std::optional(opens) : std::nullopt;
    }();
    // By the hours the last row of a day ends at the close, too. Finer rows beside it show that it goes on.
    const auto row_end = [&](std::int64_t stamp) {
        const auto close = close_of(stamp, rows_tf);
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        const auto until = end_of_bar(stamp, stamp, rows_tf);
        const auto at = aux_security_feed_enabled() && close < until
            ? aux_security_bars_.lower_bound_time(close) : aux_security_bars_.size();
        if (at < aux_security_bars_.size() && aux_security_bars_.timestamp(at) < until) return until;
#endif
        return close;
    };
    const auto readable = [&](std::int64_t stamp) {
        if (opens_none) return stamp <= start;
        if (ahead && !begun) return stamp <= start && periods.changes(start, stamp);
        if (ahead) return stamp <= start || (cursor.aggregator.is_active() && !periods.changes(start, stamp));
        if (next_date && stamp >= *next_date) return false;
        return !bounded || (stamp < limit && (!cursor.rows_outlast_ || row_end(stamp) <= limit));
    };
    // The calling bar that reaches an early close reads only finer bars from before it, as a chart bar does
    // (waits_for_chart_bar). The later ones wait for the next calling bar, or for the next day of this one.
    std::optional<std::int64_t> newest;  // the last row that this bar can read, where some can wait
    if (!ahead && has_late_rows() && finer_timeframe(cursor.timeframe, calling_timeframe())) {
        const auto* const behind = std::lower_bound(rows.begin(), rows.end(), limit,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        const auto last = behind == rows.end() ? end : std::min(end, static_cast<std::size_t>(behind - rows.begin()));
        if (const auto row = last ? known(last - 1) : std::nullopt) newest = row->timestamp;
    }
    const auto waits = [&](std::int64_t stamp) {
        const auto close = newest && stamp >= open ? passed_early_close(stamp) : std::nullopt;
        if (!close || close != passed_early_close(*newest)) return false;
        if (!cursor.lower_array) return waits_for_chart_bar(cursor.aggregator, cursor.timeframe, stamp, open);
        return behind_days_close(cursor.timeframe,
            cursor.aggregator.is_active() ? cursor.aggregator.bucket_open_ms(stamp) : stamp, cursor.chart_open,
            [&](std::int64_t ms) { return array_row_from(cursor.timeframe, ms); });
    };
    const auto left_out = [&](std::int64_t stamp) {
        return request_input_excluded(cursor, stamp) || (ahead && !periods.holds(stamp));
    };
    // The exchange's file can lack the date behind the calling bar. Its rows lie in no bar of that request, and so
    // they keep none open that is asked for in it.
    const auto beside_file = [&](std::int64_t stamp) { return calling->aggregator.leaves_out(stamp); };
    // An array goes by the usual hours. The official bar of the same opening can have rows behind its element,
    // from the place `next` on, as that of a day has whose night lies ahead of a day off that nobody has told.
    const auto goes_on = [&](const Bar& bar, std::size_t next) {
        if (ahead || cursor.period_ == CalendarPeriod::NONE || cursor.aggregator.has_native_periods()) return false;
        // It has the rows of each date that traded, also of one that the hours leave out.
        using Days = internal::TradingCalendarScope;
        const auto& hours = takes_regular_hours(cursor.period_) ? syminfo_.regular_hours : session;
        const auto until = official_bar_until(cursor.timeframe, bar.timestamp);
        for (auto later = known(next); later && later->timestamp < until; later = known(++next)) {
            const auto ms = later->timestamp;
            if (left_out(ms) || beside_file(ms)) continue;
            if (periods.holds(ms) || Days::holds_extra_date(ms, tz, hours, true)) return true;
        }
        return false;
    };
    const auto deliver = [&](const Bar& bar, bool complete, std::optional<std::size_t> next = std::nullopt) {
        // The official prices of a bar that is still forming are not known yet, nor are those of an official
        // bar that goes on.
        const Bar& official = complete || !live ? official_request_bar(cursor.timeframe, bar) : bar;
        publish(next && &official != &bar && goes_on(bar, *next) ? bar : official, complete);
    };

    auto& at = cursor.next_row;
    if (ahead && !live) {
        // A period can hold no row of the date on which the calling bar opens. It opens behind that date then.
        const bool within_date = cursor.period_ != CalendarPeriod::NONE && row_unit() == CalendarPeriod::NONE
            && !calling->aggregator.several_days() && calendar_period_for(calling_timeframe()) < CalendarPeriod::WEEK;
        const auto opens_later = [&](std::int64_t first) {
            return within_date && shown_opening(cursor.period_, periods.shown_from(first))
                > session_covered_instant_ms(start, tz, session);
        };
        while (at < rows.size() && readable(rows[at].timestamp)) {
            if (left_out(rows[at].timestamp)) {
                ++at;
            } else if (!cursor.aggregator.is_active()) {
                const Bar& row = rows[at++];
                deliver(row, true);  // each row is a bar of the request
            } else if (opens_later(rows[at].timestamp)) {
                break;
            } else {
                std::size_t last = at;
                Bar whole = periods.collect(rows, at, last);
                whole.timestamp = periods.label(whole.timestamp);
                const auto end_of_last = close_of(periods.newest_row(rows, last), rows_tf);
                feed_bars_without_rows(cursor, whole.timestamp, publish);
                deliver(whole, at < rows.size() || periods.closes(rows, last, end_of_last));
            }
        }
        // A calling bar ahead of the regular hours shows the last bar before its own day, which can be one
        // without rows.
        feed_bars_without_rows(cursor, start, publish);
        return;
    }

    // Where rows are missing behind the one at `stamp`, the chart bar tells whether the requested bar
    // is over with it (aggregate_request_input). Here that is the calling bar, a shorter or a longer one.
    const auto calling_bar = [&](std::int64_t stamp, std::int64_t next) -> std::optional<CallingBar> {
        if (next - cursor.aggregator.input_seconds() * 1000 <= stamp) return std::nullopt;
        const auto& timeframe = calling_timeframe();
        const auto frame = native_calendar::parse_timeframe(timeframe);
        if (!frame) return std::nullopt;
        // Behind the usual close the hours have no bar for the row, but it lies in this one.
        const auto ends = calling_bar_end();
        return CallingBar{*frame, open <= stamp && ends <= stamp ? inputs_end_at_usual_close(*calling, ends, &rows_tf)
                                                                : close_of(stamp, timeframe)};
    };
    // `over`: the row is complete. The period of one that still forms goes on.
    const auto take = [&](TimeframeAggregator& into, const Bar& row, std::optional<std::int64_t> next, bool over) {
        if (!into.is_active()) {
            deliver(row, over);
            return;
        }
        Bar taken = up_to_early_close(row, rows_tf, into, cursor.timeframe);
        const auto beside = beside_regular_hours(into, taken, rows_tf, cursor.timeframe, -1);
        const auto around = next && !ahead ? calling_bar(row.timestamp, *next) : std::nullopt;
        if (by_chart) {
            // A row of a date that goes on into the next one counts as one of that date.
            taken.timestamp = behind_extra_dates(taken.timestamp, tz, session);
            if (next) next = behind_extra_dates(*next, tz, session);
        }
        auto result = beside ? *beside
            : take_request_input(into, taken, rows_tf, cursor.timeframe, ahead, next, std::nullopt,
                                 !ahead, symbol_calendar_, tz, session, false, nullptr, around ? &*around : nullptr);
        if (result.current_reached_end) result = into.complete_boundary_input(result);
        // A row that opens the next bar lies behind the one that it ends.
        if (result.earlier_completion) deliver(result.earlier_completion->bar, true, at - 1);
        const bool opens = into.first_input_ms() == taken.timestamp;
        const bool opens_next = result.is_complete && result.bar.timestamp != into.current().timestamp;
        const bool own = result.is_complete && opens && !opens_next;
        if (result.is_complete && !own) deliver(result.bar, over || opens_next, opens_next ? at - 1 : at);
        // The exchange's bars without rows have the same places as elsewhere (publish_request_bars).
        if (!ahead && (opens || (beside && !into.has_pending_bucket())))
            feed_bars_without_rows(cursor, row.timestamp, publish);
        if (own) deliver(result.bar, over, at);
    };
    auto row = known(at);
    while (row && at < end && readable(row->timestamp) && !waits(row->timestamp)) {
        const auto following = known(++at);
        if (!left_out(row->timestamp)) {
            std::optional<std::int64_t> next;
            if (following) next = following->timestamp;
            if (cursor.period_ != CalendarPeriod::NONE)
                next = next ? next_request_row(cursor.aggregator, cursor.timeframe, row->timestamp, next)
                            : print_behind(row->timestamp, &cursor.aggregator);
            take(cursor.aggregator, *row, next, true);
        }
        row = following;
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
    // With lookahead the calling bar leaves out a last date that trades beside the regular hours alone. By the
    // clock that one lies in it, and its rows don't keep a longer period open: the first one behind the bar does.
    auto behind = at;
    if (!ahead && row && (at >= end || !readable(row->timestamp)) && takes_regular_hours(cursor.period_)
        && calling_looks_ahead()) {
        const auto until = calling_bar_end();
        while (row && row->timestamp < until) row = known(++behind);
    }
    while (!ahead && row && beside_file(row->timestamp)) row = known(++behind);
    // The last row of a period can be missing. The period is over all the same when a row of
    // a later one has come, or with the calling bar.
    const Bar bar = cursor.aggregator.current();
    // The first week or month of the data has the usual opening, also where the data begin behind it. No bar on file
    // holds that one, but the first row lies in the period.
    const auto inside = std::max(bar.timestamp, cursor.aggregator.first_input_ms());
    bool over = ahead && row && at < end;
    if (!over && !forming && request_delivery_stack_.back().delivery.actual_complete
        && (!row || periods.changes(inside, row->timestamp))) {
        const auto* const own = cursor.aggregator.own_period(bar.timestamp);
        auto close = own ? own->second : close_of(bar.timestamp, cursor.timeframe);
        if (by_chart) close = before_extra_dates(close, tz, session);
        // The last bar of the hours can go on behind their close, and what ends there is over with it.
        over = !is_na(close) && close <= inputs_end_at_usual_close(*calling, calling_bar_end(), &rows_tf)
            && (cursor.period_ == CalendarPeriod::NONE || !print_follows(close, &cursor.aggregator));
    }
    if (over) deliver(cursor.aggregator.complete_pending_bucket().bar, true, at);
    else if (ahead) deliver(bar, false);
}

bool PineStrategyHost::feed_historical_request(PineRuntimeSecurityCursor& cursor,
        const RuntimeContextEvent& event, const PineRuntimeSecurityCursor::Delivery& publish) {
    const auto input = rows_at_openings();
    // Without a row the event is a chart bar that has none (feed_chart_only_bar).
    if (event.has_row && (event.index >= input.size() || input[event.index].timestamp != event.bar.timestamp))
        return false;
    if (native_aggregates_input_bars() && !scheduler_.retains_stream() && is_chart_timeframe(cursor.timeframe)) {
        if (!event.has_row) {
            Bar bar = event.bar;
            bar.timestamp = opening_of_stamp(cursor.timeframe, bar.timestamp);
            publish(bar, true);
            return true;
        }
        // The chart's own bar comes with the first of its inputs (takes_chart_bar). It is
        // the one handed in, or else all of its inputs together. It opens with its session, and
        // the chart's stamp can lie beside that.
        // A row that is stamped at the end of its day lies in the chart bar that holds the last instant of that day.
        // The next one of several days can be named by this very stamp.
        const auto held_at = [&](std::int64_t stamp) {
            return cursor.aggregator.row_stamps() == internal::RowStamps::own_close ? stamp - 1 : stamp;
        };
        const auto hours = NativeExecutionConsumer::bound(*this).script_inputs(held_at(event.bar.timestamp));
        if (!hours || feed_own_periods(cursor, event.bar.timestamp, hours->open_ms, publish)
            || cursor.slot_open == hours->open_ms || cursor.slot_open == hours->eligible_open_ms
            || cursor.slot_open == opening_of_stamp(cursor.timeframe, hours->open_ms)) return true;
        if (const auto* const file = reads_evening(cursor.lookahead_on) ? nullptr : official_bars(cursor.timeframe))
            if (const auto evening = evening_bar(hours->open_ms, *file); evening && !evening->on_file) return true;
        if (waits_beside_file(cursor, event.bar.timestamp, hours->open_ms, hours->next_period_open_ms, publish))
            return true;
        const auto own = own_chart_bar(hours->open_ms);
        Bar bar = own ? *own : event.bar;
        for (auto at = event.index + 1; !own && at < input.size()
                 && held_at(input[at].timestamp) < hours->next_period_open_ms; ++at)
            HistoricalPeriods::merge(bar, input[at]);
        bar.timestamp = opening_of_stamp(cursor.timeframe, hours->open_ms);
        publish(bar, true);
        return true;
    }
    if (!cursor.longer_) cursor.longer_ = longer_than_chart(cursor.timeframe);
    if (cursor.lower_array || !*cursor.longer_) return false;
    if (!cursor.reads_periods_)
        cursor.reads_periods_ = reads_request_periods(cursor.timeframe, cursor.lookahead_on);
    const bool reads_periods = *cursor.reads_periods_;
    const bool by_chart_bars = takes_whole_chart_bars(cursor.timeframe);
    if (!reads_periods && !cursor.lookahead_on && !by_chart_bars
        && (cursor.gaps_on || cursor.heikinashi || scheduler_.retains_stream()
            || historical_tail_enabled() || NativeExecutionConsumer::bound(*this).joins_input())) return false;
    const bool by_feed = cursor.lookahead_on && cuts_chart_bars(cursor.timeframe);
    const auto chart_rows = by_feed ? rows_ahead(cursor.timeframe) : request_chart(cursor.timeframe);
    const auto& bars = chart_rows.rows;

    const auto trading_days = scoped_trading_days(cursor.period_ != CalendarPeriod::NONE);
    // The script reads the chart's days while it asks, and rows of weeks or months show none.
    const detail::RequestedDayPartitionScope by_rows(NativeExecutionConsumer::bound(*this).pump_ambient(),
                                                     days_of_rows(cursor.timeframe), chart_day_partition_.empty());
    std::size_t at = event.index;
    const bool begun = cursor.slot_open != std::numeric_limits<std::int64_t>::min();
    if (reads_periods) {
        // The first input of a chart bar reads all of its periods.
        if (cursor.chart_open != event.bar.timestamp) return true;
        std::optional<std::int64_t> published;
        if (begun) published = cursor.slot_open;
        const auto chart = chart_bar_inputs(cursor.chart_open);
        if (chart)
            read_request_periods(cursor.aggregator, cursor.warned_site_, cursor.timeframe, cursor.lookahead_on,
                cursor.next_row, published, cursor.chart_open, *chart,
                [&](const AggregatedBar& period) { publish(period.bar, period.is_complete); });
        return true;
    }
    // Each input is a bar of the chart, or the first one of a chart bar brings the chart's own
    // bars up to that one. Its stamp can lie behind this input.
    auto opened = cursor.chart_open;
    if (bars.data() != input.data()) {
        if (opened != event.bar.timestamp) return true;
        const auto& run = NativeExecutionConsumer::bound(*this);
        if (by_feed) opened = first_row_ahead(opened);
        else if (const auto chart = run.script_calendar_interval(opened)) {
            opened = std::max(opened, run.chart_open_for(chart->open_ms));
            // The requests can have a later stamp of that bar than the one with which it came.
            const auto place = chart_bar_at(chart_bar_openings(), opened);
            if (place < bars.size()) opened = std::max(opened, bars[place].timestamp);
        }
    }
    if (!cursor.lookahead_on) {
        auto end = at + 1;
        if (by_chart_bars) {
            at = cursor.next_row;
            end = std::max(at, chart_bar_at(bars, opened) + 1);
            cursor.next_row = end;
        }
        auto& kept = cursor.periods_;
        for (; at < end; ++at) {
            if (by_chart_bars && request_input_excluded(cursor, bars[at].timestamp)) continue;
            std::optional<std::int64_t> next;
            if (at + 1 < bars.size()) next = bars[at + 1].timestamp;
            Bar row = up_to_early_close(bars[at], chart_rows.timeframe, cursor.aggregator, cursor.timeframe);
            // Most rows only join the requested bar. The last whole step has said how far that goes.
            // The request's expression can change what the calendar reads.
            kept.under(internal::TradingCalendarScope::mark(symbol_calendar_));
            if (kept.excluded.holds(row.timestamp)) continue;
            if (next && *next > row.timestamp && cursor.aggregator.merges(kept.merges, *next)) {
                if (kept.merges.counted) cursor.aggregator.count_bars(1);
                else cursor.aggregator.merge(row);
                continue;
            }
            kept.merges = {};
            // An early or a late bar is in no day, week or month of a chart within the day.
            if (cursor.period_ != CalendarPeriod::NONE)
                next = next_request_row(cursor.aggregator, cursor.timeframe, bars[at].timestamp, next);
            std::optional<std::int64_t> previous_input;
            if (at) previous_input = bars[at - 1].timestamp;
            const auto beside = beside_regular_hours(cursor.aggregator, row, chart_rows.timeframe,
                                                     cursor.timeframe, cursor.warned_site_, previous_input);
            auto result = beside ? *beside
                : take_request_input(cursor.aggregator, row, chart_rows.timeframe, cursor.timeframe,
                    false, next, std::nullopt, true, symbol_calendar_, cursor.timezone, cursor.session, false, &kept);
            kept.merges = within_regular_hours(result.merges, cursor.period_, bars[at].timestamp,
                                               chart_rows.timeframe);
            if (beside && !result.sub_bar_count)
                leave_out_beside(kept, bars[at].timestamp, chart_rows.timeframe, cursor.timezone, cursor.session);
            if (cursor.warned_site_ >= 0)
                NativeExecutionConsumer::bound(*this).note_late_end(*this, cursor.warned_site_, cursor.timeframe,
                    cursor.aggregator, result, bars[at].timestamp, previous_input);
            if (result.current_reached_end)
                result = cursor.aggregator.complete_boundary_input(result);
            publish_request_bars(cursor, result, row.timestamp, publish);
        }
        return true;
    }

    // A chart bar reads the period that holds its opening row to the period's end. The row that
    // comes mostly is the one that opened the chart bar.
    auto opening = event.has_row && bars.data() == input.data() && opened == event.bar.timestamp
        ? at : chart_bar_at(bars, opened);
    if (!event.has_row || bars.data() != input.data()) at = opening;
    if (at >= bars.size()) return true;
    // A forming last chart bar counts for itself alone. The chart bars before it don't know its rows.
    const PineScheduler::InputView known(bars.data(), known_ahead(bars, by_feed));
    const bool tail = known.size() < bars.size();
    const bool regular = takes_regular_hours(cursor.period_);
    // An earlier chart bar has read the same period.
    if (begun && cursor.next_row > opening && at < known.size()) {
        // One ahead of the regular hours shows the last bar before its own day, which can be one without rows.
        if (regular) feed_bars_without_rows(cursor, opened, publish);
        return true;
    }
    const HistoricalPeriods periods(cursor.aggregator, cursor.seconds_, cursor.period_, cursor.requested_,
        script_tf_, chart_rows.timeframe, symbol_calendar_, cursor.timezone, cursor.session,
        *this, late_request_rows(cursor.aggregator, cursor.timeframe, true),
        !is_chart_timeframe(chart_rows.timeframe), regular, dates_go_on());
    // A late chart bar can be the first one that opens behind the regular opening of its day.
    const bool held = periods.holds(bars[at].timestamp);
    if (!held && !(regular && begun)) {
        if (regular) leave_out_beside(cursor.periods_, bars[at].timestamp, chart_rows.timeframe,
                                      cursor.timezone, cursor.session);
        return true;
    }
    const auto last_open = last_period_open(cursor.timeframe, cursor.chart_open);
    const auto opens_later = [&](std::size_t row) {
        return last_open && shown_opening(cursor.period_, periods.shown_from(bars[row].timestamp)) > *last_open;
    };
    if (held && at >= known.size()) {
        auto first = at;
        while (first && (!periods.holds(bars[first - 1].timestamp)
                         || !periods.changes(bars[first - 1].timestamp, bars[at].timestamp))) --first;
        while (!periods.holds(bars[first].timestamp)) ++first;
        if (opening < first || opens_later(first)) return true;  // The chart bar opened in the period before.
        std::size_t last;
        Bar forming = periods.collect(bars, first, last);
        forming.timestamp = periods.label(forming.timestamp);
        feed_bars_without_rows(cursor, forming.timestamp, publish);
        publish(forming, false);
        return true;
    }
    if (!begun) {
        // The run's first period can open inside a chart bar, as a later one can. It is read from the
        // next one on.
        const bool opens_inside = !last_open && opening < at
            && periods.changes(bars[opening].timestamp, bars[at].timestamp);
        cursor.next_row = opening = at;
        if (opens_inside) {
            cursor.slot_open = opened;
            return true;
        }
        // It can have begun in the chart bar before. The rows of a second feed bring no event of their own.
        if (by_feed) {
            auto& first = cursor.next_row;
            while (first && !periods.changes(bars[first - 1].timestamp, bars[at].timestamp)) --first;
            while (!periods.holds(bars[first].timestamp)) ++first;
        }
    }
    while (cursor.next_row <= opening && cursor.next_row < known.size()) {
        if (opens_later(cursor.next_row)) {
            // The chart bar opened in the period before and has no row of it. The run can have none either.
            if (!begun) cursor.slot_open = *last_open;
            else feed_bars_without_rows(cursor, opened, publish);
            break;
        }
        std::size_t last;
        Bar whole = periods.collect(known, cursor.next_row, last);
        whole.timestamp = periods.label(whole.timestamp);
        const auto end = bars[last].timestamp;
        const bool complete = cursor.next_row < known.size()
            || (tail && (regular || periods.holds(bars[known.size()].timestamp))
                ? periods.changes(end, bars[known.size()].timestamp)
                : periods.closes(known, last, request_row_end(chart_rows,
                                                              periods.instant(periods.newest_row(known, last)))));
        feed_bars_without_rows(cursor, whole.timestamp, publish);
        publish(whole, complete);
    }
    return true;
}

bool PineStrategyHost::reads_feed_beside_chart(const std::string& timeframe, bool lookahead) const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    return !foreign_context_ && aux_security_feed_enabled()
        && (finer_timeframe(timeframe, script_tf_) || (!lookahead && cuts_chart_bars(timeframe)));
#else
    (void)timeframe; (void)lookahead;
    return false;
#endif
}

bool PineStrategyHost::reads_finer_feed(const std::string& timeframe) const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (!aux_security_finer_feed_enabled() || !aux_security_feed_enabled()
        || !finer_timeframe(timeframe, security_input_tf_)) return false;
    const int requested = request_clock_seconds(timeframe);
    return requested > 0 && requested % aux_security_finer_feed_->seconds() == 0;
#else
    (void)timeframe;
    return false;
#endif
}

const std::string& PineStrategyHost::rows_beside_chart(const std::string& timeframe) const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (reads_finer_feed(timeframe)) return aux_security_finer_feed_->timeframe();
#else
    (void)timeframe;
#endif
    return security_input_tf_;
}

bool PineStrategyHost::feed_rows_beside_chart(PineRuntimeSecurityCursor& cursor, std::uint64_t chart_index,
        const PineRuntimeSecurityCursor::Delivery& publish, bool waited) {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (chart_index >= aux_security_chart_begin_.size()) return false;
    const auto chart = request_chart().rows;
    const auto chart_open = chart[chart_index].timestamp;
    const bool by_second = reads_finer_feed(cursor.timeframe);
    const auto& feed = by_second ? aux_security_finer_feed_->rows() : aux_security_bars_;
    const auto& rows_tf = by_second ? aux_security_finer_feed_->timeframe() : security_input_tf_;
    // In the first feed both are the greatest number where the chart bar has no finer row.
    std::size_t at = 0, end = 0;
    if (by_second) {
        aux_security_finer_feed_->slice(chart_index, at, end);
    } else {
        at = aux_security_chart_begin_[chart_index];
        end = aux_security_chart_end_[chart_index];
    }
    const bool has_rows = at < end;
    // In a longer request a chart bar without such rows stands for itself (feed_chart_bar_without_rows).
    const auto stands_alone = [&](std::size_t place) {
        return place < chart.size() && place < aux_security_chart_begin_.size()
            && aux_security_chart_begin_[place] >= aux_security_bars_.size()
            && !cursor.lower_array && !finer_timeframe(cursor.timeframe, script_tf_);
    };
    const bool alone = !waited && stands_alone(chart_index);
    const auto slice_end = end;
    auto waiting = end;
    if (!cursor.lookahead_on) {
        while (waiting > at && waits_for_chart_bar(cursor, feed.timestamp(waiting - 1), chart_open)) --waiting;
    } else if (has_rows && !cursor.lower_array) {
        const auto first_ms = feed.timestamp(at);
        const auto opened = by_second ? chart_open_beside_feed(chart_open, first_ms, rows_tf)
                                      : aux_security_first_row_ms(chart_open, first_ms);
        const auto waits = [&](std::size_t row) {
            return waits_behind_first_bar(cursor, feed.timestamp(row), first_ms, opened);
        };
        for (waiting = at; waiting < end && !waits(waiting);) ++waiting;
    }
    if (waited && waiting == end) return false;
    (waited ? at : end) = waiting;
    // A day, a week or a month that ends with the chart bar is over with its last row there, as for the other
    // requests, also where later ones of it are missing.
    const auto close = !cursor.lookahead_on && cursor.period_ != CalendarPeriod::NONE
        ? aux_security_close_ms(chart_open) : std::nullopt;
    // The script reads the chart's days while it asks, and rows of weeks or months show none.
    const detail::RequestedDayPartitionScope by_rows(NativeExecutionConsumer::bound(*this).pump_ambient(),
                                                     days_of_rows(cursor.timeframe), chart_day_partition_.empty());
    auto& kept = cursor.periods_;
    if (alone && !request_input_excluded(cursor.timeframe, chart_open, &cursor.aggregator, cursor.lookahead_on,
                                         cursor.begun())) {
        std::optional<std::int64_t> next;
        if (chart_index + 1 < chart.size()) next = chart[chart_index + 1].timestamp;
        kept.merges = {};
        const auto result = take_request_input(cursor.aggregator, chart[chart_index], security_input_tf_,
            cursor.timeframe, cursor.lookahead_on, next, close, true, symbol_calendar_, cursor.timezone,
            cursor.session, false, &kept);
        publish_request_bars(cursor, result, chart_open, publish);
    }
    const auto known = has_rows ? known_feed_rows(feed, chart_index, slice_end) : feed.size();
    bool looked = false;  // the request's expression can change what the calendar reads
    while (at < end) {
        const Bar row = feed[at++];
        if (request_input_excluded(cursor.timeframe, row.timestamp, &cursor.aggregator, cursor.lookahead_on,
                                   cursor.begun())) continue;
        std::optional<std::int64_t> next;
        if (at == slice_end && stands_alone(chart_index + 1)) next = chart[chart_index + 1].timestamp;
        else if (at < known) next = feed.timestamp(at);
        if (!std::exchange(looked, true)) kept.under(internal::TradingCalendarScope::mark(symbol_calendar_));
        // Most rows only join the requested bar. The last whole step has said how far that goes.
        if (next && *next > row.timestamp && cursor.aggregator.merges(kept.merges, *next)) {
            cursor.aggregator.merge(row);
            continue;
        }
        kept.merges = {};
        const auto result = take_request_input(cursor.aggregator, row, rows_tf,
            cursor.timeframe, cursor.lookahead_on, next, close, true, symbol_calendar_, cursor.timezone,
            cursor.session, false, &kept);
        kept.merges = result.merges;
        if (!cursor.lookahead_on && cursor.warned_site_ >= 0) {
            const auto trading_days = scoped_trading_days();
            NativeExecutionConsumer::bound(*this).note_late_end(*this, cursor.warned_site_, cursor.timeframe,
                cursor.aggregator, result, row.timestamp);
        }
        publish_request_bars(cursor, result, row.timestamp, publish);
        if (result.earlier_completion || result.is_complete || cursor.aggregator.first_input_ms() == row.timestamp)
            looked = false;
    }
    if (waited) {
        // Of an array the last bar has no other turn.
        if (cursor.lower_array && cursor.aggregator.has_pending_bucket())
            publish(cursor.aggregator.complete_pending_bucket().bar, true);
    } else if (request_bar_ended(cursor.aggregator, cursor.timeframe, chart_open,
                                 cursor.lower_array && at == known)) {
        // A requested bar can be over by the chart bar's end without its last row. With the last row of the
        // data so can a day, a week or a month of an array: no later row tells that it is over.
        publish(cursor.aggregator.complete_pending_bucket().bar, true);
    } else if (cursor.lookahead_on && cursor.aggregator.has_pending_bucket()) {
        // With lookahead one that goes on behind that end shows as far as it has come.
        const auto newest = has_rows ? feed.timestamp(slice_end - 1) : chart_open;
        const auto whole = whole_bar_ahead(cursor.aggregator, cursor.timeframe, newest);
        publish(whole.value_or(cursor.aggregator.current()), false);
    }
    return waited || has_rows || alone;
#else
    (void)cursor; (void)chart_index; (void)publish; (void)waited;
    return false;
#endif
}

PineScheduler::InputView PineStrategyHost::chart_bar_rows() const {
    auto* const held = detail::timeframe_change_state(*this);
    if (held && !std::exchange(held->knows_chart_rows, true))
        held->chart_rows = join_chart_bars(held->chart_openings);
    if (held && !held->chart_rows.empty()) return {held->chart_rows.data(), held->chart_rows.size()};
    return {chart_bars_.data(), chart_bars_.size()};
}

PineScheduler::InputView PineStrategyHost::chart_bar_openings() const {
    const auto rows = chart_bar_rows();
    const auto* const held = detail::timeframe_change_state(*this);
    if (held && !held->chart_openings.empty()) return {held->chart_openings.data(), held->chart_openings.size()};
    return rows;
}

std::int64_t PineStrategyHost::place_chart_bars(std::vector<Bar>& rows, std::vector<Bar>& openings) const {
    const auto& run = NativeExecutionConsumer::bound(*this);
    const auto input = rows_at_openings();
    const auto slot_of = [&](const Bar& row) { return run.input_calendar_interval(row.timestamp); };
    auto last = std::numeric_limits<std::int64_t>::min();
    for (std::size_t i = 0; i < chart_bars_.size(); ++i) {
        const auto stamp = chart_bars_.timestamp(i);
        const auto inside = [&] {
            const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
            const NativeDayPartitionScope by_hours(nullptr);
            return session_covered_instant_ms(stamp, syminfo_.timezone, syminfo_.session);
        }();
        const auto held = run.script_calendar_interval(inside);
        // The run opens one there, and it came in so.
        if (held && run.chart_open_for(held->open_ms) == stamp && given_chart_bars_.timestamp(i) == stamp) continue;
        // The first day that isn't over by then has to be the first one of its week or month. A stamp in the pause
        // ahead of the opening, such as midnight, counts with it.
        const auto* day = std::partition_point(input.begin(), input.end(), [&](const Bar& row) {
            const auto slot = slot_of(row);
            return slot && slot->next_period_open_ms <= inside;
        });
        const auto chart_of = [&](const Bar* row) {
            const auto slot = row != input.end() ? slot_of(*row) : std::nullopt;
            return slot ? run.script_inputs(slot->open_ms) : std::nullopt;
        };
        // One that opened with the night in front of a day off goes on behind that date, where the hours have ended it.
        // No later day has opened by then.
        if (held && day != input.begin() && (day == input.end() || day->timestamp > inside)) {
            const auto its = chart_of(day - 1);
            const auto ahead = day - 1 != input.begin() ? slot_of(day[-2]) : std::nullopt;
            if (its && run.chart_open_for(its->open_ms) == run.chart_open_for(held->open_ms)
                && (!ahead || ahead->open_ms < its->open_ms)) --day;
        }
        const auto slot = day != input.end() ? slot_of(*day) : std::nullopt;
        const auto chart = chart_of(day);
        if (!chart) continue;
        const auto before = day != input.begin() ? slot_of(day[-1]) : std::nullopt;
        const auto opens = run.chart_open_for(chart->open_ms);
        if (!(before ? before->open_ms < chart->open_ms : slot->open_ms <= inside)
            || (i && chart_bars_.timestamp(i - 1) >= opens)
            || (i + 1 < chart_bars_.size() && chart_bars_.timestamp(i + 1) <= opens)) continue;
        if (rows.empty()) rows.assign(chart_bars_.data(), chart_bars_.data() + chart_bars_.size());
        rows[i].timestamp = shown_chart_open(chart->open_ms, row_unit() < CalendarPeriod::WEEK ? day->timestamp
            : first_listed_opening(symbol_calendar_, day->timestamp, chart->next_period_open_ms));
        if (openings.empty() && rows[i].timestamp != opens) openings = rows;
        if (!openings.empty()) openings[i].timestamp = opens;
        last = opens;
    }
    return last;
}

std::vector<Bar> PineStrategyHost::join_chart_bars(std::vector<Bar>& openings) const {
    constexpr auto none = std::numeric_limits<std::int64_t>::min();
    std::vector<Bar> rows;
    const auto& run = NativeExecutionConsumer::bound(*this);
    const auto input = rows_at_openings();
    // Beside a second feed the bars that were handed in are the chart's, also one without any input.
    const bool cuts = cuts_requests_by_chart_bars();
    const bool of_days = cuts && row_unit() != CalendarPeriod::NONE;
    auto given = cuts && !chart_bars_.empty() ? chart_bars_.timestamp(chart_bars_.size() - 1) : none;
    if (of_days && calendar_period_for(script_tf_) >= CalendarPeriod::WEEK)
        given = std::max(given, place_chart_bars(rows, openings));
    if (!cuts) rows.reserve(input.size() + run.chart_only_bars());
    auto alone = cuts ? std::nullopt : run.chart_only_after(none);
    auto at = static_cast<std::size_t>(std::lower_bound(input.begin(), input.end(), given,
        [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; }) - input.begin());
    // The run puts a row of a day or longer where its own slot opens.
    const auto placed = [&](std::int64_t stamp) {
        const auto slot = of_days ? run.input_calendar_interval(stamp) : std::nullopt;
        return slot ? slot->open_ms : stamp;
    };
    while (at < input.size() || alone) {
        if (alone && (at == input.size() || *alone < input[at].timestamp)) {
            rows.push_back(chart_only_bar(*alone));
            alone = run.chart_only_after(*alone);
            continue;
        }
        Bar bar = input[at++];
        const auto first_row_ms = bar.timestamp;
        const auto chart = run.script_inputs(placed(first_row_ms));
        if (!chart) continue;
        for (; at < input.size() && placed(input[at].timestamp) < chart->next_period_open_ms; ++at)
            HistoricalPeriods::merge(bar, input[at]);
        if (const auto own = cuts ? std::nullopt : own_chart_bar(chart->open_ms)) bar = *own;
        bar.timestamp = run.chart_open_for(chart->open_ms);
        if (cuts) {
            // What the feed has ahead of the first chart bar is its history there (feed_aux_history).
            const auto opens = bar.timestamp;
            if (opens <= given || !run.has_chart_bar(chart->open_ms)) continue;
            if (rows.empty()) rows.assign(chart_bars_.data(), chart_bars_.data() + chart_bars_.size());
            bar.timestamp = shown_chart_open(chart->open_ms, row_unit() < CalendarPeriod::WEEK ? first_row_ms
                : first_listed_opening(symbol_calendar_, first_row_ms, chart->next_period_open_ms));
            if (openings.empty() && bar.timestamp != opens) openings = rows;
            if (!openings.empty() || bar.timestamp != opens) {
                openings.push_back(bar);
                openings.back().timestamp = opens;
            }
        }
        rows.push_back(bar);
    }
    return rows;
}

Bar PineStrategyHost::chart_only_bar(std::int64_t open) const {
    // A range can play it later than its stamp.
    Bar bar = chart_bars_[chart_bars_.lower_bound_time(open + 1) - 1];
    bar.timestamp = open;
    return bar;
}

void PineStrategyHost::feed_chart_bar_rows() {
    const auto open = scheduler_.current_script_bar()->timestamp;
    std::optional<std::int64_t> last;
    for (auto& state : security_eval_states_) {
        if (!request_inputs(state).by_chart_bars) continue;
        if (!last) last = std::max(open, NativeExecutionConsumer::bound(*this).chart_open_for(open));
        const auto rows = chart_bar_rows();
        for (;;) {
            auto& at = request_inputs(state).next_chart_bar;
            if (at >= rows.size() || rows[at].timestamp > *last) break;
            const Bar row = up_to_early_close(rows[at++], script_tf_, state.aggregator, state.tf);
            std::optional<std::int64_t> next;
            if (at < rows.size()) next = rows[at].timestamp;
            begin_request_chart_bar(state, row.timestamp);
            pine_feed_security_eval_state(state, row, true, next);
        }
    }
}

void PineStrategyHost::feed_chart_only_bar(PineRuntimeSecurityCursor& cursor, std::int64_t open,
        const std::function<void()>& begin_chart, const PineRuntimeSecurityCursor::Delivery& publish) {
    cursor.chart_open = cursor.prior_input = open;
    cursor.sub_bar_index = 0;
    begin_chart();
    if (cursor.no_loaded_bars) return;
    const auto& timeframe = cursor.timeframe;
    if (reads_feed_beside_chart(timeframe, cursor.lookahead_on)) {
        feed_rows_beside_chart(cursor, chart_bars_.lower_bound_time(open + 1) - 1, publish, false);
        return;
    }
    const Bar bar = chart_only_bar(open);
    if (feed_historical_request(cursor, {bar, 0, 0, false}, publish)) return;
    const auto trading_days = scoped_trading_days();
    if (finer_timeframe(timeframe, script_tf_)) {
        // A finer request has no bar here. One that the rows before have left open can be over by now.
        // With lookahead it has been shown.
        if (!cursor.lookahead_on && request_bar_ended(cursor.aggregator, timeframe, open))
            publish(cursor.aggregator.complete_pending_partial().bar, true);
        return;
    }
    // A longer bar that the run's inputs fill, such as a month on a chart of weeks.
    if (request_input_excluded(timeframe, open, &cursor.aggregator, cursor.lookahead_on, cursor.begun())) return;
    const auto after = pine_time_offset(open, -1, "", "", "", 0, false);
    const auto result = take_request_input(cursor.aggregator, bar, script_tf_, timeframe, cursor.lookahead_on,
        is_na(after) ? std::nullopt : std::optional<std::int64_t>(after), chart_bar_end(open), true,
        symbol_calendar_, cursor.timezone, cursor.session);
    publish_request_bars(cursor, result, bar.timestamp, publish);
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
        pine.chart_row_ms = std::numeric_limits<std::int64_t>::min();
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
        // Beside a second feed the chart's bars cut that feed, and a longer request takes its rows.
        else if (!pine.lower_tf_array_requested && !cuts_requests_by_chart_bars() && takes_whole_chart_bars(state.tf)) {
            request_inputs(state).by_chart_bars = true;
            state.evaluator_input_tf = script_tf_;
        }
        if (pine.lower_tf_array_requested && !pine.lower_tf_use_input) continue;
        if (internal::joins_rows(state.tf, state.evaluator_input_tf))
            state.aggregator = TimeframeAggregator(
                state.tf, state.evaluator_input_tf, syminfo_.timezone, syminfo_.session,
                native_calendar::as_written);
        state.aggregator.set_week_count(internal::WeekCount::each_year);
        apply_request_calendar(state.aggregator);
    }
}

std::optional<Bar> PineStrategyHost::whole_bar_ahead(
        const TimeframeAggregator& aggregator, const std::string& timeframe, std::int64_t newest_ms) const {
    if (aggregator.calendar_period() != CalendarPeriod::DAY || calendar_period_for(script_tf_) < CalendarPeriod::WEEK
        || foreign_context_ || scheduler_.retains_stream() || !aggregator.has_pending_bucket()) return std::nullopt;
    const auto feed = rows_beside_file();
    const auto rows = rows_in_chart();
    const PineScheduler::InputView known(rows.data(), known_ahead(rows, scheduler_uses_aux_security_feed()));
    if (known.empty() || known.back().timestamp <= newest_ms) return std::nullopt;
    // The request has read each row at the moment that its stamp stands for, as a day in its own session.
    const auto first = aggregator.first_input_ms();
    const RowPeriods own(*this, aggregator, timeframe, feed.timeframe, first);
    const auto* const row = std::lower_bound(known.begin(), known.end(), first,
        [&own](const Bar& bar, std::int64_t ms) { return own.periods.instant(bar.timestamp) < ms; });
    if (row == known.end() || own.periods.instant(row->timestamp) != first) return std::nullopt;
    auto at = static_cast<std::size_t>(row - known.begin()), last = at;
    Bar whole = own.periods.collect(known, at, last);
    whole.timestamp = aggregator.current().timestamp;
    return whole;
}

void PineStrategyHost::prepare_historical_security_lookahead_projections() {
    if (auto* const run = detail::timeframe_change_state(*this)) run->rows_ahead.reset();
    clear_historical_security_lookahead_projections();
    const auto chart = request_chart().rows;
    if (chart.empty()) return;

    const auto trading_days = scoped_trading_days();
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        if (!pine.lookahead_on || pine.lower_tf_requested || pine.lower_tf_use_input
            || !longer_than_chart(state.tf)) continue;

        // A chart bar can hold the end of one fixed period and the start of the
        // next. read_request_periods reads the rows of such a period one by one.
        if (reads_request_periods(state.tf, true)) continue;

        // The days are those of a request without lookahead. Where the bars that it reads tell them, a night
        // counts for the next day part that has a bar.
        const detail::RequestedDayPartitionScope chart_days(
            NativeExecutionConsumer::bound(*this).pump_ambient(), days_of_rows(state.tf),
            chart_dates_requests(trading_days, chart.front().timestamp));
        // An evaluation installs a day partition of its own, and the host can
        // change its feeds during the run. Every period is cut on these two.
        auto& held = pine.historical_projections;
        held.active_days = active_native_day_partition();
        held.daily_feed = has_native_daily_feed() ? &chart_day_partition_ : nullptr;
        held.confirmed = known_ahead(rows_ahead(state.tf).rows, cuts_chart_bars(state.tf));
        read_projected_periods(state, pine, true);
    }
}

// Read periods until the present one and the next are held. `start` first
// looks for the input that opens the run's first period.
void PineStrategyHost::read_projected_periods(
        SecurityEvalState& state, PineSecurityEvalState& pine, bool start) {
    auto& held = pine.historical_projections;
    const auto chart = rows_ahead(state.tf);
    const auto& input = chart.rows;
    auto& at = held.next_input;
    if (held.size() > 1 || at >= input.size()) return;

    [[maybe_unused]] const bool chart_bars = !cuts_chart_bars(state.tf);
    const auto child_instant_ms = [&](std::size_t child) -> std::int64_t {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        if (chart_bars && aux_security_feed_enabled() && child < aux_security_chart_begin_.size()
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
    // A day, a week or a month asks for each bar of the chart whether its hours hold it. Only the
    // openings tell of a later bar that its day began with trading on a day off.
    const auto* const openings = early_openings(period != CalendarPeriod::NONE);
    const internal::TradingCalendarScope trading_days(held.daily_feed, &symbol_calendar_, &dated_symbol(openings),
                                                      openings, nullptr, &print_at, this, nullptr,
                                                      &PineScheduler::row_before,
                                                      script_tf_seconds_ < 0 || script_tf_seconds_ >= kSecPerDay,
                                                      days_of_weeks());
    const native_calendar::CalendarUse use(chart_clock_.symbol, syminfo_.session, syminfo_.timezone);
    const auto requested = native_calendar::parse_timeframe(state.tf);
    const bool regular = takes_regular_hours(period);
    const HistoricalPeriods periods(state.aggregator, internal::tf_to_clock_seconds(state.tf), period,
        requested, script_tf_, chart.timeframe, symbol_calendar_, syminfo_.timezone, syminfo_.session,
        *this, late_request_rows(state.aggregator, state.tf, true), !is_chart_timeframe(chart.timeframe), regular,
        dates_go_on());
    // Where the period begins whose first row this is: with that row, or with the regular hours, if the
    // run or the stamps of the exchange's bars tell these.
    const auto begins = [&](std::size_t row) {
        const auto first = input[row].timestamp;
        if (regular) return shown_opening(period, periods.shown_from(first));
        const auto shown = native_security_feeds_.empty()
            ? std::nullopt : shown_by_stamp(period, periods.shown_from(first));
        return shown ? *shown : child_instant_ms(row);
    };
    const PineScheduler::InputView confirmed(input.data(), held.confirmed);
    const bool forming_tail = confirmed.size() < input.size();
    // The first row of a forming last chart bar that the request can hold.
    auto forming = confirmed.size();
    while (forming + 1 < input.size() && !periods.holds(input[forming].timestamp)) ++forming;
    if (start) {
        internal::BarGrid excluded;
        while (at < input.size()
               && (!periods.holds(input[at].timestamp)
                   || request_input_excluded(state, child_instant_ms(at), excluded))) {
            ++at;
        }
        if (at == input.size()) return;
        historical_security_lookahead_projection_active_ = true;
        held.first_child_ms = begins(at);
        held.holds_tail = forming_tail && periods.holds(input[forming].timestamp);
        held.reads_tail = held.holds_tail && !request_input_excluded(state, child_instant_ms(forming));
    }

    const auto publish_group = [&](std::int64_t first_child_ms, const Bar& aggregate, bool complete) {
        Bar projected = aggregate;
        projected.timestamp = periods.label(aggregate.timestamp);
        // The exchange can have bars between them in which the run has no row.
        if (!held.empty())
            for (const Bar& bar : bars_without_rows(state.aggregator, state.tf, held.back().bar.timestamp,
                                                    projected.timestamp))
                held.push_back(HistoricalSecurityProjection{bar, shown_opening(period, bar.timestamp), true});
        held.push_back(HistoricalSecurityProjection{projected, first_child_ms, complete});
    };

    while (held.size() < 2 && at < input.size()) {
        Bar tail = forming_tail ? input[forming] : Bar{};
        if (held.holds_tail) {
            auto behind = forming, last = forming;
            tail = periods.collect(input, behind, last);
        }
        auto first = forming;  // of the tail's period
        if (at < confirmed.size()) {
            const auto begin = at;
            std::size_t last;
            Bar aggregate = periods.collect(confirmed, at, last);
            const auto end = confirmed[last].timestamp;
            const bool continues = held.holds_tail && at == confirmed.size()
                && !periods.changes(end, tail.timestamp);
            const bool complete = at < confirmed.size()
                || (held.holds_tail ? !continues
                    : regular && forming_tail ? periods.changes(end, tail.timestamp)
                    : periods.closes(confirmed, last,
                                     request_row_end(chart, periods.instant(periods.newest_row(confirmed, last)))));
            publish_group(begins(begin), aggregate, complete);
            if (continues) {
                periods.merge(aggregate, tail);
                tail = aggregate;
                first = begin;
            }
        }
        // The request's first row can be a later one of the forming bar.
        if (at >= confirmed.size()) {
            if (held.reads_tail) publish_group(std::max(child_instant_ms(forming), begins(first)), tail, false);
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
