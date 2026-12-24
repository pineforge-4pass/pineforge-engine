#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "Hours with a night in front of the day, such as `1900-0745,0830-1320:23456`, put the night of a Monday on Friday's
// evening. If the market trades it on Sunday's evening instead, the bars show it" (docs/pages/timeframes.md). That
// night ends at 07:45 as on any other date. So the chart bar of two hours that opens at 07:00 ends there:
// `time_close` says so, and a request of another symbol without lookahead shows the last bar that has closed by then,
// whether it is known before the run or made by the script while it runs, and so does an array. It is the same at
// 13:20 on a Saturday that trades by day.
//
// A live run takes no row of such a night, so this is over history alone. The other symbol trades around the clock,
// in bars of an hour. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute;
// A time of a day in UTC, in minutes. Day 0 is Monday, 6 January 2025.
constexpr Stamp at(int day, int minutes) { return 1'736'121'600'000 + day * 24 * hour + minutes * minute; }

struct ChartBar {
    Stamp opens, closes;
};

struct Scene {
    const char* name;
    std::vector<Stamp> rows;  // of a quarter of an hour
    std::vector<ChartBar> bars;
    // A part of a date: its rows, and the chart bars of two hours, which count from its opening.
    void trade(Stamp opens, Stamp closes) {
        for (Stamp time = opens; time < closes; time += 15 * minute) rows.push_back(time);
        for (Stamp time = opens; time < closes; time += 2 * hour)
            bars.push_back({time, closes - time < 2 * hour ? closes : time + 2 * hour});
    }
};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Stamp opened = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) opened = bar.timestamp; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    struct Read {
        Stamp opens, closes, known, made, element;
    };
    std::vector<Read> reads;
    Stamp known = 0, element = 0;

    Host() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("1900-0745,0830-1320:23456");
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), std::string("60"), input_tf_, false, false, false);
        register_security_lower_tf_eval(1, std::string("TEST:B"), std::string("60"), input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) (id == 0 ? known : element) = bar.timestamp;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "60", service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string("TEST:B"), std::string("60"), false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        reads.push_back({bar.timestamp, time_close(), known, dynamic_cast<Made&>(service.published(handle)).opened,
                         element});
    }
};

bool check(const Scene& scene) {
    std::vector<Bar> rows, others;
    std::vector<Stamp> closes;
    for (const Stamp row : scene.rows) rows.push_back({1, 1, 1, 1, 1, row});
    for (Stamp time = at(-7, 0); time < scene.rows.back() + 48 * hour; time += hour) {
        others.push_back({1, 1, 1, 1, 1, time});
        closes.push_back(time + hour);
    }
    Host host;
    const bool taken =
        host.set_symbol_feed("TEST:B", "60", others.data(), closes.data(), static_cast<int>(others.size()));
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), "15", "120");
    if (!taken || !host.last_error().empty() || host.reads.size() != scene.bars.size()) {
        std::cerr << "NOT COMPARED [" << scene.name << "]: expected " << scene.bars.size() << " chart bars, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto told = [](Stamp time) { return std::to_string((time - at(0, 0)) / minute); };
    for (std::size_t i = 0; i < scene.bars.size(); ++i) {
        const auto& bar = scene.bars[i];
        const auto& read = host.reads[i];
        const Stamp last = bar.closes / hour * hour - hour;  // the last whole hour that has ended by then
        const auto compare = [&](const char* what, Stamp got, Stamp expected) {
            if (got == expected) return;
            ok = false;
            std::cerr << "FAIL [" << scene.name << "] chart bar of minute " << told(bar.opens) << ", " << what
                      << ": expected minute " << told(expected) << ", got " << told(got) << '\n';
        };
        compare("its opening", read.opens, bar.opens);
        compare("time_close", read.closes, bar.closes);
        compare("the last hour", read.known, last);
        compare("the last hour, requested during the run", read.made, last);
        compare("the last element", read.element, last);
    }
    return ok;
}
}  // namespace

int main() {
    // From 19:00 on the evening before each date to 07:45, and from 08:30 to 13:20. The chart bars count from 19:00,
    // so one opens at 07:00, and from 08:30 on again.
    Scene sunday{"a Monday that opens on Sunday's evening", {}, {}};
    for (const int date : {0, 1, 2, 3, 4, 7, 8}) {
        sunday.trade(at(date - 1, 1140), at(date, 465));
        sunday.trade(at(date, 510), at(date, 800));
    }

    // Day 5 is the Saturday. It opens at 08:30, and its last chart bar at 12:30.
    Scene saturday{"a Saturday that trades by day", {}, {}};
    for (const int date : {0, 1, 2, 3, 4, 5, 7, 8}) {
        if (date != 5) saturday.trade(at(date - 1, 1140), at(date, 465));
        saturday.trade(at(date, 510), at(date, 800));
    }

    bool ok = check(sunday);
    ok &= check(saturday);
    return ok ? 0 : 1;
}
