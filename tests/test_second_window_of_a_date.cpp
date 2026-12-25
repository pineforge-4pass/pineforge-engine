#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A comma between two windows of one date begins a session and a new count of the bars of 60 and of 240
// minutes. The day goes on: time("D") and time_close("D") are those of the whole date on both sides, and
// timeframe.change("D") is true once. A chart bar that the end of a window cuts short closes there. All of it
// is recorded on TradingView, on a market whose pause lasts four minutes. Commit 75761b9a had it the same. The
// hours, dates and prices here are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int width = 15;  // of a chart bar, in minutes
constexpr const char* hours = "0700-1126,1130-1546";
struct Window {
    int opens, closes;  // in minutes from midnight
};
constexpr Window windows[]{{420, 686}, {690, 946}};

// Monday, 10 March 2031, and the day behind it, in UTC.
constexpr Stamp at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2031, 3, 10) + day) * 1440 + minutes) * minute;
}

struct Look {
    std::string flags;  // session.isfirstbar, session.islastbar, the same two with _regular, session.ismarket
    std::vector<Stamp> times;
    bool begins;  // timeframe.change("D")
};
constexpr const char* names[]{"time", "time_close", "time(\"60\")", "time_close(\"60\")", "time(\"240\")",
                              "time_close(\"240\")", "time(\"D\")", "time_close(\"D\")"};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Look> looks;

    Reader() {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &session = syminfo_.session, &chart = session_timeframe();
        Look look{{}, {bar.timestamp, chart_time_close()}, before_ && tf_change(before_, bar.timestamp, "D", zone, session)};
        for (const bool flag : {bool(session_isfirstbar_), bool(session_islastbar_), bool(session_isfirstbar_regular_),
                                bool(session_islastbar_regular_), bool(session_ismarket_)})
            look.flags += flag ? '1' : '0';
        for (const char* const timeframe : {"60", "240", "D"}) {
            look.times.push_back(pine_time(bar.timestamp, timeframe, "", "", chart, zone, session));
            look.times.push_back(pine_time_close(bar.timestamp, timeframe, "", "", chart, zone, session));
        }
        looks.push_back(std::move(look));
        before_ = bar.timestamp;
    }

    Stamp before_ = 0;
};

bool check(bool live) {
    std::vector<Bar> bars;
    std::vector<Look> want;
    std::size_t first_day = 0;
    for (const int day : {0, 1}) {
        for (const auto& window : windows)
            for (int open = window.opens; open < window.closes; open += width) {
                bars.push_back({100, 100, 100, 100, 1, at(day, open)});
                const auto end = [&](int from, int length) { return at(day, std::min(from + length, window.closes)); };
                const int hour = open - (open - window.opens) % 60, four = open - (open - window.opens) % 240;
                const bool first = open == window.opens, last = open + width >= window.closes;
                want.push_back({first ? "10101" : last ? "01011" : "00001",
                                {at(day, open), end(open, width), at(day, hour), end(hour, 60), at(day, four),
                                 end(four, 240), at(day, windows[0].opens), at(day, windows[1].closes)},
                                day && open == windows[0].opens});
            }
        if (!day) first_day = bars.size();
    }
    Reader host;
    bool ok = true;
    if (live) {
        ok = host.stream_begin(bars.data(), static_cast<int>(first_day), "15", "15");
        for (auto i = first_day; ok && i < bars.size(); ++i) ok = host.stream_push_bar(bars[i]);
        ok = ok && host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    }
    const std::string way = live ? "live" : "all bars at once";
    if (!ok || host.last_run_status() || !host.last_error().empty() || host.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << way << ": expected " << bars.size() << " bars without an error, got "
                  << host.looks.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < want.size(); ++i) {
        const auto &due = want[i], &got = host.looks[i];
        const auto say = [&](const char* what) -> std::ostream& {
            ok = false;
            return std::cerr << "FAIL " << way << ", the bar at " << due.times[0] << ", " << what << ": expected ";
        };
        if (got.flags != due.flags) say("first, last, both regular and in market") << due.flags << ", got " << got.flags << '\n';
        if (got.begins != due.begins) say("timeframe.change(\"D\")") << due.begins << ", got " << got.begins << '\n';
        for (std::size_t n = 0; n < due.times.size(); ++n)
            if (got.times[n] != due.times[n]) say(names[n]) << due.times[n] << ", got " << got.times[n] << '\n';
        if (!ok) return false;
    }
    return true;
}
}  // namespace

int main() {
    const bool batch = check(false), live = check(true);
    return batch && live ? 0 : 1;
}
