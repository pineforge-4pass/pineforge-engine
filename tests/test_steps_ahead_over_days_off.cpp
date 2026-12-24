#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// From the last bar of a file time() and time_close() lead on to the bars that come next. On a chart
// of several days, weeks or months these are the ones that a longer file shows there, whether the run
// knows a day off from the list of all trading days or from its date. A day off that nobody told
// counts as the hours have it. On the way there no step goes through the hours of a day off by the
// millisecond. All dates, hours and prices are made up.

namespace {
using namespace pineforge;
using Time = std::int64_t;
constexpr Time minute = 60'000, day = 1440 * minute;

// Dates counted from 31 July 2031 as days since 1970. The 25th is a Monday, the 32nd 1 September.
constexpr Time on(int date) { return native_calendar::native_civil_days(2031, 8, date); }

struct Case {
    const char* name;
    Time off;    // a weekday without trading
    Time early;  // a weekday that ends after its first minute
    Time last;   // the last date of the file
};
constexpr Time none = 0;
constexpr Case cases[] = {
    {"the last day of the week is off", on(29), none, on(28)},
    {"the first day of the week is off", on(25), none, on(22)},
    {"the first day of the month is off", on(32), none, on(29)},
    {"a day inside the week is off", on(27), none, on(26)},
    {"the last day of the week ends early", none, on(22), on(22)},
};

enum class Told { List, Date, Nobody };

struct Market {
    const Case& days;
    Told told;

    // As far as the run knows.
    bool trades(Time date) const {
        return (date + 3) % 7 < 5 && (date != days.off || told == Told::Nobody);
    }
    static Time opens(Time date) { return date * day + (9 * 60 + 30) * minute; }
    Time closes(Time date) const {
        return opens(date) + (date == days.early && told != Told::Nobody ? 1 : 2) * minute;
    }
};

// How many timeframes have been read from their text, at least one in each step. Only the debug
// library counts them.
std::uint64_t timeframes_read() {
#if PINEFORGE_LIBRARY_DEBUG_CHECKS
    return tz_util::ZoneRestoreScope::timeframes_read_for_test;
#else
    return 0;
#endif
}

struct Question {
    std::string timeframe;  // empty for the chart's own
    int steps;
    bool close;
};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Time> opened, closed;  // the chart's bars
    std::vector<Question> questions;   // asked at the chart bar that opens at `asked_at`
    Time asked_at = 0;
    std::vector<Time> answers;
    std::vector<std::uint64_t> read;   // timeframes for each of them

    bool take(const Market& market) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-0932");
        const auto key = [](Time date) {
            const auto civil = native_calendar::native_civil_date(date);
            return static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
        };
        if (market.told == Told::Nobody) return true;
        if (market.told == Told::Date)
            return market.days.off ? add_session_holiday(key(market.days.off))
                                   : add_session_correction(key(market.days.early), "0930-0931");
        std::vector<std::pair<Time, Time>> days;
        for (auto date = native_calendar::native_civil_days(2031, 1, 1);
             date < native_calendar::native_civil_days(2032, 7, 1); ++date)
            if (market.trades(date)) days.emplace_back(Market::opens(date), market.closes(date));
        return set_symbol_calendar(days);
    }

private:
    void on_source_bar(const Bar& bar) override {
        opened.push_back(bar.timestamp);
        closed.push_back(time_close());
        if (bar.timestamp != asked_at) return;
        for (const auto& asked : questions) {
            const auto before = timeframes_read();
            const bool own = asked.timeframe.empty();
            answers.push_back(pine_time_offset(bar.timestamp, own ? -asked.steps : 0, asked.timeframe, "", "",
                                               own ? 0 : -asked.steps, asked.close));
            read.push_back(timeframes_read() - before);
        }
    }
};

// The two minutes of every trading date from 4 August up to `last`, one on the date that ends early.
std::vector<Bar> rows(const Market& market, Time last) {
    std::vector<Bar> bars;
    for (auto date = on(4); date <= last; ++date) {
        if (!market.trades(date)) continue;
        for (int i = 0; i < (date == market.days.early ? 1 : 2); ++i) {
            const double price = 100 + static_cast<double>(bars.size() % 10);
            bars.push_back({price, price, price, price, 1, Market::opens(date) + i * minute});
        }
    }
    return bars;
}

// Where the week or the month `steps` behind the one of `date` opens, or closes.
Time requested(const Market& market, const Question& asked, Time date) {
    const auto civil = native_calendar::native_civil_date(date);
    const auto month = [&](int ahead) {
        return native_calendar::native_civil_days(civil.year, civil.month + ahead, 1);
    };
    const bool week = asked.timeframe == "W";
    const Time monday = date - (date + 3) % 7 + 7 * asked.steps;
    Time first = week ? monday : month(asked.steps);
    Time last = (week ? monday + 7 : month(asked.steps + 1)) - 1;
    while (!market.trades(first)) ++first;
    while (!market.trades(last)) --last;
    return asked.close ? market.closes(last) : Market::opens(first);
}

struct Chart {
    std::string timeframe;
    std::vector<Question> questions;
};
const std::vector<Chart> charts{
    {"2D", {{"", 1, false}, {"", 1, true}, {"", 2, false}, {"", 5, false},
            {"W", 1, false}, {"W", 1, true}, {"W", 2, false}, {"W", 5, false}}},
    {"3D", {{"", 1, false}, {"", 1, true}, {"", 2, false}, {"", 5, false},
            {"W", 1, false}, {"W", 1, true}, {"W", 2, false}}},
    {"5D", {{"", 1, false}, {"", 1, true}, {"", 2, false}, {"", 5, false}, {"M", 1, false}}},
    {"W", {{"", 1, false}, {"", 1, true}, {"", 2, false}, {"", 5, false}}},
    {"2W", {{"", 1, false}, {"", 1, true}, {"", 2, false}, {"M", 1, false}, {"M", 1, true}}},
    {"2M", {{"", 1, false}}},
};

bool check(const Chart& chart, const Market& market, bool live) {
    const char* const told = market.told == Told::List ? "by the list of all trading days"
        : market.told == Told::Date ? "by its date" : "by nobody";
    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << ' ' << chart.timeframe << ", " << market.days.name << ", told " << told
                         << (live ? ", live: " : ": ");
    };
    // The bars that come later, up to the end of November.
    Reader later, host;
    const auto all = rows(market, native_calendar::native_civil_days(2031, 11, 28));
    bool ready = later.take(market);
    if (ready) later.run(all.data(), static_cast<int>(all.size()), "1", chart.timeframe);
    if (!ready || later.last_run_status() || !later.last_error().empty() || later.opened.empty()) {
        say("NOT COMPARED") << "expected the bars of a longer file, got " << later.opened.size() << " and '"
                            << later.last_error() << "'\n";
        return false;
    }
    // Asked at the last chart bar that is over in the file.
    const auto last = std::upper_bound(later.closed.begin(), later.closed.end(), market.closes(market.days.last))
        - later.closed.begin() - 1;
    if (last < 0) return true;

    host.questions = chart.questions;
    host.asked_at = later.opened[static_cast<std::size_t>(last)];
    // A live run goes on, for the next row can be the one that shows the bar as over. It keeps no rows
    // behind its history.
    const auto known = rows(market, market.days.last + (live ? 7 : 0));
    ready = host.take(market);
    if (ready && live) {
        constexpr std::size_t warmup = 5;
        ready = host.stream_begin(known.data(), static_cast<int>(warmup), "1", chart.timeframe);
        for (auto i = warmup; ready && i < known.size(); ++i) {
            // Without the time a date that has no rows would be a gap.
            const auto now = known[i].timestamp;
            if (now / day != known[i - 1].timestamp / day) ready = host.stream_advance_time(now);
            ready = ready && host.stream_push_bar(known[i]);
        }
        ready = ready && host.stream_end(false);
    } else if (ready) {
        host.run(known.data(), static_cast<int>(known.size()), "1", chart.timeframe);
    }
    if (!ready || host.last_run_status() || !host.last_error().empty()
        || host.answers.size() != chart.questions.size()) {
        say("NOT COMPARED") << "expected " << chart.questions.size() << " answers and no error, got "
                            << host.answers.size() << " and '" << host.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < chart.questions.size(); ++i) {
        const auto& asked = chart.questions[i];
        const bool own = asked.timeframe.empty();
        const auto next = static_cast<std::size_t>(last + asked.steps);
        if (own && next >= later.opened.size()) {
            say("NOT COMPARED") << "expected more than " << next << " bars of a longer file, got "
                                << later.opened.size() << '\n';
            return false;
        }
        // A live run closes a chart bar that hasn't begun by the hours alone.
        if (live && own && asked.close) continue;
        auto want = !own ? requested(market, asked, host.asked_at / day)
            : asked.close ? later.closed[next] : later.opened[next];
        // A bar of weeks or months is stamped with its first weekday, also where only the list leaves
        // that one out. The step names the first one that trades.
        while (own && !asked.close && !market.trades(want / day)) want += day;
        const auto question = std::string(asked.close ? "time_close(\"" : "time(\"") + asked.timeframe + "\"), "
            + std::to_string(asked.steps) + " ahead of " + std::to_string(host.asked_at);
        if (host.answers[i] != want) {
            say("FAIL") << question << ", expected " << want << ", got " << host.answers[i] << '\n';
            ok = false;
        }
        constexpr std::uint64_t most = 2'000;
        if (host.read[i] > most) {
            say("FAIL") << question << ", expected no more than " << most << " timeframes read, got "
                        << host.read[i] << '\n';
            ok = false;
        }
    }
    return ok;
}

// Stops at the first wrong run: a step that creeps takes its time.
bool check_all(const Chart& chart) {
    for (const auto& days : cases)
        for (const auto told : {Told::List, Told::Date, Told::Nobody}) {
            // Without a word of its early end the last bar isn't over.
            if (told == Told::Nobody && days.early) continue;
            if (!check(chart, {days, told}, false)) return false;
            if (told == Told::List && !check(chart, {days, told}, true)) return false;
        }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& chart : charts) ok &= check_all(chart);
    return ok ? 0 : 1;
}
