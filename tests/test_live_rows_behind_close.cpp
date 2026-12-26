#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <vector>

// Hours can go on for a while behind a close, as 0845-1345E0845-1346 do. What trades there belongs to the last bar in
// front of that close, and a run over history joins such a row to that bar's row (tests/test_rows_behind_close.cpp).
// A live run gets the two one after the other. Where such a row has come before, in the history or live, the last row
// in front of the close waits until the hours are over, by the feed's own word: a row that lasts until then, a time
// told at their end or later, the next row, or the end of the feed. So the live run has the chart bars and the trades
// of the finished run over the same rows, and each chart bar comes as early as it can. Where none has come, nothing
// waits, whether closing prints are announced or not, and a time told in between goes by. The first ones that come all
// the same lie in no bar, the run names the first of them with its price, and from the next day on it waits.
// Single trades are one row while they come, so the last bar of the day waits for its end by itself.
// The history is a week, and the week behind it comes live. The dates and the prices are made up. The prices jump, so
// that a wrong bar shows in the trades.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp second = 1'000, minute = 60 * second, whole_day = 1440 * minute;
// Day 0 is Monday, 5 February 2035, and day 7 the Monday behind it. All times are in UTC.
constexpr Stamp monday = native_calendar::native_civil_days(2035, 2, 5) * whole_day;
constexpr Stamp at(int day, int minutes) { return monday + day * whole_day + minutes * minute; }
constexpr int live_from = 7, last_day = 11;

struct Part {
    int opens, closes;  // in minutes of the day
};
struct Play {
    std::string name;
    std::string hours = "0845-1345E0845-1346";
    std::vector<Part> parts{{525, 825}};
    std::size_t goes_on = 0;     // the part behind which the hours go on
    std::vector<int> late{825};  // the rows that open there
    int width = 1;               // of a row, in minutes
    std::string chart = "15";
    bool shown = true;           // the history has such rows, too
    bool announced = false;      // the run is told of closing prints
    bool trades = false;         // live there are two single trades in the place of each row
    std::vector<int> without{};  // the live days on which none comes
    std::vector<int> told{};     // the time that the feed tells on these days, in seconds behind the close
    std::string comes_with = "the row of 13:45:00";  // the last chart bar of a live day,
    std::string comes_without{};                     // and of one without such a row
};

struct Event {
    enum Kind { row, trade, time } kind = row;
    Bar bar{};  // a trade has its price in it, and a time the stamp alone
};
struct Rows {
    std::vector<Bar> known, all;  // of the history, and of the finished run
    std::vector<Event> live;
    std::vector<Bar> first_late;  // those behind the close of the first live day that has some
};

bool among(const std::vector<int>& days, int day) { return std::find(days.begin(), days.end(), day) != days.end(); }

Rows rows_of(const Play& play) {
    Rows rows;
    int k = 0;
    const auto add = [&](int day, int opens) {
        ++k;
        const double price = 1000.0 + (k * 7919LL + k / 7 * 131) % 997, close = price + 1;
        const Bar bar = play.trades ? Bar{price, close, price, close, 2, at(day, opens)}
                                    : Bar{price, price + 2, price - 1, close, 1.0 + k % 7, at(day, opens)};
        rows.all.push_back(bar);
        if (day < live_from) {
            rows.known.push_back(bar);
        } else if (!play.trades) {
            rows.live.push_back({Event::row, bar});
        } else {
            rows.live.push_back({Event::trade, {price, price, price, price, 1, bar.timestamp + second}});
            rows.live.push_back({Event::trade, {close, close, close, close, 1, bar.timestamp + 20 * second}});
        }
        return bar;
    };
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        const bool live = day >= live_from, none = live && among(play.without, day);
        for (std::size_t i = 0; i < play.parts.size(); ++i) {
            if (day == last_day && i > play.goes_on) break;
            for (int opens = play.parts[i].opens; opens < play.parts[i].closes; opens += play.width) add(day, opens);
            if (i != play.goes_on) continue;
            const Stamp close = at(day, play.parts[i].closes);
            const auto tell = [&](int seconds) {
                rows.live.push_back({Event::time, {0, 0, 0, 0, 0, close + seconds * second}});
            };
            if (none) for (const int seconds : play.told) tell(seconds);
            if (none || (!live && !play.shown)) continue;
            // Such a row can still come when the close itself is told.
            if (live && among(play.told, 0)) tell(0);
            const bool first = live && rows.first_late.empty();
            for (const int opens : play.late) {
                const Bar bar = add(day, opens);
                if (first) rows.first_late.push_back(bar);
            }
            if (live && play.trades) for (const int seconds : play.told) if (seconds > 20) tell(seconds);
        }
    }
    return rows;
}

std::string clock(Stamp time) {
    const auto of_day = time / second % 86'400;
    const auto two = [](Stamp n) { return (n < 10 ? "0" : "") + std::to_string(n); };
    return two(of_day / 3600) + ':' + two(of_day / 60 % 60) + ':' + two(of_day % 60);
}
std::string text(const Event& event) {
    return (event.kind == Event::row ? "the row of " : event.kind == Event::trade ? "the trade of " : "the time ")
        + clock(event.bar.timestamp);
}
std::string day_of(const Bar& bar) { return "day " + std::to_string((bar.timestamp - monday) / whole_day); }
std::string text(const Bar& bar) {
    return day_of(bar) + ", " + clock(bar.timestamp) + " (" + std::to_string(bar.open) + ' ' + std::to_string(bar.high)
        + ' ' + std::to_string(bar.low) + ' ' + std::to_string(bar.close) + ", " + std::to_string(bar.volume) + ')';
}
bool same(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high && a.low == b.low
        && a.close == b.close && a.volume == b.volume;
}

// The minutes of the entry and of the exit, both prices and the size, below zero for a short one: how many are so.
using Trades = std::map<std::tuple<Stamp, Stamp, double, double, double>, int>;
std::string first_of(const Trades& these, const Trades& without) {
    for (const auto& one : these) {
        const auto same = without.find(one.first);
        if (same != without.end() && same->second == one.second) continue;
        const auto& [entry, exit, bought, sold, size] = one.first;
        return "from " + clock(entry * minute) + " on day " + std::to_string((entry * minute - monday) / whole_day)
            + " to " + clock(exit * minute) + ", " + std::to_string(bought) + " to " + std::to_string(sold) + ", size "
            + std::to_string(size);
    }
    return "none";
}

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;               // of the chart
    std::vector<std::size_t> came_with;  // so many live inputs had come by then
    std::size_t inputs = 0;

    explicit Script(const Play& play) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(play.hours);
        if (play.announced) set_syminfo_metadata("closing_prints", 1);
    }
    void on_source_bar(const Bar& bar) override {
        bars.push_back(bar);
        came_with.push_back(inputs);
        const auto key = std::llround(bar.close);
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        strategy_entry(key % 2 ? "L" : "S", key % 2 != 0, none, none, static_cast<double>(1 + key % 5));
    }
    // The closed trades up to a time. The last bar of a finished run can close one that the live run still has open. An
    // order that single trades fill has the second of that trade, and over history the opening of its bar.
    Trades trades(Stamp before) const {
        Trades all;
        for (int i = 0; i < trade_count(); ++i) {
            const auto one = closed_trade(static_cast<std::size_t>(i));
            if (one.open_at_end || one.exit_time >= before) continue;
            ++all[{one.entry_time / minute, one.exit_time / minute, one.entry_price, one.exit_price,
                   one.is_long ? one.qty : -one.qty}];
        }
        return all;
    }
    // The first row that the run has left out of its chart: its date and time, and its price.
    std::string left_out() {
        std::string out;
        const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(this)));
        for (const auto& warning : told.items) {
            if (warning.at("code").text() != "bars_in_no_chart_bar") continue;
            const auto& args = warning.at("args");
            const auto* const price = args.find("first_close");
            out += args.at("first_day").text() + ' ' + args.at("first_time").text() + " at "
                + (price ? std::to_string(price->real()) : std::string("no price"));
        }
        return out;
    }
};

bool alike(const Play& play) {
    const auto say = [&](const std::string& what) {
        std::cerr << "FAIL " << play.name << ", chart " << play.chart << " from rows of " << play.width << ": " << what
                  << '\n';
        return false;
    };
    const auto rows = rows_of(play);
    const auto width = std::to_string(play.width);
    // Where none has come before, those of the first day come too late for their bar.
    const auto lost = play.shown || play.trades ? std::vector<Bar>{} : rows.first_late;
    std::vector<Bar> all;
    std::copy_if(rows.all.begin(), rows.all.end(), std::back_inserter(all), [&](const Bar& row) {
        return std::none_of(lost.begin(), lost.end(), [&](const Bar& one) { return same(one, row); });
    });
    Script finished(play), live(play);
    finished.run(all.data(), static_cast<int>(all.size()), width, play.chart);
    if (!finished.last_error().empty()) return say("NOT COMPARED, the finished run stops: " + finished.last_error());

    if (!live.stream_begin(rows.known.data(), static_cast<int>(rows.known.size()), width, play.chart))
        return say("the live run doesn't begin: " + live.last_error());
    std::uint64_t number = 0;
    for (const Event& event : rows.live) {
        ++live.inputs;
        const auto& bar = event.bar;
        const bool goes = event.kind == Event::row ? live.stream_push_bar(bar)
            : event.kind == Event::time ? live.stream_advance_time(bar.timestamp)
                                        : live.stream_push_tick({bar.timestamp, ++number, bar.close, bar.volume});
        if (!goes) return say("the live run stops at " + text(event) + " on " + day_of(bar) + ": " + live.last_error());
    }
    ++live.inputs;
    if (!live.stream_end(false)) return say("the live run doesn't end: " + live.last_error());

    for (std::size_t i = 0; i < std::max(finished.bars.size(), live.bars.size()); ++i) {
        const auto shown = [&](const std::vector<Bar>& bars) {
            return (i < bars.size() ? text(bars[i]) : std::string("none")) + ", of " + std::to_string(bars.size());
        };
        if (i < finished.bars.size() && i < live.bars.size() && same(finished.bars[i], live.bars[i])) continue;
        return say("chart bar " + std::to_string(i) + " finished: " + shown(finished.bars) + "; live: "
                   + shown(live.bars));
    }
    const auto before = finished.bars.back().timestamp;
    const auto backtest = finished.trades(before), made = live.trades(before);
    if (backtest.empty()) return say("NOT COMPARED, no trades");
    if (backtest != made)
        return say("other trades; the first that only the finished run has: " + first_of(backtest, made)
                   + "; only the live one: " + first_of(made, backtest));

    // With which input the last chart bar of each live day has come.
    for (int day = live_from; day <= last_day; ++day) {
        const Stamp close = at(day, play.parts[play.goes_on].closes);
        std::size_t i = live.bars.size();
        while (live.bars[--i].timestamp >= close) {}
        const auto inputs = live.came_with[i];
        const auto came = inputs > rows.live.size() ? "the end" : text(rows.live[inputs - 1]);
        const bool unknown = !lost.empty() && lost.front().timestamp >= close;  // as on the first day
        const auto want = unknown ? "the row of " + clock(close - play.width * minute)
            : among(play.without, day) ? play.comes_without : play.comes_with;
        if (came != want)
            return say("the last bar of day " + std::to_string(day) + " comes with " + came + ", not with " + want);
    }
    const auto named = live.left_out();
    const auto want = lost.empty() ? std::string() : "2035-02-12 " + clock(lost.front().timestamp).substr(0, 5) + " at "
        + std::to_string(lost.front().close);
    return named == want || say("the run names '" + named + "' as in no bar, not '" + want + "'");
}
}  // namespace

int main() {
    struct Scene {
        const char* name;
        std::function<void(Play&)> change;
    };
    const auto behind_a_night = [](Play& play) {
        play.hours = "1500-0500,0845-1345E0845-1346:23456";
        play.parts = {{525, 825}, {900, 1740}};
    };
    const auto auction = [](Play& play) {
        play.hours = "0930-1200,1300-1600E1300-1611";
        play.parts = {{570, 720}, {780, 960}};
        play.goes_on = 1;
        play.late = {960, 968, 970};
        play.comes_with = "the row of 16:10:00";
    };
    // Such a feed can leave out a day.
    const auto one_day_without = [](Play& play) {
        play.without = {9};
        play.told = {0, 30, 60};
        play.comes_without = "the time 13:46:00";
    };
    // No such row has come, and none comes. The feed tells the time in that minute.
    const auto none_ever = [](Play& play) {
        play.shown = false;
        play.without = {7, 8, 9, 10, 11};
        play.told = {0, 30, 60};
        play.comes_without = "the row of 13:44:00";
    };
    const auto first_live = [](Play& play) { play.shown = false; };
    const auto announced = [](Play& play) { play.announced = true; };
    const auto on_its_rows = [](Play& play) { play.chart = "1"; };
    const auto of_days = [](Play& play) { play.chart = "1D"; };
    const std::vector<Scene> scenes{
        {"the last minute", [](Play&) {}},
        {"the last minute", on_its_rows},
        {"the last minute", of_days},
        {"the last minute in a row of its own length", [](Play& play) { play.width = 5; }},
        {"the last minute in a row of its own length", [](Play& play) { play.width = 5, play.chart = "5"; }},
        {"the last minute in a row of its own length", [](Play& play) { play.width = 60, play.chart = "60"; }},
        {"a night in front of the day", behind_a_night},
        {"an auction of eleven minutes", auction},
        {"a day without that row", one_day_without},
        {"a day without that row", [&](Play& play) { one_day_without(play), on_its_rows(play); }},
        {"a day without that row, and no word of it", [](Play& play) {
            play.without = {9};
            play.comes_without = "the row of 08:45:00";
        }},
        {"the feed ends in that minute", [](Play& play) {
            play.without = {last_day};
            play.comes_without = "the end";
        }},
        {"none ever comes", none_ever},
        {"none ever comes", [&](Play& play) { none_ever(play), of_days(play); }},
        {"none ever comes, a night in front of the day", [&](Play& play) { none_ever(play), behind_a_night(play); }},
        {"none ever comes, though prints are announced", [&](Play& play) { none_ever(play), announced(play); }},
        {"the first one comes live", first_live},
        {"the first one comes live", [&](Play& play) { first_live(play), on_its_rows(play); }},
        {"the first one comes live, and prints are announced", [&](Play& play) { first_live(play), announced(play); }},
        {"the first auction comes live", [&](Play& play) { first_live(play), auction(play); }},
        {"single trades", [](Play& play) {
            play.trades = true;
            play.without = {9};
            play.told = {0, 30, 60};
            play.comes_with = play.comes_without = "the time 13:46:00";
        }},
    };
    std::size_t unlike = 0;
    for (const Scene& scene : scenes) {
        Play play;
        play.name = scene.name;
        scene.change(play);
        unlike += !alike(play);
    }
    std::cout << scenes.size() << " live runs beside their finished runs, " << unlike << " unlike\n";
    return unlike != 0;
}
