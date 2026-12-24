#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/pine_host_reads.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A run keeps what time() and time_close() say of a week or a month, or of several of them, for the later bars of the
// same period. Each of these answers has to end with its own period, also where days off lie at the turn: with a night
// ahead of the day the evening in front of them opens the next week, month, quarter and year already. So every kept
// answer is held here against the same question asked anew, for which the kept answers are laid aside. The data begin
// inside a week, a month, a quarter and a year. The chart bar of each of these is dated ahead of its first row, where
// only the hours tell until when it lasts. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens; no night: evening 0
};
constexpr Market markets[]{{"0930-1600", 0, 0, 570, 960},
                           {"1500-0500,0845-1345", 900, 1740, 525, 825},
                           {"1500-0500,0845-1345:23456", 900, 1740, 525, 825}};

// The last date of a week, of a month, and of a quarter and a year, then the first one behind it. Each scene has the
// first, the first two or all of them.
struct Scene {
    const char* name;
    std::vector<Stamp> off;
};
const std::vector<Scene> scenes{
    {"no day off", {}},
    {"the last dates of their periods off", {on(2026, 11, 13), on(2026, 11, 30), on(2026, 12, 31), on(2027, 3, 31)}},
    {"the last two dates off", {on(2026, 11, 12), on(2026, 11, 13), on(2026, 12, 30), on(2026, 12, 31), on(2027, 3, 30),
                                on(2027, 3, 31)}},
    {"the first dates of their periods off", {on(2026, 11, 16), on(2026, 12, 1), on(2027, 1, 1), on(2027, 4, 1)}},
    {"days off over the turn", {on(2026, 11, 13), on(2026, 11, 16), on(2026, 12, 31), on(2027, 1, 1), on(2027, 1, 4),
                                on(2027, 3, 31), on(2027, 4, 1), on(2027, 4, 2)}},
};

class Reader final : public source::PineStrategyHost {
public:
    std::string wrong;  // the first answer that differs
    std::size_t bars = 0;

private:
    void on_source_bar(const Bar& bar) override {
        ++bars;
        auto* const run = source::detail::timeframe_change_state(*this);
        if (!run) {
            wrong = "no run keeps answers";
            return;
        }
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        for (const char* const timeframe : {"W", "2W", "M", "3M", "12M"}) {
            const auto open = pine_time(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
            const auto close = pine_time_close(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
            const auto kept = run->window_times;
            const auto next = run->next_window_time;
            run->window_times.fill({});
            const auto asked_open = pine_time(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
            const auto asked_close = pine_time_close(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
            run->window_times = kept;
            run->next_window_time = next;
            if (!wrong.empty()) continue;
            if (open != asked_open) note(bar.timestamp, std::string("time(\"") + timeframe, open, asked_open);
            else if (close != asked_close)
                note(bar.timestamp, std::string("time_close(\"") + timeframe, close, asked_close);
        }
    }
    void note(Stamp bar, const std::string& word, Stamp kept, Stamp asked) {
        wrong = "bar of " + when(bar) + ", " + word + "\"): kept " + when(kept) + ", asked anew " + when(asked);
    }
    static std::string when(Stamp ms) {
        if (is_na(ms)) return "na";
        const auto minutes = ms / minute, of_day = minutes % 1440;
        const auto date = native_calendar::native_civil_date(minutes / 1440);
        return std::to_string(date.year) + '-' + std::to_string(date.month) + '-' + std::to_string(date.day) + ' '
            + std::to_string(of_day / 60) + ':' + (of_day % 60 < 10 ? "0" : "") + std::to_string(of_day % 60);
    }
};

bool check(const Market& market, const Scene& scene, bool told, const std::string& input, const std::string& chart) {
    const auto trades = [&](Stamp date) {
        return weekday(date) < 5 && std::find(scene.off.begin(), scene.off.end(), date) == scene.off.end();
    };
    std::vector<Bar> rows;
    const auto add = [&](Stamp at) { rows.push_back({1, 1, 1, 1, 1, at}); };
    for (auto date = on(2026, 11, 11); date <= on(2027, 4, 16); ++date) {
        if (!trades(date)) continue;
        auto before = date - 1;
        while (!trades(before)) --before;
        const auto opens =
            (market.evening ? before * 1440 + market.evening : date * 1440 + market.opens) * minute;
        if (input == "1D") {
            add(opens);
            continue;
        }
        for (int at = 0; market.evening && at < market.night_end - market.evening; at += 60) add(opens + at * minute);
        for (int at = market.opens; at < market.closes; at += 60) add((date * 1440 + at) * minute);
    }
    Reader script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    bool ready = true;
    for (const auto date : told ? scene.off : std::vector<Stamp>{}) {
        const auto civil = native_calendar::native_civil_date(date);
        const auto day = static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
        ready = ready && script.add_session_holiday(day);
    }
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), input, chart);
    const auto name = std::string("[") + market.hours + ", " + chart + " from " + input + ", " + scene.name
        + (told ? ", told] " : "] ");
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.bars < 5) {
        std::cerr << "NOT COMPARED " << name << "expected a run without an error, got " << script.bars << " bars, '"
                  << script.last_error() << "'\n";
        return false;
    }
    if (script.wrong.empty()) return true;
    std::cerr << "FAIL " << name << script.wrong << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const auto& scene : scenes)
            for (const bool told : {false, true})
                for (const char* const chart : {"1D", "1W", "1M"})
                    for (const char* const input : {"60", "1D"})
                        if (!told || !scene.off.empty()) ok &= check(market, scene, told, input, chart);
    return ok ? 0 : 1;
}
