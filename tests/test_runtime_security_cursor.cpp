// Runtime security cursor source rows.
// Contract-row expectations are hand-computed from the stated contract;
// no TradingView capture is currently bound to any row in this file.
// TV CONTRACT: scalar lookahead ON prefixes/complete flag; OFF completed bars;
// lower-timeframe arrays contain completed elements even with lookahead ON.
// IMPLEMENTATION DETAIL: chart_open is first-observed/crossing input time;
// the crossings tested here are boundary-aligned, so only first-observed
// chart_open has an off-boundary case. Crossing-time discrimination is untested.
// one TLS (host,cursor) slot, peer hiding/root fallback and unwind restoration.
// METADATA ONLY: gaps_on has no tested NA/result-envelope rule in these rows.
// Expected bars below are hand-computed literals, never product aggregation.
#include <pineforge/bar.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/runtime_context.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using source::PineRuntimeSecurityCursor;
using source::PineRuntimeSecurityScope;

void require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

void number(double actual, double expected, const std::string& field) {
    if (std::isnan(expected)) {
        require(std::isnan(actual), field + ": expected NA");
    } else {
        require(std::isfinite(actual) && std::abs(actual - expected) <= 1e-12,
                field + ": actual=" + std::to_string(actual)
                    + " expected=" + std::to_string(expected));
    }
}

void equal_bar(const Bar& actual, const Bar& expected, const std::string& label) {
    number(actual.open, expected.open, label + ".open");
    number(actual.high, expected.high, label + ".high");
    number(actual.low, expected.low, label + ".low");
    number(actual.close, expected.close, label + ".close");
    number(actual.volume, expected.volume, label + ".volume");
    require(actual.timestamp == expected.timestamp, label + ".timestamp");
}

class Host final : public source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {}

    // Exercise the real public begin/run path, without assigning host fields.
    void prepare(const std::string& input, const std::string& chart,
                 std::int64_t input_ms = 60000) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        const std::array<Bar, 2> seed{{
            {100, 102, 97, 99, 7, 0},
            {99, 104, 98, 103, 11, input_ms},
        }};
        run(seed.data(), static_cast<int>(seed.size()), input, chart);
        require(last_error().empty(), "host prepare: " + last_error());
        require(main_period() == chart, "host chart clock was not installed");
    }
};

// Three unequal, direction-changing requested windows. All inputs matter:
// raw 3-minute outputs are (10,20,6,8,V15), (30,40,20,22,V41),
// and (5,12,1,10,V71), at 0, 180000, and 360000.
const std::array<Bar, 9> inputs{{
    {10, 18, 8, 14, 3, 0},
    {14, 20, 11, 12, 5, 60000},
    {12, 16, 6, 8, 7, 120000},
    {30, 36, 26, 34, 11, 180000},
    {34, 40, 25, 28, 13, 240000},
    {28, 32, 20, 22, 17, 300000},
    {5, 9, 2, 4, 19, 360000},
    {4, 7, 1, 6, 23, 420000},
    {6, 12, 3, 10, 29, 480000},
}};

const std::array<Bar, 9> raw_prefixes{{
    {10, 18, 8, 14, 3, 0},
    {10, 20, 8, 12, 8, 0},
    {10, 20, 6, 8, 15, 0},
    {30, 36, 26, 34, 11, 180000},
    {30, 40, 25, 28, 24, 180000},
    {30, 40, 20, 22, 41, 180000},
    {5, 9, 2, 4, 19, 360000},
    {5, 9, 1, 6, 42, 360000},
    {5, 12, 1, 10, 71, 360000},
}};

struct Row {
    Bar bar;
    bool complete;
    bool slot_new;
    std::int64_t requested_index;
    int sub_bar_index;
    std::int64_t chart_open;
    bool ta_installed;
    long long ta_index;
    long long ta_origin;
};

struct Capture {
    std::vector<Row> rows;
    std::vector<std::vector<Row>> arrays;
    std::vector<std::int64_t> starts;
    std::vector<std::size_t> begin_positions;
    double latest = std::numeric_limits<double>::quiet_NaN();

    void feed(PineRuntimeSecurityCursor& cursor, const Bar& bar,
              std::uint64_t input_index) {
        const ta::BarContext before = ta::bar_context();
        cursor.feed({bar, input_index, input_index + 1},
            [&](const Bar& delivered, bool complete) {
                require(!arrays.empty(), "delivery preceded begin_chart");
                const auto context = ta::bar_context();
                double close_before = std::numeric_limits<double>::quiet_NaN();
                for (const Row& row : rows)
                    if (row.requested_index < cursor.requested_index) close_before = row.bar.close;
                number(ta::previous_bar_close(), close_before, "the close one requested bar back");
                Row row{delivered, complete, cursor.slot_new,
                        cursor.requested_index, cursor.sub_bar_index,
                        cursor.chart_open, context.installed,
                        context.bar_index, context.origin};
                rows.push_back(row);
                arrays.back().push_back(row);
                latest = delivered.close;
            },
            [&] {
                require(cursor.chart_open == bar.timestamp, "implementation detail: begin_chart observed input timestamp");
                require(cursor.sub_bar_index == 0, "begin_chart resets array index");
                starts.push_back(cursor.chart_open);
                begin_positions.push_back(rows.size());
                arrays.emplace_back();
            });
        const auto after = ta::bar_context();
        require(after.installed == before.installed
                    && after.bar_index == before.bar_index
                    && after.origin == before.origin,
                "feed did not restore caller TA context");
        require(cursor.prior_input == bar.timestamp, "feed prior-input clock");
    }
};

void row(const Row& actual, const Bar& expected, bool complete, bool slot_new,
         std::int64_t index, int sub_index, std::int64_t chart_open,
         const std::string& label) {
    equal_bar(actual.bar, expected, label);
    require(actual.complete == complete, label + ".complete");
    require(actual.slot_new == slot_new, label + ".slot_new");
    require(actual.requested_index == index, label + ".requested_index");
    require(actual.sub_bar_index == sub_index, label + ".sub_bar_index");
    require(actual.chart_open == chart_open, label + ".chart_open [implementation detail]");
    require(actual.ta_installed, label + ".TA installed");
    require(actual.ta_index == index, label + ".TA requested index");
    require(actual.ta_origin == 0, label + ".TA origin");
}

void pristine(const PineRuntimeSecurityCursor& cursor,
              const std::string& requested, const std::string& chart,
              bool lookahead, bool gaps, bool lower, bool ha) {
    require(cursor.timeframe == requested, "factory requested timeframe");
    require(cursor.chart_timeframe == chart, "factory enclosing timeframe");
    require(cursor.timezone == "UTC" && cursor.session == "24x7",
            "factory symbol clock");
    // gaps_on is checked only as stored metadata, never as an NA policy.
    require(cursor.lookahead_on == lookahead && cursor.gaps_on == gaps
                && cursor.lower_array == lower && cursor.heikinashi == ha,
            "factory request flags");
    require(!cursor.ha_seeded && cursor.ha_open == 0 && cursor.ha_close == 0,
            "factory HA state");
    require(cursor.requested_index == -1 && cursor.sub_bar_index == 0
                && cursor.slot_new, "factory indices");
    const auto unset = std::numeric_limits<std::int64_t>::min();
    require(cursor.slot_open == unset && cursor.chart_open == unset
                && cursor.prior_input == unset, "factory clock sentinels");
}

template<class F>
void factory_error(F&& body, RunFailureCode code, const std::string& args,
                   const std::string& text) {
    bool caught = false;
    try {
        body();
    } catch (const std::runtime_error& error) {
        caught = true;
        const auto* info = dynamic_cast<const RunFailureInfo*>(&error);
        require(info != nullptr, "factory error lacks structured failure");
        const auto failure = classify_run_failure(error);
        require(failure.code == code && info->run_failure_code() == code,
                "factory failure code");
        require(failure.args && *failure.args == args, "factory failure arguments");
        require(std::string(error.what()) == text, "factory failure text");
    }
    require(caught, "factory unexpectedly accepted invalid request");
}

// IMPLEMENTATION DETAIL: native factory failure codes, arguments and text.
void factory_validation() {
    Host unknown;
    factory_error([&] { unknown.make_runtime_security_cursor("3", false, false, false); },
        RunFailureCode::run_options_rejected, "{\"option\":\"input_timeframe\"}",
        "request.security cannot infer input timeframe; pass input_tf explicitly");
    // Another symbol has bars of its own, but nobody can say what is longer than this chart.
    factory_error([&] {
        unknown.make_runtime_security_cursor("FABLE:OTHER", std::string("3"), false, false, true);
    }, RunFailureCode::request_timeframe_unsupported, "{\"reason\":\"lower_tf_script_unknown\"}",
        "request.security_lower_tf: script timeframe is unknown — cannot validate '3' against script TF");

    Host host;
    host.prepare("1", "6");
    for (bool lower : {false, true}) {
        const std::string function = lower ? "security_lower_tf" : "security";
        const std::string api = "request." + function;
        // expectation corrected: request_timeframe_invalid, "<api>: invalid timeframe literal
        // 'bogus'" -> the failure below, because a text that names no period stops the run with
        // these words. Recorded on TradingView for "4H".
        factory_error([&] {
            host.make_runtime_security_cursor("bogus", false, false, lower);
        }, RunFailureCode::pine_invalid_argument,
           "{\"argument\":\"RE10061\",\"function\":\"" + api + "\",\"rule\":\"unsupported_combination\"}",
           "Invalid value of the 'timeframe' argument ('bogus') in the '" + function + "' function.");
        // expectation corrected: "S" refused -> read, because a letter without a number means one
        // of its unit (Pine's manual, "Timeframe string specifications").
        pristine(host.make_runtime_security_cursor("S", false, false, lower), "S", "6", false, false, lower, false);
        // A count that an int can't hold is a period, but none that a request can read.
        factory_error([&] {
            host.make_runtime_security_cursor("2147483648S", false, false, lower);
        }, RunFailureCode::request_timeframe_invalid, "{\"api\":\"" + api + "\"}",
           api + ": invalid timeframe literal '2147483648S'");
    }
    // expectation corrected: "6" refused -> accepted, and "" too, as below on a chart of three
    // minutes, because an array takes the chart's own timeframe however the bars came in.
    // Recorded on TradingView: a chart of five minutes gives one element for five minutes,
    // the chart bar itself, and refuses ten.
    for (const std::string selected : {"6", ""})
        pristine(host.make_runtime_security_cursor(selected, false, false, true),
                 "6", "6", false, false, true, false);
    // An int can't hold the seconds of 818 months.
    for (const std::string selected : {"12", "M", "818M"}) {
        factory_error([&] {
            host.make_runtime_security_cursor(selected, false, false, true);
        }, RunFailureCode::request_timeframe_unsupported,
           "{\"reason\":\"lower_tf_not_finer_than_script\",\"script_tf\":\"6\"}",
           "request.security_lower_tf: requested timeframe must be finer than the chart timeframe");
    }

    Host calendar;
    calendar.prepare("1", "M");
    // expectation corrected: unknown chart -> accepted, because a month
    // contains minute bars even though its length varies.
    pristine(calendar.make_runtime_security_cursor("1", false, false, true), "1", "M", false, false, true, false);

    Host same;
    same.prepare("3", "3", 180000);
    pristine(same.make_runtime_security_cursor("", false, false, true),
             "3", "3", false, false, true, false);
    auto enclosing = same.make_runtime_security_cursor("3", false, false, false);
    {
        PineRuntimeSecurityScope scope(same, enclosing);
        for (const std::string selected : {"", "3"})
            pristine(same.make_runtime_security_cursor(selected, false, false, true),
                     "3", "3", false, false, true, false);
    }

    auto valid = host.make_runtime_security_cursor("3", true, true, false, true);
    pristine(valid, "3", "6", true, true, false, true);
    require(!valid.no_loaded_bars, "valid aggregate route");
    // expectation corrected: "requested timeframe must be finer than the chart timeframe" -> the
    // sentence below, because the request around the array is the bound, not the chart
    // (docs/pages/mtf.md, "Validation rules"). The arguments keep the chart's timeframe: they never
    // carry one that a script can compute (docs/pages/run-failure-codes.md).
    {
        const PineRuntimeSecurityScope scope(host, valid);
        factory_error([&] { host.make_runtime_security_cursor("6", false, false, true); },
            RunFailureCode::request_timeframe_unsupported,
            "{\"reason\":\"lower_tf_not_finer_than_script\",\"script_tf\":\"6\"}",
            "request.security_lower_tf: requested timeframe '6' must not be larger than '3', "
            "the timeframe of the request around it. The unit decides before the number.");
    }
    for (const bool lower : {false, true}) {
        auto absent_calendar = calendar.make_runtime_security_cursor("30S", false, false, lower);
        pristine(absent_calendar, "30S", "M", false, false, lower, false);
        require(absent_calendar.no_loaded_bars, "calendar chart finer-than-input empty route");
    }
    host.set_syminfo_timezone("Asia/Taipei");
    host.set_syminfo_session("0900-1700");
    const auto symbol_clock = host.make_runtime_security_cursor("3", false, false, false);
    require(symbol_clock.timezone == "Asia/Taipei" && symbol_clock.session == "0900-1700",
            "factory copies configured symbol clock");
}

struct Unwind {};

// IMPLEMENTATION DETAIL: scope isolation control. The scopes overlap across
// threads, but every scope access (including destruction) holds this mutex.
// Removing TLS therefore produces an ordered wrong observation, not a race.
struct ScopeTurns {
    std::mutex mutex;
    std::condition_variable changed;
    unsigned phase = 0;
    bool cancelled = false;

    void advance(unsigned next) { // Caller holds mutex.
        phase = next;
        changed.notify_all();
    }

    void wait(std::unique_lock<std::mutex>& lock, unsigned next) {
        changed.wait(lock, [&] { return cancelled || phase >= next; });
        if (cancelled)
            throw std::runtime_error("N6 host isolation setup: peer worker failed");
    }

    void cancel() {
        std::lock_guard<std::mutex> lock(mutex);
        cancelled = true;
        changed.notify_all();
    }
};

struct ScopeObservation {
    const PineRuntimeSecurityCursor* owner = nullptr;
    const PineRuntimeSecurityCursor* peer = nullptr;
    std::string owner_timeframe, peer_timeframe;
    std::string child_timeframe, child_chart_timeframe;
    std::string peer_child_timeframe, peer_child_chart_timeframe;
};

ScopeObservation observe_scope(const Host& owner, const Host& peer) {
    const auto child = owner.make_runtime_security_cursor("", false, false, false);
    const auto peer_child = peer.make_runtime_security_cursor("", false, false, false);
    return {PineRuntimeSecurityScope::current(owner),
            PineRuntimeSecurityScope::current(peer),
            owner.runtime_security_timeframe(""), peer.runtime_security_timeframe(""),
            child.timeframe, child.chart_timeframe,
            peer_child.timeframe, peer_child.chart_timeframe};
}

void expect_scope(const ScopeObservation& actual,
                  const PineRuntimeSecurityCursor* owner,
                  const std::string& owner_timeframe,
                  const std::string& peer_timeframe, const std::string& label) {
    require(actual.owner == owner, label + ".owner");
    require(actual.peer == nullptr, label + ".peer-hidden");
    require(actual.owner_timeframe == owner_timeframe, label + ".owner-timeframe");
    require(actual.peer_timeframe == peer_timeframe, label + ".peer-root-timeframe");
    require(actual.child_timeframe == owner_timeframe, label + ".child-timeframe");
    require(actual.child_chart_timeframe == owner_timeframe, label + ".child-chart");
    require(actual.peer_child_timeframe == peer_timeframe, label + ".peer-child-timeframe");
    require(actual.peer_child_chart_timeframe == peer_timeframe, label + ".peer-child-chart");
}

struct ScopeTrace {
    ScopeObservation before, overlap, inner, restored, after, after_peer_exit;
};

void two_hosts_two_threads_scope_isolation() {
    Host a, b;
    a.prepare("1", "12");
    b.prepare("1", "20");
    auto a_parent = a.make_runtime_security_cursor("6", false, false, false);
    auto a_child = a.make_runtime_security_cursor("3", false, false, false);
    auto b_parent = b.make_runtime_security_cursor("5", false, false, false);
    auto b_child = b.make_runtime_security_cursor("1", false, false, false);
    pristine(a_parent, "6", "12", false, false, false, false);
    pristine(a_child, "3", "12", false, false, false, false);
    pristine(b_parent, "5", "20", false, false, false, false);
    pristine(b_child, "1", "20", false, false, false, false);
    ScopeTurns turns;
    ScopeTrace seen_a, seen_b;
    std::exception_ptr error_a, error_b;

    std::thread first([&] {
        try {
            std::unique_lock<std::mutex> lock(turns.mutex);
            seen_a.before = observe_scope(a, b);
            {
                PineRuntimeSecurityScope outer(a, a_parent);
                turns.advance(1);
                turns.wait(lock, 2); // B's outer scope is now alive.
                seen_a.overlap = observe_scope(a, b);
                try {
                    PineRuntimeSecurityScope inner(a, a_child);
                    seen_a.inner = observe_scope(a, b);
                    throw Unwind{};
                } catch (const Unwind&) {}
                seen_a.restored = observe_scope(a, b);
                turns.advance(3);
                turns.wait(lock, 4); // B has also unwound its inner scope.
            }
            seen_a.after = observe_scope(a, b);
            turns.advance(5); // A exits while B's outer scope is still alive.
            turns.wait(lock, 6);
            seen_a.after_peer_exit = observe_scope(a, b);
        } catch (...) {
            error_a = std::current_exception();
            turns.cancel();
        }
    });
    std::thread second;
    try {
        second = std::thread([&] {
            try {
                std::unique_lock<std::mutex> lock(turns.mutex);
                turns.wait(lock, 1);
                seen_b.before = observe_scope(b, a);
                {
                    PineRuntimeSecurityScope outer(b, b_parent);
                    seen_b.overlap = observe_scope(b, a);
                    turns.advance(2);
                    turns.wait(lock, 3);
                    try {
                        PineRuntimeSecurityScope inner(b, b_child);
                        seen_b.inner = observe_scope(b, a);
                        throw Unwind{};
                    } catch (const Unwind&) {}
                    seen_b.restored = observe_scope(b, a);
                    turns.advance(4);
                    turns.wait(lock, 5);
                    seen_b.after_peer_exit = observe_scope(b, a);
                }
                seen_b.after = observe_scope(b, a);
                turns.advance(6);
            } catch (...) {
                error_b = std::current_exception();
                turns.cancel();
            }
        });
    } catch (...) {
        turns.cancel();
        first.join();
        throw; // Thread creation is setup failure, never mutant evidence.
    }
    first.join();
    second.join();
    if (error_a) std::rethrow_exception(error_a);
    if (error_b) std::rethrow_exception(error_b);

    // Check the paired active observations first, so mutants reach this row
    // before any pre-existing single-thread assertion. Expectations are fixed
    // by the distinct host/request inputs above, never copied from observations.
    expect_scope(seen_a.overlap, &a_parent, "6", "20", "N6 isolation A overlap");
    expect_scope(seen_b.overlap, &b_parent, "5", "12", "N6 isolation B overlap");
    expect_scope(seen_a.inner, &a_child, "3", "20", "N6 isolation A inner");
    expect_scope(seen_b.inner, &b_child, "1", "12", "N6 isolation B inner");
    expect_scope(seen_a.restored, &a_parent, "6", "20", "N6 isolation A unwind");
    expect_scope(seen_b.restored, &b_parent, "5", "12", "N6 isolation B unwind");
    expect_scope(seen_a.before, nullptr, "12", "20", "N6 isolation A entry");
    expect_scope(seen_b.before, nullptr, "20", "12", "N6 isolation B entry");
    expect_scope(seen_a.after, nullptr, "12", "20", "N6 isolation A exit");
    expect_scope(seen_b.after_peer_exit, &b_parent, "5", "12",
                 "N6 isolation B after A exit");
    expect_scope(seen_b.after, nullptr, "20", "12", "N6 isolation B exit");
    expect_scope(seen_a.after_peer_exit, nullptr, "12", "20",
                 "N6 isolation A after B exit");
}

// IMPLEMENTATION DETAIL: one TLS (host,cursor) slot, including peer hiding.
// These identity/inheritance/unwind expectations have no TV surface.
void inherited_scopes_and_identity() {
    Host host, peer;
    host.prepare("1", "12");
    peer.prepare("1", "9");
    auto parent = host.make_runtime_security_cursor("6", false, false, false);
    require(PineRuntimeSecurityScope::current(host) == nullptr, "initial scope");
    require(host.runtime_security_timeframe("") == "12", "root inheritance");
    {
        PineRuntimeSecurityScope outer(host, parent);
        require(PineRuntimeSecurityScope::current(host) == &parent, "parent identity");
        require(PineRuntimeSecurityScope::current(peer) == nullptr, "owner isolation");
        auto child = host.make_runtime_security_cursor("", true, false, false);
        pristine(child, "6", "6", true, false, false, false);
        auto finer = host.make_runtime_security_cursor("3", false, false, true);
        pristine(finer, "3", "6", false, false, true, false);
        try {
            PineRuntimeSecurityScope inner(host, finer);
            require(PineRuntimeSecurityScope::current(host) == &finer, "child identity");
            require(host.runtime_security_timeframe("") == "3", "child inheritance");
            require(host.runtime_security_timeframe("2") == "2", "explicit override");
            auto grandchild = host.make_runtime_security_cursor("", false, false, false);
            pristine(grandchild, "3", "3", false, false, false, false);
            throw Unwind{};
        } catch (const Unwind&) {}
        require(PineRuntimeSecurityScope::current(host) == &parent, "unwind identity");
        require(host.runtime_security_timeframe("") == "6", "unwind inheritance");
        auto other = peer.make_runtime_security_cursor("", false, false, false);
        pristine(other, "9", "9", false, false, false, false);
        {
            PineRuntimeSecurityScope peer_scope(peer, other);
            require(PineRuntimeSecurityScope::current(peer) == &other, "peer identity");
            require(PineRuntimeSecurityScope::current(host) == nullptr, "peer hides owner");
            require(host.runtime_security_timeframe("") == "12", "peer root fallback");
        }
        require(PineRuntimeSecurityScope::current(host) == &parent, "peer unwind");
    }
    require(PineRuntimeSecurityScope::current(host) == nullptr
                && PineRuntimeSecurityScope::current(peer) == nullptr, "scope exit");
    host.prepare("1", "3");
    auto reset = host.make_runtime_security_cursor("", false, false, false);
    pristine(reset, "3", "3", false, false, false, false);
}

// TV CONTRACT: scalar partial/completed delivery and complete flags.
// IMPLEMENTATION DETAIL: chart_open; tested crossings are boundary-aligned.
void chart_boundaries_and_publication() {
    Host host;
    host.prepare("1", "1");
    auto minute = host.make_runtime_security_cursor("3", false, true, false);
    Capture epoch;
    for (int i = 0; i < 3; ++i)
        epoch.feed(minute, {10, 12, 9, 11, 1, (i - 1) * 60000LL}, i);
    require(epoch.starts == std::vector<std::int64_t>({-60000, 0, 60000}),
            "the epoch begins a chart bar and has a successor");

    host.prepare("1", "6");
    for (bool lookahead : {false, true}) {
        // gaps_on is factory metadata here; the cursor has no result/NA envelope.
        auto cursor = host.make_runtime_security_cursor("3", lookahead, true, false);
        Capture out;
        ta::BarContextScope chart_context(73, 19);
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            out.feed(cursor, inputs[i], i);
            const auto count = lookahead ? i + 1 : (i + 1) / 3;
            require(out.rows.size() == count, "publication callback count per input");
            if (count == 0) {
                number(out.latest, std::numeric_limits<double>::quiet_NaN(),
                       "no completed publication");
                require(cursor.requested_index == -1, "no requested slot before delivery");
                require(cursor.slot_open == std::numeric_limits<std::int64_t>::min(),
                        "no slot timestamp before delivery");
            } else {
                const std::size_t delivered_input = lookahead ? i : count * 3 - 1;
                number(out.latest, raw_prefixes[delivered_input].close, "latest publication");
                require(cursor.requested_index
                            == static_cast<std::int64_t>(delivered_input / 3),
                        "cursor requested index after input");
            }
            require(cursor.sub_bar_index == 0, "scalar request has no lower-array count");
        }
        require(out.starts == std::vector<std::int64_t>({0, 360000}),
                "implementation detail: chart begins at observed/crossing input times");
        require(out.begin_positions == (lookahead ? std::vector<std::size_t>{0, 6}
                                                   : std::vector<std::size_t>{0, 2}),
                "begin_chart precedes new chart deliveries");
        for (std::size_t j = 0; j < out.rows.size(); ++j) {
            const std::size_t i = lookahead ? j : j * 3 + 2;
            row(out.rows[j], raw_prefixes[i], i % 3 == 2,
                !lookahead || i % 3 == 0, static_cast<std::int64_t>(i / 3), 0,
                i < 6 ? 0 : 360000, "scalar row " + std::to_string(j));
        }
        require(cursor.slot_open == 360000 && cursor.chart_open == 360000,
                "terminal requested and chart clocks");
    }
}

void lower_arrays_every_element() {
    Host host;
    host.prepare("1", "6");
    // TV CONTRACT: lower arrays contain completed bars even with lookahead ON.
    auto cursor = host.make_runtime_security_cursor("2", true, false, true);
    Capture out;
    const std::array<double, 9> latest{{
        std::numeric_limits<double>::quiet_NaN(), 12, 12, 34, 34, 22, 22, 6, 6,
    }};
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        out.feed(cursor, inputs[i], i);
        require(out.rows.size() == (i + 1) / 2, "lower aggregate callback count");
        const int expected_count = i < 6 ? static_cast<int>((i + 1) / 2)
                                         : static_cast<int>((i - 5) / 2);
        require(cursor.sub_bar_index == expected_count, "lower aggregate count/reset");
        number(out.latest, latest[i], "lower latest completed value");
        require(cursor.requested_index == static_cast<std::int64_t>((i + 1) / 2) - 1,
                "lower requested index after every input");
    }
    const std::array<Bar, 4> expected{{
        {10, 20, 8, 12, 8, 0},
        {12, 36, 6, 34, 18, 120000},
        {34, 40, 20, 22, 30, 240000},
        {5, 9, 1, 6, 42, 360000},
    }};
    require(out.starts == std::vector<std::int64_t>({0, 360000}), "lower chart starts");
    require(out.begin_positions == std::vector<std::size_t>({0, 3}), "lower begin order");
    require(out.arrays.size() == 2 && out.arrays[0].size() == 3
                && out.arrays[1].size() == 1, "every chart array count");
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto chart = i < 3 ? 0u : 1u;
        const auto offset = i < 3 ? i : 0u;
        row(out.arrays[chart][offset], expected[i], true, true,
            static_cast<std::int64_t>(i), static_cast<int>(offset),
            chart == 0 ? 0 : 360000, "lower array element " + std::to_string(i));
    }
    // The ninth input leaves a partial requested bar; no invented fifth element.
    require(cursor.requested_index == 3 && cursor.slot_open == 360000,
            "lower incomplete tail did not advance published slot");
}

void lower_arrays_by_end() {
    // Build the cursor during the run so it sees the input's trading dates.
    struct ArrayHost final : source::PineStrategyHost {
        std::string requested;
        std::vector<Bar> bars;
        std::size_t next = 0;
        std::optional<PineRuntimeSecurityCursor> cursor;
        Capture out;

        void on_source_bar(const Bar&) override {
            if (!cursor) cursor.emplace(make_runtime_security_cursor(requested, false, false, true));
            const auto end = chart_time_close();
            while (next < bars.size() && bars[next].timestamp < end) {
                out.feed(*cursor, bars[next], next);
                ++next;
            }
        }
    };
    const auto check = [](const char* input, const char* chart, const std::string& requested,
                          int minutes, int n, const std::vector<std::vector<double>>& expected) {
        ArrayHost host;
        host.requested = requested;
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("24x7");
        for (int i = 0; i < n; ++i) {
            const double price = i + 1;
            host.bars.push_back({price, price, price, price, 1,
                                 1704067200000LL + i * 60000LL * minutes});
        }
        host.run(host.bars.data(), n, input, chart);
        const auto& arrays = host.out.arrays;
        require(host.last_error().empty() && arrays.size() == expected.size(),
                "NOT COMPARED: " + requested + " error '" + host.last_error()
                + "'/empty, chart bars " + std::to_string(arrays.size()) + "/"
                + std::to_string(expected.size()));
        for (std::size_t i = 0; i < arrays.size(); ++i) {
            const auto label = requested + " chart bar " + std::to_string(i);
            require(arrays[i].size() == expected[i].size(),
                    "NOT COMPARED: " + label + " elements " + std::to_string(arrays[i].size())
                    + "/" + std::to_string(expected[i].size()));
            for (std::size_t j = 0; j < arrays[i].size(); ++j)
                number(arrays[i][j].bar.close, expected[i][j], label + " close " + std::to_string(j));
        }
    };
    // Monday 2024-01-01 starts both the week and the year's day count.
    // Price n closes day n. At 1440 minutes every day ends one element.
    check("1D", "1W", "1440", 1440, 28, {
        {1, 2, 3, 4, 5, 6, 7}, {8, 9, 10, 11, 12, 13, 14},
        {15, 16, 17, 18, 19, 20, 21}, {22, 23, 24, 25, 26, 27, 28}});
    // Two-day ends are even. Split after days 7, 14, 21 and 28, including
    // each exact end: days 7+8 close in week two, 21+22 in week four.
    check("1D", "1W", "2D", 1440, 28, {{2, 4, 6}, {8, 10, 12, 14},
                                        {16, 18, 20}, {22, 24, 26, 28}});
    // Ends 45 | 90 | 135, 180 by rule 24 take the third, sixth, ninth
    // and twelfth 15-minute closes; 180 belongs to the third hour.
    check("15", "60", "45", 15, 12, {{3}, {6}, {9, 12}});
    // Four-minute ends 4 | 8, 12: the second element spans minute 6.
    check("1", "6", "4", 1, 12, {{4}, {8, 12}});
}

void lower_array_last_minute() {
    for (bool dated : {false, true}) {
        Host host;
        if (dated)
            require(host.set_symbol_calendar({{0, 24 * 60 * 60000}}), "expected one UTC day");
        host.prepare("1", "6");
        for (bool lookahead : {false, true}) {
            auto cursor = host.make_runtime_security_cursor("2", lookahead, false, true);
            Capture out;
            // The only print, [5,6), ends both [4,6) and the chart's [0,6).
            // Its close (22) is the sole completed element, even without minute 4.
            out.feed(cursor, inputs[5], 0);
            require(out.arrays.size() == 1 && out.arrays[0].size() == 1,
                    "expected one lower close at minute 6, got " + std::to_string(out.rows.size()));
            number(out.arrays[0][0].bar.close, 22, "last lower close");
        }
    }
}

// A request finer than every row of the run. Recorded on TradingView where it has
// no finer bars: request.security reads na, request.security_lower_tf gives an
// array of size 0, and the script runs on.
// IMPLEMENTATION DETAIL: empty-route/NA state; gaps_on is metadata only.
void no_loaded_bars_has_no_publication(const std::string& chart, bool lower_array) {
    Host host;
    host.prepare("3", chart, 180000);
    // Six minutes hold two rows of three minutes; the chart fed alone is its rows.
    const auto starts = chart == "6" ? std::vector<std::int64_t>{0, 360000}
                                     : std::vector<std::int64_t>{0, 180000, 360000};
    for (bool lookahead : {false, true}) {
        auto cursor = host.make_runtime_security_cursor("1", lookahead, !lower_array, lower_array);
        require(cursor.no_loaded_bars, "factory empty route");
        Capture out;
        for (std::size_t i = 0; i < inputs.size(); i += 3) {
            out.feed(cursor, inputs[i], i / 3);
            require(out.rows.empty() && cursor.requested_index == -1
                        && cursor.sub_bar_index == 0, "empty route must not publish");
            number(out.latest, std::numeric_limits<double>::quiet_NaN(), "empty route NA");
        }
        require(out.starts == starts, "empty route still advances chart clock");
        require(out.begin_positions == std::vector<std::size_t>(starts.size(), 0),
                "empty route begin positions");
        require(out.arrays.size() == starts.size(), "empty route arrays");
        require(cursor.slot_open == std::numeric_limits<std::int64_t>::min()
                    && !cursor.ha_seeded, "empty route preserves unpublished state");
    }
}

// TV CONTRACT: scalar delivery and complete flags.
// IMPLEMENTATION DETAIL: hand-computed Heikin Ashi values, seeds and chart_open.
void heikin_ashi_complete_and_partial() {
    Host host;
    host.prepare("1", "6");
    // HA close = (O+H+L+C)/4. Before first completion open=(O+C)/2.
    // Completed seeds: (9,11), (10,28), (19,7). Later opens are the
    // PREVIOUS completed seed's average, including throughout partial updates.
    const std::array<Bar, 9> expected{{
        {12, 18, 8, 12.5, 3, 0},
        {11, 20, 8, 12.5, 8, 0},
        {9, 20, 6, 11, 15, 0},
        {10, 36, 10, 31.5, 11, 180000},
        {10, 40, 10, 30.75, 24, 180000},
        {10, 40, 10, 28, 41, 180000},
        {19, 19, 2, 5, 19, 360000},
        {19, 19, 1, 5.25, 42, 360000},
        {19, 19, 1, 7, 71, 360000},
    }};
    const std::array<double, 9> seed_open{{0, 0, 9, 9, 9, 10, 10, 10, 19}};
    const std::array<double, 9> seed_close{{0, 0, 11, 11, 11, 28, 28, 28, 7}};
    for (bool lookahead : {false, true}) {
        auto cursor = host.make_runtime_security_cursor("3", lookahead, false, false, true);
        Capture out;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            out.feed(cursor, inputs[i], i);
            require(out.rows.size() == (lookahead ? i + 1 : (i + 1) / 3),
                    "HA callback count");
            require(cursor.ha_seeded == (i >= 2), "HA seed completion flag");
            number(cursor.ha_open, seed_open[i], "HA completed seed open");
            number(cursor.ha_close, seed_close[i], "HA completed seed close");
            require(cursor.sub_bar_index == 0, "HA scalar count");
            if (!lookahead && i < 2) {
                number(out.latest, std::numeric_limits<double>::quiet_NaN(),
                       "HA incomplete result is absent");
                require(cursor.requested_index == -1, "HA no slot before completion");
            } else {
                const auto last_input = lookahead ? i : ((i + 1) / 3) * 3 - 1;
                number(out.latest, expected[last_input].close, "HA latest delivered value");
                require(cursor.requested_index == static_cast<std::int64_t>(last_input / 3),
                        "HA requested index after every input");
                require(cursor.slot_open == expected[last_input].timestamp,
                        "HA requested slot timestamp");
            }
            if (lookahead || i % 3 == 2) {
                row(out.rows.back(), expected[i], i % 3 == 2,
                    !lookahead || i % 3 == 0, static_cast<std::int64_t>(i / 3),
                    0, i < 6 ? 0 : 360000, "HA row " + std::to_string(i));
            }
        }
        require(out.starts == std::vector<std::int64_t>({0, 360000}),
                "HA chart clock is independent of requested clock");
        require(out.begin_positions == (lookahead ? std::vector<std::size_t>{0, 6}
                                                   : std::vector<std::size_t>{0, 2}),
                "HA chart begin order");
    }
}

// IMPLEMENTATION DETAIL: a fresh cursor starts at its first observed input.
// Keep these values pending an independent off-boundary TV witness.
void handoff_switch_and_factory_reset() {
    Host host;
    host.prepare("1", "6");
    auto original = host.make_runtime_security_cursor("3", true, false, false, true);
    Capture continued;
    continued.feed(original, inputs[0], 0);
    require(continued.rows.size() == 1, "handoff first partial count");
    row(continued.rows[0], {12, 18, 8, 12.5, 3, 0},
        false, true, 0, 0, 0, "handoff first partial");
    continued.feed(original, inputs[1], 1);
    require(continued.rows.size() == 2, "handoff second partial count");
    row(continued.rows[1], {11, 20, 8, 12.5, 8, 0},
        false, false, 0, 0, 0, "handoff second partial");
    auto handed_off = std::move(original);
    continued.feed(handed_off, inputs[2], 2);
    require(continued.rows.size() == 3 && continued.starts.size() == 1,
            "move handoff retains partial clock");
    row(continued.rows.back(), {9, 20, 6, 11, 15, 0}, true, false, 0, 0, 0,
        "handoff completion");
    require(handed_off.ha_seeded, "handoff seeds on completion");

    auto switched = host.make_runtime_security_cursor("1", false, false, false);
    pristine(switched, "1", "6", false, false, false, false);
    Capture other;
    other.feed(switched, inputs[3], 3);
    require(other.rows.size() == 1 && other.starts == std::vector<std::int64_t>({180000}),
            "new request starts its own observed chart");
    row(other.rows[0], inputs[3], true, true, 0, 0, 180000, "switched clock");
    continued.feed(handed_off, inputs[3], 3);
    require(continued.rows.size() == 4 && continued.starts.size() == 1,
            "original clock has one new partial after switch");
    row(continued.rows.back(), {10, 36, 10, 31.5, 11, 180000},
        false, true, 1, 0, 0, "original clock survives switch");

    host.prepare("1", "3");
    auto fresh = host.make_runtime_security_cursor("", true, false, false, true);
    pristine(fresh, "3", "3", true, false, false, true);
    Capture restarted;
    restarted.feed(fresh, inputs[3], 0);
    require(restarted.rows.size() == 1
                && restarted.starts == std::vector<std::int64_t>({180000}),
            "fresh factory begins one independent chart");
    row(restarted.rows.at(0), {32, 36, 26, 31.5, 11, 180000},
        false, true, 0, 0, 180000, "fresh factory resets HA seed and index");
    require(!fresh.ha_seeded && fresh.ha_open == 0 && fresh.ha_close == 0,
            "fresh partial has no inherited HA seed");
}

// IMPLEMENTATION DETAIL: scope/TA restoration on delivery unwind.
void throwing_delivery_restores_context() {
    Host host;
    host.prepare("1", "6");
    auto cursor = host.make_runtime_security_cursor("1", false, false, false);
    ta::BarContextScope caller(81, 27);
    bool began = false, delivered = false, caught = false;
    try {
        PineRuntimeSecurityScope scope(host, cursor);
        cursor.feed({inputs[0], 0, 1}, [&](const Bar& bar, bool complete) {
            delivered = true;
            equal_bar(bar, inputs[0], "throwing delivery subject");
            require(began && complete && cursor.slot_new && cursor.requested_index == 0,
                    "throwing delivery publication fields");
            const auto context = ta::bar_context();
            require(context.installed && context.bar_index == 0 && context.origin == 0,
                    "throwing delivery requested TA context");
            require(PineRuntimeSecurityScope::current(host) == &cursor,
                    "throwing delivery scope identity");
            throw Unwind{};
        }, [&] { began = true; });
    } catch (const Unwind&) { caught = true; }
    require(began && delivered && caught, "delivery exception must propagate");
    const auto restored = ta::bar_context();
    require(restored.installed && restored.bar_index == 81 && restored.origin == 27,
            "throwing delivery TA unwind");
    require(PineRuntimeSecurityScope::current(host) == nullptr, "throwing scope unwind");
}
} // namespace

int main() {
    try {
        two_hosts_two_threads_scope_isolation();
        factory_validation();
        inherited_scopes_and_identity();
        chart_boundaries_and_publication();
        lower_arrays_every_element();
        lower_arrays_by_end();
        lower_array_last_minute();
        for (const std::string chart : {"6", "3"})
            for (const bool lower_array : {false, true}) no_loaded_bars_has_no_publication(chart, lower_array);
        heikin_ashi_complete_and_partial();
        handoff_switch_and_factory_reset();
        throwing_delivery_restores_context();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "runtime security cursor failure: %s\n", error.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "runtime security cursor failure: unexpected exception\n");
        return 1;
    }
    std::puts("runtime security cursor: all rows completed");
    return 0;
}
