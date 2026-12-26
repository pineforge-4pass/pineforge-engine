#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The usual hours open a week on Friday's evening, with the night that counts for the Monday. The run was told that one
// Saturday trades, with hours of its own from that evening on, and that the Monday behind it opens in its morning. So
// the evening is the Saturday's, and the new week begins with the Monday's morning. That is what time("W") says on
// every bar of this week, and time("M") on every bar of the month that begins with it. The month that ends with the
// Saturday lasts up to there on a chart of hours, as time_close("M") says.
//
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "1800-1730:3456|1800F3-2300F3,0800-1730:2";
constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int last_day = 120, saturday = 89, monday = saturday + 2;        // 31 March and 2 April

constexpr Stamp at(int day, int time) { return ((january + day) * 1440 + time) * minute; }

struct Row {
    Bar bar;
    int day;  // for which it counts
};

// When a day opens. Nobody trades on the weekend, but for this one Saturday.
Stamp opening_of(int day) {
    if (day == monday) return at(day, 480);
    return at(day % 7 ? day - 1 : day - 3, 1080);
}

// The rows of an hour, or one row a day.
std::vector<Row> rows_of(bool daily) {
    std::vector<Row> rows;
    const auto add = [&](int day, Stamp from, Stamp until) {
        for (auto time = from; time < until; time += daily ? until - from : 60 * minute) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({{price, price, price, price, 1, time}, day});
        }
    };
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4 && day != saturday) continue;
        const bool goes_on = day % 7 && day != saturday;  // through the night
        if (daily || goes_on) {
            add(day, opening_of(day), at(day, 1050));
            continue;
        }
        if (day != monday) add(day, opening_of(day), opening_of(day) + 300 * minute);
        add(day, at(day, 480), at(day, 1050));
    }
    return rows;
}

int week_of(int day) { return day / 7; }
int month_of(int day) { return native_calendar::native_civil_date(january + day).month; }

struct Look {
    Stamp week, month, month_ends;
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;
    bool taken;

    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        taken = add_session_correction(20350331, "1800F-2300F,0800-1730")
            && add_session_correction(20350402, "0800-1730");
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &text = syminfo_.session;
        looks.push_back({pine_time(bar.timestamp, "1W", "", "", script_tf_, zone, text),
                         pine_time(bar.timestamp, "1M", "", "", script_tf_, zone, text),
                         pine_time_close(bar.timestamp, "1M", "", "", script_tf_, zone, text)});
    }
};

bool check(const char* chart) {
    const bool daily = std::string(chart) == "1D";
    const auto rows = rows_of(daily);
    std::vector<Bar> bars;
    for (const Row& row : rows) bars.push_back(row.bar);
    Script script;
    script.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    if (!script.taken || !script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "FAIL [" << chart << "]: " << script.looks.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    int failed = 0;
    const auto hold = [&](const Row& row, const char* question, Stamp got, Stamp want) {
        if (got != want && failed++ < 6)
            std::cerr << "FAIL [" << chart << "] " << question << " on a bar of day " << row.day << ": expected minute "
                      << want / minute - january * 1440 << ", got " << got / minute - january * 1440 << '\n';
    };
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const int day = rows[i].day;
        int first_of_week = day - day % 7, first_of_month = 0;
        while (month_of(first_of_month) != month_of(day) || first_of_month % 7 > 4) ++first_of_month;
        hold(rows[i], "time(\"W\")", script.looks[i].week, opening_of(first_of_week));
        hold(rows[i], "time(\"M\")", script.looks[i].month, opening_of(first_of_month));
        // The last month of the data ends behind it. On a chart of days a month ends with its last close.
        if (daily || month_of(day) == month_of(last_day)) continue;
        int next = first_of_month;
        while (month_of(next) == month_of(day) || next % 7 > 4) ++next;
        hold(rows[i], "time_close(\"M\")", script.looks[i].month_ends, opening_of(next));
    }
    return !failed;
}
}  // namespace

int main() {
    bool all = true;
    for (const char* const chart : {"60", "1D"}) all = check(chart) && all;
    if (all) std::cout << "a week behind a told Saturday opens with its Monday: green\n";
    return all ? 0 : 1;
}
