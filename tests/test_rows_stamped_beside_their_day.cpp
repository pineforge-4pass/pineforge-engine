#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// The stamp of a row in a daily or a weekly file need not be the opening of its day. It can be
// midnight, at the exchange or in UTC: that lies before the opening, or still inside the day
// before. It can also come a while ahead of the opening or behind it. The row belongs to the day
// of its stamp's date all the same. time() shows where that day opens, or the two or three days
// that hold it, time_close() where they close, timeframe.change() is true where another opening
// shows, and time_tradingday has that date, or on a weekly row the last one of its week. So it is
// over history and live, with the usual hours alone, with a day off and a short day told by their
// dates, and with a list of all trading days.
// A day off can trade all the same, and that belongs to the trading day behind it
// (docs/pages/upgrading-2.0.md). A week that begins so opens there, also if its row is stamped ahead
// of the opening.
//
// Recorded on TradingView, on daily charts of shares and of futures that open on the evening
// before: time("D") is the bar's own opening and time_close("D") its own close. time_tradingday is
// midnight UTC of the date on which its session ends. On another daily chart time("2D") and
// timeframe.change("2D") take the dates two by two. No recording has time_close("2D"): it follows
// from the same count.
// TradingView never stamps a daily bar at midnight on a market with hours: its bar carries the
// session's opening. So the recordings say what such a row means.
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

// From Monday, 0, to Sunday. The 6th of January is a Monday.
constexpr Stamp weekday(Stamp date) { return ((date - on(1, 6)) % 7 + 7) % 7; }

// `minutes` count from midnight of the date in New York. From 9 March, 02:00, to 2 November,
// 02:00, that is four hours behind UTC, and five hours in the rest of the year.
constexpr Stamp local(Stamp date, int minutes) {
    const Stamp at = date * 1440 + minutes;
    const bool summer = at >= on(3, 9) * 1440 + 120 && at < on(11, 2) * 1440 + 120;
    return (at + (summer ? 240 : 300)) * minute;
}

struct Market {
    const char* name;
    const char* hours;
    int opens, closes;  // in minutes from midnight of the trading date
    bool weekends;      // whether Saturdays and Sundays trade
    bool extended;      // whether the hours are those with early and late trading
    bool dated;         // whether a Monday is off and a Thursday closes at 13:00, if the run is told so
};
constexpr Market by_day{"a day market", "0930-1600", 570, 960, false, false, true};
constexpr Market evening{"a market from the evening before on", "1700-1700:23456", -420, 1020, false, false, false};
constexpr Market early{"a market with early and late trading", "0400-2000:23456", 240, 1200, false, true, false};
constexpr Market always{"a market round the clock", "24x7", 0, 1440, true, false, false};

enum Stamped { AtTheOpening, AtMidnight, AtMidnightUtc, HalfAnHourLate, AheadOfTheHours };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC",
                                    "stamped half an hour behind the opening", "stamped ahead of the hours"};
enum Told { Nothing, SingleDates, AllDays };
constexpr const char* told_names[]{"nothing told", "single dates told", "all trading days listed"};

// Four weeks from a Monday to a Friday, the Monday that is off and the short Thursday.
struct Season {
    const char* name;
    Stamp first, off, half, last;
};
constexpr Season seasons[]{{"in summer", on(7, 7), on(7, 14), on(7, 24), on(8, 1)},
                           {"in winter", on(1, 13), on(1, 20), on(1, 30), on(2, 7)}};

struct File {
    const Market& market;
    Stamped stamped;
    Told told;
    const Season& season;
    bool weekly, live;
    bool traded = false;  // whether the Monday that is off trades all the same
};

// The date on which the day of `date` opens.
Stamp begins(const File& file, Stamp date) {
    return file.traded && date == file.season.off + 1 ? file.season.off : date;
}

Stamp stamp(const File& file, Stamp date) {
    date = begins(file, date);
    if (file.stamped == AtMidnightUtc) return date * 1440 * minute;
    if (file.stamped == AtMidnight) return local(date, 0);
    const int beside = file.stamped == HalfAnHourLate ? 30 : file.stamped == AheadOfTheHours ? -90 : 0;
    return local(date, file.market.opens + beside);
}

bool trades(const File& file, Stamp date) {
    if (file.market.weekends) return true;
    return weekday(date) < 5 && !(file.market.dated && file.told != Nothing && date == file.season.off);
}
Stamp opening(const File& file, Stamp date) { return local(begins(file, date), file.market.opens); }
Stamp ending(const File& file, Stamp date) {
    const bool half = file.market.dated && file.told != Nothing && date == file.season.half;
    return local(date, half ? 13 * 60 : file.market.closes);
}

// The first and the last date of the period that holds `date`. The trading dates of a year are
// counted from its first one.
std::array<Stamp, 2> period(const File& file, int days, Stamp date) {
    std::array<Stamp, 2> held{};
    int count = 0;
    for (auto next = on(1, 1);; ++next) {
        if (!trades(file, next)) continue;
        if (count++ % days == 0) {
            if (next > date) return held;
            held[0] = next;
        }
        held[1] = next;
    }
}

constexpr const char* timeframes[]{"D", "2D", "3D"};  // the n-th one has n + 1 days
constexpr std::size_t counts = std::size(timeframes);

struct Times {
    Stamp open = 0, close = 0;
    bool changed = false;
    bool operator==(const Times& other) const {
        return open == other.open && close == other.close && changed == other.changed;
    }
};
std::ostream& operator<<(std::ostream& out, const Times& times) {
    return out << times.open << " to " << times.close << ", change " << times.changed;
}

struct Row {
    std::array<Times, counts> periods;
    Stamp week = 0;             // time("W"), compared on weekly rows alone
    Stamp close = 0, date = 0;  // time_close and time_tradingday
};

struct Reader final : source::PineStrategyHost {
    std::vector<Row> rows;

    void on_source_bar(const Bar& bar) override {
        const auto at = bar.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        Row row;
        for (std::size_t i = 0; i < counts; ++i)
            row.periods[i] = {pine_time(at, timeframes[i], "", "", session_timeframe(), zone, hours),
                              pine_time_close(at, timeframes[i], "", "", session_timeframe(), zone, hours),
                              !rows.empty() && tf_change(before_, at, timeframes[i], zone, hours)};
        row.week = pine_time(at, "W", "", "", session_timeframe(), zone, hours);
        row.close = time_close();
        row.date = pine_time_tradingday_calendar(at);
        rows.push_back(row);
        before_ = at;
    }

private:
    Stamp before_ = 0;
};

int number(Stamp of) {
    const auto date = native_calendar::native_civil_date(of);
    return static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
}

bool set_up(Reader& reader, const File& file) {
    reader.set_syminfo_timezone("America/New_York");
    reader.set_syminfo_session(file.market.hours);
    if (file.market.extended && !reader.set_syminfo_string("session_kind", "extended")) return false;
    if (file.told == SingleDates)
        return reader.add_session_holiday(number(file.season.off))
            && reader.add_session_correction(number(file.season.half), "0930-1300");
    if (file.told == Nothing) return true;
    SessionDates days;
    for (auto date = on(1, 1); date <= on(12, 31); ++date)
        if (trades(file, date)) days.emplace_back(opening(file, date), ending(file, date));
    return reader.set_symbol_calendar(std::move(days));
}

bool check(const File& file) {
    std::vector<Stamp> dates;
    std::vector<Bar> bars;
    std::vector<Row> wanted;
    for (auto date = file.season.first; date <= file.season.last; ++date) {
        if (!trades(file, date) || (file.weekly && weekday(begins(file, date)) != 0)) continue;
        Row want;
        for (std::size_t i = 0; i < counts; ++i) {
            const int days = static_cast<int>(i) + 1;
            const auto held = period(file, days, date);
            const bool changed = !dates.empty() && period(file, days, dates.back()) != held;
            want.periods[i] = {opening(file, held[0]), ending(file, held[1]), changed};
        }
        want.week = opening(file, date);
        const Stamp last = file.weekly ? date - weekday(date) + 4 : date;
        want.close = ending(file, last);
        // Expectation corrected: a weekly bar had the first trading day of its week -> the last one, because every
        // bar of a weekly chart recorded on TradingView has the date of its close.
        want.date = last * 1440 * minute;
        const double price = 100 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, stamp(file, date)});
        dates.push_back(date);
        wanted.push_back(want);
    }

    Reader reader;
    const char* const chart = file.weekly ? "1W" : "1D";
    bool ok = set_up(reader, file);
    if (ok && file.live) {
        const std::size_t known = file.weekly ? 1 : 5;
        ok = reader.stream_begin(bars.data(), static_cast<int>(known), chart, chart);
        for (auto bar = known; ok && bar < bars.size(); ++bar) ok = reader.stream_push_bar(bars[bar]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    }
    const auto name = std::string(file.market.name) + (file.weekly ? ", weekly rows " : ", ")
        + stamp_names[file.stamped] + ' ' + file.season.name + ", " + told_names[file.told]
        + (file.traded ? ", the day off trades" : "") + (file.live ? ", live" : ", over history");
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.rows.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << reader.rows.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    // One line for each value, with its first wrong bar.
    const auto compare = [&](const std::string& value, const auto& of) {
        std::size_t wrong = 0, first = 0;
        for (std::size_t bar = 0; bar < bars.size(); ++bar)
            if (!(of(reader.rows[bar]) == of(wanted[bar])) && !wrong++) first = bar;
        if (!wrong) return;
        ok = false;
        std::cerr << "FAIL " << name << ", " << value << ": " << wrong << " of " << bars.size()
                  << " bars, first the one of " << number(dates[first]) << ": expected " << of(wanted[first])
                  << ", got " << of(reader.rows[first]) << '\n';
    };
    for (std::size_t i = 0; i < counts; ++i)
        compare(std::string("time(), time_close() and timeframe.change() of \"") + timeframes[i] + '"',
                [i](const Row& row) { return row.periods[i]; });
    if (file.weekly) compare("time() of \"W\"", [](const Row& row) { return row.week; });
    compare("time_close", [](const Row& row) { return row.close; });
    compare("time_tradingday", [](const Row& row) { return row.date; });
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Season& season : seasons) {
        for (const Told told : {Nothing, SingleDates, AllDays})
            for (const Stamped stamped : {AtTheOpening, AtMidnight, AtMidnightUtc, HalfAnHourLate}) {
                ok &= check({by_day, stamped, told, season, false, false});
                // A live run has to be told each day off by itself.
                if (told != AllDays && stamped != HalfAnHourLate)
                    ok &= check({by_day, stamped, told, season, false, true});
            }
        for (const Told told : {Nothing, AllDays})
            for (const Stamped stamped : {AtMidnight, AtMidnightUtc})
                for (const Market* market : {&evening, &early})
                    ok &= check({*market, stamped, told, season, false, false});
        ok &= check({always, AtMidnightUtc, Nothing, season, false, false});
        ok &= check({by_day, AheadOfTheHours, Nothing, season, true, false});
        for (const Stamped stamped : {AtTheOpening, AheadOfTheHours})
            for (const bool live : {false, true})
                ok &= check({by_day, stamped, SingleDates, season, true, live, true});
    }
    return ok ? 0 : 1;
}
