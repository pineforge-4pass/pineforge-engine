#pragma once

// TradingView's N-day request bars ("2D", "3D", ...) as a generated period
// partition of bounded memory.
//
// Count scheduled trading dates from the first such date of each year,
// excluding listed holidays. Dates 1, 1 + N, 1 + 2N, ... open periods.
// A session belongs to its trading date even when it opens the night before.
// Use the hours in force on that date. Without declared days, ordinary
// hours count Monday through Friday. Any other date with bars in the hours
// counts too, except beside declared days of hours with a night apart from the
// day, where it goes on into the next one if that isn't off. A continuous
// midnight grid counts every day. A break within the day does not change a
// declared day mask.
// A daily bar that is stamped when its day has ended counts for the next date.
// It shows trading on its own one alone: Friday's makes no Saturday count.
// A date that trades behind its hours alone, such as the evening of a holiday,
// is none of several days, listed as off or not. Where its bars count, they are
// of the next one that trades. A list of all trading days can name it as a date.
// The date with which the bars begin counts all the same, unless the run was told
// that it is off: the bars don't tell what traded before its evening.
//
// Where the bars end the days, count the feeds' dates in their range, but none
// that has only a night apart from its day: that one opens the next date with
// bars by day. If the feeds begin with such a night, their range begins with the
// date that the hours have for it. Where a list or the hours do, a scheduled date
// needs no bar. A list of all trading days counts from its first day to its last
// one, in one count with the hours before it and behind it. A date with hours of
// its own trades by the run's word: it counts everywhere, with a bar or without.
// The first period is the one of the first held date. Bars outside the hours
// hold no date. Where the feeds begin with one, the periods begin with the last
// one of the year before.
// A held daily bar supplies its own timestamp, but not for a script's time(), which shows
// the opening of the session that the bar stands for. Intraday and unheld dates
// use the session stamp. Planning proves the periods through the year after
// the last held date. The source goes on after it, as a live run does, up to
// the calendar's last year.
//
// The bounded form. The periods are never stored. On ordered feeds a
// generator walks the feeds once, in time order, turning the sessions it
// meets into period opens one at a time: the days of a year are scanned in
// order, their held sessions are merged as they come, and only the running
// count of the year, the position in each feed and the day being scanned are
// kept. A source answers "which period holds this instant" from the last
// kMultiDayWindow - 1 opens the generator produced and the one it produced
// ahead; an instant before those restarts the generator from the first bar,
// and an instant after them advances it. Whatever the order of the questions
// the answers are the same, and for the questions a run asks -- the current
// period, the next input bar's, the previous one's -- they come from the
// buffer. The memory held is the same for a month of days and for forty years
// of them; ordered planning (make_multi_day_period_source) walks the feeds
// twice with the same few words of state, where the table it replaces held
// a node per held session day while it was built.
//
// The feeds are strictly increasing in time (the host refuses others), and as
// a rule so are the dates of their sessions, beside a clock change too. When
// the bounded merge meets a date that goes back all the same, planning
// instead rescans both feeds for each calendar year's held dates.
// Only one year's date slots are retained, in kUnorderedRescanDays entries;
// all resolutions are visited, chart first, keeping each date's first stamp.
// Even a regression larger than the window is exact: the window limits
// retained dates, not how far back a rescan looks. The source reads the
// feeds' bars until the run that planned it is over; the aggregator it is
// installed in is rebuilt at the next run's prepare.
//
// Equivalence. The buffered form answers exactly what the stored table did;
// tests/test_multi_day_periods_bounded.cpp keeps that table's builder as the
// reference and compares the two bar for bar. The table was built at prepare,
// before the run's bar loop installs the chart's native day partition, so the
// session calendar it read was the nominal one; the generator reads the
// partition-free calendar too (NativeDayPartitionScope), however late in the
// run it is asked.

#include <pineforge/bar.hpp>
#include "../native_calendar_memo.hpp"
#include "../session_grid_policy.hpp"
#include "../timezone.hpp"
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge::source {

/// The most period opens a multi-day period source holds at once: the recent
/// ones it answers short questions from, and the next one ahead.
inline constexpr std::size_t kMultiDayWindow = 16;

/// Bounds the fallback's retained trading-date slots to one calendar year,
/// including a leap year; N-day counting restarts each year. No bound is
/// assumed on how far a date goes back: full-feed rescans remain exact even
/// beyond this window, replacing the slots rather than accumulating years.
inline constexpr std::size_t kUnorderedRescanDays = 366;

namespace multi_day_detail {
class LiveDays;
}

/// What a run holds of the symbol the N-day request reads.
struct MultiDayFeeds {
    int days = 0;                    ///< N of the request, at least 2 (see single_dates)
    const Bar* chart = nullptr;      ///< the chart's bars, strictly increasing
    int n_chart = 0;
    bool daily_chart = false;        ///< a chart bar's own open dates its session day
    std::optional<internal::RowStamps> stamps;  ///< where the daily bars are stamped, if the run has found it out
    /// The date of a daily bar opens with the session that the bar's stamp stands for, as time()
    /// shows it, and not with the stamp. The requests cut their bars at the stamps.
    bool session_opens = false;
    ::pineforge::detail::FeedTimes aux;  ///< strictly increasing auxiliary timestamps
    std::size_t n_aux = 0;
    /// The auxiliary rows are days that end at their stamps, beside hours within one date: a share's lie outside of
    /// the hours at 16:00, and the last moment of each one tells its date.
    bool aux_days_end = false;
    /// The auxiliary rows are single days. A stamp outside of the hours, as at midnight, stands for a date there, too.
    bool aux_days = false;
    std::string tz;                  ///< the symbol's timezone
    std::string session;             ///< the symbol's session
    bool exchange_calendar = false;  ///< the held sessions are the trading dates
    bool single_dates = false;       ///< with days = 1: every trading date is a period
    /// A chart looks for each daily bar on the day that holds its stamp. One at the close of a day counts for
    /// the next date, so the periods begin with the one that holds the first bar's own day. On the list of all
    /// trading days that can be one which the hours file under the next date, such as a Saturday.
    bool from_own_day = false;
    /// The run was told that the date with which the bars begin is off (begin_on_one_of). If it trades in its evening
    /// alone, the list has lost it by now (TradingCalendarScope::drop_traded_evenings).
    bool begins_on_day_off = false;
    /// The daily bars of the exchange, or else of the chart, can say for which date a day off trades
    /// (TradingCalendarScope::day_off_by_bar). The chart's own bars of several days are cut before those bars are
    /// there, so they don't go by them.
    bool by_daily_bars = false;
    /// Without bars: the scheduled periods, beginning with the last one of the
    /// year before this instant's.
    std::optional<std::int64_t> scheduled_from;
    const multi_day_detail::LiveDays* live = nullptr;  ///< Extra dates since the warmup.
    /// The days of a chart of single days. Nothing is counted then.
    std::shared_ptr<TimeframeAggregator::PeriodSource> by_hours;
};

/// Whether the bars begin on one of the days off, which are written as yyyymmdd.
template<class Dates>
bool begin_on_one_of(const Dates& off, const MultiDayFeeds& feeds) {
    if (feeds.n_chart <= 0 && !feeds.n_aux) return false;
    auto first = feeds.n_chart > 0 ? feeds.chart[0].timestamp : feeds.aux[0];
    if (feeds.n_aux) first = std::min(first, feeds.aux[0]);
    const auto date = native_calendar::native_civil_date(session_close_date(first + 1, feeds.tz));
    return std::find(off.begin(), off.end(), date.year * 10000 + date.month * 100 + date.day) != off.end();
}

/// The weekdays between the first and the last day with bars that a plan counts by the hours,
/// although no bar came on them.
struct WeekdaysWithoutBars {
    int count = 0;
    std::int64_t first = 0;  ///< the first of them, in days since 1970-01-01
};

namespace multi_day_detail {
using ::pineforge::detail::FeedTimes;

// The day after the calendar's last year, 9999 (native_calendar::resolve_civil).
inline constexpr std::int64_t kCalendarEnd = native_calendar::native_civil_days(10000, 1, 1);

// One ledger for each shared allocation, including the STL's actual rebound
// object/control request. Its owner keeps a copy of that same allocator.
template<class T, class... Args>
std::shared_ptr<T> make_owned(Args&&... args) {
    OwnedAllocator<T> allocation;
    return std::allocate_shared<T>(allocation, allocation, std::forward<Args>(args)...);
}

// A session day a feed holds: its ordinal (days since 1970-01-01 on the
// session clock) and the stamp of its bar.
struct HeldDay {
    std::int64_t ordinal = 0;
    std::int64_t value = 0;
};

inline bool includes_date(std::uint8_t mask, std::int64_t date) {
    const auto day = static_cast<unsigned>((date % 7 + 11) % 7) + 1;  // Sunday = 1
    return (mask & (1u << day)) != 0;
}

// A bar can extend a week, but not an explicit one of hours with a night apart
// from the day or a stretch without hours (zero mask).
inline bool allows_extra_date(const native_calendar::SessionCalendar& part, std::uint8_t mask) {
    return mask && !(part.declared_days() && native_calendar::splits_overnight(part));
}

// A stream keeps its warmup but not the bars pushed after it. Retain just
// the extra dates those bars establish, shared by all the run's timeframes,
// and the days that a daily bar opens at another time than the hours do.
// A forecast of the next input must never add a date here.
class LiveDays {
public:
    // A `daily` bar opens its day itself, as in the warmup: at 18:00 beside hours of 1700-1700, and a Monday on
    // Sunday's evening where the hours put its night on Friday's.
    bool add(const native_calendar::SessionCalendar& calendar, HeldDay day, bool daily, const std::string& zone,
             const std::string& hours) {
        const auto& part = calendar.on_day(day.ordinal);
        const auto mask = part.trading_days();
        const bool extra = allows_extra_date(part, mask) && !includes_date(mask, day.ordinal);
        const auto opens_with_hours = [&] {
            const auto inside = session_covered_instant_ms(day.value, zone, hours);
            return session_period_open_ms(inside, zone, hours, CalendarPeriod::DAY) == day.value;
        };
        if (!extra && (!daily || opens_with_hours())) return false;
        const auto it = at(day.ordinal);
        if (it != extra_.end() && it->ordinal == day.ordinal) return false;
        extra_.insert(it, day);
        return true;
    }

    std::size_t size() const { return extra_.size(); }

    bool find(std::int64_t date, std::int64_t& value) const {
        if (extra_.empty() || date < extra_.front().ordinal || date > extra_.back().ordinal) return false;
        const auto it = at(date);
        if (it == extra_.end() || it->ordinal != date) return false;
        value = it->value;
        return true;
    }

private:
    static bool opens_later(const native_calendar::SessionCalendar& calendar, const HeldDay& day) {
        const auto &zone = calendar.timezone(), &hours = calendar.literal();
        // A stamp on the date itself is no evening in front of it, as in a file that another place's midnight cuts.
        if (session_close_date(day.value + 1, zone) >= day.ordinal) return false;
        const auto trades = session_covered_instant_ms(day.value, zone, hours);
        return session_period_open_ms(trades, zone, hours, CalendarPeriod::DAY) + kMsPerDay <= day.value;
    }
    std::vector<HeldDay>::const_iterator at(std::int64_t date) const {
        return std::lower_bound(extra_.begin(), extra_.end(), date,
            [](const HeldDay& day, std::int64_t d) { return day.ordinal < d; });
    }
    std::vector<HeldDay> extra_;
};

// What planning learned of the run; immutable once the source exists.
struct Params {
    explicit Params(const OwnedAllocator<Params>& allocation) : allocation_(allocation) {}

    void observe_owned_storage(OwnedStorage& out) const noexcept {
        if (!out.visit(*this)) return;
        allocation_.observe_owned_storage(out);
        if (!allocation_.contains(this, sizeof(*this)))
            out.incomplete(OwnedStorageUnsupported::allocator);
        observe_owned_members(out, tz, session);
        if (shared_calendar && !out.visit(*shared_calendar)) return;
        const auto& active = schedule();
        observe_owned_members(out, active.timezone(), active.literal());
        // The calendar owns the part array separately from its window buffer.
        // The visit above counts both capacities once for shared parameters.
        out.payload(active.part_capacity_bytes());
        const auto& windows = active.windows();
        if (out.claim(windows.data()))
            out.payload(out.product(windows.capacity(), sizeof(native_calendar::SessionWindow)));
        // chart/aux are immutable borrowed OHLCV, never copied or charged.
    }

    int days = 0;
    bool exchange_calendar = false;
    bool every_day = false;
    bool daily_chart = false;
    bool session_opens = false;
    bool begins_on_day_off = false;
    const LiveDays* live = nullptr;
    const Bar* chart = nullptr;
    std::size_t n_chart = 0;
    FeedTimes aux;
    std::size_t n_aux = 0;
    bool aux_days_end = false;
    bool aux_days = false;
    bool by_daily_bars = false;
    // The time that tells the date of a row with this stamp, an auxiliary one or one of the chart.
    std::int64_t dating_time(std::int64_t stamp, bool of_aux) const;
    std::string tz;
    std::string session;
    native_calendar::SessionCalendar calendar;
    std::shared_ptr<const native_calendar::SessionCalendar> shared_calendar;
    // A missing zone stays empty even if parsed as UTC.
    bool use_zone = false;
    bool use_session = false;
    mutable std::optional<internal::RowStamps> stamps;
    // Whether the daily bars are stamped where their own day ends, as a share's at 16:00, or where the day
    // before does. Asked at the first stamp between two days: most files have none.
    internal::RowStamps row_stamps() const {
        if (!stamps) stamps = internal::row_stamps(daily_chart ? chart : nullptr, n_chart, CalendarPeriod::DAY,
                                                   zone(), hours());
        return *stamps;
    }
    bool stamped_at_a_close() const { return row_stamps() == internal::RowStamps::own_close; }
    bool stamped_at_the_close_before() const { return row_stamps() == internal::RowStamps::close_before; }
    const native_calendar::SessionCalendar& schedule() const {
        return shared_calendar ? *shared_calendar : calendar;
    }
    const std::string& zone() const {
        return use_zone ? schedule().timezone() : tz;
    }
    const std::string& hours() const {
        return use_session ? schedule().literal() : session;
    }
    // Where the bars of either feed begin, if several days are counted. Only a date that opens behind that can have
    // an evening alone: nothing tells what traded before the first bar. But a day off that the run was told is off.
    std::optional<std::int64_t> several_from() const {
        if (days < 2 || !(n_chart || n_aux)) return std::nullopt;
        if (begins_on_day_off) return std::numeric_limits<std::int64_t>::min();
        if (!n_chart || !n_aux) return n_chart ? chart[0].timestamp : aux[0];
        return std::min(chart[0].timestamp, aux[0]);
    }
    std::int64_t first = 0;       // the first and last session day any feed holds
    std::int64_t last = 0;
    std::optional<std::int64_t> own_day;  // the day of the first bar's stamp, where a chart begins with it
    std::int64_t begins() const { return own_day ? std::min(first, *own_day) : first; }
    // The date that the usual hours have for the night with which the bars begin. This night can open the first day
    // behind days off that nobody lists (FeedWalk::join_night), or be that day's by an entry of the run. No day in
    // between has traded then, or the night were that one's: the bars tell of these days, too.
    std::optional<std::int64_t> night_of;
    std::int64_t told_from() const { return night_of ? std::min(first, *night_of) : first; }
    std::int64_t begin = 0;       // the first period is the last one that opens by this day
    std::int64_t first_year = 0;  // the year of that day
    std::int64_t last_year = 0;   // the year after the last held day's, the last one planned

private:
    OwnedAllocator<Params> allocation_;
};

// An instant of the session for which a daily bar counts. Its stamp can lie outside that session: at
// midnight it carries only a date, and at the close of a day it counts for the session that opens next.
inline std::int64_t daily_instant(std::int64_t stamp, const std::string& zone,
                                  const native_calendar::SessionCalendar& calendar) {
    return internal::TradingPeriod::counting_instant(stamp, zone, calendar.literal());
}

// Where the hours are over, a stamp lies in the evening of its date, and that alone is none of several days
// (SessionReader). A day that ends there has its last moment inside the hours (MultiDayFeeds::aux_days_end). A day
// that is stamped at midnight stands for its date also where the hours don't trade then. That can be the pause between
// a night and its day, such as 08:00 beside 1500-0500,0845-1345. Behind it this date trades by day.
inline std::int64_t Params::dating_time(std::int64_t stamp, bool of_aux) const {
    const auto trades = [&](std::int64_t ms) { return session_covered_instant_ms(ms, zone(), hours()) == ms; };
    if (aux_days_end && !trades(stamp) && trades(stamp - 1)) return stamp - 1;
    const auto& calendar = schedule();
    const auto open = [&](std::int64_t ms) {
        return internal::TradingCalendarScope::holds_chart_open(ms, zone(), calendar.literal());
    };
    if (!of_aux || !aux_days || open(stamp)) return stamp;
    const auto at = daily_instant(stamp, zone(), calendar);
    return open(at) ? at
        : native_calendar::next_traded(calendar, at, native_calendar::window_calendar_memo(calendar)).value_or(at);
}

// The day on which a daily bar shows trading, with its opening where that isn't the day it counts for. A stamp
// between two days counts for the later one. On the date on which the earlier one has ended the bar is that
// day's own. Where the hours leave that date out, as on a Sunday, it is so only if they leave out the next one,
// too. A stamp at midnight, by the exchange's clock or by UTC, carries its date.
inline HeldDay shown_day(const HeldDay& day, const std::string& zone, const std::string& hours,
                         const native_calendar::SessionCalendar& calendar) {
    const auto stamp = day.value;
    if (stamp % kMsPerDay == 0 || session_covered_instant_ms(stamp, zone, hours) == stamp) return day;
    const auto date_of = [&](std::int64_t ms) { return session_close_date(ms + 1, zone); };
    const auto date = date_of(stamp);
    if (stamp == wall_minute_ms(date * 1440, zone)) return day;
    const auto ended = session_period_close_ms(stamp - 1, zone, hours, CalendarPeriod::DAY);
    if (ended > stamp || date_of(ended) != date) return day;
    const auto own = native_calendar::session_day_at(calendar, stamp - 1);
    const auto trades = [&](std::int64_t on) { return includes_date(calendar.on_day(on).trading_days(), on); };
    return own && (trades(own->ordinal) || !trades(day.ordinal)) ? HeldDay{own->ordinal, own->origin_ms} : day;
}

// Whether an instant lies in the evening of its date: behind the hours, up to midnight. A night is of another date
// than the evening on which it opens, and around the clock there is none. The date with which the bars begin, `from`
// on, has none that trades alone (Params::several_from), unless the hours name their days without it: then it doesn't
// trade by day, wherever the bars begin.
inline bool in_evening(std::int64_t ms, std::int64_t from, const std::string& zone,
                       const native_calendar::SessionCalendar& calendar) {
    if (calendar.all_day() || !native_calendar::within_one_date(calendar)) return false;
    const auto date = session_close_date(ms + 1, zone);
    const auto opens = date * 1440 + calendar.origin_minutes();
    return (from < wall_minute_ms(opens, zone)
            || (calendar.declared_days() && !includes_date(calendar.trading_days(), date)))
        && ms >= wall_minute_ms(opens + session_grid_policy::regular_end(calendar), zone);
}

// Where a date opens that the usual hours open at `usual`. Trading on a day off in front of it, from `early` on, opens
// it, too. But a daily bar can show that this trading is of a date in between, such as a Saturday.
inline std::int64_t opens_with_day_off(std::int64_t early, std::int64_t usual, const std::string& zone,
                                       const std::string& hours) {
    if (early >= usual) return early;
    const auto held = internal::TradingCalendarScope::day_off_by_bar(early, zone, hours);
    return held && held->bounds.close <= usual ? usual : early;
}

// Read the first bar of each session, whether it came with the feed or
// arrived later. A daily chart supplies its own stamp on every bar. With
// `session_opens` its date is the one of the session that the stamp stands for.
// An evening that trades alone is a date by itself, but none of several days
// (PeriodWalk::with_evening). For these it takes where the bars begin.
class SessionReader {
public:
    bool read(std::int64_t stamp, bool own_open, const native_calendar::SessionCalendar& calendar,
              const std::string& zone, const std::string& hours, HeldDay& out, bool session_opens = false,
              std::optional<std::int64_t> several_from = std::nullopt, bool by_daily_bars = false) {
        using Scope = internal::TradingCalendarScope;
        auto ts = own_open && session_opens ? daily_instant(stamp, zone, calendar) : stamp;
        if (!own_open && origin_ <= ts && ts < next_origin_) return false;
        if (!own_open) {
            // Round the clock a closing print lies in the next day, and it is of the one that ended.
            ts = Scope::within_ended_day(ts, zone, calendar.literal());
            if (origin_ <= ts && ts < next_origin_) return false;
        }
        if (!own_open && !Scope::holds_chart_open(ts, zone, calendar.literal())) return false;
        const auto filed = Scope::corrected_day(ts, zone, calendar.literal());
        if (calendar.dated()) {
            // The scheduled cycle can span the whole weekend. A bar in
            // unlisted hours has its own date and opening inside that gap.
            if (const auto own = native_calendar::day_at_hand(calendar, ts); own && !filed) {
                origin_ = wall_minute_ms(own->opens, calendar.timezone());
                next_origin_ = wall_minute_ms(own->closes, calendar.timezone());
                out = {own->date, own_open ? stamp : origin_};
                return true;
            }
        }
        const auto day = native_calendar::session_day_at(
            calendar, own_open ? session_covered_instant_ms(ts, zone, hours) : Scope::counted_at(ts, zone, hours));
        if (!day) return false;
        // The evening of a date without a bar in its hours. One with hours of its own has them there, and a list of all
        // trading days names its dates itself.
        const bool inside = !day->spans.empty() && day->origin_ms <= ts && ts < day->spans.back().second;
        if (several_from && !own_open && !inside && !(filed && !filed->carried)
            && in_evening(ts, *several_from, zone, calendar)) {
            const auto* const listed = Scope::days_in_force();
            if (!listed || listed->empty()) {
                if (const auto own = native_calendar::session_day_at(calendar, ts)) {
                    origin_ = own->origin_ms;
                    next_origin_ = own->next_origin_ms;
                }
                return false;
            }
        }
        origin_ = day->origin_ms;
        next_origin_ = calendar.dated() && !day->spans.empty()
            ? day->spans.back().second : day->next_origin_ms;
        out.ordinal = day->ordinal;
        out.value = own_open ? stamp : session_period_open_ms(ts, zone, calendar.literal(), CalendarPeriod::DAY);
        // Behind a night the usual hours file a date that they leave out, such as a Saturday, under the
        // next one. With hours of its own it is a date by itself, and the next one begins behind it. Beside hours by
        // weekday the ordinal is right already, but not the end.
        const auto left_out = [&](std::int64_t date) {
            return calendar.dated() && !includes_date(calendar.on_day(date).trading_days(), date);
        };
        if (filed && !filed->carried && (filed->date < out.ordinal || left_out(filed->date))) {
            out.ordinal = filed->date;
            next_origin_ = filed->bounds.close;
        }
        // A daily bar can show that a day off trades for a date that the hours leave out, such as a Saturday. It opens
        // that one then, and not the next date that they name.
        if (by_daily_bars && !own_open && !filed) {
            if (const auto held = Scope::day_off_by_bar(ts, zone, calendar.literal())) out.ordinal = held->date;
            else out.value = opens_with_day_off(out.value, origin_, zone, calendar.literal());
        }
        return true;
    }

private:
    std::int64_t origin_ = 0;
    std::int64_t next_origin_ = 0;
};

// Whether the run gives this date hours of its own.
inline bool has_own_hours(const Params& params, std::int64_t date) {
    const auto filed = internal::TradingCalendarScope::corrected_day(
        0, params.zone(), params.schedule().literal(), date);
    return filed && filed->date == date;
}

// The session days one feed's bars fall in, in feed order.
class FeedWalk {
public:
    FeedWalk(const Params& params, FeedTimes bars, std::size_t n, bool own_open, bool aux = false)
        : params_(&params), bars_(bars), n_(bars ? n : 0), own_open_(own_open), aux_(aux) {}

    bool next(HeldDay& out) {
        while (index_ < n_) {
            if (!read(reader_, index_++, out)) continue;
            if (!own_open_ && params_->exchange_calendar) join_night(out);
            if (own_open_ && params_->exchange_calendar) pass_own_close(out);
            return true;
        }
        return false;
    }

private:
    bool read(SessionReader& reader, std::size_t at, HeldDay& out) const {
        const auto stamp = own_open_ ? bars_[at] : params_->dating_time(bars_[at], aux_);
        return reader.read(stamp, own_open_, params_->schedule(), params_->zone(), params_->hours(), out,
                           params_->session_opens, params_->several_from(), params_->by_daily_bars);
    }

    // A daily bar that is stamped where a date with hours of its own ends counts for the next one, as behind the usual
    // close.
    void pass_own_close(HeldDay& day) const {
        const auto& zone = params_->zone();
        const auto own = internal::TradingCalendarScope::corrected_day(day.value, zone, params_->schedule().literal());
        if (!own || own->carried || own->date != day.ordinal || day.value < own->bounds.close) return;
        const auto behind = native_calendar::session_day_at(
            params_->schedule(), session_covered_instant_ms(day.value, zone, params_->hours()));
        if (behind) day.ordinal = behind->ordinal;
    }

    // When the day part of a date opens behind its night. None on hours without a night apart from the day.
    std::optional<std::int64_t> day_part(std::int64_t date) const {
        const auto* const part = native_calendar::first_day_part(params_->schedule().on_day(date));
        if (!part || part->joins_previous()) return std::nullopt;
        return wall_minute_ms(date * 1440 + part->start_minutes(), params_->zone());
    }

    // Where the bars tell the dates, one that has nothing but its night, such as a day off that nobody lists, is
    // none of them. Its night opens the next date with a row by day, as it does for time("D")
    // (two_leg_trading_day_stamps). With another night next, or none by day yet, it stays a date by itself. So does
    // one with hours of its own, and each row of a feed of days.
    void join_night(HeldDay& day) {
        if ((aux_ && params_->aux_days) || !day_part(day.ordinal) || has_own_hours(*params_, day.ordinal)) return;
        const auto& calendar = params_->schedule();
        auto& memo = native_calendar::window_calendar_memo(calendar);
        const auto row = bars_[index_ - 1];
        // The day part behind this night by the clock. Behind Friday's evening that is a Saturday's, which the
        // hours can leave out. If it trades, the date has more than its night.
        const auto any_day = native_calendar::hours_on_any_day(calendar, memo);
        const auto own = native_calendar::session_day_at(any_day.calendar, row, any_day.memo);
        const auto by_day = own ? day_part(own->ordinal) : std::nullopt;
        if (!by_day || row >= *by_day) return;
        auto at = index_;
        for (auto end = n_; at < end;) {
            const auto middle = at + (end - at) / 2;
            if (bars_[middle] < *by_day) at = middle + 1;
            else end = middle;
        }
        // Mostly the first row from there on lies in that day part. One of the next night comes within a day as
        // well, but the next day part a day later, or an hour less where the clocks change.
        constexpr std::int64_t apart = 23 * std::int64_t{3'600'000};
        if (at == n_ || bars_[at] - *by_day < apart) return;
        while (at < n_ && !native_calendar::in_session_by_clock(calendar, bars_[at], memo)) ++at;
        SessionReader reader;
        HeldDay later;
        if (at == n_ || !read(reader, at, later) || later.ordinal <= day.ordinal) return;
        // By day on its own date by the clock. The hours can leave that one out: a Saturday goes on into the date
        // behind it, and this night with it. Reading the row can end the loan of the hours: ask for them again.
        const auto clock = native_calendar::hours_on_any_day(calendar,
                                                             native_calendar::window_calendar_memo(calendar));
        const auto trades = native_calendar::session_day_at(clock.calendar, bars_[at], clock.memo);
        const auto opens = trades ? day_part(trades->ordinal) : std::nullopt;
        if (!opens || bars_[at] < *opens) return;
        // It opens where this night does. The hours count a Saturday's evening from Friday's on.
        day = {later.ordinal, own->origin_ms};
        reader_ = reader;
        index_ = at + 1;
    }

    const Params* params_;
    FeedTimes bars_;
    std::size_t n_;
    bool own_open_;
    bool aux_;  // whether these are the auxiliary rows
    std::size_t index_ = 0;
    SessionReader reader_;
};

// One feed's observations in date order, with the next one read ahead.
struct Lane {
    Lane(const Params& params, FeedTimes bars, std::size_t n, bool own_open, bool aux = false)
        : walk(params, bars, n, own_open, aux) {}

    // Only a date that goes backwards requires a rescan.
    void refill(bool& ordered) {
        HeldDay day;
        while (walk.next(day)) {
            if (seen && day.ordinal < head.ordinal) {
                ordered = false;
                continue;
            }
            // Store the next day internally without emitting it.
            head = day;
            seen = true;
            live = true;
            return;
        }
        live = false;
    }

    FeedWalk walk;
    HeldDay head;
    bool live = false;
    bool seen = false;
};

// Stable merge in date order. The date counter uses the first stamp it
// sees for each date and advances past the rest on the next date.
class HeldDays {
public:
    explicit HeldDays(const Params& params)
        : chart_(params, params.chart, params.n_chart, params.daily_chart),
          aux_(params, params.aux, params.n_aux, false, true) {
        chart_.refill(ordered_);
        aux_.refill(ordered_);
    }

    bool next(HeldDay& out) {
        if (!chart_.live && !aux_.live) return false;
        // Where both feeds open a day at the same time it is one. A daily bar is dated by its stamp alone, and the
        // finer rows can show that a night which opens there counts for a later date (join_night).
        if (chart_.live && aux_.live && chart_.head.value == aux_.head.value)
            chart_.head.ordinal = aux_.head.ordinal = std::max(chart_.head.ordinal, aux_.head.ordinal);
        auto& first = !chart_.live || (aux_.live && aux_.head.ordinal < chart_.head.ordinal)
            ? aux_ : chart_;
        out = first.head;
        // Refilling the selected feed is internal and emits no extra day.
        first.refill(ordered_);
        return true;
    }

    // False once a feed's days went back.
    bool ordered() const { return ordered_; }

private:
    Lane chart_;
    Lane aux_;
    bool ordered_ = true;
};

// The first later date whose own hours have begun by `opens`, where the usual ones open the date `ordinal`, and when
// they began. Only an F in them names a day ahead of the evening in front of their date, a month before it at most.
inline std::optional<HeldDay> begun_by_then(const Params& params, std::int64_t ordinal, std::int64_t opens) {
    using Scope = internal::TradingCalendarScope;
    const auto &zone = params.zone(), &hours = params.schedule().literal();
    const auto* const symbol = Scope::symbol_in_force(zone, hours);
    if (!symbol) return std::nullopt;
    const auto number = [](std::int64_t date) {
        const auto civil = native_calendar::native_civil_date(date);
        return civil.year * 10000 + civil.month * 100 + civil.day;
    };
    const auto after = number(ordinal), last = number(ordinal + 31);
    for (const auto& [key, text] : symbol->session_corrections) {
        if (key <= after || key > last || text.find('F') == std::string::npos) continue;
        const auto date = native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100);
        const auto own = Scope::corrected_day(0, zone, hours, date);
        if (own && own->date == date && own->bounds.open <= opens) return HeldDay{date, own->bounds.open};
    }
    return std::nullopt;
}

// A date no bar holds takes the stamp of its own session day. Local noon can
// still lie in the day before, when the session opens after noon, or in the next
// one, when it opens in the morning and ends behind midnight. The parsed calendar
// supplies the effective zone for both ordered and rescanned dates.
// Where a later date has begun by then, the time is that date's and this one
// has none: the answer is the later one.
inline std::optional<HeldDay> unheld_day(const Params& params, std::int64_t ordinal) {
    const auto date = native_calendar::native_civil_date(ordinal);
    const auto noon = native_calendar::resolve_civil(
        params.schedule().timezone(), static_cast<int>(date.year), date.month, date.day, 12, 0);
    if (!noon) return std::nullopt;
    const auto day = native_calendar::session_day_at(params.schedule(), noon->epoch_ms);
    const bool before = day && day->ordinal < ordinal;
    const auto in_front = day && day->ordinal > ordinal
        ? native_calendar::session_day_at(params.schedule(), day->origin_ms - 1) : std::nullopt;
    const bool behind = in_front && in_front->ordinal == ordinal;
    const auto at = before ? day->next_origin_ms : behind ? in_front->origin_ms : noon->epoch_ms;
    auto opens = session_period_open_ms(at, params.zone(), params.hours(), CalendarPeriod::DAY);
    if (params.by_daily_bars)
        opens = opens_with_day_off(opens, day && !before && !behind ? day->origin_ms : at, params.zone(), params.hours());
    return begun_by_then(params, ordinal, opens).value_or(HeldDay{ordinal, opens});
}

inline std::optional<std::int64_t> unheld_stamp(const Params& params, std::int64_t ordinal) {
    const auto day = unheld_day(params, ordinal);
    return day ? std::optional<std::int64_t>(day->value) : std::nullopt;
}

// The date walk asks in increasing order. Keep the first observation of
// each date until the walk advances past it.
class OrderedHeldDays {
public:
    explicit OrderedHeldDays(const Params& params) : held_(params), live_(held_.next(head_)) {}

    bool find(std::int64_t ordinal, std::int64_t& value) {
        while (live_ && head_.ordinal < ordinal) live_ = held_.next(head_);
        if (!live_ || head_.ordinal != ordinal) return false;
        value = head_.value;
        return true;
    }

    bool failed() const { return !held_.ordered(); }

private:
    HeldDays held_;
    HeldDay head_;
    bool live_;
};

// The opening of the first date that trades behind the day which ends at `stamp`. By the hours, the days off and the
// dates that a daily bar shows, as PeriodWalk counts them: behind a day off that can be a Saturday. None where the
// bars alone tell the dates, up to the last one that is held: each of them has one of its own then. Nor in a file
// that doesn't stamp its bars at the end of their day: a time between two days is none of its bars there.
inline std::optional<std::int64_t> first_traded_opening(const Params& params, std::int64_t stamp) {
    if (!params.stamped_at_a_close()) return std::nullopt;
    const auto& calendar = params.schedule();
    const auto &zone = params.zone(), &hours = params.hours();
    const auto opening = internal::TradingPeriod::behind_its_day(stamp, zone, calendar.literal());
    const auto day = native_calendar::session_day_at(calendar, opening);
    if (!day || (params.exchange_calendar && day->ordinal <= params.last)) return std::nullopt;
    const auto shown = [&](std::int64_t date) {
        std::int64_t live = 0;
        if (params.live && params.live->find(date, live)) return true;
        const auto* const end = params.chart + params.n_chart;
        const auto* bar = std::lower_bound(params.chart, end, wall_minute_ms((date - 1) * 1440, zone),
            [](const Bar& one, std::int64_t ms) { return one.timestamp < ms; });
        const auto until = wall_minute_ms((date + 2) * 1440, zone);
        SessionReader reader;
        for (HeldDay held; bar != end && bar->timestamp < until; ++bar)
            if (reader.read(bar->timestamp, true, calendar, zone, hours, held)
                && shown_day(held, zone, hours, calendar).ordinal == date) return true;
        return false;
    };
    // The hours can pass over a day off, and with it over the Saturday behind it. So begin right behind the day that
    // ends here. No market rests longer than a month.
    const auto ended = native_calendar::session_day_at(calendar, stamp - 1);
    const auto from = ended ? std::min(ended->ordinal + 1, day->ordinal) : day->ordinal;
    for (auto date = from; date < from + 31; ++date) {
        const auto filed = internal::TradingCalendarScope::corrected_day(0, zone, calendar.literal(), date);
        const auto& part = calendar.on_day(date);
        const auto mask = part.trading_days();
        if (filed ? filed->date != date
                  : !includes_date(mask, date) && !(allows_extra_date(part, mask) && shown(date))) continue;
        return date == day->ordinal ? std::optional<std::int64_t>(opening) : unheld_stamp(params, date);
    }
    return std::nullopt;
}

// Both date lookups feed the same year count and opening clock. The walk that
// proves a plan ends with its last year; the one a source reads goes on.
template<class Days>
class PeriodWalk {
public:
    explicit PeriodWalk(const Params& params, bool goes_on = false, WeekdaysWithoutBars* without = nullptr)
        : params_(&params),
          held_(params),
          without_(without),
          evenings_from_(params.schedule().all_day() || !native_calendar::within_one_date(params.schedule())
                             ? std::nullopt : params.several_from()),
          goes_on_(goes_on),
          year_(params.first_year) {
        begin_year();
        counted_ = day_ - 1;
    }

    // The next period's open; false at the end, or when the partition is
    // refused (failed()).
    bool next(std::int64_t& stamp) {
        if (failed_ || done_) return false;
        Open open;
        if (!started_) {
            started_ = true;
            // The first period is the last one opening at or before the day
            // that the plan begins with; none opens there when the year's first
            // trading date comes after it.
            bool begun = false;
            Open begin;
            while (next_open(open)) {
                if (open.date > params_->begin) {
                    ahead_ = open;
                    has_ahead_ = true;
                    break;
                }
                begin = open;
                begun = true;
            }
            // Bars outside the hours can come before every trading date. So can the night in front of a day off
            // at the turn of the year: the list leaves out the date that it has by the hours, and counts it for
            // the first one behind.
            const bool left_out = by_list_ && list_from_ <= params_->begin;
            if (!begun && has_ahead_ && (left_out || ahead_.date <= params_->first)) {
                begin = ahead_;
                begun = true;
                has_ahead_ = false;
            }
            if (!begun) {
                failed_ = true;
                return false;
            }
            open = begin;
        } else if (has_ahead_) {
            open = ahead_;
            has_ahead_ = false;
        } else if (!next_open(open)) {
            done_ = true;
            return false;
        }
        std::int64_t at = open.value;
        if (open.listed) {
            at = *open.listed;
            // A bar of a day off that the run is told of counts for this date. A chart's bar opens with it.
            const auto off = params_->own_day && open.held && open.value < at
                ? internal::TradingCalendarScope::corrected_day(open.value, params_->zone(),
                                                                params_->schedule().literal())
                : std::nullopt;
            if (off && off->carried && off->date == open.date) at = open.value;
        } else if (!open.held) {
            const auto projected = unheld_day(*params_, open.date);
            if (!projected) {
                failed_ = true;
                return false;
            }
            at = projected->value;
            // The date that opens there can be one of the next period. This one has no time then, and no bar.
            if (projected->ordinal > open.date) {
                if (!has_ahead_) has_ahead_ = next_open(ahead_);
                if (has_ahead_ && ahead_.date <= projected->ordinal) return next(stamp);
            }
        } else if (params_->session_opens) {
            const auto& calendar = params_->schedule();
            at = session_period_open_ms(daily_instant(at, params_->zone(), calendar), params_->zone(),
                                        calendar.literal(), CalendarPeriod::DAY);
        } else if (params_->stamped_at_a_close()) {
            // The bar of a short day that nobody told can be the first one on its date. It lies behind the opening.
            // Behind a day off it can count for a date before this one, such as a Saturday that trades.
            const auto opens = unheld_stamp(*params_, open.date).value_or(at);
            const auto counts_for = first_traded_opening(*params_, at);
            at = counts_for && *counts_for < opens ? opens : std::min(at, opens);
        }
        // Its first row can come ahead of a date with hours of its own that lies before this one. But a row at the
        // close of that date opens this one: the requests cut their bars at the stamps.
        const bool by_stamp = open.held && params_->exchange_calendar && !params_->session_opens
            && params_->stamped_at_a_close();
        if (!open.listed) at = with_evening(open, internal::TradingCalendarScope::behind_own_dates(
            by_stamp ? open.value : std::numeric_limits<std::int64_t>::max(), at, params_->zone(),
            params_->schedule().literal(), open.date));
        if (has_previous_ && at <= previous_) {
            failed_ = true;
            return false;
        }
        has_previous_ = true;
        previous_ = at;
        before_ = open.before;
        stamp = at;
        return true;
    }

    // The last date that counts in front of the opening that next() told.
    std::int64_t date_before() const { return before_; }

    // True once the partition was refused: an open that does not come after
    // the one before it, a date whose local noon does not exist, or no period
    // opening at or before the first held day.
    bool failed() const { return failed_; }

    // The next opening is read ahead. A new live date can bring it forward
    // even when the date itself is the last day of the current period.
    bool stale() const { return params_->live && params_->live->size() != live_dates_; }

    void observe_owned_storage(OwnedStorage&) const noexcept {
        // Only scalar/inline walk state. params_, and the chart/aux pointers
        // inside held_, borrow the Params observed by the containing Source.
    }

private:
    struct Open {
        std::int64_t date = 0;   // the trading date (days since 1970-01-01)
        bool held = false;       // a feed holds it
        std::int64_t value = 0;  // its stamp when held
        std::optional<std::int64_t> listed{};  // its opening on the list of all trading days
        std::int64_t before = 0;  // the last date that counts before it
    };

    // The run's list of all trading days, null without one.
    const SessionDates* list() const {
        using Scope = internal::TradingCalendarScope;
        const auto* const days = Scope::symbol_in_force(params_->zone(), params_->schedule().literal())
            ? Scope::days_in_force() : nullptr;
        return days && !days->empty() ? days : nullptr;
    }

    // The trading date of one of its days.
    std::int64_t listed_date(const SessionDates& days, std::size_t at) const {
        return internal::TradingCalendarScope::trading_date_of(days[at], params_->zone(),
                                                               params_->schedule().literal());
    }

    // The first date about which the list decides: the one that the usual hours have where its first day opens, or
    // open next. That day can begin with trading on days off, ahead of its own date, and they count for it.
    std::int64_t decides_from(const SessionDates& days) const {
        const auto date = listed_date(days, 0);
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        const auto day = native_calendar::session_day_at(params_->schedule(), session_covered_instant_ms(
            days.front().first, params_->zone(), params_->schedule().literal()));
        return day ? std::min(day->ordinal, date) : date;
    }

    // The count begins anew. In a year that the list knows from the first day on, a day that closes behind
    // this midnight is the year's first one (dated_period).
    void begin_year() {
        day_ = native_calendar::native_civil_days(year_, 1, 1);
        year_end_ = native_calendar::native_civil_days(year_ + 1, 1, 1);
        count_ = 0;
        const auto& zone = params_->zone();
        const auto* const days = list();
        if (days) list_from_ = decides_from(*days);
        by_list_ = days && list_from_ < year_end_;
        if (!by_list_) return;
        const auto week_before = std::upper_bound(days->begin(), days->end(),
            wall_minute_ms((day_ - 7) * 1440, zone), [](std::int64_t ms, const auto& day) { return ms < day.second; });
        listed_ = std::max(listed_, static_cast<std::size_t>(week_before - days->begin()));
        while (listed_ < days->size() && listed_date(*days, listed_) < day_) ++listed_;
        if (listed_ > 0 && session_close_date((*days)[listed_ - 1].second, zone) >= day_) count_ = 1;
    }

    // Whether the list decides about this date, as it does from where its first day opens up to its last date.
    // `open` stays empty where it leaves the date out.
    bool on_list(std::int64_t date, std::optional<std::int64_t>& open) {
        const auto* const days = by_list_ ? list() : nullptr;
        if (!days || date < list_from_) return false;
        while (listed_ < days->size() && listed_date(*days, listed_) < date) ++listed_;
        if (listed_ >= days->size()) return false;
        if (listed_date(*days, listed_) == date) open = (*days)[listed_].first;
        return true;
    }

    // Whether a bar shows trading on `date`: the one at `stamp`, if `held`, that counts for it, or a daily one
    // that is stamped when the date has ended and counts for the next (shown_day). In a file that stamps each day
    // where the one before it closes a bar shows the day it counts for: one at Friday's close a Saturday.
    bool traded(std::int64_t date, bool held, std::int64_t stamp) {
        if (!params_->daily_chart) return held;
        const auto shows = [&](std::int64_t counted, std::int64_t at) {
            if (params_->stamped_at_the_close_before()) return counted == date;
            return shown_day({counted, at}, params_->zone(), params_->hours(), params_->schedule()).ordinal == date;
        };
        std::int64_t next = 0;
        return (held && shows(date, stamp)) || (params_->live && params_->live->find(date, next))
            || (held_.find(date + 1, next) && shows(date + 1, next));
    }

    // The walk is already on trading dates. Select by that date, not by the
    // civil day of the opening instant. Cache the default mask per active part.
    bool scheduled(std::int64_t date, bool held, std::int64_t stamp) {
        if (const auto filed = internal::TradingCalendarScope::corrected_day(
                0, params_->zone(), params_->schedule().literal(), date))
            return filed->date == date;
        const auto& part = params_->schedule().on_day(date);
        if (active_ != &part) {
            active_ = &part;
            mask_ = part.trading_days();
        }
        if (includes_date(mask_, date)) return held || !evening_alone(date);
        return allows_extra_date(part, mask_) && traded(date, held, stamp);
    }

    // Whether a date without a bar in its hours has some behind them, such as the evening of a holiday. The run can
    // have been told that it is off: "D" has a bar for that evening all the same.
    bool evening_alone(std::int64_t date) const {
        if (!evenings_from_) return false;
        const auto& zone = params_->zone();
        const auto& calendar = params_->schedule();
        const auto row = first_row(wall_minute_ms(date * 1440 + calendar.origin_minutes(), zone));
        return row < wall_minute_ms((date + 1) * 1440, zone) && in_evening(row, *evenings_from_, zone, calendar);
    }

    // The first bar within the day from `ms` on, else the end of time.
    std::int64_t first_row(std::int64_t ms) const {
        auto row = std::numeric_limits<std::int64_t>::max();
        const auto look = [&](std::size_t count, const auto& time_of) {
            std::size_t at = 0;
            for (auto end = count; at < end;) {
                const auto middle = at + (end - at) / 2;
                if (time_of(middle) < ms) at = middle + 1;
                else end = middle;
            }
            if (at < count) row = std::min(row, time_of(at));
        };
        if (!params_->daily_chart) look(params_->n_chart, [&](std::size_t at) { return params_->chart[at].timestamp; });
        look(params_->n_aux, [&](std::size_t at) { return params_->dating_time(params_->aux[at], true); });
        return row;
    }

    // Where a period opens that begins at `at` by its first date. An evening that trades alone behind the last date
    // before is of this one where its bars count: on a chart of days or longer, and where late bars do.
    std::int64_t with_evening(const Open& open, std::int64_t at) const {
        using Scope = internal::TradingCalendarScope;
        if (!evenings_from_ || open.date == open.before + 1) return at;
        const auto& zone = params_->zone();
        const auto& calendar = params_->schedule();
        const auto midnight = wall_minute_ms((open.before + 1) * 1440, zone);
        const auto row = first_row(midnight);
        if (row >= at || !in_evening(row, *evenings_from_, zone, calendar)
            || !(Scope::on_chart_of_days() || Scope::holds_chart_open(row, zone, calendar.literal()))) return at;
        return std::clamp(session_period_open_ms(row, zone, calendar.literal(), CalendarPeriod::DAY), midnight, row);
    }

    // The opens of every year from the first held day's on: the year's trading
    // dates counted from its first, one in N opening a period.
    bool next_open(Open& open) {
        const Params& p = *params_;
        for (;;) {
            if (day_ >= year_end_) {
                // Once the hours have ended for good, a year has no trading date.
                if (year_end_ >= kCalendarEnd
                    || (year_ >= p.last_year && (!goes_on_ || count_ == 0))) return false;
                ++year_;
                begin_year();
                continue;
            }
            const std::int64_t d = day_++;
            std::int64_t value = 0;
            const bool is_held = held_.find(d, value) || (p.live && p.live->find(d, value));
            if (held_.failed()) {
                failed_ = true;
                return false;
            }
            bool trading = false;
            std::optional<std::int64_t> listed;
            if (on_list(d, listed)) {
                trading = listed.has_value();
            } else if (p.exchange_calendar && d >= p.told_from() && d <= p.last) {
                trading = is_held || has_own_hours(p, d);
            } else {
                trading = scheduled(d, is_held, value);
            }
            if (!trading) continue;
            const auto before = std::exchange(counted_, d);
            if (without_ && !is_held && d > p.first && d < p.last
                && includes_date(native_calendar::SessionCalendar::weekdays(), d)
                && !traded(d, is_held, value) && !without_->count++)
                without_->first = d;
            if (count_++ % p.days == 0) {
                open.date = d;
                open.held = is_held;
                open.value = value;
                open.listed = listed;
                open.before = before;
                return true;
            }
        }
    }

    const Params* params_;
    Days held_;
    WeekdaysWithoutBars* without_;  // none but in the walk that proves a plan
    std::size_t live_dates_ = params_->live ? params_->live->size() : 0;
    const native_calendar::SessionCalendar* active_ = nullptr;
    std::uint8_t mask_ = 0;
    std::optional<std::int64_t> evenings_from_;  // where the bars begin, if a date can trade behind its hours alone
    bool goes_on_;
    std::int64_t year_;
    std::int64_t day_ = 0;
    std::int64_t counted_ = 0;  // the last date that counts
    std::int64_t year_end_ = 0;
    std::int64_t count_ = 0;
    bool by_list_ = false;        // whether the list of all trading days decides about dates up to this year's end
    std::int64_t list_from_ = 0;  // the first date about which it does
    std::size_t listed_ = 0;      // the first of its days that doesn't lie behind the walk
    Open ahead_;
    bool has_ahead_ = false;
    bool started_ = false;
    bool done_ = false;
    bool failed_ = false;
    bool has_previous_ = false;
    std::int64_t previous_ = 0;
    std::int64_t before_ = 0;
};

using Stamps = PeriodWalk<OrderedHeldDays>;

// The time of the feeds' first bar where it lies outside the hours. Each bar of
// a daily chart has a date by itself.
inline std::optional<std::int64_t> begins_outside(const Params& params) {
    std::optional<std::int64_t> at;
    if (params.n_chart && !params.daily_chart) at = params.chart[0].timestamp;
    if (params.n_aux && (!at || params.aux[0] < *at)) at = params.dating_time(params.aux[0], true);
    if (at && internal::TradingCalendarScope::holds_chart_open(*at, params.zone(), params.schedule().literal()))
        at.reset();
    return at;
}

// The generated partition: the recent opens and the next one, over a
// generator that restarts when asked about an instant before them.
class Source final : public TimeframeAggregator::PeriodSource {
public:
    Source(const OwnedAllocator<Source>& allocation,
           std::shared_ptr<const Params> params, std::int64_t first_stamp,
           std::int64_t last_stamp)
        : allocation_(allocation), params_(std::move(params)),
          first_stamp_(first_stamp), last_stamp_(last_stamp) {
        recent_.reserve(kBuffered + 1);
        before_.reserve(kBuffered + 1);
    }

    bool stamp_at(std::int64_t ms, std::int64_t& stamp, bool& last) override {
        if (ms < first_stamp_ || ms >= kCalendarEnd * kMsPerDay) return false;
        if (recent_.empty() || ms < recent_.front() || stamps_->stale()) restart();
        if (recent_.empty()) return false;
        while (has_next_ && next_ <= ms) advance();
        const auto after = std::upper_bound(recent_.begin(), recent_.end(), ms);
        if (after == recent_.begin()) return false;
        stamp = *(after - 1);
        last = !has_next_ && after == recent_.end();
        return true;
    }

    std::int64_t last_stamp() const override { return last_stamp_; }

    bool period_bounds(std::int64_t ms, std::int64_t& open, std::int64_t& next) override {
        bool last = false;
        if (!stamp_at(ms, open, last) || last) return false;
        const auto after = std::upper_bound(recent_.begin(), recent_.end(), ms);
        next = after == recent_.end() ? next_ : *after;
        return next > ms;
    }

    std::optional<std::int64_t> last_date(std::int64_t ms) override {
        std::int64_t open = 0, next = 0;
        if (!params_->exchange_calendar || !period_bounds(ms, open, next)) return std::nullopt;
        const auto after = std::upper_bound(recent_.begin(), recent_.end(), ms);
        return after == recent_.end() ? stamps_->date_before()
                                      : before_[static_cast<std::size_t>(after - recent_.begin())];
    }

    std::optional<std::int64_t> traded_behind(std::int64_t stamp) const override {
        NativeDayPartitionScope nominal(nullptr);
        return first_traded_opening(*params_, stamp);
    }

    std::size_t stamps_held() const override { return recent_.size() + (has_next_ ? 1u : 0u); }

    void observe_owned_storage(OwnedStorage& out) const noexcept override {
        if (!out.visit(*this)) return;
        allocation_.observe_owned_storage(out);
        if (!allocation_.contains(this, sizeof(*this)))
            out.incomplete(OwnedStorageUnsupported::allocator);
        observe_owned_members(out, *params_, recent_, before_);
        if (stamps_) {
            // make_unique<Stamps> requests exactly this complete public
            // object size; no shared control or private node layout exists.
            if (out.claim(stamps_.get())) out.metadata(sizeof(*stamps_));
            pineforge::observe_owned_storage(out, *stamps_);
        }
    }

private:
    static constexpr std::size_t kBuffered = kMultiDayWindow - 1;

    // Takes the next open into the recent ones, the oldest leaving when they
    // are full. The opens are the nominal calendar's whatever chart partition
    // the run has installed by now, as they were when the table was built at
    // prepare, before the run's bar loop.
    void advance() {
        NativeDayPartitionScope nominal(nullptr);
        recent_.push_back(next_);
        before_.push_back(stamps_->date_before());
        if (recent_.size() > kBuffered) {
            recent_.erase(recent_.begin());
            before_.erase(before_.begin());
        }
        has_next_ = stamps_->next(next_);
    }

    // Starts the generator over from the first bar: the first open and the
    // one after it.
    void restart() {
        NativeDayPartitionScope nominal(nullptr);
        stamps_ = std::make_unique<Stamps>(*params_, true);
        recent_.clear();
        before_.clear();
        has_next_ = false;
        std::int64_t first = 0;
        if (!stamps_->next(first)) return;
        recent_.push_back(first);
        before_.push_back(stamps_->date_before());
        has_next_ = stamps_->next(next_);
    }

    OwnedAllocator<Source> allocation_;
    std::shared_ptr<const Params> params_;
    std::int64_t first_stamp_;
    std::int64_t last_stamp_;
    std::unique_ptr<Stamps> stamps_;
    std::vector<std::int64_t> recent_;
    std::vector<std::int64_t> before_;  // the last date that counts in front of each of them
    std::int64_t next_ = 0;
    bool has_next_ = false;
};

// Separate fallback classes keep the ordered generator free of rescan arrays.
// A year's slots are the old map restricted to that year, rebuilt from the
// beginning of both feeds on every reload.
class RescannedHeldDays {
public:
    explicit RescannedHeldDays(const Params& params) : params_(&params) {}

    bool find(std::int64_t ordinal, std::int64_t& value) {
        if (failed_ || ordinal < params_->first || ordinal > params_->last) return false;
        if (!loaded_ || ordinal < begin_ || ordinal >= end_) {
            const std::int64_t year = native_calendar::native_civil_date(ordinal).year;
            begin_ = native_calendar::native_civil_days(year, 1, 1);
            end_ = native_calendar::native_civil_days(year + 1, 1, 1);
            if (end_ <= begin_
                || end_ - begin_ > static_cast<std::int64_t>(kUnorderedRescanDays)) {
                failed_ = true;
                return false;
            }
            present_.fill(false);
            scan(params_->chart, params_->n_chart, params_->daily_chart);
            if (!failed_) scan(params_->aux, params_->n_aux, false, true);
            loaded_ = true;
        }
        if (failed_) return false;
        if (ordinal < begin_ || ordinal >= end_) {
            failed_ = true;
            return false;
        }
        const std::size_t at = static_cast<std::size_t>(ordinal - begin_);
        if (at >= values_.size()) {
            failed_ = true;
            return false;
        }
        if (!present_[at]) return false;
        value = values_[at];
        return true;
    }

    bool failed() const { return failed_; }

private:
    void scan(FeedTimes bars, std::size_t n, bool own_open, bool aux = false) {
        FeedWalk walk(*params_, bars, n, own_open, aux);
        HeldDay day;
        while (walk.next(day)) {
            // Never stop at a high ordinal: a later resolution can return
            // to this year, even from more than one window away.
            if (day.ordinal < begin_ || day.ordinal >= end_) continue;
            const std::size_t at = static_cast<std::size_t>(day.ordinal - begin_);
            if (at >= values_.size()) {
                failed_ = true;
                return;
            }
            if (!present_[at]) {
                present_[at] = true;
                values_[at] = day.value;
            }
        }
    }

    const Params* params_;
    std::array<std::int64_t, kUnorderedRescanDays> values_{};
    std::array<bool, kUnorderedRescanDays> present_{};
    std::int64_t begin_ = 0;
    std::int64_t end_ = 0;
    bool loaded_ = false;
    bool failed_ = false;
};

using RescannedStamps = PeriodWalk<RescannedHeldDays>;

// The ordered Source's recent-open/restart policy over the fallback
// generator, without adding a fallback field or dispatch to Source.
class RescannedSource final : public TimeframeAggregator::PeriodSource {
public:
    RescannedSource(const OwnedAllocator<RescannedSource>& allocation,
                    std::shared_ptr<const Params> params, std::int64_t first_stamp,
                    std::int64_t last_stamp)
        : allocation_(allocation), params_(std::move(params)),
          first_stamp_(first_stamp), last_stamp_(last_stamp) {
        recent_.reserve(kBuffered + 1);
        before_.reserve(kBuffered + 1);
    }

    bool stamp_at(std::int64_t ms, std::int64_t& stamp, bool& last) override {
        if (ms < first_stamp_ || ms >= kCalendarEnd * kMsPerDay) return false;
        if (recent_.empty() || ms < recent_.front() || stamps_->stale()) restart();
        if (recent_.empty()) return false;
        while (has_next_ && next_ <= ms) advance();
        const auto after = std::upper_bound(recent_.begin(), recent_.end(), ms);
        if (after == recent_.begin()) return false;
        stamp = *(after - 1);
        last = !has_next_ && after == recent_.end();
        return true;
    }

    std::int64_t last_stamp() const override { return last_stamp_; }

    bool period_bounds(std::int64_t ms, std::int64_t& open, std::int64_t& next) override {
        bool last = false;
        if (!stamp_at(ms, open, last) || last) return false;
        const auto after = std::upper_bound(recent_.begin(), recent_.end(), ms);
        next = after == recent_.end() ? next_ : *after;
        return next > ms;
    }

    std::optional<std::int64_t> last_date(std::int64_t ms) override {
        std::int64_t open = 0, next = 0;
        if (!params_->exchange_calendar || !period_bounds(ms, open, next)) return std::nullopt;
        const auto after = std::upper_bound(recent_.begin(), recent_.end(), ms);
        return after == recent_.end() ? stamps_->date_before()
                                      : before_[static_cast<std::size_t>(after - recent_.begin())];
    }

    std::optional<std::int64_t> traded_behind(std::int64_t stamp) const override {
        NativeDayPartitionScope nominal(nullptr);
        return first_traded_opening(*params_, stamp);
    }

    std::size_t stamps_held() const override { return recent_.size() + (has_next_ ? 1u : 0u); }

    void observe_owned_storage(OwnedStorage& out) const noexcept override {
        if (!out.visit(*this)) return;
        allocation_.observe_owned_storage(out);
        if (!allocation_.contains(this, sizeof(*this)))
            out.incomplete(OwnedStorageUnsupported::allocator);
        observe_owned_members(out, *params_, recent_, before_);
        if (stamps_) {
            if (out.claim(stamps_.get())) out.metadata(sizeof(*stamps_));
            pineforge::observe_owned_storage(out, *stamps_);
        }
    }

private:
    static constexpr std::size_t kBuffered = kMultiDayWindow - 1;

    void advance() {
        NativeDayPartitionScope nominal(nullptr);
        recent_.push_back(next_);
        before_.push_back(stamps_->date_before());
        if (recent_.size() > kBuffered) {
            recent_.erase(recent_.begin());
            before_.erase(before_.begin());
        }
        has_next_ = stamps_->next(next_);
    }

    void restart() {
        NativeDayPartitionScope nominal(nullptr);
        // Release the previous date window before allocating the next one.
        stamps_.reset();
        stamps_ = std::make_unique<RescannedStamps>(*params_, true);
        recent_.clear();
        before_.clear();
        has_next_ = false;
        std::int64_t first = 0;
        if (!stamps_->next(first)) return;
        recent_.push_back(first);
        before_.push_back(stamps_->date_before());
        has_next_ = stamps_->next(next_);
    }

    OwnedAllocator<RescannedSource> allocation_;
    std::shared_ptr<const Params> params_;
    std::int64_t first_stamp_;
    std::int64_t last_stamp_;
    std::unique_ptr<RescannedStamps> stamps_;
    std::vector<std::int64_t> recent_;
    std::vector<std::int64_t> before_;  // the last date that counts in front of each of them
    std::int64_t next_ = 0;
    bool has_next_ = false;
};

inline std::shared_ptr<TimeframeAggregator::PeriodSource> make_rescanned_source(
        std::shared_ptr<Params> params, WeekdaysWithoutBars* without = nullptr) {
    bool any = false;
    const auto scan_bounds = [&](FeedTimes bars, std::size_t n, bool own_open, bool aux) {
        FeedWalk walk(*params, bars, n, own_open, aux);
        HeldDay day;
        while (walk.next(day)) {
            if (!any) {
                params->first = day.ordinal;
                params->last = day.ordinal;
            } else {
                params->first = std::min(params->first, day.ordinal);
                params->last = std::max(params->last, day.ordinal);
            }
            any = true;
        }
    };
    scan_bounds(params->chart, params->n_chart, params->daily_chart, false);
    scan_bounds(params->aux, params->n_aux, false, true);
    if (!any) return nullptr;
    params->begin = params->begins();
    params->first_year = native_calendar::native_civil_date(params->begin).year;
    params->last_year = native_calendar::native_civil_date(params->last).year + 1;
    std::int64_t first_stamp = 0;
    std::int64_t last_stamp = 0;
    {
        // Allocate the date arrays only after the ordered scan failed;
        // keep them out of the ordered generator and source objects.
        auto stamps = std::make_unique<RescannedStamps>(*params, false, without);
        std::int64_t stamp = 0;
        bool have_stamp = false;
        while (stamps->next(stamp)) {
            if (!have_stamp) first_stamp = stamp;
            last_stamp = stamp;
            have_stamp = true;
        }
        if (!have_stamp || stamps->failed()) return nullptr;
    }
    return make_owned<RescannedSource>(std::move(params), first_stamp, last_stamp);
}

// With all seven days enabled, the civil schedule repeats daily. Resolve
// it in UTC so a clock change cannot hide a break between windows.
inline bool covers_full_week(const native_calendar::SessionCalendar& civil) {
    if (civil.day_mask() != 0xFE) return false;
    const auto day = native_calendar::session_day_at(civil, 0);
    return day && !day->spans.empty() && day->spans.front().first == day->origin_ms
        && day->spans.front().second == day->next_origin_ms;
}

inline bool covers_every_day(const native_calendar::SessionCalendar& calendar) {
    return calendar.every_schedule([](const auto& part) {
        if (part.day_mask() != 0xFE || part.origin_minutes() != 0) return false;
        const auto civil = native_calendar::parse_session(part.literal(), "UTC", native_calendar::as_written);
        return civil && covers_full_week(*civil);
    });
}

}  // namespace multi_day_detail

// Without declared days, explicit windows use the symbol's weekday default.
// An uninterrupted session can roll at any hour, unlike a midnight day grid.
inline bool continuous_symbol_session(const std::string& session) {
    const auto* calendar = native_calendar::kept_calendar(session, "UTC");
    return calendar && calendar->every_schedule([](const auto& part) {
        return part.declared_days() ? multi_day_detail::covers_full_week(part) : part.all_day();
    });
}

/// How many partitions this thread was asked to plan: the calls of
/// make_multi_day_period_source for two or more days, or for the single
/// dates. A witness for tests/test_timeframe_change_partition_plans.cpp, which
/// holds timeframe.change, time and time_close to one planning per timeframe
/// per run; nothing in the engine reads it.
inline thread_local std::uint64_t multi_day_plans_for_test = 0;

/// The N-day partition of `feeds`, or null where TradingView's rule yields
/// none: fewer than two days unless single dates are asked for, a session that
/// does not parse, no bar and no instant to begin with, no
/// period opening at or before the first held day, an open that does
/// not come after the one before it, or a date whose local noon does not
/// exist. Ordered planning walks the feeds twice (the first and last held
/// day, then every period once to prove the partition whole). An unordered
/// feed instead uses full-feed rescans with at most kUnorderedRescanDays
/// retained date slots; neither path keeps a table of all held days. A plan
/// with bars counts the weekdays that had none in `without`.
inline std::shared_ptr<TimeframeAggregator::PeriodSource> make_multi_day_period_source(
        const MultiDayFeeds& feeds, std::shared_ptr<const native_calendar::SessionCalendar> shared,
        WeekdaysWithoutBars* without = nullptr) {
    namespace detail = multi_day_detail;
    if (feeds.days < (feeds.single_dates ? 1 : 2)) return nullptr;
    ++multi_day_plans_for_test;
    NativeDayPartitionScope nominal(nullptr);
    std::optional<native_calendar::SessionCalendar> parsed;
    if (shared) {
        const auto zone = feeds.tz.empty() ? std::string_view("UTC") : std::string_view(feeds.tz);
        if (!shared->valid() || shared->literal() != feeds.session || shared->timezone() != zone)
            throw std::invalid_argument("multi-day calendar differs from feed");
    } else {
        parsed = native_calendar::parse_session(feeds.session, feeds.tz, native_calendar::as_written);
        if (!parsed) return nullptr;
    }
    auto params = detail::make_owned<detail::Params>();
    if (shared) params->shared_calendar = std::move(shared);
    else params->calendar = std::move(*parsed);
    const auto& calendar = params->schedule();
    params->days = feeds.days;
    params->exchange_calendar = feeds.exchange_calendar;
    params->every_day = detail::covers_every_day(calendar);
    params->daily_chart = feeds.daily_chart;
    params->stamps = feeds.stamps;
    params->session_opens = feeds.daily_chart && feeds.session_opens;
    params->begins_on_day_off = feeds.begins_on_day_off;
    params->live = feeds.live;
    params->chart = feeds.chart;
    params->n_chart = feeds.n_chart > 0 ? static_cast<std::size_t>(feeds.n_chart) : 0;
    params->aux = feeds.aux;
    params->n_aux = feeds.n_aux;
    params->aux_days_end = feeds.aux_days_end;
    params->aux_days = feeds.aux_days;
    params->by_daily_bars = feeds.by_daily_bars;
    params->use_zone = !feeds.tz.empty();
    // Reuse the feed's calendar for continuous sessions. Only explicit
    // windows that together cover the full day need a midnight clock.
    params->use_session = !params->every_day || calendar.all_day();
    if (feeds.from_own_day && params->n_chart) {
        using Scope = internal::TradingCalendarScope;
        const auto first = params->chart[0].timestamp;
        const auto* const days = Scope::symbol_in_force(params->zone(), calendar.literal())
            ? Scope::days_in_force() : nullptr;
        const auto* const listed = days ? dated_session(*days, first) : nullptr;
        const auto own = feeds.daily_chart ? native_calendar::session_day_at(calendar, first) : std::nullopt;
        if (listed) params->own_day = Scope::trading_date_of(*listed, params->zone(), calendar.literal());
        else if (own) params->own_day = own->ordinal;
    }
    auto from = feeds.scheduled_from;
    bool holds = false;
    if (!from) {
        detail::HeldDays held(*params);
        detail::HeldDay day;
        while (held.next(day)) {
            if (!holds) {
                params->first = day.ordinal;
                const bool night = !params->daily_chart && !calendar.dated()
                    && native_calendar::splits_overnight(calendar);
                // By the usual hours, also where the run gives that night to a later date.
                const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
                const auto by_hours = night ? native_calendar::session_day_at(calendar,
                    session_covered_instant_ms(day.value, params->zone(), calendar.literal())) : std::nullopt;
                if (by_hours) params->night_of = by_hours->ordinal;
            }
            params->last = day.ordinal;
            holds = true;
        }
        if (holds && !held.ordered()) return detail::make_rescanned_source(std::move(params), without);
        from = detail::begins_outside(*params);
        if (!holds && !from) return nullptr;
        params->begin = params->begins();
    }
    if (from) {
        const auto day = native_calendar::session_day_at(calendar, *from);
        if (!day) return nullptr;
        const auto year = native_calendar::native_civil_date(day->ordinal).year;
        params->begin = native_calendar::native_civil_days(year, 1, 1) - 1;
        if (!holds) {  // The hours alone count the dates.
            params->exchange_calendar = false;
            params->first = params->begin;
            params->last = day->ordinal;
            without = nullptr;
        }
    }
    params->first_year = native_calendar::native_civil_date(params->begin).year;
    params->last_year = native_calendar::native_civil_date(params->last).year + 1;
    std::int64_t first_stamp = 0;
    std::int64_t last_stamp = 0;
    {
        detail::Stamps stamps(*params, false, without);
        std::int64_t stamp = 0;
        bool any = false;
        while (stamps.next(stamp)) {
            if (!any) first_stamp = stamp;
            last_stamp = stamp;
            any = true;
        }
        if (!any || stamps.failed()) return nullptr;
    }
    return detail::make_owned<detail::Source>(std::move(params), first_stamp, last_stamp);
}

inline std::shared_ptr<TimeframeAggregator::PeriodSource> make_multi_day_period_source(
        const MultiDayFeeds& feeds) {
    return make_multi_day_period_source(feeds, {});
}

}  // namespace pineforge::source
