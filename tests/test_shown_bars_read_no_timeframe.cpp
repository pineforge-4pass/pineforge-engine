#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/native_feed_period.hpp"
#include "../src/timezone.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart gives a script each bar of a request, and the run asks for each of them, or for each of its rows, whether the
// request has the chart's own length. On a chart of days the last letters of the two timeframes say that a shorter
// request hasn't, and on one of minutes the digits do. Where the run makes the chart's bars of five minutes itself, it
// also asks at the end of each whether the minute at hand opens another one, and it knows their length from the start.
// So days with twice as many minutes read no more timeframes from their texts, for a request that is written in the
// script and for one that is made while it runs, on a chart made of the minutes and on one that has them beside it. Two
// texts name one timeframe all the same if they differ only in how they write it, as "D" and "1D" do. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr int opens = 9 * 60, weeks = 2;

struct Way {
    const char* name;
    bool during, ahead;  // whether the request is made while the script runs, and whether it looks ahead
    bool beside;         // the chart's days were handed in with the minutes beside them, else the run makes them
    const char* chart = "1D";  // of a chart that the run makes
};

struct Script final : source::PineStrategyHost {
    const bool during, ahead;
    int shown = 0;  // the bars that the request has given out whole

    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        int& shown;

        Made(source::PineRuntimeSecurityCursor made, int& count) : cursor(std::move(made)), shown(count) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar&, bool complete) { shown += complete; }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const char* hours, const Way& way) : during(way.during), ahead(way.ahead) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!during) register_security_eval(0, "15", input_tf_, ahead, false);
    }
    void evaluate_security(int, const Bar&, bool complete) override { shown += complete; }
    void on_source_bar(const Bar&) override {
        if (!during) return;
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "15", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("15", ahead, false, false), shown);
        });
        service.advance(handle, runtime_security_frontier());
    }
};

struct Work {
    std::uint64_t texts = 0;
    int shown = 0;
    std::string error;
};

// Two weeks from Monday to Friday, with so many minutes a day.
Work play(int minutes, const char* hours, const Way& way) {
    std::vector<Bar> rows, days;
    for (int date = 0; date < weeks * 7; ++date) {
        if (date % 7 > 4) continue;
        const auto midnight = monday + date * day_ms;
        days.push_back({100, 100, 100, 100, static_cast<double>(minutes), midnight + opens * minute});
        for (int time = opens; time < opens + minutes; ++time)
            rows.push_back({100, 100, 100, 100, 1, midnight + time * minute});
    }
    const int count = static_cast<int>(rows.size());
    Script script(hours, way);
    const bool taken = !way.beside || script.set_aux_security_feed(rows.data(), count, "1");
    const auto before = Scope::timeframes_read_for_test;
    if (way.beside) script.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    else script.run(rows.data(), count, "1", way.chart);
    return {Scope::timeframes_read_for_test - before, script.shown,
            taken ? script.last_error() : "the minutes were refused"};
}

bool reads_no_more(const Way& way) {
    const auto few = play(200, "0900-1220:23456", way), many = play(400, "0900-1540:23456", way);
    const auto* const name = way.name;
    if (!few.error.empty() || !many.error.empty() || few.shown <= 0 || many.shown <= few.shown) {
        std::cerr << "NOT COMPARED [" << name << "]: expected more bars from days of 400 minutes than from days of 200 "
                  << "and no error, got " << many.shown << " and " << few.shown << ", '" << few.error << many.error
                  << "'\n";
        return false;
    }
    const bool ok = many.texts <= few.texts;
    (ok ? std::cout : std::cerr) << (ok ? "" : "FAIL ") << '[' << name << "] " << few.shown << " bars and " << few.texts
        << " texts read with 200 minutes a day, " << many.shown << " bars and " << many.texts
        << " texts read with 400, expected no more\n";
    return ok;
}

bool names_one(const char* one, const char* other, bool same) {
    if (internal::same_timeframe(one, other) == same && internal::same_timeframe(other, one) == same) return true;
    std::cerr << "FAIL \"" << one << "\" and \"" << other << "\": expected "
              << (same ? "one timeframe" : "two timeframes") << '\n';
    return false;
}
}  // namespace

int main() {
    constexpr struct { const char *one, *other; bool same; } pairs[]{
        {"D", "1D", true}, {"W", "1W", true}, {"M", "1M", true}, {"S", "1S", true}, {"60S", "1", true},
        {"15", "15", true}, {"3M", "3M", true}, {"", "", true},
        {"15", "1D", false}, {"1440", "1D", false}, {"30S", "D", false}, {"D", "W", false}, {"W", "1M", false},
        {"2D", "1D", false}, {"90S", "1", false}, {"5", "15", false}, {"60", "240", false}, {"060", "60", false},
        {"300S", "5", true}, {"", "1D", false}, {"", "15", false},
        {"x", "1D", false}, {"x", "15", false}, {"1d", "1D", false}, {"D1", "1D", false}, {"0D", "D", false}};
    bool ok = true;
    for (const Way& way : {Way{"written in the script", false, false, false},
                           Way{"written in the script, with lookahead", false, true, false},
                           Way{"made while the script runs", true, false, false},
                           Way{"written in the script, the minutes beside the days", false, false, true},
                           Way{"written in the script, with lookahead, the minutes beside the days", false, true, true},
                           Way{"made while the script runs, the minutes beside the days", true, false, true},
                           Way{"written in the script, a chart of five minutes", false, false, false, "5"},
                           Way{"made while the script runs, a chart of five minutes", true, false, false, "5"}})
        ok &= reads_no_more(way);
    for (const auto& pair : pairs) ok &= names_one(pair.one, pair.other, pair.same);
    return ok ? 0 : 1;
}
