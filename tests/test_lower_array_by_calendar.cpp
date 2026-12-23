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
    Array written, chosen;
    Arrays registered, runtime;

    Twins(const std::vector<Bar>& bars, const std::string& tf) : inputs(bars), requested(tf) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        register_security_lower_tf_eval(0, requested, "");
    }

    void clear_security(int) override { written.clear(); }

    void evaluate_security(int id, const Bar& bar, bool publish) override {
        if (!publish) return;
        const auto index = security_lower_tf_sub_bar_index(id);
        if (index == 0) written.clear();
        written.push_back(bar.close);
    }

    void on_source_bar(const Bar&) override {
        if (!cursor) cursor.emplace(make_runtime_security_cursor(requested, false, false, true));
        const auto end = chart_time_close();
        while (next < inputs.size() && inputs[next].timestamp < end) {
            cursor->feed({inputs[next], next, next + 1}, [&](const Bar& bar, bool complete) {
                if (complete) chosen.push_back(bar.close);
            }, [&] { chosen.clear(); });
            ++next;
        }
        registered.push_back(written);
        runtime.push_back(chosen);
    }

    void check(const char* input, const char* chart, const Arrays& expected) {
        run(inputs.data(), static_cast<int>(inputs.size()), input, chart);
        const auto label = requested + " on " + chart;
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
        }
    }
};

void joined_charts() {
    // January starts on Monday. Close n is the date in January. Each pair
    // of days or weeks starts a fresh array, including the second pair.
    const auto four = rows(4, day);
    Twins(four, "1D").check("1D", "2D", {{1, 2}, {3, 4}});
    const auto january = rows(28, day);
    Twins(january, "1D").check("1D", "2W", {
        {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14},
        {15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28}});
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

    // Tuesday's middle hour was open but has no print. Only that day
    // lacks a complete set of hourly bars.
    hours.erase(hours.begin() + 4);
    Twins missing(hours, "1D");
    missing.set_syminfo_session("0900-1200:23456");
    missing.check("60", "1W", {{3, 9, 12, 15}});
}
} // namespace

int main() {
    try {
        joined_charts();
        beside_chart();
        weeks_from_days();
        days_from_hours();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
