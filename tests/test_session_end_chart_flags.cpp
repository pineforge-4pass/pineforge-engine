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
        bool first, last;
    };
    std::vector<Read> bars;
    void on_source_bar(const Bar& bar) override {
        bars.push_back({bar.timestamp, session_isfirstbar_, session_islastbar_});
    }
};

bool check(const std::vector<Bar>& feed, const char* tf, const std::vector<int>& opens) {
    Chart host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0630-0800U0830-1200");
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
            // U keeps one day: only 06:30 is first, and only the bar owning
            // the 12:00 print is last. Neither flag restarts at the break.
            expect("session.isfirstbar", bar.first, i == 0);
            expect("session.islastbar", bar.last, i + 1 == opens.size());
        }
    }
    return ok;
}
}  // namespace

int main() {
    // Minutes from 06:30: skip [08:00,08:30) = [90,120), include 12:00 = +330.
    std::vector<Bar> feed;
    for (int d = 0; d < days; ++d) {
        for (int at = 0; at <= 330; at += 15) {
            if (at >= 90 && at < 120) continue;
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
    ok &= check(feed, "15", {0, 15, 30, 45, 60, 75, 120, 135, 150, 165, 180,
                             195, 210, 225, 240, 255, 270, 285, 300, 315, 330});
    ok &= check(feed, "30", {0, 30, 60, 120, 150, 180, 210, 240, 270, 300, 330});
    return ok ? 0 : 1;
}
