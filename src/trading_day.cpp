#include "trading_day.hpp"

#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include "native_calendar_memo.hpp"
#include "session_grid_policy.hpp"
#include "timezone.hpp"

#include <atomic>
#include <ctime>
#include <functional>
#include <limits>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>

namespace pineforge::internal {
namespace {
using native_calendar::SessionCalendar;
using Scope = TradingCalendarScope;
using Part = TradingDay::Part;
using By = TradingDay::By;

constexpr int most_dates = 400;  // that the hours and the lists can leave out in a row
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
    const bool by_night = native_calendar::extends_past_midnight(hours);
    for (const auto& window : hours.windows()) {
        const int start = window.start_minutes(), before = window.start_day_offset();
        const bool in_evening = by_night && before >= -1 && start >= hours.origin_minutes();
        const auto from = (in_evening ? evening : date + before) * 1440 + start;
        const auto to = from + session_grid_policy::window_minutes(window);
        const auto late_until = from + session_grid_policy::window_minutes(start, window.extended_end_minutes(), before,
                                                                           window.end_day_offset());
        const int ahead = (start - window.anchor_minutes() + 1440) % 1440;
        take(Window{from, to, std::max(to, late_until), from - ahead, window.separator_before()});
    }
}

// The days of one symbol that were asked for last, each in the place of its date. What they rest on is told by `mark`.
struct KeptDays {
    struct Place {
        std::optional<std::int64_t> date;
        bool trades = false;
        TradingDay day;  // as its own words have it: the next one can end it sooner
    };
    // How many dates have traded by each date of a year, from its first of January on.
    struct Year {
        std::optional<std::int64_t> january;
        std::vector<int> numbers;
    };
    std::uint64_t mark = 0, used_at = 0;
    std::string tz, session;
    std::array<Place, 64> places;
    std::array<Year, 2> years;
    // The day that has opened last, up to where the next one opens.
    std::int64_t opened = 0, from = 0, until = 0;
};

KeptDays& kept_days(const std::string& tz, const std::string& session) {
    constexpr std::size_t most_symbols = 8;
    thread_local std::vector<std::unique_ptr<KeptDays>> kept;
    thread_local std::uint64_t clock = 0;
    const auto mark = trading_days_mark(tz, session);
    KeptDays* spare = nullptr;
    for (const auto& one : kept) {
        const bool same = one->tz == tz && one->session == session;
        if (same && one->mark == mark) {
            one->used_at = ++clock;
            return *one;
        }
        if (!spare || one->used_at < spare->used_at) spare = one.get();
    }
    if (kept.size() < most_symbols) spare = kept.emplace_back(std::make_unique<KeptDays>()).get();
    spare->mark = mark;
    spare->used_at = ++clock;
    spare->tz = tz;
    spare->session = session;
    spare->from = spare->until = 0;
    for (auto& place : spare->places) place.date.reset();
    for (auto& year : spare->years) year.january.reset();
    return *spare;
}

// All days of a symbol, out of what the run knows of it. The first one that speaks of a date is right: hours of the
// date alone, a day off, the list of all trading days, the text of the hours. Trading on a day off opens the next day.
//
// Nothing here asks a function that gives a day itself, for those are to ask here.
class DaysOfRun {
public:
    DaysOfRun(const std::string& tz, const std::string& session)
        : tz_(tz), session_(session), symbol_(Scope::symbol_in_force(tz, session)),
          list_(symbol_ ? Scope::days_in_force() : nullptr), shown_(symbol_ ? Scope::openings_in_force() : nullptr),
          kept_(kept_days(tz, session)) {
        if (list_ && list_->empty()) list_ = nullptr;
    }

    std::optional<TradingDay> at(std::int64_t ms) {
        if (kept_.from <= ms && ms < kept_.until) return of(kept_.opened);
        const auto today = local_date(ms);
        auto date = next(today, 1);
        while (date && own_day(*date)->opens > ms) date = next(*date - 1, -1);
        if (!date) date = next(today, -1);
        if (!date || own_day(*date)->opens > ms) return std::nullopt;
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
        kept_.opened = *date;
        kept_.from = own_day(*date)->opens;
        kept_.until = until;
        return of(*date);
    }

    std::optional<TradingDay> of(std::int64_t date) {
        const auto* const own = own_day(date);
        if (!own) return std::nullopt;
        auto day = *own;
        if (const auto behind = next(date + 1, 1)) end_at(day, own_day(*behind)->opens);
        day.number = number_of(date);
        return day;
    }

    // The first date from `date` on that trades, or back from it with a `step` of -1.
    std::optional<std::int64_t> next(std::int64_t date, int step) {
        for (int dates = 0; dates < most_dates; ++dates, date += step)
            if (own_day(date)) return date;
        return std::nullopt;
    }

private:
    // Who says that a date trades, with the text of its own hours or its row on the list.
    struct Word {
        By by;
        const std::string* own = nullptr;
        const SessionDates::value_type* listed = nullptr;
    };

    std::int64_t ms_of(std::int64_t minute) const { return wall_minute_ms(minute, tz_); }
    std::int64_t minute_of(std::int64_t ms) const {
        std::tm local{};
        decompose_ms_local(ms, tz_, local);
        return native_calendar::native_civil_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday) * 1440
            + local.tm_hour * 60 + local.tm_min;
    }
    std::int64_t local_date(std::int64_t ms) const { return date_of_minute(minute_of(ms)); }
    // Any other text that is read can end the loan of a calendar, so it is asked for anew each time.
    const SessionCalendar* text() const { return native_calendar::kept_calendar(session_, tz_); }
    const SessionCalendar* own_text(const std::string& hours, std::int64_t date) const {
        return native_calendar::kept_calendar(native_calendar::hours_of_date(hours, date), tz_);
    }

    std::optional<Word> word_on(std::int64_t date) const {
        if (date < -last_date || date > last_date) return std::nullopt;
        if (symbol_) {
            const auto civil = native_calendar::native_civil_date(date);
            const auto key = static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
            const auto has_key = [key](const auto& row) { return row.first == key; };
            const auto& rows = symbol_->session_corrections;
            const auto row = std::find_if(rows.begin(), rows.end(), has_key);
            // A text that can't be read leaves the date to the others.
            if (const auto* const own = row != rows.end() ? own_text(row->second, date) : nullptr) {
                if (!own->on_day(date).day_mask()) return std::nullopt;
                const bool by_rows = shown_ && std::any_of(shown_->bars_of.begin(), shown_->bars_of.end(), has_key);
                return Word{by_rows ? By::rows : By::own_hours, &row->second};
            }
            const auto& off = symbol_->session_holidays;
            if (std::find(off.begin(), off.end(), key) != off.end()) return std::nullopt;
        }
        if (list_) {
            const auto [listed, reached] = on_list(date);
            if (listed) return Word{By::list, nullptr, listed};
            if (reached) return std::nullopt;
        }
        const auto* const hours = text();
        return hours && names(hours->on_day(date), date) ? std::optional(Word{By::hours}) : std::nullopt;
    }

    // The row of a date on the list of all trading days, and whether the list says anything of it: it speaks for all
    // dates from its first one to its last one.
    std::pair<const SessionDates::value_type*, bool> on_list(std::int64_t date) const {
        const auto* const end = list_->end();
        const auto* row = std::upper_bound(list_->begin(), end, ms_of(date * 1440),
                                           [](std::int64_t ms, const auto& day) { return ms < day.second; });
        // Hours can count for a date that begins behind their close.
        while (row != list_->begin() && date_of_listed(row[-1]) >= date) --row;
        while (row != end && date_of_listed(*row) < date) ++row;
        if (row == end) return {nullptr, false};
        if (date_of_listed(*row) == date) return {row, true};
        return {nullptr, row != list_->begin()};
    }
    // The first date whose usual hours hold the last moment of a listed day, as Monday's do for a Friday's night, else
    // the date on which it closes.
    std::int64_t date_of_listed(const SessionDates::value_type& listed) const {
        const auto last = listed.second - 1, closes = local_date(last);
        const auto* const hours = text();
        if (!hours) return closes;
        for (auto date = closes; date < closes + 7; ++date) {
            if (!names(hours->on_day(date), date)) continue;
            for (const auto& window : usual_windows(*hours, date))
                if (ms_of(window.from) <= last && last < ms_of(window.to)) return date;
            if (date > closes) break;  // the nights of later dates open later still
        }
        return closes;
    }

    // The windows that the usual hours have for a date, in order of time. A night opens on the evening of the last date
    // before it that the hours name, as a Monday's does on Friday. It opens on the evening right before its date where
    // nothing in the text tells which evenings trade, and where the text counts the days itself.
    std::vector<Window> usual_windows(const SessionCalendar& calendar, std::int64_t date) const {
        std::vector<Window> windows;
        // Entries by weekday have none for a date that only a list names. It takes those of the last date before it.
        auto entry = date;
        while (entry > date - 7 && !calendar.on_day(entry).valid()) --entry;
        const auto& hours = calendar.on_day(entry);
        if (!hours.valid()) return windows;
        auto evening = date - 1;
        if (native_calendar::masks_window_opens(hours) && !count_days_back(hours))
            while (evening > date - 7 && !names(calendar.on_day(evening), evening)) --evening;
        const auto take = [&](const Window& window) { windows.push_back(window); };
        if (evening < date - 1 && native_calendar::opens_both_evenings(hours)) {
            // Friday's evening and Sunday's are both among them. The rows tell which one trades.
            const auto sunday = trades_on_sunday(date, hours);
            if (!sunday)
                each_window(hours, date, date - 1, [&](const Window& window) {
                    if (date_of_minute(window.from) < date) take(window);
                });
            else if (*sunday) evening = date - 1;
        }
        each_window(hours, date, evening, take);
        in_order(windows);
        return windows;
    }
    static void in_order(std::vector<Window>& windows) {
        std::stable_sort(windows.begin(), windows.end(),
                         [](const Window& a, const Window& b) { return a.from < b.from; });
    }
    // The last evening up to a date that the rows have shown answers for it, and the first one for the weekends before.
    std::optional<bool> trades_on_sunday(std::int64_t monday, const SessionCalendar& hours) const {
        if (!shown_ || shown_->weekends.empty()) return std::nullopt;
        const auto& weekends = shown_->weekends;
        const auto* const later = std::upper_bound(weekends.begin(), weekends.end(), monday,
                                                   [](std::int64_t date, const auto& row) { return date < row.first; });
        const auto& [date, opened] = later == weekends.begin() ? *later : later[-1];
        return ms_of((date - 1) * 1440 + hours.origin_minutes()) <= opened;
    }

    std::vector<Window> windows_of(std::int64_t date, const Word& word) const {
        std::vector<Window> windows;
        const auto* const hours = word.own ? own_text(*word.own, date) : text();
        if (!hours) return windows;
        if (!word.own) return usual_windows(*hours, date);
        // Hours of a date alone open each night on the evening before it, but for those with a number.
        const auto take = [&](const Window& window) { windows.push_back(window); };
        each_window(hours->on_day(date), date, date - 1, take);
        in_order(windows);
        return windows;
    }
    std::int64_t close_of(std::int64_t date, const Word& word) const {
        if (word.listed) return word.listed->second;
        std::int64_t last = date * 1440;
        for (const auto& window : windows_of(date, word)) last = std::max(last, window.to);
        return ms_of(last);
    }

    // The day of a date by its own words, without a look at the one behind it, or null if the date doesn't trade.
    const TradingDay* own_day(std::int64_t date) {
        auto& place = kept_.places[static_cast<std::uint64_t>(date) % kept_.places.size()];
        if (place.date != date) {
            auto made = make(date);
            place.date = date;
            place.trades = made.has_value();
            if (made) place.day = std::move(*made);
        }
        return place.trades ? &place.day : nullptr;
    }
    std::optional<TradingDay> make(std::int64_t date) const {
        const auto word = word_on(date);
        if (!word) return std::nullopt;
        TradingDay day;
        day.date = date;
        day.by = word->by;
        auto windows = windows_left(date, *word);
        if (word->listed) {
            day.opens = word->listed->first;
            day.closes = word->listed->second;
            open_with(windows, day.opens);
        } else {
            if (windows.empty()) return std::nullopt;
            day.opens = ms_of(windows.front().from);
            day.closes = day.opens;
            for (const auto& window : windows) day.closes = std::max(day.closes, ms_of(window.to));
        }
        for (const auto& window : windows) add(day, window);
        if (word->listed) fill(day);
        return day;
    }
    // The windows of a date next to the dates in front of it. If nothing is left of them, it has no day.
    std::vector<Window> windows_left(std::int64_t date, const Word& word) const {
        auto windows = windows_of(date, word);
        if (word.listed) return windows;
        if (word.by == By::hours) yield_to_date_before(date, windows);
        open_with_day_off(date, windows);
        return windows;
    }
    // Whether make() gives a day for this date.
    bool trades(std::int64_t date) const {
        const auto word = word_on(date);
        return word && (word->listed || !windows_left(date, *word).empty());
    }
    // The list gives a date all of its hours, also where the text has other ones.
    static void fill(TradingDay& day) {
        TradingDay::Parts parts;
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
    // has taken Friday's evening. A night goes to the evening of that date then, and any other window is gone.
    void yield_to_date_before(std::int64_t date, std::vector<Window>& windows) const {
        auto before = date - 1;
        std::optional<Word> word;
        while (before > date - 7 && !(word = word_on(before))) --before;
        if (!word || word->by == By::hours) return;
        const auto closes = close_of(before, *word);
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
    void open_with(std::vector<Window>& windows, std::int64_t opens) const {
        const auto date = local_date(opens);
        for (auto& window : windows) {
            const auto by = (date - date_of_minute(window.from)) * 1440;
            if (ms_of(window.from + by) != opens) continue;
            window.move(by);
            if (by <= 0) break;
        }
        in_order(windows);
    }
    // A day that the rows have shown to open with trading on a day off has the window of this one, too.
    void open_with_day_off(std::int64_t date, std::vector<Window>& windows) const {
        if (!shown_) return;
        const auto& days = shown_->holidays;
        const auto* const row = std::lower_bound(days.begin(), days.end(), date,
                                                 [](const auto& day, std::int64_t of) { return day.first < of; });
        if (row == days.end() || row->first != date) return;
        const auto opens = row->second;
        const auto* const hours = text();
        if (!hours || (!windows.empty() && ms_of(windows.front().from) <= opens)) return;
        for (auto off = local_date(opens); off < date; ++off)
            for (auto window : usual_windows(*hours, off))
                if (ms_of(window.from) == opens) {
                    window.separator = ',';
                    windows.insert(windows.begin(), window);
                    return;
                }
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
    // The next day can open while this one still trades. Then it is over there.
    static void end_at(TradingDay& day, std::int64_t opens) {
        if (day.closes <= opens) return;
        TradingDay::Parts parts;
        for (auto part : day.parts) {
            if (part.from >= opens) break;
            if (part.to > opens) part.to = part.late_until = opens;
            parts.push_back(part);
        }
        day.parts = parts;
        day.closes = opens;
    }

    // The trading dates of its year up to this one. Each year is counted once, as far as somebody has asked.
    int number_of(std::int64_t date) {
        const auto civil = native_calendar::native_civil_date(date).year;
        const auto january = native_calendar::native_civil_days(civil, 1, 1);
        auto& year = kept_.years[static_cast<std::uint64_t>(civil) % kept_.years.size()];
        if (year.january != january) {
            year.january = january;
            year.numbers.clear();
        }
        auto& numbers = year.numbers;
        for (auto one = january + static_cast<std::int64_t>(numbers.size()); one <= date; ++one)
            numbers.push_back((numbers.empty() ? 0 : numbers.back()) + trades(one));
        return numbers[static_cast<std::size_t>(date - january)];
    }

    const std::string &tz_, &session_;
    const SymInfo* const symbol_;
    const SessionDates* list_;
    const EarlyOpenings* const shown_;
    KeptDays& kept_;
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

std::optional<TradingDay> trading_day_at(std::int64_t ms, const std::string& tz, const std::string& session) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->source().at(ms);
    return DaysOfRun(tz, session).at(ms);
}
std::optional<TradingDay> trading_day_of(std::int64_t date, const std::string& tz, const std::string& session) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->source().of(date);
    return DaysOfRun(tz, session).of(date);
}
std::optional<TradingDay> trading_day_behind(std::int64_t date, const std::string& tz, const std::string& session) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->source().behind(date);
    DaysOfRun days(tz, session);
    const auto next = days.next(date + 1, 1);
    return next ? days.of(*next) : std::nullopt;
}
std::optional<TradingDay> trading_day_before(std::int64_t date, const std::string& tz, const std::string& session) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->source().before(date);
    DaysOfRun days(tz, session);
    const auto last = days.next(date - 1, -1);
    return last ? days.of(*last) : std::nullopt;
}

std::uint64_t trading_days_mark(const std::string& tz, const std::string& session) {
    if (const auto* const other = TradingDayScope::in_force(tz, session)) return other->mark();
    static const TradingSessions none;
    const auto* const symbol = Scope::symbol_in_force(tz, session);
    const auto* const days = symbol && Scope::days_in_force() ? Scope::days_in_force() : &none;
    std::uint64_t mark = 0;
    const auto mix = [&mark](std::uint64_t value) {
        mark = (mark ^ value) * 0x9e3779b97f4a7c15u;
        mark ^= mark >> 32;
    };
    // Within a run a list only grows, or another one takes its place.
    const auto now = Scope::mark(*days);
    if (now.generation) {
        mix(now.generation);
        for (const auto* const owner : now.owners) mix(reinterpret_cast<std::uintptr_t>(owner));
        for (const auto length : now.lengths) mix(length);
        return mark;
    }
    // Outside of one nothing tells when a list has changed, so all that stands in it is a part of the mark.
    const auto mix_all = [&mix](const auto& rows) {
        mix(rows.size());
        for (const auto& [date, value] : rows) {
            mix(static_cast<std::uint64_t>(date));
            mix(std::hash<std::decay_t<decltype(value)>>{}(value));
        }
    };
    mix(std::hash<std::string_view>{}(tz_util::ZoneRestoreScope::database_root()));
    mix_all(*days);
    if (!symbol) return mark;
    mix(symbol->session_holidays.size());
    for (const auto date : symbol->session_holidays) mix(static_cast<std::uint64_t>(date));
    mix_all(symbol->session_corrections);
    if (const auto* const shown = Scope::openings_in_force()) {
        mix_all(shown->holidays);
        mix_all(shown->weekends);
        mix_all(shown->bars_of);
    }
    return mark;
}

}  // namespace pineforge::internal
