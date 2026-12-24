#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Where a file stamps each daily bar at the end of its day, as at 16:00 beside 0930-1600, a request for several
// days counts the bar for the next date that trades (docs/pages/mtf.md): Friday's for Monday, or for a Saturday
// with a bar of its own, and the one in front of a day off for the date behind it. So a request for "3D" holds
// three bars each time, and timeframe.change("3D") is true on every third one, as in 1.16.0: whether the run is
// told nothing, one day off or all trading days, over history and live. A live run can't know a Saturday ahead
// of its bar. TradingView has no such stamps. The dates and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }  // Monday is 0

// `minutes` count from midnight in New York: four hours behind UTC from 11 March on, five before it.
constexpr Stamp local(Stamp date, int minutes) {
    return (date * 1440 + minutes + (date >= on(3, 11) ? 240 : 300)) * 60'000;
}

// The year begins with a Monday, and the bars with its 31st weekday, so 2, 3 or 5 days begin there. A live run
// has begun with the bars up to `warmup`.
constexpr Stamp first = on(2, 12), day_off = on(3, 8), warmup = on(3, 14), saturday = on(3, 31), last = on(4, 13);

enum Told { nothing, one_day_off, all_days };
constexpr const char* told_names[]{"nothing told", "the day off told", "all trading days listed"};

struct Run {
    const char* hours;
    int count;  // the days of a period
    Told told;
    bool weekend, live;  // whether the Saturday trades, and whether the run is a live one

    bool trades(Stamp date) const {
        return date == saturday ? weekend : weekday(date) < 5 && date != day_off;
    }
    Stamp next(Stamp date) const {
        do ++date;
        while (!trades(date));
        return date;
    }
    // Names the period of a date by its place among the dates of the year that trade.
    Stamp period(Stamp date) const {
        Stamp place = 0;
        for (Stamp day = on(1, 1); day < date; ++day) place += trades(day);
        return place / count;
    }
    std::string name() const {
        return "[\"" + std::to_string(count) + "D\" on days stamped at 16:00 beside " + hours + ", "
            + told_names[told] + (weekend ? ", with a Saturday" : "") + (live ? ", live]" : ", over history]");
    }
};

struct Chart final : source::PineStrategyHost {
    struct Read {
        int first;     // the number of the first day in the request's bar
        bool changed;  // timeframe.change()
    };
    std::string asked;
    std::vector<Read> reads;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override {
        reads.push_back({static_cast<int>(security_eval_states_.front().aggregator.current().open),
                         !reads.empty() && tf_change(before_, bar.timestamp, asked, syminfo_.timezone,
                                                     syminfo_.session)});
        before_ = bar.timestamp;
    }

private:
    Stamp before_ = 0;
};

bool check(const Run& run) {
    std::vector<Bar> rows;
    std::vector<Chart::Read> wanted;
    std::vector<std::pair<Stamp, Stamp>> listed;
    std::size_t known = 0;
    for (Stamp date = first, before = -1; date <= on(6, 29); ++date) {
        if (!run.trades(date)) continue;
        listed.emplace_back(local(date, 570), local(date, 960));
        if (date > last) continue;
        const int number = static_cast<int>(rows.size()) + 1;
        const double price = number;
        rows.push_back({price, price, price, price, 1, listed.back().second});
        if (date <= warmup) known = rows.size();
        const auto now = run.period(run.next(date));
        const bool begins = now != before;
        wanted.push_back({begins ? number : wanted.back().first, begins && number > 1});
        before = now;
    }

    Chart chart;
    chart.asked = std::to_string(run.count) + "D";
    chart.set_syminfo_type("stock");
    chart.set_syminfo_timezone("America/New_York");
    chart.set_syminfo_session(run.hours);
    bool taken = run.told == nothing
        || (run.told == all_days ? chart.set_symbol_calendar(listed) : chart.add_session_holiday(20290308));
    if (taken && !run.live) {
        chart.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    } else if (taken) {
        taken = chart.stream_begin(rows.data(), static_cast<int>(known), "1D", "1D");
        for (auto i = known; taken && i < rows.size(); ++i) taken = chart.stream_push_bar(rows[i]);
        taken = taken && chart.stream_end(false);
    }
    if (!taken || chart.last_run_status() || !chart.last_error().empty() || chart.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << run.name() << ": expected " << rows.size() << " bars without an error, got "
                  << chart.reads.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }

    bool same_bar = true, same_change = true;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto &want = wanted[i], &got = chart.reads[i];
        if (same_bar && want.first != got.first) {
            same_bar = false;
            std::cerr << "FAIL " << run.name() << ", the request on day " << i + 1 << ": expected its bar to begin with"
                      << " day " << want.first << ", got day " << got.first << '\n';
        }
        if (same_change && want.changed != got.changed) {
            same_change = false;
            std::cerr << "FAIL " << run.name() << ", timeframe.change on day " << i + 1 << ": expected " << want.changed
                      << ", got " << got.changed << '\n';
        }
    }
    return same_bar && same_change;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* hours : {"0930-1600", "0930-1600:23456"})
        for (const int count : {2, 3, 5})
            for (const Told told : {nothing, one_day_off, all_days}) {
                for (const bool weekend : {false, true}) ok &= check({hours, count, told, weekend, false});
                ok &= check({hours, count, told, false, true});
            }
    return ok ? 0 : 1;
}
