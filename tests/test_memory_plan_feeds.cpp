// SPDX-License-Identifier: Apache-2.0
// feed_bytes is what the installed feeds of other symbols hold on the heap:
// never less, and at most one percent more.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/memory_plan.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace heap = global_allocation;

constexpr int kRows = 2000;

struct Host final : source::PineStrategyHost {
    void on_source_bar(const Bar&) override {}
};

struct Feed {
    std::vector<pf_bar_t> bars;
    std::vector<std::int64_t> closes;
    std::vector<double> values;
    Feed() {
        for (int i = 0; i < kRows; ++i) {
            const std::int64_t open = 1704067200000LL + i * 60000LL;
            bars.push_back({100, 101, 99, 100, 1, open});
            closes.push_back(open + 60000);
            values.push_back(i);
        }
    }
};

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void install(BacktestEngine& host, const Feed& feed, int symbols, bool copied, bool columns) {
    for (int i = 0; i < symbols; ++i) {
        const auto key = "EXCHANGE:SYMBOL" + std::to_string(i) + "QUOT.P";
        const int installed = copied
            ? strategy_set_symbol_feed(&host, key.c_str(), "1", feed.bars.data(),
                                       feed.closes.data(), kRows)
            : strategy_set_symbol_feed_borrowed_v1(&host, key.c_str(), "1", feed.bars.data(),
                                                   feed.closes.data(), kRows);
        require(installed == 0, "NOT COMPARED feed refused: " + host.last_error());
        if (!columns) continue;
        for (const char* name : {"payload", "a column with a longer name"})
            require(strategy_set_symbol_feed_column(&host, key.c_str(), "1", name,
                                                    feed.values.data(), kRows) == 0,
                    "NOT COMPARED column refused: " + host.last_error());
    }
}

std::uint64_t feed_bytes(BacktestEngine& host, const char* chart = "1", std::int64_t bars = kRows) {
    pf_memory_plan_input_v1 input{};
    input.struct_size = sizeof input;
    input.version = 1;
    input.chart_bars = bars;
    input.input_tf = input.script_tf = chart;
    pf_memory_plan_v1 plan{};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    require(strategy_memory_plan_v1(&host, &input, &plan) == 0, "NOT COMPARED plan refused");
    return plan.feed_bytes;
}

bool row(const Feed& feed, int symbols, bool copied, bool columns) {
    Host host;
    require(feed_bytes(host) == 0, "a host without feeds holds feed bytes");
    heap::live_bytes = 0;
    heap::recording = true;
    install(host, feed, symbols, copied, columns);
    heap::recording = false;
    const std::uint64_t held = heap::live_bytes, counted = feed_bytes(host);
    std::cout << "symbols=" << symbols << (copied ? " copied" : " lent") << " columns=" << columns
              << " counted=" << counted << " used=" << held << " counted/used="
              << (held ? static_cast<double>(counted) / static_cast<double>(held) : 1) << '\n';
    if (counted >= held && counted <= held + held / 100) return true;
    std::cerr << "FAIL feed_bytes=" << counted << " expected " << held << " to "
              << held + held / 100 << '\n';
    return false;
}

// The openings that only the bars tell are found during the run. Each row has
// two times: one row for each listed holiday, and one for each time that the
// evening beside a weekend changes, where the hours open on both.
bool openings() {
    const auto counted = [](const char* hours, int holidays) {
        Host host;
        BacktestEngine& handle = host;
        const auto set = [&](const char* field, const std::string& value) {
            require(strategy_set_symbol_facts(&handle, "EXCHANGE:SYMBOL", field, value.c_str()) == 0,
                    "NOT COMPARED fact refused: " + handle.last_error());
        };
        set("timezone", "UTC");
        set("session", hours);
        for (int day = 1; day <= holidays; ++day) set("session_holidays", std::to_string(20300100 + day));
        return feed_bytes(handle);
    };
    constexpr std::uint64_t times = 2 * sizeof(std::int64_t);
    // Hours with a break at noon open on no evening.
    const auto none = counted("0900-1130,1230-1500", 0);
    const auto holidays = counted("0900-1130,1230-1500", 28) - none;
    const auto evenings = counted("1800-0200,0900-1500", 0) - none;
    std::cout << "28 holidays=" << holidays << " evenings=" << evenings << '\n';
    // The list of dates alone takes 28 * 4 bytes, or twice that with its spare
    // room. A change every week for ten years makes 520 rows.
    if (holidays >= 28 * times && evenings >= 520 * times) return true;
    std::cerr << "FAIL 28 holidays=" << holidays << " expected at least " << 28 * times
              << ", evenings=" << evenings << " expected at least " << 520 * times << '\n';
    return false;
}

// Beside a finer feed the run keeps the chart's bars as a feed of their own. A chart of days or longer
// can have them once more, with the stamps from which on the finer rows are theirs.
bool beside_a_finer_feed(const Feed& feed) {
    Host host;
    BacktestEngine& handle = host;
    require(strategy_set_aux_security_feed(&handle, feed.bars.data(), kRows, "1") == 0,
            "NOT COMPARED finer feed refused: " + host.last_error());
    const auto kept = [&](const char* chart) { return feed_bytes(handle, chart) - feed_bytes(handle, chart, 0); };
    constexpr std::uint64_t once = kRows * sizeof(Bar);
    const auto hours = kept("60"), days = kept("D");
    if (hours == once && days == 2 * once) return true;
    std::cerr << "FAIL beside a finer feed " << kRows << " bars of an hour count " << hours << " bytes and of a day "
              << days << ", expected " << once << " and " << 2 * once << '\n';
    return false;
}
} // namespace

int main() try {
    const Feed feed;
    // The first install of a process also fills tables that every host shares.
    for (const bool copied : {false, true}) {
        Host first;
        install(first, feed, 1, copied, true);
    }
    bool ok = true;
    for (const bool copied : {false, true})
        for (const bool columns : {false, true})
            for (const int symbols : {0, 1, 2, 5, 10})
                ok &= row(feed, symbols, copied, columns);
    ok &= openings();
    ok &= beside_a_finer_feed(feed);
    return ok ? 0 : 1;
} catch (const std::exception& error) {
    heap::recording = false;
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
