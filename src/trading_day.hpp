#pragma once

// The trading days of a symbol, and the only place to ask about them. A day has one date, one opening and one end,
// whoever asks. Weeks, months and runs of days are made of these days, a bar on file is held against them, and the
// words of the session read their parts. So whoever needs a day asks here, and nobody looks into the hours, the lists
// of dates or the clock for it once more.
//
// The answers go by all that the run knows of its symbol, as far as a TradingCalendarScope of it is in force on the
// calling thread. In a scope without a symbol the text of the hours alone answers. Hours that a script writes itself
// know no list, so ask for them there, also where they are spelled like the symbol's own: the texts alone are compared.
// Hours that can't be read have no day. An empty text trades around the clock on each date, as `24x7` does.
//
// The days come one after the other: none opens before the one in front of it is over.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pineforge { class SessionDates; }

namespace pineforge::internal {

struct TradingDay {
    // A stretch of trading without a break, with all that the hours say of it. Its times are in ms since 1970.
    struct Part {
        // How it stands to the part in front of it.
        enum class Begins : std::uint8_t {
            anew,      // behind a comma: a session of its own, with a first and a last bar and a count of its own
            counting,  // behind a `U`: the same session, and the count of its bars goes on over the break
            paused,    // behind an `S`: the same session, and the count of its bars stands still in the break
        };
        std::int64_t from = 0, to = 0;  // it trades from the first moment up to the second one
        // Up to there a later trade still belongs to it, as one of a closing auction does: the end that `E` names, else
        // `to`. An auction ahead of `from` has no field, for no bar opens with it: its trades are of the first bar.
        std::int64_t late_until = 0;
        // From where the bars within the day are counted: where its session begins, or ahead of that by an `A`. All
        // parts of a session have the same.
        std::int64_t counted_from = 0;
        Begins begins = Begins::anew;
    };

    // In order of time, and no part runs into the next one. Few days have more than four.
    class Parts {
    public:
        const Part* begin() const noexcept { return more_.empty() ? few_.data() : more_.data(); }
        const Part* end() const noexcept { return begin() + size(); }
        std::size_t size() const noexcept { return more_.empty() ? count_ : more_.size(); }
        bool empty() const noexcept { return size() == 0; }
        const Part& operator[](std::size_t place) const noexcept { return begin()[place]; }
        const Part& front() const noexcept { return begin()[0]; }
        const Part& back() const noexcept { return begin()[size() - 1]; }
        void push_back(const Part& part) {
            if (more_.empty() && count_ < few_.size()) {
                few_[count_++] = part;
                return;
            }
            if (more_.empty()) more_.assign(few_.begin(), few_.end());
            more_.push_back(part);
        }

    private:
        std::array<Part, 4> few_{};
        std::size_t count_ = 0;
        std::vector<Part> more_;  // all of them, once there are too many
    };

    // Who says that the date trades, and when. The first one that speaks of a date is right.
    enum class By : std::uint8_t {
        own_hours,  // hours of this date alone. A day off needs no word here, since it has no day
        list,       // the list of all trading days
        file,       // the exchange's own bars
        rows,       // the rows of the run
        hours,      // the text of the symbol's hours
    };

    std::int64_t date = 0;    // the trading date, in days since 1970. No day has another number to be found by
    std::int64_t opens = 0;   // `from` of its first part, also if nobody trades then: what time("D") shows
    std::int64_t closes = 0;  // `to` of its last part, ahead of an auction behind it: what time_close("D") shows
    bool counts = true;       // whether it has a place in runs of days, such as "2D" (trading_day_number)
    By by = By::hours;
    Parts parts;

    // The part that trades at this moment, or none in a break, in an auction and outside the day.
    const Part* part_at(std::int64_t ms) const noexcept {
        const auto holds = [ms](const Part& part) { return part.from <= ms && ms < part.to; };
        const auto* const part = std::find_if(parts.begin(), parts.end(), holds);
        return part != parts.end() ? part : nullptr;
    }
    bool trades_at(std::int64_t ms) const noexcept { return part_at(ms) != nullptr; }
};

// What a day is asked for. It makes a difference for a date that only the list of all trading days tells.
enum class AskedFor : std::uint8_t {
    trading,  // when the market trades: from the opening to the close that the list names
    // Where the bars of a chart begin and end. They count from the usual opening on such a date, too
    // (docs/pages/timeframes.md). So the list only says that it trades and on which evening it begins, and all the rest
    // the usual hours say. A date that they leave out has none where a night stands apart ahead of the day.
    bars,
};

// The day that holds this moment: the last one that has opened by then. Behind its end it stays the answer up to where
// the next one opens. None before the first day that is known.
std::optional<TradingDay> trading_day_at(std::int64_t ms, const std::string& tz, const std::string& session,
                                         AskedFor what = AskedFor::trading);

// The day of this date. None if it doesn't trade: what trades on it counts for the next day, and is a part of that one.
std::optional<TradingDay> trading_day_of(std::int64_t date, const std::string& tz, const std::string& session,
                                         AskedFor what = AskedFor::trading);

// The next day behind this date, and the last one before it, whether or not the date itself trades. So a week opens
// with the day behind the Sunday before it, and it is over with the one before the next Monday.
std::optional<TradingDay> trading_day_behind(std::int64_t date, const std::string& tz, const std::string& session,
                                             AskedFor what = AskedFor::trading);
std::optional<TradingDay> trading_day_before(std::int64_t date, const std::string& tz, const std::string& session);

// Whether the text of the hours names this date, as 0900-1500:23456 does each Monday to Friday. Any other one, such as
// a Saturday, trades only if somebody says so.
bool named_by_hours(std::int64_t date, const std::string& tz, const std::string& session);

// Two questions about hours in several entries, which have no day on a date that they leave out. By one entry the clock
// goes on there, and the hours open such a date as well. Both say nothing for one entry.
//
// The date of the day that has opened last by this moment, where a list of all trading days is in force. Behind the
// close of a Saturday on it that is the Saturday, and not the Friday that the text names last.
std::optional<std::int64_t> opened_on_list(std::int64_t ms, const std::string& tz, const std::string& session);
// Whether a day of this list opens at this very time, on a date that the hours leave out, and just when they would open
// it. For entries that lie within one date each.
bool opens_as_usual(std::int64_t ms, const std::string& tz, const std::string& session, const SessionDates& listed);

// The place of a day among those of its year that count in runs of days, from 1 on, and 0 for one that doesn't. To know
// it takes a look at every date since the first of January, so only whoever makes such runs asks for it.
int trading_day_number(const TradingDay& day, const std::string& tz, const std::string& session);

// For whoever keeps a day: this becomes another number as soon as an answer already given can have changed, such as
// when a row of a live run shows that a Saturday trades. As long as it stays the same, every kept day is right.
std::uint64_t trading_days_mark(const std::string& tz, const std::string& session);

// For whoever keeps an answer for a moment: the time around it in which nothing changes that has to do with its day, as
// long as the mark stays the same. On each side it goes up to the next moment at which a day, a part of one or any
// window of the hours begins or ends, or the clock has another date. No time at all on a date on which the clock is
// changed, and none where the moment itself is taken for a row, in a scope whose symbol has shown no rows.
struct Unchanged {
    std::int64_t from = 0, until = 0;
    bool holds(std::int64_t ms) const noexcept { return from <= ms && ms < until; }
};
Unchanged trading_day_unchanged(std::int64_t ms, const std::string& tz, const std::string& session);

// Somebody who knows all days of a symbol and answers these five questions, the same at any time.
class TradingDaySource {
public:
    TradingDaySource() = default;
    TradingDaySource(const TradingDaySource&) = delete;
    TradingDaySource& operator=(const TradingDaySource&) = delete;
    virtual ~TradingDaySource() = default;
    virtual std::optional<TradingDay> at(std::int64_t ms) const = 0;
    virtual std::optional<TradingDay> of(std::int64_t date) const = 0;
    virtual std::optional<TradingDay> behind(std::int64_t date) const = 0;
    virtual std::optional<TradingDay> before(std::int64_t date) const = 0;
    virtual int number(const TradingDay& day) const = 0;
};

// As long as it lives, `source` answers on the calling thread wherever a TradingCalendarScope of a symbol with this
// clock and these hours is in force, as in every run. A test that has made its market from a list of days gives a
// whole run the right answers so. In a scope without a symbol the hours alone go on answering.
class TradingDayScope {
public:
    TradingDayScope(const TradingDaySource& source, std::string tz, std::string session);
    ~TradingDayScope();
    TradingDayScope(const TradingDayScope&) = delete;
    TradingDayScope& operator=(const TradingDayScope&) = delete;

    const TradingDaySource& source() const noexcept { return source_; }
    std::uint64_t mark() const noexcept { return mark_; }  // of its own, so nobody takes its days for those of another
    // The one that answers for this clock and these hours just now, or null.
    static const TradingDayScope* in_force(const std::string& tz, const std::string& session);

private:
    const TradingDaySource& source_;
    const std::string tz_, session_;
    const TradingDayScope* const previous_;
    const std::uint64_t mark_;
};

// The days that were asked for last stay in memory, for so many symbols on each thread. One whose mark has changed
// counts as another. And how many bytes those of one symbol take, if its hours are a text of this length: for the plan
// of a run's memory.
constexpr std::size_t most_kept_symbols = 8;
std::uint64_t kept_days_bytes(std::size_t session_length);

}  // namespace pineforge::internal
