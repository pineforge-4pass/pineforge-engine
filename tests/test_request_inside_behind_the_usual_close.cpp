#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Data can have rows at the usual close and behind it. The last bar within the hours has them, too: "an hour from
// 15:30 on then goes on to 16:30, and an array of 5 minutes has twelve elements there. Only a closing print, a single
// bar at the close itself, makes none of its own" (docs/pages/mtf.md, "Length of the array"). That print "belongs to
// the day that ends, on every chart, and to its week and its month" (docs/pages/timeframes.md), while late trading is
// in no day. And "a request inside the expression of another one runs as on a chart of the outer timeframe"
// (docs/pages/mtf.md): it reads every row of the outer bar, and none behind that.
//
// So each line below holds twice: for the requests alone on a chart of the outer timeframe, and for the same ones
// inside the outer request on other charts. That one can be known before the run or made during it. A bar is told by
// its opening and by the number of its rows, an array by the opening of its first bar and by how many it has.
//
// "Only a requested bar whose time is not over yet waits: the one in progress where the data end, or in a live run"
// (docs/pages/mtf.md, "Length of the array"). The "30" with the print lasts until 16:30. An hour from 15:30 on ends
// with it, but a day is over before that. The day waits for a print that the feed of a live run has announced, and on a
// chart of 30 minutes an hour does so, too. But "a live run can't know yet what follows" (the same page): inside the
// "30" of 15:30 on a longer chart the bars within the day are over with the hours, while history has the print, too.
//
// The rows are of 15 minutes, and a day has 26 of them from 09:30 to 16:00. They make up the chart's bars, or lie as a
// second feed beside bars of an hour. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp midnight(int date) { return native_calendar::native_civil_days(2035, 6, date) * 1440 * minute; }
constexpr Stamp at(int date, int clock) { return midnight(date) + (clock / 100 * 60 + clock % 100) * minute; }

struct Ask {
    const char* timeframe;
    bool array = false;
};
constexpr Ask inner[]{{"15"}, {"30"}, {"60"}, {"120"}, {"240"}, {"D"}, {"15", true}, {"2D"}, {"W"}};

struct Told {
    int date = 0, opens = 0, count = 0;  // no bar yet without a date
};
struct Line {
    const char* outer;
    Told bar;                 // the outer one itself
    std::vector<Told> shows;  // by inner request
};

// Friday is the 15th, and its week began on the 11th. Counted from the first weekday of the year on, it is the second
// day of a pair.
const std::vector<Line> late_trading{
    {"30", {15, 1530, 2}, {{15, 1545, 1}, {15, 1530, 2}, {15, 1430, 4}, {15, 1330, 8}, {15, 930, 16}, {15, 930, 26},
                           {15, 1530, 2}, {14, 930, 52}, {11, 930, 130}}},
    {"60", {15, 1530, 4}, {{15, 1615, 1}, {15, 1600, 2}, {15, 1530, 4}, {15, 1330, 8}, {15, 930, 16}, {15, 930, 26},
                           {15, 1530, 4}, {14, 930, 52}, {11, 930, 130}}},
    // Up to 17:00, inside the next hour.
    {"90", {15, 1530, 6}, {{15, 1645, 1}, {15, 1630, 2}, {15, 1530, 4}, {15, 1330, 8}, {15, 930, 16}, {15, 930, 26},
                           {15, 1530, 6}, {14, 930, 52}, {11, 930, 130}}},
    {"240", {15, 1330, 16}, {{15, 1715, 1}, {15, 1700, 2}, {15, 1630, 4}, {15, 1530, 8}, {15, 1330, 16}, {15, 930, 26},
                             {15, 1330, 16}, {14, 930, 52}, {11, 930, 130}}},
};

enum class Run { history, ends, live };  // `ends`: the data end with Friday's print
// `come`: a "30" from 15:30 on is read when the print has come already, as over history.
std::vector<Line> with_print(Run run, bool come = true) {
    const Told newest = run == Run::history ? Told{15, 1600, 1} : Told{15, 1530, 2};
    const Told one = come ? Told{15, 1430, 4} : Told{15, 1530, 2};
    const Told two = come ? Told{15, 1330, 8} : Told{15, 1530, 2};
    const Told four = come ? Told{15, 930, 16} : Told{15, 1330, 10};
    return {
        // The hour from 15:30 on has two rows and the print, and "240" from 13:30 on has ten and the print.
        {"60", {15, 1530, 3}, {{15, 1600, 1}, {15, 1600, 1}, {15, 1530, 3}, {15, 1530, 3}, {15, 1330, 11},
                               {15, 930, 27}, {15, 1530, 2}, {14, 930, 54}, {11, 930, 135}}},
        {"90", {15, 1530, 3}, {{15, 1600, 1}, {15, 1600, 1}, {15, 1530, 3}, {15, 1530, 3}, {15, 1330, 11},
                               {15, 930, 27}, {15, 1530, 2}, {14, 930, 54}, {11, 930, 135}}},
        {"240", {15, 1330, 11}, {{15, 1600, 1}, {15, 1600, 1}, {15, 1530, 3}, {15, 1530, 3}, {15, 1330, 11},
                                 {15, 930, 27}, {15, 1330, 10}, {14, 930, 54}, {11, 930, 135}}},
        {"D", {15, 930, 27}, {{15, 1600, 1}, newest, {15, 1530, 3}, {15, 1530, 3}, {15, 1330, 11}, {15, 930, 27},
                              {15, 930, 26}, {14, 930, 54}, {11, 930, 135}}},
        {"W", {11, 930, 135}, {{15, 1600, 1}, newest, {15, 1530, 3}, {15, 1530, 3}, {15, 1330, 11}, {15, 930, 27},
                               {11, 930, 130}, {14, 930, 54}, {11, 930, 135}}},
        // The bar before the print doesn't have it, and the day goes on.
        {"30", {15, 1530, 2}, {{15, 1545, 1}, {15, 1530, 2}, one, two, four, {14, 930, 27}, {15, 1530, 2},
                               {12, 930, 54}, {}}},
    };
}

// A run that is told of a date with hours of its own waits for the end of a bar that opens behind the close. No row
// follows on the same day: the "30" of 16:00 lasts longer than the 45 minutes up to 16:15, and the hour from 16:30 on
// longer than the "90" up to 17:00. So neither is over then. A bar that opens within the hours is over with them.
const std::vector<Line> up_to_1615{
    {"45", {15, 1530, 3}, {{15, 1600, 1}, {15, 1530, 2}, {15, 1530, 3}, {15, 1530, 3}, {15, 1330, 11}, {15, 930, 27},
                           {15, 1530, 2}, {14, 930, 54}, {11, 930, 135}}},
};
const std::vector<Line> up_to_1645{
    {"90", {15, 1530, 5}, {{15, 1630, 1}, {15, 1630, 1}, {15, 1530, 4}, {15, 1530, 5}, {15, 1330, 13}, {15, 930, 26},
                           {15, 1530, 5}, {14, 930, 52}, {11, 930, 130}}},
};

struct Rows {
    const char* name;
    int until;  // when the last one of each day ends, by the clock
    Run run;
    std::vector<Line> lines;
    bool beside = false;       // a second feed
    bool other_hours = false;  // the run knows a date behind the data that closes early
    bool listed = false;       // the run has a list of all trading days, which says what the hours say
};
const std::vector<Rows> data{
    {"late trading", 1730, Run::history, late_trading},
    {"a print", 1615, Run::history, with_print(Run::history)},
    {"a print beside bars of an hour", 1615, Run::history, with_print(Run::history), true},
    {"a print that ends the data", 1615, Run::ends, with_print(Run::ends)},
    {"a print, live", 1615, Run::live, with_print(Run::live, false)},
    {"a print, a later date closes early", 1615, Run::history, up_to_1615, false, true},
    {"late trading for 45 minutes, a later date closes early", 1645, Run::history, up_to_1645, false, true},
    {"a print, all days on a list", 1615, Run::history, with_print(Run::history), false, false, true},
    {"a print, live, all days on a list", 1615, Run::live, with_print(Run::live, false), false, false, true},
};

std::string told(Stamp opens, int count) {
    const auto time = opens / minute;
    return std::to_string(native_calendar::native_civil_date(time / 1440).day) + " June "
        + std::to_string(time % 1440 / 60 * 100 + time % 60) + '/' + std::to_string(count);
}
std::string told(const Bar& bar) { return told(bar.timestamp, static_cast<int>(bar.volume)); }
std::string told(const Told& bar) { return bar.date ? told(at(bar.date, bar.opens), bar.count) : "none"; }

// What generated code builds for a request that the script makes while it runs.
struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::vector<Bar> bars;

    explicit Inner(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (!complete) return;
            if (!cursor.lower_array || cursor.sub_bar_index == 0) bars.clear();
            bars.push_back(bar);
        }, [&] { if (cursor.lower_array) bars.clear(); });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    std::string shown() const {
        if (bars.empty()) return "none";
        return cursor.lower_array ? told(bars.front().timestamp, static_cast<int>(bars.size())) : told(bars.back());
    }
};

struct Script final : source::PineStrategyHost {
    enum class Way { alone, known, made };
    const Way way;
    const std::vector<Line>& lines;
    // By outer timeframe and by the opening of its bar: that bar, and what it shows inside.
    std::map<std::pair<std::string, Stamp>, std::pair<std::string, std::vector<std::string>>> reads;

    Script(Way asked, const std::vector<Line>& wanted) : way(asked), lines(wanted) {
        runtime_contexts().enable_history();
    }
    void ask(const std::string& timeframe, const Bar& bar) {
        auto& service = runtime_contexts();
        std::vector<std::string> shown;
        for (std::size_t i = 0; i < std::size(inner); ++i) {
            const auto handle = service.get_or_create({100 + i, inner[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Inner>(
                    make_runtime_security_cursor(inner[i].timeframe, false, false, inner[i].array));
            });
            service.advance(handle, runtime_security_frontier());
            shown.push_back(dynamic_cast<Inner&>(service.published(handle)).shown());
        }
        reads[{timeframe, bar.timestamp}] = {told(bar), shown};
    }
    void make(std::size_t i);

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; way == Way::known && i < lines.size(); ++i)
            register_security_eval(static_cast<int>(i), lines[i].outer, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) ask(lines[static_cast<std::size_t>(id)].outer, bar);
    }
    void on_source_bar(const Bar& bar) override {
        if (way == Way::alone) ask(lines.front().outer, bar);
        for (std::size_t i = 0; way == Way::made && i < lines.size(); ++i) make(i);
    }
};

struct Outer final : RuntimeContextEvaluator {
    Script& script;
    source::PineRuntimeSecurityCursor cursor;

    Outer(Script& owner, source::PineRuntimeSecurityCursor made) : script(owner), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            const source::PineRuntimeSecurityScope body(script, cursor);
            if (complete) script.ask(cursor.timeframe, bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void Script::make(std::size_t i) {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({i + 1, lines[i].outer, service.active_context()}, [&] {
        return std::make_unique<Outer>(*this, make_runtime_security_cursor(lines[i].outer, false, false, false));
    });
    service.advance(handle, runtime_security_frontier());
}

// A live run begins with the three days before Thursday, and its feed has announced the prints. The Monday behind
// the week shows that it is over, but where the data end with it.
bool check(const Rows& rows, const std::vector<Line>& lines, const std::string& chart, Script::Way way) {
    std::vector<Bar> input, hours;
    std::size_t known = 0;
    for (const int date : {11, 12, 13, 14, 15, 18}) {
        if (date == 18 && rows.run == Run::ends) break;
        if (date == 14) known = input.size();
        for (Stamp opens = at(date, 930); opens < at(date, rows.until); opens += 15 * minute) {
            // The row at 16:00 lies in the hour from 15:30 on.
            if ((opens - at(date, 930)) % (60 * minute) == 0) hours.push_back({100, 100, 100, 100, 0, opens});
            input.push_back({100, 100, 100, 100, 1, opens});
            hours.back().volume += 1;
        }
    }
    const std::string name = std::string(rows.name) + ", chart " + chart
        + (way == Script::Way::alone ? "" : way == Script::Way::known ? ", inside" : ", inside, made during the run");
    Script script(way, lines);
    script.set_syminfo_type("index");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0930-1600");
    if (rows.other_hours) (void)script.add_session_correction(20350622, "0930-1300");
    if (rows.listed) {
        // From the first weekday of the year on. The day 0 was a Thursday.
        SessionDates days;
        for (auto day = native_calendar::native_civil_days(2035, 1, 1); day * 1440 * minute <= midnight(22); ++day)
            if ((day + 3) % 7 < 5)
                days.emplace_back((day * 1440 + 570) * minute, (day * 1440 + 960) * minute);
        (void)script.set_symbol_calendar(days);
    }
    const int count = static_cast<int>(input.size());
    if (rows.run == Run::live) {
        script.set_syminfo_metadata("closing_prints", 1);
        if (script.stream_begin(input.data(), static_cast<int>(known), "15", chart)) {
            auto next = known;
            while (next < input.size() && script.stream_push_bar(input[next])) ++next;
            if (next == input.size()) (void)script.stream_end(false);
        }
    } else if (!rows.beside) {
        script.run(input.data(), count, "15", chart);
    } else if (script.set_aux_security_feed(input.data(), count, "15")) {
        script.run(hours.data(), static_cast<int>(hours.size()), "60", chart);
    }
    if (script.last_run_status() || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run without an error, got '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (const Line& line : lines) {
        const auto read = script.reads.find({line.outer, at(line.bar.date, line.bar.opens)});
        const auto fail = [&](const std::string& what, const std::string& expected, const std::string& got) {
            std::cerr << "FAIL [" << name << ", \"" << line.outer << "\" of " << told(line.bar) << "]" << what
                      << ": expected " << expected << ", got " << got << '\n';
            ok = false;
        };
        if (read == script.reads.end()) {
            fail("", "this bar", "none");
            continue;
        }
        const auto& [bar, shown] = read->second;
        if (bar != told(line.bar)) fail("", told(line.bar), bar);
        for (std::size_t i = 0; i < line.shows.size(); ++i) {
            const auto expected = told(line.shows[i]);
            if (shown[i] != expected)
                fail(std::string(" \"") + inner[i].timeframe + (inner[i].array ? "\", array" : "\""), expected,
                     shown[i]);
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Rows& rows : data) {
        // The bars beside a second feed are handed in, here only those of an hour.
        // expectation corrected: on a live chart of 30 minutes the "30" of 15:30 showed "60" 1530/2, "120" 1530/2 and
        // "240" 1330/10 -> 1430/4, 1330/8 and 930/16, because these bars go on with the print that the feed has
        // announced. A live run shows what the run over history shows: the same line of "a print" above.
        for (const Line& line : rows.run == Run::live ? with_print(Run::live) : rows.lines)
            if (!rows.beside) ok &= check(rows, {line}, line.outer, Script::Way::alone);
        // Live inside another request on the chart of an hour alone.
        std::vector<std::string> charts{"60"};
        if (rows.run != Run::live && !rows.beside) charts.push_back("15");
        // A request that the script makes asks when the chart bar is over, and the print has come by then.
        for (const auto& chart : charts) {
            ok &= check(rows, rows.lines, chart, Script::Way::known);
            ok &= check(rows, rows.run == Run::live ? with_print(Run::live) : rows.lines, chart, Script::Way::made);
        }
    }
    return ok ? 0 : 1;
}
