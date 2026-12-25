#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can hold the whole trading days of a market that opens in the evening, each stamped at the midnight of another
// place, some hours behind that opening. The stamp only dates such a day: it opens at the price of the first row of its
// session, and so it "begins with its session" (docs/pages/mtf.md). A day, a week, two weeks, a month and a quarter
// that are made of these days have that opening as their time, and with lookahead they show from there on. On a Sunday
// evening that is Monday's day already, and not Friday's up to the stamp. So it is beside a chart of an hour and one
// of four hours that the run joins, with a list of all trading days and without one, for a request in the script's
// text and for one that the script makes while it runs, also where the first few days on file open at other prices. "So
// it is at the midnight of any place and on all hours, also where these leave no close between two days" (the same
// page) and where they never close: then the stamp can be that of the date before, too, and lie in that one's session,
// in front of it or behind the close of its own. The prices say which date it is, also while one of the two places has
// summer time and the other one hasn't, and where only the summer's stamps don't show their dates by themselves: in
// winter the midnight of London is that of UTC, which names a date. But a day only comes a date earlier if it "holds
// all prices of that day" (the same page): on a quiet market it can open at the first price of the day before by
// chance. A share's official day opens with the regular hours, behind rows of the early morning. Its stamp lies there,
// it has the price of the row there, and it shows from there on, as recorded on TradingView. So does each day of a file
// that has a price of its own everywhere, on hours with a close: "where the prices tell nothing" (the same page) the
// stamp does. Without lookahead a bar shows with its last row. The dates and the prices are made up: the rows of an
// hour count from 1 on, and each trades at its number and a little below it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp first_monday = native_calendar::native_civil_days(2029, 1, 1);
// From a Monday to a Friday. A month and a quarter end between them, on a Sunday.
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 9, 3);
constexpr Stamp last_date = native_calendar::native_civil_days(2029, 11, 2);
// The same in spring. The clocks go forward on a Sunday, in New York two weeks ahead of London.
constexpr Stamp spring_from = native_calendar::native_civil_days(2029, 2, 5);
constexpr Stamp spring_until = native_calendar::native_civil_days(2029, 5, 4);
constexpr Stamp forward_here = native_calendar::native_civil_days(2029, 3, 11);
constexpr Stamp forward_there = native_calendar::native_civil_days(2029, 3, 25);

// The hours of a market, each counted from the midnight of the date that it trades for, and the days of its file.
struct Scene {
    const char *hours, *zone;
    int behind_utc, opens, closes, stamped;
    const char* place;  // of the stamp
    int night_ends = 0, day_opens = 0;
    bool whole = true;        // or each day on file has the hours from its stamp to 16:00 alone
    bool by_prices = false;   // whether nothing but the prices tells the date of a stamp
    bool every_date = false;  // whether it trades on a weekend, too
    bool in_spring = false;   // whether both places have summer time, and its days are those in spring
    bool quiet = false;       // whether each day on file opens at the first price of the one before
};
constexpr Scene scenes[]{
    {"1700-1600", "Etc/GMT+6", 6, -7, 16, -1, "midnight of a place an hour ahead"},
    {"1900-0700,0900-1300", "Etc/GMT+6", 6, -5, 13, -1, "midnight of a place an hour ahead", 7, 9},
    {"1800-1700", "Etc/GMT+5", 5, -6, 17, 1, "midnight of a place an hour behind"},
    {"1700-1700", "Etc/GMT+5", 5, -7, 17, 1, "midnight of a place an hour behind", 0, 0, true, true},
    {"1700-1700", "Etc/GMT+5", 5, -7, 17, -5, "midnight of a place five hours ahead", 0, 0, true, true},
    {"1700-1700:23456", "Etc/GMT+5", 5, -7, 17, -13, "midnight of a place thirteen hours ahead", 0, 0, true, true},
    {"24x7", "Etc/GMT", 0, 0, 24, 5, "midnight of a place five hours behind", 0, 0, true, true, true},
    {"24x7", "Etc/GMT", 0, 0, 24, -8, "midnight of a place eight hours ahead", 0, 0, true, true, true},
    {"0900-1600", "Etc/GMT+5", 5, 9, 16, -16, "midnight of a place sixteen hours ahead", 0, 0, true, true},
    {"0900-1300", "Etc/GMT-8", -8, 9, 13, 14, "midnight of a place fourteen hours behind", 0, 0, true, true},
    {"1700-1700", "America/New_York", 5, -7, 17, -5, "midnight in London", 0, 0, true, true, false, true},
    {"0900-1300", "Etc/GMT+5", 5, 9, 13, -10, "midnight of a place ten hours ahead, with the opening of the day before",
     0, 0, true, true, false, false, true},
    {"0400-2000", "Etc/GMT+5", 5, 4, 20, 10, "the opening of the regular hours", 0, 0, false}};

struct Day {
    Bar bar;
    Stamp date, opens;
};
struct Data {
    std::vector<Bar> rows;
    std::vector<Day> days;
    SessionDates list;
};
Data data_of(const Scene& scene) {
    const Stamp first = scene.in_spring ? spring_from : first_date, last = scene.in_spring ? spring_until : last_date;
    Data out;
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first_monday) % 7 > 4 && !scene.every_date) continue;
        const int summer_here = scene.in_spring && date > forward_here;
        const int summer_there = scene.in_spring && date > forward_there;
        const Stamp midnight = (date * 24 + scene.behind_utc - summer_here) * hour;
        const Stamp opens = midnight + scene.opens * hour;
        out.list.emplace_back(opens, midnight + scene.closes * hour);
        for (int at = scene.opens; at < scene.closes; ++at) {
            if (scene.night_ends <= at && at < scene.day_opens) continue;
            const auto number = static_cast<double>(out.rows.size() + 1);
            const Bar row{number, number, number - 0.25, number, 1, midnight + at * hour};
            out.rows.push_back(row);
            if (!scene.whole && (at < scene.stamped || at >= 16)) continue;
            if (out.days.empty() || out.days.back().date != date) {
                const bool as_before = scene.quiet && !out.days.empty();
                out.days.push_back({row, date, opens});
                Bar& day = out.days.back().bar;
                if (as_before) day.open = day.low = number - (scene.closes - scene.opens);
                day.timestamp = midnight + (scene.stamped + summer_here - summer_there) * hour;
                continue;
            }
            Bar& day = out.days.back().bar;
            day.high = day.close = number;
            day.volume += 1;
        }
    }
    return out;
}

enum class File { as_rows, first_days_differ, all_days_differ };
std::vector<Bar> file_of(const Data& data, File file) {
    std::vector<Bar> bars;
    for (const Day& day : data.days) {
        bars.push_back(day.bar);
        // Then it opens at a price that no row has.
        if (file == File::all_days_differ || (file == File::first_days_differ && bars.size() <= 3))
            bars.back().open += 0.25;
    }
    return bars;
}

// Which day, week, two weeks of the year, month or quarter holds a date.
Stamp period(const std::string& timeframe, Stamp date) {
    const Stamp week = (date - first_monday) / 7, month = native_calendar::native_civil_date(date).month;
    if (timeframe == "D") return date;
    if (timeframe == "W") return week;
    if (timeframe == "2W") return week / 2;
    return timeframe == "M" ? month : (month - 1) / 3;
}
// A requested bar: the numbers of its first and its last row, and its time.
struct Requested {
    int first, last;
    Stamp time;
};
std::vector<Requested> made_of_days(const Data& data, const std::string& timeframe, bool from_stamps) {
    std::vector<Requested> out;
    Stamp before = 0;
    for (const Day& day : data.days) {
        const auto its = period(timeframe, day.date);
        if (out.empty() || its != before)
            out.push_back({static_cast<int>(day.bar.open), 0, from_stamps ? day.bar.timestamp : day.opens});
        out.back().last = static_cast<int>(day.bar.close);
        before = its;
    }
    return out;
}

struct Request {
    std::string timeframe;
    bool ahead;  // with lookahead
};

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Bar>> reads;
    std::vector<Bar> chart;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Scene& scene, const std::vector<Request>& requests, bool made)
        : asked(requests), during(made), now_(requests.size()) {
        set_syminfo_type(scene.whole ? "futures" : "stock");
        set_syminfo_timezone(scene.zone);
        set_syminfo_session(scene.hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < asked.size(); ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        chart.push_back(bar);
    }

    std::vector<Bar> now_;
};

bool check(const Data& data, const Scene& scene, File file, const char* timeframe, bool listed, bool during) {
    const bool from_stamps = !scene.whole || file == File::all_days_differ;
    const auto name = std::string(scene.hours) + ", days stamped at " + scene.place
        + (file == File::first_days_differ ? ", the first three open at a price of their own"
            : file == File::all_days_differ ? ", each opens at a price of its own" : "")
        + ", a chart of " + timeframe + " minutes" + (listed ? ", all days listed" : "")
        + (during ? ", made while it runs" : ", written in the script");
    std::vector<Request> asked;
    for (const char* const its : {"D", "W", "2W", "M", "3M"}) {
        asked.push_back({its, true});
        if (scene.whole) asked.push_back({its, false});
    }
    Script script(scene, asked, during);
    const auto bars = file_of(data, file);
    if ((!listed || script.set_symbol_calendar(data.list))
        && script.set_native_security_feed("D", bars.data(), static_cast<int>(bars.size())))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", timeframe);
    if (!script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto text = [](int first, int last, Stamp time) {
        return "rows " + std::to_string(first) + '-' + std::to_string(last) + " from hour "
            + std::to_string((time - first_date * 24 * hour) / hour);
    };
    const auto number = [](double price) { return static_cast<int>(price); };
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto all = made_of_days(data, asked[i].timeframe, from_stamps);
        std::size_t wrong = 0;
        // Nothing tells whether the bar that the data end with goes on.
        for (std::size_t at = 0; at + 1 < script.reads.size(); ++at) {
            const Bar& of_chart = script.chart[at];
            const Requested* found = nullptr;
            for (const Requested& bar : all)
                if (asked[i].ahead ? bar.time <= of_chart.timestamp : bar.last <= number(of_chart.close)) found = &bar;
            if (!found || found == &all.front()) continue;  // the data can begin inside the first one
            const Bar& read = script.reads[at][i];
            const auto want = text(found->first, found->last, found->time);
            const auto got = read.timestamp ? text(number(read.open), number(read.close), read.timestamp) : "nothing";
            if (want == got || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].timeframe << '"'
                      << (asked[i].ahead ? " with lookahead" : "") << " on the chart bar of "
                      << text(number(of_chart.open), number(of_chart.close), of_chart.timestamp) << ": expected "
                      << want << ", got " << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.reads.size() - 1 << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes) {
        const auto data = data_of(scene);
        for (const File file : {File::as_rows, File::first_days_differ, File::all_days_differ}) {
            if ((!scene.whole || scene.quiet) && file != File::as_rows) continue;
            if (scene.by_prices && file == File::all_days_differ) continue;
            for (const char* const timeframe : {"60", "240"})
                for (const bool listed : {false, true})
                    for (const bool during : {false, true}) ok &= check(data, scene, file, timeframe, listed, during);
        }
    }
    return ok ? 0 : 1;
}
