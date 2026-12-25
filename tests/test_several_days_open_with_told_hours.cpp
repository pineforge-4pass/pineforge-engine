#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// "A date with hours of its own is a trading date with exactly these hours" (docs/pages/timeframes.md). Here a Friday
// is off and trades for Monday. A usual Friday opens at 07:00, but the hours of this Monday begin on that one at 09:00.
// So three days whose first date is this Monday open there. The three days ahead of them end with their own last date,
// on Thursday evening, and not with Monday. This holds in a finished run and in a live one, for a chart of three days
// as for a request of that length, and with the list of all trading days as without it. The hours, the dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr char hours[] = "0700-2200:3456|0900F2-1800F2,0900F1-1800F1,0700-2200:2";
constexpr char own_hours[] = "0900F3-1800F3,0900F2-1800F2,0900F1-1800F1,0700-2200";

// A date is a day of January 2001, whose first one is a Monday. All of it is in UTC. The data begin with the last week
// of December, so that they hold the year's first date.
constexpr int first = -6, live_from = 10, day_off = 12, monday = 15, last = 43;
constexpr Stamp at(int date, int clock) {
    return (native_calendar::native_civil_days(2001, 1, date) * 1440 + clock / 100 * 60 + clock % 100) * 60'000;
}
constexpr int weekday(int date) { return (date + 13) % 7; }  // 0 is a Monday

std::string when(Stamp time) {
    const auto minutes = (time - at(1, 0)) / 60'000;
    return std::to_string(minutes / 1440 + 1) + " January " + std::to_string(100 + minutes / 60 % 24).substr(1) + ':'
        + std::to_string(100 + minutes % 60).substr(1);
}

struct Data {
    std::vector<Bar> rows;                      // one of each date, with its opening
    std::vector<std::pair<Stamp, Stamp>> days;  // the list of all trading days
    std::size_t known = 0;                      // the rows ahead of the live ones

    Data() {
        for (int date = first; date <= last; ++date) {
            if (weekday(date) > 4 || date == day_off) continue;
            if (date == live_from) known = rows.size();
            const auto opens = date == monday ? at(day_off, 900) : weekday(date) ? at(date, 700) : at(date - 2, 900);
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, opens});
            days.emplace_back(opens, at(date, 2200));
        }
        days.emplace_back(at(last + 1, 700), at(last + 1, 2200));
    }
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::pair<Stamp, Stamp>> chart;  // the opening of each chart bar and its close
    std::vector<Stamp> requested;                // the opening of each requested bar that is over

    explicit Script(bool asks) : asks_(asks) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_) register_security_eval(0, "3D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) requested.push_back(bar.timestamp);
    }
    void on_source_bar(const Bar& bar) override { chart.emplace_back(bar.timestamp, time_close()); }

    bool asks_;
};

// The dates count from the year's first one on: the 9th, 10th and 11th are three days, and the 15th, 16th and 17th.
const std::vector<std::pair<Stamp, Stamp>> expected{{at(9, 700), at(11, 2200)}, {at(day_off, 900), at(17, 2200)}};

bool check(const Data& data, bool asks, bool listed, bool live) {
    const std::string own = asks ? "1D" : "3D";
    const auto name = std::string(asks ? "a request for 3D on a chart of 1D" : "a chart of 3D")
        + (listed ? ", all trading days listed" : "") + (live ? ", live" : "");
    Script script(asks);
    const auto& rows = data.rows;
    bool taken = script.add_session_holiday(20010100 + day_off)
        && script.add_session_correction(20010100 + monday, own_hours)
        && (!listed || script.set_symbol_calendar(data.days));
    if (taken && live) {
        taken = script.stream_begin(rows.data(), static_cast<int>(data.known), "1D", own);
        for (auto row = data.known; taken && row < rows.size(); ++row) taken = script.stream_push_bar(rows[row]);
        taken = taken && script.stream_end(false);
    } else if (taken) {
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", own);
    }
    std::vector<std::pair<Stamp, Stamp>> got;
    if (asks) for (const auto open : script.requested) got.emplace_back(open, 0);
    else got = script.chart;
    // Of these bars the ones that open from the 9th up to the 17th.
    std::vector<std::pair<Stamp, Stamp>> of_these;
    for (const auto& bar : got)
        if (bar.first >= at(9, 0) && bar.first < at(18, 0)) of_these.push_back(bar);
    bool ok = taken && script.last_error().empty() && of_these.size() == expected.size();
    for (std::size_t i = 0; ok && i < expected.size(); ++i)
        ok = of_these[i].first == expected[i].first && (asks || of_these[i].second == expected[i].second);
    if (ok) return true;
    std::cerr << "FAIL " << name << ": expected";
    for (const auto& bar : expected) std::cerr << " [" << when(bar.first) << " to " << when(bar.second) << ']';
    std::cerr << ", got";
    for (const auto& bar : of_these)
        std::cerr << " [" << when(bar.first) << (asks ? "" : " to " + when(bar.second)) << ']';
    std::cerr << " and '" << script.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    const Data data;
    bool ok = true;
    for (const bool asks : {false, true})
        for (const bool listed : {false, true})
            for (const bool live : {false, true}) ok = check(data, asks, listed, live) && ok;
    return ok ? 0 : 1;
}
