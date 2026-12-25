#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A bar of 1440 minutes is one part of a trading day. A comma in the hours parts a day, and the
// trading of a day off, which counts for the next trading day, is a part of its own. So
// time("1440"), time_close("1440") and timeframe.change("1440") follow the part, and so do the
// bars of such a request and of such a chart. time("D") stays the opening of the whole day.
// `bars_back` and `timeframe_bars_back` step from part to part, and time("D") from day to day, also
// on a chart of 1440 minutes.
//
// The rows are as on TradingView. There each requested bar of 1440 minutes has such an opening
// and such a close, and its day opens with the night.
// The night opens at 15:00 and closes at 05:00, also in front of days
// off. The day part opens at 08:45 and closes at 13:46. So it is on each bar of a chart of 15
// minutes, too: "1440" one and two bars back, the next one, and the one that
// holds the chart bar 60 bars back. With hours of 0845-1345E0845-1346 the day closes at 13:45 there,
// and the last bar of 15 minutes and that of 1440 minutes both close at 13:46.
//
// Recorded, too, is a chart of 1440 minutes of an index future: 26 November 2026 is off with trading
// until 12:00, and the bar of that trading closes at 12:00, not with Friday. Where the run does not
// know these hours, the bar closes with the usual ones. That follows the rule and has no recording.
// A day with one part is one bar, as before. All prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, step = 15 * minute;

// An instant in UTC, in 2026.
constexpr Stamp at(int month, int day, int hhmm) {
    return (native_calendar::native_civil_days(2026, month, day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// A bar of 1440 minutes, and where its trading day opens. Its last trade can come before the close.
struct Part {
    Stamp open, close, day, trades_until = 0;
};

struct Market {
    std::string name;
    const char *zone, *hours;
    std::vector<Part> parts;
    std::vector<std::pair<Stamp, Stamp>> all_days{};    // the list of all trading days
    std::vector<int> off{};                             // the listed days off
    std::vector<std::pair<int, const char*>> own{};     // the dates with hours of their own
    std::pair<int, int> pause{};                        // within a part, in minutes from its opening
    std::optional<Part> before{}, behind{};             // the parts around those that have bars
    bool every_way = false;  // also with a chart that is joined from quarters, and live
};

// The open days of the recording. 25 and 28 September and 9, 23 and 26 October are days off.
constexpr std::pair<int, int> open_days[]{
    {9, 18},  {9, 21},  {9, 22},  {9, 23},  {9, 24},  {9, 29},  {9, 30},  {10, 1},  {10, 2},
    {10, 5},  {10, 6},  {10, 7},  {10, 8},  {10, 12}, {10, 13}, {10, 14}, {10, 15}, {10, 16},
    {10, 19}, {10, 20}, {10, 21}, {10, 22}, {10, 27}, {10, 28}, {10, 29}, {10, 30}, {11, 2}};
// A live run begins with the day part of this one.
constexpr Stamp live_from = at(10, 28, 45);

// The zone is eight hours ahead of UTC: 15:00 is 07:00, and 08:45 is 00:45. The minute from 13:45
// on belongs to the hours, or goes on behind them as TradingView has it.
Market night_and_day(bool all_days, bool goes_on) {
    const char* listed = all_days ? "all days listed" : goes_on ? "days off and own hours listed" : "days off listed";
    Market market{std::string("a night and a day part, ") + listed + (goes_on ? ", a minute behind the close" : ""),
                  "Etc/GMT-8", goes_on ? "1500-0500,0845-1345E0845-1346:23456" : "1500-0500,0845-1346:23456", {}};
    const auto day_part = [&](Stamp morning, Stamp evening) {
        const auto close = morning + 5 * hour + minute;  // 13:46
        return Part{morning, close, evening, goes_on ? close - minute : close};
    };
    constexpr auto days = std::size(open_days);
    for (std::size_t i = 1; i < days; ++i) {
        const auto evening = at(open_days[i - 1].first, open_days[i - 1].second, 700);
        const auto part = day_part(at(open_days[i].first, open_days[i].second, 45), evening);
        // The recording begins with the day part of 21 September. The chart has the night in
        // front of it, too, so that its first day is whole. The last bar is a night.
        market.parts.push_back({evening, evening + 14 * hour, evening});
        if (i + 1 < days) market.parts.push_back(part);
        else market.behind = part;
        if (all_days) market.all_days.emplace_back(evening, part.trades_until);
    }
    market.before = day_part(at(9, 18, 45), at(9, 17, 700));
    if (!all_days) market.off = {20260925, 20260928, 20261009, 20261023, 20261026};
    // The night in front of the days off counts for the day behind them.
    if (!all_days && goes_on)
        market.own = {{20260929, "1500F5-0500F4,0845-1345E0845-1346"},
                      {20261012, "1500F4-0500F3,0845-1345E0845-1346"},
                      {20261027, "1500F5-0500F4,0845-1345E0845-1346"}};
    market.every_way = goes_on;
    return market;
}

// 17:00 is 23:00 UTC. Thursday, 26 November, is off. Its trading opens on Wednesday evening and
// counts for Friday, which ends at 12:15 by its own hours.
Market day_off_that_trades(bool own_hours) {
    const auto wednesday = at(11, 25, 2300);
    Market market{own_hours ? "a day off that trades until 12:00" : "a day off that trades, without its hours",
                  "America/Chicago", "1700-1600",
                  {{at(11, 24, 2300), at(11, 25, 2200), at(11, 24, 2300)},
                   {wednesday, at(11, 26, own_hours ? 1800 : 2200), wednesday},
                   {at(11, 26, 2300), at(11, 27, own_hours ? 1815 : 2200), wednesday},
                   {at(11, 29, 2300), at(11, 30, 2200), at(11, 29, 2300)}}};
    market.off = {20261126};
    if (own_hours) market.own = {{20261127, "1700F2-1200F1,1700-1215"}};
    return market;
}

// Two days with one part each: from `open` to `close`, and the same a day later.
Market one_part(const char* name, const char* zone, const char* hours, Stamp open, Stamp close,
                std::pair<int, int> pause = {}) {
    const auto day = 24 * hour;
    Market market{name, zone, hours, {{open, close, open}, {open + day, close + day, open + day}}};
    market.pause = pause;
    return market;
}

// A Monday that opens on Saturday at 10:00 has three parts. Its own one opens at 07:00 and goes on behind 10:00. The
// Friday is the 9th.
Market monday_from_saturday() {
    const auto friday = at(1, 9, 700), saturday = at(1, 10, 1000), tuesday = at(1, 13, 700);
    return {"a Monday from Saturday on", "UTC", "0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2",
            {{friday, at(1, 9, 2200), friday},
             {saturday, at(1, 10, 1800), saturday},
             {at(1, 11, 1000), at(1, 11, 1800), saturday},
             {at(1, 12, 700), at(1, 12, 2200), saturday},
             {tuesday, at(1, 13, 2200), tuesday}}};
}

// Two days whose parts follow each other without a break: only the comma ends the first one.
Market parts_that_touch() {
    Market market{"two parts that touch", "UTC", "0900-1200,1200-1500", {}};
    for (const int date : {6, 7}) {
        const auto open = at(1, date, 900), noon = at(1, date, 1200);
        market.parts.push_back({open, noon, open});
        market.parts.push_back({noon, at(1, date, 1500), open});
    }
    return market;
}

// What a script reads on one bar.
struct Look {
    Stamp bar, open, close, changed, day, asked_open, asked_close, chart_close;
    Stamp back, back_close, back_two, next, far, far_close, day_back;
};
constexpr std::pair<const char*, Stamp Look::*> readings[]{
    {"time(\"1440\")", &Look::open},
    {"time_close(\"1440\")", &Look::close},
    {"timeframe.change(\"1440\")", &Look::changed},
    {"time(\"D\")", &Look::day},
    {"the opening of the requested bar", &Look::asked_open},
    {"the close of the requested bar", &Look::asked_close},
    {"time_close of a chart of 1440 minutes", &Look::chart_close},
    {"time(\"1440\") one bar back", &Look::back},
    {"time_close(\"1440\") one bar back", &Look::back_close},
    {"time(\"1440\") two bars back", &Look::back_two},
    {"time(\"1440\") one bar on", &Look::next},
    {"time(\"1440\") some chart bars back", &Look::far},
    {"time_close(\"1440\") some chart bars back", &Look::far_close},
    {"time(\"D\") one bar back", &Look::day_back}};

// How many chart bars back it asks: 60 of 15 minutes, as recorded.
int far_back(const std::string& chart) { return chart == "1440" ? 3 : 60; }

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Look> looks;
    std::vector<std::pair<Stamp, Stamp>> requested;  // the bars that a request without lookahead gives

    explicit Reader(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
    }

private:
    Stamp asked_open_ = 0, asked_close_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1440", input_tf_, false, false);
        register_security_eval(1, "1440", input_tf_, true, false);  // with lookahead, as recorded
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (site == 1) {
            asked_open_ = bar.timestamp;
            asked_close_ = time_close();
        } else if (complete) {
            requested.emplace_back(bar.timestamp, time_close());
        }
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        const auto t = bar.timestamp;
        const bool changed = !looks.empty() && tf_change(looks.back().bar, t, "1440", zone, hours);
        const auto stepped = [&](const char* timeframe, int bars, int periods, bool close) {
            return pine_time_offset(t, bars, timeframe, "", "", periods, close);
        };
        const int far = far_back(chart);
        looks.push_back({t, pine_time(t, "1440", "", "", chart, zone, hours),
                         pine_time_close(t, "1440", "", "", chart, zone, hours), changed,
                         pine_time(t, "D", "", "", chart, zone, hours), asked_open_, asked_close_, time_close(),
                         stepped("1440", 0, 1, false), stepped("1440", 0, 1, true), stepped("1440", 0, 2, false),
                         stepped("1440", 0, -1, false), stepped("1440", far, 0, false),
                         stepped("1440", far, 0, true), stepped("D", 0, 1, false)});
    }
};

bool check(const Market& market, const std::string& input, const std::string& chart, bool live) {
    const bool whole = chart == "1440";  // one chart bar for each part
    std::vector<Bar> bars;
    std::vector<std::pair<Stamp, std::size_t>> chart_bars;  // the opening of each one, and its part
    std::size_t known = 0;                                  // the rows with which a live run begins
    for (std::size_t i = 0; i < market.parts.size(); ++i) {
        const auto& part = market.parts[i];
        if (part.open == live_from) known = bars.size();
        const auto end = input == "1440" ? part.open + 1 : part.trades_until ? part.trades_until : part.close;
        for (auto t = part.open; t < end; t += step) {
            const auto into = (t - part.open) / minute;
            if (market.pause.first <= into && into < market.pause.second) continue;
            const double price = 100 + static_cast<double>(bars.size() % 50);
            bars.push_back({price, price, price, price, 1, t});
            if (!whole || t == part.open) chart_bars.emplace_back(t, i);
        }
    }

    Reader host(market);
    bool ready = market.all_days.empty() || host.set_symbol_calendar(market.all_days);
    for (const int date : market.off) ready = ready && host.add_session_holiday(date);
    for (const auto& [date, hours] : market.own) ready = ready && host.add_session_correction(date, hours);
    if (live) {
        ready = ready && host.stream_begin(bars.data(), static_cast<int>(known), input, chart);
        for (auto i = known; ready && i < bars.size(); ++i) ready = host.stream_push_bar(bars[i]);
        ready = ready && host.stream_end(false);
    } else if (ready) {
        host.run(bars.data(), static_cast<int>(bars.size()), input, chart);
        ready = !host.last_run_status();
    }
    const auto name = market.name + ", a chart of " + chart + " minutes" + (input == chart ? "" : " from quarters")
        + (live ? ", live" : "");
    if (!ready || !host.last_error().empty() || host.looks.size() != chart_bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << chart_bars.size() << " bars without an error, got "
                  << host.looks.size() << " and '" << host.last_error() << "'\n";
        return false;
    }

    // The part that lies so many behind the one at `index`, or in front of it, where the test names it.
    const auto part_at = [&](std::size_t index, std::ptrdiff_t steps) -> const Part* {
        const auto place = static_cast<std::ptrdiff_t>(index) + steps;
        const auto count = static_cast<std::ptrdiff_t>(market.parts.size());
        if (place == -1 && market.before) return &*market.before;
        if (place == count && market.behind) return &*market.behind;
        return 0 <= place && place < count ? &market.parts[static_cast<std::size_t>(place)] : nullptr;
    };
    const auto day_before = [&](std::size_t index) {
        std::ptrdiff_t steps = -1;
        const Part* part = part_at(index, steps);
        while (part && part->day == market.parts[index].day) part = part_at(index, --steps);
        return part;
    };
    const auto far = static_cast<std::size_t>(far_back(chart));
    bool ok = true;
    for (const auto& [what, reading] : readings) {
        for (std::size_t i = 0; i < chart_bars.size(); ++i) {
            const auto [opens, index] = chart_bars[i];
            const auto& part = market.parts[index];
            const auto& got = host.looks[i];
            // What the test doesn't name is as it comes.
            Look want = got;
            want.bar = opens;
            want.open = part.open;
            want.close = part.close;
            want.changed = i > 0 && index != chart_bars[i - 1].second;
            want.day = part.day;
            // The chart of 1440 minutes shows its own bars, the shorter one those that it requests.
            (whole ? want.chart_close : want.asked_close) = part.close;
            if (!whole) want.asked_open = part.open;
            if (const auto* back = part_at(index, -1)) {
                want.back = back->open;
                want.back_close = back->close;
            }
            if (const auto* back = part_at(index, -2)) want.back_two = back->open;
            if (const auto* next = part_at(index, 1)) want.next = next->open;
            // There is nothing before the first bar of the chart.
            want.far = i < far ? na<Stamp>() : market.parts[chart_bars[i - far].second].open;
            want.far_close = i < far ? na<Stamp>() : market.parts[chart_bars[i - far].second].close;
            if (const auto* back = day_before(index)) want.day_back = back->day;
            if (got.*reading == want.*reading) continue;
            std::cerr << "FAIL " << name << ", " << what << " on the bar at " << want.bar << ": expected "
                      << want.*reading << ", got " << got.*reading << '\n';
            ok = false;
            break;
        }
    }
    // Without lookahead the request gives one bar for each part. The last one can still be open.
    std::vector<std::pair<Stamp, Stamp>> want;
    for (const auto& part : market.parts) want.emplace_back(part.open, part.close);
    if (host.requested.size() < want.size()) want.pop_back();
    if (!whole && host.requested != want) {
        std::size_t same = 0;
        while (same < want.size() && same < host.requested.size() && host.requested[same] == want[same]) ++same;
        std::cerr << "FAIL " << name << ", requested without lookahead: expected " << want.size()
                  << " bars, got " << host.requested.size() << ", the first " << same << " are right\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    const Market markets[]{
        night_and_day(true, false), night_and_day(false, false), night_and_day(true, true), night_and_day(false, true),
        day_off_that_trades(true), day_off_that_trades(false), monday_from_saturday(), parts_that_touch(),
        // The control: 09:30 to 16:00 in New York is 14:30 to 21:00 UTC. 19:00 to 13:20 in
        // Chicago is 01:00 to 19:20, and the pause from 07:45 to 08:30 begins after 12:45 hours.
        one_part("stock hours", "America/New_York", "0930-1600", at(1, 6, 1430), at(1, 6, 2100)),
        one_part("around the clock", "UTC", "24x7", at(1, 6, 0), at(1, 7, 0)),
        one_part("a night and a day joined by U", "America/Chicago", "1900-0745U0830-1320",
                 at(1, 6, 100), at(1, 6, 1920), {765, 810})};
    bool ok = true;
    for (const auto& market : markets) {
        for (const char* chart : {"15", "1440"}) {
            ok &= check(market, chart, chart, false);
            if (market.every_way) ok &= check(market, chart, chart, true);
        }
        if (market.every_way) ok &= check(market, "15", "1440", false);
    }
    return ok ? 0 : 1;
}
