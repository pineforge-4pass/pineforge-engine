#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <utility>
#include <vector>

// A chart can lack all rows of a day on which a week or a month ends, and the exchange's own files have that day.
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md). The
// next row comes behind the end of the week then, but the week has gone on with the missing day, so the bar in front of
// the hole still sees the one before. The bar behind the hole sees it.
//
// On a chart of an hour and on one of days, on hours with a night in front of the day and without one, with files that
// are stamped at the openings and with dates, and with the prices of another seller. The hours, the dates and the
// prices are made up. A chart of several days with such a hole is in tests/test_calendar_answers_agree.cpp. Here one of
// two days each lacks the bar in front of a Monday off, and the run is told of that day.
//
// A file can also give each day the date in front, as the midnights of a place east of Greenwich have in UTC. Monday's
// bar has a Sunday's date then and Tuesday's the Monday's. Where Monday's night trades on the Friday, Tuesday's bar
// lies between the rows of the two. No day is missing there, and a month that ends on a Monday is over with it.
//
// Nor is one missing beside a day off that nobody has told, for the file has none either. The evening in front of it
// opens the day behind it, and on a chart that gives each day its date this bar on file lies between the two rows. A
// Saturday can trade in front of a Monday off, and the Tuesday opens on the Saturday's evening. By the hours that is
// the Monday's, so the Tuesday's own bar on file lies behind the date of its row.

namespace {
using namespace pineforge;
namespace nc = native_calendar;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp on(int month, int day) { return nc::native_civil_days(2030, month, day); }
constexpr Stamp data_from = nc::native_civil_days(2029, 12, 3);  // a Monday, with which its month begins to trade
constexpr int weekday(Stamp date) { return static_cast<int>(((date + 3) % 7 + 7) % 7); }  // Monday is 0

struct Market {
    const char *name, *zone, *hours, *type;
    int ahead;   // of UTC, in minutes
    bool night;  // from 15:00 of the evening before, a Monday's on the Friday, to 5:00
};
constexpr Market markets[]{{"a share", "Etc/GMT+5", "0930-1600:23456", "stock", -300, false},
                           {"a night ahead of the day", "Etc/GMT-8", "1500-0500,0845-1345:23456", "futures", 480, true}};
constexpr const char* asked[]{"1W", "2W", "1M"};
enum class Stamps { openings, dates, dates_in_front, closes };
constexpr const char* files_with[]{"files at the openings", "files with dates", "files with the dates in front",
                                   "files at the closes"};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 3>> looks;  // the close of each request on each chart bar

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < 3; ++id) register_security_eval(id, asked[id], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back(now_); }

    std::array<double, 3> now_{};
};

// Without a lost day only the months are asked. They end on a Monday once, the 30th of September. The lost day can be
// `off`: then nobody trades on it, the chart has the date of each day, and weeks and months are asked. A chart of
// `pairs` of days lacks that of the lost Thursday and its Friday, and the Monday behind them is off. There the bar in
// front of the hole is asked for its week.
bool check(const Market& market, Stamp lost, bool of_days, Stamps stamps, bool other_seller, bool off = false,
           bool pairs = false) {
    const Stamp told = pairs ? lost + 4 : 0;
    const double factor = other_seller ? 1.03 : 1, beside = other_seller ? 0.4 : 0;
    std::vector<Bar> chart, days, weeks, months;
    std::vector<Stamp> dates;                   // of each chart bar
    std::map<double, Stamp> last_day_of;        // whose close it is, on file and in the rows
    std::array<std::vector<Stamp>, 3> last;     // the last day of each period that the requests name
    Stamp week = 0, month = 0, in_front = data_from - 3;  // the last trading day
    double price = 200;
    bool second = false;  // of a pair
    std::uint64_t seed = 20300125;
    const auto step = [&seed] {  // from -1 to 1
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<double>(seed >> 40) / static_cast<double>(1 << 23) - 1;
    };
    for (Stamp date = data_from; date <= (lost ? on(3, 29) : on(11, 29)); ++date) {
        if (weekday(date) > 4 || (off && date == lost) || date == told) continue;
        std::vector<Bar> hours;
        const auto trade = [&](Stamp from, int count) {
            for (int hour = 0; hour < count; ++hour) {
                const double open = std::exchange(price, price + step());
                hours.push_back({open, std::max(open, price) + 0.2, std::min(open, price) - 0.2, price, 1,
                                 (from + 60 * hour - market.ahead) * minute});
            }
        };
        if (market.night) trade(std::exchange(in_front, date) * 1440 + 900, 14), trade(date * 1440 + 525, 5);
        else trade(date * 1440 + 570, 7);
        Bar day = hours.front();
        for (const Bar& one : hours) day.high = std::max(day.high, one.high), day.low = std::min(day.low, one.low);
        day.close = hours.back().close;
        day.volume = static_cast<double>(hours.size());
        last_day_of[day.close] = date;
        const bool joins = pairs && std::exchange(second, !second);
        if (joins && date != lost + 1) {
            Bar& pair = chart.back();
            pair.high = std::max(pair.high, day.high);
            pair.low = std::min(pair.low, day.low);
            pair.close = day.close;
            pair.volume += day.volume;
            dates.back() = date;
        } else if (date != lost && !joins) {
            if (of_days) chart.push_back(day);
            else chart.insert(chart.end(), hours.begin(), hours.end());
            if (off) chart.back().timestamp = date * whole_day;
            dates.resize(chart.size(), date);
        }
        const auto join = [&](std::vector<Bar>& bars, bool first) {
            Bar one = day;
            for (double* const its : {&one.open, &one.high, &one.low, &one.close}) *its *= factor;
            one.close += beside;
            one.high += beside;
            one.timestamp = stamps == Stamps::openings ? day.timestamp
                : stamps == Stamps::closes ? (date * 1440 + (market.night ? 825 : 960) - market.ahead) * minute
                : (stamps == Stamps::dates ? date : date - 1) * whole_day;
            if (first) return bars.push_back(one);
            if (stamps == Stamps::closes) bars.back().timestamp = one.timestamp;
            bars.back().high = std::max(bars.back().high, one.high);
            bars.back().low = std::min(bars.back().low, one.low);
            bars.back().close = one.close;
            bars.back().volume += one.volume;
        };
        join(days, true);
        last_day_of[days.back().close] = date;
        const Stamp its_week = date - weekday(date), its_month = nc::native_civil_date(date).month;
        join(weeks, week != its_week);
        join(months, month != its_month);
        if (week != its_week) last[0].push_back(date);
        if (month != its_month) last[2].push_back(date);
        week = its_week, month = its_month;
        last[0].back() = last[2].back() = date;
    }
    // Pairs of weeks count anew from the year's first Monday, the 7th of January. The week of the 31st of December is the
    // old year's last one, its 53rd, and ends alone.
    for (const Stamp day : last[0]) {
        const Stamp monday = day - weekday(day);
        if (monday < on(1, 7) ? monday == on(1, 7) - 7 : (monday - on(1, 7)) / 7 % 2) last[1].push_back(day);
    }

    Script script;
    script.set_syminfo_type(market.type);
    script.set_syminfo_timezone(market.zone);
    script.set_syminfo_session(market.hours);
    const char* const timeframe = pairs ? "2D" : of_days ? "1D" : "60";
    const auto lend = [&](const char* of, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(of, bars.data(), static_cast<int>(bars.size()));
    };
    const auto monday = nc::native_civil_date(told);
    const bool taken = lend("1D", days) && lend("1W", weeks) && lend("1M", months)
        && (!told || script.add_session_holiday(static_cast<std::int32_t>(monday.year * 10000 + monday.month * 100
                                                                          + monday.day)));
    if (taken) script.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    const auto name = std::string("[") + market.name
        + (pairs ? ", a chart of two days" : of_days ? ", a chart of days" : ", a chart of an hour")
        + (!lost ? "" : pairs ? " without 24 and 25 January, Monday off"
                      : lost == on(1, 25) ? " without Friday, 25 January" : " without Thursday, 31 January")
        + (off ? ", a day off, " : ", ") + files_with[static_cast<std::size_t>(stamps)]
        + (other_seller ? ", another seller] " : "] ");
    if (!taken || !script.last_error().empty() || script.looks.size() != chart.size()) {
        std::cerr << "NOT COMPARED " << name << script.last_error() << '\n';
        return false;
    }
    const auto said = [](Stamp date) {
        const auto civil = nc::native_civil_date(date);
        return date ? std::to_string(civil.month) + '/' + std::to_string(civil.day) : std::string("none");
    };
    bool ok = true;
    for (std::size_t id = lost ? 0 : 2; id < (pairs ? 1 : 3); id += off ? 2 : 1) {
        for (std::size_t bar = 0; bar < chart.size(); ++bar) {
            if (dates[bar] < on(1, 14)) continue;  // each request has a period of the data before it by then
            if (pairs && dates[bar] != lost - 1) continue;
            const bool ends = bar + 1 == chart.size() || dates[bar + 1] != dates[bar];
            Stamp right = 0;
            for (const Stamp day : last[id])
                if (day < dates[bar] || (ends && day == dates[bar])) right = day;
            const auto close = script.looks[bar][id];
            const auto its = last_day_of.find(close);
            const Stamp got = its == last_day_of.end() ? 0 : its->second;
            if (got == right && (its != last_day_of.end() || close == 0)) continue;
            std::cerr << "FAIL " << name << asked[id] << " on a bar of " << said(dates[bar]) << ": expected the one that ends on "
                      << said(right) << ", got " << (close ? said(got) : "nothing") << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// A chart of days at their openings, on hours round the clock. A Saturday trades, nobody has said so, and the Monday
// behind it is off. The k-th day trades at k.
bool behind_a_saturday(Stamps stamps, bool told) {
    constexpr Stamp saturday = on(2, 2), monday = on(2, 4);
    const auto week_of = [](Stamp date) { return date - weekday(date); };
    std::vector<Bar> chart;
    std::array<std::vector<Bar>, 2> files;  // days and weeks
    std::vector<Stamp> dates;
    for (Stamp date = on(1, 7); date <= on(3, 1); ++date) {
        if ((weekday(date) > 4 && date != saturday) || date == monday) continue;
        const Stamp opens = ((date == monday + 1 ? saturday : date - 1) * 1440 + 19 * 60) * minute;
        const auto price = static_cast<double>(chart.size() + 1);
        const Bar day{price, price, price, price, 1, opens};
        for (auto& file : files) {
            if (&file == &files[0] || dates.empty() || week_of(dates.back()) != week_of(date)) file.push_back(day);
            if (file.back().open == price && stamps == Stamps::dates) file.back().timestamp = date * whole_day;
            file.back().high = file.back().close = price;
        }
        chart.push_back(day);
        dates.push_back(date);
    }
    Script script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("Etc/UTC");
    script.set_syminfo_session("1900-1850:23456");
    bool taken = !told || script.add_session_holiday(20300204);
    for (std::size_t unit = 0; unit < files.size(); ++unit)
        taken = taken && script.set_native_security_feed(unit ? "1W" : "1D", files[unit].data(),
                                                         static_cast<int>(files[unit].size()));
    if (taken) script.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    const auto name = std::string("[a Saturday that trades, Monday off") + (told ? " and told, " : ", ")
        + files_with[static_cast<std::size_t>(stamps)] + "] ";
    if (!taken || !script.last_error().empty() || script.looks.size() != chart.size()) {
        std::cerr << "NOT COMPARED " << name << script.last_error() << '\n';
        return false;
    }
    double over = 0;
    for (std::size_t bar = 0; bar + 1 < chart.size(); ++bar) {
        if (week_of(dates[bar]) != week_of(dates[bar + 1])) over = chart[bar].close;
        // The Saturday's own bar isn't asked. Its week comes with the next one, and no missing day does that.
        if (dates[bar] == saturday || script.looks[bar][0] == over) continue;
        std::cerr << "FAIL " << name << "1W on bar " << bar + 1 << ": expected the week that ends with bar " << over
                  << ", got " << script.looks[bar][0] << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Stamps stamps : {Stamps::openings, Stamps::dates})
        for (const bool told : {false, true}) ok &= behind_a_saturday(stamps, told);
    for (const auto& market : markets)
        for (const Stamp lost : {on(1, 25), on(1, 31)})
            for (const bool of_days : {false, true})
                for (const Stamps stamps : {Stamps::openings, Stamps::dates}) {
                    for (const bool other : {false, true}) ok &= check(market, lost, of_days, stamps, other);
                    if (of_days) ok &= check(market, lost, true, stamps, false, true);
                }
    ok &= check(markets[1], 0, true, Stamps::dates_in_front, false);
    ok &= check(markets[0], on(1, 24), true, Stamps::closes, false, false, true);
    for (const bool other : {false, true}) ok &= check(markets[1], on(1, 24), true, Stamps::dates, other, false, true);
    return ok ? 0 : 1;
}
