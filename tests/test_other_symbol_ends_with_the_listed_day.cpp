#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A bar belongs to the chart bar in which it closes, even if it opens earlier" (docs/pages/mtf.md). A chart bar of a
// day or longer closes with the last of its dates that trades. The list of all trading days names that date, so
// behind its close the chart bar has no bar of another symbol: none of a day off that comes next, none in front of
// a next day that opens late, and none behind an early close. As recorded on TradingView, a chart bar that is
// cut short shows what ends at the cut. The other symbol trades around the clock here, in bars of an hour. It is the
// same whether the request is known before the run or made by the script while it runs, and in an array.
//
// The list joins days 2 and 3 to one, as where the 2nd is off and trades for the 3rd. The hours, the dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
// A time of a day in UTC, in hours. Day 0 is Monday, 6 January 2025.
constexpr Stamp at(int day, int hours) { return 1'736'121'600'000 + (day * 24 + hours) * hour; }

struct ChartBar {
    Stamp opens, closes;
};

struct Scene {
    const char* name;
    const char *type, *hours, *chart;
    std::vector<Stamp> rows;  // of an hour
    std::vector<ChartBar> bars;
    SessionDates days{};  // the list of all trading days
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
        Stamp opens, known, made, element;
    };
    std::vector<Read> reads;
    Stamp known = 0, element = 0;

    explicit Host(const Scene& scene) {
        set_syminfo_type(scene.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.hours);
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
        reads.push_back({bar.timestamp, known, dynamic_cast<Made&>(service.published(handle)).opened, element});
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
    Host host(scene);
    const bool taken = host.set_symbol_calendar(scene.days)
        && host.set_symbol_feed("TEST:B", "60", others.data(), closes.data(), static_cast<int>(others.size()));
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), "60", scene.chart);
    if (!taken || !host.last_error().empty() || host.reads.size() != scene.bars.size()) {
        std::cerr << "NOT COMPARED [" << scene.name << "]: expected " << scene.bars.size() << " chart bars, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto told = [](Stamp time) {
        const auto hours = (time - at(0, 0)) / hour;
        return "day " + std::to_string(hours / 24) + ", hour " + std::to_string(hours % 24);
    };
    for (std::size_t i = 0; i < scene.bars.size(); ++i) {
        const auto& bar = scene.bars[i];
        const auto& read = host.reads[i];
        const auto compare = [&](const char* what, Stamp got, Stamp expected) {
            if (got == expected) return;
            ok = false;
            std::cerr << "FAIL [" << scene.name << "] chart bar of " << told(bar.opens) << ", " << what
                      << ": expected " << told(expected) << ", got " << told(got) << '\n';
        };
        compare("its opening", read.opens, bar.opens);
        compare("the last hour", read.known, bar.closes - hour);
        compare("the last hour, requested during the run", read.made, bar.closes - hour);
        compare("the last element", read.element, bar.closes - hour);
    }
    return ok;
}
}  // namespace

int main() {
    // Days 1 and 11 are off, day 8 opens at 07:00, and day 10 closes at 13:00. The list goes on behind the rows.
    Scene days{"a chart of days", "futures", "0600-1800:23456", "1D", {}, {}};
    for (const int date : {0, 2, 3, 4, 7, 8, 9, 10, 14, 15, 16, 17, 18, 21, 22}) {
        const int opens = date == 8 ? 7 : 6, closes = date == 10 ? 13 : 18;
        if (date != 3) days.days.emplace_back(at(date, opens), at(date == 2 ? 3 : date, closes));
        if (date > 18) continue;
        for (int time = opens; time < closes; ++time) days.rows.push_back(at(date, time));
        if (date != 3) days.bars.push_back({at(date, opens), at(date == 2 ? 3 : date, closes)});
    }

    // The second week ends on Thursday, at 13:00.
    Scene weeks = days;
    weeks.name = "a chart of weeks";
    weeks.chart = "1W";
    weeks.bars = {{at(0, 6), at(4, 18)}, {at(7, 6), at(10, 13)}, {at(14, 6), at(18, 18)}};

    // Every date trades from midnight to midnight, but day 3 opens at 05:00. Of the dates of a year the odd ones
    // open a pair, and day 1 is the seventh of January.
    Scene pairs{"a chart of two days", "crypto", "24x7", "2D", {}, {}};
    for (int date = 1; date < 12; ++date) {
        const int opens = date == 3 ? 5 : 0;
        pairs.days.emplace_back(at(date, opens), at(date + 1, 0));
        if (date > 6) continue;
        for (int time = opens; time < 24; ++time) pairs.rows.push_back(at(date, time));
        if (date % 2) pairs.bars.push_back({at(date, opens), at(date + 2, 0)});
    }

    bool ok = check(days);
    ok &= check(weeks);
    ok &= check(pairs);
    return ok ? 0 : 1;
}
