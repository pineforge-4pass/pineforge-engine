#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A request.security timeframe longer than the chart's and no multiple of it.
// One of its periods can end inside a chart bar. Where the run has finer rows,
// a chart bar reads without lookahead the last period that has ended by the
// bar's end, with lookahead the period that holds the bar's start. A timeframe
// registered before the run and one known only during the run read the same
// values there. Recorded on TradingView 2026-12-22, 465 requested values.
// Without finer rows a chart bar counts whole, in the period in which it opens.
// With none at all the run warns for each of the two.
//
// A break in the hours, written with a comma, ends the last period ahead of it, and the
// count begins anew behind it. "With lookahead off, a chart bar sees the last period that
// has ended by the chart bar's end" (docs/pages/mtf.md), and the last chart bar ahead of
// the break ends with that period, whether its own last row is there or not.

namespace {
using namespace pineforge;
using Time = std::int64_t;
constexpr Time minute = 60'000;
constexpr int next_day = 1440;
constexpr Time start = 4 * next_day * minute;  // Monday, 00:00 UTC

// Minutes from the start day's midnight. An empty period stands for na.
struct Period {
    int open = 0, close = 0;
};
constexpr Period none{};

// Every row has a price of its own, and a volume of one that counts it.
void append(std::vector<Bar>& tape, int from, int count, int width) {
    for (int i = 0; i < count; ++i) {
        const double price = 100 + static_cast<double>(tape.size() * 37 % 50);
        tape.push_back({price, price + 3, price - 2, price + 1, 1,
                        start + (from + i * width) * minute});
    }
}

// The rows that open inside the period as one bar, dated by the period's open.
Bar merged(const std::vector<Bar>& tape, Period period) {
    Bar out{};
    for (const Bar& row : tape) {
        if (row.timestamp < start + period.open * minute
            || row.timestamp >= start + period.close * minute) continue;
        if (out.volume == 0) {
            out = row;
            continue;
        }
        out.high = std::max(out.high, row.high);
        out.low = std::min(out.low, row.low);
        out.close = row.close;
        out.volume += row.volume;
    }
    out.timestamp = start + period.open * minute;
    return out;
}

struct Value {
    Bar bar{};
    Time close = 0;
};

// Stands for the evaluator that generated code builds around a cursor. The run's
// context service knows the request's site while it builds one.
struct Idle final : RuntimeContextEvaluator {
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent&) override {}
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    struct Read {
        Time chart = 0;
        std::optional<Value> registered, runtime;
    };
    const std::string target;
    const bool ahead;
    const std::vector<Bar>& rows;
    const std::string first;  // a request with lookahead on, served before the target
    std::size_t next = 0;
    std::optional<source::PineRuntimeSecurityCursor> cursor;
    Read current;
    std::vector<Read> reads;

    Host(std::string timeframe, bool lookahead, const std::vector<Bar>& run_input,
         const char* session, std::string served_first = {})
        : target(std::move(timeframe)), ahead(lookahead), rows(run_input),
          first(std::move(served_first)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session(session);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_string("currency", "USD");
    }
    int site() const { return first.empty() ? 0 : 1; }
    // The request chosen during the run has a site of its own.
    std::uint64_t chosen_site() const { return static_cast<std::uint64_t>(site()) + 1; }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!first.empty()) register_security_eval(0, first, input_tf_, true, false);
        register_security_eval(site(), target, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        if (id == site()) current.registered = Value{bar, time_close()};
    }
    void on_source_bar(const Bar& bar) override {
        if (!cursor)
            runtime_contexts().get_or_create({chosen_site(), target, {}}, [&] {
                cursor.emplace(make_runtime_security_cursor(target, ahead, false, false));
                return std::make_unique<Idle>();
            });
        const auto end = chart_time_close();
        for (; next < rows.size() && rows[next].timestamp < end; ++next) {
            const auto i = static_cast<std::uint64_t>(next);
            cursor->feed({rows[next], i, i + 1}, [&](const Bar& value, bool) {
                source::PineRuntimeSecurityScope scope(*this, *cursor);
                current.runtime = Value{value, time_close()};
            }, [] {});
        }
        current.chart = bar.timestamp;
        reads.push_back(current);
    }
};

bool same(const std::optional<Value>& got, const std::vector<Bar>& tape, Period period) {
    if (period.open == period.close) return !got;
    if (!got) return false;
    const Bar want = merged(tape, period);
    const Bar& bar = got->bar;
    return bar.timestamp == want.timestamp && got->close == start + period.close * minute
        && bar.open == want.open && bar.high == want.high && bar.low == want.low
        && bar.close == want.close && bar.volume == want.volume;
}

void print(const std::optional<Value>& got) {
    if (!got) {
        std::cerr << "na";
        return;
    }
    const Bar& bar = got->bar;
    std::cerr << (bar.timestamp - start) / minute << '-' << (got->close - start) / minute
              << " open " << bar.open << " high " << bar.high << " low " << bar.low
              << " close " << bar.close << " rows " << bar.volume;
}

// Compares what each chart bar read with the periods of `tape`. An empty list
// is not checked.
bool compare(const std::string& label, const Host& host, const std::vector<Bar>& charts,
             const std::vector<Bar>& tape, const std::vector<Period>& registered,
             const std::vector<Period>& runtime) {
    if (!host.last_error().empty() || host.reads.size() != charts.size()) {
        std::cerr << "NOT COMPARED " << label << ": expected " << charts.size()
                  << " chart bars without error, got " << host.reads.size()
                  << ", error='" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < charts.size(); ++i) {
        const auto& read = host.reads[i];
        const auto open = (charts[i].timestamp - start) / minute;
        if (read.chart != charts[i].timestamp) {
            std::cerr << "NOT COMPARED " << label << ": expected the chart bar at " << open
                      << ", got " << (read.chart - start) / minute << '\n';
            return false;
        }
        const auto expect = [&](const char* kind, const std::vector<Period>& list,
                                const std::optional<Value>& got) {
            if (list.empty() || same(got, tape, list[i])) return;
            std::cerr << "FAIL " << label << kind << ", chart bar " << open << ": expected ";
            if (list[i].open == list[i].close) print(std::nullopt);
            else print(Value{merged(tape, list[i]), start + list[i].close * minute});
            std::cerr << ", got ";
            print(got);
            std::cerr << '\n';
            ok = false;
        };
        expect(", registered", registered, read.registered);
        expect(", known during the run", runtime, read.runtime);
    }
    return ok;
}

// The run's warnings are exactly `expected`.
bool warns(const std::string& label, Host& host, const std::string& expected) {
    const std::string got = strategy_get_run_warnings(static_cast<BacktestEngine*>(&host));
    if (got == expected) return true;
    std::cerr << "FAIL " << label << ": expected warnings " << expected << ", got " << got << '\n';
    return false;
}

struct Row {
    const char* name;
    const char* target;
    const char* session;
    int chart, width;              // minutes of a chart bar and of a finer row
    std::vector<int> bars;         // the chart bars' opens
    std::vector<Period> off, on;   // what each of them reads; empty: not checked
    const char* own = nullptr;     // hours that the run is told for the start day alone
};

// The run gets the finer rows as its input or as a feed beside the chart, or it
// gets the finished periods as a feed of the requested timeframe.
enum class Source { Input, Feed, Periods };

bool check(const Row& row, const std::vector<Bar>& tape) {
    std::vector<Bar> charts, periods;
    for (const int open : row.bars) charts.push_back(merged(tape, {open, open + row.chart}));
    std::map<int, Bar> ordered;
    for (const auto* list : {&row.off, &row.on})
        for (const Period period : *list)
            if (period.open != period.close) ordered[period.open] = merged(tape, period);
    for (const auto& entry : ordered) periods.push_back(entry.second);

    const auto chart = std::to_string(row.chart), width = std::to_string(row.width);
    bool ok = true;
    for (const Source source : {Source::Input, Source::Feed, Source::Periods}) {
        for (const bool ahead : {false, true}) {
            const auto& expected = ahead ? row.on : row.off;
            if (expected.empty()) continue;
            const std::string label = std::string(row.name) + (ahead ? ", lookahead on" : ", lookahead off")
                + (source == Source::Input ? ", finer input"
                   : source == Source::Feed ? ", finer feed" : ", feed of the requested timeframe");
            const std::vector<Bar>& input = source == Source::Input ? tape : charts;
            Host host(row.target, ahead, input, row.session);
            if (row.own) strategy_add_syminfo_session_correction(static_cast<BacktestEngine*>(&host), 19700105, row.own);
            const bool ready = source == Source::Input
                || (source == Source::Feed
                    ? host.set_aux_security_feed(tape.data(), static_cast<int>(tape.size()), width)
                    : host.set_native_security_feed(row.target, periods.data(),
                                                    static_cast<int>(periods.size())));
            if (ready)
                host.run(input.data(), static_cast<int>(input.size()),
                         source == Source::Input ? width : chart, chart);
            ok &= compare(label, host, charts, tape, expected, expected);
            // Finer rows that divide the request: neither kind is warned.
            if (source != Source::Periods) ok &= warns(label, host, "[]");
        }
    }
    return ok;
}

// Nine hourly chart bars from 0:00, and what each of them reads of "90" without
// lookahead and with it. Chart bars and finer rows give the same periods here.
std::vector<Bar> nine_hours(const std::vector<Bar>& rows) {
    std::vector<Bar> hours;
    for (int open = 0; open < 540; open += 60) hours.push_back(merged(rows, {open, open + 60}));
    return hours;
}
const std::vector<Period> ended{none, {0, 90}, {90, 180}, {90, 180}, {180, 270},
                                {270, 360}, {270, 360}, {360, 450}, {450, 540}};
const std::vector<Period> held{{0, 90}, {0, 90}, {90, 180}, {180, 270}, {180, 270},
                               {270, 360}, {360, 450}, {360, 450}, {450, 540}};

// Without finer rows the run goes on, and warns for each request. The periods are
// made of whole chart bars.
// expectation corrected: each chart bar as it is -> 90-minute periods, because a
// request is put together from the rows that the run has, whichever way they came in.
// With lookahead each is read to its end, as docs/order-machine.md says: "Lookahead on
// gives its final value throughout."
bool chart_bars_only(const std::vector<Bar>& rows) {
    const auto hours = nine_hours(rows);
    const std::string from = "{\"args\":{\"input_tf\":\"60\",\"requested_tf\":\"90\",\"sec_id\":";
    const std::string code = "},\"code\":\"request_timeframe_not_multiple\"}";
    const std::string both = "[" + from + "0" + code + "," + from + "1" + code + "]";
    bool ok = true;
    for (const bool ahead : {false, true}) {
        Host host("90", ahead, hours, "24x7");
        host.run(hours.data(), static_cast<int>(hours.size()), "60", "60");
        const std::string label = std::string("90 on hourly bars only")
            + (ahead ? ", lookahead on" : ", lookahead off");
        const auto& expected = ahead ? held : ended;
        ok &= compare(label, host, hours, hours, expected, expected) && warns(label, host, both);
    }
    return ok;
}

// The feed has rows from 3:00 to 6:00 only. Each other chart bar counts as one row.
// expectation corrected: with lookahead a registered timeframe read nothing new on
// those chart bars and one known during the run a period that still grew -> the whole
// period for both, by the same sentence of docs/order-machine.md.
bool partly_covered(const std::vector<Bar>& rows) {
    const auto hours = nine_hours(rows);
    const std::vector<Bar> feed(rows.begin() + 6, rows.begin() + 12);
    std::vector<Bar> known(hours.begin(), hours.begin() + 3);
    known.insert(known.end(), feed.begin(), feed.end());
    known.insert(known.end(), hours.begin() + 6, hours.end());
    bool ok = true;
    for (const bool ahead : {false, true}) {
        const auto& expected = ahead ? held : ended;
        Host host("90", ahead, hours, "24x7");
        if (host.set_aux_security_feed(feed.data(), static_cast<int>(feed.size()), "30"))
            host.run(hours.data(), static_cast<int>(hours.size()), "60", "60");
        ok &= compare(std::string("90 on 60, a feed for part of the chart")
                          + (ahead ? ", lookahead on" : ", lookahead off"),
                      host, hours, known, expected, expected);
    }
    return ok;
}

// A feed of this length is held in pages. "90" reads ahead in it while the
// request after it still needs the current row.
bool beside_another() {
    std::vector<Bar> minutes, hours;
    append(minutes, 0, next_day, 1);
    std::vector<Period> expected;
    for (int end = 60; end <= next_day; end += 60) {
        hours.push_back(merged(minutes, {end - 60, end}));
        const int last = end / 120 * 120;
        expected.push_back(last ? Period{last - 120, last} : none);
    }
    Host host("120", false, hours, "24x7", "90");
    if (host.set_aux_security_feed(minutes.data(), static_cast<int>(minutes.size()), "1"))
        host.run(hours.data(), static_cast<int>(hours.size()), "60", "60");
    return compare("120 beside 90, a day of minutes", host, hours, minutes, expected, {});
}
}  // namespace

int main() {
    std::vector<Bar> night, days, quarters, evens, short_morning, whole_morning, late_day, last_day;

    // Six hourly bars from 21:00 to 3:00. Midnight is minute 0.
    append(night, -180, 12, 30);
    bool ok = check({"90 on 60 around the clock", "90", "24x7", 60, 30,
                     {-180, -120, -60, 0, 60, 120},
                     {none, {-180, -90}, {-90, 0}, {-90, 0}, {0, 90}, {90, 180}},
                     {{-180, -90}, {-180, -90}, {-90, 0}, {0, 90}, {0, 90}, {90, 180}}},
                    night);

    // The periods count from 9:30 on each day. The fifth begins at 15:30 and ends
    // with the day at 16:00. The rows end inside the next day's first period.
    append(days, 570, 13, 30);
    append(days, next_day + 570, 2, 30);
    ok &= check({"90 on 60 with hours", "90", "0930-1600", 60, 30,
                 {570, 630, 690, 750, 810, 870, 930, next_day + 570},
                 {none, {570, 660}, {660, 750}, {660, 750}, {750, 840}, {840, 930},
                  {930, 960}, {930, 960}},
                 {{570, 660}, {570, 660}, {660, 750}, {750, 840}, {750, 840}, {840, 930},
                  {930, 960}, {next_day + 570, next_day + 660}}},
                days);

    append(quarters, 0, 12, 15);
    ok &= check({"45 on 30", "45", "24x7", 30, 15,
                 {0, 30, 60, 90, 120, 150},
                 {none, {0, 45}, {45, 90}, {45, 90}, {90, 135}, {135, 180}},
                 {{0, 45}, {0, 45}, {45, 90}, {90, 135}, {90, 135}, {135, 180}}},
                quarters);

    // A multiple of the chart's timeframe: no period ends inside a chart bar.
    append(evens, 0, 18, 30);
    ok &= check({"120 on 60", "120", "24x7", 60, 30,
                 {0, 60, 120, 180, 240, 300},
                 {none, {0, 120}, {0, 120}, {120, 240}, {120, 240}, {240, 360}},
                 {}},
                {evens.begin(), evens.begin() + 12});

    // The market opens at 9:00, 540, and has a break from 11:30 to 12:30. Nothing traded at 11:15,
    // the last row ahead of the break. The period of 10:30 ends at 11:30 all the same, and so does
    // the chart bar of 11:00.
    constexpr const char* with_a_break = "0900-1130,1230-1500";
    append(short_morning, 540, 9, 15);
    append(short_morning, 750, 10, 15);
    ok &= check({"90 on 60 ahead of a break", "90", with_a_break, 60, 15,
                 {540, 600, 660, 750, 810, 870},
                 {none, {540, 630}, {630, 690}, {630, 690}, {750, 840}, {840, 900}},
                 {{540, 630}, {540, 630}, {630, 690}, {750, 840}, {750, 840}, {840, 900}}},
                short_morning);

    // The last period ahead of the break opens at 11:15, inside the chart bar of 11:00. On chart
    // bars alone only the feed of the requested timeframe has it.
    append(whole_morning, 540, 10, 15);
    append(whole_morning, 750, 6, 15);
    ok &= check({"45 on 30 ahead of a break", "45", with_a_break, 30, 15,
                 {540, 570, 600, 630, 660, 750, 780, 810},
                 {none, {540, 585}, {585, 630}, {585, 630}, {675, 690}, {675, 690}, {750, 795}, {795, 840}},
                 {{540, 585}, {540, 585}, {585, 630}, {630, 675}, {630, 675}, {750, 795}, {750, 795},
                  {795, 840}}},
                whole_morning);

    // The day's last period opens at 13:30, 810, inside its last chart bar, and ends with it at 14:00. The data end
    // there, too, so no later row tells that it is over.
    append(last_day, 540, 10, 30);
    ok &= check({"90 on 60, the data end with the day", "90", "0900-1400", 60, 30,
                 {540, 600, 660, 720, 780},
                 {none, {540, 630}, {630, 720}, {630, 720}, {810, 840}},
                 {{540, 630}, {540, 630}, {630, 720}, {720, 810}, {720, 810}}},
                last_day);

    // The market opens at 9:00 as a rule, and the run is told that it opens at 10:00, 600, on this day.
    // "Bars in minutes count from the day's own opening there" (docs/pages/timeframes.md).
    append(late_day, 600, 9, 30);
    ok &= check({"90 on 60 on a day that opens late", "90", "0900-1500", 60, 30,
                 {600, 660, 720, 780, 840},
                 {none, {600, 690}, {690, 780}, {690, 780}, {780, 870}},
                 {{600, 690}, {600, 690}, {690, 780}, {780, 870}, {780, 870}},
                 "1000-1430"},
                late_day);

    ok &= chart_bars_only(evens);
    ok &= partly_covered(evens);
    ok &= beside_another();
    return ok ? 0 : 1;
}
