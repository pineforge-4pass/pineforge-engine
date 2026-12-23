#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A bar of 1440 minutes is one part of a trading day. A comma in the hours parts a day, and the
// trading of a day off, which counts for the next trading day, is a part of its own. So
// time("1440"), time_close("1440") and timeframe.change("1440") follow the part, and so do the
// bars of such a request and of such a chart. time("D") stays the opening of the whole day.
//
// Recorded on TradingView: tests/fixtures/time_tradingday_tv/tv_trades.csv has 50 requested bars
// of 1440 minutes, from 21 September to 30 October 2026, with the opening and the close of each
// and the opening of its day. The night opens at 15:00 and closes at 05:00, also in front of days
// off. The day part opens at 08:45 and closes at 13:46. Recorded, too, is a chart of 1440 minutes
// of an index future: 26 November 2026 is off with trading until 12:00, and the bar of that
// trading closes at 12:00, not with Friday. Where the run does not know these hours, the bar
// closes with the usual ones. That follows the rule and has no recording. A day with one part is
// one bar, as before. All prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, step = 15 * minute;

// An instant in UTC, in 2026.
constexpr Stamp at(int month, int day, int hhmm) {
    return (native_calendar::native_civil_days(2026, month, day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// A bar of 1440 minutes, and where its trading day opens.
struct Part {
    Stamp open, close, day;
};

struct Market {
    std::string name;
    const char *zone, *hours;
    std::vector<Part> parts;
    std::vector<std::pair<Stamp, Stamp>> all_days{};  // the list of all trading days
    std::vector<int> off{};                           // the listed days off
    int own_date = 0;                                 // a date with hours of its own
    const char* own_hours = nullptr;
    std::pair<int, int> pause{};                      // within a part, in minutes from its opening
};

// The open days of the recording. 25 and 28 September and 9, 23 and 26 October are days off.
constexpr std::pair<int, int> open_days[]{
    {9, 18},  {9, 21},  {9, 22},  {9, 23},  {9, 24},  {9, 29},  {9, 30},  {10, 1},  {10, 2},
    {10, 5},  {10, 6},  {10, 7},  {10, 8},  {10, 12}, {10, 13}, {10, 14}, {10, 15}, {10, 16},
    {10, 19}, {10, 20}, {10, 21}, {10, 22}, {10, 27}, {10, 28}, {10, 29}, {10, 30}, {11, 2}};

// The zone is eight hours ahead of UTC: 15:00 is 07:00, and 08:45 is 00:45.
Market night_and_day(bool all_days) {
    Market market{all_days ? "a night and a day part, all days listed" : "a night and a day part, days off listed",
                  "Etc/GMT-8", "1500-0500,0845-1346:23456", {}};
    constexpr auto days = std::size(open_days);
    for (std::size_t i = 1; i < days; ++i) {
        const auto evening = at(open_days[i - 1].first, open_days[i - 1].second, 700);
        const auto morning = at(open_days[i].first, open_days[i].second, 45);
        const auto close = morning + 5 * hour + minute;  // 13:46
        // The recording begins with the day part of 21 September. The chart has the night in
        // front of it, too, so that its first day is whole. The last bar is a night.
        market.parts.push_back({evening, evening + 14 * hour, evening});
        if (i + 1 < days) market.parts.push_back({morning, close, evening});
        if (all_days) market.all_days.emplace_back(evening, close);
    }
    if (!all_days) market.off = {20260925, 20260928, 20261009, 20261023, 20261026};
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
    if (own_hours) {
        market.own_date = 20261127;
        market.own_hours = "1700F2-1200F1,1700-1215";
    }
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

// What a script reads on one bar.
struct Look {
    Stamp bar, open, close, changed, day, asked_open, asked_close, chart_close;
};
constexpr std::pair<const char*, Stamp Look::*> readings[]{
    {"time(\"1440\")", &Look::open},
    {"time_close(\"1440\")", &Look::close},
    {"timeframe.change(\"1440\")", &Look::changed},
    {"time(\"D\")", &Look::day},
    {"the opening of the requested bar", &Look::asked_open},
    {"the close of the requested bar", &Look::asked_close},
    {"time_close of a chart of 1440 minutes", &Look::chart_close}};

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
        looks.push_back({t, pine_time(t, "1440", "", "", chart, zone, hours),
                         pine_time_close(t, "1440", "", "", chart, zone, hours), changed,
                         pine_time(t, "D", "", "", chart, zone, hours), asked_open_, asked_close_, time_close()});
    }
};

bool check(const Market& market, const std::string& chart) {
    const bool whole = chart == "1440";  // one chart bar for each part
    std::vector<Bar> bars;
    std::vector<std::size_t> part_of;
    for (std::size_t i = 0; i < market.parts.size(); ++i) {
        const auto& part = market.parts[i];
        for (auto t = part.open; t < (whole ? part.open + 1 : part.close); t += step) {
            const auto into = (t - part.open) / minute;
            if (market.pause.first <= into && into < market.pause.second) continue;
            const double price = 100 + static_cast<double>(bars.size() % 50);
            bars.push_back({price, price, price, price, 1, t});
            part_of.push_back(i);
        }
    }

    Reader host(market);
    bool ready = market.all_days.empty() || host.set_symbol_calendar(market.all_days);
    for (const int date : market.off) ready = ready && host.add_session_holiday(date);
    if (market.own_hours) ready = ready && host.add_session_correction(market.own_date, market.own_hours);
    if (ready) host.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    const auto name = market.name + ", a chart of " + chart + " minutes";
    if (!ready || host.last_run_status() || !host.last_error().empty() || host.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << host.looks.size() << " and '" << host.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (const auto& [what, reading] : readings) {
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto& part = market.parts[part_of[i]];
            const auto& got = host.looks[i];
            const Stamp changed = i > 0 && part_of[i] != part_of[i - 1];
            // The chart of 1440 minutes shows its own bars, the shorter one those that it requests.
            const Look want{bars[i].timestamp, part.open, part.close, changed, part.day,
                            whole ? got.asked_open : part.open, whole ? got.asked_close : part.close,
                            whole ? part.close : got.chart_close};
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
        night_and_day(true), night_and_day(false), day_off_that_trades(true), day_off_that_trades(false),
        // The control: 09:30 to 16:00 in New York is 14:30 to 21:00 UTC. 19:00 to 13:20 in
        // Chicago is 01:00 to 19:20, and the pause from 07:45 to 08:30 begins after 12:45 hours.
        one_part("stock hours", "America/New_York", "0930-1600", at(1, 6, 1430), at(1, 6, 2100)),
        one_part("around the clock", "UTC", "24x7", at(1, 6, 0), at(1, 7, 0)),
        one_part("a night and a day joined by U", "America/Chicago", "1900-0745U0830-1320",
                 at(1, 6, 100), at(1, 6, 1920), {765, 810})};
    bool ok = true;
    for (const auto& market : markets)
        for (const char* chart : {"15", "1440"}) ok &= check(market, chart);
    return ok ? 0 : 1;
}
