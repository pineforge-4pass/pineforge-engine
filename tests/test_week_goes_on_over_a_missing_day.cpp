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
// prices are made up. A chart of several days with such a hole is in tests/test_calendar_answers_agree.cpp.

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

bool check(const Market& market, Stamp lost, bool of_days, bool by_date, bool other_seller) {
    const double factor = other_seller ? 1.03 : 1, beside = other_seller ? 0.4 : 0;
    std::vector<Bar> chart, days, weeks, months;
    std::vector<Stamp> dates;                   // of each chart bar
    std::map<double, Stamp> last_day_of;        // whose close it is, on file and in the rows
    std::array<std::vector<Stamp>, 3> last;     // the last day of each period that the requests name
    Stamp week = 0, month = 0;
    double price = 200;
    std::uint64_t seed = 20300125;
    const auto step = [&seed] {  // from -1 to 1
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<double>(seed >> 40) / static_cast<double>(1 << 23) - 1;
    };
    for (Stamp date = data_from; date <= on(3, 29); ++date) {
        if (weekday(date) > 4) continue;
        std::vector<Bar> hours;
        const auto trade = [&](Stamp from, int count) {
            for (int hour = 0; hour < count; ++hour) {
                const double open = std::exchange(price, price + step());
                hours.push_back({open, std::max(open, price) + 0.2, std::min(open, price) - 0.2, price, 1,
                                 (from + 60 * hour - market.ahead) * minute});
            }
        };
        if (market.night) trade((date - (weekday(date) ? 1 : 3)) * 1440 + 900, 14), trade(date * 1440 + 525, 5);
        else trade(date * 1440 + 570, 7);
        Bar day = hours.front();
        for (const Bar& one : hours) day.high = std::max(day.high, one.high), day.low = std::min(day.low, one.low);
        day.close = hours.back().close;
        day.volume = static_cast<double>(hours.size());
        last_day_of[day.close] = date;
        if (date != lost) {
            if (of_days) chart.push_back(day);
            else chart.insert(chart.end(), hours.begin(), hours.end());
            dates.resize(chart.size(), date);
        }
        const auto join = [&](std::vector<Bar>& bars, bool first) {
            Bar one = day;
            for (double* const its : {&one.open, &one.high, &one.low, &one.close}) *its *= factor;
            one.close += beside;
            one.high += beside;
            one.timestamp = by_date ? date * whole_day : day.timestamp;
            if (first) return bars.push_back(one);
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
    const char* const timeframe = of_days ? "1D" : "60";
    const auto lend = [&](const char* of, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(of, bars.data(), static_cast<int>(bars.size()));
    };
    const bool taken = lend("1D", days) && lend("1W", weeks) && lend("1M", months);
    if (taken) script.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    const auto name = std::string("[") + market.name + (of_days ? ", a chart of days" : ", a chart of an hour") + " without "
        + (lost == on(1, 25) ? "Friday, 25 January" : "Thursday, 31 January") + (by_date ? ", files with dates" : ", files at the openings")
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
    for (std::size_t id = 0; id < 3; ++id) {
        for (std::size_t bar = 0; bar < chart.size(); ++bar) {
            if (dates[bar] < on(1, 14)) continue;  // each request has a period of the data before it by then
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
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const Stamp lost : {on(1, 25), on(1, 31)})
            for (const bool of_days : {false, true})
                for (const bool by_date : {false, true})
                    for (const bool other_seller : {false, true}) ok &= check(market, lost, of_days, by_date, other_seller);
    return ok ? 0 : 1;
}
