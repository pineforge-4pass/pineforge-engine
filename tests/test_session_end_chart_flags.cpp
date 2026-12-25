#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr int day = 24 * 60;
constexpr int days = 3;
constexpr auto origin = (4 * day + 6 * 60 + 30) * minute;  // Monday 06:30 UTC

struct Chart final : source::PineStrategyHost {
    struct Read {
        std::int64_t open;
        double close, position;
        bool first, last, last_regular;
        bool opens, closes;  // the day, as a C++ program reads it
    };
    std::vector<Read> bars;
    void on_source_bar(const Bar& bar) override {
        const auto facts = current_execution_point().value().decision;
        bars.push_back({bar.timestamp, bar.close, live_position_size(), session_isfirstbar_,
                        session_islastbar_, session_islastbar_regular_, facts.opens_session_day,
                        facts.closes_session_day});
        const auto at = (bar.timestamp - origin) / minute % day;
        if (at == 15 || at == 255) strategy_entry("quota", true);
        if (at == 45 || at == 285) strategy_close_all();
    }
};

bool check(const std::vector<Bar>& feed, const char* tf, const std::vector<int>& opens) {
    Chart host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0630-1000U1030-1200");
    host.set_pine_risk_max_intraday_filled_orders(2);
    host.run(feed.data(), static_cast<int>(feed.size()), "15", tf);
    if (host.last_run_status() || !host.last_error().empty() || host.bars.size() != days * opens.size()) {
        std::cerr << "NOT COMPARED " << tf << ": expected " << days * opens.size()
                  << " bars, status 0, no error; got " << host.bars.size() << ", "
                  << host.last_run_status() << ", " << host.last_error() << '\n';
        return false;
    }
    bool ok = true;
    for (int d = 0; d < days; ++d) {
        for (std::size_t i = 0; i < opens.size(); ++i) {
            const auto& bar = host.bars[d * opens.size() + i];
            const auto open = origin + (d * day + opens[i]) * minute;
            if (bar.open != open) {
                std::cerr << "NOT COMPARED " << tf << " day " << d + 1 << ": expected open "
                          << open << ", got " << bar.open << '\n';
                return false;
            }
            const auto expect = [&](const char* flag, bool actual, bool expected) {
                if (actual == expected) return;
                std::cerr << "FAIL " << tf << " day " << d + 1 << " +" << opens[i]
                          << " " << flag << ": expected " << expected << ", got " << actual << '\n';
                ok = false;
            };
            // U joins the windows: the bar before 10:00 is not last and
            // 10:30 (+240) is not first. Only 06:30 opens the day.
            expect("session.isfirstbar", bar.first, i == 0);
            // No extended hours: both last flags belong to the bar holding
            // the final print, whose unique price is 50 + 330 + d.
            expect("closing print", bar.close == 50 + 330 + d, i + 1 == opens.size());
            expect("session.islastbar", bar.last, i + 1 == opens.size());
            expect("session.islastbar_regular", bar.last_regular, i + 1 == opens.size());
            // On the 15-minute chart the +15 buy fills at +30 and the +45
            // sale at +60. Both fills are spent at +255, until the next 06:30.
            if (opens[i] == 45 || opens[i] == 285)
                expect("quota position", bar.position > 0, opens[i] == 45);
        }
    }
    return ok;
}

// The chart's own bars were handed in, and the orders are filled on minutes. Some
// bars have no minutes: the first day's first and last one, the second day's first
// one and one in between, and the last one of all. The last bar of the chart ends
// the day all the same. The chart begins at 08:00. The bar there is the first one of
// its day: "session.isfirstbar is the first bar that came" (pineforge.h). A C++
// program reads the same of the day: each bar opens or closes it by the bar before
// and the bar after it (native_c_api.h), with minutes or without.
bool bars_without_minutes() {
    constexpr int step = 30, bars_a_day = 7;  // 06:30 to 10:00
    constexpr int begin = 3;
    constexpr int bare[days] = {(1 << begin) | (1 << 6), (1 << 0) | (1 << 2), 1 << 6};
    std::vector<Bar> own, minutes;
    for (int d = 0; d < days; ++d) {
        for (int at = d ? 0 : begin * step; at < bars_a_day * step; ++at) {
            const Bar bar{50, 50, 50, 50, 1.0, origin + (d * day + at) * minute};
            if (at % step == 0) own.push_back(bar);
            if (!(bare[d] & (1 << (at / step)))) minutes.push_back(bar);
        }
    }
    Chart host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0630-1000");
    if (host.set_chart_bars(own.data(), static_cast<int>(own.size())))
        host.run(minutes.data(), static_cast<int>(minutes.size()), "1", "30", true);
    if (host.last_run_status() || !host.last_error().empty() || host.bars.size() != own.size()) {
        std::cerr << "NOT COMPARED bars without minutes: expected " << own.size()
                  << " bars, status 0, no error; got " << host.bars.size() << ", "
                  << host.last_run_status() << ", " << host.last_error() << '\n';
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < own.size(); ++i) {
        const auto& bar = host.bars[i];
        const auto at = (own[i].timestamp - origin) / minute % day;
        const bool first = i == 0 || at == 0, last = at == (bars_a_day - 1) * step;
        if (bar.opens != first || bar.closes != last) {
            std::cerr << "FAIL bars without minutes, bar " << i << ", for a C++ program: opens/closes the "
                      << "day, expected " << first << '/' << last << ", got " << bar.opens << '/'
                      << bar.closes << '\n';
            ok = false;
        }
        if (bar.open == own[i].timestamp && bar.first == first && bar.last == last && bar.last_regular == last)
            continue;
        std::cerr << "FAIL bars without minutes, bar " << i << ": expected open " << own[i].timestamp
                  << ", first flag " << first << ", both last flags " << last << "; got " << bar.open << ", "
                  << bar.first << ", " << bar.last << " and " << bar.last_regular << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    // Minutes from 06:30: skip [10:00,10:30) = [210,240), include 12:00 = +330.
    std::vector<Bar> feed;
    for (int d = 0; d < days; ++d) {
        for (int at = 0; at <= 330; at += 15) {
            if (at >= 210 && at < 240) continue;
            const double price = 50 + at + d;
            feed.push_back({price, price, price, price, 1.0, origin + (d * day + at) * minute});
        }
    }
    // The grid counts the break. +330 falls inside [300,360) and [240,480),
    // so +300 and +240 close the day, not their predecessors +240 and +0.
    bool ok = check(feed, "60", {0, 60, 120, 180, 240, 300});
    ok &= check(feed, "240", {0, 240});
    // +330 is a grid open for both short charts: the print has its own
    // last bar after +315 or +300. No grid open in the break has a print.
    ok &= check(feed, "15", {0, 15, 30, 45, 60, 75, 90, 105, 120, 135, 150,
                             165, 180, 195, 240, 255, 270, 285, 300, 315, 330});
    ok &= check(feed, "30", {0, 30, 60, 90, 120, 150, 180, 240, 270, 300, 330});
    ok &= bars_without_minutes();
    return ok ? 0 : 1;
}
