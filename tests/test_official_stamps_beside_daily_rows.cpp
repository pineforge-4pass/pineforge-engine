#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// The exchange's own bars of days, weeks or months (strategy_set_native_security_feed) can have other
// stamps than the daily bars that a chart is run from: midnight in the one file and the opening of the
// session in the other, or a time on the evening before. Such a bar belongs to its date all the same,
// "whatever stamp it carries", and a week or a month to its first one (docs/pages/mtf.md). So a request
// for a day, a week or a month shows its official close beside each of these files: with lookahead from
// the first chart bar of the period on, else from the last one on. That goes for the first day of the
// chart, too, for a chart of weeks, and with a list of all trading days.
//
// Both files can stamp a day where it ends, and the one of the exchange a week or a month at the close of its
// first day. The week opens with this day then, and not with the next one: a Monday shows its own week. Weeks
// and days that are both stamped at the close in front of them are "read one date early" (the same page). They
// show an older price then, but none from the future.
//
// One of the two files can also stamp its days where they end and the other one where they open. Round the clock
// and without a break between two days no stamp tells that, and elsewhere a close can stand for the session behind
// it. There the opening prices tell which bars belong together, and a day shows its own close, not another one's.
// So does a week or a month that the exchange stamps at the close of its first day, beside rows at their openings.
//
// The chart lacks one date that the file has. That bar must not stand in for one of its neighbours.
// The dates and the prices are made up. An official bar opens at the chart's price of its first day, and
// its close lies half a point above that of the chart.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Stamp first = on(4, 1), last = on(6, 5);  // a Monday and a Wednesday
constexpr Stamp absent = on(5, 15);                 // a Wednesday
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }  // from Monday to Friday

struct Market {
    const char* hours;
    int opens, closes, evening;  // in minutes from midnight UTC of the date, the last on the evening before
};
constexpr Market markets[]{{"0900-1500", 540, 900, -360}, {"1800-1700", -360, 1020, -420}};
constexpr Market without_a_break{"1700-1700", -420, 1020, -420}, round_the_clock{"24x7", 0, 1440, 0};

constexpr Stamp day_before(Stamp date) { return date - (trades(date - 1) ? 1 : 3); }  // the last one that trades

enum Stamped { at_the_opening, at_midnight, the_evening_before, at_the_close, the_close_before };
constexpr const char* stamps[]{"at the opening", "at midnight", "on the evening before", "at the close of a day",
                               "at the close of the day before"};

Stamp stamp_of(const Market& market, Stamped stamped, Stamp date) {
    if (stamped == the_close_before) date = day_before(date);
    const int at = stamped == at_the_opening ? market.opens : stamped == at_midnight ? 0
        : stamped == the_evening_before ? market.evening : market.closes;
    return (date * 1440 + at) * minute;
}

// The number of the day, the week or the month that holds a date.
Stamp period_of(char unit, Stamp date) {
    return unit == 'D' ? date : unit == 'W' ? (date + 3) / 7 : native_calendar::native_civil_date(date).month;
}

double close_of(Stamp date) { return 100 + static_cast<double>(date - first); }  // of the chart

// The close that a request for `asked` shows on a chart bar which opens with the date `from` and closes
// with `to`. `file` is the unit of the exchange's bars. Those of the days make weeks and months, too.
double expected(char file, char asked, bool ahead, Stamp from, Stamp to) {
    const auto same = [&](Stamp a, Stamp b) { return period_of(asked, a) == period_of(asked, b); };
    const auto date = ahead ? from : to;
    auto end = date;
    for (auto next = date; next <= last; ++next)
        if (trades(next) && same(next, date)) end = next;
    // Without lookahead the last one that is over. The chart ends within a week and a month.
    if (!ahead && asked != 'D' && (end != date || end == last)) {
        end = date;
        while (end >= first && (!trades(end) || same(end, date))) --end;
        if (end < first) return 0;
    }
    return close_of(end) + (file == 'D' || file == asked ? 0.5 : 0);
}

constexpr char units[]{'D', 'W', 'M'};

struct Chart final : source::PineStrategyHost {
    std::array<double, 2 * std::size(units)> now{};  // each unit without lookahead and with it
    std::vector<decltype(now)> shown;                // by chart bar

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t n = 0; n < now.size(); ++n)
            register_security_eval(static_cast<int>(n), std::string(1, units[n / 2]), input_tf_, n % 2 != 0, false);
    }
    void evaluate_security(int n, const Bar& bar, bool complete) override {
        if (complete || n % 2 != 0) now[static_cast<std::size_t>(n)] = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(now); }
};

struct Case {
    const Market& market;
    Stamped rows, file;
    char unit;  // of the file
    const char* chart;
    bool listed;
    int behind = 28;  // for so many dates the list goes on where the chart ends
};

bool check(const Case& c) {
    const bool weeks = c.chart == std::string("1W");
    std::vector<Bar> rows, file;
    std::vector<std::pair<Stamp, Stamp>> bars;  // the first and the last date of each chart bar
    std::vector<std::pair<Stamp, Stamp>> days;  // the list
    for (Stamp date = first; date <= last + c.behind; ++date) {
        if (!trades(date)) continue;
        days.emplace_back((date * 1440 + c.market.opens) * minute, (date * 1440 + c.market.closes) * minute);
        if (date > last) continue;
        const double price = close_of(date), official = price + 0.5;
        if (file.empty() || period_of(c.unit, date) != period_of(c.unit, day_before(date)))
            file.push_back({price, official, price, official, 1, stamp_of(c.market, c.file, date)});
        file.back().high = file.back().close = official;
        if (date == absent) continue;
        rows.push_back({price, price, price, price, 1, stamp_of(c.market, c.rows, date)});
        if (!weeks || bars.empty() || period_of('W', date) != period_of('W', bars.back().first))
            bars.emplace_back(date, date);
        bars.back().second = date;
    }
    if (weeks) bars.pop_back();  // the run doesn't calculate a joined bar that isn't over
    Chart script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(c.market.hours);
    script.set_syminfo_type("futures");
    const auto name = std::string(c.market.hours) + ", chart " + c.chart + " of days stamped " + stamps[c.rows]
        + ", file of " + c.unit + " stamped " + stamps[c.file]
        + (!c.listed ? "" : c.behind ? ", days listed" : ", days listed up to the chart's last one");
    const bool taken = (!c.listed || script.set_symbol_calendar(days))
        && script.set_native_security_feed(std::string(1, c.unit), file.data(), static_cast<int>(file.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", c.chart);
    if (!taken || !script.last_error().empty() || script.shown.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " chart bars and no error, got "
                  << script.shown.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t n = 0; n < script.now.size(); ++n) {
        const char asked = units[n / 2];
        const bool ahead = n % 2 != 0;
        // The days alone are shorter than the bars of a chart of weeks. These have official ones as well.
        if (weeks && asked != 'D' && asked != c.unit) continue;
        // Round the clock a week ends with its Sunday, and a chart of days at their close is "read one date late" (the
        // same page). So the days alone are looked at there.
        if (&c.market == &round_the_clock && asked != 'D') continue;
        // Each price is higher than the one before it, so none from the future shows where none is too high.
        const bool early = c.rows == the_close_before;
        if (early && (asked != c.unit || !ahead)) continue;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto want = expected(c.unit, asked, ahead, bars[i].first, bars[i].second), got = script.shown[i][n];
            if (early ? got <= want : got == want) continue;
            std::cerr << "FAIL " << name << ": " << asked << (ahead ? " with lookahead" : "") << " on chart bar "
                      << i + 1 << " of " << bars.size() << ", expected " << (early ? "at most " : "") << want
                      << ", got " << got << '\n';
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
        for (const auto rows : {at_the_opening, at_midnight, at_the_close})
            for (const auto file : {at_the_opening, at_midnight, the_evening_before})
                for (const bool listed : {false, true}) {
                    for (const char unit : units) ok &= check({market, rows, file, unit, "1D", listed});
                    ok &= check({market, rows, file, 'D', "1W", listed});
                }
    for (const auto* const market : {&markets[0], &markets[1], &without_a_break})
        for (const bool listed : {false, true}) {
            for (const char unit : units)
                for (const char* const chart : {"1D", "1W"})
                    ok &= check({*market, at_the_close, at_the_close, unit, chart, listed});
        }
    for (const auto& market : markets)
        for (const bool listed : {false, true})
            ok &= check({market, the_close_before, the_close_before, 'W', "1D", listed});
    for (const auto* const market : {&markets[0], &markets[1], &without_a_break})
        for (const auto rows : {at_the_opening, at_midnight})
            for (const char unit : units) {
                for (const bool listed : {false, true})
                    for (const char* const chart : {"1D", "1W"})
                        ok &= check({*market, rows, at_the_close, unit, chart, listed});
                // Such a list doesn't say where its last week and its last month end.
                ok &= check({*market, rows, at_the_close, unit, "1D", true, 0});
            }
    ok &= check({round_the_clock, at_the_close, at_the_opening, 'D', "1D", false});
    ok &= check({round_the_clock, at_the_opening, at_the_close, 'D', "1D", false});
    return ok ? 0 : 1;
}
