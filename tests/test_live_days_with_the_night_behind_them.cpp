#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The text of a future's hours can have the day part first and the night behind it: 0845-1345,1500-0500. That night
// opens the next trading day all the same: "A part over midnight ends on its trading date, wherever it stands in the
// text" (docs/pages/native-engine.md, "Session strings"). A live run has no bar of the days to come, so only the hours
// say when each of them opens. It makes the same bars of two and of three days as the run over all bars, on a chart of
// them and as requests, and the weekday on which it goes live changes nothing. In a run over history a day can be
// without bars, too: two days that begin with it open when it does. The text with the night first is the control. The
// dates and the prices are made up.
//
// This asked for days with the night behind them. expectation corrected: a day from its day part to the end of the next
// night -> from the night in front of it to the end of its day part, because of the sentence above.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr std::int64_t monday = native_calendar::native_civil_days(2025, 1, 6);
constexpr int weeks = 5;

struct Part { int opens, closes; };  // in minutes from midnight in UTC of the day on which the first one opens
struct Market {
    const char *hours, *zone;
    std::vector<Part> parts;
};
const std::vector<Market> markets{
    {"0845-1345,1500-0500", "Asia/Taipei", {{420, 1260}, {1485, 1785}}},
    {"0845-1345,1500-0500:23456", "Asia/Taipei", {{420, 1260}, {1485, 1785}}},
    {"0915-1200,1300-1630,1715-0300", "Asia/Hong_Kong", {{555, 1140}, {1515, 1680}, {1740, 1950}}},
    {"0900-1015,1030-1130,1330-1500,2100-0230", "Asia/Shanghai",
     {{780, 1110}, {1500, 1575}, {1590, 1650}, {1770, 1860}}},
    {"1500-0500,0845-1345", "Asia/Taipei", {{420, 1260}, {1485, 1785}}},  // the control
};

// The k-th trading day has the price k all day long. `without` has no bar.
struct Rows {
    std::vector<Bar> bars;
    std::vector<int> days;
};
Rows rows_of(const Market& market, int without = -1) {
    Rows rows;
    for (int k = 0; k < 5 * weeks; ++k) {
        if (k == without) continue;
        for (const auto& part : market.parts) {
            // The night of a Friday is in front of Monday's day.
            const int weekend = part.opens >= 1440 && k % 5 == 4 ? 2 : 0;
            const auto day = monday + k / 5 * 7 + k % 5 + weekend;
            for (auto at = part.opens; at < part.closes; at += 15) {
                const double price = k;
                rows.bars.push_back({price, price, price, price, 1, (day * 1440 + at) * minute});
                rows.days.push_back(k);
            }
        }
    }
    return rows;
}
std::size_t first_of(const Rows& rows, int day) {
    return static_cast<std::size_t>(std::find(rows.days.begin(), rows.days.end(), day) - rows.days.begin());
}

struct Script final : source::PineStrategyHost {
    std::vector<Bar> chart, two, three;  // each finished bar, once

    explicit Script(const Market& market) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2D", input_tf_, false, false);
        register_security_eval(1, "3D", input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) (site ? three : two).push_back(bar);
    }
    void on_source_bar(const Bar& bar) override { chart.push_back(bar); }
};

std::string words(const Bar& bar) {
    return "opens " + std::to_string(bar.timestamp) + ", from day " + std::to_string(static_cast<int>(bar.open))
        + " to day " + std::to_string(static_cast<int>(bar.close));
}

// The bars can end inside the last one. The run over history can show that one all the same.
bool same_bars(const std::string& name, const std::vector<Bar>& history, const std::vector<Bar>& live) {
    for (std::size_t i = 0; i < std::min(history.size(), live.size()); ++i) {
        const auto &one = history[i], &other = live[i];
        if (one.timestamp == other.timestamp && one.open == other.open && one.close == other.close
            && one.volume == other.volume) continue;
        std::cerr << name << ", bar " << i << ": history " << words(one) << "; live " << words(other) << '\n';
        return false;
    }
    if (!live.empty() && (history.size() == live.size() || history.size() == live.size() + 1)) return true;
    std::cerr << name << ": " << history.size() << " bars of history and " << live.size() << " live ones\n";
    return false;
}

// Live from the first bar of the trading day number `from` on.
bool live_like_history(const Market& market, const std::string& chart, int from) {
    const auto rows = rows_of(market);
    const auto known = first_of(rows, from);
    const auto name = std::string(market.hours) + ", chart " + chart + ", live from day " + std::to_string(from);
    Script history(market), live(market);
    history.run(rows.bars.data(), static_cast<int>(rows.bars.size()), "15", chart);
    bool taken = live.stream_begin(rows.bars.data(), static_cast<int>(known), "15", chart);
    for (auto i = known; taken && i < rows.bars.size(); ++i) taken = live.stream_push_bar(rows.bars[i]);
    if (!taken || !history.last_error().empty()) {
        std::cerr << name << ": NOT COMPARED: history '" << history.last_error() << "', live '" << live.last_error()
                  << "'\n";
        return false;
    }
    // Two days are shorter than a chart bar of three.
    return same_bars(name + ", the chart", history.chart, live.chart)
        && (chart == "3D" || same_bars(name + ", \"2D\"", history.two, live.two))
        && same_bars(name + ", \"3D\"", history.three, live.three);
}

// Another day off is named, so the hours count the days, and one of them has no bar. Two days that begin with it
// open when it does.
bool begins_without_bars(const Market& market, int without) {
    const auto rows = rows_of(market, without), whole = rows_of(market);
    const auto name = std::string(market.hours) + ", day " + std::to_string(without) + " has no bar";
    Script history(market);
    const bool named = history.add_session_holiday(20350601);
    if (named) history.run(rows.bars.data(), static_cast<int>(rows.bars.size()), "15", "15");
    const auto opens = whole.bars[first_of(whole, without)].timestamp;
    const auto pair = std::find_if(history.two.begin(), history.two.end(),
                                   [&](const Bar& bar) { return bar.close == without + 1; });
    if (!named || !history.last_error().empty() || pair == history.two.end() || pair->open != without + 1) {
        std::cerr << name << ": NOT COMPARED: no two days have the bars of day " << without + 1 << " alone, '"
                  << history.last_error() << "'\n";
        return false;
    }
    if (pair->timestamp == opens) return true;
    std::cerr << name << ": want two days that open " << opens << "; got one that " << words(*pair) << '\n';
    return false;
}
}  // namespace

int main() {
    int failed = 0, runs = 0;
    for (const auto& market : markets) {
        for (const std::string chart : {"15", "1D", "2D", "3D"})
            for (const int from : {11, 14}) {  // a Tuesday and a Friday
                ++runs;
                failed += !live_like_history(market, chart, from);
            }
        for (const int without : {6, 8}) {
            ++runs;
            failed += !begins_without_bars(market, without);
        }
    }
    std::cerr << failed << " of " << runs << " runs failed\n";
    return failed ? 1 : 0;
}
