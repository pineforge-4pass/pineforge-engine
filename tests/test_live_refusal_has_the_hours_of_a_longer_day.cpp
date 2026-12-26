#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A day can trade longer than its hours say. If nobody has told a live run of finished bars so, it refuses the bar at the
// usual close, and the refusal begins with what helps on every chart: that date's own hours, as far as the run knows them,
// with <close> for the time that it doesn't know ("If the market trades longer on a single day", docs/pages/streaming.md).
//
// Each run here has a usual week for its history and a longer day behind it. The refusal has to have the hours of that day.
// With them, and the real close in place of <close>, a second run goes through and has the chart bars of a run over history
// with the same rows. Where a break inside the day or the list of all trading days says that the day goes on as usual, the
// refusal has no such hours.
//
// The rows are of 15 minutes, each with its number for a price. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int day = 1440;
constexpr Stamp monday = native_calendar::native_civil_days(2035, 2, 5);

struct Market {
    const char* hours;
    std::vector<std::pair<int, int>> parts;  // of a trading day, in minutes from its own midnight
    int monday_night;                        // the same for the first part of a Monday
};
const Market one_part{"0930-1600:23456", {{570, 960}}, 570};
const Market with_noon{"0930-1200,1300-1600:23456", {{570, 720}, {780, 960}}, 570};
const Market night_first{"1500-0500,0845-1345:23456", {{-540, 300}, {525, 825}}, -3 * day + 900};
const Market day_first{"0845-1345,1500-0500", {{-540, 300}, {525, 825}}, -3 * day + 900};
const Market by_entries{"1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2", {{-540, 300}, {525, 825}},
                        -3 * day + 900};
const Market joined{"1700-0745U0830-1315:23456", {{-420, 465}, {510, 795}}, -420};

struct Scene {
    const char* name;
    const Market& market;
    int date;           // the longer day, in days from the first Monday
    int longer;         // so many minutes
    const char* close;  // when it ends then
    bool listed;        // the list of all trading days says that this day ends as usual
    const char* hours;  // that the refusal tells, or nothing
};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;

    explicit Script(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override { security_eval_states_.clear(); }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

bool check(const Scene& scene, const char* chart) {
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << scene.name << ", " << scene.market.hours << ", chart " << chart << "]: " << what << '\n';
        return false;
    };
    std::vector<Bar> rows;
    SessionDates::Values list;
    std::size_t known = 0;
    for (int date = 0; date <= scene.date + 1; ++date) {
        if (date % 7 > 4) continue;
        if (date == scene.date) known = rows.size();
        const auto at = [&](int minutes) { return ((monday + date) * day + minutes) * minute; };
        const auto& parts = scene.market.parts;
        // A Monday's night opens where the hours have it, on a Friday or on the Sunday.
        const int moved = date % 7 ? 0 : scene.market.monday_night - parts.front().first;
        for (std::size_t part = 0; part < parts.size(); ++part) {
            const int from = parts[part].first + (part ? 0 : moved);
            int until = parts[part].second + (part || parts.size() == 1 ? 0 : moved);
            if (date == scene.date && part + 1 == parts.size()) until += scene.longer;
            for (int opens = from; opens < until; opens += 15) {
                const auto price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, 1, at(opens)});
            }
        }
        list.emplace_back(at(parts.front().first + moved), at(parts.back().second));
    }
    const auto written = [&] {
        const auto civil = native_calendar::native_civil_date(monday + scene.date);
        return static_cast<int>(civil.year) * 10000 + civil.month * 100 + civil.day;
    }();
    // Whether the live run takes all rows. Else its error says why not.
    const auto goes = [&](Script& live) {
        if (!live.stream_begin(rows.data(), static_cast<int>(known), "15", chart)) return false;
        return std::all_of(rows.begin() + static_cast<std::ptrdiff_t>(known), rows.end(),
                           [&](const Bar& row) { return live.stream_push_bar(row); }) && live.stream_end(false);
    };
    Script untold(scene.market.hours);
    if (scene.listed && !untold.set_symbol_calendar(list)) return fail("the list isn't taken");
    if (goes(untold)) return fail("the longer day isn't refused");
    const auto refusal = untold.last_error();
    const std::string advice = "session_corrections=" + std::to_string(written) + '=', hours = scene.hours;
    const auto told = refusal.find(advice);
    if (hours.empty()) return told == refusal.npos || fail("the refusal has hours, and should have none: " + refusal);
    if (told == refusal.npos || refusal.compare(told + advice.size(), hours.size() + 1, hours + '.') != 0)
        return fail("the refusal should have " + advice + hours + ", and it is: " + refusal);
    const auto prints = refusal.find("the closing auction's price as a row of its own, set closing_prints");
    if (prints == refusal.npos || prints < told) return fail("what helps against a print should come behind that: " + refusal);

    // What the user fills in: the close, and that the Monday's night was Friday's evening.
    auto own = hours;
    own.replace(own.find("<close>"), 7, scene.close);
    const std::string night = "<its night>";
    if (const auto at = own.find(night); at != own.npos) own.replace(at, night.size(), "1500F3-0500F2");
    Script finished(scene.market.hours), live(scene.market.hours);
    if (!finished.add_session_correction(written, own.c_str()) || !live.add_session_correction(written, own.c_str()))
        return fail("the hours " + own + " aren't taken");
    finished.run(rows.data(), static_cast<int>(rows.size()), "15", chart);
    if (!goes(live)) return fail("with the hours " + own + " the run stops: " + live.last_error());
    // The newest chart bar can still wait for its end.
    bool same = live.bars.size() + 1 >= finished.bars.size();
    for (std::size_t bar = 0; bar < std::min(live.bars.size(), finished.bars.size()); ++bar)
        same = same && live.bars[bar].timestamp == finished.bars[bar].timestamp
            && live.bars[bar].close == finished.bars[bar].close;
    return same || fail("with the hours " + own + " the live run has other chart bars than a run over history");
}
}  // namespace

int main() {
    constexpr int wednesday = 9, next_monday = 7;
    const std::vector<Scene> scenes{
        {"hours in one part", one_part, wednesday, 90, "1730", false, "0930-<close>"},
        {"a noon", with_noon, wednesday, 60, "1700", false, "0930-1200,1300-<close>"},
        {"a night in front of the day", night_first, wednesday, 60, "1445", false, "1500-0500,0845-<close>"},
        {"a Monday, whose night the hours don't place", night_first, next_monday, 60, "1445", false,
         "<its night>,0845-<close>"},
        {"the day in front of the night", day_first, wednesday, 60, "1445", false, "0845-<close>,1500-0500"},
        {"hours by weekday", by_entries, wednesday, 60, "1445", false, "1500F-0500,0845-<close>"},
        {"a Monday of these", by_entries, next_monday, 60, "1445", false, "1500F3-0500F2,0845-<close>"},
        {"two parts that count their bars as one", joined, wednesday, 90, "1445", false, "1700-0745U0830-<close>"},
        {"the list of all trading days has the usual close", one_part, wednesday, 90, "1730", true, ""},
    };
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const char* chart : {"60", "240"}) ok &= check(scene, chart);
    return ok ? 0 : 1;
}
