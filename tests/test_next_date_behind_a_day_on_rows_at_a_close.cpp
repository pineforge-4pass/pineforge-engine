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

// "A day counts as the date on which it trades, whether your file stamps it at its opening or at its close"
// (docs/pages/mtf.md), so it does where a file stamps each daily bar at the end of its day. Behind a Friday that is
// told as a day off a Saturday can trade. Nobody has to tell the run: "a Saturday that trades counts by its own bar"
// (the same page). And a day can close early without a word to the run: its bar is stamped inside the usual hours then,
// ends its day all the same, and is one date like the others. So a request for "3D" holds three bars each time, with
// lookahead and without it, and timeframe.change("3D") is true on every third one: on the same dates as on TradingView,
// whose days are stamped at their opening. The dates and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

constexpr Stamp first = on(1, 6), last = on(6, 27);
// Two Fridays off. Behind each a Saturday trades, and the Thursday before the second one closes early.
constexpr Stamp days_off[]{on(2, 7), on(5, 16)}, saturdays[]{on(2, 8), on(5, 17)}, told_short = on(5, 15);
// Nobody tells the run of these: a Monday and a Wednesday.
constexpr Stamp untold_short[]{on(3, 10), on(4, 2)};

template <std::size_t n>
bool has(const Stamp (&dates)[n], Stamp date) {
    return std::find(std::begin(dates), std::end(dates), date) != std::end(dates);
}
bool trades(Stamp date) { return has(saturdays, date) || ((date + 3) % 7 < 5 && !has(days_off, date)); }

struct Hours {
    const char* text;
    int closes, closes_early;  // in minutes from midnight
    const char* told;          // those of the short day that the run is told of
};

struct Look {
    bool changed = false;       // timeframe.change()
    int first = 0, last = 0;    // of the requested bar with lookahead, from 1 on
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;
    std::vector<std::pair<int, int>> whole;  // the first and the last day of each bar without lookahead

    Script(std::string timeframe, const char* hours) : timeframe_(std::move(timeframe)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("stock");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe_, input_tf_, true, false);
        register_security_eval(1, timeframe_, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto from = static_cast<int>(bar.open), to = static_cast<int>(bar.close);
        if (id == 0) {
            now_.first = from;
            now_.last = to;
        } else if (complete) {
            whole.emplace_back(from, to);
        }
    }
    void on_source_bar(const Bar& bar) override {
        now_.changed = tf_change(prev_bar_timestamp_, bar.timestamp, timeframe_, syminfo_.timezone, syminfo_.session);
        looks.push_back(now_);
    }

    std::string timeframe_;
    Look now_;
};

bool check(const Hours& hours, int days) {
    std::vector<Bar> rows;
    std::vector<int> counts_for;  // how many dates of the year trade before this one
    int number = -1;
    for (Stamp date = on(1, 1); date <= last; ++date) {
        if (!trades(date)) continue;
        ++number;
        if (date < first) continue;
        counts_for.push_back(number);
        const bool early = date == told_short || has(untold_short, date);
        const auto price = static_cast<double>(counts_for.size());
        rows.push_back({price, price, price, price, 1,
                        (date * 1440 + (early ? hours.closes_early : hours.closes)) * minute});
    }
    Script script(std::to_string(days) + "D", hours.text);
    const bool taken = script.add_session_holiday(20310207) && script.add_session_holiday(20310516)
        && script.add_session_correction(20310515, hours.told);
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const auto name = std::to_string(days) + "D, hours " + hours.text;
    if (!taken || script.last_run_status() || !script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run over " << rows.size() << " bars, got "
                  << script.looks.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    const auto of = [&](std::size_t row) { return counts_for[row] / days; };
    bool ok = true;
    std::vector<std::pair<int, int>> wanted;  // the bars that begin and end within the file
    for (std::size_t row = 0; row < rows.size(); ++row) {
        auto begins = row, ends = row;
        while (begins > 0 && of(begins - 1) == of(row)) --begins;
        while (ends + 1 < rows.size() && of(ends + 1) == of(row)) ++ends;
        // What shows of a bar that began before the first row isn't asked here.
        const bool whole = counts_for[begins] % days == 0;
        const Look want{row > 0 && begins == row, static_cast<int>(begins) + 1, static_cast<int>(ends) + 1};
        if (whole && ends == row && ends + 1 < rows.size()) wanted.emplace_back(want.first, want.last);
        const Look& got = script.looks[row];
        const bool same = got.changed == want.changed
            && (!whole || (got.first == want.first && got.last == want.last));
        if (!ok || same) continue;
        std::cerr << "FAIL " << name << ", day " << row + 1 << " of " << rows.size() << ": expected change "
                  << want.changed << " and the days " << want.first << " to " << want.last << ", got " << got.changed
                  << " and " << got.first << " to " << got.last << '\n';
        ok = false;
    }
    // Without lookahead a bar shows when it is over. Ones in front of the first whole bar aren't asked here.
    auto shown = script.whole.begin();
    while (shown != script.whole.end() && shown->second < wanted.front().first) ++shown;
    for (const auto& want : wanted) {
        const auto got = shown == script.whole.end() ? std::pair{0, 0} : *shown++;
        if (got == want) continue;
        std::cerr << "FAIL " << name << " without lookahead: expected the days " << want.first << " to " << want.second
                  << ", got " << got.first << " to " << got.second << '\n';
        return false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Hours& hours : {Hours{"0930-1600:23456", 960, 780, "0930-1300"},
                               Hours{"0930-1600", 960, 780, "0930-1300"},
                               Hours{"0900-1130,1230-1500:23456", 900, 810, "0900-1130,1230-1330"}})
        for (const int days : {2, 3, 5}) ok &= check(hours, days);
    return ok ? 0 : 1;
}
