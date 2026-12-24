#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// With lookahead a request shorter than the chart's bars reads the bar at the chart bar's opening, and
// a request inside of it "runs as on a chart of the outer timeframe" (docs/pages/mtf.md). The market
// may not trade in the last part of that outer bar. It is over all the same, with the first row behind
// it or with its chart bar. So a value inside of it is its last bar, and an array holds that one, too:
// over history and live, for an outer request that is written in the script and for one that is made
// while it runs. The k-th row trades at k. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
// An hour of a day, in UTC. Day 0 is Monday, 6 January 2025.
constexpr Stamp at(int day, int clock) { return 1'736'121'600'000 + (day * 24 + clock) * hour; }

// The first and the last row of a bar.
std::string rows_of(const Bar& bar) {
    return std::to_string(static_cast<int>(bar.open)) + '-' + std::to_string(static_cast<int>(bar.close));
}

struct Scene {
    const char *name, *type, *hours;
    std::vector<Bar> rows;           // of an hour each
    SessionDates days;               // the list of all trading days, or none
    std::vector<std::string> outer;  // the rows of the outer bar on each chart bar
};

// What generated code builds for a request that is made while the script runs.
struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::string shown;

    explicit Inner(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (!complete) return;
            if (!cursor.lower_array) shown.clear();
            shown += ' ' + rows_of(bar);
        }, [&] { if (cursor.lower_array) shown.clear(); });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

constexpr const char* names[]{"a value", "an array"};
using Shown = std::array<std::string, 2>;

struct Script final : source::PineStrategyHost {
    const bool made;           // whether the outer request is made while the script runs
    std::vector<Shown> reads;  // by chart bar: the outer bar and what is shown inside of it

    Script(const Scene& scene, bool during) : made(during) {
        set_syminfo_type(scene.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.hours);
        runtime_contexts().enable_history();
    }
    void ask(const Bar& outer) {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < now_.size(); ++i) {
            const auto handle = service.get_or_create({100 + i, "120", service.active_context()}, [&] {
                return std::make_unique<Inner>(make_runtime_security_cursor("120", false, false, i == 1));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = rows_of(outer) + ':' + dynamic_cast<Inner&>(service.published(handle)).shown;
        }
    }

private:
    Shown now_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!made) register_security_eval(0, "120", input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { ask(bar); }
    void on_source_bar(const Bar&) override {
        if (made) make();
        reads.push_back(now_);
    }
    void make();  // the outer request
};

struct Outer final : RuntimeContextEvaluator {
    Script& script;
    source::PineRuntimeSecurityCursor cursor;

    Outer(Script& host, source::PineRuntimeSecurityCursor made) : script(host), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) {
            const source::PineRuntimeSecurityScope body(script, cursor);
            script.ask(bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void Script::make() {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({1, "120", service.active_context()}, [&] {
        return std::make_unique<Outer>(*this, make_runtime_security_cursor("120", true, false, false));
    });
    service.advance(handle, runtime_security_frontier());
}

// The chart has bars of four hours.
bool check(const Scene& scene, bool made, bool live) {
    Script script(scene, made);
    const auto& rows = scene.rows;
    bool taken = scene.days.empty() || script.set_symbol_calendar(scene.days);
    if (taken && !live) script.run(rows.data(), static_cast<int>(rows.size()), "60", "240");
    if (taken && live) {
        // It begins with two rows. Each of the others comes as one trade and ends by the clock.
        std::size_t k = 2;
        taken = script.stream_begin(rows.data(), static_cast<int>(k), "60", "240");
        for (; taken && k < rows.size(); ++k)
            taken = script.stream_push_tick({rows[k].timestamp, k, rows[k].close, 1})
                && script.stream_advance_time(rows[k].timestamp + hour);
        taken = taken && script.stream_end();
    }
    const auto name = std::string(scene.name) + (live ? ", live" : ", over history")
        + (made ? ", the outer request made during the run" : ", the outer request written in the script");
    if (!taken || !script.last_error().empty() || script.reads.size() != scene.outer.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << scene.outer.size() << " chart bars, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < scene.outer.size(); ++bar)
        for (std::size_t i = 0; i < std::size(names); ++i) {
            const auto want = scene.outer[bar] + ": " + scene.outer[bar], &got = script.reads[bar][i];
            if (got == want) continue;
            std::cerr << "FAIL " << name << ", " << names[i] << " on chart bar " << bar + 1 << ": expected '" << want
                      << "', got '" << got << "'\n";
            ok = false;
        }
    return ok;
}

// A row for each hour from `from` up to `until`, but for the one at `missing`.
void trade(std::vector<Bar>& rows, int& number, int day, int from, int until, int missing = -1) {
    for (int clock = from; clock < until; ++clock) {
        if (clock == missing) continue;
        const double k = ++number;
        rows.push_back({k, k, k, k, 1, at(day, clock)});
    }
}
}  // namespace

int main() {
    // A day has a chart bar from 9:00 and a short one from 13:00 on. On Tuesday nothing trades at 10:00,
    // with rows behind it in the same chart bar, and nothing at 14:00, with no row behind it there.
    Scene days{"days", "stock", "0900-1500", {}, {}, {"1-2", "5-6", "7-7", "10-10", "11-12", "15-16"}};
    int number = 0;
    trade(days.rows, number, 0, 9, 15);
    trade(days.rows, number, 1, 9, 13, 10);
    trade(days.rows, number, 1, 13, 15, 14);
    trade(days.rows, number, 2, 9, 15);

    // A night ends at 3:00 with a chart bar of two hours, before the break. In Tuesday's, on Monday's
    // evening, nothing trades in the last of them. The run has the list of all trading days.
    Scene nights{"nights before a break", "futures", "1700-0300,0900-1500", {},
                 {{at(-3, 17), at(0, 15)}, {at(0, 17), at(1, 15)}},
                 {"1-2", "5-6", "9-10", "11-12", "15-16", "17-18", "21-22", "25-25", "26-27", "30-31"}};
    number = 0;
    trade(nights.rows, number, -3, 17, 27);
    trade(nights.rows, number, 0, 9, 15);
    trade(nights.rows, number, 0, 17, 27, 26);
    trade(nights.rows, number, 1, 9, 15);

    bool ok = true;
    for (const auto* scene : {&days, &nights})
        for (const bool made : {false, true})
            for (const bool live : {false, true}) ok &= check(*scene, made, live);
    return ok ? 0 : 1;
}
