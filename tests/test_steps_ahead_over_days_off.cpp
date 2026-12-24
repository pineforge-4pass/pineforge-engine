#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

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
// millisecond. The questions are asked at the last bar that is over: the script doesn't get one that
// the file leaves unfinished. A bar of weeks or months has its usual opening on the chart, also on a
// first date that the list leaves out. There time() leads on to the first date that trades, as
// recorded on TradingView for the week of a Monday off. A live run still counts every date for a
// chart of several days, weekends too. So the close of the chart's next bar isn't asked there, nor
// "5D" at all, whose bars open on other dates then. All dates, hours and prices are made up.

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
    int length = 2;  // of its days, in minutes: 2 or 390

    // As far as the run knows.
    bool trades(Time date) const {
        return (date + 3) % 7 < 5 && (date != days.off || told == Told::Nobody);
    }
    static Time opens(Time date) { return date * day + (9 * 60 + 30) * minute; }
    Time closes(Time date) const {
        return opens(date) + (date == days.early && told != Told::Nobody ? 1 : length) * minute;
    }
};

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

    bool take(const Market& market) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.length == 2 ? "0930-0932" : "0930-1600");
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
            const bool own = asked.timeframe.empty();
            answers.push_back(pine_time_offset(bar.timestamp, own ? -asked.steps : 0, asked.timeframe, "", "",
                                               own ? 0 : -asked.steps, asked.close));
        }
    }
};

// The minutes of every trading date from 4 August up to `last`, one on the date that ends early.
std::vector<Bar> rows(const Market& market, Time last) {
    std::vector<Bar> bars;
    for (auto date = on(4); date <= last; ++date) {
        if (!market.trades(date)) continue;
        for (int i = 0; i < (date == market.days.early ? 1 : market.length); ++i) {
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
    // The bars that come later, up to the end of November. Of long days three weeks do.
    Reader later, host;
    const auto all = rows(market, market.length == 2 ? native_calendar::native_civil_days(2031, 11, 28) : on(43));
    bool ready = later.take(market);
    if (ready) later.run(all.data(), static_cast<int>(all.size()), "1", chart.timeframe);
    if (!ready || later.last_run_status() || !later.last_error().empty() || later.opened.empty()) {
        say("NOT COMPARED") << "expected the bars of a longer file, got " << later.opened.size() << " and '"
                            << later.last_error() << "'\n";
        return false;
    }
    // Asked at the last chart bar that is over with the file's last row.
    const auto known = rows(market, market.days.last);
    auto last = std::upper_bound(later.opened.begin(), later.opened.end(), known.back().timestamp)
        - later.opened.begin() - 1;
    if (last >= 0 && later.closed[static_cast<std::size_t>(last)] > known.back().timestamp + minute) --last;
    if (last < 0) return true;

    host.questions = chart.questions;
    if (live) {
        auto& questions = host.questions;
        questions.erase(std::remove_if(questions.begin(), questions.end(),
                            [](const Question& asked) { return asked.timeframe.empty() && asked.close; }),
                        questions.end());
    }
    host.asked_at = later.opened[static_cast<std::size_t>(last)];
    ready = host.take(market);
    if (ready && live) {
        // The rows go on for a week, since only the next one can show that a chart bar is over. A live
        // run wants to hear that nothing traded in between.
        const auto fed = rows(market, market.days.last + 7);
        constexpr std::size_t warmup = 5;
        ready = host.stream_begin(fed.data(), static_cast<int>(warmup), "1", chart.timeframe);
        for (auto i = warmup; ready && i < fed.size(); ++i) {
            if (fed[i].timestamp - fed[i - 1].timestamp > minute) ready = host.stream_advance_time(fed[i].timestamp);
            ready = ready && host.stream_push_bar(fed[i]);
        }
        ready = ready && host.stream_end(false);
    } else if (ready) {
        host.run(known.data(), static_cast<int>(known.size()), "1", chart.timeframe);
    }
    if (!ready || host.last_run_status() || !host.last_error().empty()
        || host.answers.size() != host.questions.size()) {
        say("NOT COMPARED") << "expected " << host.questions.size() << " answers at " << host.asked_at
                            << " and no error, got " << host.answers.size() << " and '" << host.last_error()
                            << "', with bars at";
        for (const auto open : host.opened) std::cerr << ' ' << open;
        std::cerr << '\n';
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < host.questions.size(); ++i) {
        const auto& asked = host.questions[i];
        const auto next = static_cast<std::size_t>(last + asked.steps);
        if (asked.timeframe.empty() && next >= later.opened.size()) {
            say("NOT COMPARED") << "expected more than " << next << " bars of a longer file, got "
                                << later.opened.size() << '\n';
            return false;
        }
        auto want = !asked.timeframe.empty() ? requested(market, asked, host.asked_at / day)
            : asked.close ? later.closed[next] : later.opened[next];
        if (market.told == Told::List && want == Market::opens(market.days.off)) {
            auto first = market.days.off;
            while (!market.trades(first)) ++first;
            want = Market::opens(first);
        }
        // A week or a month that the file has begun opens there with its first chart bar.
        if (!asked.timeframe.empty() && requested(market, {asked.timeframe, asked.steps, false}, host.asked_at / day)
                <= known.back().timestamp) continue;
        if (host.answers[i] == want) continue;
        say("FAIL") << (asked.close ? "time_close(\"" : "time(\"") << asked.timeframe << "\"), " << asked.steps
                    << " ahead of " << host.asked_at << ", expected " << want << ", got " << host.answers[i] << '\n';
        ok = false;
    }
    return ok;
}

}  // namespace

int main() {
    bool ok = true;
    for (const auto& chart : charts)
        for (const auto& days : cases) {
            for (const auto told : {Told::List, Told::Date, Told::Nobody}) ok &= check(chart, {days, told}, false);
            if (chart.timeframe != "5D") ok &= check(chart, {days, Told::List}, true);
        }
    // On days of 390 minutes steps by the millisecond would take minutes.
    ok &= check({"2D", {{"", 1, false}, {"W", 1, false}, {"W", 1, true}}}, {cases[0], Told::List, 390}, false);
    return ok ? 0 : 1;
}
