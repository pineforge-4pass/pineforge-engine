// SPDX-License-Identifier: Apache-2.0
// What the saves of a live run cost, in time and in bytes. A run is saved behind a bar, but a save
// is left out until a hundred times the length of the last one has passed. So however long the
// history is, all saves together take about one hundredth of the time. And it is left out until a
// start would need ten times as long for the inputs since the last one: with a bar a minute that
// decides, and a long run doesn't write its whole state every minute. By default the four ratios
// of the report are worked out behind every input, over the whole curve. A start reads them from
// the ledger, so a run that works them out once is saved as often.
//
// usage: test_native_live_saved_run_cost [BARS ...]   measures with a history of so many bars, 10000,
// or 1000 with the checkers for addresses: a save takes far longer there, and the test waits a few
// hundred times as long as its saves take.
#include "../runner/report.hpp"
#include "../runner/saved_run.hpp"
#include "../src/live_report.hpp"
#include "saved_places.hpp"

#include <pineforge/engine.hpp>
#include <pineforge/pineforge.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace pineforge::live;
using Clock = std::chrono::steady_clock;

double milliseconds(Clock::duration time) { return std::chrono::duration<double, std::milli>(time).count(); }

void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

// A price that crosses its average about every fifth bar, so that the run trades.
pf_bar_t bar(int index) {
    const auto price = [](int at) { return std::round(10000 + 500 * std::sin(at * 0.6)) / 100; };
    const double open = price(index), close = price(index + 1);
    return {open, std::max(open, close) + 0.1, std::min(open, close) - 0.1, close, 5,
            1'736'121'600'000 + index * std::int64_t{3'600'000}};
}

// A file that takes the place of another one has another number.
ino_t file_number(const std::string& path) {
    struct stat status {};
    return ::stat(path.c_str(), &status) == 0 ? status.st_ino : 0;
}

// The ratios are worked out behind every `ratio_interval` inputs. Gives how much time for a bar
// made the run save itself, in milliseconds.
double measure(int history, int ratio_interval) {
    constexpr int kSaves = 3;
    const std::string path = "test_native_live_saved_run_cost.state";
    std::filesystem::remove(path);
    std::vector<pf_bar_t> bars;
    for (int index = 0; index < history; ++index) bars.push_back(bar(index));

    const std::unique_ptr<void, decltype(&strategy_free)> strategy(strategy_create(nullptr), &strategy_free);
    require(strategy_stream_begin(strategy.get(), bars.data(), history, "60", "60") == 0, "the run did not begin");
    auto& engine = *static_cast<pineforge::BacktestEngine*>(strategy.get());
    const auto number = [&] { return strategy_stream_state_hash(strategy.get()); };
    Cursor cursor;
    OrderEventTracker order_events;
    pineforge::LiveReportAccumulator reader(ratio_interval);
    const LiveState run{&engine, "library", "settings", number, cursor, order_events, &reader};
    ReportDeltas report(true, false, "UTC", ".");
    report.begin([&](const pineforge::report::LiveReportVisitor& visitor) {
        return reader.visit_update(engine, 0, visitor);
    }, run.settings, number);
    const ReportPayloadSource whole_report = [&](ReportByteSink& sink) { report.write_full(sink); };

    SavedRun saved(path);
    std::vector<std::pair<Clock::time_point, Clock::time_point>> saves;
    int input = 0;
    // Takes one more bar and says whether that saved the run. `told`: how long the run is told
    // that the script took for it, if not the real time.
    const auto take = [&](std::optional<Clock::duration> told = {}) {
        require(input < 200'000, "the saves stopped coming");
        const auto begun = Clock::now();
        const auto next = bar(history + input++);
        require(strategy_stream_push_bar(strategy.get(), &next) == 0, "a bar was not taken");
        const auto calculation = told.value_or(Clock::now() - begun);
        report.update(reader.update(engine, static_cast<std::uint64_t>(input)), run.settings,
                      static_cast<std::uint64_t>(input), number());
        const auto before = file_number(path);
        const auto begin = Clock::now();
        saved.behind_input(run, static_cast<std::uint64_t>(input), whole_report, calculation);
        const auto end = Clock::now();
        if (file_number(path) == before) return false;
        saves.emplace_back(begin, end);
        return true;
    };
    while (saves.size() <= kSaves) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        take();
    }

    double cost = 0;
    for (int index = 0; index < kSaves; ++index) cost += milliseconds(saves[index].second - saves[index].first);
    const double time = milliseconds(saves.back().first - saves.front().first);
    std::cout << history << " bars of history, the ratios " << (ratio_interval == 1 ? "at every input" : "once")
              << ": one save writes " << std::filesystem::file_size(path) << " bytes in " << cost / kSaves
              << " ms, and there was one every " << time / kSaves << " ms\n" << std::flush;
    // Twice as much as is meant, for a machine that has other work, too.
    require(cost <= time / 50, "the saves took more than one fiftieth of the time");

    // Long enough behind the last save only the bars since then decide.
    const auto wait = [&] { std::this_thread::sleep_for(150 * (saves.back().second - saves.back().first)); };
    wait();
    require(take(std::chrono::hours(1)), "a long calculation was not saved");
    // A start has half a millisecond of work with every bar, also where the script took no time
    // for it. So twenty bars come for each millisecond of the last save, and half of them are
    // enough here.
    const double last = milliseconds(saves.back().second - saves.back().first);
    wait();
    const int idle = input;
    while (!take(Clock::duration{})) require(input - idle < 100'000, "bars that took no time never saved the run");
    require(input - idle >= 10 * last, "the run was saved long before a start would need ten times as long as a save");
    // With a bar a minute it is always so long.
    constexpr int kRounds = 2;
    const int first = input;
    double counted = std::numeric_limits<double>::infinity();
    for (int round = 0; round < kRounds; ++round) {
        const double last_save = milliseconds(saves.back().second - saves.back().first);
        const int from = input;
        wait();
        while (!take()) {}
        // Other work on the machine can make a bar take longer, never shorter.
        counted = std::min(counted, 10 * last_save / (input - from));
    }
    const double bars_between = double(input - first) / kRounds;
    const double at_every_bar = 1440 * double(std::filesystem::file_size(path)) / 1e6;
    std::cout << "with a bar a minute there is a save every " << bars_between << " bars, which writes "
              << at_every_bar / bars_between << " MB a day; at every bar it would be " << at_every_bar << " MB\n"
              << std::flush;
    std::filesystem::remove(path);
    require(bars_between >= 2, "a run of one-minute bars writes its whole state nearly every minute");
    return counted;
}

void compare(int history) {
    const double by_default = measure(history, 1), once = measure(history, 1'000'000);
    std::cout << "a bar counts as " << by_default << " ms by default, and as " << once
              << " ms where the ratios are worked out once\n" << std::flush;
    require(by_default < 2 * once && once < 2 * by_default, "the ratios decide how often a run is saved");
}

} // namespace

int main(int count, char** arguments) {
    try {
        ::setenv("TEST_ORDERS", "market", 1);
        if (count < 2) compare(saved_test::kThin > 1 ? 1'000 : 10'000);
        for (int index = 1; index < count; ++index) compare(std::atoi(arguments[index]));
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    std::cout << "PASS\n";
}
