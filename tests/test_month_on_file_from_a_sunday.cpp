#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Mondays that the run is told by date open on their Saturday. June 2031 begins with a Sunday, so its first Monday, the
// 2nd, opens on the 31st of May. A file of months that stamps each on its first date, at the usual opening, has June at
// 07:00 on that Sunday: in a pause of this Monday, behind its first rows. It begins with that Monday all the same. So
// May is over with its last Friday, and a chart bar shows it from then on, and June once the last of its days is over.
//
// The data begin with April or with that Monday. Then May "began on a date before your data" and "reads `na` until the
// first whole one has closed" (docs/pages/upgrading-2.0.md). The hours, the dates and the prices are made up: the k-th
// row trades at k, and each month on file closes a quarter above its last row.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

const std::string hours = "0700-2200:23456";
const char* const told = "1000F2-1800F2,1000F1-1800F1,0700-2200";
constexpr int last_date = 115;  // Friday, 25 July

constexpr Stamp day_of(int date) { return native_calendar::native_civil_days(2031, 4, 1) + date; }  // 0 is a Tuesday
constexpr Stamp at(int date, int hour) { return (day_of(date) * 24 + hour) * 3'600'000; }
constexpr int weekday(int date) { return (date + 1) % 7; }  // 0 is a Monday
int month_of(int date) { return native_calendar::native_civil_date(day_of(date)).month; }
int written(int date) {
    const auto civil = native_calendar::native_civil_date(day_of(date));
    return civil.year * 10000 + civil.month * 100 + civil.day;
}

struct Script final : source::PineStrategyHost {
    double shown = 0;  // the month's close, 0 for none
    struct Read {
        double close, month;
    };
    std::vector<Read> reads;

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        for (int date = 6; date <= last_date; date += 7) ready = add_session_correction(written(date), told) && ready;
    }
    bool ready = true;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "M", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.close, shown}); }
};

bool check(int first, const std::string& chart) {
    std::vector<Bar> all, rows, file;
    std::vector<int> dates;
    const auto trade = [&](int date, int day, int from, int until) {
        for (int hour = from; hour < until; ++hour) {
            const auto price = static_cast<double>(all.size() + 1);
            all.push_back({price, price, price, price, 1, at(day, hour)});
            dates.push_back(date);
        }
    };
    for (int date = 0; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        if (weekday(date) == 0)
            for (const int ahead : {2, 1}) trade(date, date - ahead, 10, 18);
        trade(date, date, 7, 22);
    }
    std::vector<double> right;  // by row: the last month that is over with it, of those that the data have as a whole
    double over = 0;
    bool whole = false;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const int month = month_of(dates[i]);
        if (i == 0 || month != month_of(dates[i - 1])) {
            file.push_back(all[i]);
            file.back().timestamp = at(dates[i] - native_calendar::native_civil_date(day_of(dates[i])).day + 1, 7);
            whole = first <= dates[i];
        }
        file.back().high = file.back().close = all[i].close + 0.25;
        if (whole && i + 1 < all.size() && month_of(dates[i + 1]) != month) over = file.back().close;
        right.push_back(over);
        if (dates[i] >= first) rows.push_back(all[i]);
    }
    Script script;
    const bool ready = script.ready
        && script.set_native_security_feed("M", file.data(), static_cast<int>(file.size()));
    script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    const auto name = "data from " + std::to_string(written(first)) + ", chart " + chart;
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.size() < 30) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script.reads.size() << " chart bars, error '"
                  << script.last_error() << "'\n";
        return false;
    }
    for (const auto& read : script.reads) {
        const auto row = static_cast<std::size_t>(read.close) - 1;
        if (read.month == right[row]) continue;
        std::cerr << "FAIL [" << name << "] on the chart bar that ends with row " << read.close << " of "
                  << written(dates[row]) << ": expected the month's close " << right[row] << ", got " << read.month << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int first : {0, 62})
        for (const char* chart : {"D", "240"}) ok &= check(first, chart);
    return ok ? 0 : 1;
}
