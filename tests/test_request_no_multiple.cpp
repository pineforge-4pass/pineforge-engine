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
// Without finer rows a chart bar counts whole. With none at all, and a timeframe
// shorter than two chart bars, both read each chart bar as it is, and the run
// warns for each of them: what this engine does, not recorded.

namespace {
using namespace pineforge;
using Time = std::int64_t;
constexpr Time minute = 60'000;
constexpr int next_day = 1440;
constexpr Time start = 4 * next_day * minute;  // Monday, 00:00 UTC

// Minutes from the start day's midnight. An empty period stands for na. A
// period that still grows holds only the rows before `until`.
struct Period {
    int open = 0, close = 0, until = close;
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
            || row.timestamp >= start + period.until * minute) continue;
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

// The request chosen during the run reads on each chart bar what the registered
// one reads.
bool agree(const std::string& label, const Host& host) {
    bool ok = true;
    for (const auto& read : host.reads) {
        const auto &one = read.registered, &other = read.runtime;
        if (one.has_value() == other.has_value() && (!one
                || (one->close == other->close && one->bar.timestamp == other->bar.timestamp
                    && one->bar.open == other->bar.open && one->bar.high == other->bar.high
                    && one->bar.low == other->bar.low && one->bar.close == other->bar.close
                    && one->bar.volume == other->bar.volume))) continue;
        std::cerr << "FAIL " << label << ", chart bar " << (read.chart - start) / minute
                  << ": registered ";
        print(one);
        std::cerr << ", known during the run ";
        print(other);
        std::cerr << '\n';
        ok = false;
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
// lookahead. Chart bars and finer rows give the same periods here.
std::vector<Bar> nine_hours(const std::vector<Bar>& rows) {
    std::vector<Bar> hours;
    for (int open = 0; open < 540; open += 60) hours.push_back(merged(rows, {open, open + 60}));
    return hours;
}
const std::vector<Period> ended{none, {0, 90}, {90, 180}, {90, 180}, {180, 270},
                                {270, 360}, {270, 360}, {360, 450}, {450, 540}};

// Without finer rows the run goes on. Other tests hold the values of a
// registered timeframe, which are the chart's own bars; a timeframe known only
// during the run reads the same ones, and the run warns for each request.
// expectation corrected: the chosen request read 90-minute periods made of whole
// chart bars -> it reads each chart bar, as the registered one does, because it
// no longer groups them.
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
        ok &= compare(label, host, hours, hours, {}, {}) && agree(label, host)
            && warns(label, host, both);
    }
    return ok;
}

// The feed has rows from 3:00 to 6:00 only. On the other chart bars a period
// counts whole chart bars and still grows with lookahead on, where a
// registered timeframe reads nothing new.
bool partly_covered(const std::vector<Bar>& rows) {
    const auto hours = nine_hours(rows);
    const std::vector<Bar> feed(rows.begin() + 6, rows.begin() + 12);
    std::vector<Bar> known(hours.begin(), hours.begin() + 3);
    known.insert(known.end(), feed.begin(), feed.end());
    known.insert(known.end(), hours.begin() + 6, hours.end());
    const std::vector<Period> registered{none, none, none, {180, 270}, {180, 270},
                                         {270, 360}, {270, 360}, {270, 360}, {270, 360}};
    const std::vector<Period> runtime{{0, 90, 60}, {0, 90}, {90, 180}, {180, 270}, {180, 270},
                                      {270, 360}, {360, 450, 420}, {360, 450}, {450, 540}};
    bool ok = true;
    for (const bool ahead : {false, true}) {
        Host host("90", ahead, hours, "24x7");
        if (host.set_aux_security_feed(feed.data(), static_cast<int>(feed.size()), "30"))
            host.run(hours.data(), static_cast<int>(hours.size()), "60", "60");
        ok &= compare(std::string("90 on 60, a feed for part of the chart")
                          + (ahead ? ", lookahead on" : ", lookahead off"),
                      host, hours, known, ahead ? registered : ended, ahead ? runtime : ended);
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
    std::vector<Bar> night, days, quarters, evens;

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

    ok &= chart_bars_only(evens);
    ok &= partly_covered(evens);
    ok &= beside_another();
    return ok ? 0 : 1;
}
