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

// A file can stamp each daily bar at the close in front of its day, a Monday's on the Sunday: between two sessions a
// stamp stands for the one that opens next (docs/pages/mtf.md). A bar at Friday's close is that of a Saturday then, and
// shows that this Saturday trades, also where nobody tells the run. A weekend date that trades has "its own D, 2D and
// longer counts take it in" (the same page). So with the dates of the year that trade numbered from 0, number k begins
// a bar of n days exactly where n divides k, for timeframe.change and in a request. Such a file isn't one of days
// stamped at their own close, where the bar at Friday's close is Friday's: that one has none on a Sunday. The dates and
// the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

// The year begins with a Wednesday, and the file with a Monday. The first Saturday lies in the file's first month.
constexpr Stamp first = on(1, 6), last = on(4, 29);
constexpr Stamp saturdays[]{on(1, 18), on(3, 1), on(4, 12)};
bool trades(Stamp date) {
    return (date + 3) % 7 < 5 || std::find(std::begin(saturdays), std::end(saturdays), date) != std::end(saturdays);
}

struct Hours {
    const char* text;
    int closes;  // in minutes from midnight of the date for which they trade
};

// What a chart bar shows: timeframe.change(), and the numbers of the first and the last day in the requested bar, from
// 1 on. Zeros stand for no bar.
struct Look {
    bool changed = false;
    int first = 0, last = 0;
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;

    Script(std::string timeframe, const char* hours) : timeframe_(std::move(timeframe)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        // No type is told, so the hours count the days, with the dates beside them that a bar shows. In a run for a
        // type such as "futures" the bars alone would date them.
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe_, input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        now_.first = static_cast<int>(bar.open);
        now_.last = static_cast<int>(bar.close);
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
    std::vector<int> numbers;  // of each row's date among those of the year that trade
    int number = 0;
    for (Stamp date = on(1, 1); date <= last; ++date) {
        if (!trades(date)) continue;
        if (date >= first) {
            numbers.push_back(number);
            const auto price = static_cast<double>(numbers.size());
            rows.push_back({price, price, price, price, 1, ((date - 1) * 1440 + hours.closes) * minute});
        }
        ++number;
    }
    Script script(std::to_string(days) + "D", hours.text);
    script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const auto name = std::to_string(days) + "D, hours " + hours.text;
    if (script.last_run_status() != 0 || !script.last_error().empty() || script.looks.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run over " << rows.size() << " bars, got "
                  << script.looks.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    const auto of = [&](std::size_t row) { return numbers[row] / days; };
    for (std::size_t row = 0; row < rows.size(); ++row) {
        // A bar that began before the file is left out.
        auto begins = row, ends = row;
        while (begins > 0 && of(begins - 1) == of(row)) --begins;
        while (ends + 1 < rows.size() && of(ends + 1) == of(row)) ++ends;
        const bool whole = numbers[begins] % days == 0;
        const Look want{row > 0 && begins == row, whole ? static_cast<int>(begins) + 1 : 0,
                        whole ? static_cast<int>(ends) + 1 : 0};
        const Look& got = script.looks[row];
        if (got.changed == want.changed && got.first == want.first && got.last == want.last) continue;
        std::cerr << "FAIL " << name << ", day " << row + 1 << " of " << rows.size() << ": expected change "
                  << want.changed << " and the days " << want.first << " to " << want.last << ", got " << got.changed
                  << " and " << got.first << " to " << got.last << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Hours& hours : {Hours{"0930-1600:23456", 960}, Hours{"1800-1700", 1020}, Hours{"1700-1600", 960},
                               Hours{"1700-1600:23456", 960}})
        for (const int days : {2, 3, 5}) ok &= check(hours, days);
    return ok ? 0 : 1;
}
