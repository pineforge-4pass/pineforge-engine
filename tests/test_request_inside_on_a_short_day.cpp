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

// A Wednesday closes early, and its rows go on behind that close until the usual one. "A request inside the
// expression of another one runs as on a chart of the outer timeframe" (docs/pages/mtf.md), whatever the run's
// own chart is. So the outer bar that reaches the early close ends the day inside of it, with the rows from
// before that close, and shows only those shorter bars that open before it. A bar of whole hours has every row
// of its hours, and none of 30 minutes follows that day (docs/pages/timeframes.md, "Holidays and dates with
// hours of their own"). A day that is shorter than the chart's bars ends at the close, too. The chart's own day
// has all of its rows. An array of the next morning holds nothing of the evening before.
//
// That goes for a share, for hours over the night and for hours that hold the early and late trading, too, over
// history and live. Of whole hours, and with lookahead, "a live run shows what has come by then"
// (docs/pages/mtf.md), so these aren't checked there. And in a live run the chart's own day "is over at this close:
// it is calculated there, and what still comes for it is in no bar of the chart", whether the date has hours of its
// own or the list of all trading days names the close (docs/pages/timeframes.md).
//
// The outer request can be known before the run or made during it. A bar is told by its opening and by the
// number of its rows, an array by the opening of its first bar and by how many it has. The dates, the hours and
// the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int wednesday = 6;  // of June 2035
constexpr Stamp midnight(int date) { return native_calendar::native_civil_days(2035, 6, date) * 1440 * minute; }
constexpr Stamp at(int date, int clock) { return midnight(date) + (clock / 100 * 60 + clock % 100) * minute; }

struct Ask {
    const char* timeframe;
    bool array = false, ahead = false;
    bool grows = false;  // live it shows what has come by then
};
constexpr Ask inner[]{{"15"}, {"30"}, {"60", false, false, true}, {"240", false, false, true}, {"D"},
                      {"D", false, true, true}, {"15", true}};
constexpr const char* outer[]{"30", "60", "240", "D"};

struct Told {
    int date, opens, count;
};
constexpr Told own{0, 0, 0};  // the outer bar itself

struct Line {
    const char* outer;
    int date, opens;
    std::vector<Told> shows;  // by inner request
};

struct Market {
    const char *hours, *short_hours;
    int opens, early, closes;  // in minutes from midnight of the trading date, below zero on the evening before
    std::vector<Line> lines;

    Stamp opening(int date) const { return midnight(date) + opens * minute; }
    int rows(int until) const { return (until - opens) / 15; }
};
const std::vector<Market> markets{
    {"0930-1600", "0930-1300", 570, 780, 960, {
        {"30", 6, 1230, {{6, 1245, 1}, own, {6, 1230, 4}, {6, 930, 16}, {6, 930, 14}, {6, 930, 14}, {6, 1230, 2}}},
        {"30", 7, 930, {{7, 945, 1}, own, {6, 1530, 2}, {6, 1330, 10}, {6, 930, 14}, {7, 930, 26}, {7, 930, 2}}},
        {"60", 6, 1230, {{6, 1245, 1}, {6, 1230, 2}, own, {6, 930, 16}, {6, 930, 14}, {6, 930, 14}, {6, 1230, 2}}},
        {"60", 6, 1330, {{6, 1415, 1}, {6, 1230, 2}, own, {6, 930, 16}, {6, 930, 14}, {6, 930, 14}, {6, 1330, 4}}},
        {"240", 6, 930, {{6, 1245, 1}, {6, 1230, 2}, {6, 1230, 4}, own, {6, 930, 14}, {6, 930, 14}, {6, 930, 14}}},
        {"240", 6, 1330, {{6, 1545, 1}, {6, 1230, 2}, {6, 1530, 2}, own, {6, 930, 14}, {6, 930, 14}, {6, 1330, 10}}},
        {"D", 6, 930, {{6, 1245, 1}, {6, 1230, 2}, {6, 1230, 4}, {6, 930, 16}, own, own, {6, 930, 14}}},
        {"D", 7, 930, {{7, 1545, 1}, {7, 1530, 2}, {7, 1530, 2}, {7, 1330, 10}, own, own, {7, 930, 26}}},
    }},
    {"1700-1600", "1700-1300", -420, 780, 960, {
        {"30", 6, 1230, {{6, 1245, 1}, own, {6, 1200, 4}, {6, 900, 16}, {5, 1700, 80}, {5, 1700, 80}, {6, 1230, 2}}},
        {"30", 6, 1700, {{6, 1715, 1}, own, {6, 1500, 4}, {6, 1300, 12}, {5, 1700, 80}, {6, 1700, 92}, {6, 1700, 2}}},
        {"60", 6, 1200, {{6, 1245, 1}, {6, 1230, 2}, own, {6, 900, 16}, {5, 1700, 80}, {5, 1700, 80}, {6, 1200, 4}}},
        {"60", 6, 1300, {{6, 1345, 1}, {6, 1230, 2}, own, {6, 900, 16}, {5, 1700, 80}, {5, 1700, 80}, {6, 1300, 4}}},
        {"240", 6, 900, {{6, 1245, 1}, {6, 1230, 2}, {6, 1200, 4}, own, {5, 1700, 80}, {5, 1700, 80}, {6, 900, 16}}},
        {"240", 6, 1300, {{6, 1545, 1}, {6, 1230, 2}, {6, 1500, 4}, own, {5, 1700, 80}, {5, 1700, 80}, {6, 1300, 12}}},
        {"D", 5, 1700, {{6, 1245, 1}, {6, 1230, 2}, {6, 1200, 4}, {6, 900, 16}, own, own, {5, 1700, 80}}},
        {"D", 6, 1700, {{7, 1545, 1}, {7, 1530, 2}, {7, 1500, 4}, {7, 1300, 12}, own, own, {6, 1700, 92}}},
    }},
    {"0400-2000", "0400-1700", 240, 1020, 1200, {
        {"30", 6, 1630, {{6, 1645, 1}, own, {6, 1600, 4}, {6, 1600, 16}, {6, 400, 52}, {6, 400, 52}, {6, 1630, 2}}},
        {"30", 7, 400, {{7, 415, 1}, own, {6, 1900, 4}, {6, 1600, 16}, {6, 400, 52}, {7, 400, 64}, {7, 400, 2}}},
        {"60", 6, 1600, {{6, 1645, 1}, {6, 1630, 2}, own, {6, 1600, 16}, {6, 400, 52}, {6, 400, 52}, {6, 1600, 4}}},
        {"60", 6, 1700, {{6, 1745, 1}, {6, 1630, 2}, own, {6, 1600, 16}, {6, 400, 52}, {6, 400, 52}, {6, 1700, 4}}},
        {"240", 6, 1600, {{6, 1645, 1}, {6, 1630, 2}, {6, 1600, 4}, own, {6, 400, 52}, {6, 400, 52}, {6, 1600, 4}}},
        {"D", 6, 400, {{6, 1645, 1}, {6, 1630, 2}, {6, 1600, 4}, {6, 1600, 16}, own, own, {6, 400, 52}}},
        {"D", 7, 400, {{7, 1945, 1}, {7, 1930, 2}, {7, 1900, 4}, {7, 1600, 16}, own, own, {7, 400, 64}}},
    }},
};

std::string told(Stamp opens, int count) {
    const auto time = opens / minute;
    return std::to_string(native_calendar::native_civil_date(time / 1440).day) + " June "
        + std::to_string(time % 1440 / 60 * 100 + time % 60) + '/' + std::to_string(count);
}
std::string told(const Bar& bar) { return told(bar.timestamp, static_cast<int>(bar.volume)); }

// What generated code builds for a request that the script makes while it runs. It puts whatever comes for an
// array into it, and the first bar of an outer one begins it anew.
struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::vector<Bar> bars;

    explicit Inner(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (!cursor.lower_array && !complete && !cursor.lookahead_on) return;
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
    const bool made;  // whether the outer requests are made during the run as well
    // By outer request and by the opening of its bar: that bar, and what it shows inside.
    std::map<std::pair<std::string, Stamp>, std::pair<std::string, std::vector<std::string>>> reads;

    Script(const Market& market, bool during) : made(during) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }
    void ask(const std::string& timeframe, const Bar& bar) {
        auto& service = runtime_contexts();
        std::vector<std::string> shown;
        for (std::size_t i = 0; i < std::size(inner); ++i) {
            const Ask& one = inner[i];
            const auto handle = service.get_or_create({100 + i, one.timeframe, service.active_context()}, [&] {
                return std::make_unique<Inner>(
                    make_runtime_security_cursor(one.timeframe, one.ahead, false, one.array));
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
        for (std::size_t i = 0; !made && i < std::size(outer); ++i)
            register_security_eval(static_cast<int>(i), outer[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) ask(outer[id], bar);
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t i = 0; made && i < std::size(outer); ++i) make(i);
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
    const auto handle = service.get_or_create({i + 1, outer[i], service.active_context()}, [&] {
        return std::make_unique<Outer>(*this, make_runtime_security_cursor(outer[i], false, false, false));
    });
    service.advance(handle, runtime_security_frontier());
}

// The run is told of the early close by hours of that date, or by the list of all trading days. A live run
// begins with the two days before that one. The Monday behind the week ends it there.
bool check(const Market& market, const std::string& chart, bool by_list, bool during, bool live) {
    std::vector<Bar> rows;
    SessionDates days;
    std::size_t known = 0;
    for (const int date : {4, 5, 6, 7, 8, 11}) {
        if (date == wednesday) known = rows.size();
        for (int time = market.opens; time < market.closes; time += 15)
            rows.push_back({100, 100, 100, 100, 1, midnight(date) + time * minute});
        days.emplace_back(market.opening(date),
                          midnight(date) + (date == wednesday ? market.early : market.closes) * minute);
    }
    const std::string name = std::string(market.hours) + (live ? ", live" : "") + ", chart " + chart
        + (by_list ? ", told by the list" : ", told by its hours") + (during ? ", both made during the run" : "");
    Script script(market, during);
    const bool taken = by_list ? script.set_symbol_calendar(days)
                               : script.add_session_correction(20350606, market.short_hours);
    if (taken && !live) {
        script.run(rows.data(), static_cast<int>(rows.size()), "15", chart);
    } else if (taken && script.stream_begin(rows.data(), static_cast<int>(known), "15", chart)) {
        auto next = known;
        while (next < rows.size() && script.stream_push_bar(rows[next])) ++next;
        if (next == rows.size()) (void)script.stream_end(false);
    }
    if (!taken || script.last_run_status() || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run without an error, got '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (const Line& line : market.lines) {
        const Stamp opens = at(line.date, line.opens);
        const auto read = script.reads.find({line.outer, opens});
        const auto where = name + ", \"" + line.outer + "\" of " + std::to_string(line.date) + " June "
            + std::to_string(line.opens);
        const auto fail = [&](const std::string& what, const std::string& expected, const std::string& got) {
            std::cerr << "FAIL [" << where << "]" << what << ": expected " << expected << ", got " << got << '\n';
            ok = false;
        };
        if (read == script.reads.end()) {
            fail("", "this outer bar", "none");
            continue;
        }
        const auto& [bar, shown] = read->second;
        const bool is_day = *line.outer == 'D', short_day = is_day && opens == market.opening(wednesday);
        // A chart of days has the day as its own bar. Live it ends at the close as well. expectation corrected: with
        // the list alone the live day had all of its rows, 26 of `0930-1600` -> those up to the close, 14, because "a
        // longer bar of the chart is over at this close", whoever names it (docs/pages/timeframes.md).
        const bool whole = !short_day || (chart == "1D" && !live);
        const auto day = told(opens, market.rows(whole ? market.closes : market.early));
        if (is_day && bar != day) fail("", day, bar);
        for (std::size_t i = 0; i < line.shows.size(); ++i) {
            const Ask& one = inner[i];
            if (live && one.grows) continue;
            // Told by its hours, a day inside the chart's own day still ends at the close: not checked here.
            if (!by_list && short_day && whole && *one.timeframe == 'D' && !one.ahead) continue;
            const Told& want = line.shows[i];
            const auto expected = want.date ? told(at(want.date, want.opens), want.count) : bar;
            if (shown[i] != expected)
                fail(std::string(" \"") + one.timeframe + (one.array ? "\", array" : "\"")
                         + (one.ahead ? ", lookahead" : "") + ", inside",
                     expected, shown[i]);
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const char* const chart : {"60", "1D", "1W"})
            for (const bool by_list : {true, false})
                for (const bool during : {false, true})
                    for (const bool live : {false, true}) ok &= check(market, chart, by_list, during, live);
    return ok ? 0 : 1;
}
