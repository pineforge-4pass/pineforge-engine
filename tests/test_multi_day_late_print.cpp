#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000;
constexpr Stamp first = native_calendar::native_civil_days(2030, 1, 1) * kMsPerDay + 480 * minute;

constexpr Stamp at(int date) {
    return first + (date - 1) * kMsPerDay;
}

struct Chart final : source::PineStrategyHost {
    const char* period = "2D";
    bool ahead = false;
    Bar visible{};
    std::vector<Stamp> times;
    std::vector<Bar> readings;
    bool planned = false;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, period, input_tf_, ahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { visible = bar; }
    void on_source_bar(const Bar& bar) override {
        times.push_back(bar.timestamp);
        if (security_eval_states_.size() != 1) return;
        const auto& request = security_eval_states_.front().aggregator;
        planned = request.has_native_periods();
        readings.push_back(ahead ? visible : request.current());
    }
};

bool read(const char* name, Chart& chart, const std::vector<Bar>& bars) {
    chart.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    if (chart.last_run_status() || !chart.last_error().empty() || chart.times.size() != bars.size()
        || chart.readings.size() != bars.size()) {
        std::cerr << name << " NOT COMPARED: expected status 0, no error and " << bars.size()
                  << " bars; got " << chart.last_run_status() << ", '" << chart.last_error()
                  << "' and " << chart.times.size() << " bars, " << chart.readings.size() << " readings\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (chart.times[i] != bars[i].timestamp) {
            std::cerr << name << " NOT COMPARED: expected bar at " << bars[i].timestamp
                      << ", got " << chart.times[i] << '\n';
            return false;
        }
    }
    return true;
}

bool expect(const char* name, Stamp at_ms, const Bar& got, const Bar& want) {
    if (got.timestamp == want.timestamp && got.open == want.open && got.high == want.high
        && got.low == want.low && got.close == want.close && got.volume == want.volume) return true;
    std::cerr << name << " FAIL at " << at_ms << ": expected stamp/open/high/low/close/volume "
              << want.timestamp << '/' << want.open << '/' << want.high << '/' << want.low
              << '/' << want.close << '/' << want.volume << ", got " << got.timestamp << '/'
              << got.open << '/' << got.high << '/' << got.low << '/' << got.close << '/' << got.volume << '\n';
    return false;
}

bool check(const char* name, bool dated, bool late, bool fourth, const char* kind,
           const std::vector<Bar>& expected, const char* period = "2D") {
    Chart chart;
    chart.period = period;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("0800-1100");
    chart.set_syminfo_type("sample");
    if (!chart.set_syminfo_string("session_kind", kind)
        || (dated && !chart.add_session_correction(20300103, "0800-0900"))) {
        std::cerr << name << " NOT COMPARED: expected accepted session facts, got rejection\n";
        return false;
    }
    std::vector<Bar> bars;
    for (int date : {1, 2, 3, 4, 7, 8, 9}) {
        if (date == 3) {
            if (late) bars.push_back({99, 101, 1, 99, 8, at(3) + (dated ? 90 : 210) * minute});
            continue;
        }
        if (date == 4 && !fourth) continue;
        for (int k : {0, 1}) {
            const double p = 10 + date + k * 10;
            bars.push_back({p, p, p, p, 1, at(date) + k * 30 * minute});
        }
    }
    if (!read(name, chart, bars)) return false;
    if (!chart.planned) {
        std::cerr << name << " NOT COMPARED: expected a generated partition, got none\n";
        return false;
    }
    std::vector<Bar> groups;
    for (const auto& row : chart.readings) {
        if (groups.empty() || groups.back().timestamp != row.timestamp) groups.push_back(row);
        else groups.back() = row;
    }
    if (groups.size() != expected.size()) {
        std::cerr << name << " NOT COMPARED: expected " << expected.size()
                  << " periods, got " << groups.size() << '\n';
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < groups.size(); ++i)
        ok &= expect(name, expected[i].timestamp, groups[i], expected[i]);
    return ok;
}
bool weekend_pair() {
    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("1500-0500,0845-1346");
    chart.set_syminfo_type("sample");
    std::vector<Bar> bars;
    const auto add = [&](int date, int minutes, double p) {
        bars.push_back({p, p, p, p, 1, at(date) + (minutes - 480) * minute});
    };
    add(2, 900, 10);
    add(3, 525, 11);
    add(3, 900, 12);
    add(4, 525, 13);
    add(4, 900, 20);
    add(5, 270, 23);
    add(7, 525, 19);
    add(7, 900, 24);
    add(8, 525, 21);
    if (!read("weekend pair", chart, bars)) return false;
    if (!chart.planned) {
        std::cerr << "weekend pair NOT COMPARED: expected a generated partition, got none\n";
        return false;
    }
    // Derived, not measured: Thu/Fri open Wed 15:00 at 10; Mon/Tue open Fri 15:00 at 20, then 23, 19, 24, 21 give H/L/C 24/19/21 and volume 5; made-up dates and prices
    const Stamp night = at(4) + 420 * minute;
    bool ok = expect("Thu/Fri", bars[3].timestamp, chart.readings[3],
                     {10, 13, 10, 13, 4, at(2) + 420 * minute});
    ok &= expect("Monday", bars[6].timestamp, chart.readings[6], {20, 23, 19, 19, 3, night});
    ok &= expect("Mon/Tue", bars[8].timestamp, chart.readings[8], {20, 24, 19, 21, 5, night});
    return ok;
}

bool compare_history(const char* period, bool ahead, Stamp start) {
    Chart clean, extra;
    for (auto* chart : {&clean, &extra}) {
        chart->period = period;
        chart->ahead = ahead;
        chart->set_syminfo_timezone("UTC");
        chart->set_syminfo_session("0800-1100:1234567");
        if (ahead) {
            chart->set_syminfo_type("sample");
            chart->set_syminfo_metadata("historical_security_lookahead_projection", 1);
        }
    }
    std::vector<Bar> bars, with_extra;
    std::vector<std::size_t> owner;
    for (int d = 0; d < 4; ++d) {
        const auto date = start + d * kMsPerDay;
        for (int m : {0, 150}) {
            const double p = 30 + 2 * d + m / 150;
            bars.push_back({p, p, p, p, 1, date + m * minute});
            with_extra.push_back(bars.back());
            owner.push_back(bars.size() - 1);
        }
        if (d == 1 || (ahead && d == 3)) {
            with_extra.push_back({99, 101, 1, 99, 8, date + 210 * minute});
            owner.push_back(bars.size() - 1);
        }
    }
    if (!read(period, clean, bars) || !read(period, extra, with_extra)) return false;
    // A named day with hours counts, including Saturday at the start of the year.
    if (!ahead && (!clean.planned || !extra.planned)) {
        std::cerr << "NOT COMPARED: expected plans for both inputs, got "
                  << clean.planned << '/' << extra.planned << '\n';
        return false;
    }
    // Rule: a bar without a day contributes nothing and retains the previous value; made-up dates and prices
    bool ok = true;
    for (std::size_t i = 0; i < with_extra.size(); ++i) {
        const auto& want = clean.readings[owner[i]];
        if (want.volume <= 0) {
            std::cerr << period << " NOT COMPARED: expected a positive control volume at "
                      << bars[owner[i]].timestamp << ", got " << want.volume << '\n';
            return false;
        }
        ok &= expect(period, with_extra[i].timestamp, extra.readings[i], want);
    }
    return ok;
}
}  // namespace

int main() {
    // Rule: only bars with a day supply a period's stamp, prices and volume; made-up dates and prices
    const Bar pair{11, 22, 11, 22, 4, at(1)};
    const Bar end{18, 29, 18, 29, 4, at(8)};
    const std::vector<Bar> regular{pair, {14, 27, 14, 27, 4, at(4)}, end};
    const std::vector<Bar> missing{pair, {17, 28, 17, 28, 4, at(7)}, {19, 29, 19, 29, 2, at(9)}};
    const std::vector<Bar> extended{pair, {99, 101, 1, 27, 12, at(3)}, end};
    const std::vector<Bar> triples{{11, 24, 11, 24, 6, at(1)}, {17, 29, 17, 29, 6, at(7)}};
    bool ok = check("dated", true, true, true, "regular", regular);
    ok &= check("without print", true, false, true, "regular", regular);
    ok &= check("missing next date", true, true, false, "regular", missing);
    ok &= check("regular", false, true, true, "regular", regular);
    ok &= check("extended", false, true, true, "extended", extended);
    ok &= check("three days", true, true, true, "regular", triples, "3D");
    ok &= check("three days without print", true, false, true, "regular", triples, "3D");
    ok &= weekend_pair();
    constexpr auto saturday = native_calendar::native_civil_days(2033, 1, 1) * kMsPerDay + 480 * minute;
    ok &= compare_history("2D", false, saturday);
    ok &= compare_history("D", true, first);
    ok &= compare_history("2D", true, first);
    return ok ? 0 : 1;
}
