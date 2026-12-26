#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/trading_day.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Which bars are the first and the last ones of their day, and which are early, regular or late: what a script reads of
// session.isfirstbar, session.islastbar, the same two with _regular, session.ismarket, session.ispremarket and
// session.ispostmarket. All of them go by the trading day of the bar and by its parts, whoever says these.
//
// - A comma gives each part of a day a first and a last bar, a `U` gives one of each to the whole day. The night in
//   front of a Monday is Monday's, also in hours that name their days.
// - The last bar is the one that ends with the day's trading. On a chart with early and late bars that is the end of
//   the late trading, and a day that stops sooner has no last bar. Where nobody tells of such trading the rows show it,
//   but only of a share in New York, whose hours for it are known. There one early row is enough for days. On any
//   other market each date ends with its last bar. A half day that the run was told of ends it as much sooner.
// - Where the kind of the chart was told and nothing else, the session can be the whole day. So it is if no row ever
//   lies beside it.
// - One odd bar behind the close of a share in New York is no late trading, and it changes nothing: the day has ended
//   with its hours. No live run could foresee it.
// - A print at the close with a bar of its own is the last bar of the day, and the bar in front of it isn't.
// - On a chart of the regular hours alone the last row ends a day that was cut short, as long as no day was named.
// - The parts of a day can be written in any order. Early and late go by the clock where no part crosses midnight.
//
// Every bar with a first or a last flag stands in its scene, and each other bar must have none. A live run has to say
// the same as its own finished run. The test makes the trading days itself and lends them to the run. The dates are
// made up, and so are most hours.

namespace {
using namespace pineforge;
using internal::TradingDay;
using Stamp = std::int64_t;

constexpr char zone[] = "America/New_York";
constexpr Stamp minute = 60'000, behind_utc = 5 * 60;  // in winter
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);  // the 1st is a Monday
constexpr int last_row_day = 19, live_from = 8;  // the rows of two weeks more or less come live

// A clock on a day of January 2029. It reads such as 1830, and past 2400 it is one of the next day.
constexpr Stamp at(int day, int clock) {
    return ((before_january + day) * 1440 + clock / 100 * 60 + clock % 100 + behind_utc) * minute;
}
std::string when(Stamp ms) {
    const Stamp clock = ms / minute - behind_utc - before_january * 1440;
    const auto two = [](Stamp number) { return std::to_string(100 + number).substr(1); };
    return std::to_string(clock / 1440) + " January, " + two(clock / 60 % 24) + ':' + two(clock % 60);
}
std::int32_t yyyymmdd(int day) {
    const auto civil = native_calendar::native_civil_date(before_january + day);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

// From one clock up to another, on the trading date or so many days before it.
struct Part {
    int day, from, to;
    bool joined = false;  // by a `U` to the one before it
};
// The bar that opens at this clock, with isfirstbar, islastbar and the same two with _regular: 0100 is the last bar.
struct Mark {
    int day, clock;
    const char* flags;
};
struct Day {
    std::vector<Part> parts;  // as the list of days has them. Without any the date is off
    std::vector<Part> rows;   // when somebody trades
    std::vector<Mark> marks;  // all bars with a flag
    std::optional<std::vector<Mark>> live = {};  // where a live run can't know better
};
struct Scene {
    const char* name;
    const char* hours;
    int width;                 // of a row, in minutes
    Day usual;                 // on each weekday but these
    std::map<int, Day> others;
    std::vector<int> off = {};  // what the run is told: dates off, and hours of single dates
    std::vector<std::pair<int, const char*>> own = {};
    const char* kind = "regular";
    const char* extended_hours = "";
    bool comes_live = true;
    bool closing_prints = false;  // told, too
};

const std::vector<Part> share{{0, 930, 1600}}, corn{{-1, 1900, 3145}, {0, 830, 1320}},
    joined_corn{{-1, 1900, 3145}, {0, 830, 1320, true}}, gold{{-1, 1800, 4100}};
const Day extended_share{share, {{0, 400, 2000}}, {{0, 400, "1000"}, {0, 930, "0010"}, {0, 1545, "0001"},
                                                    {0, 1945, "0100"}}};
const Day regular_share{share, share, {{0, 930, "1010"}, {0, 1545, "0101"}}};
// A day without a bar at the end of the late trading, on a chart that has it.
const Day thin_share{share, share, {{0, 930, "1010"}, {0, 1545, "0001"}}};
const Day until_ten{{{0, 900, 1730}}, {{0, 800, 2200}},
                    {{0, 800, "1000"}, {0, 900, "0010"}, {0, 1715, "0001"}, {0, 2145, "0100"}}};
const Day day_off{};
// Up to 13:00, and with late trading up to 17:00.
const std::vector<Part> half{{0, 930, 1300}}, half_with_late_bars{{0, 400, 1700}};
const Day named_half_day{half, half_with_late_bars, {{0, 400, "1000"}, {0, 930, "0010"}, {0, 1245, "0001"},
                                                      {0, 1645, "0100"}}};

const std::vector<Scene> scenes{
    // Nobody told of the short day behind the holiday. It stops ahead of the late trading's end and has no last bar.
    {"early and late bars that nobody told of, and one holiday named", "0930-1600", 15, extended_share,
     {{10, day_off},
      {12, {share, half_with_late_bars, {{0, 400, "1000"}, {0, 930, "0010"}, {0, 1545, "0001"}}}}}, {10}},
    {"the same with the half day named", "0930-1600", 15, extended_share, {{10, day_off}, {12, named_half_day}}, {10},
     {{12, "0930-1300"}}},
    {"the same with all of it told", "0930-1600", 15, extended_share, {{10, day_off}, {12, named_half_day}}, {10},
     {{12, "0930-1300"}}, "extended", "0400-2000"},
    {"the same with the kind told alone", "0930-1600", 15, extended_share, {{10, day_off}, {12, named_half_day}}, {10},
     {{12, "0930-1300"}}, "extended"},
    {"a thin share that nobody told of, with one early bar", "0930-1600", 15, thin_share,
     {{2, {share, {{0, 915, 1600}}, {{0, 915, "1000"}, {0, 930, "0010"}, {0, 1545, "0001"}}}}}},
    // No live run can know on the dates before that such a bar is to come.
    {"the same where the data end in the morning of the date with that bar", "0930-1600", 15, thin_share,
     {{19, {share, {{0, 915, 1000}}, {{0, 915, "1000"}, {0, 930, "0010"}}}}}, {}, {}, "regular", "", false},
    {"a thin share with the kind told alone, and its first late bar on the tenth date", "0930-1600", 15, thin_share,
     {{12, {share, {{0, 930, 1600}, {0, 1715, 1730}}, thin_share.marks}}}, {}, {}, "extended"},
    {"the whole day as the session, with the kind told alone", "0700-1700", 15,
     {{{0, 700, 1700}}, {{0, 700, 1700}}, {{0, 700, "1010"}, {0, 1645, "0101"}}}, {}, {}, {}, "extended"},
    {"late trading up to ten in the evening", "0900-1730", 15, until_ten, {}},
    {"the same with the kind told alone", "0900-1730", 15, until_ten, {}, {}, {}, "extended"},
    {"a print at each close and a bar by itself behind it", "0900-1330", 15,
     {{{0, 900, 1330}}, {{0, 900, 1345}, {0, 1430, 1445}}, {{0, 900, "1010"}, {0, 1330, "0101"}}}, {}},
    {"one odd bar behind the close", "0930-1600", 15, regular_share,
     {{9, {share, {{0, 930, 1600}, {0, 1615, 1630}}, regular_share.marks}}}},
    {"one odd print at the close", "0930-1600", 15, regular_share,
     {{9, {share, {{0, 930, 1615}}, regular_share.marks}}}},
    {"a print at each close", "0930-1600", 15,
     {share, {{0, 930, 1615}}, {{0, 930, "1010"}, {0, 1600, "0101"}}}, {}},
    // The first of the two lies ahead of 04:00 and is no early one. The other one is, and then so is the bar at the
    // close a late one.
    {"a print at each close, and two rows ahead of the hours on one date", "0900-1330", 15,
     {{{0, 900, 1330}}, {{0, 900, 1345}}, {{0, 900, "1010"}, {0, 1330, "0101"}}},
     {{9, {{{0, 900, 1330}}, {{0, 300, 315}, {0, 800, 815}, {0, 900, 1345}},
           {{0, 800, "1000"}, {0, 900, "0010"}, {0, 1315, "0001"}, {0, 1330, "0100"}}}}}},
    // Only the last date of its history had one, so nothing but the setting can tell the live run that they come.
    {"prints from the day before the first live one on, and the run was told of them", "0930-1600", 15,
     {share, {{0, 930, 1615}}, {{0, 930, "1010"}, {0, 1600, "0101"}}},
     {{1, regular_share}, {2, regular_share}, {3, regular_share}, {4, regular_share}}, {}, {},
     "regular", "", true, true},
    {"a short day where no day is named", "0930-1600", 15, regular_share,
     {{12, {share, half, {{0, 930, "1010"}, {0, 1245, "0101"}}}}}, {}, {}, "regular", "", false},
    {"a short day behind a holiday that is named", "0930-1600", 15, regular_share,
     {{10, day_off}, {12, {share, half, {{0, 930, "1010"}}}}}, {10}, {}, "regular", "", false},
    {"a day that opens late", "0930-1600", 15, regular_share,
     {{12, day_off}, {15, {{{0, 1130, 1600}}, {{0, 1130, 1600}}, {{0, 1130, "1010"}, {0, 1545, "0101"}}}}}, {12},
     {{15, "1130-1600"}}},
    // Friday has a day of its own, and in its evening Monday's opens. By daylight that Monday is a date like any other.
    {"a Monday that opens on Friday's evening, and bars behind its close", "0930-1600", 15, regular_share,
     {{15, {{{-3, 1800, 2000}, {0, 930, 1600}}, {{-3, 1800, 2000}, {0, 930, 1630}},
            {{-3, 1800, "1010"}, {-3, 1945, "0101"}, {0, 930, "1010"}, {0, 1545, "0101"}}}}}, {},
     {{15, "1800F3-2000F3,0930-1600"}}},
    {"a night of its own in front of each day", "1900-0745,0830-1320:23456", 15,
     {corn, corn, {{-1, 1900, "1010"}, {-1, 3130, "0101"}, {0, 830, "1010"}, {0, 1315, "0101"}}}, {}},
    {"the same night joined to its day", "1900-0745U0830-1320:23456", 15,
     {joined_corn, corn, {{-1, 1900, "1010"}, {0, 1315, "0101"}}}, {}},
    // The 11th is off, and its session belongs to the 12th. Both pieces end in the same hour of the clock.
    {"a short day behind the session of a holiday", "1800-1700:23456", 60,
     {gold, gold, {{-1, 1800, "1010"}, {-1, 4000, "0101"}}},
     {{11, day_off},
      {12, {{{-2, 1800, 3830}, {-1, 1800, 3845}}, {{-2, 1800, 3830}, {-1, 1800, 3845}},
            {{-2, 1800, "1010"}, {-2, 3800, "0101"}, {-1, 1800, "1010"}, {-1, 3800, "0101"}}}}}, {11},
     {{12, "1800F2-1430F1,1800-1445"}}},
};

const Day* day_on(const Scene& scene, int date) {
    const auto other = scene.others.find(date);
    if (other != scene.others.end()) return other->second.parts.empty() ? nullptr : &other->second;
    return ((date - 1) % 7 + 7) % 7 < 5 ? &scene.usual : nullptr;
}

// The days of a scene, for months around it.
class Days final : public internal::TradingDaySource {
public:
    explicit Days(const Scene& scene) {
        for (int date = -40; date < 80; ++date) {
            const auto* const its = day_on(scene, date);
            if (!its) continue;
            TradingDay day;
            day.date = before_january + date;
            for (const auto& [before, from, to, joined] : its->parts) {
                TradingDay::Part part{at(date + before, from), at(date + before, to), at(date + before, to),
                                      at(date + before, from)};
                if (joined) {
                    part.begins = TradingDay::Part::Begins::counting;
                    part.counted_from = day.parts.back().counted_from;
                }
                day.parts.push_back(part);
            }
            day.opens = day.parts.front().from;
            day.closes = day.parts.back().to;
            days_.push_back(day);
        }
    }
    std::optional<TradingDay> at_moment(Stamp ms) const {
        return last([ms](const TradingDay& day) { return day.opens <= ms; });
    }
    std::optional<TradingDay> at(Stamp ms) const override { return at_moment(ms); }
    std::optional<TradingDay> of(Stamp date) const override {
        const auto day = last([date](const TradingDay& one) { return one.date <= date; });
        return day && day->date == date ? day : std::nullopt;
    }
    std::optional<TradingDay> before(Stamp date) const override {
        return last([date](const TradingDay& day) { return day.date < date; });
    }
    std::optional<TradingDay> behind(Stamp date) const override {
        const auto day = std::find_if(days_.begin(), days_.end(), [date](const auto& one) { return one.date > date; });
        return day == days_.end() ? std::nullopt : std::optional(*day);
    }
    int number(const TradingDay& day) const override {
        return static_cast<int>(std::count_if(days_.begin(), days_.end(),
                                              [&day](const auto& one) { return one.date <= day.date; }));
    }

private:
    template <class Holds>
    std::optional<TradingDay> last(const Holds& holds) const {
        const auto day = std::find_if(days_.rbegin(), days_.rend(), holds);
        return day == days_.rend() ? std::nullopt : std::optional(*day);
    }
    static constexpr Stamp at(int day, int clock) { return ::at(day, clock); }

    std::vector<TradingDay> days_;
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::string> said;

    explicit Script(const Scene& scene) {
        set_syminfo_timezone(zone);
        set_syminfo_session(scene.hours);
        told = set_syminfo_string("session_kind", scene.kind)
            && (!*scene.extended_hours || set_syminfo_string("extended_hours", scene.extended_hours));
        if (scene.closing_prints) set_syminfo_metadata("closing_prints", 1);
        for (const int date : scene.off) told = told && add_session_holiday(yyyymmdd(date));
        for (const auto& [date, hours] : scene.own) told = told && add_session_correction(yyyymmdd(date), hours);
    }
    bool told = false;

private:
    void on_source_bar(const Bar& bar) override {
        const auto &hours = syminfo_.session, &clock = syminfo_.timezone;
        std::string flags;
        for (const bool flag : {bool(session_isfirstbar_), bool(session_islastbar_), bool(session_isfirstbar_regular_),
                                bool(session_islastbar_regular_)})
            flags += flag ? '1' : '0';
        const bool market = pine_session_ismarket(hours, clock, bar.timestamp);
        const bool early = pine_session_ispremarket(hours, clock, bar.timestamp);
        const bool late = pine_session_ispostmarket(hours, clock, bar.timestamp);
        said.push_back(flags + (market ? " regular" : "") + (early ? " early" : "") + (late ? " late" : ""));
    }
};

struct Row {
    Bar bar;
    std::string right, right_live;
};
std::vector<Row> rows_of(const Scene& scene) {
    std::vector<Row> rows;
    for (int date = 1; date <= last_row_day; ++date) {
        const auto* const day = day_on(scene, date);
        if (!day) continue;
        for (const auto& [before, from, to, joined] : day->rows)
            for (auto ms = at(date + before, from); ms < at(date + before, to); ms += scene.width * minute) {
                const auto holds = [&](const Part& part) {
                    return at(date + part.day, part.from) <= ms && ms < at(date + part.day, part.to);
                };
                const auto& first = day->parts.front();
                const char* const part = std::any_of(day->parts.begin(), day->parts.end(), holds) ? " regular"
                    : ms < at(date + first.day, 400)                                              ? ""
                    : ms < at(date + first.day, first.from)                                       ? " early"
                                                                                                  : " late";
                const auto flags = [&](const std::vector<Mark>& marks) {
                    for (const auto& mark : marks)
                        if (at(date + mark.day, mark.clock) == ms) return std::string(mark.flags) + part;
                    return std::string("0000") + part;
                };
                rows.push_back({{1, 1, 1, 1, 1, ms}, flags(day->marks), flags(day->live ? *day->live : day->marks)});
            }
    }
    return rows;
}

bool ok = true;

void reads(const Scene& scene, bool live) {
    const auto rows = rows_of(scene);
    std::vector<Bar> bars;
    for (const auto& row : rows) bars.push_back(row.bar);
    const Days days(scene);
    const internal::TradingDayScope lent(days, zone, scene.hours);
    Script script(scene);
    const auto width = std::to_string(scene.width);
    std::size_t known = 0;
    bool goes_on = script.told;
    if (live) {
        while (bars[known].timestamp < at(live_from, 0)) ++known;
        // A night belongs to the date behind it.
        while (known && days.at(bars[known - 1].timestamp)->date >= before_january + live_from) --known;
        goes_on = goes_on && script.stream_begin(bars.data(), static_cast<int>(known), width, width);
        for (auto next = known; goes_on && next < bars.size(); ++next) goes_on = script.stream_push_bar(bars[next]);
        goes_on = goes_on && script.stream_end(false);
    } else if (goes_on) {
        script.run(bars.data(), static_cast<int>(bars.size()), width, width);
    }
    const auto name = std::string(scene.name) + (live ? ", live" : "");
    if (!goes_on || script.said.size() != rows.size() || !script.last_error().empty()) {
        ok = false;
        std::cerr << "FAIL " << name << ": expected " << rows.size() << " bars, got " << script.said.size() << ", '"
                  << script.last_error() << "'\n";
        return;
    }
    std::size_t wrong = 0;
    for (std::size_t bar = 0; bar < rows.size(); ++bar) {
        const auto& right = live && bar >= known ? rows[bar].right_live : rows[bar].right;
        if (script.said[bar] == right || ++wrong > 6) continue;
        std::cerr << "FAIL " << name << ", " << when(bars[bar].timestamp) << ": expected " << right << ", got "
                  << script.said[bar] << '\n';
    }
    if (wrong > 6) std::cerr << "FAIL " << name << ": wrong on " << wrong << " of " << rows.size() << " bars\n";
    ok = ok && !wrong;
}

// Which bars are early, regular and late if a week from Monday to Friday has one at every quarter of an hour, with
// early and late trading from 04:00 to 20:00. Its days are the ones that the run makes of the hours.
std::vector<std::string> week_by(const char* hours, bool live) {
    std::vector<Bar> bars;
    for (auto ms = at(1, 0); ms < at(6, 0); ms += 15 * minute) bars.push_back({1, 1, 1, 1, 1, ms});
    Script script({"", hours, 15, day_off, {}, {}, {}, "regular", "0400-2000"});
    const auto count = static_cast<int>(bars.size());
    bool told = script.told;
    if (live) {
        told = told && script.stream_begin(bars.data(), 96, "15", "15");
        for (int next = 96; told && next < count; ++next) told = script.stream_push_bar(bars[next]);
        told = told && script.stream_end(false);
    } else if (told) {
        script.run(bars.data(), count, "15", "15");
    }
    if (!told || !script.last_error().empty() || script.said.size() != bars.size()) return {};
    for (auto& words : script.said) words.erase(0, 4);  // the flags of first and last bars
    return script.said;
}

void reads_parts_in_any_order() {
    // Up to each clock of a day.
    std::vector<std::string> week;
    for (int date = 1; date < 6; ++date)
        for (const auto& [clock, word] : {std::pair{400, ""}, {930, " early"}, {1200, " regular"}, {1300, ""},
                                          {1600, " regular"}, {2000, " late"}, {2400, ""}})
            while (at(1, 0) + static_cast<Stamp>(week.size()) * 15 * minute < at(date, clock)) week.push_back(word);
    for (const bool live : {false, true}) {
        for (const char* hours : {"0930-1200,1300-1600", "1300-1600,0930-1200", "1300-1600,0930-1200:23456",
                                  "1300-1600,0930-1200:2345|1300-1600,0930-1200:6", "1300-1600U0930-1200"}) {
            if (week_by(hours, live) == week) continue;
            ok = false;
            std::cerr << "FAIL " << hours << (live ? ", live" : "") << ": other early or late bars\n";
        }
        for (const char* night : {"1900-0745,0830-1320", "0830-1320,1900-0745"}) {
            const auto words = week_by(night, live);
            const auto apart = [](const auto& word) { return word == " early" || word == " late"; };
            if (!words.empty() && std::none_of(words.begin(), words.end(), apart)) continue;
            ok = false;
            std::cerr << "FAIL " << night << (live ? ", live" : "") << ": a night with early or late bars\n";
        }
    }
}
}  // namespace

int main() {
    for (const auto& scene : scenes) {
        reads(scene, false);
        if (scene.comes_live) reads(scene, true);
    }
    reads_parts_in_any_order();
    return ok ? 0 : 1;
}
