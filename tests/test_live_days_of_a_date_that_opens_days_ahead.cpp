#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// A day off can trade for the next trading date. The run is told so by hours of that date's own, which begin days
// ahead: "a date with hours of its own is a trading date with exactly these hours" (docs/pages/timeframes.md). A row
// of a day holds all of them, so the next row is the next date's, and no other day of the same one. "With lookahead
// off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md). So several days, a
// week and a month that end with such a date show on its own row, in a live run as in a finished one.
//
// In the first market a Friday is off, and it trades from 09:00 on for a Monday that also has the weekend. In the
// second one a Tuesday is off behind an evening that trades, and that evening counts for Wednesday, the month's last
// date. The dates and the prices are made up: the k-th row closes at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// A date is a day of January 2001, whose first one is a Monday. All of it is in UTC.
constexpr Stamp at(int date, int clock) {
    return (native_calendar::native_civil_days(2001, 1, date) * 1440 + clock / 100 * 60 + clock % 100) * 60'000;
}
constexpr int weekday(int date) { return (date - 1) % 7; }  // 0 is a Monday
constexpr int first = 3, live_from = 10, last = 43;         // a Wednesday, a Wednesday and a Monday

struct Market {
    const char *name, *hours, *told;
    int off, holds_it;  // the day off, and the date for which it trades
    // The opening of each date, days ahead and by the clock: Monday's, the other dates' and that of `holds_it`.
    std::pair<int, int> monday, usual, own;
};
const Market markets[]{
    {"a Friday off, for a Monday from Saturday on", "0700-2200:3456|0900F2-1800F2,0900F1-1800F1,0700-2200:2",
     "0900F3-1800F3,0900F2-1800F2,0900F1-1800F1,0700-2200", 12, 15, {2, 900}, {0, 700}, {3, 900}},
    {"an evening ahead of a day off, for the month's last date", "1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2",
     "1500F2-0500F1,0845-1345", 30, 31, {3, 1500}, {1, 1500}, {2, 1500}},
};

struct Data {
    std::vector<Bar> rows;
    std::vector<int> dates;
    std::size_t known = 0;  // the rows ahead of the live ones

    explicit Data(const Market& market) {
        for (int date = first; date <= last; ++date) {
            if (weekday(date) > 4 || date == market.off) continue;
            if (date == live_from) known = rows.size();
            const auto [ahead, clock] = date == market.holds_it ? market.own
                : weekday(date)                                 ? market.usual
                                                                : market.monday;
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at(date - ahead, clock)});
            dates.push_back(date);
        }
    }
};

constexpr const char* asked[]{"2D", "3D", "W", "M"};

// The number of the period that holds this date. Several days are counted from the year's first date on.
int period_of(const Market& market, std::size_t unit, int date) {
    if (unit == 2) return (date - 1) / 7;
    if (unit == 3) return date > 31;
    int count = 0;
    for (int before = 1; before < date; ++before) count += weekday(before) < 5 && before != market.off;
    return count / (unit == 0 ? 2 : 3);
}

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::vector<double>> reads;  // of each chart bar the close that each request shows

    explicit Script(const Market& market) : shown_(std::size(asked)) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), asked[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { reads.push_back(shown_); }

    std::vector<double> shown_;
};

bool check(const Market& market, bool live) {
    const Data data(market);
    const auto& rows = data.rows;
    const auto name = std::string(market.name) + (live ? ", live" : "");
    Script script(market);
    bool taken = script.add_session_holiday(20010100 + market.off)
        && script.add_session_correction(20010100 + market.holds_it, market.told);
    if (taken && live) {
        taken = script.stream_begin(rows.data(), static_cast<int>(data.known), "1D", "1D");
        for (auto row = data.known; taken && row < rows.size(); ++row) taken = script.stream_push_bar(rows[row]);
        taken = taken && script.stream_end(false);
    } else if (taken) {
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    }
    if (!taken || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "FAIL " << name << ": expected " << rows.size() << " chart bars without an error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t unit = 0; unit < std::size(asked); ++unit) {
        double want = 0;
        // The data end inside a period, or with it: nothing is asked of the last row.
        for (std::size_t row = 0; row + 1 < rows.size(); ++row) {
            if (period_of(market, unit, data.dates[row]) != period_of(market, unit, data.dates[row + 1]))
                want = rows[row].close;
            const double got = script.reads[row][unit];
            if (got == want) continue;
            std::cerr << "FAIL " << name << ", the request for " << asked[unit] << " on the row of date "
                      << data.dates[row] << ": expected the close of row " << want << ", got that of row " << got
                      << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const bool live : {false, true}) ok = check(market, live) && ok;
    return ok ? 0 : 1;
}
