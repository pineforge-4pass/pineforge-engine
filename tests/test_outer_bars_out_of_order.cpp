#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Inside a requested bar "a lower-timeframe array holds the bars of the outer bar" (docs/pages/mtf.md). So an array in
// the timeframe of the run's rows has every row of that bar there, and no row is in two of them. That goes for outer
// bars that come out of order, too, and there the run stopped:
//
// - The trading of a day off that the run is told of counts for the next date that the hours name. So the next week
//   opens with a Friday off, and so does Monday's day. A Saturday that trades behind it has the week before or a day
//   of its own, and the later bar goes on behind the Saturday.
// - An evening that trades alone is one bar of 1440 minutes, and the next morning opens within that length.
// - With lookahead a chart bar shows its first requested bar, and the rows behind that wait for the next chart bar.
//   They came once more with the one after it, where a date opens inside the last chart bar of the date before.
//
// The hours, the days off and the prices are made up. The k-th row of a run trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// A minute of a date, in UTC. Date 0 is Monday, 6 January 2025.
constexpr Stamp at(int date, int minutes) { return 1'736'121'600'000 + (date * Stamp{1440} + minutes) * 60'000; }

struct Scene {
    const char *name, *type, *hours;
    const char *timeframe, *outer;  // of the rows and the array, and of the request around it
    bool ahead;                     // whether that one has lookahead
    std::vector<const char*> charts;
    std::vector<Bar> rows{};
    SessionDates days{};            // the list of all trading days, or none
    int day_off = 0;                // a date that the run is told to be off, or 0
    std::vector<std::pair<int, const char*>> own_hours{};  // dates with hours of their own
    bool goes_back = false;         // whether an outer bar made during the run opens ahead of the one in front of it
};

// The rows of a date, each `length` minutes long.
void trade(std::vector<Bar>& rows, int date, int from, int until, int length) {
    for (int minute = from; minute < until; minute += length) {
        const auto k = static_cast<double>(rows.size() + 1);
        rows.push_back({k, k, k, k, 1, at(date, minute)});
    }
}

// What generated code builds for the array.
struct Array final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::vector<int> rows;

    explicit Array(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) rows.push_back(static_cast<int>(bar.close));
        }, [&] { rows.clear(); });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    struct Given {
        int first, last;  // the rows of an outer bar that is over
        Stamp time;
        std::vector<int> held;  // those of the array inside of it
    };
    std::vector<Given> given;

    Host(const Scene& played, bool made) : scene(played), during(made) {
        set_syminfo_type(scene.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.hours);
        runtime_contexts().enable_history();
    }

    void ask(const Bar& outer, bool complete) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({2, scene.timeframe, service.active_context()}, [&] {
            return std::make_unique<Array>(make_runtime_security_cursor(scene.timeframe, false, false, true));
        });
        service.advance(handle, runtime_security_frontier());
        if (complete)
            given.push_back({static_cast<int>(outer.open), static_cast<int>(outer.close), outer.timestamp,
                             dynamic_cast<Array&>(service.published(handle)).rows});
    }

private:
    const Scene& scene;
    const bool during;  // whether the outer request is made while the script runs, too

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!during) register_security_eval(0, scene.outer, input_tf_, scene.ahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { ask(bar, complete); }
    void on_source_bar(const Bar&) override { if (during) make(); }
    void make();
};

struct Outer final : RuntimeContextEvaluator {
    Host& host;
    source::PineRuntimeSecurityCursor cursor;

    Outer(Host& script, source::PineRuntimeSecurityCursor made) : host(script), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            const source::PineRuntimeSecurityScope body(host, cursor);
            host.ask(bar, complete);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void Host::make() {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({1, scene.outer, service.active_context()}, [&] {
        return std::make_unique<Outer>(*this, make_runtime_security_cursor(scene.outer, scene.ahead, false, false));
    });
    service.advance(handle, runtime_security_frontier());
}

std::string text(const std::vector<int>& rows) {
    std::string all;
    for (const int row : rows) all += (all.empty() ? "" : " ") + std::to_string(row);
    return all.empty() ? "none" : all;
}

// What is wrong with the outer bars of a run, or nothing. `goes_back`: one has to open ahead of the bar in front of it.
std::string wrong(const std::vector<Host::Given>& given, bool goes_back) {
    int newest = 0;
    Stamp opened = 0;
    bool back = false;
    for (const auto& bar : given) {
        std::vector<int> all;
        for (int row = bar.first; row <= bar.last; ++row) all.push_back(row);
        const auto name = "the outer bar of the rows " + std::to_string(bar.first) + " to " + std::to_string(bar.last);
        if (bar.first <= newest)
            return "expected each row in one outer bar alone, got " + name + " behind row " + std::to_string(newest);
        if (bar.held != all) return "expected all rows of " + name + ", got " + text(bar.held);
        back = back || bar.time < opened;
        opened = bar.time;
        newest = bar.last;
    }
    if (given.size() < 4) return "expected four outer bars at least, got " + std::to_string(given.size());
    return back || !goes_back ? "" : "expected an outer bar that opens ahead of the one in front of it, got none";
}

bool check(const Scene& scene) {
    bool ok = true;
    for (const char* const chart : scene.charts)
        for (const bool during : {false, true}) {
            Host host(scene, during);
            bool taken = scene.days.empty() || host.set_symbol_calendar(scene.days);
            taken = taken && (!scene.day_off || host.add_session_holiday(scene.day_off));
            for (const auto& [date, hours] : scene.own_hours) taken = taken && host.add_session_correction(date, hours);
            if (taken) host.run(scene.rows.data(), static_cast<int>(scene.rows.size()), scene.timeframe, chart);
            const auto said = !taken ? "expected the run's days to be taken, got a refusal"
                : !host.last_error().empty() ? "expected a run up to its end, got '" + host.last_error() + '\''
                : wrong(host.given, scene.goes_back && during);
            if (said.empty()) continue;
            ok = false;
            std::cerr << "FAIL [" << scene.name << ", on a chart of \"" << chart << "\", "
                      << (during ? "made during the run" : "written in the script") << "] " << said << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    // Friday, the 10th of January, is off, and it trades as well as the Saturday.
    Scene weeks{"weeks around a Friday off and a Saturday", "futures", "1700-1700", "240", "W", false, {"240", "480"}};
    Scene days{"days around a Friday off and a Saturday", "futures", "1800-1700", "240", "D", true, {"240"}};
    for (Scene* const scene : {&weeks, &days}) {
        for (const int date : {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 14, 15})
            trade(scene->rows, date, scene == &weeks ? -420 : -360, 1020, 240);
        scene->day_off = 20250110;
        scene->goes_back = true;
    }

    // Wednesday trades from 15:00 to 17:00 alone.
    Scene evening{"1440 minutes around an evening alone", "stock", "0900-1130,1230-1500:23456", "30", "1440", false,
                  {"1W"}};
    for (const int date : {0, 1, 2, 3, 4, 7, 8}) {
        const bool alone = date == 2;
        if (!alone) trade(evening.rows, date, 540, 690, 30);
        trade(evening.rows, date, alone ? 900 : 750, alone ? 1020 : 900, 30);
        evening.days.emplace_back(at(date, alone ? 900 : 540), at(date, alone ? 1020 : 900));
    }

    // Wednesday closes two hours early, by hours of its own. The list alone opens Thursday an hour early, at 17:00. The
    // last chart bar that opens on Wednesday lasts from 14:00 to 18:00.
    Scene early{"30 minutes with lookahead beside an early opening", "futures", "1800-1700", "15", "30", true, {"240"}};
    for (const int date : {0, 1, 2, 3, 4, 7, 8}) {
        const int opens = date == 3 ? -420 : -360, closes = date == 2 ? 900 : 1020;
        trade(early.rows, date, opens, closes, 15);
        early.days.emplace_back(at(date, opens), at(date, closes));
    }
    early.own_hours = {{20250108, "1800-1500"}};

    bool ok = true;
    for (const Scene* const scene : {&weeks, &days, &evening, &early}) ok = check(*scene) && ok;
    return ok ? 0 : 1;
}
