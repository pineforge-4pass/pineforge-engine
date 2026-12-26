#include <pineforge/native_calendar.hpp>
#include <pineforge/save/run.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/shown_by_rows.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The text of the hours doesn't say whether a Saturday trades, on which evening the night in front of a Monday lies, or
// whether somebody traded on a day off. The rows of a run show it, and one function says what they show
// (src/shown_by_rows.hpp). Each scene here has made hours, a few rows and one date: in which of its parts a row lies,
// whether the others stood empty, whether anybody traded by day, an evening alone, and the evening of a Monday's night.
//
// Every scene is asked twice, with all of its rows as the history and with all but the first one coming live, one by
// one. A live row can add something and never takes it back, it changes nothing about a day that is over, and whoever
// keeps an answer hears of each change. In the last part a run lends its rows itself: over history, live, by trades,
// and saved and loaded in between.

namespace {
using namespace pineforge;
using internal::RowsOfRun;
using internal::ShownByRows;
using internal::TradingDay;
using Stamp = std::int64_t;

constexpr char zone[] = "Asia/Kuala_Lumpur";  // eight hours ahead of UTC all year
constexpr Stamp minute = 60'000;
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);  // the 1st is a Monday

// A clock on a day of January 2029. It reads such as 1830, and past 2400 it is one of the next day.
constexpr Stamp at(int day, int clock) {
    return ((before_january + day) * 1440 + clock / 100 * 60 + clock % 100 - 480) * minute;
}
std::string when(Stamp ms) {
    const Stamp clock = ms / minute + 480 - before_january * 1440;
    const auto two = [](Stamp number) { return std::to_string(100 + number).substr(1); };
    return std::to_string(clock / 1440) + ' ' + two(clock / 60 % 24) + ':' + two(clock % 60);
}

// From one clock up to another one. `late` is the end of an auction behind it.
struct Part {
    int day, from, to;
    int late = 0;
};
using Parts = std::vector<Part>;
struct Hours {
    const char* text;
    Parts parts;  // of each date: 0 is the date itself and -1 the one before
};
const Hours lunch{"0900-1130,1230-1500:23456", {{0, 900, 1130}, {0, 1230, 1500}}};
const Hours night{"1500-0500,0845-1345", {{-1, 1500, 2900}, {0, 845, 1345}}};
const Hours named_night{"1900-0745,0830-1320:23456", {{-1, 1900, 3145}, {0, 830, 1320}}};
const Hours whole_days{"1700-1700:23456", {{-1, 1700, 4100}}};
const Hours evenings{"1800-1700:23456", {{-1, 1800, 4100}}};
const Hours auction{"0930-1600E0930-1606:23456", {{0, 930, 1600, 1606}}};
const Hours evening{"1900F-2300F,0700-1830:23456", {{-1, 1900, 2300}, {0, 700, 1830}}};

enum Said { no, yes, nothing };
std::optional<bool> answer(Said said) { return said == nothing ? std::nullopt : std::optional(said == yes); }

struct Scene {
    const char* name;
    const Hours& hours;
    int width;   // of a row, in minutes
    Parts rows;  // one behind the other, from the first clock up to the second one
    int date;
    std::vector<std::size_t> traded;  // the places of its parts with a row
    bool all_known;
    Said by_day;
    std::optional<Part> late_alone = {};
    Said right_before = nothing;
    bool by_later_ones = false;  // whether only rows behind the date show the last answer: none does so live
    Parts parts = {};            // of this date, where its night lies on another evening
    bool goes_on_live = false;   // whether a live run takes the single row at its opening for trading
    bool prints = false;         // whether the run was told that its feed sends them
    bool of_the_night = false;   // whether a history sees by its next row that the evening is none by itself
};

const std::vector<Scene> scenes{
    // The 20th is a Saturday.
    {"a Saturday that trades", lunch, 30,
     {{19, 900, 1130}, {19, 1230, 1500}, {20, 900, 1130}, {20, 1230, 1500}, {22, 900, 1130}}, 20, {0, 1}, true, yes},
    {"a Saturday without a row", lunch, 30, {{19, 900, 1130}, {22, 900, 1130}}, 20, {}, true, no},
    {"data that end on a Saturday", lunch, 30, {{19, 900, 1130}, {20, 900, 1130}}, 20, {0}, false, yes},
    {"data that begin on a Saturday", lunch, 30, {{20, 1230, 1500}, {22, 900, 1130}}, 20, {1}, false, yes},
    {"a row in the break that reaches the part behind it", lunch, 60,
     {{19, 900, 1100}, {20, 1200, 1300}, {22, 900, 1100}}, 20, {1}, true, yes},
    {"a row in the break that ends there", lunch, 15,
     {{19, 900, 915}, {20, 1200, 1215}, {22, 900, 915}}, 20, {}, true, no},
    {"a row ahead of the first part that reaches it", lunch, 60,
     {{19, 900, 1100}, {20, 830, 930}, {22, 900, 1100}}, 20, {}, true, no},
    // A print at the close of the day before is alone there, and round the clock the next part opens with it.
    {"a print at Friday's close", whole_days, 60, {{18, 1700, 4100}, {19, 1700, 1800}, {21, 1700, 1900}}, 20, {}, true,
     no},
    {"two rows from Friday's close on", whole_days, 60, {{18, 1700, 4100}, {19, 1700, 1900}, {21, 1700, 1900}}, 20, {0},
     true, yes},
    {"one row behind Friday's close", whole_days, 60, {{18, 1700, 4100}, {19, 1800, 1900}, {21, 1700, 1900}}, 20, {0},
     true, yes},
    // The 24th is a Wednesday off. Live nobody knows yet whether a second row comes behind Tuesday's close. The market
    // goes on, unless the feed has sent a print at the last close that nobody traded behind: Friday's here.
    {"a row alone at Tuesday's close", whole_days, 60,
     {{18, 1700, 4100}, {21, 1700, 4100}, {22, 1700, 4100}, {23, 1700, 1800}, {24, 1700, 1900}}, 24, {}, true, no, {},
     nothing, false, {}, true},
    {"a row alone at Tuesday's close and one at Friday's", whole_days, 60,
     {{18, 1700, 4200}, {21, 1700, 4100}, {22, 1700, 4100}, {23, 1700, 1800}, {24, 1700, 1900}}, 24, {}, true, no},
    {"a row alone at Tuesday's close in a run that was told of prints", whole_days, 60,
     {{18, 1700, 4100}, {21, 1700, 4100}, {22, 1700, 4100}, {23, 1700, 1800}, {24, 1700, 1900}}, 24, {}, true, no, {},
     nothing, false, {}, false, true},
    {"a night in front of a day off", night, 60,
     {{23, 845, 1345}, {23, 1500, 2900}, {24, 1500, 2900}, {25, 845, 1345}}, 24, {0}, true, no},
    {"a row between the night and the day", night, 60, {{23, 845, 945}, {24, 800, 900}, {25, 845, 945}}, 24, {1}, true,
     yes},
    {"a row in the auction behind the close", auction, 6, {{23, 930, 936}, {24, 1600, 1606}, {25, 930, 936}}, 24, {0},
     true, yes},
    {"an evening alone", auction, 60, {{23, 930, 1030}, {24, 1606, 1806}, {25, 930, 1030}}, 24, {}, true, no,
     Part{24, 1606, 1806}},
    {"an evening alone up to midnight", auction, 60, {{23, 930, 1030}, {24, 2206, 2406}, {25, 930, 1030}}, 24, {}, true,
     no, Part{24, 2206, 2400}},
    {"an evening alone up to the next night", evening, 60, {{23, 700, 800}, {24, 1830, 1930}, {25, 700, 800}}, 24, {},
     true, no, Part{24, 1830, 1900}},
    // The night opens at 19:00. It cuts the first of these rows of an hour, and the next one comes right then.
    {"the same with a night behind it", evening, 60,
     {{23, 700, 800}, {24, 1830, 1900}, {24, 1900, 2200}, {25, 700, 800}}, 24, {}, true, no, Part{24, 1830, 1900}},
    {"a row that goes on into the night", evening, 60, {{23, 700, 800}, {24, 1830, 2130}, {25, 700, 800}}, 24, {}, true,
     no, Part{24, 1830, 1900}, nothing, false, {}, false, false, true},
    {"a row on a Sunday, just ahead of Monday's opening", evenings, 30,
     {{18, 1800, 4100}, {21, 1730, 1800}, {21, 1800, 4100}}, 21, {}, true, no},
    // The 22nd is a Monday. The text puts its night on the evening of Friday, the 19th.
    {"a Monday's night on Sunday", named_night, 60,
     {{19, 830, 930}, {21, 1900, 3145}, {22, 830, 1320}, {23, 830, 930}}, 22, {0, 1}, true, yes, {}, yes},
    {"a Monday's night on Friday", named_night, 60, {{19, 1900, 3145}, {22, 830, 1320}, {23, 830, 930}}, 22, {1}, true,
     yes, {}, no},
    {"the same with the night on Friday among its parts", named_night, 60,
     {{19, 830, 930}, {19, 1900, 3145}, {22, 830, 1320}, {23, 830, 930}}, 22, {0, 1}, true, yes, {}, no, false,
     {{19, 1900, 3145}, {22, 830, 1320}}},
    {"rows on both evenings", named_night, 60, {{19, 1900, 2000}, {21, 1900, 2000}, {23, 830, 930}}, 22, {0}, true, no,
     {}, no},
    {"a Monday without a night, behind one on Sunday", named_night, 60,
     {{14, 1900, 2000}, {15, 830, 930}, {22, 830, 930}, {23, 830, 930}}, 22, {1}, true, yes, {}, yes},
    {"a Monday without a night, in front of one on Sunday", named_night, 60,
     {{22, 830, 930}, {28, 1900, 2000}, {29, 830, 930}}, 22, {1}, false, yes, {}, yes, true},
    {"a Tuesday's night", named_night, 60, {{21, 1900, 2000}, {22, 1900, 2000}, {24, 830, 930}}, 23, {0}, true, no},
    {"hours that name no days, on Friday", night, 60,
     {{19, 845, 945}, {19, 1500, 1600}, {22, 845, 945}, {23, 845, 945}}, 22, {1}, true, yes, {}, no},
    {"hours that name no days, on Sunday", night, 60,
     {{19, 845, 945}, {21, 1500, 1600}, {22, 845, 945}, {23, 845, 945}}, 22, {0, 1}, true, yes, {}, yes},
};

TradingDay made(int date, const Parts& parts) {
    TradingDay day;
    day.date = before_january + date;
    for (const auto& part : parts)
        day.parts.push_back({at(part.day, part.from), at(part.day, part.to),
                             at(part.day, part.late ? part.late : part.to), at(part.day, part.from)});
    day.opens = day.parts.front().from;
    day.closes = day.parts.back().to;
    return day;
}
TradingDay by_the_hours(const Hours& hours, int date) {
    auto parts = hours.parts;
    for (auto& part : parts) part.day += date;
    return made(date, parts);
}
TradingDay asked(const Scene& scene) {
    return scene.parts.empty() ? by_the_hours(scene.hours, scene.date) : made(scene.date, scene.parts);
}
std::vector<Bar> rows_of(const Parts& stretches, int width) {
    std::vector<Bar> rows;
    for (const auto& [day, from, to, late] : stretches)
        for (auto ms = at(day, from); ms < at(day, to); ms += width * minute) rows.push_back({1, 1, 1, 1, 1, ms});
    return rows;
}

std::string text(const ShownByRows& shown) {
    const auto word = [](const std::optional<bool>& said) { return !said ? "not known" : *said ? "yes" : "no"; };
    const auto of = [](const TradingDay::Part& part) { return ' ' + when(part.from) + " to " + when(part.to) + ','; };
    std::string all = "traded";
    for (const auto& part : shown.traded) all += of(part);
    all += shown.all_known ? " nowhere else; by day: " : " perhaps elsewhere; by day: ";
    all += word(shown.by_day);
    all += std::string("; the night right before: ") + word(shown.night_right_before);
    return shown.late_alone ? all + "; an evening alone," + of(*shown.late_alone) : all;
}
ShownByRows right(const Scene& scene, bool in_a_live_run) {
    const auto day = asked(scene);
    ShownByRows shown;
    for (const auto place : scene.traded) shown.traded.push_back(day.parts[place]);
    // A live run doesn't know what is still to come.
    shown.all_known = scene.all_known && !in_a_live_run;
    if (scene.by_day == yes || shown.all_known) shown.by_day = answer(scene.by_day);
    if (in_a_live_run && scene.goes_on_live) {
        shown.traded.push_back(day.parts.front());
        shown.by_day = true;
    }
    if (!in_a_live_run || !scene.by_later_ones) shown.night_right_before = answer(scene.right_before);
    if (const auto& late = scene.late_alone; late && (in_a_live_run || !scene.of_the_night)) {
        const auto from = at(late->day, late->from), to = at(late->day, late->to);
        shown.late_alone = TradingDay::Part{from, to, to, from};
    }
    return shown;
}

bool ok = true;
void hold(const std::string& what, const std::string& got, const std::string& expected) {
    if (got == expected) return;
    ok = false;
    std::cerr << "FAIL " << what << ": expected " << expected << "\n    got " << got << '\n';
}

SymInfo symbol_with(const Hours& hours) {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = hours.text;
    return symbol;
}

// The rows of a scene, of which `known` are the history.
class Market {
public:
    Market(const Hours& hours, const Parts& stretches, int width, std::size_t known, bool prints = false)
        : hours_(hours), symbol_(symbol_with(hours)), bars_(rows_of(stretches, width)) {
        rows_.take_history(bars_.data(), known ? known : bars_.size(), width * minute);
        rows_.prints = prints;
    }
    const std::vector<Bar>& bars() const { return bars_; }
    void comes(const Bar& row) { rows_.note(row.timestamp, zone, hours_.text); }
    std::pair<std::string, std::uint64_t> asked_for(const TradingDay& day) const {
        const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol_, nullptr, nullptr, nullptr, nullptr,
                                                   nullptr, nullptr, false, nullptr, &rows_);
        const int date = static_cast<int>(day.date - before_january);
        return {text(internal::shown_by_rows(by_the_hours(hours_, date - 1), day, by_the_hours(hours_, date + 1), zone,
                                             hours_.text)),
                internal::shown_by_rows_mark(zone, hours_.text)};
    }

private:
    const Hours& hours_;
    const SymInfo symbol_;
    const std::vector<Bar> bars_;
    RowsOfRun rows_;
};

void shows_what_the_rows_tell(const Scene& scene) {
    const auto day = asked(scene);
    const Market history(scene.hours, scene.rows, scene.width, 0);
    hold(std::string(scene.name) + ", history", history.asked_for(day).first, text(right(scene, false)));

    Market live(scene.hours, scene.rows, scene.width, 1, scene.prints);
    const auto next_opens = by_the_hours(scene.hours, scene.date + 1).opens;
    auto before = live.asked_for(day);
    for (std::size_t place = 1; place < live.bars().size(); ++place) {
        const auto& row = live.bars()[place];
        live.comes(row);
        live.comes(row);  // the same one a second time, as with each of its trades
        const auto now = live.asked_for(day);
        const auto name = std::string(scene.name) + ", live, the row of " + when(row.timestamp);
        if (row.timestamp >= next_opens) hold(name + " behind the day", now.first, before.first);
        if (now.first != before.first && now.second == before.second) hold(name, "the same mark", "another one");
        before = now;
    }
    hold(std::string(scene.name) + ", live", before.first, text(right(scene, true)));
}

// Whoever keeps a day drops it with each new mark, so a row that shows nothing new leaves the mark alone.
void keeps_its_mark_within_a_part() {
    Market live(lunch, {{19, 900, 1130}, {20, 900, 1130}}, 1, 150);
    const auto day = by_the_hours(lunch, 20);
    int changes = 0;
    auto mark = live.asked_for(day).second;
    for (std::size_t place = 150; place < live.bars().size(); ++place) {
        live.comes(live.bars()[place]);
        const auto now = live.asked_for(day).second;
        changes += now != mark;
        mark = now;
    }
    hold("150 rows in one part", std::to_string(changes) + " new marks", "2 new marks");
}

void is_silent_without_rows_within_the_day() {
    const auto bars = rows_of({{19, 900, 1130}, {20, 900, 1130}, {22, 900, 1130}}, 30);
    const auto symbol = symbol_with(lunch);
    RowsOfRun days;
    days.take_history(bars.data(), bars.size(), 0);  // these take a day or longer
    for (const auto* const rows : {static_cast<const RowsOfRun*>(nullptr), static_cast<const RowsOfRun*>(&days)}) {
        const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol, nullptr, nullptr, nullptr, nullptr,
                                                   nullptr, nullptr, false, nullptr, rows);
        hold(rows ? "rows of days" : "no rows",
             text(internal::shown_by_rows(by_the_hours(lunch, 19), by_the_hours(lunch, 20), by_the_hours(lunch, 21),
                                          zone, lunch.text)),
             text(ShownByRows{}));
    }
}

// Asks on each of its bars for Saturday, the 20th.
class Script final : public source::PineStrategyHost {
public:
    std::vector<std::string> said;

    explicit Script(const Hours& hours) : hours_(hours) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours.text);
    }

private:
    void on_source_bar(const Bar&) override {
        said.push_back(text(internal::shown_by_rows(by_the_hours(hours_, 19), by_the_hours(hours_, 20),
                                                    by_the_hours(hours_, 21), syminfo_.timezone, syminfo_.session)));
    }
    bool save_script_state(save::Writer&) const override { return true; }
    bool load_script_state(save::Reader&) override { return true; }

    const Hours& hours_;
};

std::string traded(const Hours& hours, const std::vector<std::size_t>& parts, bool all_known) {
    ShownByRows shown;
    const auto day = by_the_hours(hours, 20);
    for (const auto place : parts) shown.traded.push_back(day.parts[place]);
    shown.all_known = all_known;
    if (!parts.empty() || all_known) shown.by_day = !parts.empty();
    return text(shown);
}
void hold_each(const std::string& run, const Script& script, const std::vector<std::string>& expected) {
    if (script.said.size() != expected.size())
        return hold(run, std::to_string(script.said.size()) + " bars; " + script.last_error(),
                    std::to_string(expected.size()) + " bars");
    for (std::size_t bar = 0; bar < expected.size(); ++bar)
        hold(run + ", bar " + std::to_string(bar), script.said[bar], expected[bar]);
}

// Friday, Saturday and Monday morning, in rows of half an hour, and where each of them begins.
const Parts a_weekend{{19, 900, 1130}, {19, 1230, 1500}, {20, 900, 1130}, {20, 1230, 1500}, {22, 900, 1000}};
constexpr std::size_t saturday = 10, its_afternoon = 15, monday = 20;

// What a live run knows on each of these rows.
std::vector<std::string> as_they_come(std::size_t from, std::size_t until) {
    std::vector<std::string> said;
    for (; from < until; ++from)
        said.push_back(from < saturday        ? traded(lunch, {}, false)
                       : from < its_afternoon ? traded(lunch, {0}, false)
                                              : traded(lunch, {0, 1}, false));
    return said;
}
bool takes(Script& run, const std::vector<Bar>& bars, std::size_t from, std::size_t until) {
    while (from < until && run.stream_push_bar(bars[from])) ++from;
    return from == until;
}

void a_run_lends_its_rows() {
    auto bars = rows_of(a_weekend, 30);
    Script history(lunch);
    history.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    hold_each("a run over history", history, std::vector<std::string>(bars.size(), traded(lunch, {0, 1}, true)));

    Script live(lunch);
    if (live.stream_begin(bars.data(), static_cast<int>(saturday), "30", "30")
        && takes(live, bars, saturday, bars.size())) (void)live.stream_end(false);
    hold_each("a live run", live, as_they_come(0, bars.size()));
}

// A trade can come long behind the opening of its row. The one in the row at Friday's close is the print there.
void a_live_run_dates_a_trade_by_its_row() {
    for (const bool goes_on : {false, true}) {
        const auto bars = rows_of({{19, 1500, 1700}}, 60);
        Script live(whole_days);
        bool taken = live.stream_begin(bars.data(), static_cast<int>(bars.size()), "60", "60");
        std::vector<Stamp> trades{at(19, 1700) + 3000, at(21, 1700) + 2000, at(21, 1800) + 2000};
        if (goes_on) trades.insert(trades.begin() + 1, at(19, 1800) + 5000);
        std::uint64_t number = 0;
        for (const auto time : trades) taken = taken && live.stream_push_tick({time, ++number, 1, 1});
        const auto expected = goes_on ? traded(whole_days, {0}, false) : traded(whole_days, {}, false);
        const std::string name = goes_on ? "a trade an hour behind Friday's close" : "a trade behind Friday's close";
        hold(name, taken && !live.said.empty() ? live.said.back() : "no bar; " + live.last_error(), expected);
    }
}

void a_loaded_run_knows_what_its_rows_have_shown() {
    const auto bars = rows_of(a_weekend, 30);
    Script first(lunch);
    if (!first.stream_begin(bars.data(), static_cast<int>(saturday), "30", "30")
        || !takes(first, bars, saturday, monday)) return hold("a run to be saved", first.last_error(), "no error");
    save::FileWriter file({"this build", "these settings", 0, first.stream_state_hash()});
    save::save_run(first, file);
    const std::string bytes = file.finish();

    Script second(lunch);
    save::FileReader saved(bytes);
    saved.require("this build", "these settings");
    save::load_run(second, bars.data(), static_cast<int>(saturday), "30", "30", saved);
    saved.done();
    second.said.clear();
    if (takes(second, bars, monday, bars.size())) (void)second.stream_end(false);
    hold_each("a run that was saved and loaded", second, as_they_come(monday, bars.size()));
}
}  // namespace

int main() {
    for (const auto& scene : scenes) shows_what_the_rows_tell(scene);
    keeps_its_mark_within_a_part();
    is_silent_without_rows_within_the_day();
    a_run_lends_its_rows();
    a_live_run_dates_a_trade_by_its_row();
    a_loaded_run_knows_what_its_rows_have_shown();
    return ok ? 0 : 1;
}
