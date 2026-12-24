#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Hours such as 1700-1700 leave no close between two days, and a file of daily bars can cut them at another time.
// "There a daily bar stamped at 18:00 lasts from 18:00 to 18:00, and its date is still that of the hours that hold its
// stamp. So Friday's bar ends with Friday" (docs/pages/mtf.md). Its last hour is over at 18:00. So on a chart of an
// hour a request shows it with the chart bar that ends then, and on a chart of days, whose bars end at 17:00, with the
// next one, and never ahead of its time. Friday's bar and a week show at 17:00, for nobody trades behind that. That is
// so beside a list of all trading days, from 17:00 to 17:00, and without one, also for a day that the list or an entry
// for its date ends early. With lookahead on a chart of an hour a bar "shows from the first chart bar that opens then
// or later" (the same page). The exchange's months alone cut the requested months, and the days and the weeks are those
// of the list. "It is the same with days that a file cuts at any other time inside the hours, as at 11:00" (the same
// page). But one bar alone at another time than all others cuts nothing: it shows with the close of its day. And a file
// that is cut at 22:00 UTC all the year ends New York's days with their hours in winter, where nothing moves, and an
// hour later in summer. Ahead of the file's first bar and behind its last day the rows of the run make the days. But
// "the trading of a Sunday from 17:00 on belongs to Monday's" (the same page), also where the file begins with that
// Monday. On hours with a break "each bar of the exchange counts from the opening of its session, whatever stamp it
// carries" (the same page), also where the list joins two days.
//
// The file can have months beside its days, cut alike. Then "`2M` is made of two months. It ends with the last of them,
// at any hour at which the file cuts it" (the same page). It has the prices of the days in these, and none of the
// Monday behind them, which trades from an hour ahead of the cut. Where the volumes show the cut, each month on file
// "lasts from its stamp to the next one" (the same page), over a weekend, too. Behind the last one the rows make it.
//
// A request in the script's text and one that the script makes while it runs show the same. The dates and the prices
// are made up: each day trades at its number, from 1 on, and the exchange's bars close half a point above that. Their
// volumes don't change a value: with as much of it as such a bar holds rows "the prices of the run's own bars show" the
// cut (the same page), and with another one they don't.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp monday = native_calendar::native_civil_days(2024, 1, 1);
constexpr int weekday(Stamp date) { return static_cast<int>((date - monday) % 7); }
// From a Monday, the first weekday of its month, or from a Wednesday to a Friday. The clock is four hours behind UTC,
// and five up to that Sunday. The spring begins with a Friday, and its March and its May open with a Monday.
struct Dates {
    Stamp first, last, sunday;
    const char* zone;
    Stamp on_file = first + 16;  // the last date on file where that ends early
};
constexpr Dates july{native_calendar::native_civil_days(2030, 7, 1), native_calendar::native_civil_days(2030, 8, 9), 0,
                     "Etc/GMT+4"};
constexpr Dates from_wednesday{july.first + 2, july.last, 0, july.zone};
constexpr Dates february{native_calendar::native_civil_days(2027, 2, 1),
                         native_calendar::native_civil_days(2027, 3, 19),
                         native_calendar::native_civil_days(2027, 3, 14), "America/New_York"};
constexpr Dates spring{native_calendar::native_civil_days(2027, 1, 1), native_calendar::native_civil_days(2027, 5, 7),
                       0, july.zone, native_calendar::native_civil_days(2027, 3, 10)};

struct Ask {
    const char* timeframe;
    bool ahead = false;
};
enum class Twist {
    none,
    short_day,        // the list ends one day at 16:00
    short_by_entry,   // an entry for that date does, and the list as well if there is one
    file_ends_early,  // the rows go on
    one_alone,        // one bar of the file is stamped at 13:00
    breaks,           // the hours are 1700-1600, and the list opens one day at 16:00, where the one before closes
};
struct Run {
    const char* name;
    std::vector<Ask> asks;
    bool listed = true;
    const char* chart = "60";
    const char* file = "D";  // the units of its bars
    int stamped = -6;  // when the file cuts a day: at 18:00 on the evening before, or at 11:00
    int begins = -6;   // when the rows of the first date do
    Twist twist = Twist::none;
    // The first chart bar that is asked, by its hour on the first date. Ahead of the file's first bar, or up to its end
    // without a list, the runs at 18:00 ask what the rows give.
    int asked_from = -7;
    const Dates* dates = &july;

    Stamp special() const { return dates->first + 9; }  // the date of the twist, a Wednesday
    // An hour of a date, from its midnight on.
    Stamp at(Stamp date, int hours) const {
        const Stamp clock = date * 24 + hours;
        return (clock + (clock < dates->sunday * 24 + 2 ? 5 : 4)) * hour;
    }
    // When a date opens and closes.
    int opens(Stamp date) const { return twist == Twist::breaks && date == special() ? -8 : -7; }
    int closes(Stamp date) const {
        const bool early = twist == Twist::short_day || twist == Twist::short_by_entry;
        return twist == Twist::breaks || (early && date == special()) ? 16 : 17;
    }
    // When the file cuts that date. It keeps to one time by UTC, and in winter that is an hour earlier by this clock.
    int cut(Stamp date) const { return date < dates->sunday ? stamped - 1 : stamped; }
};
const Run runs[]{
    {"a list", {{"D"}, {"D", true}, {"W"}, {"W", true}, {"M"}, {"M", true}}},
    {"a list with a short day", {{"D"}, {"D", true}, {"W"}, {"M"}}, true, "60", "D", -6, -6, Twist::short_day},
    {"a list and an entry that end a day early", {{"D"}, {"W"}, {"M"}}, true, "60", "D", -6, -6, Twist::short_by_entry},
    {"no list, and an entry that ends a day early", {{"D"}}, false, "60", "D", -6, -6, Twist::short_by_entry},
    {"no list, such an entry and a chart of days", {{"D"}}, false, "1D", "D", -6, -6, Twist::short_by_entry},
    // The chart bar in which that day closes ends behind the close, and an hour ahead of the file's cut.
    {"a list, such an entry and a chart of two hours", {{"D"}}, true, "120", "D", -6, -6, Twist::short_by_entry},
    {"no list, such an entry and a chart of two hours", {{"D"}}, false, "120", "D", -6, -6, Twist::short_by_entry},
    {"a list and a chart of days", {{"D"}, {"W"}, {"M"}}, true, "1D"},
    {"a list and the exchange's months alone", {{"D"}, {"W"}, {"M"}}, true, "60", "M"},
    {"a list and days cut at 11:00", {{"D"}, {"D", true}, {"W"}, {"M"}}, true, "60", "D", 11, -7, Twist::none, 11},
    {"a list, days cut at 11:00 and a chart of days", {{"D"}, {"W"}, {"M"}}, true, "1D", "D", 11, 11},
    {"no list and days cut at 11:00", {{"D"}}, false, "60", "D", 11, -7, Twist::none, 34},
    {"a list, days at 17:00 and one bar alone at 13:00", {{"D"}}, true, "60", "D", -7, -7, Twist::one_alone},
    {"no list, and rows ahead of the file", {{"D"}}, false, "60", "D", -6, -7},
    {"no list, and rows ahead of a file from a Wednesday on", {{"D"}}, false, "60", "D", -6, -7, Twist::none, -7,
     &from_wednesday},
    {"no list and a chart of days", {{"D"}, {"W"}, {"M"}}, false, "1D"},
    {"no list, and rows behind the file", {{"D"}}, false, "60", "D", -6, -6, Twist::file_ends_early},
    {"a list that joins two days on hours with a break", {{"D"}, {"D", true}}, true, "60", "D", -7, -7, Twist::breaks},
    // 22:00 UTC is the close of the hours in New York's winter, and an hour behind it in summer.
    {"days cut at 22:00 UTC in winter and summer", {{"D"}, {"D", true}, {"W"}, {"M"}}, true, "60", "D", -6, -7,
     Twist::none, -7, &february},
    {"the same days and a chart of days", {{"D"}, {"W"}, {"M"}}, true, "1D", "D", -6, -7, Twist::none, -7, &february},
    {"the same days without a list", {{"D"}}, false, "60", "D", -6, -7, Twist::none, -7, &february},
    {"a list, and months beside the days", {{"2M"}, {"2M", true}, {"M"}}, true, "60", "DM", -6, -6, Twist::none, -7,
     &spring},
    {"the same files and a chart of days", {{"2M"}}, true, "1D", "DM", -6, -6, Twist::none, -7, &spring},
    {"the same files, a chart of days and no list", {{"2M"}}, false, "1D", "DM", -6, -6, Twist::none, -7, &spring},
    {"a list, months beside the days and rows behind the file", {{"2M"}}, true, "60", "DM", -6, -6,
     Twist::file_ends_early, -7, &spring},
    {"the same files, a chart of days and no list, and rows behind the file", {{"2M"}}, false, "1D", "DM", -6, -6,
     Twist::file_ends_early, -7, &spring},
};

// The first and the last price of a requested bar. Zeros stand for none.
struct Shown {
    double open = 0, close = 0;
    bool operator==(const Shown& other) const { return open == other.open && close == other.close; }
};
Shown shown(const Bar& bar) { return {bar.open, bar.close}; }
std::string text(const Shown& bar) {
    const auto price = [](double value) {
        const auto all = std::to_string(value);
        return all.substr(0, all.find('.') + 2);
    };
    return bar.open == 0 ? "nothing" : price(bar.open) + " to " + price(bar.close);
}

struct Day {
    Stamp date, opens, closes;
    double number;
    bool on_file;
};
std::vector<Day> days_of(const Run& run) {
    std::vector<Day> days;
    const Stamp first = run.dates->first;
    for (Stamp date = first; date <= run.dates->last; ++date) {
        if (weekday(date) > 4) continue;
        const Stamp opens = run.at(date, date == first ? run.begins : run.opens(date));
        days.push_back({date, opens, run.at(date, run.closes(date)), static_cast<double>(days.size() + 1),
                        run.twist != Twist::file_ends_early || date <= run.dates->on_file});
    }
    return days;
}

// Whether the exchange's bar of a day goes on behind the day's close, up to the next stamp. A Friday's doesn't.
bool goes_on(const Run& run, const Day& day) {
    return run.twist != Twist::breaks && run.twist != Twist::one_alone && weekday(day.date) != 4;
}
// When that bar begins and ends.
Stamp begins_at(const Run& run, const Day& day) {
    const bool with_first_row = weekday(day.date) == 0 || run.twist == Twist::breaks || run.twist == Twist::one_alone;
    return with_first_row ? day.opens : run.at(day.date, run.cut(day.date));
}
Stamp ends_at(const Run& run, const Day& day) {
    return goes_on(run, day) ? run.at(day.date, 24 + run.cut(day.date)) : day.closes;
}

// The day, the week or the month that a request shows on a chart bar. `by_volume`: whether the volumes show how long
// each bar of the file lasts.
Shown expected(const Run& run, const std::vector<Day>& days, const Ask& ask, Stamp opens, Stamp ends, bool by_volume) {
    const bool two = ask.timeframe[0] == '2';
    const char unit = ask.timeframe[two ? 1 : 0];
    const auto period = [&](Stamp date) -> Stamp {
        const int month = native_calendar::native_civil_date(date).month;
        return unit == 'D' ? date : unit == 'W' ? (date - monday) / 7 : two ? (month + 1) / 2 : month;
    };
    const bool official = run.file[0] == 'D' || unit == 'M', breaks = run.twist == Twist::breaks;
    Shown found, now;
    // What trades ahead of the file's first bar, which begins with its stamp if no list has the day. A Monday's that is
    // stamped on the Sunday has all of that evening: "the trading of a Sunday from 17:00 on belongs to Monday's"
    // (docs/pages/mtf.md). Then nothing shows until it is over.
    const Stamp first = run.dates->first;
    const bool of_sunday = weekday(first) == 0 && run.cut(first) < 0;
    if (!run.listed && !of_sunday && run.begins < run.cut(first) && run.at(first, run.cut(first)) <= ends)
        found = {1, 1};
    for (std::size_t i = 0; i < days.size(); ++i) {
        const Day& day = days[i];
        const bool begins = i == 0 || period(days[i - 1].date) != period(day.date);
        if (begins) now.open = day.number;
        now.close = day.number + (official && day.on_file ? 0.5 : 0);
        // With lookahead it is all of the last one that has opened by then, else the last one that is over.
        if (ask.ahead) {
            if (begins && (breaks ? day.opens : run.at(day.date, run.cut(day.date))) > opens) break;
            found = now;
            continue;
        }
        const bool over = i + 1 == days.size() || period(days[i + 1].date) != period(day.date);
        // A month on file lasts up to the stamp of the next one then.
        const bool to_next = by_volume && unit == 'M' && i + 1 < days.size()
            && std::string(run.file).find('M') != std::string::npos;
        const Stamp closes = !official || !day.on_file ? day.closes
            : to_next ? run.at(days[i + 1].date, run.cut(days[i + 1].date)) : ends_at(run, day);
        if (over && closes <= ends) found = now;
    }
    return found;
}

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Shown last;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) last = shown(bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<Stamp, std::vector<Shown>>> looks;  // by chart bar: first the requests in the script's text

    explicit Script(const Run& run) : asks_(run.asks), known_(run.asks.size()) {
        set_syminfo_type("forex");
        set_syminfo_timezone(run.dates->zone);
        set_syminfo_session(run.twist == Twist::breaks ? "1700-1600" : "1700-1700");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks_.size(); ++i)
            register_security_eval(static_cast<int>(i), asks_[i].timeframe, input_tf_, asks_[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asks_[place].ahead) known_[place] = shown(bar);
    }
    void on_source_bar(const Bar& bar) override {
        auto all = known_;
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks_.size(); ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, asks_[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asks_[i].timeframe, asks_[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            all.push_back(dynamic_cast<const Made&>(service.published(handle)).last);
        }
        looks.emplace_back(bar.timestamp, std::move(all));
    }

    const std::vector<Ask>& asks_;
    std::vector<Shown> known_;
};

// The exchange's bars of `unit`. It has no month that isn't over on file. By their volumes each has as many rows as lie
// in it.
std::vector<Bar> file_of(const Run& run, const std::vector<Day>& days, char unit, const std::vector<Bar>& rows,
                         bool by_volume) {
    const auto on_file = [&](const Day& day) {
        const auto month = native_calendar::native_civil_date(day.date).month;
        return unit == 'D' ? day.on_file : std::all_of(days.begin(), days.end(), [&](const Day& other) {
            return other.on_file || native_calendar::native_civil_date(other.date).month != month;
        });
    };
    std::vector<Bar> file;
    std::vector<SessionPeriod> held;  // when each of them begins and ends
    int before = 0;                   // the month of the last one
    for (const Day& day : days) {
        if (!on_file(day)) continue;
        const double price = day.number;
        const int month = native_calendar::native_civil_date(day.date).month;
        const bool new_month = month != before;
        before = month;
        const bool alone = run.twist == Twist::one_alone && day.date == run.special();
        if (unit == 'D' || new_month) {
            file.push_back({price, price + 0.5, price, price + 0.5, 1,
                            run.at(day.date, alone ? 13 : run.cut(day.date))});
            held.push_back({begins_at(run, day), ends_at(run, day)});
        } else {
            file.back().high = file.back().close = price + 0.5;
            held.back().close = ends_at(run, day);
        }
    }
    for (std::size_t i = 0; by_volume && i < file.size(); ++i) {
        file[i].volume = 0;
        for (const Bar& row : rows)
            if (held[i].open <= row.timestamp && row.timestamp < held[i].close) file[i].volume += row.volume;
    }
    return file;
}

bool check(const Run& run, bool by_volume) {
    const auto name = std::string(run.name) + (by_volume ? ", shown by the volumes" : "");
    const auto days = days_of(run);
    const bool of_days = run.chart[1] == 'D';
    const Stamp width = run.chart[0] == '6' ? hour : 2 * hour;  // of a chart bar in hours
    std::vector<Bar> rows;
    std::vector<Stamp> ends;  // of the chart bars, which count from where their day opens
    std::vector<SessionDates::value_type> list;
    for (const Day& day : days) {
        const double price = day.number;
        const Stamp opens = run.at(day.date, run.opens(day.date));
        list.emplace_back(opens, day.closes);
        if (of_days) ends.push_back(day.closes);
        for (Stamp time = day.opens; time < day.closes; time += hour) {
            rows.push_back({price, price, price, price, 1, time});
            const Stamp end = opens + ((time - opens) / width + 1) * width;
            if (!of_days && (ends.empty() || ends.back() != end)) ends.push_back(end);
        }
    }
    Script script(run);
    const auto special = native_calendar::native_civil_date(run.special());
    bool ready = (run.twist != Twist::short_by_entry
            || script.add_session_correction(
                static_cast<int>(special.year * 10000 + special.month * 100 + special.day), "1700-1600"))
        && (!run.listed || script.set_symbol_calendar(list));
    for (const char unit : std::string(run.file)) {
        const auto file = file_of(run, days, unit, rows, by_volume);
        ready = ready
            && script.set_native_security_feed(std::string(1, unit), file.data(), static_cast<int>(file.size()));
    }
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "60", run.chart);
    const auto bars = ends.size();
    if (!ready || !script.last_error().empty() || script.looks.size() != bars) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars << " chart bars and no error, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto count = run.asks.size();
    for (std::size_t request = 0; request < 2 * count; ++request) {
        const Ask& ask = run.asks[request % count];
        std::size_t wrong = 0;
        // The data end with the last bar.
        for (std::size_t bar = 0; bar + 1 < bars; ++bar) {
            const auto opens = script.looks[bar].first;
            if (opens < run.at(run.dates->first, run.asked_from)) continue;
            const Shown got = script.looks[bar].second[request];
            const Shown want = expected(run, days, ask, opens, ends[bar], by_volume);
            if (got == want || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << ask.timeframe << '"' << (ask.ahead ? " with lookahead" : "")
                      << (request < count ? "" : ", made while the script runs") << ", chart bar " << bar + 1
                      << ": expected " << text(want) << ", got " << text(got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << bars - 1 << " bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Run& run : runs)
        for (const bool by_volume : {false, true}) ok = check(run, by_volume) && ok;
    return ok ? 0 : 1;
}
