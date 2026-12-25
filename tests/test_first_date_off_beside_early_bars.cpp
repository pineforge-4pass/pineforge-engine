#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// On a chart with early and late bars a requested bar of a week or of several days holds the regular
// hours alone. "With lookahead on, the new day shows from the first chart bar that opens at 09:30 or
// later" (docs/pages/mtf.md), and a longer bar shows with its first day. The run can count a date there
// on which nothing trades: a day off with which a week or five days begin, if it is missing among the
// days off that the run is told. Then the bar shows from the regular opening of the next date on, not
// with that date's early bars. The list of all trading days leaves such a date out, also where it begins
// inside the year, and there the bar begins with that next date itself. That
// holds for the run's first such bar and for a later one, in a request that is written in the script
// and in one that is made while it runs. The data begin on a Friday, inside a week and inside five
// days. Such a bar "that began before your data reads `na`" (docs/pages/upgrading-2.0.md). The k-th row
// trades at k. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
// An hour of a day, in UTC. Day 0 is Monday, 6 January 2025.
constexpr Stamp at(int day, int clock) { return 1'736'121'600'000 + (day * 24 + clock) * hour; }
constexpr int first_early = 4, regular_open = 9, regular_close = 16, late_close = 20;

// The first and the last row of a bar.
std::string rows_of(double first, double last) {
    return std::to_string(static_cast<int>(first)) + '-' + std::to_string(static_cast<int>(last));
}

struct Scene {
    const char* timeframe;
    std::vector<int> days;         // on which the market trades
    int told_off;                  // the day off that the run is told of. 0: it has the list of all trading days
    int (*requested_bar)(int day);  // its number
};
int week(int day) { return day / 7; }
// The dates of 2025 before day 0 are Wednesday, Thursday and Friday.
int five_days(int day) { return (3 + day - day / 7 * 2) / 5; }
// A run that is told that day 9 is off doesn't count it.
int five_told_days(int day) { return (3 + day - day / 7 * 2 - (day > 9)) / 5; }
// The list leaves days 9 and 16 out.
int five_listed_days(int day) { return (3 + day - day / 7 * 2 - (day > 9) - (day > 16)) / 5; }

// What generated code builds for a request that is made while the script runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::string shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { shown = rows_of(bar.open, bar.close); }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

constexpr const char* ways[]{"written in the script", "made while it runs"};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<std::string, 2>> reads;  // by chart bar

    explicit Script(const char* timeframe) : timeframe_(timeframe) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0400-2000");
        runtime_contexts().enable_history();
    }

private:
    const std::string timeframe_;
    std::string written_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe_, input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { written_ = rows_of(bar.open, bar.close); }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, timeframe_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe_, true, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        reads.push_back({written_, dynamic_cast<Made&>(service.published(handle)).shown});
    }
};

// Each row is a chart bar of an hour. The first one that shows a new requested bar opens at `shows_from`.
bool check(const Scene& scene, const std::string& regular_hours, int shows_from, bool live) {
    std::vector<Bar> rows;
    std::map<int, std::pair<int, int>> held;  // by requested bar: its first and its last row
    for (const int day : scene.days)
        for (int clock = first_early; clock < late_close; ++clock) {
            const int number = static_cast<int>(rows.size()) + 1;
            const double k = number;
            rows.push_back({k, k, k, k, 1, at(day, clock)});
            if (clock < regular_open || clock >= regular_close) continue;
            held.try_emplace(scene.requested_bar(day), number, number).first->second.second = number;
        }
    std::vector<std::string> want;
    std::string shown;
    const int first_bar = scene.requested_bar(scene.days.front());
    int last_bar = first_bar;
    for (const int day : scene.days) {
        const int bar = scene.requested_bar(day);
        // Behind its first day the bar goes on with each chart bar that trades in the regular hours.
        const int from = bar != last_bar ? shows_from : regular_open;
        for (int clock = first_early; clock < late_close; ++clock) {
            const int number = static_cast<int>(want.size()) + 1;
            // A live run shows the requested bar as far as it has come.
            if (bar != first_bar && clock >= from && clock < regular_close)
                shown = rows_of(held.at(bar).first, live ? number : held.at(bar).second);
            want.push_back(shown);
        }
        last_bar = bar;
    }

    Script script(scene.timeframe);
    bool taken = script.set_syminfo_string("session_kind", "extended")
        && script.set_syminfo_string("extended_hours", "0400-2000")
        && script.set_syminfo_string("regular_hours", regular_hours);
    if (scene.told_off) {
        taken = taken && script.add_session_holiday(scene.told_off);
    } else {
        SessionDates list;
        for (const int day : scene.days) list.emplace_back(at(day, first_early), at(day, late_close));
        for (const int day : {21, 22, 23}) list.emplace_back(at(day, first_early), at(day, late_close));
        taken = taken && script.set_symbol_calendar(list);
    }
    if (taken && !live) script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (taken && live) {
        // It begins with two rows. Each of the others comes as one trade and ends by the clock.
        std::size_t k = 2;
        taken = script.stream_begin(rows.data(), static_cast<int>(k), "60", "60");
        for (; taken && k < rows.size(); ++k)
            taken = script.stream_push_tick({rows[k].timestamp, k, rows[k].close, 1})
                && script.stream_advance_time(rows[k].timestamp + hour);
        taken = taken && script.stream_end();
    }
    const auto name = std::string(scene.timeframe) + " beside " + regular_hours
        + (scene.told_off ? "" : ", by the list") + (live ? ", live" : ", over history");
    if (!taken || !script.last_error().empty() || script.reads.size() != want.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << want.size() << " chart bars, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < want.size(); ++bar)
        for (std::size_t i = 0; i < std::size(ways); ++i) {
            const auto& got = script.reads[bar][i];
            if (got == want[bar]) continue;
            const auto hours = (rows[bar].timestamp - at(0, 0)) / hour;
            std::cerr << "FAIL " << name << ", " << ways[i] << ", day " << hours / 24 << " at " << hours % 24
                      << ":00: expected '" << want[bar] << "', got '" << got << "'\n";
            ok = false;
        }
    return ok;
}
}  // namespace

int main() {
    const Scene scenes[]{
        // Three Mondays are off, and the run is told of the second one, 20 January.
        {"W", {4, 8, 9, 10, 11, 15, 16, 17, 18, 22, 23, 24, 25}, 20250120, week},
        // Days 9 and 16 are off, and each of them would begin five days. The run is told of a later day off alone.
        {"5D", {4, 7, 8, 10, 11, 14, 15, 17, 18}, 20250127, five_days},
        // The same days by the list of all trading days, which begins inside the year.
        // expectation corrected: "54-108" -> "54-124" from day 10 at 9:00 on, because the five days that begin
        // there go on to day 17 and not to day 15: bars of several days count with the usual hours "up to the
        // first listed day" (docs/pages/timeframes.md), and by the list from there on.
        {"5D", {4, 7, 8, 10, 11, 14, 15, 17, 18}, 0, five_listed_days},
    };
    bool ok = true;
    for (const auto& scene : scenes)
        for (const bool live : {false, true}) {
            ok &= check(scene, "0900-1600", regular_open, live);
            // These hours open inside the chart bar of 09:00. It counts, and the next one shows them.
            ok &= check(scene, "0930-1600", regular_open + 1, live);
        }
    // So it does in a run that is told of each day off: the third Monday, and day 9.
    const Scene told[]{
        {"W", {4, 7, 8, 9, 10, 11, 15, 16, 17, 18, 21, 22, 23, 24, 25}, 20250120, week},
        {"5D", {4, 7, 8, 10, 11, 14, 15, 16, 17, 18}, 20250115, five_told_days},
    };
    for (const auto& scene : told)
        for (const bool live : {false, true}) ok &= check(scene, "0930-1600", regular_open + 1, live);
    return ok ? 0 : 1;
}
