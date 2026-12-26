// SPDX-License-Identifier: Apache-2.0
// The hours stop at noon, and a comma begins a new count behind it: on 0930-1200,1300-1600 bars of four hours open at
// 9:30 and at 13:00. The bar that is due in a live run is the next one of that grid. When one is missing, the run stops
// at the bar behind it and names the missing one ("a stream refuses a missing confirmed bar", "the refusal names the
// first missing bar", docs/pages/streaming.md). Counted on from the last bar in steps of one length, the grid would
// go on over noon and over night, and would come out at a bar of another day behind the missing one.
// A feed with bars of its own that does count on over noon keeps them.
// The dates and the prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int history = 2; // so many of the days come before the live run

struct Part {
    int opens, closes; // minutes of the date, below zero on the evening before
};

struct Row {
    const char* name;
    const char* hours; // UTC
    std::vector<Part> parts;
    std::vector<int> lengths; // of the bars in minutes, each a chart of its own
    std::vector<int> days = {0, 1, 2, 3, 4, 7}; // from Monday, 5 February 2035
    int chart = 0; // minutes of a chart that is made of these bars
    const char* own = nullptr; // the hours that Monday, 12 February 2035, has for itself
};

const std::vector<Row> rows = {
    {"noon of an hour, two and a half hours before it", "0930-1200,1300-1600", {{570, 720}, {780, 960}},
     {60, 90, 120, 150, 180, 240}},
    {"noon of an hour, two halves of the day alike but for half an hour", "0900-1130,1230-1530",
     {{540, 690}, {750, 930}}, {60, 90, 120, 150, 180, 240}},
    {"noon of an hour and a half", "0930-1130,1300-1500", {{570, 690}, {780, 900}}, {60, 90, 120, 150, 180, 240}},
    {"bars of an hour that make a chart of four", "0930-1200,1300-1600", {{570, 720}, {780, 960}}, {60},
     {0, 1, 2, 3, 4, 7}, 240},
    {"a night apart from the day", "1900-0745,0830-1320", {{-300, 465}, {510, 800}}, {60, 120, 240}, {1, 2, 3, 4}},
    // Named days put a Monday's night on Friday's evening. The bars have it on Sunday's, and one of that is missing.
    {"a Monday's night on Sunday's evening", "1900-0745,0830-1320:23456", {{-300, 465}, {510, 800}},
     {60, 90, 120, 240}, {1, 2, 3, 4, 7}},
    {"a Monday whose own hours open on Sunday's evening", "1900-0745,0830-1320:23456", {{-300, 465}, {510, 800}},
     {60, 90, 120, 240}, {1, 2, 3, 4, 7}, 0, "1900-0745,0830-1320"},
    {"no noon", "0930-1600", {{570, 960}}, {60, 90, 150, 240}},
    {"round the clock", "24x7", {{0, 1440}}, {60, 240}, {0, 1, 2, 3}},
};

// Bars of four hours at 9:30 and at 13:30, as somebody's own feed can have them.
const Row counted_on = {"a feed that counts on over noon", "0930-1200,1300-1600", {{570, 571}, {810, 811}}, {240}};

struct Chart final : source::PineStrategyHost {
    explicit Chart(const Row& row) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
        if (row.own) add_session_correction(20350212, row.own);
    }
    void on_source_bar(const Bar&) override {}
};

struct Feed {
    std::vector<Bar> bars;
    std::size_t known = 0;
};

Feed feed_of(const Row& row, int length) {
    Feed feed;
    for (std::size_t day = 0; day < row.days.size(); ++day) {
        if (day == history) feed.known = feed.bars.size();
        const Stamp date = (native_calendar::native_civil_days(2035, 2, 5) + row.days[day]) * 1440;
        for (const Part& part : row.parts)
            for (int at = part.opens; at < part.closes; at += length) {
                const double price = 100 + static_cast<double>(feed.bars.size() % 7);
                feed.bars.push_back({price, price + 2, price - 2, price + 1, 10, (date + at) * minute});
            }
    }
    return feed;
}

std::string written(Stamp time) {
    const auto minutes = time / minute;
    const auto date = native_calendar::native_civil_days(2035, 2, 1);
    char text[32];
    std::snprintf(text, sizeof text, "2035-02-%02d %02d:%02d (UTC)", static_cast<int>(minutes / 1440 - date + 1),
                  static_cast<int>(minutes % 1440 / 60), static_cast<int>(minutes % 60));
    return text;
}

// The live run gets all bars but `gone` ones from `missing` on; none is missing where `gone` is 0. What is wrong, or
// nothing.
std::string wrong(const Row& row, int length, const Feed& feed, std::size_t missing, std::size_t gone) {
    Chart live(row);
    bool taken = live.stream_begin(feed.bars.data(), static_cast<int>(feed.known), std::to_string(length),
                                   std::to_string(row.chart ? row.chart : length));
    std::size_t next = feed.known;
    for (; taken && next < feed.bars.size(); ++next) {
        if (gone && next == missing) next += gone;
        taken = live.stream_push_bar(feed.bars[next]);
        if (!taken) break;
    }
    const std::string named = "the first missing bar opens at " + written(feed.bars[missing].timestamp);
    if (gone ? !taken && next == missing + gone && live.last_error().find(named) != std::string::npos : taken) return {};
    return (gone ? "expected '" + named + "'" : std::string("expected every bar taken")) + ", got "
        + (taken ? "every bar taken" : "'" + live.last_error().substr(0, 130) + "' at the bar of "
                                           + written(feed.bars[next].timestamp));
}

// Each live bar but the last is left out once, alone and with the one behind it.
bool check(const Row& row, int length, bool with_gaps = true) {
    const auto feed = feed_of(row, length);
    std::size_t runs = 1, bad = 0;
    std::string first = wrong(row, length, feed, 0, 0);
    bad += !first.empty();
    for (std::size_t gone = 1; with_gaps && gone <= 2; ++gone)
        for (auto missing = feed.known; missing + gone < feed.bars.size(); ++missing, ++runs)
            if (const auto what = wrong(row, length, feed, missing, gone); !what.empty() && !bad++) first = what;
    if (!bad) return true;
    std::cerr << "FAIL " << row.name << ", " << row.hours << ", bars of " << length << " minutes"
              << (row.chart ? " on a chart of " + std::to_string(row.chart) : "") << ": " << bad << " of " << runs
              << " runs, first " << first << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = check(counted_on, 240, false);
    for (const Row& row : rows)
        for (const int length : row.lengths) ok &= check(row, length);
    return ok ? 0 : 1;
}
