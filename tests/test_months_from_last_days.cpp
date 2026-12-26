#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// No month of an exchange begins with the last trading day of a calendar month. But a file can give each month a date
// and no time, and that of the evening on which it opens, or of its own last day. Where the run takes two months or
// more from the trading day of such a date on, a request can show them a day too early or a month late, and the run
// says so once (docs/pages/mtf.md). It needs no prices for that: here a seller has taken a dividend off all months
// ahead of October. A file with the dates of the first trading days brings no word, also where the Monday with which
// April would begin is off and nobody told the run. Nor does one that is stamped where each month opens, though most of
// them open on the date of a last day, too.
//
// Where a night counts for the next trading day, the one ahead of a Friday off opens Monday's day. If nobody told that
// day off, it is the Friday's night by the hours, and the Friday can be the last day of a month. The run opens the next
// month with it all the same, and it is right. So nothing is said there, whichever first date the file gives a month.
//
// A day can also open at midnight in UTC on its own date, nine hours ahead of it. If a file dates each month by the
// first of the calendar month, and that is a Sunday, the stamp looks like an opening, though nobody trades then. Beside
// the exchange's days that Sunday counts with the Friday before it, but it is no last day, and nothing is said.
//
// A request that is made while the script runs hears the same as one in its text. The hours, the dates and the prices
// are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp first_date = on(1, 2), last_date = on(12, 28), monday_off = on(4, 2);

// In minutes from the midnight of a day's own date, by the exchange's clock.
struct Market {
    const char* hours;
    int opens, night_ends, day_opens, closes;
    const char* opening;
    bool next_day;  // whether a night on the evening of one trading day counts for the next one, days off or not
    const char* zone = "Etc/GMT+5";
    int behind = 300;   // how far that clock lies behind UTC
    bool days = false;  // whether the exchange's days lie beside its months, and none is off
};
// The night begins at midnight in UTC, or an hour later. The last one has none, and its day begins at that midnight.
const Market at_midnight{"1900-0700,0800-1300", -300, 420, 480, 780, "19:00", false},
    behind_midnight{"2000-0700,0800-1300", -240, 420, 480, 780, "20:00", false},
    with_nights{"1500-0500,0845-1345", -540, 300, 525, 825, "15:00", true},
    by_day{"0900-1500", 540, 540, 540, 900, "09:00", false, "Etc/GMT-9", -540, true};

int month_of(Stamp date) { return static_cast<int>(native_calendar::native_civil_date(date).month); }

struct Hour {
    Stamp date;  // the trading day
    Bar bar;
};
std::vector<Hour> hours_of(const Market& market) {
    const std::vector<Stamp> off = market.next_day ? std::vector<Stamp>{on(8, 31), on(11, 30)}  // two last Fridays
        : market.days ? std::vector<Stamp>{} : std::vector<Stamp>{monday_off};
    const auto at = [&](Stamp date, int minutes) { return date * whole_day + (minutes + market.behind) * minute; };
    std::vector<Hour> hours;
    std::uint64_t seed = 20290102;
    double price = 10'000;
    Stamp before = first_date - 1;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if ((date + 3) % 7 > 4 || std::find(off.begin(), off.end(), date) != off.end()) continue;
        const auto add = [&](Stamp from, int now) {
            seed = seed * 48'271 % 2'147'483'647;
            const double open = price;
            price += static_cast<double>(seed % 101) - 50;
            hours.push_back({date, {open, std::max(open, price), std::min(open, price), price, 1, at(from, now)}});
        };
        for (int now = market.opens; now < market.night_ends; now += 60) add(market.next_day ? before + 1 : date, now);
        for (int now = market.day_opens; now < market.closes; now += 60) add(date, now);
        before = date;
    }
    return hours;
}

// One bar for each day or for each month, stamped where it opens.
std::vector<Bar> joined(const std::vector<Hour>& hours, bool months) {
    std::vector<Bar> bars;
    Stamp last = 0;
    for (const Hour& hour : hours) {
        const bool same = !bars.empty() && (months ? month_of(hour.date) == month_of(last) : hour.date == last);
        last = hour.date;
        if (!same) {
            bars.push_back(hour.bar);
            continue;
        }
        Bar& bar = bars.back();
        bar.high = std::max(bar.high, hour.bar.high);
        bar.low = std::min(bar.low, hour.bar.low);
        bar.close = hour.bar.close;
        bar.volume += hour.bar.volume;
    }
    return bars;
}

enum class Stamped { evening, last_day, first_day, opening, first_date };
const char* const names[]{"by the evening on which it opens", "by its last day", "by its first day", "where it opens",
                          "by the first of the calendar month"};

std::vector<Bar> months_of(const std::vector<Hour>& hours, Stamped stamped, bool dividend) {
    auto months = joined(hours, true);
    for (std::size_t i = 0; i < months.size(); ++i) {
        Stamp first = 0, last = 0;
        for (const Hour& hour : hours)
            if (month_of(hour.date) == static_cast<int>(i) + 1) {
                if (!first) first = hour.date;
                last = hour.date;
            }
        auto& stamp = months[i].timestamp;
        if (stamped == Stamped::evening) stamp = (stamp - 300 * minute) / whole_day * whole_day;
        if (stamped == Stamped::last_day) stamp = last * whole_day;
        if (stamped == Stamped::first_day) stamp = first * whole_day;
        if (stamped == Stamped::first_date) stamp = on(static_cast<int>(i) + 1, 1) * whole_day;
        if (!dividend || i > 8) continue;
        for (double* price : {&months[i].open, &months[i].high, &months[i].low, &months[i].close}) *price *= 0.8;
    }
    return months;
}

struct Script final : source::PineStrategyHost {
    std::string asked;
    bool made = false;

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    std::optional<source::PineRuntimeSecurityCursor> cursor_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!made) register_security_eval(0, asked, input_tf_, false, false);
    }
    void on_source_bar(const Bar&) override {
        if (made && !cursor_) cursor_.emplace(make_runtime_security_cursor(asked, false, false, false));
    }
};

// `told`: the Monday off is named.
bool check(const Market& market, bool by_hours, Stamped stamped, bool told, bool rings) {
    const auto hours = hours_of(market);
    const auto days = joined(hours, false);
    auto rows = days;
    if (by_hours) {
        rows.clear();
        for (const Hour& hour : hours) rows.push_back(hour.bar);
    }
    const auto months = months_of(hours, stamped, !market.next_day && !market.days);
    const char* const chart = by_hours ? "60" : "1D";
    const std::string expected = !rings ? ""
        : std::string("00:00 UTC, 1M: These results can't be trusted. The exchange's file of months carries dates and"
                      " no times, and by these the run takes two months or more from the last trading day of a calendar"
                      " month on. No month begins there. So the script could see prices too early or too late. Leave"
                      " the file out, and the run makes days, weeks and months of the chart's own bars. Or stamp each"
                      " month where its first day opens, at ") + market.opening + " in Etc/GMT+5.";
    bool ok = true;
    for (const char* const asked : {"1M", "3M"})
        for (const bool made : {false, true}) {
            const auto name = std::string("[") + market.hours + ", chart " + chart + ", each month stamped "
                + names[static_cast<int>(stamped)] + (told ? ", the day off named, " : ", ") + asked
                + (made ? ", made while the script runs] " : "] ");
            Script script(market);
            script.asked = asked;
            script.made = made;
            const bool taken = (!told || script.add_session_holiday(20290402))
                && script.set_native_security_feed("1M", months.data(), static_cast<int>(months.size()))
                && (!market.days
                    || script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size())));
            if (taken) script.run(rows.data(), static_cast<int>(rows.size()), chart, chart);
            if (!taken || script.last_run_status() != 0 || !script.last_error().empty()) {
                std::cerr << "NOT COMPARED " << name << "expected a run to its end, got '" << script.last_error()
                          << "'\n";
                ok = false;
                continue;
            }
            std::string got;
            const auto warnings = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
            for (const auto& warning : warnings.items) {
                if (warning.at("code").text() != "days_cut_elsewhere") continue;
                const auto& args = warning.at("args");
                got += args.at("cut_at").text() + ", " + args.at("timeframe").text() + ": " + args.at("hint").text();
            }
            if (got == expected) continue;
            std::cerr << "FAIL " << name << "expected '" << expected << "', got '" << got << "'\n";
            ok = false;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool told : {true, false}) {
        for (const auto stamped : {Stamped::evening, Stamped::last_day}) {
            ok &= check(at_midnight, false, stamped, told, true);
            ok &= check(at_midnight, true, stamped, told, true);
            ok &= check(behind_midnight, true, stamped, told, true);
        }
        // On a chart of days such a midnight lies between two days, and the run opens each month with its first one.
        ok &= check(behind_midnight, false, Stamped::evening, told, false);
        for (const auto stamped : {Stamped::first_day, Stamped::opening})
            for (const bool by_hours : {false, true}) {
                ok &= check(at_midnight, by_hours, stamped, told, false);
                ok &= check(behind_midnight, by_hours, stamped, told, false);
            }
    }
    for (const auto stamped : {Stamped::evening, Stamped::first_day, Stamped::opening})
        for (const bool by_hours : {false, true}) ok &= check(with_nights, by_hours, stamped, false, false);
    for (const bool by_hours : {false, true}) ok &= check(by_day, by_hours, Stamped::first_date, false, false);
    return ok ? 0 : 1;
}
