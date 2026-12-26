#include "trading_day.hpp"

#include <pineforge/detail/store_memory.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include "bar_of_date.hpp"
#include "engine_internal.hpp"
#include "native_calendar_memo.hpp"
#include "session_grid_policy.hpp"
#include "shown_by_rows.hpp"
#include "timezone.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

namespace pineforge::internal {
namespace {
using native_calendar::SessionCalendar;
using Scope = TradingCalendarScope;
using Part = TradingDay::Part;
using Parts = TradingDay::Parts;
using By = TradingDay::By;

constexpr int most_dates = 400;      // in a row without a day whose trading can count for the next one
constexpr int most_days_ahead = 31;  // of its date on which a day can open
// Some days ahead of the last one that 64 bits can name in ms, and as many behind the first. No date beyond has a day.
constexpr std::int64_t last_date = std::numeric_limits<std::int64_t>::max() / 86'400'000 - 8;

thread_local const TradingDayScope* lent = nullptr;

// No two callers get the same one.
std::uint64_t next_mark() {
    static std::atomic<std::uint64_t> marks{0};
    return ++marks;
}

std::int64_t date_of_minute(std::int64_t minute) { return (minute - (minute % 1440 + 1440) % 1440) / 1440; }

// Whether these hours name the weekday of a date.
bool names(const SessionCalendar& hours, std::int64_t date) {
    return hours.valid() && (hours.trading_days() & (1u << (((date + 4) % 7 + 7) % 7 + 1))) != 0;
}

// A window of the hours on a trading date, in minutes since 1970 on the exchange's clock.
struct Window {
    std::int64_t from, to, late_until;
    std::int64_t counted_from;  // ahead of its opening by an `A`
    char separator;             // in front of it, none before the first one

    void move(std::int64_t minutes) {
        for (auto* const time : {&from, &to, &late_until, &counted_from}) *time += minutes;
    }
};

// Whether these hours say for each window how many days before the date it opens: by a number behind an `F`, or in an
// entry for a single weekday by any `F`. With a window over midnight that one can't be seen, for it opens on the day
// before without a word.
bool count_days_back(const SessionCalendar& hours) {
    const auto days = hours.trading_days();
    const bool one_weekday = (days & (days - 1)) == 0;
    const auto& windows = hours.windows();
    return std::any_of(windows.begin(), windows.end(), [one_weekday](const native_calendar::SessionWindow& window) {
        const bool over_midnight = window.wraps() || window.full_day();
        return window.start_day_offset() < (one_weekday && !over_midnight ? 0 : -1);
    });
}

// Calls `take` with each window of these hours on `date`. A night opens on the evening of the date `evening`, and any
// other window as many days before the date as its `F` says.
template <class Take>
void each_window(const SessionCalendar& hours, std::int64_t date, std::int64_t evening, const Take& take) {
    if (hours.all_day()) return take(Window{date * 1440, (date + 1) * 1440, (date + 1) * 1440, date * 1440, '\0'});
    const auto& windows = hours.windows();
    if (windows.empty()) return;
    const bool by_night = native_calendar::extends_past_midnight(hours);
    // Where the hours begin with an evening, each window that opens as late lies on it, too. But an `F` can lay the
    // first one on an earlier date by day, as where a Friday off trades for the Monday behind it:
    // `0845F3-1545F3U1700F3-0600F2U0845-1545`. Then a window without an `F` lies on the date itself, unless one that
    // opens sooner in the day follows: `1000F2-1300F2,1700-2100,0900-1200` has an evening in front of its morning.
    const auto& first = windows.front();
    const bool ahead_by_day = first.start_day_offset() < 0 && !first.wraps() && !first.full_day();
    for (auto at = windows.begin(); at != windows.end(); ++at) {
        const auto& window = *at;
        const int start = window.start_minutes(), before = window.start_day_offset();
        const auto sooner = [start](const auto& behind) { return behind.start_minutes() < start; };
        const bool for_the_evening = before < 0 || !ahead_by_day || std::any_of(at, windows.end(), sooner);
        const bool in_evening = by_night && before >= -1 && start >= hours.origin_minutes() && for_the_evening;
        const auto from = (in_evening ? evening : date + before) * 1440 + start;
        const auto to = from + session_grid_policy::window_minutes(window);
        const auto late_until = from + session_grid_policy::window_minutes(start, window.extended_end_minutes(), before,
                                                                           window.end_day_offset());
        const int ahead = (start - window.anchor_minutes() + 1440) % 1440;
        take(Window{from, to, std::max(to, late_until), from - ahead, window.separator_before()});
    }
}

void in_order(std::vector<Window>& windows) {
    std::stable_sort(windows.begin(), windows.end(), [](const Window& a, const Window& b) { return a.from < b.from; });
}

// All that a run is told of the days of a symbol, as it was when somebody asked last, and a number for it. Whatever
// else can say something of a day one time needs its place here and in number_of_told(), or the days stay as they were.
struct Told {
    std::uint64_t number = 0, used_at = 0;
    bool of_a_symbol = false, by_user = false, in_sessions = false, rows_ahead = false;
    SessionHolidays off;
    SessionCorrections own, by_rows;
    std::size_t days = 0;  // on the list of all trading days
    SessionDates::Values list;
    std::array<std::uint64_t, 2> number_of_list{};  // in place of the list, where a run has a limit on its memory
    std::string zones;                              // the folder of the zone data
};

// Under a limit the list lies in a file, and no copy of it may stand in memory.
std::array<std::uint64_t, 2> number_of_list(const TradingSessions& list) {
    std::array<std::uint64_t, 2> number{1, 2};
    for (const auto& [opens, closes] : list)
        for (const auto time : {opens, closes}) {
            number[0] = (number[0] ^ static_cast<std::uint64_t>(time)) * 0x9e3779b97f4a7c15u;
            number[0] ^= number[0] >> 32;
            number[1] = (number[1] + static_cast<std::uint64_t>(time)) * 0xd6e8feb86659fd93u;
            number[1] ^= number[1] >> 29;
        }
    return number;
}

// The number of what is told just now. A live run calls the engine for each row, and between two calls any of these
// lists can have changed, also in its place and without another length. Nearly always none has. So each call holds them
// against their copies once. As long as they are the same the number stays, and with it all days that rest on them.
std::uint64_t number_of_told(const std::string& tz, const std::string& session) {
    static const SymInfo nobody{};
    static const TradingSessions no_list;
    static const SessionCorrections no_dates;
    const auto* const symbol = Scope::symbol_in_force(tz, session);
    const auto* const days = symbol ? Scope::days_in_force() : nullptr;
    const auto* const openings = symbol ? Scope::openings_in_force() : nullptr;
    const auto& list = days ? *days : no_list;
    const auto& off = (symbol ? *symbol : nobody).session_holidays;
    const auto& own = (symbol ? *symbol : nobody).session_corrections;
    const auto& by_rows = openings ? openings->bars_of : no_dates;  // those of its dates that the run's own rows show
    const bool by_user = Scope::run_lists_days(tz, session);
    const bool in_sessions = symbol && trades_in_listed_sessions(symbol->type);

    // Within a call a list only grows, or another one takes its place.
    const auto place = [](const auto* first) { return reinterpret_cast<std::uintptr_t>(first); };
    using Places = std::array<std::uintptr_t, 10>;
    const Places places{place(symbol), place(list.begin()), list.size(), place(off.data()), off.size(),
                        place(own.data()), own.size(), place(by_rows.data()), by_rows.size(),
                        std::uintptr_t{by_user} * 4 + std::uintptr_t{in_sessions} * 2 + list.rows_ahead()};
    struct Seen {
        std::uint64_t call = 0, number = 0;
        Places places{};
    };
    thread_local std::array<Seen, 8> seen;
    thread_local std::size_t next = 0;
    const auto call = tz_util::ZoneRestoreScope::calendar_generation();
    if (call)
        for (const auto& one : seen)
            if (one.call == call && one.places == places) return one.number;

    thread_local std::array<Told, most_kept_symbols> kept;
    thread_local std::uint64_t clock = 0;
    const auto zones = tz_util::ZoneRestoreScope::database_root();
    const auto& memory = pineforge::detail::StoreMemory::current();
    const bool copied = !memory || !memory->limited();
    const auto listed = copied ? std::array<std::uint64_t, 2>{} : number_of_list(list);
    const auto same = [&](const Told& one) {
        return one.number && one.of_a_symbol == (symbol != nullptr) && one.by_user == by_user
            && one.in_sessions == in_sessions && one.rows_ahead == list.rows_ahead() && one.zones == zones
            && one.off == off && one.own == own && one.by_rows == by_rows && one.days == list.size()
            && one.number_of_list == listed
            // Ten years are 2,500 days, so all their bytes at once.
            && (!copied || list.empty()
                || !std::memcmp(one.list.data(), list.begin(), list.size() * sizeof(list.front())));
    };
    auto told = std::find_if(kept.begin(), kept.end(), same);
    if (told == kept.end()) {
        told = std::min_element(kept.begin(), kept.end(),
                                [](const Told& a, const Told& b) { return a.used_at < b.used_at; });
        *told = Told{next_mark(), 0, symbol != nullptr, by_user, in_sessions, list.rows_ahead(), off, own, by_rows,
                     list.size(), copied ? SessionDates::Values(list.begin(), list.end()) : SessionDates::Values{},
                     listed, std::string(zones)};
    }
    told->used_at = ++clock;
    if (call) seen[next++ % seen.size()] = {call, told->number, places};
    return told->number;
}

// What is said of a date, by the first one that speaks of it.
struct Word {
    By by = By::hours;
    bool trades = false;  // whether it is a day
    bool counts = true;   // also in runs of days
    const std::string* own = nullptr;                  // the text of its own hours
    const SessionDates::value_type* listed = nullptr;  // its row on the list of all trading days
    // Late trading that is all of the day, or on a date without a day what counts for the next one.
    Parts parts;
};

// The days of one symbol that were asked for last, each in the place of its date.
struct KeptDays {
    struct Place {
        std::optional<std::int64_t> date, usual_date, shown_date;  // of the day and of the two below it
        bool trades = false;
        TradingDay day;                      // as its own words have it: the next one can end it sooner
        std::optional<std::int64_t> behind;  // where that one opens, once somebody has asked
        std::optional<bool> covered;         // whether a later one opens ahead of it, once somebody has asked
        TradingDay usual;                    // by the hours alone
        ShownByRows shown;
        // The dates around it ask for these again and again: what is said of the date, unless it has hours of its own
        // or a row on the list, its bar on file, and its day by the text.
        std::optional<std::int64_t> said_date, bar_date, text_date;
        Word said;
        std::optional<BarOfDate> bar;
        TradingDay by_text;
    };
    // How many dates have counted by each date of a year, from its first of January on.
    struct Year {
        std::optional<std::int64_t> january;
        std::vector<int> numbers;
    };
    // The date of a row on the list of all trading days.
    struct Listed {
        std::size_t number = 0;  // of the row, from 1 on
        std::int64_t date = 0;
    };
    // What they rest on: all that the run is told, its files with a bar for each day, and its rows.
    std::uint64_t told = 0, on_file = 0, shown = 0;
    const RowsOfRun* rows = nullptr;
    std::uint64_t used_at = 0;
    std::string tz, session;
    AskedFor what = AskedFor::trading;
    std::array<Place, 64> places;
    std::array<Year, 2> years;
    std::array<Listed, 16> listed;  // the rows that were asked for last, each in the place of its number
    int days_ahead = 0;             // how many days ahead of its date any of them can open, once somebody has asked
    // The day that has opened last, up to where the next one opens.
    std::int64_t opened = 0, from = 0, until = 0;

    Place& place_of(std::int64_t date) { return places[static_cast<std::uint64_t>(date) % places.size()]; }
    void forget_days() {
        from = until = 0;
        for (auto& place : places)
            for (auto* const date : {&place.date, &place.usual_date, &place.shown_date, &place.said_date,
                                     &place.bar_date, &place.text_date}) date->reset();
        for (auto& year : years) year.january.reset();
    }
};

KeptDays& kept_days(const std::string& tz, const std::string& session, AskedFor what) {
    thread_local std::vector<std::unique_ptr<KeptDays>> kept;
    thread_local std::uint64_t clock = 0;
    const auto told = number_of_told(tz, session);
    const auto on_file = bar_of_date_mark(tz, session), shown = shown_by_rows_mark(tz, session);
    const auto* const rows = Scope::rows_in_force();
    KeptDays *days = nullptr, *spare = nullptr;
    for (const auto& one : kept) {
        if (one->told == told && one->on_file == on_file && one->what == what && one->tz == tz
            && one->session == session) {
            if (one->shown == shown) {
                one->used_at = ++clock;
                return *one;
            }
            if (rows && one->rows == rows) days = one.get();
        }
        if (!spare || one->used_at < spare->used_at) spare = one.get();
    }
    if (!days) {
        days = kept.size() < most_kept_symbols ? kept.emplace_back(std::make_unique<KeptDays>()).get() : spare;
        days->told = told;
        days->on_file = on_file;
        days->rows = rows;
        days->tz = tz;
        days->session = session;
        days->what = what;
        days->listed = {};
        days->days_ahead = 0;
    }
    // A row that has come can only change the days themselves. What is told of them stays as it was read.
    days->forget_days();
    days->shown = shown;
    days->used_at = ++clock;
    return *days;
}

// All days of a symbol, out of what the run knows of it. The first one that speaks of a date is right: hours of the
// date alone, a day off, the list of all trading days, the exchange's bars on file, the rows of the run, the text of
// the hours. What trades on a date without a day of its own counts for the next day, and is a part of it.
//
// Nothing here asks a function that gives a day itself, for those are to ask here.
class DaysOfRun {
public:
    DaysOfRun(const std::string& tz, const std::string& session, AskedFor what = AskedFor::trading)
        : tz_(tz), session_(session), symbol_(Scope::symbol_in_force(tz, session)),
          list_(symbol_ ? Scope::days_in_force() : nullptr), told_(Scope::run_lists_days(tz, session)),
          has_rows_(symbol_ && Scope::rows_in_force()), has_file_(bar_of_date_mark(tz, session) != 0),
          what_(list_ && !list_->empty() ? what : AskedFor::trading), kept_(kept_days(tz, session, what_)) {
        if (list_ && list_->empty()) list_ = nullptr;
    }

    std::optional<TradingDay> at(std::int64_t ms) {
        if ((ms < kept_.from || kept_.until <= ms) && !find(ms)) return std::nullopt;
        auto day = of(kept_.opened);
        // Where nobody has shown any rows, whoever asks for a moment has one there. A single one right at the close is
        // the print of this day.
        if (symbol_ && !has_rows_ && day && !day->trades_at(ms) && ms != day->closes)
            if (auto shown = day_shown_at(ms)) return shown;
        return day;
    }

    std::optional<TradingDay> of(std::int64_t date) {
        const auto* const own = own_day(date);
        if (!own) return std::nullopt;
        auto day = *own;
        auto behind = kept_.place_of(date).behind;
        if (!behind) {
            const auto next_date = next(date + 1, 1);
            behind = next_date ? own_day(*next_date)->opens : std::numeric_limits<std::int64_t>::max();
            (void)own_day(date);  // a search over many dates can have taken its place
            kept_.place_of(date).behind = behind;
        }
        end_at(day, *behind);
        return day;
    }

    // A moment can show a day of a date that has none by itself (day_shown_at). It counts behind the last one.
    int number(const TradingDay& day) {
        return day.counts ? number_of(day.date) + !own_day(day.date) : 0;
    }

    Unchanged unchanged(std::int64_t ms) {
        const auto today = local_date(ms);
        Unchanged time{ms_of(today * 1440), ms_of((today + 1) * 1440)};
        const bool by_moment = symbol_ && !has_rows_;
        if (by_moment || time.until - time.from != 86'400'000 || !time.holds(ms)) return {ms, ms};
        const auto edge = [&](std::int64_t at) {
            if (at > ms) time.until = std::min(time.until, at);
            else time.from = std::max(time.from, at);
        };
        const auto day = at(ms);
        if (day)
            for (const auto& part : day->parts) {
                edge(part.from);
                edge(part.to);
            }
        if (const auto behind = next(day ? day->date + 1 : today, 1)) edge(own_day(*behind)->opens);
        // By the hours alone each moment has a date as well, whatever is told: by their windows on every date, for a
        // date that they leave out has those of the last one in front of it. A night can lie on an evening up to a week
        // ahead of its date, or as many days as the hours say.
        const auto* const calendar = text();
        const bool nights = calendar && !calendar->every_schedule([](const SessionCalendar& hours) {
            return !native_calendar::extends_past_midnight(hours);
        });
        const auto last = today + (nights ? std::max(7, days_written(session_)) : 0);
        for (auto date = today; date <= last; ++date)
            for (const auto evening : {evening_of(date), date - 1})
                for (const auto& window : windows_on(date, evening))
                    for (const auto minute : {window.from, window.to})
                        if (date_of_minute(minute) == today) edge(ms_of(minute));
        return time;
    }

    // The first date from `date` on that has a day, or back from it with a `step` of -1. The hours repeat each week, so
    // beyond a week without a day it can only be a date that somebody names.
    std::optional<std::int64_t> next(std::int64_t date, int step) {
        for (int looked_at = 0; -last_date <= date && date <= last_date; date += step) {
            if (own_day(date)) return date;
            if (++looked_at < 8) continue;
            const auto named = next_with_hours(date, step);
            if (!named) break;
            date = *named - step;
            looked_at = 0;
        }
        return std::nullopt;
    }

    bool is_named(std::int64_t date) const {
        const auto* const hours = text();
        return hours && names(hours->on_day(date), date);
    }
    std::int64_t date_at(std::int64_t ms) const { return local_date(ms); }
    // When the usual hours open the date on which this moment lies, whatever weekday it is. None if they say nothing.
    std::optional<std::int64_t> usual_opening(std::int64_t ms) const {
        const auto date = local_date(ms);
        const auto day = day_of(date, windows_on(date, date - 1));
        return day.parts.empty() ? std::nullopt : std::optional(day.opens);
    }

private:
    // The first date behind this one, or with a `step` of -1 the last one before it, on which the usual hours can
    // trade, or that has hours of its own or a row on the list. Hours that change on a date can leave out years.
    std::optional<std::int64_t> next_with_hours(std::int64_t date, int step) const {
        const auto* const calendar = text();
        if (calendar && !calendar->dated()) return date + step;
        std::optional<std::int64_t> found;
        const auto take = [&](std::int64_t one) {
            if ((one - date) * step > 0 && (!found || (*found - one) * step > 0)) found = one;
        };
        if (calendar && step > 0) {
            if (const auto named = native_calendar::named_date_from(*calendar, date + 1)) take(*named);
        } else if (calendar) {
            // In the week behind the last hours a Saturday can have traded.
            const auto named = native_calendar::named_date_before(*calendar, date);
            if (named) take(std::min(*named + 7, date - 1));
        }
        if (symbol_)
            for (const auto& [key, hours] : symbol_->session_corrections)
                take(native_calendar::native_civil_days(key / 10000, key / 100 % 100, key % 100));
        if (list_) {
            const auto* const row = listed_from(step > 0 ? date + 1 : date);
            if (step > 0 && row != list_->end()) take(date_of_listed(*row));
            if (step < 0 && row != list_->begin()) take(date_of_listed(row[-1]));
        }
        return found;
    }

    std::int64_t ms_of(std::int64_t minute) const { return wall_minute_ms(minute, tz_); }
    std::int64_t minute_of(std::int64_t ms) const {
        std::tm local{};
        decompose_ms_local(ms, tz_, local);
        return native_calendar::native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday) * 1440
            + local.tm_hour * 60 + local.tm_min;
    }
    std::int64_t local_date(std::int64_t ms) const { return date_of_minute(minute_of(ms)); }
    // Any other text that is read can end the loan of a calendar, so it is asked for anew each time. To read one takes
    // the file of the zone. Where that can't be opened for want of memory or of a file descriptor, the look at the zone
    // throws. Taken for an unknown zone it would have no days, and the run would go on and say nothing.
    const SessionCalendar* read(const std::string& hours) const {
        const auto* const calendar = native_calendar::kept_calendar(hours, tz_);
        return calendar || !native_calendar::timezone_lookup_accepted(tz_)
            ? calendar : native_calendar::kept_calendar(hours, tz_);
    }
    const SessionCalendar* text() const { return read(session_); }
    const SessionCalendar* own_text(const std::string& hours, std::int64_t date) const {
        (void)text();  // whoever asks for a day can hold the symbol's own hours, so their loan must not end here
        return read(native_calendar::hours_of_date(hours, date));
    }
    // The entry of a date. A weekday that no entry names takes the one of the last date before it.
    static const SessionCalendar& entry_of(const SessionCalendar& calendar, std::int64_t date) {
        auto entry = date;
        while (entry > date - 7 && !calendar.on_day(entry).valid()) --entry;
        return calendar.on_day(entry);
    }

    // What the user has told of a date, with the hours or the list, before anybody else is asked.
    Word told_of(std::int64_t date, bool& off) const {
        Word word;
        off = false;
        if (symbol_) {
            const auto civil = native_calendar::native_civil_date(date);
            const auto key = static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
            const auto has_key = [key](const auto& row) { return row.first == key; };
            const auto& rows = symbol_->session_corrections;
            const auto row = std::find_if(rows.begin(), rows.end(), has_key);
            // Some of them come from the run's own rows, and these speak for themselves further down. A text that
            // can't be read leaves the date to the others.
            const auto* const openings = Scope::openings_in_force();
            const bool by_user = row != rows.end()
                && !(openings && std::any_of(openings->bars_of.begin(), openings->bars_of.end(), has_key));
            if (const auto* const own = by_user ? own_text(row->second, date) : nullptr) {
                // Without any hours it is a day off, and so it is if they name weekdays and not the one of this date.
                const auto& hours = own->on_day(date);
                off = !hours.day_mask() || (hours.declared_days() && !names(hours, date));
                if (off) return word;
                word.by = By::own_hours;
                word.own = &row->second;
                word.trades = true;
                return word;
            }
            const auto& days_off = symbol_->session_holidays;
            off = std::find(days_off.begin(), days_off.end(), key) != days_off.end();
        }
        if (list_ && !off) {
            const auto [listed, reached] = on_list(date);
            if (listed) {
                word.by = By::list;
                word.listed = listed;
                word.trades = true;
                return word;
            }
            off = reached;
        }
        return word;
    }

    // Keeps an answer about a date in its place, unless a moment that is taken for a row has a share in it.
    template <class Answer>
    void keep(std::int64_t date, const Answer& answer, std::optional<std::int64_t>& its_date, Answer& its) const {
        if (moment_) return;
        its_date.reset();  // a copy that fails leaves none
        its = answer;
        its_date = date;
    }

    Word said_of(std::int64_t date) {
        if (date < -last_date || date > last_date) return {};
        auto& place = kept_.place_of(date);
        if (place.said_date == date && !moment_) {
            // Another date can have taken the place of the hours that the rows gave this one (take_hours_with_rows).
            if (has_rows_ && place.shown_date != date) (void)rows_on(date);
            return place.said;
        }
        bool off = false;
        auto word = told_of(date, off);
        // These two point into what the run is told, and by the next question that can lie elsewhere.
        if (word.own || word.listed) return word;
        const auto rows = rows_on(date);
        if (rows.late_alone) {
            word.by = By::rows;
            word.trades = true;
            word.counts = told_ && !off;
            word.parts.push_back(*rows.late_alone);
        } else if (off) {
            on_day_off(date, rows, word);
        } else if (is_named(date)) {
            on_weekday(date, rows, word);
        } else {
            on_free_date(date, rows, word);
        }
        keep(date, word, place.said_date, place.said);
        return word;
    }

    // A date that the run was told is off, or that the list of all trading days passes over.
    void on_day_off(std::int64_t date, const ShownByRows& rows, Word& word) {
        if (rows.traded.empty()) return;
        // With a bar of its own on file it is a day all the same, but not in runs of days.
        if (has_own_bar(date)) {
            word.by = By::file;
            word.trades = true;
            word.counts = false;
            return;
        }
        word.parts = rows.traded;
        const auto* const calendar = text();
        if (!calendar || native_calendar::extends_past_midnight(entry_of(*calendar, date))) return;
        // On hours within one date the next day opens with the first part of this one, also if nobody traded there.
        Parts parts;
        for (const auto& part : usual_day(date).parts)
            if (part.from <= rows.traded.back().from) parts.push_back(part);
        word.parts = parts;
    }

    // A date that the hours name, and of which the user has told nothing.
    void on_weekday(std::int64_t date, const ShownByRows& rows, Word& word) {
        word.trades = true;
        // Where nothing tells a day off, a weekday on which nobody trades is a day like the others.
        const bool counts = symbol_ && (told_ || !shows_days_off(date));
        if (counts && rows.traded.empty()) return;
        // Only the night in front of it has traded. So the date is off, and its night counts for the next day.
        const bool night_alone = rows.all_known && !rows.traded.empty() && !rows.by_day.value_or(true);
        if (const auto bar = bar_of(date)) {
            word.by = By::file;
            // Which date the last bar on file has only the rows can tell.
            if (!goes_on(date, bar->bar).value_or(night_alone)) return;
            // It is one day with a later date, and that one has its trading.
            word.trades = false;
            if (bar->opens_here) word.parts.push_back(day_of(date, windows_by_text(date)).parts.front());
            for (const auto& part : rows.traded)
                if (word.parts.empty() || word.parts.back().from < part.from) word.parts.push_back(part);
            return;
        }
        if (night_alone && !told_) {
            word.by = By::rows;
            word.trades = false;
            word.parts = rows.traded;
            return;
        }
        // Nobody has traded, and nobody has said that it is off. A week opens with it all the same.
        word.counts = counts || !rows.all_known || !rows.traded.empty() || trades_in_front(date);
    }

    // A date that the hours leave out, such as a Saturday.
    void on_free_date(std::int64_t date, const ShownByRows& rows, Word& word) {
        const auto bar = bar_of(date);
        const auto joined = bar ? goes_on(date, bar->bar) : std::nullopt;
        // Which date the last bar on file has only the rows can tell: this one, if they trade by day.
        if (joined ? !*joined : bar && rows.by_day.value_or(false)) {
            word.by = By::file;
            word.trades = true;
            return;
        }
        if (rows.traded.empty()) return;
        // A Friday's evening is a part of the Saturday behind it by the clock, and the text counts it for Monday.
        const auto next = next_named(date);
        const auto traded = beside(day_of(next, windows_by_text(next)).parts, rows.traded);
        if (traded.empty()) return;
        // Where the next day has a night in front of it, it goes on into that day.
        if (joined || native_calendar::has_split_night(entry_of(*text(), next))) {
            word.parts = traded;
        } else {
            word.by = By::rows;
            word.trades = true;
        }
    }

    // Whether the bars tell the days off, so that a weekday without any is one. Of some kinds of symbols they don't,
    // nor on hours that leave no close between two days.
    bool shows_days_off(std::int64_t date) const {
        const auto* const calendar = text();
        if (!symbol_ || !calendar || !trades_in_listed_sessions(symbol_->type)) return false;
        const auto& hours = entry_of(*calendar, date);
        return !hours.all_day() && !native_calendar::fills_the_day(hours);
    }
    bool trades_in_front(std::int64_t date) {
        for (auto before = date - 1; before > date - 7 && !is_named(before); --before)
            if (const auto word = said_of(before); !word.trades && !word.parts.empty()) return true;
        return false;
    }
    std::int64_t next_named(std::int64_t date) const {
        auto next = date + 1;
        while (next < date + 7 && !is_named(next)) ++next;
        return next;
    }
    // Those of the parts that lie beside the ones that a day has already.
    static Parts beside(const Parts& taken, const Parts& parts) {
        Parts left;
        for (const auto& part : parts)
            if (std::none_of(taken.begin(), taken.end(),
                             [&](const Part& one) { return one.from < part.to && part.from < one.to; }))
                left.push_back(part);
        return left;
    }

    // The row of a date on the list of all trading days, and whether the list says anything of it: it speaks for all
    // dates from its first one to its last one.
    std::pair<const SessionDates::value_type*, bool> on_list(std::int64_t date) const {
        const auto* const row = listed_from(date);
        if (row == list_->end()) return {nullptr, false};
        if (date_of_listed(*row) == date) return {row, true};
        return {nullptr, row != list_->begin()};
    }
    // Its first row that has this date or a later one. A day closes on its own date or, as a Friday's night that counts
    // for Monday, in the week before it. So few rows have to be asked for their dates, and those of a long list aren't
    // kept.
    const SessionDates::value_type* listed_from(std::int64_t date) const {
        const auto midnight = ms_of(date * 1440);
        const auto* row = std::partition_point(list_->begin(), list_->end(),
                                               [midnight](const auto& day) { return day.second <= midnight; });
        while (row != list_->begin() && date <= date_of_listed(row[-1])) --row;
        while (row != list_->end() && date_of_listed(*row) < date) ++row;
        return row;
    }
    std::int64_t date_of_listed(const SessionDates::value_type& listed) const {
        const auto number = static_cast<std::size_t>(&listed - list_->begin()) + 1;
        auto& place = kept_.listed[number % kept_.listed.size()];
        if (place.number != number) place = {number, date_from_hours(listed)};
        return place.date;
    }
    // The first date whose usual hours hold the last moment of a listed day, as Monday's do for a Friday's night, else
    // the date on which it closes.
    std::int64_t date_from_hours(const SessionDates::value_type& listed) const {
        const auto last = listed.second - 1, closes = local_date(last);
        for (auto date = closes; date < closes + 7; ++date) {
            if (!is_named(date)) continue;
            for (const auto evening : {evening_of(date), date - 1})
                for (const auto& window : windows_on(date, evening))
                    if (ms_of(window.from) <= last && last < ms_of(window.to)) return date;
            if (date > closes) break;  // the nights of later dates open later still
        }
        return closes;
    }

    // What the rows show of a date.
    const ShownByRows& rows_on(std::int64_t date) {
        static const ShownByRows nothing;
        if (!has_rows_) {
            if (!moment_) return nothing;
            by_moment_ = {};
            const auto day = day_by_hours(date, {});
            if (const auto* const part = day.part_at(*moment_)) by_moment_.traded.push_back(*part);
            return by_moment_;
        }
        if (!Scope::rows_in_force()->width_ms) return nothing;  // there are none that are shorter than a day
        auto& place = kept_.place_of(date);
        if (place.shown_date == date) return place.shown;
        const bool named = is_named(date);
        if (!named) take_hours_with_rows(date);
        // The day that ends in front of it. A single row at its close is the print there.
        auto before = date - 1;
        while (named && before > date - 7 && !is_named(before)) --before;
        auto shown = shown_by_rows(usual_day(before), usual_day(date), usual_day(date + 1), tz_, session_);
        const auto evening = named ? evening_of(date) : date - 1;
        if (evening < date - 1 && !shown.night_right_before.value_or(false)) {
            // Its night isn't the one right before it.
            const auto right_before = shown.night_right_before;
            const auto day = day_of(date, windows_on(date, evening));
            shown = shown_by_rows(usual_day(before), day, usual_day(date + 1), tz_, session_);
            shown.night_right_before = right_before;
        }
        if (!named && shown.by_day.value_or(false) && in_night_of_next(date)) shown.by_day = false;
        place.shown = std::move(shown);
        place.shown_date = date;
        return place.shown;
    }
    // Whether all rows on a date that the hours leave out, such as a Saturday, lie in the night with which the next one
    // opens on the evening before it, as Monday does by 1700F3-0700F2,0900-1600:2. Where the other weekdays trade in
    // one piece, as 1700-1600, that night looks like trading by day on the Saturday. It is Monday's all the same, also
    // if nobody trades on that date.
    bool in_night_of_next(std::int64_t date) {
        const auto* const calendar = text();
        const auto next = next_named(date);
        if (!calendar || !native_calendar::has_split_night(entry_of(*calendar, next))) return false;
        auto night = day_of(next, windows_by_text(next));
        TradingDay left;
        left.date = date;
        for (const auto& part : usual_day(date).parts) {
            auto from = part.from;
            for (const auto& taken : night.parts) {
                if (taken.to <= from || part.to <= taken.from) continue;
                if (from < taken.from) left.parts.push_back({from, taken.from, taken.from, from, Part::Begins::anew});
                from = night.closes = taken.to;  // a single row there is the print at its close
            }
            if (from < part.to) left.parts.push_back({from, part.to, part.late_until, from, Part::Begins::anew});
        }
        if (left.parts.empty()) return true;
        left.opens = left.parts.front().from;
        left.closes = left.parts.back().to;
        return shown_by_rows(night, left, usual_day(date + 1), tz_, session_).traded.empty();
    }
    // A date that no entry names, such as a Saturday, has the hours of the last date before it whose entry holds all
    // that the rows show. So beside a short Friday it can trade as long as a Thursday. If none holds it, the date
    // trades as long as its rows.
    void take_hours_with_rows(std::int64_t date) {
        if (const auto* const calendar = text(); !calendar || !calendar->dated()) return;
        std::vector<TradingDay> days;
        std::vector<std::int64_t> edges;
        for (auto entry = date - 1; entry > date - 8; --entry) {
            if (!is_named(entry) || count_days_back(text()->on_day(entry))) continue;
            days.push_back(day_of(date, windows_on(date, date - 1, entry)));
            for (const auto& part : days.back().parts) edges.insert(edges.end(), {part.from, part.to});
        }
        if (days.empty()) return;
        std::sort(edges.begin(), edges.end());
        const auto hold = [](const Parts& parts, const Part& piece) {
            return std::any_of(parts.begin(), parts.end(),
                               [&](const Part& part) { return part.from <= piece.from && piece.to <= part.to; });
        };
        // All that any of them has, cut wherever one of them opens or closes.
        TradingDay all;
        all.date = date;
        for (std::size_t edge = 1; edge < edges.size(); ++edge) {
            const auto from = edges[edge - 1], to = edges[edge];
            const Part piece{from, to, to, from, Part::Begins::anew};
            if (from < to && std::any_of(days.begin(), days.end(),
                                         [&](const TradingDay& day) { return hold(day.parts, piece); }))
                all.parts.push_back(piece);
        }
        all.opens = all.parts.front().from;
        all.closes = all.parts.back().to;
        const auto traded = shown_by_rows(usual_day(date - 1), all, usual_day(date + 1), tz_, session_).traded;
        const auto holds_all = [&](const TradingDay& day) {
            return std::all_of(traded.begin(), traded.end(), [&](const Part& piece) { return hold(day.parts, piece); });
        };
        auto& place = kept_.place_of(date);
        place.usual_date = date;
        const auto day = std::find_if(days.begin(), days.end(), holds_all);
        if (day != days.end()) {
            place.usual = *day;
            return;
        }
        std::vector<Part> parts;
        for (const auto& piece : traded) {
            if (parts.empty() || parts.back().to < piece.from) parts.push_back(piece);
            else parts.back().to = parts.back().late_until = piece.to;
        }
        place.usual = {};
        place.usual.date = date;
        place.usual.opens = parts.front().from;
        place.usual.closes = parts.back().to;
        for (const auto& part : parts) place.usual.parts.push_back(part);
    }

    // The bar on file that holds a date.
    std::optional<BarOfDate> bar_of(std::int64_t date) {
        if (!has_file_) return std::nullopt;
        auto& place = kept_.place_of(date);
        if (place.bar_date == date && !moment_) return place.bar;
        bool off = false;
        const auto day = day_by_hours(date, told_of(date, off));
        std::optional<BarOfDate> bar;
        if (!day.parts.empty()) {
            auto front_closes = std::numeric_limits<std::int64_t>::min();
            if (const auto before = neighbour(date, -1)) front_closes = close_of(*before, told_of(*before, off));
            bar = bar_of_date(day, front_closes, rows_on(date).by_day, tz_, session_);
        }
        keep(date, bar, place.bar_date, place.bar);
        return bar;
    }
    // The next date to which a bar can belong, or with a `step` of -1 the last one before: one that the user or the
    // hours name, or that rows show by day.
    std::optional<std::int64_t> neighbour(std::int64_t date, int step) {
        for (auto one = date + step; one != date + 10 * step; one += step) {
            bool off = false;
            const auto told = told_of(one, off);
            if (off) continue;
            if (told.own || told.listed || is_named(one) || rows_on(one).by_day.value_or(false)) return one;
        }
        return std::nullopt;
    }
    // Whether the next date has this bar as well. It can even have one ahead of it, and that one holds both dates then.
    // A date on which nobody trades by day only seems to have the bar behind this one, and a later date can still have
    // this one. None if the next date has no bar, for then nobody knows it yet.
    std::optional<bool> goes_on(std::int64_t date, std::size_t bar) {
        std::optional<bool> on;
        for (auto next = neighbour(date, 1); next; next = neighbour(*next, 1)) {
            const auto its = bar_of(*next);
            if (!its) break;
            on = its->bar <= bar;
            if (its->bar != bar + 1 || rows_on(*next).by_day.value_or(true)) break;
        }
        return on;
    }
    bool has_own_bar(std::int64_t date) {
        const auto bar = bar_of(date);
        if (!bar || goes_on(date, bar->bar).value_or(true)) return false;
        const auto before = neighbour(date, -1);
        const auto its = before ? bar_of(*before) : std::nullopt;
        return !its || its->bar != bar->bar;
    }

    // The evening on which the text puts the night of a date: that of the last date before it that the hours name, as a
    // Friday's for Monday. It is the evening right before the date where nothing in the text tells which evenings
    // trade, and where the text counts the days itself.
    std::int64_t evening_of(std::int64_t date) const {
        const auto* const calendar = text();
        auto evening = date - 1;
        if (!calendar) return evening;
        const auto& hours = entry_of(*calendar, date);
        if (native_calendar::masks_window_opens(hours) && !count_days_back(hours))
            while (evening > date - 7 && !names(calendar->on_day(evening), evening)) --evening;
        return evening;
    }
    // The windows of the usual hours on a date, in order of time, with its night on the evening of the date `evening`.
    std::vector<Window> windows_on(std::int64_t date, std::int64_t evening) const {
        return windows_on(date, evening, date);
    }
    // The same by the entry of another date.
    std::vector<Window> windows_on(std::int64_t date, std::int64_t evening, std::int64_t entry) const {
        std::vector<Window> windows;
        const auto* const calendar = text();
        if (!calendar) return windows;
        const auto& hours = entry_of(*calendar, entry);
        if (hours.valid()) each_window(hours, date, evening, [&](const Window& window) { windows.push_back(window); });
        in_order(windows);
        return windows;
    }
    // The same with the night on the evening on which it trades: the rows show it, or else the stamps on file. If
    // neither does, and the text has both a Friday's evening and a Sunday's in front of a Monday, then on both.
    std::vector<Window> windows_by_text(std::int64_t date) {
        const auto evening = evening_of(date);
        if (evening == date - 1) return windows_on(date, evening);
        auto right_before = has_rows_ ? rows_on(date).night_right_before : std::nullopt;
        if (!right_before && has_file_) right_before = night_right_before_on_file(date, tz_, session_);
        auto windows = windows_on(date, right_before.value_or(false) ? date - 1 : evening);
        const auto* const calendar = text();
        if (right_before || !native_calendar::opens_both_evenings(entry_of(*calendar, date))) return windows;
        for (const auto& window : windows_on(date, date - 1))
            if (date_of_minute(window.from) < date) windows.push_back(window);
        in_order(windows);
        return windows;
    }
    std::vector<Window> windows_of(std::int64_t date, const Word& word) {
        if (!word.own) return windows_by_text(date);
        // Hours of a date alone open each night on the evening before it, but for those with a number.
        std::vector<Window> windows;
        if (const auto* const hours = own_text(*word.own, date))
            each_window(hours->on_day(date), date, date - 1, [&](const Window& window) { windows.push_back(window); });
        in_order(windows);
        return windows;
    }
    // What the hours make of a date by itself, its own ones or the usual ones.
    TradingDay day_by_hours(std::int64_t date, const Word& word) {
        if (word.own) return day_of(date, windows_of(date, word));
        if (!is_named(date)) return usual_day(date);
        auto& place = kept_.place_of(date);
        if (place.text_date == date) return place.by_text;
        const auto day = day_of(date, windows_by_text(date));
        keep(date, day, place.text_date, place.by_text);
        return day;
    }
    std::int64_t close_of(std::int64_t date, const Word& word) {
        return word.listed ? word.listed->second : day_by_hours(date, word).closes;
    }

    // The day that these windows make of a date.
    TradingDay day_of(std::int64_t date, const std::vector<Window>& windows) const {
        TradingDay day;
        day.date = date;
        if (windows.empty()) return day;
        day.opens = day.closes = ms_of(windows.front().from);
        for (const auto& window : windows) day.closes = std::max(day.closes, ms_of(window.to));
        for (const auto& window : windows) add(day, window);
        return day;
    }
    // What the hours alone make of a date, whatever weekday it is, with its night on the evening right before it.
    const TradingDay& usual_day(std::int64_t date) {
        auto& place = kept_.place_of(date);
        if (place.usual_date != date) {
            place.usual = day_of(date, windows_on(date, date - 1));
            place.usual_date = date;
            // The rows can have given other hours to the date that was here (take_hours_with_rows).
            place.shown_date.reset();
        }
        return place.usual;
    }

    // The day of a date by its own words, or null if the date has none. The next one can still end it sooner. Where a
    // later one opens ahead of it, by hours of its own or by the list, nothing is left of it, and it is no day.
    const TradingDay* own_day(std::int64_t date) {
        const auto* const day = day_alone(date);
        if (!day) return nullptr;
        auto& covered = kept_.place_of(date).covered;
        if (!covered) {
            // The answer is kept once it is whole: the zone data for a later day can fail to come.
            bool taken = false;
            auto last = date + most_days_ahead;
            for (auto later = date + 1; later <= last && !taken; ++later) {
                const auto* const its = day_alone(later);
                if (!its) continue;
                taken = its->opens <= day->opens;
                last = std::min(last, date + days_ahead());  // behind the next day few can open so early
            }
            covered = taken;
        }
        return *covered ? nullptr : day;
    }
    // How many days ahead of its date any day can open: any number on the list, else what is written behind an `F`.
    int days_ahead() const {
        auto& most = kept_.days_ahead;
        if (most) return most;
        most = std::max(list_ ? most_days_ahead : 1, days_written(session_));
        if (symbol_)
            for (const auto& row : symbol_->session_corrections) most = std::max(most, days_written(row.second));
        return most;
    }
    static int days_written(const std::string& hours) {
        long most = 0;
        for (auto at = hours.find('F'); at != hours.npos; at = hours.find('F', at + 1))
            most = std::max(most, std::strtol(hours.c_str() + at + 1, nullptr, 10));
        return static_cast<int>(std::min<long>(most, most_days_ahead));
    }
    // The same without a look at any later date.
    const TradingDay* day_alone(std::int64_t date) {
        auto& place = kept_.place_of(date);
        if (place.date != date) {
            auto made = make(date);
            place.date = date;
            place.behind.reset();
            place.covered.reset();
            place.trades = made.has_value();
            if (made) place.day = std::move(*made);
        }
        return place.trades ? &place.day : nullptr;
    }
    std::optional<TradingDay> make(std::int64_t date) {
        const auto word = said_of(date);
        if (!word.trades) return std::nullopt;
        TradingDay day;
        if (!word.parts.empty()) {
            day.parts = word.parts;
            day.opens = day.parts.front().from;
            day.closes = day.parts.back().to;
        } else if (word.listed) {
            auto windows = windows_of(date, word);
            open_with(date, windows, word.listed->first);
            if (what_ == AskedFor::bars && has_usual_hours(date) && !windows.empty()) {
                // A window of the text that is over ahead of the listed opening is no part of the day, such as a
                // Monday's night on Friday's evening. A listed Saturday can trade in between.
                const auto first = std::find_if(windows.begin(), windows.end(), [&](const Window& window) {
                    return word.listed->first < ms_of(window.to);
                });
                if (first != windows.end()) windows.erase(windows.begin(), first);
                day = day_of(date, windows);
            } else {
                day.opens = word.listed->first;
                day.closes = word.listed->second;
                for (const auto& window : windows) add(day, window);
                fill(day);
            }
        } else if (!word.own && !is_named(date)) {
            day = usual_day(date);
        } else {
            auto windows = windows_of(date, word);
            if (!word.own) yield_to_date_before(date, windows);
            day = day_of(date, windows);
        }
        if (day.parts.empty()) return std::nullopt;
        day.date = date;
        day.by = word.by;
        day.counts = word.counts;
        const auto own = day.parts;
        std::vector<Parts> passed;
        bool untold = false;  // whether the rows alone show that a date in front has no day
        auto over = std::numeric_limits<std::int64_t>::min();
        for (auto before = date - 1; before > date - most_dates; --before) {
            const auto front = said_of(before);
            if (front.trades) {
                if (!passed.empty()) over = close_of(before, front);
                break;
            }
            if (front.parts.empty()) continue;
            passed.push_back(front.parts);
            untold = untold || front.by == By::rows;
        }
        // The text can put a night ahead of the last day in front that trades. Such a night is no part of this day.
        for (const auto& parts : passed) take(day, own, parts_from(parts, over));
        // Behind a night by itself of which nobody has told, the evening opens a session as every other one does. The
        // date can have been off, and a storm can have kept its market shut by day: the rows look the same.
        if (!untold) go_on_over_nights(day);
        return day;
    }
    // Whether the bars of a chart on this date count by the usual hours. On one that these leave out, as a Saturday,
    // they do so unless a night stands apart ahead of the day. Then only the list tells whether that one trades.
    bool has_usual_hours(std::int64_t date) const {
        const auto* const calendar = text();
        return calendar && (is_named(date) || !native_calendar::first_day_part(entry_of(*calendar, date)));
    }
    static Parts parts_from(const Parts& parts, std::int64_t ms) {
        Parts left;
        for (const auto& part : parts)
            if (part.from >= ms) left.push_back(part);
        return left;
    }
    // The list gives a date all of its hours, also where the text has other ones.
    static void fill(TradingDay& day) {
        Parts parts;
        if (day.parts.empty()) parts.push_back({day.opens, day.closes, day.closes, day.opens, Part::Begins::anew});
        for (std::size_t place = 0; place < day.parts.size(); ++place) {
            auto part = day.parts[place];
            if (!place && part.from > day.opens) part.from = part.counted_from = day.opens;
            if (place + 1 == day.parts.size() && part.to < day.closes) part.to = part.late_until = day.closes;
            parts.push_back(part);
        }
        day.parts = parts;
    }

    // A date in front with hours of its own can have taken a window that the text counts for this one, as a Saturday
    // has taken Friday's evening. What trades in the evening goes to that of this date then, for it has one like any
    // other trading date. A window that trades by day is gone.
    void yield_to_date_before(std::int64_t date, std::vector<Window>& windows) {
        auto before = date - 1;
        Word word;
        while (before > date - 7 && !(word = said_of(before)).trades) --before;
        // By the hours alone no two dates have the same window. Only a date with a word of its own, or one that the
        // hours leave out, can take one.
        if (!word.trades || word.by == By::rows || (!word.own && !word.listed && is_named(before))) return;
        const auto closes = close_of(before, word);
        const auto taken = [&](const Window& window) {
            return date_of_minute(window.from) <= before && ms_of(window.from) < closes;
        };
        for (auto& window : windows) {
            if (!taken(window)) continue;
            window.move((before - date_of_minute(window.from)) * 1440);
            // That date can trade on into its own evening. The night opens behind it then.
            if (taken(window) && date_of_minute(window.to - 1) > before)
                window.from = window.counted_from = minute_of(closes);
        }
        windows.erase(std::remove_if(windows.begin(), windows.end(), taken), windows.end());
        in_order(windows);
    }
    // The list can open a day on another evening than the text does: on a later one, or over a day off on an earlier
    // one. The night goes there. Of several windows with its clock those ahead of that evening go, or else the first.
    // If the rows show that it has traded on its own evening, too, it is on both.
    void open_with(std::int64_t date, std::vector<Window>& windows, std::int64_t opens) {
        const auto* const calendar = text();
        if (!calendar || windows.empty() || ms_of(windows.front().from) == opens) return;
        const auto& hours = entry_of(*calendar, date);
        if (hours.all_day()) return;  // such a text says nothing of the dates in a row
        if (ms_of(windows.front().from) > opens && !native_calendar::first_day_part(hours))
            return add_dates_in_front(date, windows, opens);
        const auto evening = local_date(opens);
        for (auto& window : windows) {
            const auto by = (evening - date_of_minute(window.from)) * 1440;
            if (ms_of(window.from + by) != opens) continue;
            const auto usual = window;
            window.move(by);
            if (by > 0) continue;
            const auto& traded = rows_on(date).traded;
            if (by < 0 && std::any_of(traded.begin(), traded.end(), [&](const Part& part) {
                    return part.from < ms_of(usual.to) && ms_of(usual.from) < part.to;
                }))
                windows.push_back(usual);
            break;
        }
        in_order(windows);
    }
    // A row of the list can hold several dates, such as a holiday and the day for which it trades. Unless a night
    // stands apart from the day, each of them has the windows of its own hours there. It holds those that open on the
    // date of its opening or later.
    void add_dates_in_front(std::int64_t date, std::vector<Window>& windows, std::int64_t opens) {
        const auto first = local_date(opens);
        for (auto one = date - 1; one > date - most_days_ahead; --one) {
            bool off = false;
            const auto told = told_of(one, off);
            if (told.listed) break;
            if (!told.own && !is_named(one)) continue;
            const auto its = windows_of(one, told);
            if (its.empty() || date_of_minute(its.front().from) < first) break;
            windows.insert(windows.end(), its.begin(), its.end());
        }
        in_order(windows);
    }

    void add(TradingDay& day, const Window& window) const {
        const auto usual_end = ms_of(window.to), to = std::min(usual_end, day.closes);
        const auto free = day.parts.empty() ? day.opens : day.parts.back().to;
        const auto from = std::max(ms_of(window.from), free);
        if (from >= to) return;
        Part part{from, to, to == usual_end ? ms_of(window.late_until) : to, from, Part::Begins::anew};
        if (!day.parts.empty() && (window.separator == 'U' || window.separator == 'S')) {
            part.begins = window.separator == 'S' ? Part::Begins::paused : Part::Begins::counting;
            part.counted_from = day.parts.back().counted_from;
        } else if (window.counted_from < window.from) {
            part.counted_from = ms_of(window.counted_from);
        }
        day.parts.push_back(part);
    }
    // Puts what a date in front of a day passes on into the day, each part in its place. `own` are the parts that the
    // day has by its own words. Where they lie on that date, too, they say when it trades there.
    void take(TradingDay& day, const Parts& own, const Parts& passed) const {
        const auto more = beside(own, passed);
        if (more.empty() || more.back().from != passed.back().from) return;
        std::vector<Part> all(day.parts.begin(), day.parts.end());
        for (auto part : more) {
            // Trading on another date is a session of its own.
            if (all.size() == day.parts.size()) part.begins = Part::Begins::anew;
            all.push_back(part);
        }
        std::stable_sort(all.begin(), all.end(), [](const Part& a, const Part& b) { return a.from < b.from; });
        Parts parts;
        for (auto part : all) {
            if (!parts.empty()) part.from = std::max(part.from, parts.back().to);
            if (part.from < part.to) parts.push_back(part);
        }
        day.parts = parts;
        day.opens = parts.front().from;
        day.closes = parts.back().to;
    }
    // Where a `U` joins each night to its day, the session also goes on in the evening behind another date.
    void go_on_over_nights(TradingDay& day) const {
        const auto* const calendar = day.by == By::own_hours ? nullptr : text();
        if (!calendar || !session_grid_policy::joined_over_night(entry_of(*calendar, day.date))) return;
        Parts parts;
        for (auto part : day.parts) {
            if (!parts.empty()) {
                if (part.begins == Part::Begins::anew) part.begins = Part::Begins::counting;
                part.counted_from = parts.front().counted_from;
            }
            parts.push_back(part);
        }
        day.parts = parts;
    }
    // The next day can open while this one still trades. Then it is over there.
    static void end_at(TradingDay& day, std::int64_t opens) {
        if (day.closes <= opens) return;
        Parts parts;
        for (auto part : day.parts) {
            if (part.from >= opens) break;
            if (part.to > opens) part.to = part.late_until = opens;
            parts.push_back(part);
        }
        day.parts = parts;
        day.closes = opens;
    }

    // Looks for the day that has opened last by this moment.
    bool find(std::int64_t ms) {
        const auto today = local_date(ms);
        auto date = next(today, 1);
        while (date && own_day(*date)->opens > ms) date = next(*date - 1, -1);
        if (!date) date = next(today, -1);
        if (!date || own_day(*date)->opens > ms) return false;
        // A day can open several dates ahead of its own.
        auto until = std::numeric_limits<std::int64_t>::max();
        while (const auto behind = next(*date + 1, 1)) {
            const auto opens = own_day(*behind)->opens;
            if (opens > ms) {
                until = opens;
                break;
            }
            date = behind;
        }
        const auto from = own_day(*date)->opens;
        kept_.opened = *date;
        kept_.from = from;
        kept_.until = until;
        return true;
    }
    // The day for which a moment on a date without a day counts, as if a row had shown it: the next one with that part,
    // or one of its own. None outside of all hours.
    std::optional<TradingDay> day_shown_at(std::int64_t ms) {
        const auto today = local_date(ms);
        for (auto date = today; date < today + 7; ++date) {  // a night counts for a later date
            if (own_day(date)) {
                if (date > today) break;
                continue;
            }
            moment_ = ms;
            const auto word = said_of(date);
            moment_.reset();
            if (word.trades) {
                auto day = usual_day(date);
                day.by = word.by;
                day.counts = word.counts;
                return day;
            }
            const auto behind = word.parts.empty() ? std::nullopt : next(date + 1, 1);
            if (!behind) continue;
            auto day = *of(*behind);
            take(day, Parts(day.parts), word.parts);
            return day;
        }
        return std::nullopt;
    }

    // The days of its year that count, up to this date. Each year is counted once, as far as somebody has asked.
    int number_of(std::int64_t date) {
        const auto civil = native_calendar::native_civil_date(date).year;
        const auto january = native_calendar::native_civil_days(civil, 1, 1);
        auto& year = kept_.years[static_cast<std::uint64_t>(civil) % kept_.years.size()];
        if (year.january != january) {
            year.january = january;
            year.numbers.clear();
        }
        auto& numbers = year.numbers;
        for (auto one = january + static_cast<std::int64_t>(numbers.size()); one <= date; ++one) {
            const auto* const day = own_day(one);
            numbers.push_back((numbers.empty() ? 0 : numbers.back()) + (day && day->counts));
        }
        return numbers[static_cast<std::size_t>(date - january)];
    }

    const std::string &tz_, &session_;
    const SymInfo* const symbol_;
    const SessionDates* list_;
    const bool told_;      // whether the user has named any date
    const bool has_rows_;  // whether anybody has shown the rows of the run
    const bool has_file_;  // whether there is a file with a bar for each day
    const AskedFor what_;
    KeptDays& kept_;
    std::optional<std::int64_t> moment_;  // asked for, where nobody has
    ShownByRows by_moment_;
};
}  // namespace

TradingDayScope::TradingDayScope(const TradingDaySource& source, std::string tz, std::string session)
    : source_(source), tz_(std::move(tz)), session_(std::move(session)), previous_(lent), mark_(next_mark()) {
    lent = this;
}
TradingDayScope::~TradingDayScope() { lent = previous_; }

const TradingDayScope* TradingDayScope::in_force(const std::string& tz, const std::string& session) {
    if (!lent || !Scope::symbol_in_force(tz, session)) return nullptr;
    const auto* scope = lent;
    while (scope && (scope->tz_ != tz || scope->session_ != session)) scope = scope->previous_;
    return scope;
}

std::optional<TradingDay> trading_day_at(std::int64_t ms, const std::string& tz, const std::string& session,
                                         AskedFor what) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->source().at(ms);
    return DaysOfRun(tz, session, what).at(ms);
}
std::optional<TradingDay> trading_day_of(std::int64_t date, const std::string& tz, const std::string& session,
                                         AskedFor what) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->source().of(date);
    return DaysOfRun(tz, session, what).of(date);
}
std::optional<TradingDay> trading_day_behind(std::int64_t date, const std::string& tz, const std::string& session,
                                             AskedFor what) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->source().behind(date);
    DaysOfRun days(tz, session, what);
    const auto next = days.next(date + 1, 1);
    return next ? days.of(*next) : std::nullopt;
}
std::optional<TradingDay> trading_day_before(std::int64_t date, const std::string& tz, const std::string& session) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->source().before(date);
    DaysOfRun days(tz, session);
    const auto last = days.next(date - 1, -1);
    return last ? days.of(*last) : std::nullopt;
}
bool named_by_hours(std::int64_t date, const std::string& tz, const std::string& session) {
    return DaysOfRun(tz, session).is_named(date);
}
std::optional<std::int64_t> opened_on_list(std::int64_t ms, const std::string& tz, const std::string& session) {
    const auto* const days = Scope::symbol_in_force(tz, session) ? Scope::days_in_force() : nullptr;
    const auto* const hours = days && !days->empty() ? native_calendar::kept_calendar(session, tz) : nullptr;
    if (!hours || !hours->dated()) return std::nullopt;
    const auto day = trading_day_at(ms, tz, session);
    return day ? std::optional(day->date) : std::nullopt;
}
bool opens_as_usual(std::int64_t ms, const std::string& tz, const std::string& session, const SessionDates& listed) {
    const auto* const hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !hours->dated() || !native_calendar::each_within_one_date(*hours)) return false;
    const auto* const day = dated_session(listed, ms);
    if (!day || day->first != ms) return false;
    const DaysOfRun usual(tz, session);
    return !usual.is_named(usual.date_at(ms)) && usual.usual_opening(ms) == ms;
}
int trading_day_number(const TradingDay& day, const std::string& tz, const std::string& session) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->source().number(day);
    return DaysOfRun(tz, session).number(day);
}

Unchanged trading_day_unchanged(std::int64_t ms, const std::string& tz, const std::string& session) {
    // Days that somebody lends say nothing of it.
    if (TradingDayScope::in_force(tz, session)) return {ms, ms};
    return DaysOfRun(tz, session).unchanged(ms);
}

std::uint64_t trading_days_mark(const std::string& tz, const std::string& session) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->mark();
    std::uint64_t mark = 0;
    for (const auto part : {number_of_told(tz, session), bar_of_date_mark(tz, session),
                            shown_by_rows_mark(tz, session)}) {
        mark = (mark ^ part) * 0x9e3779b97f4a7c15u;
        mark ^= mark >> 32;
    }
    return mark;
}

std::uint64_t kept_days_bytes(std::size_t session_length) {
    // A window takes nine characters and a separator. A day with more than four parts has them in a list, five of them
    // for each date, and the numbers of a year stand in another one. Such a list has twice the room at most. What was
    // told of the days lies beside them, and its lists count with those of the run.
    const auto windows = (session_length + 1) / 10;
    const auto parts = windows > 4 ? 2 * windows * sizeof(Part) : 0;
    constexpr auto lists = 5 * std::tuple_size_v<decltype(KeptDays::places)>;
    constexpr auto numbers = 2 * 366 * std::tuple_size_v<decltype(KeptDays::years)>;
    return sizeof(KeptDays) + sizeof(Told) + lists * parts + numbers * sizeof(int);
}

}  // namespace pineforge::internal
