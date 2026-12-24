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

// Months that a run joins from its rows, on a market with a night ahead of the day. The evening before days off counts
// for the next day that trades (test_request_day_of_two_bars.cpp, recorded on TradingView). So where March ends with
// days off, Friday's evening opens April. The rows show that, also to a run that nobody told of the days off:
// time("M") on April's bar is the bar's own time, and time_close("M") is the end of April. A bar of April must not get
// the answers of March, although the hours count its first evening for March. The chart's own timeframe written out
// asks the same as the empty text. And the last month of three ends them as it ends itself: the end of March by the
// hours lies in April's first night there, but it is still March's. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2026, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month; }

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
};
constexpr Market markets[]{{"1500-0500,0845-1345", 900, 1740, 525, 825},
                           {"1500-0500,0845-1345:23456", 900, 1740, 525, 825},
                           {"1700-0300,0900-1500", 1020, 1620, 540, 900}};

struct Scene {
    const char* name;
    std::vector<Stamp> off;
};
const std::vector<Scene> scenes{
    {"no day off", {}},
    {"March's last date off", {on(3, 31)}},
    {"March's last two dates off", {on(3, 30), on(3, 31)}},
    {"a whole week off over the end of March", {on(3, 30), on(3, 31), on(4, 1), on(4, 2), on(4, 3)}},
    {"April's first date off", {on(4, 1)}},
};

struct Read {
    Stamp bar;
    std::array<Stamp, 3> opens, closes;  // for "", "M" and "3M"
};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Read> read;

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        Read said{bar.timestamp, {}, {}};
        std::size_t at = 0;
        for (const char* const timeframe : {"", "M", "3M"}) {
            said.opens[at] = pine_time(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
            said.closes[at++] = pine_time_close(bar.timestamp, timeframe, "", "", script_tf_, zone, hours);
        }
        read.push_back(said);
    }
};

std::string when(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto minutes = ms / minute, of_day = minutes % 1440;
    const auto date = native_calendar::native_civil_date(minutes / 1440);
    return std::to_string(date.month) + '-' + std::to_string(date.day) + ' ' + std::to_string(of_day / 60) + ':'
        + (of_day % 60 < 10 ? "0" : "") + std::to_string(of_day % 60);
}

// The rows begin with March or inside it. Then March's bar is dated ahead of its first row, and only the hours tell
// until when it lasts.
bool check(const Market& market, const Scene& scene, Stamp from, const std::string& input, const std::string& chart) {
    const auto named = [](Stamp date) { return weekday(date) < 5; };  // by the hours
    const auto trades = [&](Stamp date) {
        return named(date) && std::find(scene.off.begin(), scene.off.end(), date) == scene.off.end();
    };
    const auto night = [&](Stamp date, const auto& counts) {
        do --date;
        while (!counts(date));
        return (date * 1440 + market.evening) * minute;
    };
    const auto close = [&](Stamp date) { return (date * 1440 + market.closes) * minute; };
    std::vector<Bar> rows;
    std::vector<Stamp> opens_of;  // the opening of each trading date
    Stamp april = 0;              // and of the first one in April
    for (auto date = from; date <= on(4, 30); ++date) {
        if (!trades(date)) continue;
        const auto opens = night(date, trades);
        const auto add = [&](Stamp at) { rows.push_back({1, 1, 1, 1, 1, at}); };
        add(opens);
        for (int at = 30; input != "1D" && at < market.night_end - market.evening; at += 30) add(opens + at * minute);
        for (int at = market.opens; input != "1D" && at < market.closes; at += 30) add((date * 1440 + at) * minute);
        opens_of.push_back(opens);
        if (!april && month_of(date) == 4) april = opens;
    }
    Reader script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    script.run(rows.data(), static_cast<int>(rows.size()), input, chart);
    const auto name = std::string("[") + market.hours + ", " + chart + " from " + input + ", " + scene.name
        + ", first row " + when(rows.front().timestamp) + "] ";
    const std::size_t bars = chart == "1M" ? 2 : opens_of.size();
    if (script.last_run_status() || !script.last_error().empty() || script.read.size() != bars) {
        std::cerr << "NOT COMPARED " << name << "expected " << bars << " chart bars without an error, got "
                  << script.read.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < bars; ++i) {
        const auto& said = script.read[i];
        const bool months = chart == "1M", march = months ? i == 0 : opens_of[i] < april;
        const auto same = [&](const char* word, Stamp got, Stamp want) {
            if (got == want) return;
            ok = false;
            std::cerr << "FAIL " << name << "bar of " << when(said.bar) << ", " << word << ": expected " << when(want)
                      << ", got " << when(got) << '\n';
        };
        if (months) {
            same("time(\"M\") as time(\"\")", said.opens[1], said.opens[0]);
            same("time_close(\"M\") as time_close(\"\")", said.closes[1], said.closes[0]);
            // Rows of whole days name the bar by the hours alone.
            if (input != "1D") {
                same("time", said.bar, march ? night(on(3, 1), named) : april);
                same("time(\"M\")", said.opens[1], said.bar);
            }
        }
        if (march) {
            // January begins in front of the data, so the hours open its three months.
            same("time(\"3M\")", said.opens[2], night(on(1, 1), named));
            same("time_close(\"3M\") as time_close(\"M\")", said.closes[2], said.closes[1]);
        } else {
            same("time(\"3M\") as time(\"M\")", said.opens[2], said.opens[1]);
            same("time_close(\"M\")", said.closes[1], close(on(4, 30)));
            same("time_close(\"3M\")", said.closes[2], close(on(6, 30)));
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets) {
        for (const auto& scene : scenes) {
            for (const auto from : {on(3, 2), on(3, 23)}) {
                ok &= check(market, scene, from, "30", "1M");
                ok &= check(market, scene, from, "1D", "1M");
                ok &= check(market, scene, from, "30", "1D");
            }
        }
    }
    return ok ? 0 : 1;
}
