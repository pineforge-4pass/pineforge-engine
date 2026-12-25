#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Hours such as 0845-1345,1500-0500 have the night behind the day, and "both make one trading day"
// (docs/pages/native-engine.md). So a chart of days that a run joins from shorter rows has one bar for each session,
// and a longer bar holds whole sessions, each of them once. A day off that the run is told changes nothing there. Its
// date names "the trading day whose last part ends on it" (SymInfo in include/pineforge/engine.hpp). Whoever tells the
// date on which the closed session would have opened names the session in front of it, and that one stays whole, too.
// The hours with the night in front of the day are the control. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

constexpr Stamp first = on(8, 5), last = on(9, 20);  // a Monday and a Friday

// The session without rows by its weekday, and the weekday behind that one.
struct Off {
    const char* name;
    Stamp date, next;
};
constexpr Off days_off[]{
    {"Monday", on(9, 2), on(9, 3)}, {"Wednesday", on(9, 4), on(9, 5)}, {"Friday", on(9, 6), on(9, 9)}};

// By which weekday the hours have a session: the one on which its day opens with the night behind it, the one on which
// that night ends (joined by U, without named days), or the one of its day with the night in front.
enum class Named { opening, end, night_first };
struct Hours {
    const char* text;
    Named named;
    std::vector<std::pair<int, int>> day, night;  // in minutes of the date on which they open
};
const std::vector<Hours> ways{
    {"0845-1345,1500-0500", Named::opening, {{525, 825}}, {{900, 1740}}},
    {"0845-1345,1500-0500:23456", Named::opening, {{525, 825}}, {{900, 1740}}},
    {"0845-1345U1500-0500:23456", Named::opening, {{525, 825}}, {{900, 1740}}},
    {"0845-1345U1500-0500", Named::end, {{525, 825}}, {{900, 1740}}},
    {"0915-1200,1300-1630,1715-0300", Named::opening, {{555, 720}, {780, 990}}, {{1035, 1620}}},
    {"0900-1015,1030-1130,1330-1500,2100-0230", Named::opening, {{540, 615}, {630, 690}, {810, 900}}, {{1260, 1590}}},
    {"1500-0500,0845-1345:23456", Named::night_first, {{525, 825}}, {{900, 1740}}},  // the control
};

struct Chart {
    const char* timeframe;
    std::size_t sessions;  // the most that one bar holds
    bool several_days;
};
constexpr Chart charts[]{{"1D", 1, false}, {"2D", 2, true}, {"3D", 3, true}, {"1W", 5, false}, {"1M", 23, false}};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Bar> bars;  // of the chart, each finished one once

    explicit Script(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

std::int32_t number(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

bool check(const Hours& hours, const Off& off, Stamp told, const Chart& chart) {
    std::vector<Bar> rows;  // of 15 minutes, with the number of their session for a price
    std::vector<int> held;  // by session its rows, none for the day off
    Stamp before = first - 3;
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 5) continue;
        held.push_back(0);
        const auto price = static_cast<double>(held.size());
        const auto trade = [&](Stamp opens_on, const std::vector<std::pair<int, int>>& parts) {
            for (const auto& part : parts)
                for (int at = part.first; at < part.second && date != off.date; at += 15, ++held.back())
                    rows.push_back({price, price, price, price, 1, (opens_on * 1440 + at) * minute});
        };
        const Stamp opens = hours.named == Named::end ? date - 1 : date;
        if (hours.named == Named::night_first) trade(before, hours.night);  // Monday's lies on Friday's evening
        trade(opens, hours.day);
        if (hours.named != Named::night_first) trade(opens, hours.night);
        before = date;
    }

    const auto name = std::string(hours.text) + ", a " + off.name + " off, told as " + std::to_string(number(told))
        + ", a chart of " + chart.timeframe;
    Script script(hours.text);
    const bool listed = script.add_session_holiday(number(told));
    script.run(rows.data(), static_cast<int>(rows.size()), "15", chart.timeframe);
    if (!listed || script.last_run_status() || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": the run ended with '" << script.last_error() << "'\n";
        return false;
    }

    // The sessions `from` to `to`, counted from 1: how many of them trade, and their rows.
    const auto count = [&](std::size_t from, std::size_t to) {
        std::pair<std::size_t, int> found{0, 0};
        for (auto session = from; session <= to; ++session) {
            found.first += held[session - 1] > 0;
            found.second += held[session - 1];
        }
        return found;
    };
    std::size_t next = 1;  // the first session that no bar holds yet
    // On a chart of several days a period that opened before the first row "is no bar of the chart"
    // (docs/pages/streaming.md). The sessions of it are fewer than a bar holds.
    if (chart.several_days && !script.bars.empty())
        next = std::min(static_cast<std::size_t>(script.bars.front().open), chart.sessions);
    for (const Bar& bar : script.bars) {
        while (next < held.size() && !held[next - 1]) ++next;
        const auto from = static_cast<std::size_t>(bar.open), to = static_cast<std::size_t>(bar.close);
        const auto [sessions, whole] = count(from, to);
        if (from != next || sessions == 0 || sessions > chart.sessions || bar.volume != whole) {
            std::cerr << "FAIL " << name << ": expected a bar of whole sessions from number " << next
                      << " on, got one from " << from << " to " << to << " with " << bar.volume << " of their " << whole
                      << " rows\n";
            return false;
        }
        next = to + 1;
    }
    // The data can end inside the last bar, and the run doesn't show that one.
    if (count(next, held.size()).first <= chart.sessions) return true;
    std::cerr << "FAIL " << name << ": the bars end in front of session " << next << " of " << held.size() << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& hours : ways)
        for (const auto& off : days_off)
            for (const auto& chart : charts) {
                ok &= check(hours, off, off.date, chart);
                // The date on which its night ends, or on which it would have opened.
                if (hours.named == Named::opening) ok &= check(hours, off, off.next, chart);
                if (hours.named == Named::end) ok &= check(hours, off, off.date - 1, chart);
            }
    return ok ? 0 : 1;
}
