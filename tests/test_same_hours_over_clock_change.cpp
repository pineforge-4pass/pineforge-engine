#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// One text of hours means the same hours, whoever gives it: a script, as the `session`
// argument of time() and time_close(), or the chart's symbol. That holds on a day when the
// clocks change, too. The reading of the argument was recorded on TradingView for New York
// and London (tests/fixtures/session_transition_clock); other zones follow the same form.
// The hours and the bars are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 15 * minute, day_ms = 1440 * minute;
const std::string chart_tf = "15";

struct Hours {
    const char* zone;
    int month, day;     // the date of 2026 on which the clocks change
    const char* text;
    int opens, closes;  // that date's session, in minutes from its 00:00 UTC
};

const std::vector<Hours> cases{
    // Forward, London at 01:00 UTC, New York at 07:00 UTC, Sydney at 16:00 UTC of the day before.
    {"Europe/London", 3, 29, "0130-0800", 30, 420},
    {"Europe/London", 3, 29, "0100-0800", 0, 420},
    {"America/New_York", 3, 8, "0200-0800", 360, 720},
    {"America/New_York", 3, 8, "0230-0800", 390, 720},
    {"Australia/Sydney", 10, 4, "0200-0800", -540, -180},
    // Back, London at 01:00 UTC, New York at 06:00 UTC.
    {"Europe/London", 10, 25, "2200-0200", -120, 120},
    {"America/New_York", 11, 1, "1800-0200", -60, 420},
    {"America/New_York", 11, 1, "1800-0130", -120, 390},
    // Read alike before, too.
    {"America/New_York", 11, 1, "0130-0800", 330, 780},
    {"America/New_York", 3, 8, "0930-1600", 810, 1200},
};

class Chart final : public source::PineStrategyHost {
public:
    explicit Chart(const Hours& hours) {
        set_syminfo_timezone(hours.zone);
        set_syminfo_session(hours.text);
    }
    // The close that the hours give the chart's bar at `time`, and time_close as the call with bars_back.
    Stamp closes(Stamp time) const { return chart_bar_close_ms(time); }
    Stamp closes_by_count(Stamp time) const { return pine_time_offset(time, 0, chart_tf, "", "", 0, true); }

private:
    void on_source_bar(const Bar&) override {}
};

std::string show(Stamp time) { return is_na(time) ? "na" : std::to_string(time); }

// Every bar from the day before the change to the day after it.
bool check(const Hours& hours) {
    const auto name = std::string(hours.text) + " in " + hours.zone;
    const auto date = native_calendar::native_civil_days(2026, hours.month, hours.day) * day_ms;
    std::vector<Bar> bars;
    for (auto time = date - 36 * 60 * minute; time < date + 54 * 60 * minute; time += step)
        bars.push_back({100, 101, 99, 100, 1, time});
    Chart chart(hours);
    chart.run(bars.data(), static_cast<int>(bars.size()), chart_tf, chart_tf);
    if (chart.last_run_status() || !chart.last_error().empty()) {
        std::cerr << "FAIL " << name << ": expected a run without an error, got '" << chart.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    const auto expect = [&](const char* what, Stamp time, Stamp want, Stamp got) {
        if (got == want) return;
        ok = false;
        std::cerr << "FAIL " << name << ": " << what << " on the bar of " << time << ": expected " << show(want)
                  << ", got " << show(got) << '\n';
    };
    const auto opens = date + hours.opens * minute, closes = date + hours.closes * minute;
    const struct {
        Stamp time, close;
    } edges[]{{opens - step, na<Stamp>()}, {opens, opens + step}, {closes - step, closes}, {closes, na<Stamp>()}};
    for (const auto& edge : edges) expect("time_close at an edge", edge.time, edge.close, chart.closes(edge.time));

    // The argument on a symbol that trades at every hour, in UTC.
    for (const auto& bar : bars) {
        const auto time = bar.timestamp;
        const auto opening = pine_time(time, chart_tf, hours.text, hours.zone, chart_tf, "Etc/UTC", "24x7");
        const auto close = pine_time_close(time, chart_tf, hours.text, hours.zone, chart_tf, "Etc/UTC", "24x7");
        expect("time_close", time, close, chart.closes(time));
        // expectation corrected: na -> the bar's own end on a bar outside the hours, because time_close is the
        // end of the chart's bar there, too. Recorded on TradingView for bars of 15 minutes before the open and
        // behind the close of a chart with early and late hours (tests/test_time_close_outside_the_hours.cpp).
        // These hours open on a quarter hour, so they cut none short. The argument has no bar there.
        expect("time_close with bars_back", time, is_na(close) ? time + step : close, chart.closes_by_count(time));
        expect("time(session.regular)", time, opening,
               pine_time(time, chart_tf, "regular", "", chart_tf, hours.zone, hours.text));
        expect("time_close(session.regular)", time, close,
               pine_time_close(time, chart_tf, "regular", "", chart_tf, hours.zone, hours.text));
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& hours : cases) ok &= check(hours);
    return ok ? 0 : 1;
}
