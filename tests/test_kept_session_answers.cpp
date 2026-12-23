#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>
#include "../src/timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Inside an engine call time() and time_close() keep the answer to a script's
// question about session hours for as long as it holds. Outside one they keep
// nothing and work every bar out in full. Both have to say the same on every
// bar. The clocks are those of the zones in 2030; hours and holidays are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using EngineCall = tz_util::ZoneRestoreScope;
using SymbolDates = internal::TradingCalendarScope;

constexpr Stamp minute_ms = 60'000, day_ms = 1440 * minute_ms;

// 12.6 million calls in an optimised build. The others, the one with the
// sanitizers among them, are many times slower and take a bar every 15 minutes:
// 1.2 million calls. Nearly all hours below open and close on such a bar.
#if defined(__OPTIMIZE__)
constexpr Stamp least_step = minute_ms;
#else
constexpr Stamp least_step = 15 * minute_ms;
#endif

constexpr Stamp utc(int month, int day, int hour = 0, int minute = 0) {
    return (native_calendar::native_civil_days(2030, month, day) * 1440 + hour * 60 + minute) * minute_ms;
}

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

struct Question {
    std::string timeframe, session, zone, chart, symbol_zone, symbol_session;
};

// A question on a chart of one minute whose symbol trades in New York.
Question question(const std::string& timeframe, const std::string& session, const std::string& zone) {
    return {timeframe, session, zone, "1", "America/New_York", "0930-1600"};
}

struct Answer {
    Stamp opens = 0, closes = 0;
};

Answer ask(const Question& q, Stamp bar) {
    return {timeframe_time(bar, q.timeframe, q.session, q.zone, q.chart, q.symbol_zone, q.symbol_session),
            timeframe_time_close(bar, q.timeframe, q.session, q.zone, q.chart, q.symbol_zone, q.symbol_session)};
}

std::vector<Stamp> bars_from(Stamp first, Stamp last, Stamp step) {
    std::vector<Stamp> bars;
    for (Stamp at = first; at < last; at += std::max(step, least_step)) bars.push_back(at);
    return bars;
}

// Walks the bars twice, outside an engine call and inside one. `visit` asks its
// questions of the bar with the given number, in the same order both times.
template<class Visit>
std::size_t compare(const std::string& what, const std::vector<Stamp>& bars, Visit visit) {
    std::vector<Answer> expected;
    std::size_t times = 0;
    for (std::size_t i = 0; i < bars.size(); ++i)
        visit(i, [&](const Question& q) {
            expected.push_back(ask(q, bars[i]));
            times += !is_na(expected.back().opens);
        });
    std::size_t next = 0, wrong = 0;
    const EngineCall call;
    for (std::size_t i = 0; i < bars.size(); ++i)
        visit(i, [&](const Question& q) {
            const Answer want = expected.at(next++), got = ask(q, bars[i]);
            if (got.opens == want.opens && got.closes == want.closes) return;
            if (++wrong <= 5)
                std::cerr << "FAIL " << what << ", bar " << bars[i] << ", time(\"" << q.timeframe << "\", \""
                          << q.session << "\", \"" << q.zone << "\") on chart \"" << q.chart << "\": expected "
                          << want.opens << " to " << want.closes << ", got " << got.opens << " to " << got.closes
                          << '\n';
        });
    require(next == expected.size() && next != 0, "NOT COMPARED " + what + ": other questions inside the call");
    require(wrong == 0, what + ": " + std::to_string(wrong) + " of " + std::to_string(next) + " answers differ");
    return times;
}

// 103,680 bars of one minute: for each zone twelve days around both changes of
// its clocks, with the week after the first one and the week before the second.
void around_the_changes() {
    struct Changes {
        const char* zone;
        Stamp first, second;
    };
    const Changes zones[] = {{"America/New_York", utc(3, 10, 7), utc(11, 3, 6)},
                             {"Europe/London", utc(3, 31, 1), utc(10, 27, 1)},
                             {"Australia/Sydney", utc(4, 6, 16), utc(10, 5, 16)}};
    // The last one is wrong: no hours can be read from it, so it has no bar.
    const char* const texts[] = {"0930-1600:23456", "1800-0200", "0930-1130,1300-1500", "24x7", "930-1600"};
    for (const auto& [zone, first, second] : zones)
        for (const auto& bars : {bars_from(first - 3 * day_ms, first + 9 * day_ms, minute_ms),
                                 bars_from(second - 9 * day_ms, second + 3 * day_ms, minute_ms)})
            for (const std::string text : texts) {
                std::vector<Question> questions;
                for (const char* timeframe : {"15", "240", "D", "W", "M"})
                    questions.push_back(question(timeframe, text, zone));
                const std::string what = text + " in " + zone;
                const auto times = compare(what, bars, [&](std::size_t, const auto& put) {
                    for (const auto& q : questions) put(q);
                });
                require((times == 0) == (text == "930-1600"), "NOT COMPARED " + what + ": "
                                                                  + std::to_string(times) + " bars");
            }
}

// Questions that differ in one part only, asked in turn on every bar.
void one_part_apart() {
    const std::string zone = "America/New_York", hours = "0930-1600";
    std::vector<Question> questions{
        question("D", hours, zone),    question("60", hours, zone),        question("6", hours, zone),
        question("2W", hours, zone),   question("3W", hours, zone),        question("D", "0930-1630", zone),
        question("D", hours, "Asia/Kolkata"), question("D", hours, ""),    question("D", "regular", ""),
        question("D", "regular", zone), question("W", hours, zone),        question("", hours, zone),
        question("1440", hours, zone)};
    // On a chart of days a week ends with its last session.
    questions.push_back(question("W", hours, zone));
    questions.back().chart = "1D";
    // The texts "1" and "15" beside "11" and "5".
    questions.push_back(question("1", hours, zone));
    questions.back().chart = "15";
    questions.push_back(question("11", hours, zone));
    questions.back().chart = "5";
    // The same words for a symbol with other hours.
    questions.push_back(question("D", "regular", ""));
    questions.back().symbol_session = "0930-1700";
    const auto bars = bars_from(utc(5, 6), utc(6, 5), 5 * minute_ms);
    compare("one part apart", bars, [&](std::size_t, const auto& put) {
        for (const auto& q : questions) put(q);
    });
}

// Reuse the same string objects, changing the text on every bar and the zone
// every other bar. Each pair occurs on both sides of its opening and closing.
void changing_hours() {
    std::vector<Stamp> bars;
    for (int i = 0; i < 1000; ++i) bars.push_back(utc(5, 6, 8) + i * minute_ms);
    auto q = question("15", "", "");
    compare("changing hours and zone", bars, [&](std::size_t i, const auto& put) {
        q.session = i % 2 ? "0930-1600" : "1130-1700";
        q.zone = i % 4 < 2 ? "UTC" : "America/New_York";
        put(q);
    });
}

// The same symbol and the same question in two runs. Only the date in the
// holiday list changes, in place. May 6 is a Monday, inside the regular hours.
void new_run() {
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = symbol.regular_hours = "0930-1600";
    symbol.session_holidays = {20300507};
    const Question q{"15", "regular", "", "1", symbol.timezone, symbol.session};
    const auto run = [&] {
        const EngineCall call;
        const SymbolDates dates(nullptr, nullptr, &symbol);
        return ask(q, utc(5, 6, 10, 5));
    };
    const Answer first = run();
    symbol.session_holidays.front() = 20300506;
    const Answer second = run();
    // 10:05 falls in the 10:00 to 10:15 bar unless the date is a holiday.
    require(first.opens == utc(5, 6, 10) && first.closes == utc(5, 6, 10, 15)
                && is_na(second.opens) && is_na(second.closes),
            "expected a 10:00 bar and then no bar, got " + std::to_string(first.opens) + "/"
                + std::to_string(first.closes) + " and " + std::to_string(second.opens) + "/"
                + std::to_string(second.closes));
}

// Several days in one bar: a text counts the days that it names, over the end of a
// year too, and one of the symbol's words doesn't.
void several_days() {
    const std::string zone = "America/New_York";
    std::vector<Question> questions;
    for (const char* timeframe : {"D", "2D", "3D"})
        for (const char* session : {"0930-1600", "1000-1500:23456", "1800-0200", "regular"})
            questions.push_back(question(timeframe, session, zone));
    // On a chart of days such a bar ends with its last session.
    questions.push_back(question("2D", "0930-1600", zone));
    questions.back().chart = "1D";
    const auto bars = bars_from(utc(12, 26), utc(12, 31) + 7 * day_ms, 5 * minute_ms);
    compare("several days", bars, [&](std::size_t, const auto& put) {
        for (const auto& q : questions) put(q);
    });
}

// A script that makes up a text for every bar, and more questions than are kept.
void many_questions() {
    const auto bars = bars_from(utc(5, 6), utc(5, 9), minute_ms);
    const std::string zone = "America/New_York";
    char text[16];
    const auto made_up = [&](std::size_t i) -> const char* {
        const int opens = static_cast<int>(i * 7 % 1320), closes = opens + 1 + static_cast<int>(i % 97);
        std::snprintf(text, sizeof text, "%02d%02d-%02d%02d", opens / 60, opens % 60, closes / 60, closes % 60);
        return text;
    };
    compare("a new text on every bar", bars, [&](std::size_t i, const auto& put) {
        put(question("15", made_up(i), zone));
        put(question("D", made_up(i), zone));
        put(question("15", "0930-1600", zone));
    });
    compare("forty questions in turn", bars, [&](std::size_t, const auto& put) {
        for (std::size_t i = 0; i < 40; ++i) put(question("60", made_up(150 * i), zone));
    });
    // A question has room for 106 characters: 89 of these hours, 15 of Chicago
    // and one for each timeframe fill it. The longer text finds no room.
    const std::string windows = "0100-0110,0200-0210,0300-0310,0400-0410,0500-0510,0600-0610,"
                                "0700-0710,0800-0810,0900-0910,1000-1010,1100-1110";
    compare("long texts", bars, [&](std::size_t, const auto& put) {
        put(question("D", windows.substr(0, 89), "America/Chicago"));
        put(question("D", windows, "America/Chicago"));
        put(question("5", windows, "America/Chicago"));
    });
}

// The symbol's words for its hours follow its own dates: a holiday on a Monday,
// a session on a Saturday and a Wednesday that closes early. Two symbols differ
// in these dates only, and between two engine calls a date changes where it lies.
void words_of_a_symbol() {
    SymInfo symbol;
    symbol.timezone = "America/New_York";
    symbol.session = symbol.regular_hours = "0930-1600";
    symbol.extended_hours = "0400-2000";
    symbol.session_corrections.emplace_back(20300518, "0930-1600");
    symbol.session_corrections.emplace_back(20300522, "0930-1300");
    SymInfo other = symbol;
    other.session_corrections.clear();
    other.session_holidays = {20300520};

    // Eight for each symbol: all sixteen are kept at the same time.
    std::vector<Question> questions;
    for (const char* timeframe : {"15", "D", "W", "M"})
        questions.push_back({timeframe, "regular", "", "1", symbol.timezone, symbol.session});
    for (const char* timeframe : {"15", "D", "W"})
        questions.push_back({timeframe, "extended", "", "1", symbol.timezone, symbol.session});
    questions.push_back({"60", "regular", "Europe/London", "1", symbol.timezone, symbol.session});
    const auto bars = bars_from(utc(5, 13), utc(6, 5), 5 * minute_ms);
    symbol.session_holidays = {0};
    for (const std::int32_t holiday : {20300527, 20300603}) {
        symbol.session_holidays.front() = holiday;
        compare("the words with a holiday on " + std::to_string(holiday), bars,
                [&](std::size_t i, const auto& put) {
                    const SymbolDates dates(nullptr, nullptr, i % 2 ? &other : &symbol);
                    for (const auto& q : questions) put(q);
                });
    }

    // One symbol, on every other bar with a list of trading days. The first of
    // them closes at 13:00 in New York, which is 17:00 in UTC.
    const internal::TradingSessions days{{utc(5, 14, 13, 30), utc(5, 14, 17)},
                                         {utc(5, 15, 13, 30), utc(5, 15, 20)}};
    compare("the words with and without a list of trading days", bars, [&](std::size_t i, const auto& put) {
        const SymbolDates dates(nullptr, i % 2 ? &days : nullptr, &other);
        for (const auto& q : questions) put(q);
    });
}

// Hours that change on a date or with the weekday, and hours with marks.
void hours_by_date() {
    const auto bars = bars_from(utc(5, 10), utc(5, 24), 5 * minute_ms);
    for (const std::string text : {"0930-1600:23456#20300515/0930-1300:23456#20300516/0930-1600:23456",
                                   "0930-1600:3456|1000-1500:2", "0930-1200A0900U1300-1600"}) {
        std::vector<Question> questions;
        for (const char* timeframe : {"15", "240", "D", "W", "M"})
            questions.push_back(question(timeframe, text, "America/New_York"));
        const auto times = compare(text, bars, [&](std::size_t, const auto& put) {
            for (const auto& q : questions) put(q);
        });
        require(times != 0, "NOT COMPARED " + text + ": no bar");
    }
}

// With a break in the hours, bars of minutes start where the feed's day opened
// late. The table of those days comes and goes within one engine call.
void day_that_opens_late() {
    const std::string zone = "America/New_York", hours = "0930-1130,1300-1500";
    const Stamp late = utc(5, 7, 17, 20);  // 13:20 in New York
    NativeDayPartition days;
    require(build_native_day_partition(days, zone, hours, {late}, nullptr, 0) && days.late_opens.size() == 1,
            "NOT COMPARED: the day at " + std::to_string(late) + " does not open late");
    const auto bars = bars_from(utc(5, 7, 13), utc(5, 7, 20), minute_ms);
    const auto q = question("60", hours, zone);
    compare("a day that opens late", bars, [&](std::size_t, const auto& put) {
        put(q);
        const NativeDayPartitionScope table(&days);
        put(q);
        put(q);
    });
    const EngineCall call;
    const Stamp bar = utc(5, 7, 18, 5);  // 14:05
    const Stamp usual = ask(q, bar).opens;
    const NativeDayPartitionScope table(&days);
    const Stamp moved = ask(q, bar).opens;
    require(usual == utc(5, 7, 18) && moved == late,
            "the bar at 14:05: expected its opening at 14:00 and with the table at 13:20, got "
                + std::to_string(usual) + " and " + std::to_string(moved));
}

template<class Call>
std::string refusal(Call call) {
    try {
        call();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "";
}

// A wrong session or zone in the script's own words stops it each time. The same
// words from the symbol are not checked, and asking with them first opens no way.
void refusals() {
    struct Words {
        std::string session, zone;
    };
    const Stamp bar = utc(5, 7, 14);
    for (const Words& wrong : {Words{"0930-1600x", "America/New_York"}, Words{"0930-1600", "America/Newyork"}}) {
        const auto own = [&] { (void)ask(question("15", wrong.session, wrong.zone), bar); };
        const auto of_the_symbol = [&] { (void)ask({"15", "regular", "", "1", wrong.zone, wrong.session}, bar); };
        const auto chart_close = [&] {
            (void)pineforge::detail::symbol_session_time_close(bar, "15", wrong.session, wrong.zone, "1");
        };
        const std::string want = refusal(own);
        require(!want.empty(), "NOT COMPARED: no refusal of " + wrong.session + " in " + wrong.zone);
        const EngineCall call;
        for (int i = 0; i < 3; ++i) {
            (void)refusal(of_the_symbol);
            (void)refusal(chart_close);
            const std::string got = refusal(own);
            require(got == want, "expected '" + want + "', got '" + got + "'");
        }
    }
}

// An edit at the end of the text must take effect inside a previously
// answered bar. The bad entry alone is named when there are several.
void first_bad_bar() {
    const EngineCall call;
    auto q = question("60", "0900-1200,1300-1600A1300", "UTC");
    int bar = 0;
    const auto message = refusal([&] {
        for (; bar < 10; ++bar) {
            if (bar == 7) q.session.back() = 'x';
            (void)ask(q, utc(5, 6, 10, bar));
        }
    });
    require(bar == 7 && message == "incorrect entry syntax - 1300-1600A130x",
            "expected a bad entry at bar 7, got '" + message + "' at bar " + std::to_string(bar));
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto part : {around_the_changes, one_part_apart, changing_hours, several_days, many_questions,
                            words_of_a_symbol, new_run, hours_by_date, day_that_opens_late, refusals, first_bad_bar}) {
        try {
            part();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << error.what() << '\n';
            ok = false;
        }
    }
    return ok ? 0 : 1;
}
