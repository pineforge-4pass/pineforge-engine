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

struct Chart : source::PineStrategyHost {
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

bool read(const char* name, Chart& chart, const std::vector<Bar>& bars, bool live = false) {
    bool ok = true;
    if (live) {
        ok = chart.stream_begin(bars.data(), 1, "30", "30");
        for (std::size_t i = 1; ok && i < bars.size(); ++i) ok = chart.stream_push_bar(bars[i]);
        if (ok) ok = chart.stream_end(false);
    } else {
        chart.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    }
    if (!ok || chart.last_run_status() || !chart.last_error().empty() || chart.times.size() != bars.size()
        || chart.readings.size() != bars.size()) {
        std::cerr << name << " NOT COMPARED: expected success, status 0, no error and " << bars.size()
                  << " bars; got " << ok << ", " << chart.last_run_status() << ", '" << chart.last_error()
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

struct WeekendChart final : Chart {
    struct Clock {
        Stamp date, open, next;
        bool changed;
    };
    std::vector<Clock> clocks;

    void on_source_bar(const Bar& bar) override {
        Chart::on_source_bar(bar);
        const auto& zone = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        clocks.push_back({pine_time_tradingday_calendar(bar.timestamp),
                          pine_time(bar.timestamp, period, "", "", script_tf_, zone, hours),
                          pine_time_close(bar.timestamp, period, "", "", script_tf_, zone, hours),
                          tf_change(prev_bar_timestamp_, bar.timestamp, period, zone, hours)});
    }
};

bool expect(const char* name, Stamp at_ms, const Bar& got, const Bar& want) {
    if (got.timestamp == want.timestamp && got.open == want.open && got.high == want.high
        && got.low == want.low && got.close == want.close && got.volume == want.volume) return true;
    std::cerr << name << " FAIL at " << at_ms << ": expected stamp/open/high/low/close/volume "
              << want.timestamp << '/' << want.open << '/' << want.high << '/' << want.low
              << '/' << want.close << '/' << want.volume << ", got " << got.timestamp << '/'
              << got.open << '/' << got.high << '/' << got.low << '/' << got.close << '/' << got.volume << '\n';
    return false;
}

// January 2035 starts on Monday. Each date has six half-hour bars at its
// date's price. In the evening session use two prints, one on each side of
// midnight, except that Saturday's first print comes in the morning.
enum class Week { ordinary, holiday, weekdays, late, named_saturday, new_hours, evening };

bool weekend(const char* name, Week week, const std::vector<int>& starts,
             bool live = false, const char* period = "2D", bool ahead = false) {
    const bool night = week == Week::evening;
    const bool holiday = week == Week::holiday || week == Week::new_hours || night;
    const auto midnight = [](int d) { return native_calendar::native_civil_days(2035, 1, d) * kMsPerDay; };
    const auto open = [&](int d) { return midnight(d) + (night ? -420 : 480) * minute; };
    WeekendChart chart;
    chart.period = period;
    chart.ahead = ahead;
    chart.set_syminfo_timezone("UTC");
    const char* hours = "0800-1100";
    if (night) hours = "1700-1600";
    if (week == Week::weekdays) hours = "0800-1100:23456";
    if (week == Week::named_saturday) hours = "0800-1100:234567";
    if (week == Week::new_hours) hours = "0800-1100:23456#20350106/0800-1100";
    chart.set_syminfo_session(hours);
    chart.set_syminfo_type("sample");
    // A holiday after the feed selects scheduled dates without removing one here.
    if (!chart.set_syminfo_string("tickerid", "TEST:DAYS")
        || !chart.set_syminfo_string("session_kind", "regular")
        || !chart.add_session_holiday(holiday ? 20350103 : 20350601)) {
        std::cerr << name << " NOT COMPARED: expected accepted hours and holiday, got '"
                  << chart.last_error() << "'\n";
        return false;
    }
    std::vector<Bar> bars;
    for (int d : {1, 2, 3, 4, 5, 6, 8, 9, 10}) {
        if (d == 3 && holiday) continue;
        if (d == 6 && week == Week::late) {
            // The only Saturday print opens at the exclusive close.
            bars.push_back({6, 6, 6, 6, 1, open(d) + 180 * minute});
            continue;
        }
        for (int slot = 0; slot < (night ? 2 : 6); ++slot) {
            if (night && d == 6 && !slot) continue;
            const auto stamp = open(d) + slot * (night ? 900 : 30) * minute;
            const double price = d;
            bars.push_back({price, price, price, price, 1, stamp});
        }
    }
    if (!read(name, chart, bars, live)) return false;
    if (!chart.planned || chart.clocks.size() != bars.size()) {
        std::cerr << name << " NOT COMPARED: expected a plan and " << bars.size()
                  << " clock readings, got " << chart.planned << " and " << chart.clocks.size() << '\n';
        return false;
    }
    std::size_t group = 0;
    bool clocks_ok = true;
    Bar wanted{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& bar = bars[i];
        const auto& clock = chart.clocks[i];
        const int d = static_cast<int>(bar.open);
        if (week == Week::late && d == 6) {
            // An omitted Saturday contributes neither prices nor a change.
            if (!expect(name, bar.timestamp, chart.readings[i], wanted)) return false;
            if (is_na(clock.open) && !clock.changed) continue;
            std::cerr << name << " FAIL: expected no Saturday time or change, got "
                      << clock.open << '/' << clock.changed << '\n';
            return false;
        }
        const bool changed = d == starts[group + 1];
        if (changed) ++group;
        const Stamp stamp = open(starts[group]);
        // Until Saturday arrives, Friday's next opening is Tuesday (or
        // Monday with Wednesday off). Those earlier readings stay as given.
        const Stamp next = live && (d == 5 || (holiday && d == 4))
            ? open(holiday ? 8 : 9) : open(starts[group + 1]);
        // time_tradingday goes on to the next day that the hours name.
        const Stamp date = midnight(week == Week::weekdays && d == 6 ? 8 : d);
        if (clocks_ok && (clock.date != date || clock.open != stamp
                          || clock.next != next || clock.changed != changed)) {
            std::cerr << name << " FAIL at " << bar.timestamp << ": expected date/time/next/change "
                      << date << '/' << stamp << '/' << next << '/' << changed << ", got "
                      << clock.date << '/' << clock.open << '/' << clock.next << '/' << clock.changed << '\n';
            clocks_ok = false;
        }
        if (!i || changed) {
            wanted = bar;
            wanted.timestamp = stamp;
            // Lookahead shows the whole group from its first child.
            for (auto j = i + 1; ahead && j < bars.size() && bars[j].timestamp < next; ++j) {
                wanted.high = wanted.close = bars[j].close;
                ++wanted.volume;
            }
        } else if (!ahead) {
            wanted.high = wanted.close = bar.close;
            ++wanted.volume;
        }
        if (!expect(name, bar.timestamp, chart.readings[i], wanted)) return false;
    }
    return clocks_ok;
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
        if (ahead) chart->set_syminfo_type("sample");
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
    const Bar ninth{19, 29, 19, 29, 2, at(9)};
    const std::vector<Bar> regular{pair, {14, 27, 14, 27, 4, at(4)}, end};
    const std::vector<Bar> extended{pair, {99, 101, 1, 27, 12, at(3)}, end};
    // Its own hours say that the dated 3rd trades, so it counts without a bar of its own: the pairs
    // are 1-2, 3-4, 7-8 and 9, and the triples 1-3, 4-8 and 9. No recording shows it. Before,
    // these rows left it out, as the rows without a list still do.
    // expectation corrected: without a bar on the 4th the pairs 3-4 and 7-8 -> 3-7 and 8-9, because
    // a weekday without a bar counts only beside a listed day off (docs/pages/public-contract.md).
    // The hours of the 3rd list none.
    const std::vector<Bar> missing{pair, {17, 27, 17, 27, 2, at(3)}, end};
    const std::vector<Bar> pairs{pair, {14, 24, 14, 24, 2, at(3)}, {17, 28, 17, 28, 4, at(7)}, ninth};
    const std::vector<Bar> triples{pair, {14, 28, 14, 28, 6, at(4)}, ninth};
    bool ok = check("dated", true, true, true, "regular", pairs);
    ok &= check("without print", true, false, true, "regular", pairs);
    ok &= check("missing next date", true, true, false, "regular", missing);
    ok &= check("regular", false, true, true, "regular", regular);
    ok &= check("extended", false, true, true, "extended", extended);
    ok &= check("three days", true, true, true, "regular", triples, "3D");
    ok &= check("three days without print", true, false, true, "regular", triples, "3D");
    ok &= weekend_pair();
    // The last opening in each list is the next one after the feed.
    // Mon/Tue, Wed/Thu, Fri/Sat, Mon/Tue, Wed/Thu.
    const std::vector<int> with_saturday{1, 3, 5, 8, 10, 12};
    ok &= weekend("Saturday closes a pair", Week::ordinary, with_saturday);
    ok &= weekend("Saturday closes a live pair", Week::ordinary, with_saturday, true);
    ok &= weekend("named Saturday", Week::named_saturday, with_saturday);
    ok &= weekend("lookahead", Week::ordinary, with_saturday, false, "2D", true);
    // Skip Wednesday: Mon/Tue, Thu/Fri, Sat/Mon, Tue/Wed.
    const std::vector<int> without_wednesday{1, 4, 6, 9, 11};
    ok &= weekend("Saturday opens a pair", Week::holiday, without_wednesday);
    ok &= weekend("Saturday opens a live pair", Week::holiday, without_wednesday, true);
    ok &= weekend("hours stop naming days on Saturday", Week::new_hours, without_wednesday);
    ok &= weekend("Sunday evening opens Monday", Week::evening, without_wednesday);
    // expectation corrected: {1, 3, 5, 9, 11} -> with_saturday, because a date with bars counts
    // also where the hours name other days ("Any other date with bars in the hours counts too",
    // src/source/multi_day_periods.hpp).
    ok &= weekend("named weekdays", Week::weekdays, with_saturday);
    // Without Saturday: Fri/Mon, Tue/Wed. In threes with Saturday:
    // Mon/Tue/Wed, Thu/Fri/Sat, Mon/Tue/Wed.
    ok &= weekend("after Saturday hours", Week::late, {1, 3, 5, 9, 11});
    ok &= weekend("Saturday closes a triple", Week::ordinary, {1, 4, 8, 11}, false, "3D");
    constexpr auto saturday = native_calendar::native_civil_days(2033, 1, 1) * kMsPerDay + 480 * minute;
    ok &= compare_history("2D", false, saturday);
    ok &= compare_history("D", true, first);
    ok &= compare_history("2D", true, first);
    return ok ? 0 : 1;
}
