// SPDX-License-Identifier: Apache-2.0
// What one save of a live run costs. A run is saved behind every bar, but a save is left out
// until a hundred times the length of the last one has passed. So however long the history is,
// all saves together take about one hundredth of the time.
//
// usage: test_native_live_saved_run_cost [BARS ...]   measures with a history of so many bars, 1000
#include "../runner/report.hpp"
#include "../runner/saved_run.hpp"
#include "../src/live_report.hpp"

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
#include <memory>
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

void measure(int history) {
    constexpr int kSaves = 5;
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
    // The ratios are no part of a save, and here they are worked out at the start only.
    pineforge::LiveReportAccumulator reader(1'000'000);
    const LiveState run{&engine, "library", "settings", number, cursor, order_events, &reader};
    ReportDeltas report(true, false, "UTC", ".");
    report.begin([&](const pineforge::report::LiveReportVisitor& visitor) {
        return reader.visit_update(engine, 0, visitor);
    }, run.settings, number);
    const ReportPayloadSource whole_report = [&](ReportByteSink& sink) { report.write_full(sink); };

    SavedRun saved(path);
    std::vector<std::pair<Clock::time_point, Clock::time_point>> saves;
    for (int input = 1; saves.size() <= kSaves; ++input) {
        require(input < 50'000, "the saves stopped coming");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const auto next = bar(history + input - 1);
        require(strategy_stream_push_bar(strategy.get(), &next) == 0, "a bar was not taken");
        report.update(reader.update(engine, static_cast<std::uint64_t>(input)), run.settings,
                      static_cast<std::uint64_t>(input), number());
        const auto before = file_number(path);
        const auto begin = Clock::now();
        saved.behind_input(run, static_cast<std::uint64_t>(input), whole_report);
        const auto end = Clock::now();
        if (file_number(path) != before) saves.emplace_back(begin, end);
    }

    double cost = 0;
    for (int index = 0; index < kSaves; ++index) cost += milliseconds(saves[index].second - saves[index].first);
    const double time = milliseconds(saves.back().first - saves.front().first);
    std::cout << history << " bars of history: one save writes " << std::filesystem::file_size(path)
              << " bytes in " << cost / kSaves << " ms, and there was one every " << time / kSaves << " ms\n"
              << std::flush;
    std::filesystem::remove(path);
    // Twice as much as is meant, for a machine that has other work, too.
    require(cost <= time / 50, "the saves took more than one fiftieth of the time");
}

} // namespace

int main(int count, char** arguments) {
    try {
        ::setenv("TEST_ORDERS", "market", 1);
        if (count < 2) measure(1000);
        for (int index = 1; index < count; ++index) measure(std::atoi(arguments[index]));
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    std::cout << "PASS\n";
}
