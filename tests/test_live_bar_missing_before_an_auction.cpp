#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Hours can go on for a while behind a close, as 1300-1600E1300-1611 do for an auction. A bar that opens there is part
// of the last bar in front of that close. "If that last bar is missing, the run stops and names it. Where nothing
// traded in it, tell the time of that close before the late bar: then this one stands for it, as over history"
// (docs/pages/streaming.md).
//
// So a live run gives the chart bars of the finished run on the same rows, or it stops at the late row and says which
// one is missing. It is so whether the history has shown late rows or not, whether closing prints are announced or not,
// on the chart's own bars and on finer ones. Each row has its number for a price. The history is a week. The hours, the
// dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = native_calendar::native_civil_days(2035, 2, 5);  // day 0
constexpr int first_live_day = 7, day_without = 8, last_day = 10;
constexpr Stamp at(int day, int opens) { return ((monday + day) * 1440 + opens) * minute; }

struct Part {
    int opens, closes;  // in minutes of the day, below zero on the evening before
};
struct Market {
    const char* hours;
    std::vector<Part> parts;  // the late row opens where the last one closes
    const char* chart;
    std::vector<int> widths;  // of the rows, in minutes
};
struct Rows {
    int width;
    int prints;  // the value of closing_prints: 0 none, 1 at the last close of a day, 2 in front of a break, too
    bool late_ones_known;  // whether the history has late rows
};
struct Feed {
    const char* name;
    int missing;    // so many of the last rows in front of the close, on one day
    int told = -1;  // the time that the feed tells in place of them, in minutes in front of the close; below zero: none
};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;

    Script(const Market& market, int prints) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        if (prints) set_syminfo_metadata("closing_prints", prints);
    }
    void configure_security_evaluators() override { security_eval_states_.clear(); }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

std::string clock(int minutes) {
    const auto two = [](int number) { return (number < 10 ? "0" : "") + std::to_string(number); };
    return two(minutes / 60) + ':' + two(minutes % 60);
}

bool check(const Market& market, const Rows& kind, const Feed& feed) {
    const auto width = std::to_string(kind.width);
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << market.hours << ", rows of " << width << ", closing_prints " << kind.prints
                  << (kind.late_ones_known ? "" : ", no late row in the history") << ", " << feed.name << "]: " << what
                  << '\n';
        return false;
    };
    const int close = market.parts.back().closes;
    const auto late = at(day_without, close);
    std::vector<Bar> rows;
    std::size_t known = 0, second_live_day = 0;
    int first_missing = 0;
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        if (day == first_live_day) known = rows.size();
        if (day == day_without) second_live_day = rows.size();
        std::vector<int> opens;
        for (const Part& part : market.parts) {
            // Monday's night is Friday's.
            const int shift = part.opens < 0 && day % 7 == 0 ? -2 * 1440 : 0;
            for (int from = part.opens; from < part.closes; from += kind.width) opens.push_back(shift + from);
            // The print in front of the break. "A closing print has to fit the feed's own bars" (the same page).
            if (kind.prints == 2 && part.closes != close && (part.closes - part.opens) % kind.width == 0)
                opens.push_back(shift + part.closes);
        }
        for (int gone = 0; day == day_without && gone < feed.missing; ++gone) {
            first_missing = opens.back();
            opens.pop_back();
        }
        if (day >= first_live_day || kind.late_ones_known) opens.push_back(close);
        for (const int from : opens) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at(day, from)});
        }
    }
    Script finished(market, kind.prints), live(market, kind.prints);
    finished.run(rows.data(), static_cast<int>(rows.size()), width, market.chart);
    if (!finished.last_error().empty()) return fail("the finished run stops: " + finished.last_error());

    bool goes = live.stream_begin(rows.data(), static_cast<int>(known), width, market.chart);
    Stamp newest = 0;
    for (auto row = known; goes && row < rows.size(); ++row) {
        newest = rows[row].timestamp;
        if (feed.told >= 0 && newest == late) goes = live.stream_advance_time(newest - feed.told * minute);
        goes = goes && live.stream_push_bar(rows[row]);
    }
    if (feed.missing && feed.told != 0) {
        const auto first = "the first missing bar opens at 2035-02-13 " + clock(first_missing);
        return (!goes && newest == late && live.last_error().find(first) != std::string::npos)
            || fail("expected a stop at the late row with '" + first + "', got "
                    + (goes ? "a run that goes on" : "'" + live.last_error() + "'"));
    }
    if (!goes || !live.stream_end(false)) return fail("the live run stops: " + live.last_error());

    // Where the history has no late row, the first one comes unforeseen and is in no chart bar.
    const auto from = kind.late_ones_known ? rows.front().timestamp : rows[second_live_day].timestamp;
    std::size_t i = 0;
    for (const Bar& want : finished.bars) {
        if (want.timestamp < from) continue;
        while (i < live.bars.size() && live.bars[i].timestamp < want.timestamp) ++i;
        if (i < live.bars.size() && live.bars[i].timestamp == want.timestamp && live.bars[i].open == want.open
            && live.bars[i].close == want.close) continue;
        return fail("the chart bar of the rows " + std::to_string(want.open) + " to " + std::to_string(want.close)
                    + " is another one live");
    }
    return live.bars.size() == finished.bars.size() || fail("the live run has other chart bars than the finished one");
}
}  // namespace

int main() {
    const std::vector<Market> markets{
        // A late row of five minutes ends in front of 16:11 and waits for another one.
        {"0930-1200,1300-1600E1300-1611:23456", {{570, 720}, {780, 960}}, "60", {60, 15, 5}},
        {"0845-1345E0845-1346", {{525, 825}}, "60", {60, 15}},
        {"1500F-0500,0845-1345E0845-1346:3456|1500F3-0500F2,0845-1345E0845-1346:2", {{-540, 300}, {525, 825}}, "60",
         {60, 15}},
        {"0930-1600E0930-1605", {{570, 960}}, "15", {15}}};
    bool ok = true;
    for (const Market& market : markets)
        for (const int width : market.widths)
            for (const int prints : {0, 1, 2})
                for (const bool late_ones_known : {true, false})
                    for (const Feed& feed : {Feed{"no row is missing", 0}, Feed{"the last row is missing", 1},
                                             Feed{"the last hour and more is missing", 60 / width + 1},
                                             Feed{"the last row is missing, a time before the close is told", 1, 1},
                                             Feed{"nothing traded in the last row, the close is told", 1, 0}})
                        ok &= check(market, {width, prints, late_ones_known}, feed);
    return ok ? 0 : 1;
}
