#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// A market with a night ahead of the day trades the night of its Mondays on one evening, corn on Sunday's and
// others on Friday's, whatever the days in its hours say. Its rows show it, and so do the stamps of the
// exchange's own daily bars: recorded on TradingView for time("D") and for the chart's bars of days and weeks
// (test_chart_monday_opens_on_sunday.cpp). So each period that begins with such a Monday opens there: for
// time() of a day, a week, a month, two days and two weeks, and as the time of a requested day or week. On a
// chart within the day the period before it "closes where the next one opens" (timeframe_time_close), also
// for time_close() that steps over bars. Where the data hold no night of that Monday, because they begin
// later or end before it, the market's other Mondays tell. A request shows no week that the data don't hold
// from its beginning on. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
    bool sunday;                            // the evening of Monday's night, else Friday's
};
constexpr Market markets[]{{"1900-0745,0830-1320:23456", 1140, 1905, 510, 800, true},
                           {"1900-0745U0830-1320:23456", 1140, 1905, 510, 800, true},
                           {"1900-0745,0830-1320", 1140, 1905, 510, 800, true},
                           {"1500-0500,0845-1345:23456", 900, 1740, 525, 825, false},
                           {"1500-0500,0845-1345", 900, 1740, 525, 825, false}};

Stamp opening(const Market& market, Stamp date) {
    const auto evening = weekday(date) > 1 || market.sunday ? date - 1 : date - 3;
    return (evening * 1440 + market.evening) * minute;
}
Stamp close_of(const Market& market, Stamp date) { return (date * 1440 + market.closes) * minute; }

// The first trading date of the period that holds this one. Two days count from the year's first trading
// date on, and two weeks from its first Monday on, the 7th.
Stamp first_of(const std::string& timeframe, Stamp date) {
    if (timeframe == "D") return date;
    const Stamp week = date - weekday(date) + 1;
    if (timeframe == "W") return week;
    if (timeframe == "2W") return week - (week - on(1, 7)) % 14;
    if (timeframe == "M") {
        const auto civil = native_calendar::native_civil_date(date);
        auto first = native_calendar::native_civil_days(civil.year, civil.month, 1);
        while (weekday(first) > 5) ++first;
        return first;
    }
    Stamp dates = 0;
    for (Stamp day = on(1, 1); day < date; ++day) dates += weekday(day) < 6;
    if (dates % 2 == 0) return date;
    return weekday(date) == 1 ? date - 3 : date - 1;
}
Stamp next_of(const std::string& timeframe, Stamp date) {
    auto next = date;
    do ++next;
    while (weekday(next) > 5 || first_of(timeframe, next) == first_of(timeframe, date));
    return next;
}

struct Request {
    const char* timeframe;
    bool ahead;
};
constexpr const char* timeframes[]{"D", "W", "M", "2D", "2W"};
constexpr const char* stepping[]{"W", "2W"};
constexpr Request requests[]{{"D", false}, {"D", true}, {"W", false}, {"W", true}};
constexpr std::size_t known = std::size(requests);

std::vector<std::string> names() {
    std::vector<std::string> all;
    for (const std::string timeframe : timeframes)
        for (const char* word : {"time(\"", "time_close(\""}) all.push_back(word + timeframe + "\")");
    for (const std::string timeframe : stepping) all.push_back("time_close(\"" + timeframe + "\", 0, 0)");
    for (const char* made : {"", ", made during the run"})
        for (const auto& [timeframe, ahead] : requests)
            all.push_back("time in a request for \"" + std::string(timeframe) + '"'
                          + (ahead ? " with lookahead" : "") + made);
    return all;
}
using Times = std::vector<Stamp>;  // in this order

struct Tape {
    std::vector<Bar> rows;
    std::vector<Times> expected;  // by chart bar
};

// Rows of half an hour or of a day, up to a Friday, and a chart of the rows or of days.
Tape tape_of(const Market& market, Stamp begins, Stamp last, const std::string& input, const std::string& chart) {
    Tape tape;
    const Stamp none = na<Stamp>();
    Stamp ended[]{none, none};  // where the last whole day and week open that are over
    const auto add = [&](Stamp at, Stamp date, bool last_row) {
        const auto price = static_cast<double>(tape.rows.size() + 1);
        tape.rows.push_back({price, price, price, price, 1, at});
        if (chart == "1D" && !last_row) return;
        Times times;
        for (const std::string timeframe : timeframes) {
            const auto next = next_of(timeframe, date);
            times.push_back(opening(market, first_of(timeframe, date)));
            times.push_back(chart == "1D" ? close_of(market, weekday(next) == 1 ? next - 3 : next - 1)
                            : timeframe == "D" ? close_of(market, date) : opening(market, next));
        }
        for (const std::string timeframe : stepping) {
            const auto next = next_of(timeframe, date);
            times.push_back(chart == "1D" ? close_of(market, next - 3) : opening(market, next));
        }
        const Stamp firsts[]{date, first_of("W", date)};
        Times shown;
        for (const std::size_t week : {0, 1}) {
            const auto now = firsts[week] < begins ? none : opening(market, firsts[week]);
            if (last_row && (!week || weekday(date) == 5)) ended[week] = now;
            shown.push_back(ended[week]);
            shown.push_back(now);
        }
        for (int way = 0; way < 2; ++way) times.insert(times.end(), shown.begin(), shown.end());
        tape.expected.push_back(times);
    };
    for (Stamp date = begins; date <= last; ++date) {
        if (weekday(date) > 5) continue;
        const auto night = opening(market, date);
        if (input == "1D") {
            add(night, date, true);
            continue;
        }
        for (int at = 0; at < market.night_end - market.evening; at += 30) add(night + at * minute, date, false);
        for (int at = market.opens; at < market.closes; at += 30)
            add((date * 1440 + at) * minute, date, at + 30 >= market.closes);
    }
    return tape;
}

class Script final : public source::PineStrategyHost {
public:
    std::vector<Times> reads;

    Script() {
        runtime_contexts().enable_history();
        for (Stamp& time : now_) time = na<Stamp>();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < known; ++i)
            register_security_eval(static_cast<int>(i), requests[i].timeframe, input_tf_, requests[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || requests[id].ahead) now_[id] = bar.timestamp;
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        Times times;
        for (const std::string timeframe : timeframes) {
            times.push_back(pine_time(bar.timestamp, timeframe, "", "", script_tf_, zone, hours));
            times.push_back(pine_time_close(bar.timestamp, timeframe, "", "", script_tf_, zone, hours));
        }
        for (const std::string timeframe : stepping)
            times.push_back(pine_time_offset(bar.timestamp, 0, timeframe, "", "", 0, true));
        // Each request takes the rows that the run gives this chart bar, and then hears that they are all.
        const auto given = runtime_security_frontier();
        for (std::size_t i = 0; i < known; ++i) {
            if (made_.size() == i)
                made_.push_back(make_runtime_security_cursor(requests[i].timeframe, requests[i].ahead, false, false));
            const auto take = [&](const Bar& requested, bool complete) {
                if (complete || requests[i].ahead) now_[known + i] = requested.timestamp;
            };
            for (auto row = fed_; row < given; ++row)
                made_[i].feed({runtime_contexts().row(row).value(), row, row + 1}, take, [] {});
            made_[i].feed({{}, given, given, false}, take, [] {});
        }
        fed_ = given;
        times.insert(times.end(), std::begin(now_), std::end(now_));
        reads.push_back(times);
    }

    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    Stamp now_[2 * known];
};

// A time as the month, the date and the clock, such as 4-14/1900.
std::string when(Stamp time) {
    if (is_na(time)) return "nothing";
    const auto date = native_calendar::native_civil_date(time / (1440 * minute));
    const auto of_day = time / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + '/'
        + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}

bool check(const Market& market, Stamp begins, Stamp last, const std::string& input, const std::string& chart) {
    const auto tape = tape_of(market, begins, last, input, chart);
    Script script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    script.run(tape.rows.data(), static_cast<int>(tape.rows.size()), input, chart);
    const auto name = std::string(market.hours) + ", rows " + input + ", chart " + chart + ", from "
        + when(tape.rows.front().timestamp) + " on";
    if (script.last_run_status() || !script.last_error().empty() || script.reads.size() != tape.expected.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << tape.expected.size()
                  << " chart bars without an error, got " << script.reads.size() << " and '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    const auto words = names();
    for (std::size_t word = 0; word < words.size(); ++word) {
        std::size_t wrong = 0, first = 0;
        for (std::size_t bar = 0; bar < tape.expected.size(); ++bar)
            if (script.reads[bar][word] != tape.expected[bar][word] && !wrong++) first = bar;
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", " << words[word] << ": " << wrong << " of " << tape.expected.size()
                  << " chart bars, the first is number " << first << ": expected " << when(tape.expected[first][word])
                  << ", got " << when(script.reads[first][word]) << '\n';
    }
    return ok;
}

// A day off that the run lists can come right behind the data, so that no row shows whether the night in front of it
// trades. The usual hours go on then: the day behind the day off opens on the evening right before its own date, and
// so do the week and the month that begin with it, though nobody trades on the day off. Recorded on TradingView for a
// market with its Mondays on Friday's evening, on charts of four hours, of days and of weeks. The exchange's own daily
// bar of that day can be stamped on the evening in front of the day off. This shows that the night trades, and then
// the day opens there. One that is stamped at midnight says nothing of the night.
class LastBar final : public source::PineStrategyHost {
public:
    std::vector<Times> ahead;  // by chart bar

private:
    void on_source_bar(const Bar& bar) override {
        const auto now = bar.timestamp;
        const auto close = [&](const char* timeframe) {
            return pine_time_close(now, timeframe, "", "", script_tf_, syminfo_.timezone, syminfo_.session);
        };
        ahead.push_back({close("W"), close("M"), pine_time_offset(now, 0, "W", "", "", -1, false),
                         pine_time_offset(now, -1, "W", "", "", 0, false),
                         pine_time_offset(now, -1, "W", "", "", 1, false)});
    }
};
constexpr const char* asked_ahead[]{"time_close(\"W\")", "time_close(\"M\")", "time(\"W\") one week ahead",
                                    "time(\"W\") one bar ahead", "time(\"W\") one bar ahead and one week back"};

// The opening of this date where the night in front of a day off trades.
Stamp night_beside(const Market& market, Stamp date, Stamp off) {
    do --date;
    while (!market.sunday && (weekday(date) > 5 || date == off));
    return (date * 1440 + market.evening) * minute;
}

// The exchange's file goes on for `filed` trading dates behind the data. With none of them the run has no file.
bool check_day_off(const Market& market, Stamp last, Stamp off, int filed, bool at_opening) {
    const auto trades = [&](Stamp date) { return weekday(date) < 6 && date != off; };
    const auto opens = [&](Stamp date) {
        return at_opening ? night_beside(market, date, off) : opening(market, date);
    };
    // The next trading date, and the first one of another week or month.
    const auto behind = [&](const char* timeframe) {
        auto date = last;
        do ++date;
        while (!trades(date) || (timeframe && first_of(timeframe, date) == first_of(timeframe, last)));
        return date;
    };
    const auto week = opens(behind("W")), next = behind(nullptr);
    const bool same_week = first_of("W", next) == first_of("W", last);
    const Times ahead{week, opens(behind("M")), week, same_week ? opens(first_of("W", last)) : week,
                      opens(first_of("W", next) - 7)};

    const auto rows = tape_of(market, on(4, 8), last, "30", "30").rows;
    std::vector<Bar> daily;
    for (auto date = on(4, 8); filed > 0; ++date) {
        if (!trades(date)) continue;
        if (date > last) --filed;
        daily.push_back({100, 100, 100, 100, 1, at_opening ? opens(date) : date * 1440 * minute});
    }
    LastBar script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    const auto civil = native_calendar::native_civil_date(off);
    const bool told = script.add_session_holiday(static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day))
        && (daily.empty()
            || script.set_native_security_feed("1D", daily.data(), static_cast<int>(daily.size())));
    if (told) script.run(rows.data(), static_cast<int>(rows.size()), "30", "30");
    auto name = std::string(market.hours) + ", " + when(off * 1440 * minute)
        + " is a listed day off behind the data, which end at " + when(rows.back().timestamp);
    if (!daily.empty()) name += ", beside daily bars up to " + when(daily.back().timestamp);
    if (!told || script.last_run_status() || !script.last_error().empty() || script.ahead.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run without an error, got '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    const auto& got = script.ahead.back();
    for (std::size_t i = 0; i < ahead.size(); ++i) {
        if (got[i] == ahead[i]) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", " << asked_ahead[i] << ": expected " << when(ahead[i]) << ", got "
                  << when(got[i]) << '\n';
    }
    return ok;
}

// A live run keeps no bars behind its history, and this can hold no Monday's night: here it is a single Wednesday.
// Then the first one that comes live tells on which evening the market trades these nights. From its first bar on the
// run names the next Monday's ahead of time, as one over all bars does.
bool check_live(const Market& market) {
    const auto tape = tape_of(market, on(4, 10), on(4, 26), "30", "30");
    LastBar script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    std::size_t row = 0;
    while (tape.rows[row].timestamp < opening(market, on(4, 11))) ++row;
    bool played = script.stream_begin(tape.rows.data(), static_cast<int>(row), "30", "30");
    for (; played && row < tape.rows.size(); ++row) played = script.stream_push_bar(tape.rows[row]);
    played = played && script.stream_end(false);
    const auto name = std::string(market.hours) + ", live behind a single Wednesday";
    if (!played || !script.last_error().empty() || script.ahead.size() != tape.rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run without an error, got '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    constexpr std::size_t week_ends = 3;  // time_close("W") in names()
    for (const std::size_t asked : {0, 2}) {
        std::size_t wrong = 0, first = 0;
        for (std::size_t bar = 0; bar < tape.rows.size(); ++bar)
            if (tape.rows[bar].timestamp >= opening(market, on(4, 15))
                && script.ahead[bar][asked] != tape.expected[bar][week_ends] && !wrong++) first = bar;
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", " << asked_ahead[asked] << ": " << wrong << " chart bars, the first at "
                  << when(tape.rows[first].timestamp) << ": expected " << when(tape.expected[first][week_ends])
                  << ", got " << when(script.ahead[first][asked]) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets) {
        // The last date with data, and the day off: a Friday, a Monday and a month's last day right behind the data,
        // and one that comes weeks later, so that an ordinary weekend follows.
        for (const auto& [last, off] : {std::pair(on(4, 25), on(4, 26)), std::pair(on(4, 26), on(4, 29)),
                                        std::pair(on(4, 29), on(4, 30)), std::pair(on(4, 26), on(5, 20))}) {
            ok &= check_day_off(market, last, off, 0, false);
            // A night apart from its day. Joined by U the two are one session, which counts by another rule.
            if (std::string(market.hours).find('U') != std::string::npos) continue;
            for (const int filed : {1, 8})
                for (const bool at_opening : {false, true}) ok &= check_day_off(market, last, off, filed, at_opening);
        }
        for (const auto begins : {on(4, 8), on(4, 10)})  // a Monday, and a Wednesday with its Tuesday's evening
            for (const auto& [input, chart] : {std::pair("30", "30"), std::pair("30", "1D"), std::pair("1D", "1D")})
                ok &= check(market, begins, on(4, 26), input, chart);
        // The next month begins with a Monday, three weeks behind the end of these data.
        ok &= check(market, on(3, 4), on(3, 8), "30", "30");
        // A stream takes the bars of a Sunday only beside hours that name no days (docs/pages/native-engine.md).
        if (std::string(market.hours).find(':') == std::string::npos) ok &= check_live(market);
    }
    return ok ? 0 : 1;
}
