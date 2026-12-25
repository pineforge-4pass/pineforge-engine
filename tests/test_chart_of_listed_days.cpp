#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A chart of several days that a run joins from daily bars runs on every file, wherever the file stamps its days: at
// their opening, at midnight, at their close or at the close before. Each of its bars holds as many days as its
// timeframe says, counted from the year's first trading date (docs/pages/timeframes.md). So it is with a day off,
// which the run knows by an entry, by the list of all trading days or by both, with a Saturday on that list, and
// from whatever day the file begins. The list says where a day opens, too. On hours with a night that name their
// days a Monday can open on Sunday's evening then, although the hours put its night on Friday's. And a day can open
// early, in the pause behind the day before, where the hours count that time for the earlier one.
//
// The markets and the dates are made up. Each day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// The hours, and where a day opens and closes, in minutes from its midnight. A night opens on the evening right before
// the date, or on that of the trading date before.
enum class Evening { none, before, last_traded };
struct Hours {
    const char* session;
    const char* type;
    const char* zone;
    int behind;  // so many minutes the zone is behind UTC on these dates
    bool every_day;
    Evening evening;
    int opens, closes;
};
constexpr Hours all_hours[]{
    {"24x7", "crypto", "UTC", 0, true, Evening::none, 0, 1440},
    {"0930-1600", "stock", "America/New_York", 300, false, Evening::none, 570, 960},
    {"1700-1600:23456", "futures", "America/Chicago", 360, false, Evening::before, 1020, 960},
    {"1700-0100,0900-1500", "futures", "UTC", 0, false, Evening::last_traded, 1020, 900},
    {"1700-0100,0900-1500:23456", "futures", "UTC", 0, false, Evening::last_traded, 1020, 900},
    {"1900-0745,0830-1320:23456", "futures", "America/Chicago", 360, false, Evening::before, 1140, 800},
};

enum class Stamped { opening, midnight, utc_midnight, close, close_before };
constexpr const char* stamp_names[]{"at the opening", "at midnight", "at midnight in UTC", "at the close",
                                    "at the close before"};
enum class Told { nothing, by_entry, by_list, by_both };
constexpr const char* told_names[]{"", ", a day off by an entry", ", a day off by the list", ", a day off by both"};

// Day 1 is Monday, 8 January 2029, so the year begins with day -6, a Monday, too.
constexpr int year_begins = -6, last_day = 26, saturday = 6;
constexpr Stamp midnight(int day) { return (native_calendar::native_civil_days(2029, 1, 7) + day) * 1440 * minute; }
std::int32_t date_of(int day) {
    const auto civil = native_calendar::native_civil_date(midnight(day) / (1440 * minute));
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

struct Market {
    const Hours& hours;
    Stamped stamped;
    Told told;
    bool listed;         // the run has the list of all trading days
    bool with_saturday;  // which trades one Saturday
    int days;            // of a chart's bar
    int from;            // the first day in the file and on the list
    int off;             // the day off, 0 without one
    int early = 0;       // a day that opens half an hour early, 0 without one

    bool trades(int day) const {
        const int weekday = (day % 7 + 7) % 7;
        return (!off || day != off)
            && (hours.every_day || (weekday >= 1 && weekday <= 5) || (with_saturday && day == saturday));
    }
    Stamp at(int day, int minutes) const { return midnight(day) + (minutes + hours.behind) * minute; }
    Stamp opens(int day) const {
        int evening = day;
        if (hours.evening != Evening::none) --evening;
        while (hours.evening == Evening::last_traded && !trades(evening)) --evening;
        return at(evening, hours.opens - (early && day == early ? 30 : 0));
    }
    Stamp closes(int day) const { return at(day, hours.closes); }
    Stamp stamp(int day) const {
        switch (stamped) {
        case Stamped::opening: return opens(day);
        case Stamped::midnight: return at(day, 0);
        case Stamped::utc_midnight: return midnight(day);
        case Stamped::close: return closes(day);
        case Stamped::close_before: break;
        }
        return closes(day) - 1440 * minute;
    }
    std::string name() const {
        return std::string(hours.session) + ", stamped " + stamp_names[static_cast<int>(stamped)]
            + (listed ? ", with a list" : "") + told_names[static_cast<int>(told)]
            + (with_saturday ? ", with a Saturday" : "") + (early ? ", with a day that opens early" : "");
    }
    std::string run() const {
        return std::to_string(days) + "D from day " + std::to_string(from)
            + (off ? ", day " + std::to_string(off) + " off" : "")
            + (early ? ", day " + std::to_string(early) + " early" : "");
    }
};

// A bar of the chart: its first and its last day, how many it holds, and when it opens.
struct Held {
    int first, last, count;
    Stamp opens;
};
std::string words(const std::vector<Held>& bars) {
    std::string text;
    for (const Held& bar : bars)
        text += (text.empty() ? "" : ", ") + std::to_string(bar.first) + "-" + std::to_string(bar.last) + " ("
            + std::to_string(bar.count) + ")";
    return text.empty() ? "none" : text;
}

// The bars by the count, where the first row is one of `first_day`. The one in which the data begin is no bar of the
// chart (docs/pages/streaming.md). The last one can still go on where they end, so it isn't among them.
std::vector<Held> counted(const Market& market, int first_day) {
    std::vector<Held> bars;
    int count = 0;
    for (int day = year_begins; day <= last_day; ++day) {
        if (!market.trades(day)) continue;
        if (count++ % market.days == 0) bars.push_back({day, day, 0, market.opens(day)});
        bars.back().last = day;
        ++bars.back().count;
    }
    while (!bars.empty() && bars.front().first < first_day) bars.erase(bars.begin());
    if (!bars.empty()) bars.pop_back();
    return bars;
}

struct Chart final : source::PineStrategyHost {
    std::vector<Held> bars;
    void on_source_bar(const Bar& bar) override {
        bars.push_back({static_cast<int>(bar.open), static_cast<int>(bar.close), static_cast<int>(bar.volume),
                        bar.timestamp});
    }
};

struct Seen {
    int runs = 0, wrong = 0;
    std::string first;
};

void play(const Market& market, Seen& seen) {
    // Round the clock a day closes where the next one opens. A bar with that stamp is one of the next day that trades.
    const bool next = market.hours.every_day && market.stamped == Stamped::close;
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> listed;
    for (int day = market.from; day <= last_day; ++day) {
        if (!market.trades(day)) continue;
        listed.emplace_back(market.opens(day), market.closes(day));
        int shown = day + next;
        while (!market.trades(shown)) ++shown;
        const double price = shown;
        if (shown <= last_day) rows.push_back({price, price, price, price, 1, market.stamp(day)});
    }
    Chart chart;
    chart.set_syminfo_type(market.hours.type);
    chart.set_syminfo_timezone(market.hours.zone);
    chart.set_syminfo_session(market.hours.session);
    bool ready = true;
    if (market.told == Told::by_entry || market.told == Told::by_both)
        ready = chart.add_session_holiday(date_of(market.off)) && ready;
    if (market.listed) ready = chart.set_symbol_calendar(listed) && ready;
    if (ready) chart.run(rows.data(), static_cast<int>(rows.size()), "1D", std::to_string(market.days) + "D");

    const auto wanted = counted(market, static_cast<int>(rows.front().open));
    const auto& got = chart.bars;
    bool well = ready && chart.last_error().empty() && wanted.size() > 2 && got.size() >= wanted.size()
        && got.size() <= wanted.size() + 1;
    for (std::size_t i = 0; well && i < wanted.size(); ++i)
        well = got[i].first == wanted[i].first && got[i].last == wanted[i].last && got[i].count == wanted[i].count
            && (!market.listed || got[i].opens == wanted[i].opens);
    ++seen.runs;
    if (well || seen.wrong++) return;
    seen.first = market.run() + ": expected the bars " + words(wanted) + ", got " + words(got);
    if (!ready || !chart.last_error().empty())
        seen.first += ", and it stopped: " + (ready ? chart.last_error() : std::string("the days were refused"));
}

bool check(const Hours& hours, Stamped stamped, Told told, bool listed, bool with_saturday, bool with_early = false) {
    Seen seen;
    std::string name;
    const bool one_day = told != Told::nothing || with_early;  // the day off or the early one
    for (const int days : {2, 3})
        for (int from = 1; from <= (with_saturday ? 6 : 5); ++from)
            for (int day = one_day ? from + 1 : 0; day <= (one_day ? 12 : 0); ++day) {
                if (day && (day == saturday || (!hours.every_day && (day % 7 == 6 || day % 7 == 0)))) continue;
                const Market market{hours, stamped, told, listed, with_saturday, days, from, with_early ? 0 : day,
                                    with_early ? day : 0};
                name = market.name();
                play(market, seen);
            }
    if (!seen.wrong) return true;
    std::cerr << "FAIL [" << name << "] " << seen.wrong << " of " << seen.runs << " charts, the first one "
              << seen.first << '\n';
    return false;
}

// A list can name a date that trades in the evening alone, behind the hours. Where the data begin with it, the chart
// begins with it, too.
bool check_evening() {
    const Hours hours{"0900-1130,1230-1500", "stock", "UTC", 0, false, Evening::none, 540, 900};
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> listed;
    for (int day = 1; day <= last_day; ++day) {
        const bool alone = day == 1;
        const Market market{hours, Stamped::opening, Told::nothing, true, false, 2, 1, 0};
        if (!market.trades(day)) continue;
        const int opens = alone ? 900 : 540, closes = alone ? 960 : 900;
        listed.emplace_back(market.at(day, opens), market.at(day, closes));
        for (int at = opens; at < closes; at += 30)
            if (at < 690 || at >= 750) rows.push_back({1. * day, 1. * day, 1. * day, 1. * day, 1, market.at(day, at)});
    }
    Chart chart;
    chart.set_syminfo_type(hours.type);
    chart.set_syminfo_timezone(hours.zone);
    chart.set_syminfo_session(hours.session);
    if (!chart.set_symbol_calendar(listed)) return false;
    chart.run(rows.data(), static_cast<int>(rows.size()), "30", "2D");
    // Day 1 is the year's sixth trading date, so day 2 begins the first whole bar.
    const bool well = chart.last_error().empty() && chart.bars.size() > 5 && chart.bars[0].first == 2
        && chart.bars[0].last == 3 && chart.bars[1].first == 4 && chart.bars[1].last == 5;
    if (!well)
        std::cerr << "FAIL [the data begin with an evening alone] expected the bars 2-3, 4-5 first, got "
                  << words(chart.bars) << (chart.last_error().empty() ? "" : ", and it stopped: ")
                  << chart.last_error() << '\n';
    return well;
}
}  // namespace

int main() {
    bool ok = check_evening();
    for (const Hours& hours : all_hours)
        for (const Stamped stamped : {Stamped::opening, Stamped::midnight, Stamped::utc_midnight, Stamped::close,
                                      Stamped::close_before}) {
            if (stamped == Stamped::utc_midnight && !hours.behind) continue;
            ok &= check(hours, stamped, Told::nothing, false, false);
            ok &= check(hours, stamped, Told::by_entry, false, false);
            for (const Told told : {Told::nothing, Told::by_list, Told::by_both})
                for (const bool with_saturday : {false, true})
                    if (!with_saturday || !hours.every_day) ok &= check(hours, stamped, told, true, with_saturday);
            if (!hours.every_day) ok &= check(hours, stamped, Told::nothing, true, false, true);
        }
    return ok ? 0 : 1;
}
