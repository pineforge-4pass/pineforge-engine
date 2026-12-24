#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// "An exchange that joins a holiday with the next trading date, as many do for futures, has one bar for both, and the
// holiday's trading belongs to that date" (docs/pages/timeframes.md). So Tuesday's bar opens on Sunday's evening if the
// Monday between them has a short session, and Monday's opens on Thursday's evening over such a Friday. A file that
// stamps each daily, weekly and monthly bar where it opens says so itself. One that stamps them at midnight, by the
// clock of any place, or at their closes doesn't, and nobody has told the run of the day off. The bars are the same
// ones all the same, and so is what a chart shows of them: "No request shows a price from behind the chart bar's end"
// (docs/pages/mtf.md), and with lookahead it shows the day, the week and the month that has opened. So a week is over
// with its Friday, and a month too, also if the holiday behind it is that month's last date, as on Monday, 31 May 2021.
// The file can end with the day that holds the holiday or go on, and it can have the days alone. On a chart of days the
// holiday's session has a bar of its own, and "without lookahead the exchange's day shows with the chart bar that ends
// it" (docs/pages/timeframes.md). The midnight of another place can also be the time at which the usual hours open the
// date. Then the prices alone tell the holiday.
//
// A file can also lack a day that traded, or leave the holiday's session out of its bars. The next bar opens at the
// price of its usual opening then, and "the one before lasts up to there. A week and a month count the holiday by its
// own date then, so neither ends ahead of the last bar in front of it. With lookahead each of them shows from its first
// day on file on" (the same page). A chart bar of a day that the file lacks reads itself. Only that it shows no later
// price is asked of that one here. The hours can leave no close between two days. A short session that ends a day, a
// week or a month doesn't reach its close there, and "every requested bar waits for the chart bar that reaches its end,
// or for the first one behind it" (the same page).
//
// The run can be told of the holidays, too. Then what trades on them "belongs to the next trading date" (the same
// page). But the exchange's bars are the same ones as before. With lookahead a chart within the day shows each of them
// from its own first price on: from the holiday's session, or behind it if the file leaves that out.
//
// A file that is really cut at the midnight of another place has other bars: "each of its bars lasts from its stamp to
// the next one, and no hours and no list end it sooner" (docs/pages/mtf.md). There the Friday ends with its last row.
//
// A market can also have a night in front of each day, "and a Monday's on Friday's evening" (docs/pages/timeframes.md).
// Its holidays have such a night, too, and trade by day up to noon. The bar of the next date opens with that night.
// Where a day off trades by that night alone, this "counts for the next day that trades, and this day opens there" (the
// same page). So a chart of days has one bar for both, as the exchange has, and shows the day with it.
//
// Another market closes for a week and more, and its last night in front of that has a daily bar of its own. The first
// day behind it has no night. The week that begins with that day opens with it, and not with the last night. Nobody has
// told the run that this night has no day part. So neither its day nor its week "has ended by the chart bar's end"
// (docs/pages/mtf.md) with the last row of the night. A chart of days has one bar for this night and that first day: it
// "counts for the next day that trades" (docs/pages/timeframes.md).
//
// Each row opens at its number, counted from 1 on, and closes half a point higher. The exchange's bars have the prices
// of their own rows. These and all dates but those of 2021 are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

struct Dates {
    Stamp first, last;
    std::vector<Stamp> holidays;         // they trade up to noon, and a file has no bar for them
    Stamp lacking = 0, left_monday = 0;  // days that trade like any other
};
// A Monday inside a month, the first Monday of one, a Friday and the last date of a month.
Dates made_up(int month, int day) {
    return {on(2031, 2, 3), on(2031, month, day),
            {on(2031, 2, 17), on(2031, 3, 3), on(2031, 3, 14), on(2031, 3, 31)}, on(2031, 3, 19), on(2031, 3, 24)};
}
Dates real(int month, int day) { return {on(2021, 3, 1), on(2021, month, day), {on(2021, 5, 31)}}; }
// These, a Thursday and two days in a row, for a market that trades on none of them by day.
Dates by_night(int month, int day) {
    Dates dates = made_up(month, day);
    for (const Stamp off : {on(2031, 2, 13), on(2031, 3, 26), on(2031, 3, 27)}) dates.holidays.push_back(off);
    return dates;
}

// A day off has a short session, or only the night in front of it trades, or the market closes for a week and more and
// has no holidays.
enum class Off { short_session, night_alone, closure };

struct Market {
    const char *hours, *zone;
    int behind_utc, evening, night_ends;  // in minutes; the evening is that of the date before
    std::optional<int> opens;             // the day part, where a break lies in front of it
    int closes;
    int elsewhere = 0;  // the midnight of another place, from that of the date
    // The minute of the local clock from which on it stands an hour ahead.
    Stamp summer = std::numeric_limits<Stamp>::max();
    Off off = Off::short_session;
    Stamp at(Stamp date, int minutes) const {
        const Stamp local = date * 1440 + minutes;
        return (local + behind_utc - (local < summer ? 0 : 60)) * minute;
    }
};
constexpr Market chicago{"1700-1600", "Etc/GMT+6", 360, 1020, 960, std::nullopt, 960, -60},
    chicago_2021{"1700-1600", "America/Chicago", 360, 1020, 960, std::nullopt, 960, -60, on(2021, 3, 14) * 1440 + 120},
    new_york{"1800-1700", "Etc/GMT+5", 300, 1080, 1020, std::nullopt, 1020, 60},
    no_gap{"1700-1700", "Etc/GMT+5", 300, 1020, 1020, std::nullopt, 1020},
    hong_kong{"1700-0100,0900-1500", "Etc/GMT-8", -480, 1020, 60, 540, 900},
    taipei{"1500-0500,0845-1345", "Etc/GMT-8", -480, 900, 300, 525, 825, 0, std::numeric_limits<Stamp>::max(),
           Off::closure},
    taipei_by_night{"1500-0500,0845-1345", "Etc/GMT-8", -480, 900, 300, 525, 825, 0,
                    std::numeric_limits<Stamp>::max(), Off::night_alone};

enum class Stamped { opening, midnight, midnight_by_utc, close, elsewhere, usual_opening, cut };
constexpr const char* stamp_names[]{"where they open", "at midnight", "at midnight by UTC", "at their closes",
                                    "at another place's midnight", "where the hours open their dates",
                                    "at another place's midnight, which cuts them"};
// Dates with a short session that count for the next one, a day that the file lacks, or such dates without any bar and
// a Monday that the file lacks.
enum class Gap { holidays, lacking_day, left_out };
constexpr const char* gap_names[]{"", ", a day is lacking", ", holidays are left out"};

struct Period {
    Stamp date, opens, closes;     // the first date of its bar on file, and the trading of this bar
    std::size_t first, own, last;  // the first and the last row of this bar, and the last one over which it lasts
    bool early;                    // whether that one ends ahead of the usual close, and the run waits for the next row
};
constexpr std::array<const char*, 3> units{"D", "W", "M"};
using Periods = std::array<std::vector<Period>, units.size()>;
using Shown = std::array<double, 4 * units.size()>;  // in the text without lookahead and with it, then made in the run
using Rows = std::pair<std::size_t, std::size_t>;    // the first and the last one

struct Trading {
    std::vector<Bar> rows;
    std::vector<Rows> days;  // the bars of a chart of days
    Periods periods;
};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    const bool ahead;
    double price = 0;

    Made(source::PineRuntimeSecurityCursor made, bool lookahead) : cursor(std::move(made)), ahead(lookahead) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete || ahead) price = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Shown> shown;  // by the chart bar

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    Shown now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < 2 * units.size(); ++i)
            register_security_eval(static_cast<int>(i), units[i % units.size()], input_tf_, i >= units.size(), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || place >= units.size()) now_[place] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < 2 * units.size(); ++i) {
            const std::string unit = units[i % units.size()];
            const bool ahead = i >= units.size();
            const auto handle = service.get_or_create({i + 1, unit, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(unit, ahead, false, false), ahead);
            });
            service.advance(handle, runtime_security_frontier());
            now_[2 * units.size() + i] = dynamic_cast<const Made&>(service.published(handle)).price;
        }
        shown.push_back(now_);
    }
};

Trading trade(const Market& market, const Dates& dates, Gap gap, int width) {
    Trading made;
    auto& rows = made.rows;
    std::optional<std::pair<Stamp, std::size_t>> joined;  // the opening and the first row of a holiday's session
    const auto month_of = [](Stamp date) { return native_calendar::native_civil_date(date).month; };
    const Stamp last_night = on(2031, 3, 13), first_day = on(2031, 3, 24);  // around the days off of the other market
    for (Stamp date = dates.first; date <= dates.last; ++date) {
        if (weekday(date) > 4) continue;
        const auto first = rows.size();
        const auto add = [&](Stamp from, Stamp until) {
            for (; from < until; from += width * minute) {
                const auto number = static_cast<double>(rows.size() + 1);
                rows.push_back({number, number + 0.5, number, number + 0.5, static_cast<double>(1 + rows.size() % 3),
                                from});
            }
            return until;
        };
        const bool closure = market.off == Off::closure, nights = market.off == Off::night_alone;
        const auto is_off = [&](Stamp day) {
            bool found = false;
            for (const Stamp off : dates.holidays) found |= day == off;
            return found && !closure && gap != Gap::lacking_day;
        };
        const bool holiday = is_off(date);
        const Stamp eve = date - (market.opens && weekday(date) == 0 ? 3 : 1);
        // On the evening of a day off nobody trades there.
        const bool no_night = closure ? date == first_day : nights && is_off(eve);
        const bool night_alone = closure ? date == last_night : nights && holiday;
        const Stamp evening = market.at(eve, market.evening);
        Stamp opens = evening, closes = 0;
        const Stamp ends = market.at(date, holiday ? 720 : market.closes);
        if (market.opens) {
            if ((closure && date > last_night && date < first_day) || (no_night && night_alone)) continue;
            if (no_night) opens = market.at(date, *market.opens);
            else closes = add(evening, market.at(date - (weekday(date) == 0 ? 2 : 0), market.night_ends));
            if (!night_alone) closes = add(market.at(date, *market.opens), ends);
        } else {
            closes = add(evening, ends);
        }
        const auto last = rows.size() - 1;
        if (no_night) made.days.back().second = last;
        else made.days.emplace_back(first, last);
        if (holiday && gap == Gap::holidays) {
            if (!joined) joined.emplace(opens, first);
            continue;
        }
        const bool lacking = gap == Gap::lacking_day ? date == dates.lacking
            : gap == Gap::left_out && (holiday || date == dates.left_monday);
        // A night without its day part, or a short session on hours that leave no close between two days.
        const bool early = lacking ? holiday && market.closes == market.evening : night_alone;
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            auto& bars = made.periods[unit];
            const bool goes_on = !bars.empty() && (unit == 0 ? lacking
                : unit == 1 ? date - weekday(date) <= bars.back().date : month_of(date) == month_of(bars.back().date));
            if (lacking && !goes_on) continue;  // the next week or month begins with it, and has no bar yet
            if (!goes_on)
                bars.push_back({date, joined ? joined->first : opens, closes, joined ? joined->second : first, last,
                                last, early});
            if (!lacking) {
                bars.back().closes = closes;
                bars.back().own = last;
            }
            bars.back().last = last;
            bars.back().early = early;
        }
        joined.reset();
    }
    return made;
}

// The bars of the same rows by the calendar of the other place.
Periods cut_elsewhere(const Market& market, const std::vector<Bar>& rows) {
    Periods made;
    for (std::size_t row = 0; row < rows.size(); ++row) {
        const Stamp date = (rows[row].timestamp / minute - market.behind_utc - market.elsewhere) / 1440;
        const auto civil = native_calendar::native_civil_date(date);
        const Stamp begins[]{date, date - weekday(date), on(static_cast<int>(civil.year), civil.month, 1)};
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            auto& bars = made[unit];
            if (bars.empty() || bars.back().date != begins[unit])
                bars.push_back({begins[unit], market.at(begins[unit], market.elsewhere), 0, row, row, row, false});
            bars.back().own = bars.back().last = row;
        }
    }
    return made;
}

// `told`: whether the run knows of the holidays. Then only the requests with lookahead are asked.
bool check(const Market& market, const Dates& dates, Gap gap, Stamped stamped, bool days_alone, const char* width,
           const char* timeframe, bool told = false) {
    const Trading made = trade(market, dates, gap, std::stoi(width));
    const auto& rows = made.rows;
    const bool cut = stamped == Stamped::cut;
    const Periods periods = cut ? cut_elsewhere(market, rows) : made.periods;
    const auto price = [&](const Period& bar) { return rows[bar.own].close; };
    Script script(market);
    bool taken = true;
    for (std::size_t day = 0; told && day < dates.holidays.size(); ++day) {
        const auto off = native_calendar::native_civil_date(dates.holidays[day]);
        const int year = static_cast<int>(off.year), month = static_cast<int>(off.month);
        taken = taken && script.add_session_holiday(year * 10000 + month * 100 + static_cast<int>(off.day));
    }
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        std::vector<Bar> file;
        for (const Period& bar : periods[unit]) {
            const auto stamp = [&] {
                switch (stamped) {
                    case Stamped::midnight: return market.at(bar.date, 0);
                    case Stamped::midnight_by_utc: return bar.date * 1440 * minute;
                    case Stamped::close: return bar.closes;
                    case Stamped::elsewhere: return market.at(bar.date, market.elsewhere);
                    case Stamped::usual_opening: return market.at(bar.date - 1, market.evening);
                    default: return bar.opens;
                }
            }();
            const double opens = rows[bar.first].open;
            double volume = 0;
            for (std::size_t row = bar.first; row <= bar.own; ++row) volume += rows[row].volume;
            file.push_back({opens, price(bar), opens, price(bar), volume, stamp});
        }
        if (unit == 0 || !days_alone)
            taken = taken && script.set_native_security_feed(units[unit], file.data(), static_cast<int>(file.size()));
    }
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), width, timeframe);
    const bool chart_of_days = timeframe != std::string(width);
    std::vector<Rows> chart = made.days;
    if (!chart_of_days) {
        chart.clear();
        for (std::size_t row = 0; row < rows.size(); ++row) chart.emplace_back(row, row);
    }
    const auto ends = native_calendar::native_civil_date(dates.last);
    const auto name = std::string("[") + market.hours + " to " + std::to_string(ends.year) + '-'
        + std::to_string(ends.month) + '-' + std::to_string(ends.day) + ", rows of " + width + " on \"" + timeframe
        + "\", stamped " + stamp_names[static_cast<int>(stamped)] + gap_names[static_cast<int>(gap)]
        + (told ? ", told" : "") + (days_alone ? ", the days alone] " : "] ");
    if (!taken || !script.last_error().empty() || script.shown.size() != chart.size()) {
        std::cerr << "NOT COMPARED " << name << script.shown.size() << " of " << chart.size() << " chart bars, '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < script.shown.front().size(); ++request) {
        const std::size_t unit = request % units.size();
        const bool ahead = request / units.size() % 2 != 0;
        // In the chart's own timeframe a chart bar without a bar on file reads itself. Nothing is asked there of the
        // chart bar that opens with a night alone and has two bars on file.
        const bool own = chart_of_days && unit == 0, exact = !own || gap == Gap::holidays;
        if ((own && (market.off == Off::closure || (ahead && !exact))) || (told && !ahead)) continue;
        const auto& bars = periods[unit];
        std::size_t opened = 0, ended = 0, said = 0;  // so many of them, and the last one with a wrong price
        for (std::size_t at = 0; at < chart.size(); ++at) {
            const auto first = chart[at].first, last = chart[at].second;
            while (opened < bars.size() && bars[opened].first <= first) ++opened;
            while (ended < bars.size() && (bars[ended].last < last
                       || (bars[ended].last == last && (chart_of_days || !bars[ended].early)))) ++ended;
            // The data can end inside a bar. One that is stamped there says nothing of its own close.
            if (!ahead && at + 1 == chart.size()) break;
            if (stamped == Stamped::close && opened == bars.size()) break;
            const auto shows = ahead ? opened : ended;
            if (cut && shows < 2) continue;  // the first of these bars begins ahead of the data
            const double got = script.shown[at][request];
            const double wanted = !exact ? rows[last].close : shows ? price(bars[shows - 1]) : 0;
            // Only the first wrong one in each bar.
            if ((exact ? got == wanted : got <= wanted) || said == opened) continue;
            said = opened;
            ok = false;
            std::cerr << "FAIL " << name << '"' << units[unit] << '"' << (ahead ? " with lookahead" : "")
                      << (request < 2 * units.size() ? "" : ", made while it runs") << ", in bar " << opened
                      << " on file, on chart bar " << at + 1 << " with rows " << first + 1 << " to " << last + 1
                      << ": expected " << (exact ? "" : "no price behind ") << wanted << ", got " << got << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    const auto play = [&](const Market& market, const Dates& dates, Gap gap, Stamped stamped,
                          const char* width = "60") {
        for (const bool days_alone : {false, true})
            for (const char* const timeframe : {width, "1D"})
                ok &= check(market, dates, gap, stamped, days_alone, width, timeframe);
    };
    const Dates all = made_up(4, 11), up_to_the_day = made_up(4, 1);
    for (const Gap gap : {Gap::holidays, Gap::lacking_day, Gap::left_out}) {
        for (const Stamped stamped : {Stamped::opening, Stamped::midnight, Stamped::midnight_by_utc,
                                      Stamped::elsewhere, Stamped::usual_opening}) {
            // Without a holiday each bar opens where the hours open its date.
            if (gap != Gap::holidays && stamped == Stamped::usual_opening) continue;
            play(chicago, all, gap, stamped);
            play(new_york, all, gap, stamped);
            // Without a gap between two days a stamp inside the hours can also cut them.
            if (stamped != Stamped::elsewhere) play(no_gap, all, gap, stamped);
            if (gap == Gap::lacking_day) continue;
            play(chicago, up_to_the_day, gap, stamped);
            if (gap == Gap::left_out) continue;
            // The month behind the holiday is the last one on file, or it isn't.
            play(chicago_2021, real(6, 18), gap, stamped);
            play(chicago_2021, real(7, 2), gap, stamped);
            if (stamped == Stamped::elsewhere || stamped == Stamped::usual_opening) continue;
            play(taipei, made_up(4, 4), gap, stamped);
            for (const Dates& dates : {all, up_to_the_day}) play(hong_kong, dates, gap, stamped);
            for (const Dates& dates : {by_night(4, 11), by_night(4, 1)}) play(taipei_by_night, dates, gap, stamped);
        }
        // Five bars have to say that a file is stamped at closes, also of its months, and the last one can't.
        for (const Market& market : {chicago, new_york, no_gap}) play(market, made_up(7, 11), gap, Stamped::close);
    }
    play(hong_kong, made_up(7, 11), Gap::holidays, Stamped::close);
    play(taipei_by_night, by_night(7, 11), Gap::holidays, Stamped::close);
    play(chicago, all, Gap::holidays, Stamped::elsewhere, "15");
    ok &= check(chicago, all, Gap::holidays, Stamped::cut, false, "60", "60");
    for (const Gap gap : {Gap::holidays, Gap::left_out})
        for (const bool days_alone : {false, true}) {
            const auto play_told = [&](const Market& market, const Dates& dates, Stamped stamped) {
                ok &= check(market, dates, gap, stamped, days_alone, "60", "60", true);
            };
            for (const Stamped stamped : {Stamped::opening, Stamped::midnight, Stamped::midnight_by_utc}) {
                for (const Market& market : {chicago, new_york, no_gap}) play_told(market, all, stamped);
                play_told(chicago, up_to_the_day, stamped);
            }
            for (const Market& market : {chicago, new_york, no_gap})
                play_told(market, made_up(7, 11), Stamped::close);
        }
    return ok ? 0 : 1;
}
