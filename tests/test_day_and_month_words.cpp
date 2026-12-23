#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000;

// All instants are in UTC. In January 2030 New York is five hours behind.
constexpr Stamp at(int month, int date, int hour, int past = 0) {
    return (native_calendar::native_civil_days(2030, month, date) * 1440 + hour * 60 + past) * minute;
}

Bar bar_at(Stamp stamp) { return {10, 10, 10, 10, 1, stamp}; }

struct Day {
    Stamp open, close;
};

struct Example {
    const char *name, *zone, *hours;
    std::vector<Day> days;
    bool listed = false;
};

struct Clock {
    Stamp open, close;
    bool changed;
};

struct Reading {
    Stamp stamp, close;
    Clock minutes, daily;
};

class DayReader final : public source::PineStrategyHost {
public:
    std::vector<Reading> chart, request;
    std::string requested;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!requested.empty()) register_security_eval(0, requested, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) read(request, bar.timestamp);
    }
    void on_source_bar(const Bar& bar) override { read(chart, bar.timestamp); }

    void read(std::vector<Reading>& rows, Stamp stamp) const {
        const auto before = rows.empty() ? na<Stamp>() : rows.back().stamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto clock = [&](const std::string& tf) {
            return Clock{pine_time(stamp, tf, "", "", session_timeframe(), zone, hours),
                         pine_time_close(stamp, tf, "", "", session_timeframe(), zone, hours),
                         tf_change(before, stamp, tf, zone, hours)};
        };
        rows.push_back({stamp, time_close(), clock("1440"), clock("1D")});
    }
};

// Day bars come with their own stamps. The shorter bars fill each session.
std::vector<Bar> bars_of(const Example& example, int width) {
    std::vector<Bar> bars;
    for (const auto& day : example.days) {
        bars.push_back(bar_at(day.open));
        if (width)
            for (auto t = day.open + width * minute; t < day.close; t += width * minute)
                bars.push_back(bar_at(t));
    }
    return bars;
}

bool read_days(const Example& example, const std::string& chart, const std::string& request) {
    DayReader host;
    host.requested = request;
    host.set_syminfo_timezone(example.zone);
    host.set_syminfo_session(example.hours);
    std::vector<std::pair<Stamp, Stamp>> dates;
    for (const auto& day : example.days) dates.emplace_back(day.open, day.close);
    const bool ready = !example.listed || host.set_symbol_calendar(dates);
    const auto bars = bars_of(example, chart == "15" ? 15 : 0);
    if (ready) host.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    const auto compare = [&](const std::string& where, const std::vector<Reading>& got,
                             const std::vector<Bar>& expected, int width) {
        const auto say = [&](const char* what) -> std::ostream& {
            return std::cerr << what << " [" << example.name << ", " << where << "] ";
        };
        if (!ready || host.last_run_status() || !host.last_error().empty() || got.size() != expected.size()) {
            say("NOT COMPARED") << "expected setup and " << expected.size() << " bars without error, got setup "
                                << ready << ", " << got.size() << " bars and '" << host.last_error() << "'\n";
            return false;
        }
        auto day = example.days.begin();
        for (std::size_t i = 0; i < got.size(); ++i) {
            const auto& row = got[i];
            if (row.stamp != expected[i].timestamp) {
                say("NOT COMPARED") << "expected bar at " << expected[i].timestamp << ", got " << row.stamp << '\n';
                return false;
            }
            if (row.stamp >= day->close) ++day;
            const bool change = i && row.stamp == day->open;
            const auto end = width ? row.stamp + width * minute : day->close;
            for (const auto* word : {&row.minutes, &row.daily}) {
                if (word->open == day->open && word->close == day->close && word->changed == change
                    && row.close == end) continue;
                say("FAIL") << (word == &row.minutes ? "1440" : "1D") << " at " << row.stamp
                            << ": expected open/close/change and bar end " << day->open << '/' << day->close
                            << '/' << change << " and " << end << ", got " << word->open << '/' << word->close
                            << '/' << word->changed << " and " << row.close << '\n';
                return false;
            }
        }
        return true;
    };
    bool ok = compare("chart " + chart, host.chart, bars, chart == "15" ? 15 : 0);
    if (!request.empty()) {
        const int width = request == "30" ? 30 : 0;
        ok &= compare("request " + request, host.request, bars_of(example, width), width);
    }
    return ok;
}

bool days_in_minutes() {
    const Example examples[]{
        {"usual hours", "America/New_York", "0930-1600",
         {{at(1, 7, 14, 30), at(1, 7, 21)}, {at(1, 8, 14, 30), at(1, 8, 21)}}},
        {"a listed short day", "UTC", "0930-1600",
         {{at(1, 7, 9, 30), at(1, 7, 16)}, {at(1, 8, 9, 30), at(1, 8, 13)},
          {at(1, 9, 9, 30), at(1, 9, 16)}}, true},
        {"no list", "UTC", "0800-1000",
         {{at(1, 7, 8), at(1, 7, 10)}, {at(1, 8, 8), at(1, 8, 10)}}},
        {"the evening opens the next day", "UTC", "1800-1600",
         {{at(1, 7, 18), at(1, 8, 16)}, {at(1, 8, 18), at(1, 9, 16)}}},
        // New York turns its clocks back on 3 November. Both midnights are local.
        {"round the clock", "America/New_York", "24x7",
         {{at(11, 3, 4), at(11, 4, 5)}, {at(11, 4, 5), at(11, 5, 5)}}},
    };
    bool ok = true;
    for (const auto& example : examples) {
        ok &= read_days(example, "15", "30");
        ok &= read_days(example, "1440", "");
        ok &= read_days(example, "1D", "");
    }
    ok &= read_days(examples[1], "15", "1440");
    return ok;
}

class CloseReader final : public source::PineStrategyHost {
public:
    struct Close {
        Stamp stamp, bar, asked;
    };
    std::vector<Close> rows;
    Stamp label = 0;

    CloseReader() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
    }

    void on_source_bar(const Bar& bar) override {
        const auto& tf = session_timeframe();
        const auto read = [&](Stamp at) {
            return pine_time_close(at, tf, "", "", tf, syminfo_.timezone, syminfo_.session);
        };
        rows.push_back({bar.timestamp, time_close(), read(bar.timestamp)});
        if (bar.timestamp < label && label < bar.timestamp + kMsPerDay)
            rows.push_back({label, chart_bar_close_ms(label), read(label)});
    }
};

bool close_at(CloseReader& host, const std::string& name, bool ready, const std::vector<Bar>& bars,
              const char* input, const char* chart, Stamp stamp, Stamp want) {
    if (ready) host.run(bars.data(), static_cast<int>(bars.size()), input, chart);
    if (ready && !host.last_run_status() && host.last_error().empty()) {
        for (const auto& row : host.rows) {
            if (row.stamp != stamp) continue;
            if (row.bar == want && row.asked == want) return true;
            std::cerr << "FAIL " << chart << ' ' << name << " at " << stamp << ": expected both closes at "
                      << want << ", got " << row.bar << " and " << row.asked << '\n';
            return false;
        }
    }
    std::cerr << "NOT COMPARED " << chart << ' ' << name << ": expected a bar at " << stamp
              << " without error, got setup " << ready << ", " << host.rows.size() << " bars and '"
              << host.last_error() << "'\n";
    return false;
}

bool close_stamps() {
    // Monday and Wednesday end at 16:00. Tuesday ends at 13:00.
    const auto early = at(1, 8, 13), usual = at(1, 9, 16);
    const std::vector<Bar> labels{bar_at(at(1, 7, 16)), bar_at(early), bar_at(usual)};
    CloseReader listed, corrected, regular;
    const bool set = listed.set_symbol_calendar({{at(1, 7, 9, 30), at(1, 7, 16)},
                                                {at(1, 8, 9, 30), early}, {at(1, 9, 9, 30), usual}});
    bool ok = close_at(listed, "all days", set, labels, "1D", "1D", early, early);
    ok &= close_at(corrected, "Tuesday's hours", corrected.add_session_correction(20300108, "0930-1300"),
                   labels, "1D", "1D", early, early);
    ok &= close_at(regular, "usual hours", true, labels, "1D", "1D", usual, usual);
    // Tuesday's bars stop at 13:00, and no list says so. Then the day ends at the usual
    // time for every type, as recorded on TradingView (no_bar_in_the_last_hour).
    const auto bars = bars_of({"an early stop", "UTC", "0930-1600",
                               {{at(1, 7, 9, 30), at(1, 7, 16)}, {at(1, 8, 9, 30), early},
                                {at(1, 9, 9, 30), usual}}}, 30);
    CloseReader observed, scheduled;
    observed.set_syminfo_type("stock");
    scheduled.set_syminfo_type("cfd");
    observed.label = scheduled.label = early;
    ok &= close_at(observed, "last half hour", true, bars, "30", "1D", early, at(1, 8, 16));
    ok &= close_at(scheduled, "usual end", true, bars, "30", "1D", early, at(1, 8, 16));
    return ok;
}

class MonthReader final : public source::PineStrategyHost {
public:
    struct Opening {
        Stamp stamp, month, week;
        bool new_month, new_week;
    };
    std::vector<Opening> rows;

    void on_source_bar(const Bar& bar) override {
        const auto before = rows.empty() ? na<Stamp>() : rows.back().stamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto t = bar.timestamp;
        rows.push_back({t, pine_time(t, "M", "", "", session_timeframe(), zone, hours),
                        pine_time(t, "W", "", "", session_timeframe(), zone, hours),
                        tf_change(before, t, "M", zone, hours), tf_change(before, t, "W", zone, hours)});
    }
};

bool june(int first, bool live) {
    // Friday 31 May, then June begins on Saturday. The next week starts
    // on Monday 3 June, whether or not the weekend traded.
    std::vector<Bar> bars;
    for (const auto open : {at(5, 31, 9, 30), at(6, 1, 9, 30), at(6, 2, 9, 30),
                            at(6, 3, 9, 30), at(6, 4, 9, 30)}) {
        if (open >= at(6, 1, 9, 30) && open < at(6, first, 9, 30)) continue;
        for (int k = 0; k < 13; ++k) bars.push_back(bar_at(open + k * 30 * minute));
    }
    MonthReader host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0930-1600");
    bool ready = true;
    if (live) {
        // Only Friday is known at the start.
        ready = host.stream_begin(bars.data(), 13, "30", "30");
        for (std::size_t i = 13; ready && i < bars.size(); ++i) ready = host.stream_push_bar(bars[i]);
        if (ready) ready = host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    }
    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << " [first session on June " << first << (live ? ", live" : "") << "] ";
    };
    if (!ready || host.last_run_status() || !host.last_error().empty() || host.rows.size() != bars.size()) {
        say("NOT COMPARED") << "expected " << bars.size() << " bars without error, got " << host.rows.size()
                            << " and '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& row = host.rows[i];
        const auto stamp = bars[i].timestamp;
        if (row.stamp != stamp) {
            say("NOT COMPARED") << "expected bar at " << stamp << ", got " << row.stamp << '\n';
            return false;
        }
        const auto month = stamp < at(6, first, 9, 30) ? at(5, 1, 9, 30) : at(6, first, 9, 30);
        const auto week = stamp < at(6, 3, 9, 30) ? at(5, 27, 9, 30) : at(6, 3, 9, 30);
        const bool new_month = i && month != host.rows[i - 1].month;
        const bool new_week = i && week != host.rows[i - 1].week;
        if (row.month == month && row.week == week && row.new_month == new_month && row.new_week == new_week)
            continue;
        say("FAIL") << "at " << stamp << ": expected month/week and changes " << month << '/' << week
                    << " and " << new_month << '/' << new_week << ", got " << row.month << '/' << row.week
                    << " and " << row.new_month << '/' << row.new_week << '\n';
        return false;
    }
    return true;
}

bool last_day_short() {
    // January 2030 starts on Tuesday. Friday 18 is trading day 14,
    // and ends the two weeks that start on Monday 7.
    const auto early = at(1, 18, 13), usual = at(1, 18, 16);
    Example example{"a short Friday", "UTC", "0930-1600", {}};
    std::vector<std::pair<Stamp, Stamp>> dates;
    for (int date : {1, 2, 3, 4, 7, 8, 9, 10, 11, 14, 15, 16, 17, 18, 21, 22}) {
        const auto open = at(1, date, 9, 30), end = date == 18 ? early : at(1, date, 16);
        example.days.push_back({open, end});
        dates.emplace_back(open, end);
    }
    const auto bars = bars_of(example, 30);
    bool ok = true;
    for (const char* chart : {"2D", "2W"}) {
        const auto stamp = at(1, chart[1] == 'D' ? 17 : 7, 9, 30);
        CloseReader listed, corrected, observed, scheduled;
        listed.set_syminfo_type("cfd");
        corrected.set_syminfo_type("cfd");
        observed.set_syminfo_type("stock");
        scheduled.set_syminfo_type("cfd");
        ok &= close_at(listed, "all days", listed.set_symbol_calendar(dates), bars, "30", chart, stamp, early);
        ok &= close_at(corrected, "Friday's hours", corrected.add_session_correction(20300118, "0930-1300"),
                       bars, "30", chart, stamp, early);
        // Without a list Friday ends at the usual time, as Tuesday does in close_stamps.
        ok &= close_at(observed, "last half hour", true, bars, "30", chart, stamp, usual);
        ok &= close_at(scheduled, "usual end", true, bars, "30", chart, stamp, usual);
    }
    return ok;
}

// An index trades from 22:00 to 18:00 in New York, and no bar comes in the last hour of a day.
// A requested day ends at 18:00 all the same, as recorded on TradingView on a chart of 60
// minutes. A week ends with its last day.
bool no_bar_in_the_last_hour() {
    Example example{"no bar in the last hour", "America/New_York", "2200-1800", {}};
    // Monday 7 to Friday 11 January, and the Monday behind them.
    for (int date : {7, 8, 9, 10, 11, 14}) example.days.push_back({at(1, date, 3), at(1, date, 22)});
    const auto bars = bars_of(example, 60);
    bool ok = true;
    for (const char* request : {"1D", "1W"}) {
        const bool week = request[1] == 'W';
        DayReader host;
        host.requested = request;
        host.set_syminfo_type("index");
        host.set_syminfo_timezone(example.zone);
        host.set_syminfo_session(example.hours);
        host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
        if (host.last_run_status() || !host.last_error().empty() || host.request.size() < (week ? 1u : 5u)) {
            std::cerr << "NOT COMPARED [" << example.name << ", request " << request
                      << "] expected the bars up to Friday without error, got " << host.request.size()
                      << " and '" << host.last_error() << "'\n";
            ok = false;
            continue;
        }
        for (const auto& row : host.request) {
            const auto day = row.stamp + 20 * 60 * minute, end = week ? at(1, 11, 23) : day;
            if (row.close == end && row.daily.close == day) continue;
            std::cerr << "FAIL [" << example.name << ", request " << request << "] at " << row.stamp
                      << ": expected time_close " << end << " and that of 1D " << day << ", got " << row.close
                      << " and " << row.daily.close << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = days_in_minutes();
    ok &= close_stamps();
    for (int first : {1, 2, 3}) ok &= june(first, false);
    ok &= june(1, true);
    ok &= last_day_short();
    ok &= no_bar_in_the_last_hour();
    return ok ? 0 : 1;
}
