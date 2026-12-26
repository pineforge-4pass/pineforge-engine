#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The evening in front of a date has traded, and nobody has by day on that date. A holiday leaves such a night by
// itself, and so does a storm that keeps the market shut by day. Where nobody has told the run of that date, the next
// evening begins a session of its own as every evening does, also where a `U` joins each night to the day behind it:
// session.isfirstbar is true on its first bar, the night by itself ends with session.islastbar, and a new day of
// strategy.risk's limits begins. Told that the date is off, the run lets a session with a `U` go on over it. That was
// recorded on TradingView (test_risk_day_over_weekend.cpp).
//
// An entry is called on every bar, and one order may fill in each day of the limits. So one trade is called on the first
// bar of each of these days, and it opens on the bar behind. The hours and the dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp monday = native_calendar::native_civil_days(2031, 3, 3);
constexpr int last_date = 25;  // Friday, 28 March

const std::string by_weekday = "1830F-0315U1015-1430:3456|1830F3-0315F2U1015-1430:2";
const std::string named_days = "1830-0315U1015-1430:23456";
const std::string apart = "1830F-0315,1015-1430:3456|1830F3-0315F2,1015-1430:2";

struct Scene {
    std::string name, hours;
    int alone;  // the date with its night alone, counted from that Monday
    bool told;  // that it is off
};

struct Flags {
    Stamp opens;
    bool first, last;
};

struct Script final : source::PineStrategyHost {
    std::vector<Flags> seen;

private:
    void on_source_bar(const Bar& bar) override {
        if (seen.empty()) set_pine_risk_max_intraday_filled_orders(1);
        seen.push_back({bar.timestamp, bool(session_isfirstbar_), bool(session_islastbar_)});
        strategy_entry("one a day", true);
    }
};

std::string when(Stamp ms) {
    const auto minutes = ms / 60'000 - monday * 1440;
    const auto two = [](Stamp number) { return std::to_string(100 + number).substr(1); };
    return "March " + std::to_string(3 + minutes / 1440) + ' ' + two(minutes / 60 % 24) + ':' + two(minutes % 60);
}

bool check(const Scene& scene) {
    const bool joined = scene.hours != apart;
    std::vector<Bar> rows;
    std::vector<Flags> right;
    // Hourly rows of one part of a day.
    const auto part = [&](int day, int from, int until, bool first, bool last) {
        for (int at = from; at < until; at += 60) {
            const auto opens = ((monday + day) * 1440 + at) * 60'000;
            rows.push_back({100, 100, 100, 100, 1, opens});
            right.push_back({opens, first && at == from, last && until <= at + 60});
        }
    };
    for (int date = 0; date <= last_date; ++date) {
        if (date % 7 > 4) continue;
        const int evening = date % 7 ? date - 1 : date - 3, before = date % 7 ? date - 1 : date - 3;
        const bool alone = date == scene.alone, goes_on = joined && scene.told;
        part(evening, 1110, 1635, !(goes_on && before == scene.alone), !joined || (alone && !goes_on));
        if (!alone) part(date, 615, 870, !joined, true);
    }
    Script script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("Etc/UTC");
    script.set_syminfo_session(scene.hours);
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << scene.name << "]: " << what << '\n';
        return false;
    };
    if (scene.told && !script.add_session_holiday(20310303 + scene.alone)) return fail("the day off isn't taken");
    script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (script.last_run_status() || !script.last_error().empty() || script.seen.size() != rows.size())
        return fail("the run has " + std::to_string(script.seen.size()) + " bars and says '" + script.last_error() + "'");
    std::vector<Stamp> entries;  // of the trades that the first bars call
    bool ok = true;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto &got = script.seen[i], &want = right[i];
        if (want.first && i + 1 < rows.size()) entries.push_back(rows[i + 1].timestamp);
        if (got.first == want.first && got.last == want.last) continue;
        const auto words = [](const Flags& bar) {
            return std::string(bar.first ? "a first bar" : "no first bar") + (bar.last ? " and a last one" : " and no last one");
        };
        ok = fail("the bar of " + when(want.opens) + " is " + words(got) + ", not " + words(want));
    }
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto got = i < script.closed_trade_count() ? script.closed_trade(i).entry_time : 0;
        if (got == entries[i]) continue;
        return fail("trade " + std::to_string(i) + " opens at " + (got ? when(got) : "no time") + ", not at " + when(entries[i]));
    }
    return ok && (script.closed_trade_count() == entries.size()
                  || fail(std::to_string(script.closed_trade_count()) + " trades, not " + std::to_string(entries.size())));
}
}  // namespace

int main() {
    constexpr int wednesday = 9, friday = 11, second_monday = 14;
    bool ok = true;
    for (const Scene& scene : std::vector<Scene>{
             {"a Wednesday, hours by weekday", by_weekday, wednesday, false},
             {"a Friday, hours by weekday", by_weekday, friday, false},
             {"a Monday, hours by weekday", by_weekday, second_monday, false},
             {"a Wednesday, hours that name their days", named_days, wednesday, false},
             {"a Wednesday that is told as off", by_weekday, wednesday, true},
             {"a Wednesday, the night apart from the day", apart, wednesday, false},
         }) ok &= check(scene);
    return ok ? 0 : 1;
}
