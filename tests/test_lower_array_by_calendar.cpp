// Each chart bar reads the same closes whether the request names its
// timeframe at registration or chooses it while the script runs.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Array = std::vector<double>;
using Arrays = std::vector<Array>;

constexpr std::int64_t monday = 1'704'067'200'000; // 2024-01-01 00:00 UTC
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1440 * minute;

std::vector<Bar> rows(int count, std::int64_t step) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const double price = i + 1;
        bars.push_back({price, price, price, price, 1, monday + i * step});
    }
    return bars;
}

struct Twins final : source::PineStrategyHost {
    const std::vector<Bar>& inputs;
    const std::string requested;
    std::optional<source::PineRuntimeSecurityCursor> cursor;
    std::size_t next = 0;
    Array written, chosen, history;
    std::vector<std::int64_t> written_opens, chosen_opens;  // of the last chart bar's elements
    Arrays registered, runtime;
    // The plain request for the same bars, chosen in the same way: it reads the last of them.
    bool plainly = false;
    std::optional<source::PineRuntimeSecurityCursor> plain;
    double latest = 0;
    Array values;

    Twins(const std::vector<Bar>& bars, const std::string& tf) : inputs(bars), requested(tf) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        register_security_lower_tf_eval(0, requested, "");
    }

    void clear_security(int) override { written.clear(); }

    void evaluate_security(int id, const Bar& bar, bool publish) override {
        if (!publish) {
            if (current_request_delivery(id).actual_complete) history.push_back(bar.close);
            return;
        }
        const auto index = security_lower_tf_sub_bar_index(id);
        if (index == 0) written.clear(), written_opens.clear();
        written.push_back(bar.close);
        written_opens.push_back(bar.timestamp);
    }

    void on_source_bar(const Bar&) override {
        if (!cursor) cursor.emplace(make_runtime_security_cursor(requested, false, false, true));
        if (plainly && !plain) plain.emplace(make_runtime_security_cursor(requested, false, false, false));
        const auto end = chart_time_close();
        while (next < inputs.size() && inputs[next].timestamp < end) {
            cursor->feed({inputs[next], next, next + 1}, [&](const Bar& bar, bool complete) {
                if (!complete) return;
                chosen.push_back(bar.close);
                chosen_opens.push_back(bar.timestamp);
            }, [&] { chosen.clear(), chosen_opens.clear(); });
            if (plain) plain->feed({inputs[next], next, next + 1}, [&](const Bar& bar, bool complete) {
                if (complete) latest = bar.close;
            }, [] {});
            ++next;
        }
        registered.push_back(written);
        runtime.push_back(chosen);
        values.push_back(latest);
    }

    void check(const char* input, const char* chart, const Arrays& expected) {
        run(inputs.data(), static_cast<int>(inputs.size()), input, chart);
        const auto label = requested + " on " + chart + " from " + input;
        if (!last_error().empty() || registered.size() != expected.size() || next != inputs.size())
            throw std::runtime_error("NOT COMPARED: " + label + " error '" + last_error()
                + "'/empty, chart bars " + std::to_string(registered.size()) + "/"
                + std::to_string(expected.size()) + ", inputs " + std::to_string(next)
                + "/" + std::to_string(inputs.size()));
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto where = label + " chart bar " + std::to_string(i);
            if (registered[i].size() != expected[i].size() || runtime[i].size() != expected[i].size())
                throw std::runtime_error("NOT COMPARED: " + where + " registered/chosen/expected sizes "
                    + std::to_string(registered[i].size()) + "/" + std::to_string(runtime[i].size())
                    + "/" + std::to_string(expected[i].size()));
            for (std::size_t j = 0; j < expected[i].size(); ++j) {
                if (registered[i][j] != expected[i][j] || runtime[i][j] != expected[i][j])
                    throw std::runtime_error("FAIL: " + where + " element " + std::to_string(j)
                        + " registered/chosen/expected " + std::to_string(registered[i][j]) + "/"
                        + std::to_string(runtime[i][j]) + "/" + std::to_string(expected[i][j]));
            }
            if (plainly && values[i] != expected[i].back())
                throw std::runtime_error("FAIL: " + where + ", the plain request: chosen/expected "
                    + std::to_string(values[i]) + "/" + std::to_string(expected[i].back()));
        }
    }
};

void joined_charts() {
    // January starts on Monday. Close n is the date in January. Each pair
    // of days or weeks starts a fresh array, including the second pair.
    const auto four = rows(4, day);
    Twins(four, "1D").check("1D", "2D", {{1, 2}, {3, 4}});
    // Days 1 and 2 are a pair that began before a file from day 2 on, so the first chart bar holds
    // days 3 and 4. Day 2 only moves the history of the array's expression on. From two rows a day
    // it closes at 4.
    for (const int a_day : {1, 2}) {
        auto later = rows(6 * a_day, day / a_day);
        later.erase(later.begin(), later.begin() + a_day);
        Twins host(later, "1D");
        const double n = a_day;
        host.check(a_day == 1 ? "1D" : "720", "2D", {{3 * n, 4 * n}, {5 * n, 6 * n}});
        if (host.history != Array{2 * n})
            throw std::runtime_error("FAIL: expected only day 2 before the first pair, got "
                + std::to_string(host.history.size()) + " days in history");
    }
    const auto january = rows(28, day);
    Twins(january, "1D").check("1D", "2W", {
        {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14},
        {15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28}});
}

void holiday_and_next_day() {
    // A trading day goes from 17:00 to 16:00 and has two rows. Tuesday, 9 January, is a holiday
    // whose trades count for Wednesday, as the list of all trading days says.
    const auto at = [](int date, int hour) { return monday + (date - 1) * day + hour * 60 * minute; };
    std::vector<Bar> halves;
    for (const std::int64_t open : {at(7, 17), at(8, 5), at(8, 17), at(9, 5), at(9, 17), at(10, 5),
                                    at(10, 17), at(11, 5)}) {
        const double price = static_cast<double>(halves.size() + 1);
        halves.push_back({price, price, price, price, 1, open});
    }
    Twins host(halves, "720");
    host.set_syminfo_session("1700-1600");
    if (!host.set_symbol_calendar({{at(7, 17), at(8, 16)}, {at(8, 17), at(10, 16)}, {at(10, 17), at(11, 16)},
                                   {at(11, 17), at(12, 16)}}))
        throw std::runtime_error("NOT COMPARED: list of days installed 0/1: " + host.last_error());
    host.check("720", "1D", {{1, 2}, {3, 4, 5, 6}, {7, 8}});
}

void beside_chart() {
    // Only the first and last three-minute bars have minute prints. The
    // middle close cannot stand in for a missing minute.
    const std::vector<Bar> chart{
        {11, 15, 10, 13, 3, monday},
        {13, 20, 12, 18, 4, monday + 3 * minute},
        {18, 21, 16, 19, 3, monday + 6 * minute}};
    const std::vector<Bar> finer{
        {11, 15, 11, 14, 1, monday},
        {14, 14, 10, 12, 1, monday + minute},
        {12, 13, 12, 13, 1, monday + 2 * minute},
        {18, 18, 16, 17, 1, monday + 6 * minute},
        {17, 21, 17, 20, 1, monday + 7 * minute},
        {20, 20, 19, 19, 1, monday + 8 * minute}};
    Twins host(chart, "1");
    if (!host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "1"))
        throw std::runtime_error("NOT COMPARED: minute feed installed 0/1: " + host.last_error());
    host.check("3", "3", {{14, 12, 13}, {}, {17, 20, 19}});
}

void weeks_from_days() {
    // Price n closes January n. On a continuous clock the two Sundays
    // end each pair of weeks. On weekdays alone the Fridays do.
    const auto all = rows(28, day);
    Twins(all, "1W").check("1D", "2W", {{7, 14}, {21, 28}});
    for (bool holiday : {false, true}) {
        std::vector<Bar> days;
        std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
        for (int d = 0; d < 28; ++d) {
            // With the second Friday off, Thursday the 11th ends the week.
            if (d % 7 >= 5 || (holiday && d == 11)) continue;
            const auto open = monday + d * day + 9 * 60 * minute;
            const double price = d + 1;
            days.push_back({price, price, price, price, 1, open});
            sessions.emplace_back(open, open + 3 * 60 * minute);
        }
        Twins host(days, "1W");
        host.set_syminfo_session("0900-1200:23456");
        if (holiday && !host.set_symbol_calendar(sessions))
            throw std::runtime_error("NOT COMPARED: calendar installed 0/1");
        host.check("1D", "2W", {{5, holiday ? 11.0 : 12.0}, {19, 26}});
    }
}

void days_from_hours() {
    // Three hourly bars per day, Monday through Friday. The last hour
    // closes the day even on the final day of the chart bar.
    std::vector<Bar> hours;
    for (int d = 0; d < 5; ++d) {
        for (int h = 0; h < 3; ++h) {
            const double price = 3 * d + h + 1;
            hours.push_back({price, price, price, price, 1, monday + d * day + (9 + h) * 60 * minute});
        }
    }
    Twins host(hours, "1D");
    host.set_syminfo_session("0900-1200:23456");
    host.check("60", "1W", {{3, 6, 9, 12, 15}});

    // Tuesday's middle hour was open but has no print. The day is there without it.
    // expectation corrected: {3, 9, 12, 15} -> {3, 6, 9, 12, 15}, because a requested
    // bar counts however many input bars it has (docs/pages/mtf.md, "Length of the array").
    hours.erase(hours.begin() + 4);
    Twins missing(hours, "1D");
    missing.set_syminfo_session("0900-1200:23456");
    missing.check("60", "1W", {{3, 6, 9, 12, 15}});

    // Without its first hour, too, Tuesday opens at nine. TradingView dates a bar by its place,
    // not by its first trade (feed_reset_current in src/timeframe.cpp).
    hours.erase(hours.begin() + 3);
    Twins late(hours, "1D");
    late.set_syminfo_session("0900-1200:23456");
    late.check("60", "1W", {{3, 6, 9, 12, 15}});
    std::vector<std::int64_t> nine;
    for (int d = 0; d < 5; ++d) nine.push_back(monday + d * day + 9 * 60 * minute);
    if (late.written_opens != nine || late.chosen_opens != nine)
        throw std::runtime_error("FAIL: expected every day of the week to open at nine, got Tuesday at minute "
            + std::to_string((late.written_opens[1] - monday - day) / minute) + " registered and "
            + std::to_string((late.chosen_opens[1] - monday - day) / minute) + " chosen");
}

void a_traded_weekend_date() {
    // The hours don't tell every date that trades. As recorded on TradingView, the week from
    // Tuesday, 27 January 2026 to Sunday, 1 February is one bar, and it ends with that Sunday
    // (test_request_weekend_date.cpp). So February has it, whole. Price n closes day n of the year,
    // from Monday, 5 January, to Friday, 27 February. Monday, 26 January, is a holiday.
    std::vector<Bar> days;
    for (int n = 5; n <= 58; ++n) {
        const int weekday = (n + 2) % 7;  // Monday is 0
        if ((weekday >= 5 && n != 32) || n == 26) continue;
        const double price = n;
        days.push_back({price, price, price, price, 1, monday + (730 + n) * day + 9 * 60 * minute});
    }
    Twins host(days, "1W");
    host.set_syminfo_type("index");
    host.set_syminfo_session("0900-1200");
    host.check("1D", "1M", {{9, 16, 23}, {32, 37, 44, 51, 58}});
}

void a_month_from_a_weekend_on() {
    // 1 January 2028 is a Saturday. The month opens with the session of Monday, the 3rd, and the
    // data begin with it, so January is whole. Price n closes day n of the year. The last sessions
    // of the quarter's months are those of days 31, 60 and 91.
    std::vector<Bar> days;
    for (int n = 3; n <= 91; ++n) {
        if ((n + 4) % 7 >= 5) continue;  // Monday is 0
        const double price = n;
        days.push_back({price, price, price, price, 1, monday + (1460 + n) * day + 9 * 60 * minute});
    }
    Twins host(days, "1M");
    host.set_syminfo_session("0900-1200:23456");
    host.check("1D", "3M", {{31, 60, 91}});
}

void monthly_charts() {
    // The week starting January 29 ends on February 4 (day 35).
    // The last week of February ends in March, outside these two bars.
    const auto days = rows(60, day);
    const Arrays weeks{{7, 14, 21, 28}, {35, 42, 49, 56}};
    Twins(days, "1W").check("1D", "1M", weeks);
    const std::vector<Bar> months{
        {1, 31, 1, 31, 31, monday}, {32, 60, 32, 60, 29, monday + 31 * day}};
    Twins beside(months, "1W");
    if (!beside.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D"))
        throw std::runtime_error("NOT COMPARED: daily feed installed 0/1: " + beside.last_error());
    beside.check("1M", "1M", weeks);

    // December 25 to 29 is a five-day week before the first chart bar.
    // Its close advances history, and only January's four Fridays show.
    const auto start = monday + 9 * 60 * minute;
    const std::vector<Bar> january{{1, 31, 1, 31, 23, start}};
    std::vector<Bar> weekdays;
    for (int d = -7; d < 31; ++d) {
        if ((d + 7) % 7 >= 5) continue;
        const double price = 32 + d;
        weekdays.push_back({price, price, price, price, 1, start + d * day});
    }
    Twins prior(january, "1W");
    prior.set_syminfo_session("0900-1200:23456");
    prior.set_syminfo_metadata("security_range_start_ms", static_cast<double>(monday - 7 * day));
    if (!prior.set_aux_security_feed(weekdays.data(), static_cast<int>(weekdays.size()), "1D"))
        throw std::runtime_error("NOT COMPARED: weekday feed installed 0/1: " + prior.last_error());
    // Friday offsets from January 1 are -3, 4, 11, 18 and 25.
    prior.check("1M", "1M", {{36, 43, 50, 57}});
    if (prior.history != Array{29})
        throw std::runtime_error("FAIL: expected the preceding Friday's close of 29 in history");

    // January through May have 152 days in 2024. The first 21 Sundays
    // close in that bar; day 154 is the first Sunday of June.
    const auto ten_months = rows(305, day);
    Arrays sundays(2);
    for (int d = 7; d <= 305; d += 7) sundays[d <= 152 ? 0 : 1].push_back(d);
    Twins(ten_months, "1W").check("1D", "5M", sundays);

    // A month is an element too. In 2024 the months of the first quarter end on days 31, 60
    // and 91, those of the second on days 121, 152 and 182.
    const auto half_year = rows(182, day);
    const Arrays month_ends{{31, 60, 91}, {121, 152, 182}};
    Twins(half_year, "1M").check("1D", "3M", month_ends);
    const std::vector<Bar> quarters{
        {1, 91, 1, 91, 91, monday}, {92, 182, 92, 182, 91, monday + 91 * day}};
    Twins parts(quarters, "1M");
    if (!parts.set_aux_security_feed(half_year.data(), static_cast<int>(half_year.size()), "1D"))
        throw std::runtime_error("NOT COMPARED: daily feed installed 0/1: " + parts.last_error());
    parts.check("3M", "3M", month_ends);

    // Half a year has three pairs of months, joined from days or from months.
    const Arrays pairs{{60, 121, 182}, {244, 305, 366}};
    const auto year = rows(366, day);
    Twins from_days(year, "2M");
    from_days.plainly = true;
    from_days.check("1D", "6M", pairs);
    std::vector<Bar> closes;
    double before = 0;
    for (const double end : {31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366}) {
        closes.push_back({before + 1, end, before + 1, end, end - before,
                          monday + static_cast<std::int64_t>(before) * day});
        before = end;
    }
    // January is not the last month of its half year, so it doesn't end the first pair.
    Twins from_months(closes, "2M");
    from_months.plainly = true;
    from_months.check("1M", "6M", pairs);
}

void chart_timeframe() {
    // Ten minute closes make two five-minute bars, each its own only child.
    const auto minutes = rows(10, minute);
    Twins(minutes, "5").check("1", "5", {{5}, {10}});
    // A finer feed ends before either close. The chart still supplies both.
    const std::vector<Bar> chart{
        {1, 5, 1, 5, 5, monday}, {6, 10, 6, 10, 5, monday + 5 * minute}};
    Twins beside(chart, "5");
    if (!beside.set_aux_security_feed(minutes.data(), 3, "1"))
        throw std::runtime_error("NOT COMPARED: minute feed installed 0/1: " + beside.last_error());
    beside.check("5", "5", {{5}, {10}});
    // January 2024 closes with day 31 and February with day 60. A month is its own only
    // child too, joined from days or handed in, also where the request names no timeframe.
    const auto days = rows(60, day);
    const std::vector<Bar> months{
        {1, 31, 1, 31, 31, monday}, {32, 60, 32, 60, 29, monday + 31 * day}};
    for (const char* month : {"1M", ""}) {
        Twins(days, month).check("1D", "1M", {{31}, {60}});
        Twins(months, month).check("1M", "1M", {{31}, {60}});
    }
}
} // namespace

int main() {
    try {
        joined_charts();
        holiday_and_next_day();
        beside_chart();
        weeks_from_days();
        days_from_hours();
        a_traded_weekend_date();
        a_month_from_a_weekend_on();
        monthly_charts();
        chart_timeframe();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
