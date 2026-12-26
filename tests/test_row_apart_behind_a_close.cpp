#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A row that opens exactly at the close of a day is the print there, such as the closing auction, also if one more
// row comes a good while behind it: 13:30, and then 14:30. "A later one that stands alone changes nothing: where
// trading goes on behind a close there is no pause. Two bars in a row show that, the first of them at the close or
// behind it and the next one no more than one bar of the file later" (docs/pages/mtf.md). A single row at 13:33 in the
// place of 13:30 stands alone as well: that day ends with its last row inside the hours, and every other day keeps its
// own print. The same goes for a row in front of a break.
//
// The day has the print then, with its volume: request.security(..., "D", close), the same of the day before, a chart
// of days that the run joins, time("D") and session.islastbar_regular. A live run says on every chart bar what its own
// finished run says, from its first day on, but for one date without a print and the next one (`expected`). And it is
// the same for the rows of a feed beside the chart and for those of another symbol: one bar is as long as the rows that
// are asked.
//
// Two rows like that show that the market trades on, and so does an early one of the next date. From there on no row at
// a close counts. Behind an early close the usual hours go on, so there no row may follow at all. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int whole_day = 1440;
// Eight dates from Monday, 3 March 2031, on, without the weekend.
constexpr int dates = 8;
constexpr Stamp date_of(int date) { return native_calendar::native_civil_days(2031, 3, 3) + date + date / 5 * 2; }

// Times are in minutes from the midnight that begins the date, where the market is.
struct Part {
    int from, until;
};
struct Beside {
    std::vector<int> rows;  // that open outside the hours,
    std::vector<int> own;   // and those of them that belong to the day
};
struct Scene {
    std::string name, hours, zone = "UTC";
    int ahead = 0;            // of UTC, in minutes
    std::vector<Part> parts;  // where the rows inside the hours open
    int step = 5;             // the length of a row
    Beside every;             // what each date has beside them,
    int other = -1;           // but not this one
    Beside then;
    std::string early;        // the hours of that one, where it closes early,
    std::vector<Part> early_parts;
    std::vector<int> lengths;  // of the chart's bars, in minutes
    bool flags = true;         // whether the hours are one session for session.islastbar
    bool live = true;          // whether a live run can know as much as the finished one
};

struct Row {
    Bar bar;
    int date, at;
    bool own;
};
std::vector<Row> rows_of(const Scene& scene) {
    std::vector<Row> rows;
    for (int date = 0; date < dates; ++date) {
        const bool other = date == scene.other;
        const auto& beside = other ? scene.then : scene.every;
        std::vector<std::pair<int, bool>> times;
        for (const Part& part : other && !scene.early.empty() ? scene.early_parts : scene.parts)
            for (int at = part.from; at < part.until; at += scene.step) times.emplace_back(at, true);
        const auto inside = times.size();
        for (const int at : beside.rows)
            times.emplace_back(at, std::find(beside.own.begin(), beside.own.end(), at) != beside.own.end());
        std::vector<int> outside;
        for (auto i = inside; i < times.size(); ++i) outside.push_back(times[i].first);
        std::sort(times.begin(), times.end());
        for (const auto& [at, own] : times) {
            const double price = 100 + 0.25 * static_cast<double>(rows.size());
            const bool beside_hours = std::find(outside.begin(), outside.end(), at) != outside.end();
            // The auction is the biggest trade of its day.
            const double volume = !beside_hours ? 1 : own ? 500 : 40;
            const Stamp opens = (date_of(date) * whole_day + at - scene.ahead) * minute;
            rows.push_back({{price, price, price, price, volume, opens}, date, at, own});
        }
    }
    return rows;
}
std::vector<Bar> bars_of(const std::vector<Row>& rows) {
    std::vector<Bar> bars;
    for (const Row& row : rows) bars.push_back(row.bar);
    return bars;
}
int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

struct Day {
    double close = 0, volume = 0;
    bool operator==(const Day& other) const { return close == other.close && volume == other.volume; }
};
std::string text(const Day& day) { return std::to_string(day.close) + " with volume " + std::to_string(day.volume); }

// What a chart bar shows.
struct Look {
    Stamp opened = 0;
    Day own;           // the bar itself, on a chart of days
    Day day, before;   // the last day that is over, and the one before it
    Stamp time = 0;    // time("D")
    bool last = false;  // session.islastbar_regular
};
// A live run can't know whether a print comes. "If the day before had one, the day waits for its own, and ends with the
// next day's first bar if none comes. A day without its print costs the next one its own as well" (docs/pages/mtf.md):
// that one doesn't wait, and ends in front of its print.
std::vector<Look> expected(const Scene& scene, const std::vector<Row>& rows, int length, bool live) {
    std::vector<Look> looks;
    std::vector<Day> days(dates);
    std::vector<std::size_t> ends(dates);  // the chart bar with the last row of each day
    int open_date = -1, open_cell = 0;
    for (const Row& row : rows) {
        const bool whole = length == whole_day;
        // A chart of days holds the rows of its days alone.
        if (whole && !row.own) continue;
        const int first = scene.parts.front().from, cell = whole ? 0 : (row.at - first + whole_day) / length;
        if (looks.empty() || row.date != open_date || cell != open_cell) {
            Look look;
            look.opened = (date_of(row.date) * whole_day + (whole ? first : first - whole_day + cell * length)
                           - scene.ahead) * minute;
            look.time = na<Stamp>();
            looks.push_back(look);
            open_date = row.date;
            open_cell = cell;
        }
        if (!row.own) continue;
        auto& day = days[static_cast<std::size_t>(row.date)];
        day = {row.bar.close, day.volume + row.bar.volume};
        looks.back().own = day;
        looks.back().time = (date_of(row.date) * whole_day + first - scene.ahead) * minute;
        ends[static_cast<std::size_t>(row.date)] = looks.size() - 1;
    }
    for (const auto end : ends) looks[end].last = true;
    if (live && scene.other >= 0 && !scene.every.own.empty() && scene.then.own.empty()) {
        const auto without = static_cast<std::size_t>(scene.other), next = without + 1;
        --ends[next];
        days[next] = looks[ends[next]].own;
        const Stamp opens = (date_of(scene.other + 1) * whole_day - scene.ahead) * minute;
        while (looks[ends[without]].opened < opens) ++ends[without];
    }
    for (std::size_t date = 0; date < days.size(); ++date)
        for (auto i = ends[date]; i < looks.size(); ++i) {
            looks[i].day = days[date];
            looks[i].before = date ? days[date - 1] : Day{};
        }
    return looks;
}

struct Chart final : source::PineStrategyHost {
    const std::string other;  // the timeframe of another symbol, whose rows are read
    std::vector<Look> looks;
    std::vector<std::pair<Stamp, Stamp>> rows;  // of that symbol, each with its time("D")

    Chart(const Scene& scene, std::string asked) : other(std::move(asked)) {
        set_syminfo_type("index");
        set_syminfo_timezone(scene.zone);
        set_syminfo_session(scene.hours);
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin long before the rows.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>((date_of(0) - 100) * whole_day * minute));
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
        if (!other.empty())
            register_security_eval(1, std::string("TEST:B"), other, input_tf_, false, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 1) {
            rows.emplace_back(bar.timestamp, day_at(bar.timestamp, other));
        } else if (complete) {
            if (bar.timestamp != opened_) before_ = day_;
            opened_ = bar.timestamp;
            day_ = {bar.close, bar.volume};
        }
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        looks.push_back({bar.timestamp, {bar.close, bar.volume}, day_, before_, day_at(bar.timestamp, script_tf_),
                         bool(session_islastbar_regular_)});
    }

private:
    Stamp day_at(Stamp at, const std::string& timeframe) const {
        return pine_time(at, "D", "", "", timeframe, syminfo_.timezone, syminfo_.session);
    }
    Day day_, before_;
    Stamp opened_ = 0;
};

std::string clock(const Scene& scene, Stamp stamp) {
    const auto minutes = stamp / minute + scene.ahead;
    const auto two = [](Stamp number) { return std::to_string(100 + number).substr(1); };
    const auto date = native_calendar::native_civil_date(minutes / whole_day);
    return std::to_string(date.month) + '-' + std::to_string(date.day) + ' ' + two(minutes % whole_day / 60) + ':'
        + two(minutes % 60);
}

enum class Run { history, live, beside };
constexpr const char* runs[]{"", ", live", ", with the rows as a feed beside the chart"};

bool check(const Scene& scene, int length, Run run) {
    const bool whole = length == whole_day;
    const std::string step = std::to_string(scene.step), chart = whole ? "1D" : std::to_string(length);
    const auto name = scene.name + ", rows of " + step + ", chart " + chart + runs[static_cast<int>(run)];
    const auto rows = rows_of(scene);
    const auto input = bars_of(rows);
    const auto want = expected(scene, rows, length, run == Run::live);

    Chart host(scene, {});
    bool played = true;
    if (!scene.early.empty()) {
        const auto civil = native_calendar::native_civil_date(date_of(scene.other));
        played = host.add_session_correction(static_cast<std::int32_t>(civil.year * 10'000 + civil.month * 100
                                                                       + civil.day), scene.early.c_str());
    }
    if (run == Run::history) {
        host.run(input.data(), count(input), step, chart);
    } else if (run == Run::beside) {
        std::vector<Bar> own;
        for (std::size_t i = 0, bar = 0; bar < want.size(); ++bar) {
            const Stamp until = want[bar].opened + length * minute;
            for (; i < rows.size() && input[i].timestamp < until; ++i) {
                if (own.size() == bar) {
                    own.push_back(input[i]);
                    own.back().timestamp = want[bar].opened;
                    continue;
                }
                own.back().high = own.back().close = input[i].close;
                own.back().volume += input[i].volume;
            }
        }
        played = played && host.set_aux_security_feed(input.data(), count(input), step);
        if (played) host.run(own.data(), count(own), chart, chart);
    } else {
        // The first date is known, the others come live.
        std::size_t known = 0;
        while (rows[known].date == 0) ++known;
        played = played && host.stream_begin(input.data(), static_cast<int>(known), step, chart);
        for (auto i = known; played && i < input.size(); ++i) played = host.stream_push_bar(input[i]);
        played = played && host.stream_end(false);
    }
    // The last chart bar isn't calculated where rows are missing at its end.
    if (!played || host.last_run_status() || !host.last_error().empty()
        || (host.looks.size() != want.size() && host.looks.size() + 1 != want.size())) {
        std::cerr << "NOT COMPARED " << name << ": expected " << want.size() << " chart bars without an error, got "
                  << host.looks.size() << ", status " << host.last_run_status() << ", error '" << host.last_error()
                  << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < host.looks.size(); ++i) {
        const Look &got = host.looks[i], &right = want[i];
        std::string said;
        const auto say = [&](const char* what, const std::string& wanted, const std::string& shown) {
            said += std::string(said.empty() ? "" : "; ") + what + " expected " + wanted + ", got " + shown;
        };
        if (got.opened != right.opened) say("its opening", clock(scene, right.opened), clock(scene, got.opened));
        if (whole && !(got.own == right.own)) say("the day's own bar", text(right.own), text(got.own));
        if (!(got.day == right.day)) say("\"D\"", text(right.day), text(got.day));
        if (!(got.before == right.before)) say("\"D\" of the day before", text(right.before), text(got.before));
        if (!whole && got.time != right.time)
            say("time(\"D\")", is_na(right.time) ? "na" : clock(scene, right.time),
                is_na(got.time) ? "na" : clock(scene, got.time));
        if (!whole && scene.flags && run == Run::history && got.last != right.last)
            say("session.islastbar_regular", right.last ? "true" : "false", got.last ? "true" : "false");
        if (said.empty() || wrong++) continue;
        std::cerr << "FAIL " << name << ", chart bar of " << clock(scene, right.opened) << ": " << said;
    }
    if (wrong) std::cerr << "; wrong on " << wrong << " of " << host.looks.size() << " chart bars\n";
    return !wrong;
}

// The rows are those of another symbol, and the chart has one bar for each hour of the same dates.
bool check_other(const Scene& scene) {
    const auto rows = rows_of(scene);
    const auto feed = bars_of(rows);
    const auto step = std::to_string(scene.step);
    const auto name = scene.name + ", rows of " + step + " of another symbol";
    std::vector<Bar> chart;
    for (int date = 0; date < dates; ++date)
        for (int at = 0; at < whole_day; at += 60)
            chart.push_back({1, 1, 1, 1, 1, (date_of(date) * whole_day + at - scene.ahead) * minute});
    std::vector<Stamp> ends;
    for (const Bar& row : feed) ends.push_back(row.timestamp + scene.step * minute);
    Scene coin;
    coin.hours = "24x7";
    Chart host(coin, step);
    const bool taken = host.set_symbol_feed("TEST:B", step, feed.data(), ends.data(), count(feed))
        && host.set_symbol_facts("TEST:B", "timezone", scene.zone)
        && host.set_symbol_facts("TEST:B", "session", scene.hours);
    if (taken) host.run(chart.data(), count(chart), "60", "60");
    if (!taken || host.last_run_status() || !host.last_error().empty() || host.rows.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " rows without an error, got "
                  << host.rows.size() << ", status " << host.last_run_status() << ", error '" << host.last_error()
                  << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Row& row = rows[i];
        const Stamp opens = (date_of(row.date) * whole_day + scene.parts.front().from - scene.ahead) * minute;
        const Stamp want = row.own ? opens : na<Stamp>(), got = host.rows[i].second;
        if (host.rows[i].first == row.bar.timestamp && got == want) continue;
        if (wrong++) continue;
        std::cerr << "FAIL " << name << ", its row of " << clock(scene, row.bar.timestamp)
                  << ": time(\"D\") there expected " << (is_na(want) ? "na" : clock(scene, want)) << ", got "
                  << (is_na(got) ? "na" : clock(scene, got));
    }
    if (wrong) std::cerr << "; wrong on " << wrong << " of " << rows.size() << " rows\n";
    return !wrong;
}

// A share that trades from 09:00 to 13:30. In a file of single minutes its last trade before the auction is at 13:24.
Scene share(const char* name, int step, Beside every) {
    Scene scene;
    scene.name = name;
    scene.hours = "0900-1330";
    scene.zone = "Asia/Taipei";
    scene.ahead = 480;
    scene.parts = {{540, step == 1 ? 805 : 810}};
    scene.step = step;
    scene.every = std::move(every);
    scene.lengths = {step, 60, whole_day};
    // A live run asks for every bar inside the hours.
    scene.live = step != 1;
    return scene;
}
// On one date the auction comes at 13:33. A row of five minutes or of thirty has it at 13:30 all the same, so that date
// is like the others. A row of one minute or of three opens at 13:33 and one of two minutes at 13:32. It stands alone
// behind the close then, and no day has it.
Scene put_off(const char* name, int step, std::vector<int> later) {
    constexpr int close = 810, late = 813;
    const int row = late / step * step;
    Beside every{{close}, {close}}, then{{row}, {}};
    if (row == close) then.own = {close};
    every.rows.insert(every.rows.end(), later.begin(), later.end());
    then.rows.insert(then.rows.end(), later.begin(), later.end());
    auto scene = share(name, step, std::move(every));
    scene.other = 3;
    scene.then = std::move(then);
    return scene;
}
Scene market(const char* name, const char* hours, std::vector<Part> parts, int step, Beside every) {
    Scene scene;
    scene.name = name;
    scene.hours = hours;
    scene.parts = std::move(parts);
    scene.step = step;
    scene.every = std::move(every);
    scene.lengths = {step, whole_day};
    return scene;
}
}  // namespace

int main() {
    const Scene auction = share("an auction and one row an hour later", 5, {{810, 870}, {810}});
    Scene traded_on = market("two rows behind the close on the first date, and one at it on the others", "0930-1600",
                             {{570, 960}}, 5, {{960}, {}});
    traded_on.other = 0;
    traded_on.then = {{965, 970}, {}};
    traded_on.flags = false;  // where no row follows, session.islastbar asks nothing else
    std::vector<Scene> scenes{
        auction,
        share("an auction and one row an hour later", 1, {{810, 870}, {810}}),
        put_off("an auction that is put off once", 1, {}),
        put_off("an auction that is put off once", 2, {}),
        put_off("an auction that is put off once", 3, {}),
        put_off("an auction that is put off once, and one row an hour later", 1, {870}),
        put_off("an auction that is put off once, and one row an hour later", 2, {870}),
        put_off("an auction that is put off once, and one row an hour later", 3, {870}),
        put_off("an auction that is put off once, and one row an hour later", 5, {870}),
        put_off("an auction that is put off once, and one row an hour later", 30, {870}),
        market("a row in front of a break and one apart in it", "0930-1200,1300-1600", {{570, 720}, {780, 960}}, 5,
               {{720, 750}, {720}}),
        market("a row in front of a break and one alone behind the close", "0930-1200,1300-1600",
               {{570, 720}, {780, 960}}, 5, {{720, 965}, {720}}),
        market("hours over midnight, a row at the close and one an hour later", "2200-0500", {{-120, 300}}, 5,
               {{300, 360}, {300}}),
        // From here on nothing changes.
        share("an auction alone", 5, {{810}, {810}}),
        share("the row an hour later alone", 5, {{870}, {}}),
        market("early rows, one at the close and one an hour later", "0930-1600", {{570, 960}}, 5,
               {{480, 960, 1020}, {}}),
        market("a row at the close and one right behind it", "0930-1600", {{570, 960}}, 1, {{960, 961}, {}}),
        traded_on,
        market("a row in front of a break alone", "0930-1200,1300-1600", {{570, 720}, {780, 960}}, 5, {{720}, {720}}),
        market("hours over midnight and a row at the close alone", "2200-0500", {{-120, 300}}, 5, {{300}, {300}}),
        market("a half day with a row at its close and one an hour later", "0930-1600", {{570, 960}}, 5,
               {{960}, {960}}),
    };
    Scene& half_day = scenes.back();
    half_day.other = 3;
    half_day.then = {{780, 840}, {}};
    half_day.early = "0930-1300";
    half_day.early_parts = {{570, 780}};
    half_day.live = false;    // it can't know yet what follows
    half_day.lengths = {5};   // a chart of days goes by the clock on such a date
    for (Scene& scene : scenes)
        if (scene.parts.size() > 1) scene.flags = scene.live = false;  // it takes announced prints alone in a break

    std::size_t checks = 0, wrong = 0;
    const auto tell = [&](bool right) { ++checks, wrong += !right; };
    for (const Scene& scene : scenes) {
        for (const int length : scene.lengths) tell(check(scene, length, Run::history));
        // A live run that joins its chart takes no bar outside the hours.
        if (scene.live) tell(check(scene, scene.step, Run::live));
    }
    tell(check(auction, 60, Run::beside));
    tell(check_other(auction));
    std::cout << checks << " runs, " << wrong << " wrong\n";
    return wrong ? 1 : 0;
}
