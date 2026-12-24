#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// A script can work the symbol of a request out on each bar. Such a request is made
// during the run. It reads the bars that were handed in for the symbol, the way a
// request does whose symbol was known before the run.

namespace {
using namespace pineforge;
using namespace std::string_literals;
using Values = std::vector<double>;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t monday = 4 * 1440 * minute;  // 00:00 UTC
// The chart's first bar opens at 01:00: a request reads no bar of an earlier day.
constexpr std::int64_t start = monday + 60 * minute;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr int chart_bars = 6;  // of 15 minutes each
const std::string first = "TEST:A", second = "TEST:B";

// The prices of the two symbols in bars of 15 minutes. The first two bars lie before
// the chart's first bar, so without lookahead chart bar i shows bar i + 2.
const Values first_prices{100, 108, 104, 100, 96, 92, 96, 100};
const Values second_prices{10, 11, 12, 13, 14, 15, 16, 17};

struct Host final : source::PineStrategyHost {
    // A request of the script, and what the script keeps of it.
    struct Request {
        source::PineRuntimeSecurityCursor cursor;
        std::size_t next = 0;
        double value = none;
        Values elements;
    };
    using Expression = std::function<double(const Bar&)>;

    std::vector<Bar> chart;
    std::function<void(Host&)> script;
    Values seen;  // what the script notes down
    // The array request that is there before the run, and its elements.
    bool registered = false;
    Values elements;

    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.5);
        set_syminfo_string("tickerid", "TEST:CHART");
        set_syminfo_string("ticker", "CHART");
        for (int i = 0; i < chart_bars; ++i) add_chart_bar(start + i * 15 * minute, i + 1);
    }
    void add_chart_bar(std::int64_t open, double price) {
        chart.push_back({price, price, price, price, 1, open});
    }
    // Flat bars from `open` on.
    bool hand_in(const std::string& symbol, int minutes, std::int64_t open, const Values& prices) {
        std::vector<Bar> bars;
        std::vector<std::int64_t> closes;
        for (const double price : prices) {
            bars.push_back({price, price, price, price, 1, open});
            closes.push_back(open += minutes * minute);
        }
        return set_symbol_feed(symbol, std::to_string(minutes), bars.data(), closes.data(),
                               static_cast<int>(bars.size()));
    }
    bool hand_in_both() {
        return hand_in(first, 15, start - 30 * minute, first_prices)
            && hand_in(second, 15, start - 30 * minute, second_prices);
    }
    void play(const std::string& timeframe = "15") {
        run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (registered) register_security_lower_tf_eval(0, first, "5", input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (security_lower_tf_sub_bar_index(id) == 0) elements.clear();
        elements.push_back(bar.close);
    }
    void clear_security(int) override { elements.clear(); }
    void on_source_bar(const Bar&) override { script(*this); }

    template<class... Arguments>
    Request ask(Arguments&&... arguments) const {
        return {make_runtime_security_cursor(std::forward<Arguments>(arguments)...)};
    }
    // Hands the bars of the run up to the chart bar's end over, as a compiled script does.
    void read(Request& request, const Expression& expression) const {
        const auto end = chart_time_close();
        for (; request.next < chart.size() && chart[request.next].timestamp < end; ++request.next) {
            const auto at = static_cast<std::uint64_t>(request.next);
            request.cursor.feed(
                {chart[request.next], at, at + 1},
                [&](const Bar& bar, bool complete) {
                    const double value = expression(bar);
                    if (!request.cursor.lower_array) request.value = value;
                    else if (complete) request.elements.push_back(value);
                },
                [&] { request.elements.clear(); });
        }
    }

    // syminfo.mintick, time_close in minutes after the start, and bar_index
    double tick() const { return syminfo_.mintick; }
    double ends() const { return static_cast<double>(time_close() - start) / minute; }
    int number() const { return pine_bar_index(); }
};

double close_of(const Bar& bar) { return bar.close; }

void print(const Values& values) {
    for (const double value : values) std::cerr << ' ' << value;
}

bool check(const std::string& row, const Values& got, const Values& want) {
    bool same = got.size() == want.size();
    for (std::size_t i = 0; same && i < got.size(); ++i)
        same = got[i] == want[i] || (std::isnan(got[i]) && std::isnan(want[i]));
    if (same) return true;
    std::cerr << "FAIL " << row << ": expected";
    print(want);
    std::cerr << ", got";
    print(got);
    std::cerr << '\n';
    return false;
}

bool ran(const std::string& row, bool ready, Host& host) {
    if (ready && host.last_error().empty()) return true;
    std::cerr << "NOT COMPARED " << row << ": expected a run without an error, got '" << host.last_error()
              << "'\n";
    return false;
}

// The run stops with this failure, after `bars` chart bars.
bool stops(const std::string& row, const Host& host, std::size_t bars, RunFailureCode code,
           const std::string& text) {
    const auto got = run_failure_value_of(host).code;
    if (host.seen.size() == bars && got == code && host.last_error().find(text) != std::string::npos)
        return true;
    std::cerr << "FAIL " << row << ": expected " << run_failure_code_name(code) << " with '" << text
              << "' after " << bars << " chart bars, got " << run_failure_code_name(got) << " with '"
              << host.last_error() << "' after " << host.seen.size() << '\n';
    return false;
}

// The open of a Heikin-Ashi bar is the middle of the open and the close before it. A flat
// bar closes at its price, so the opens are 100, (100 + 100) / 2 = 100,
// (100 + 108) / 2 = 104, (104 + 104) / 2 = 104, (104 + 100) / 2 = 102,
// (102 + 96) / 2 = 99, (99 + 92) / 2 = 95.5 and (95.5 + 96) / 2 = 95.75.
bool heikin_ashi() {
    Host host;
    Host::Request request;
    host.script = [&](Host& script) {
        if (script.seen.empty()) request = script.ask(first, "15"s, false, false, false, true);
        script.read(request, [](const Bar& bar) { return bar.open; });
        script.seen.push_back(request.value);
    };
    const bool ready = host.hand_in_both();
    host.play();
    return ran("Heikin-Ashi", ready, host)
        && check("Heikin-Ashi", host.seen, {104, 104, 102, 99, 95.5, 95.75});
}

// The first symbol on the chart bars 0, 2 and 4, the second one on the others. Each has its
// own sum of all closes, and the bars from before its first read are in it.
// First: 100 + 108 + 104 = 312, + 100 + 96 = 508, + 92 + 96 = 696.
// Second: 10 + 11 + 12 + 13 = 46, + 14 + 15 = 75, + 16 + 17 = 108.
bool symbols_in_turn() {
    Host host;
    Host::Request requests[2];
    bool made[2] = {false, false};
    double sums[2] = {0, 0};
    host.script = [&](Host& script) {
        const std::size_t which = script.seen.size() % 2;
        if (!made[which]) requests[which] = script.ask(which == 0 ? first : second, "15"s, false, false, false);
        made[which] = true;
        script.read(requests[which], [&](const Bar& bar) { return sums[which] += bar.close; });
        script.seen.push_back(requests[which].value);
    };
    const bool ready = host.hand_in_both();
    host.play();
    return ran("two symbols in turn", ready, host)
        && check("two symbols in turn", host.seen, {312, 46, 508, 75, 696, 108});
}

// Making the request does no harm. The third chart bar reads it.
bool symbol_without_bars() {
    Host host;
    Host::Request request;
    host.script = [&](Host& script) {
        if (script.seen.empty()) request = script.ask("TEST:NONE"s, "15"s, false, false, false);
        if (script.seen.size() == 2) script.read(request, close_of);
        script.seen.push_back(request.value);
    };
    host.play();
    return stops("a symbol without bars", host, 2, RunFailureCode::other_symbol_feed_missing,
                 "request.security: no feed is installed for symbol 'TEST:NONE' at timeframe '15'");
}

// An invalid symbol has no bars. The request says whether that stops the run.
bool invalid_symbol() {
    bool ok = true;
    for (const bool ignored : {true, false}) {
        Host host;
        Host::Request request;
        host.script = [&](Host& script) {
            if (script.seen.empty())
                request = script.ask("TEST:GONE"s, "15"s, false, false, false, false, ignored);
            script.read(request, close_of);
            script.seen.push_back(request.value);
        };
        const bool ready = host.set_symbol_facts("TEST:GONE", "valid", "false");
        host.play();
        if (ignored)
            ok &= ran("an invalid symbol, ignored", ready, host)
                && check("an invalid symbol, ignored", host.seen, Values(chart_bars, none));
        else
            ok &= stops("an invalid symbol", host, 0, RunFailureCode::request_symbol_invalid,
                        "symbol 'TEST:GONE' is invalid");
    }
    return ok;
}

// Every text that names the chart's symbol reads the chart's bars, in 30 minutes here: the
// closes of the chart bars 2, 4 and 6, each from its own chart bar on. Another symbol's
// name reads that symbol, also when both texts are written out in the call.
bool chart_symbol_names() {
    const Values own{none, 2, 2, 4, 4, 6};
    struct Row {
        std::string name;
        std::function<Host::Request(const Host&)> make;
        Values want;
    };
    std::vector<Row> rows;
    for (const std::string name : {"", "TEST:CHART", "test:chart", "CHART", "chart"})
        rows.push_back({"the chart's symbol as '" + name + "'", [name](const Host& host) {
            return host.ask(name, "30"s, false, false, false);
        }, own});
    rows.push_back({"the chart's symbol, written out", [](const Host& host) {
        return host.ask("TEST:CHART", "30", false, false, false);
    }, own});
    rows.push_back({"another symbol, written out", [](const Host& host) {
        return host.ask("TEST:A", "15", false, false, false);
    }, {104, 100, 96, 92, 96, 100}});

    bool ok = true;
    for (const auto& row : rows) {
        Host host;
        Host::Request request;
        host.script = [&](Host& script) {
            if (script.seen.empty()) request = row.make(script);
            script.read(request, close_of);
            script.seen.push_back(request.value);
        };
        const bool ready = host.hand_in_both();
        host.play();
        ok &= ran(row.name, ready, host) && check(row.name, host.seen, row.want);
    }
    return ok;
}

// While the expression runs, the symbol and the bar are the requested ones. The two bars
// before the chart's first bar have the numbers 0 and 1. Of an array they are no elements:
// the first element of chart bar 0 is bar 2, and each chart bar has three.
bool surroundings() {
    bool ok = true;
    for (const bool array : {false, true}) {
        const std::string row = array ? "the surroundings of an array" : "the surroundings of a value";
        const int minutes = array ? 5 : 15, bars = 2 + chart_bars * 15 / minutes;
        Host host;
        Host::Request request;
        Values ticks, ends, numbers, chart_ticks, chart_ends, chart_numbers;
        host.script = [&](Host& script) {
            if (script.seen.empty())
                request = script.ask(first, std::to_string(minutes), false, false, array);
            script.read(request, [&](const Bar&) {
                ticks.push_back(script.tick());
                ends.push_back(script.ends());
                numbers.push_back(script.number());
                return numbers.back();
            });
            chart_ticks.push_back(script.tick());
            chart_ends.push_back(script.ends());
            chart_numbers.push_back(script.number());
            script.seen.push_back(array ? request.elements.at(0) : request.value);
        };
        const bool ready = host.hand_in(first, minutes, start - 2 * minutes * minute,
                                        Values(static_cast<std::size_t>(bars), 100))
            && host.set_symbol_facts(first, "mintick", "0.25");
        host.play();
        if (!ran(row, ready, host)) return false;

        Values want_ends, want_numbers, want_chart_ends, want_chart_numbers, want_seen;
        for (int bar = 0; bar < bars; ++bar) {
            want_ends.push_back((bar - 1) * minutes);
            want_numbers.push_back(bar);
        }
        for (int bar = 0; bar < chart_bars; ++bar) {
            want_chart_ends.push_back((bar + 1) * 15);
            want_chart_numbers.push_back(bar);
            want_seen.push_back(2 + bar * (15 / minutes));
        }
        ok &= check(row + ", syminfo.mintick", ticks, Values(static_cast<std::size_t>(bars), 0.25));
        ok &= check(row + ", time_close", ends, want_ends);
        ok &= check(row + ", bar_index", numbers, want_numbers);
        ok &= check(row + ", the chart bar's bar_index", host.seen, want_seen);
        ok &= check(row + ", syminfo.mintick of the chart", chart_ticks, Values(chart_bars, 0.5));
        ok &= check(row + ", time_close of the chart", chart_ends, want_chart_ends);
        ok &= check(row + ", bar_index of the chart", chart_numbers, want_chart_numbers);
    }
    return ok;
}

// The chart trades from 09:00 to 16:00, and on this Monday until 11:30 only, as its list of
// single days says. The other symbol trades on. Whether the request is there before the run
// or made in it, each chart bar has the same elements.
bool listed_short_day() {
    const std::string row = "an array on a listed short day";
    constexpr std::int64_t day = 1440 * minute, hour = 60 * minute;
    Host host;
    host.registered = true;
    host.chart.clear();
    for (const std::int64_t open : {monday + 9 * hour, monday + 10 * hour, monday + 11 * hour,
                                    monday + day + 9 * hour, monday + day + 10 * hour})
        host.add_chart_bar(open, 1);
    Host::Request request;
    Values ends, before;  // the chart bars' ends in minutes, and the registered request's elements
    host.script = [&](Host& script) {
        if (ends.empty()) request = script.ask(first, "5"s, false, false, true);
        script.read(request, close_of);
        ends.push_back(script.ends());
        before.push_back(static_cast<double>(script.elements.size()));
        before.insert(before.end(), script.elements.begin(), script.elements.end());
        script.seen.push_back(static_cast<double>(request.elements.size()));
        script.seen.insert(script.seen.end(), request.elements.begin(), request.elements.end());
    };
    Values prices;  // 28 hours of 5 minutes each, from Monday 08:00 on
    for (int i = 0; i < 28 * 12; ++i) prices.push_back(i);
    host.set_syminfo_session("0900-1600");
    const bool ready = host.add_session_correction(19700105, "0900-1130")
        && host.hand_in(first, 5, monday + 8 * hour, prices);
    host.play("60");
    return ran(row, ready, host) && check(row + ", time_close of the chart", ends, {540, 600, 630, 1980, 2040})
        && check(row, host.seen, before);
}
}  // namespace

int main() {
    bool ok = heikin_ashi();
    ok &= symbols_in_turn();
    ok &= symbol_without_bars();
    ok &= invalid_symbol();
    ok &= chart_symbol_names();
    ok &= surroundings();
    ok &= listed_short_day();
    return ok ? 0 : 1;
}
