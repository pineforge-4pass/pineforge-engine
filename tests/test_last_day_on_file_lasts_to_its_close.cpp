#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// A file of days can show that each of its bars lasts from its stamp up to the next one. So it does if some Saturdays
// have traded that nobody told the run of: the Monday behind such a one is stamped on the Saturday's evening, inside
// the time that the hours give it from Friday's evening on. The last bar has no next one. It lasts up to the close of
// its day, also where that day is longer than from one stamp to the next: from May on a Monday opens on its Saturday
// at 11:00. A chart of hours that ends with such a Monday shows its close on its last row, not on the weekend already.
//
// The hours, the dates and the prices are made up. Each row trades at its number, and the file has these prices.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "2000-1900:3456|2000F3-2359F3,0700-1900:2#20350501/"
                              "1000-1800:3456|1100F2-1500F2,1100F1-1500F1,1000-1800:2";
constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int first_of_may = 120, last_day = 140;                          // 21 May, a Monday

bool trades(int day) { return day % 7 < 5 || day == 26 || day == 54 || day == 82; }

struct Script final : source::PineStrategyHost {
    std::vector<double> shown;  // by the request for days on each row

    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known_ = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(known_); }

private:
    double known_ = 0;
};
}  // namespace

int main() {
    std::vector<Bar> rows, days;
    std::vector<int> dates;  // for which each row trades
    const auto add = [&](int day, int on, int from, int until) {
        for (int hour = from; hour < until; ++hour) {
            const auto price = static_cast<double>(rows.size() + 1), volume = static_cast<double>(1 + rows.size() % 7);
            const Bar row{price, price, price, price, volume, ((january + on) * 1440 + hour * 60) * minute};
            if (dates.empty() || dates.back() != day) {
                days.push_back(row);
            } else {
                days.back().high = days.back().close = price;
                days.back().volume += volume;
            }
            rows.push_back(row);
            dates.push_back(day);
        }
    };
    for (int day = 0, before = -3; day <= last_day; ++day) {
        if (!trades(day)) continue;
        const bool monday = day % 7 == 0;
        if (day >= first_of_may) {
            for (int on = day - 2; monday && on < day; ++on) add(day, on, 11, 15);
            add(day, day, 10, 18);
        } else {
            add(day, before, 20, 24);
            add(day, day, monday ? 7 : 0, 19);
        }
        before = day;
    }
    Script script;
    const bool taken = script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!taken || !script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "FAIL: " << script.shown.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return 1;
    }
    const auto first = std::find(dates.begin(), dates.end(), last_day) - dates.begin();
    const double want = days[days.size() - 2].close;
    for (auto i = static_cast<std::size_t>(first); i + 1 < rows.size(); ++i) {
        if (script.shown[i] == want) continue;
        std::cerr << "FAIL: on row " << i - static_cast<std::size_t>(first) + 1 << " of the last day the request shows "
                  << script.shown[i] << ", expected the day before, " << want << '\n';
        return 1;
    }
    return 0;
}
