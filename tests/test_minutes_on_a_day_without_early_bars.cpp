#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A chart with early and late bars counts the bars of so many minutes from the first early minute of
// the day (recorded on TradingView, see test_change_where_time_opens.cpp). The exchange's own daily
// bars hold the regular hours alone and are stamped at their opening. On the second day here nobody
// trades before that opening. The day doesn't open late for that: its bars of 240 minutes count from
// 6:00 as on the other days, for time() and for a request, written in the script or made while it
// runs. The dates, the hours and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr int first_early = 6, regular_open = 9, regular_close = 15, last_late = 18;
constexpr int thin = 5;             // its first trade comes at 9:00
constexpr int dates[]{4, thin, 6};  // January 2034, from Wednesday to Friday

constexpr Stamp at(int date, int time) {
    return (native_calendar::native_civil_days(2034, 1, date) * 24 + time) * hour;
}
// The price names its row: 513 is that of the 5th at 13:00.
constexpr double price(int date, int time) { return date * 100 + time; }

// What a chart bar of two hours reads: time("240"), and the close of each request of 240 minutes.
// That is 0 as long as the request has no bar.
constexpr std::array<const char*, 4> requests{
    "written, lookahead", "written", "made during the run, lookahead", "made during the run"};
struct Look {
    Stamp bar, opening;
    std::array<double, requests.size()> closes;
};

struct Reader final : source::PineStrategyHost {
    std::vector<Look> looks;

    Reader() { runtime_contexts().enable_history(); }

private:
    std::array<double, requests.size()> now_{};
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int id : {0, 1}) register_security_eval(id, "240", input_tf_, id == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        if (made_.empty())
            for (const bool ahead : {true, false})
                made_.push_back(make_runtime_security_cursor("240", ahead, false, false));
        // As in a compiled script, its own requests take the rows up to the chart bar's end.
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_)
            for (std::size_t i = 0; i < made_.size(); ++i)
                made_[i].feed({runtime_contexts().row(fed_).value(), fed_, fed_ + 1},
                              [&](const Bar& value, bool complete) {
                                  if (complete || i == 0) now_[2 + i] = value.close;
                              },
                              [] {});
        looks.push_back({bar.timestamp, pine_time(bar.timestamp, "240", "", "", script_tf_, syminfo_.timezone,
                                                  syminfo_.session), now_});
    }
};

std::string spell(Stamp ms) {
    if (is_na(ms)) return "none";
    const auto hours = (ms - at(1, 0)) / hour;
    return "the " + std::to_string(hours / 24 + 1) + "th at " + std::to_string(hours % 24) + ":00";
}
}  // namespace

int main() {
    std::vector<Bar> rows, days;
    std::vector<Look> expected;
    double over = 0;  // the close of the last requested bar that is over
    for (const int date : dates) {
        for (int time = date == thin ? regular_open : first_early; time < last_late; ++time) {
            const double paid = price(date, time);
            rows.push_back({paid, paid, paid, paid, 1, at(date, time)});
        }
        const double first = price(date, regular_open), last = price(date, regular_close - 1);
        days.push_back({first, last, first, last, regular_close - regular_open, at(date, regular_open)});
        for (int time = date == thin ? regular_open - 1 : first_early; time < last_late; time += 2) {
            const int opening = time - (time - first_early) % 4, closes = std::min(opening + 4, last_late);
            const double close = price(date, closes - 1);
            if (time + 2 == closes) over = close;
            expected.push_back({at(date, time), at(date, opening), {close, over, close, over}});
        }
    }

    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("0600-1800:23456");
    const bool ready = reader.set_syminfo_string("session_kind", "extended")
        && reader.set_syminfo_string("extended_hours", "0600-1800:23456")
        && reader.set_syminfo_string("regular_hours", "0900-1500:23456")
        && reader.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    if (ready) reader.run(rows.data(), static_cast<int>(rows.size()), "60", "120");
    if (!ready || reader.last_run_status() != 0 || !reader.last_error().empty()
        || reader.looks.size() != expected.size()) {
        std::cerr << "NOT COMPARED: expected " << expected.size() << " chart bars without an error, got "
                  << reader.looks.size() << ", '" << reader.last_error() << "'\n";
        return 1;
    }
    bool ok = true;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const Look &want = expected[i], &got = reader.looks[i];
        if (got.bar != want.bar || got.opening != want.opening) {
            std::cerr << "FAIL chart bar " << i << ", " << spell(got.bar) << ": time(\"240\") is " << spell(got.opening)
                      << ", expected " << spell(want.opening) << " on the bar of " << spell(want.bar) << '\n';
            ok = false;
        }
        for (std::size_t request = 0; request < requests.size(); ++request) {
            if (got.closes[request] == want.closes[request]) continue;
            std::cerr << "FAIL chart bar " << i << ", " << spell(want.bar) << ", 240 " << requests[request]
                      << ": expected the close " << want.closes[request] << ", got " << got.closes[request] << '\n';
            ok = false;
        }
    }
    return ok ? 0 : 1;
}
