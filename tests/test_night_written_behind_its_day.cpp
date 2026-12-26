#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// "A part over midnight ends on its trading date, wherever it stands in the text" (docs/pages/native-engine.md,
// "Session strings"). So 0800-1300,1800-0400 and 1800-0400,0800-1300 are the same hours: a trading day opens in the
// night in front of its day part, has the date of that one and closes with it. Friday's night is Monday's. TradingView
// reads a script's own hours in time() and time_close() so, as recorded there. A chart's hours go by the same words.
//
// Each pair of texts is asked for the same days, weeks, months and bars of an hour and of four, and both run over the
// same bars: with a comma and with U, with weekdays and without, on one grid over the break and on two, with an F that
// says the same, with an entry of its own for Monday and with one from a date on. The run shows its days, the requests
// for a day, for two, for a week and for a month, and the day's opening and its close, over history and live. A day off
// is told by its own date, that of the day part. The hours with the night in front are the control.
//
// Every other part stays where it is written, for the text runs in time. An evening that closes before midnight opens
// the day in front of a night, and behind the day part it closes the same date. So it is with a part that names an
// earlier day with F, and behind a night in front nothing moves at all. The hours, the dates and the prices are made
// up, and each bar has its number for a price.
//
// NOT ASKED YET: where a U joins the night and the day part of named days, time_close("D") inside Friday's night on a
// chart within the day. It is the close of a Saturday there, in both orders of the text.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month; }

// A Monday and a Friday, with the end of April on a Tuesday and that of May on a Friday. The day off is a Wednesday,
// and the live part begins with one, a week ahead of it.
constexpr Stamp first = on(4, 1), last = on(6, 14), live_from = on(5, 15), day_off = on(5, 22);

struct Part { int opens, closes; };  // in minutes of the date on which it opens
struct Hours {
    std::string night_first, night_behind;
    Part night;
    std::vector<Part> day;
    bool on_sunday = false;    // when Monday's night trades, else on Friday
    bool asks_friday = true;   // for time_close("D") inside Friday's night, too (NOT ASKED YET)
};
const Part evening{18 * 60, 28 * 60};
const std::vector<Part> morning{{8 * 60, 13 * 60}};
const std::vector<Hours> pairs{
    {"1800-0400,0800-1300", "0800-1300,1800-0400", evening, morning},
    {"1800-0400,0800-1300:23456", "0800-1300,1800-0400:23456", evening, morning},
    {"1800-0400U0800-1300:23456", "0800-1300U1800-0400:23456", evening, morning, false, false},
    {"1800-0400U0800-1300", "0800-1300U1800-0400", evening, morning, true},
    {"1800F-0400,0800-1300:23456", "0800-1300,1800F-0400:23456", evening, morning},
    {"2000-0600,0730-1200:23456", "0730-1200,2000-0600:23456", {20 * 60, 30 * 60}, {{7 * 60 + 30, 12 * 60}}},
    {"2100-0200,0900-1030,1100-1500", "0900-1030,1100-1500,2100-0200", {21 * 60, 26 * 60},
     {{9 * 60, 10 * 60 + 30}, {11 * 60, 15 * 60}}},
    {"1800-0400,0800-1300:3456|1800F3-0400F2,0800-1300:2", "0800-1300,1800-0400:3456|1800F3-0400F2,0800-1300:2",
     evening, morning},
    {"1800-0400,0800-1300:23456#20300506/1800-0400,0800-1300:23456",
     "0800-1300,1800-0400:23456#20300506/0800-1300,1800-0400:23456", evening, morning},
};

std::string text(Stamp ms) {
    const auto date = native_calendar::native_civil_date(ms / (1440 * minute));
    const auto of_day = ms / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + '/'
        + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}

// ---- The hours alone ----

bool same_hours(const std::string& one, const std::string& other) {
    const auto a = native_calendar::parse_session(one, "UTC"), b = native_calendar::parse_session(other, "UTC");
    if (!a || !b) {
        std::cerr << "NOT COMPARED: the hours " << one << " and " << other << '\n';
        return false;
    }
    std::size_t wrong = 0;
    std::string found;
    const auto differ = [&](const std::string& what, Stamp at, Stamp want, Stamp got) {
        if (!wrong++) found = what + " at " + text(at) + " is " + text(got) + ", not " + text(want);
    };
    for (Stamp at = first * 1440 * minute; at < on(5, 13) * 1440 * minute; at += 90 * minute) {
        const auto want = native_calendar::session_day_at(*a, at), got = native_calendar::session_day_at(*b, at);
        if (!want || !got) {
            if (want.has_value() != got.has_value()) differ("a day", at, 0, 0);
        } else if (want->origin_ms != got->origin_ms) {
            differ("the day's opening", at, want->origin_ms, got->origin_ms);
        } else if (want->next_origin_ms != got->next_origin_ms || want->spans != got->spans) {
            differ("the next day's opening", at, want->next_origin_ms, got->next_origin_ms);
        } else if (want->ordinal != got->ordinal) {
            differ("the date", at, want->ordinal * 1440 * minute, got->ordinal * 1440 * minute);
        }
        for (const std::string timeframe : {"60", "240", "D", "W", "M"}) {
            const auto period = native_calendar::parse_timeframe(timeframe);
            const auto x = native_calendar::interval_containing(*a, *period, at),
                       y = native_calendar::interval_containing(*b, *period, at);
            if (!x || !y) {
                if (x.has_value() != y.has_value()) differ("a bar of " + timeframe, at, 0, 0);
            } else if (x->open_ms != y->open_ms) {
                differ("the opening of " + timeframe, at, x->open_ms, y->open_ms);
            } else if (x->last_traded_close_ms != y->last_traded_close_ms) {
                differ("the close of " + timeframe, at, x->last_traded_close_ms, y->last_traded_close_ms);
            } else if (x->next_period_open_ms != y->next_period_open_ms) {
                differ("the opening behind " + timeframe, at, x->next_period_open_ms, y->next_period_open_ms);
            }
        }
    }
    if (!wrong) return true;
    std::cerr << "FAIL the hours " << other << " beside " << one << ": " << wrong << ", first " << found << '\n';
    return false;
}

// What the day of a Wednesday is, by a moment inside it, where the text stays as it is written.
struct Stays {
    const char* hours;
    int moment, opens, closes;  // in minutes of that Wednesday
};
constexpr Stays stays[]{
    {"2000-2200,2230-0100,0900-1130,1330-1500:23456", 9 * 60 + 30, 20 * 60 - 1440, 15 * 60},
    {"1500-2000,2100-0500,0845-1345:23456", 9 * 60, 15 * 60 - 1440, 13 * 60 + 45},
    {"0845-1345,2100-2300:23456", 21 * 60 + 30, 8 * 60 + 45, 23 * 60},
    {"1800-0200,0900-1500,2200-0600:23456", 9 * 60 + 30, 18 * 60 - 1440, 15 * 60},
};
bool stays_in_time(const Stays& one) {
    const Stamp midnight = on(4, 10) * 1440;
    const auto hours = native_calendar::parse_session(one.hours, "UTC");
    const auto day = hours ? native_calendar::session_day_at(*hours, (midnight + one.moment) * minute) : std::nullopt;
    if (!day || day->spans.empty()) {
        std::cerr << "NOT COMPARED: the hours " << one.hours << '\n';
        return false;
    }
    const Stamp opens = (midnight + one.opens) * minute, closes = (midnight + one.closes) * minute;
    const Stamp from = day->origin_ms, until = day->spans.back().second;
    if (from == opens && until == closes && day->ordinal == on(4, 10)) return true;
    std::cerr << "FAIL the hours " << one.hours << ": the day at " << text((midnight + one.moment) * minute)
              << " goes from " << text(from) << " to " << text(until) << " and has the date "
              << text(day->ordinal * 1440 * minute) << ", not from " << text(opens) << " to " << text(closes) << '\n';
    return false;
}

// ---- Runs ----

constexpr std::array<const char*, 4> requests{"D", "2D", "W", "M"};
using Closes = std::array<double, requests.size()>;

// What a script sees on a chart bar: the bar, the last whole requested ones, and the opening and the close of its day.
struct Look {
    Stamp stamp;
    double open, close;
    Closes closes;
    Stamp day_opens, day_closes;
};
struct Data {
    std::vector<Bar> rows;  // of half an hour
    std::vector<Look> by_row, by_day;
    std::size_t known = 0;  // the rows ahead of the live part
};

Data data_of(const Hours& hours, bool one_off) {
    Data data;
    Closes shown{};
    int number = 0;  // of the trading date in its year: two days are the first and the second one, and so on
    for (Stamp date = on(1, 1); date <= last; ++date) {
        if (weekday(date) > 5 || (one_off && date == day_off)) continue;
        ++number;
        if (date < first) continue;
        if (date == live_from) data.known = data.rows.size();
        const auto begun = data.rows.size();
        const auto trade = [&](Stamp opens_on, const Part& part) {
            for (int at = part.opens; at < part.closes; at += 30) {
                const auto price = static_cast<double>(data.rows.size() + 1);
                data.rows.push_back({price, price, price, price, 1, (opens_on * 1440 + at) * minute});
            }
        };
        trade(date - (weekday(date) == 1 && !hours.on_sunday ? 3 : 1), hours.night);
        for (const Part& part : hours.day) trade(date, part);
        const Stamp opens = data.rows[begun].timestamp, closes = (date * 1440 + hours.day.back().closes) * minute;
        for (auto row = begun; row < data.rows.size(); ++row) {
            const Bar& bar = data.rows[row];
            data.by_row.push_back({bar.timestamp, bar.open, bar.close, shown, opens, closes});
        }
        // With its last row the day is over, and so is what ends with it.
        const double close = data.rows.back().close;
        shown[0] = close;
        if (number % 2 == 0) shown[1] = close;
        if (weekday(date) == 5) shown[2] = close;
        if (month_of(date + (weekday(date) == 5 ? 3 : 1)) != month_of(date)) shown[3] = close;
        data.by_row.back().closes = shown;
        data.by_day.push_back({opens, data.rows[begun].open, close, shown, opens, closes});
    }
    return data;
}

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;
    std::size_t other_reading = 0;  // the chart bars on which the script's own hours aren't the same in both orders

    Script(const Hours& hours, bool behind) : hours_(hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(behind ? hours.night_behind : hours.night_first);
    }

private:
    const Hours& hours_;
    Closes shown_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests.size(); ++i)
            register_security_eval(static_cast<int>(i), requests[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        const auto &chart = session_timeframe(), &tz = syminfo_.timezone, &session = syminfo_.session;
        const auto day_opens = [&](const std::string& own) {
            return pine_time(bar.timestamp, "D", own, "", chart, tz, session);
        };
        looks.push_back({bar.timestamp, bar.open, bar.close, shown_, day_opens(""),
                         pine_time_close(bar.timestamp, "D", "", "", chart, tz, session)});
        // Only one entry can stand in a script's own hours.
        if (hours_.night_first.find_first_of("|#") == std::string::npos)
            other_reading += day_opens(hours_.night_first) != day_opens(hours_.night_behind);
    }
};

std::int32_t number_of(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

bool check(const Hours& hours, bool behind, const char* chart, bool one_off, bool live) {
    const auto name = (behind ? hours.night_behind : hours.night_first) + ", a chart of " + chart
        + (one_off ? ", a day off" : "") + (live ? ", live" : ", over history");
    const auto data = data_of(hours, one_off);
    const auto& rows = data.rows;
    const auto& want = *chart == '1' ? data.by_day : data.by_row;
    Script script(hours, behind);
    bool taken = !one_off || script.add_session_holiday(number_of(day_off));
    if (taken && live) {
        taken = script.stream_begin(rows.data(), static_cast<int>(data.known), "30", chart);
        for (auto row = data.known; taken && row < rows.size(); ++row) taken = script.stream_push_bar(rows[row]);
        taken = taken && script.stream_end(false);
    } else if (taken) {
        script.run(rows.data(), static_cast<int>(rows.size()), "30", chart);
        taken = !script.last_run_status();
    }
    const auto& looks = script.looks;
    if (!taken || !script.last_error().empty() || looks.empty()) {
        std::cerr << "FAIL " << name << ": the run stops behind " << looks.size() << " chart bars: "
                  << script.last_error() << '\n';
        return false;
    }
    std::size_t wrong = 0;
    std::string found;
    const auto differ = [&](std::size_t bar, const std::string& what, const std::string& right,
                            const std::string& got) {
        if (!wrong++) found = "on the bar of " + text(want[bar].stamp) + " " + what + " is " + got + ", not " + right;
    };
    const auto number = [](double price) { return std::to_string(static_cast<int>(price)); };
    // The data end with a day. A live run can leave its bar of the chart open.
    if (looks.size() != want.size() && !(live && looks.size() + 1 == want.size()))
        differ(0, "the number of bars", std::to_string(want.size()), std::to_string(looks.size()));
    for (std::size_t i = 0; i < std::min(looks.size(), want.size()); ++i) {
        const Look &right = want[i], &got = looks[i];
        if (got.stamp != right.stamp) differ(i, "the bar's opening", text(right.stamp), text(got.stamp));
        if (got.open != right.open) differ(i, "the first price", number(right.open), number(got.open));
        if (got.close != right.close) differ(i, "the last price", number(right.close), number(got.close));
        for (std::size_t site = 0; site < requests.size(); ++site)
            if (got.closes[site] != right.closes[site])
                differ(i, std::string("the last whole \"") + requests[site] + '"', number(right.closes[site]),
                       number(got.closes[site]));
        if (got.day_opens != right.day_opens) differ(i, "time(\"D\")", text(right.day_opens), text(got.day_opens));
        const bool over_a_weekend = right.day_closes - right.stamp > 1440 * minute;
        if (got.day_closes != right.day_closes && (hours.asks_friday || !over_a_weekend))
            differ(i, "time_close(\"D\")", text(right.day_closes), text(got.day_closes));
    }
    if (script.other_reading)
        differ(0, "the number of bars on which the script's own hours part", "0", std::to_string(script.other_reading));
    if (wrong) std::cerr << "FAIL " << name << ": " << wrong << " values, the first: " << found << '\n';
    return !wrong;
}

// What trades on a Monday off belongs to the Tuesday behind it, if this date's own hours say so: they have the part
// from Sunday's evening on in front of its own one, and F tells their days. Both begin at the same time of the day.
bool a_part_that_names_its_day() {
    constexpr Stamp monday = on(5, 13), tuesday = monday + 1;
    std::vector<Bar> rows;
    std::vector<Stamp> opens;  // of the days
    const auto trade = [&](Stamp from, Stamp until) {  // in hours
        for (Stamp at = from; at < until; ++at) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at * 60 * minute});
        }
    };
    for (Stamp date = on(5, 6); date <= on(5, 24); ++date) {
        if (weekday(date) > 5 || date == monday) continue;
        opens.push_back((date == tuesday ? monday : date) * 24 - 7);
        if (date == tuesday) trade(monday * 24 - 7, monday * 24 + 12);
        trade(date * 24 - 7, date * 24 + 16);
    }
    const Hours plain{"1700-1600", "1700-1600", {}, {}};
    Script script(plain, false);
    if (script.add_session_holiday(number_of(monday))
        && script.add_session_correction(number_of(tuesday), "1700F2-1200F1,1700-1600"))
        script.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
    if (script.last_run_status() || !script.last_error().empty() || script.looks.size() != opens.size()) {
        std::cerr << "NOT COMPARED 1700F2-1200F1,1700-1600: " << script.looks.size() << " days of " << opens.size()
                  << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < opens.size(); ++i) {
        const Stamp want = opens[i] * 60 * minute, got = script.looks[i].stamp;
        if (got == want) continue;
        ok = false;
        std::cerr << "FAIL 1700F2-1200F1,1700-1600: a day opens at " << text(got) << ", not at " << text(want) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = a_part_that_names_its_day();
    for (const Stays& one : stays) ok &= stays_in_time(one);
    // An evening with a break in it, and no day behind it, is read by the same words.
    ok &= same_hours("2200-1600,1700-2100:23456", "1700-2100,2200-1600:23456");
    for (const Hours& hours : pairs) {
        ok &= same_hours(hours.night_first, hours.night_behind);
        for (const bool behind : {false, true})
            for (const char* const chart : {"30", "1D"})
                for (const bool one_off : {false, true})
                    for (const bool live : {false, true}) ok &= check(hours, behind, chart, one_off, live);
    }
    return ok ? 0 : 1;
}
