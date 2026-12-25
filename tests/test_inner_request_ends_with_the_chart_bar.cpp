#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "Without lookahead the inner request then ends with the chart bar that shows the outer one" (docs/pages/mtf.md).
// The rows say when an outer bar is over: with the last one ahead of a row of a later bar. So Thursday's last chart
// bar shows a week whose Friday is off, and the last one of a day that closes early shows that day, whether somebody
// has told the run of it or not. Where nobody has, the hours still name a later end. An inner request of another
// symbol went on up to that one, and Thursday's last chart bar had a price of Friday, a day ahead.
//
// A plain request of the other symbol shows on that chart bar what the inner one has to show. The other symbol
// trades around the clock, in bars of an hour. The dates, the hours and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
// A time of a day in UTC, in hours. Day 0 is Monday, 6 January 2025.
constexpr Stamp at(int day, int hours) { return 1'736'121'600'000 + (day * 24 + hours) * hour; }
constexpr int off = 4, early = 2;  // Friday doesn't trade, and Wednesday closes at 14:00
constexpr int dates[]{0, 1, 2, 3, 7, 8};
constexpr int closes(int date) { return date == early ? 14 : 16; }

const std::string other_symbol = "TEST:B";

enum class Told { by_dates, by_list, by_nobody };
constexpr const char* told_names[]{"told by their dates", "told by the list", "told by nobody"};

struct Scene {
    std::string outer;
    const char *input, *chart;
    Told told;
    bool made;  // whether the outer request is made while the script runs, too
};

struct Read {
    Stamp plain = 0;
    std::vector<Stamp> value, array;  // the openings of the hours that the inner requests show
};

struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::vector<Stamp> opened;

    explicit Inner(source::PineRuntimeSecurityCursor its) : cursor(std::move(its)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (!complete) return;
            if (!cursor.lower_array) opened.clear();
            opened.push_back(bar.timestamp);
        }, [&] { if (cursor.lower_array) opened.clear(); });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    const Scene& scene;
    Read now;
    std::vector<Read> reads;  // by chart bar

    explicit Script(const Scene& played) : scene(played) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1600:23456");
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }
    // The expression of the outer request.
    void ask() {
        now.value = shown(false);
        now.array = shown(true);
    }

private:
    enum Request { outer_bar, plain };

    std::vector<Stamp> shown(bool array) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({array ? 11u : 10u, "60", service.active_context()}, [&] {
            return std::make_unique<Inner>(
                make_runtime_security_cursor(other_symbol, std::string("60"), false, false, array));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Inner&>(service.published(handle)).opened;
    }
    void make();
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!scene.made) register_security_eval(outer_bar, scene.outer, input_tf_, false, false);
        register_security_eval(plain, other_symbol, std::string("60"), input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (id == plain) now.plain = bar.timestamp;
        else ask();
    }
    void on_source_bar(const Bar&) override {
        if (scene.made) make();
        reads.push_back(now);
    }
};

struct Outer final : RuntimeContextEvaluator {
    Script& script;
    source::PineRuntimeSecurityCursor cursor;

    Outer(Script& owner, source::PineRuntimeSecurityCursor its) : script(owner), cursor(std::move(its)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar&, bool complete) {
            const source::PineRuntimeSecurityScope body(script, cursor);
            if (complete) script.ask();
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void Script::make() {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({1, scene.outer, service.active_context()}, [&] {
        return std::make_unique<Outer>(*this, make_runtime_security_cursor(scene.outer, false, false, false));
    });
    service.advance(handle, runtime_security_frontier());
}

struct ChartBar {
    Stamp opens, closes;
    int outer;  // the number of the outer bar that holds it
};

bool check(const Scene& scene) {
    const bool days = std::string(scene.input) == "1D", of_days = std::string(scene.chart) == "1D";
    std::vector<Bar> rows, others;
    std::vector<Stamp> ends;
    std::vector<ChartBar> bars;
    for (const int date : dates) {
        for (int time = 9; time < closes(date); ++time) {
            const int number = scene.outer == "1W" ? date / 7 : scene.outer == "1D" ? date : 2 * date + (time > 12);
            if (!days || time == 9) rows.push_back({1, 1, 1, 1, 1, at(date, time)});
            if (!of_days) bars.push_back({at(date, time), at(date, time + 1), number});
            else if (time == 9) bars.push_back({at(date, time), at(date, closes(date)), number});
        }
    }
    for (Stamp time = at(-7, 0); time < at(12, 0); time += hour) {
        others.push_back({1, 1, 1, 1, 1, time});
        ends.push_back(time + hour);
    }

    Script script(scene);
    bool taken = script.set_symbol_feed(other_symbol, "60", others.data(), ends.data(),
                                        static_cast<int>(others.size()));
    if (scene.told == Told::by_dates) {
        taken = taken && script.add_session_holiday(20250106 + off)
            && script.add_session_correction(20250106 + early, "0900-1400");
    } else if (scene.told == Told::by_list) {
        SessionDates listed;  // it goes on behind the rows
        for (int date = 0; date < 19; ++date)
            if (date % 7 < 5 && date != off) listed.emplace_back(at(date, 9), at(date, closes(date)));
        taken = taken && script.set_symbol_calendar(listed);
    }
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), scene.input, scene.chart);
    const std::string name = "[\"" + scene.outer + "\" on a chart of " + scene.chart + " from " + scene.input
        + ", days " + told_names[static_cast<int>(scene.told)] + (scene.made ? ", made during the run]" : "]");
    if (!taken || !script.last_error().empty() || script.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " chart bars, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    std::vector<Stamp> hours;  // those of the last outer bar that is over
    for (std::size_t i = 0; i + 1 < bars.size(); ++i) {  // nothing ends the outer bar with which the data end
        const auto& read = script.reads[i];
        const auto fail = [&](const char* what, Stamp expected, Stamp got) {
            ok = false;
            const auto told = [](Stamp time) {
                const auto count = (time - at(-7, 0)) / hour;
                return "day " + std::to_string(count / 24 - 7) + ", hour " + std::to_string(count % 24);
            };
            std::cerr << "FAIL " << name << " chart bar of " << told(bars[i].opens) << ", " << what << ": expected "
                      << told(expected) << ", got " << told(got) << '\n';
        };
        if (bars[i].outer != bars[i + 1].outer) {
            auto first = i;
            while (first > 0 && bars[first - 1].outer == bars[i].outer) --first;
            hours.clear();
            for (Stamp time = bars[first].opens; time < bars[i].closes; time += hour) hours.push_back(time);
            if (read.plain != hours.back()) fail("the plain request", hours.back(), read.plain);
        }
        if (hours.empty()) continue;
        if (read.value.empty() || read.value.back() != hours.back())
            fail("the last hour", hours.back(), read.value.empty() ? at(-7, 0) : read.value.back());
        if (read.array != hours)
            fail("the last element", hours.back(), read.array.empty() ? at(-7, 0) : read.array.back());
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto told : {Told::by_dates, Told::by_list, Told::by_nobody})
        for (const bool made : {false, true}) {
            for (const char* const outer : {"1W", "1D", "240"}) ok &= check({outer, "60", "60", told, made});
            for (const char* const input : {"60", "1D"}) ok &= check({"1W", input, "1D", told, made});
        }
    return ok ? 0 : 1;
}
