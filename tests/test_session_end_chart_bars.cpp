#include "native_current_fixture.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr int day = 24 * 60;
constexpr auto origin = (4 * day + 7 * 60) * minute;

struct Chart final : NativeStrategyHost {
    struct Read {
        std::int64_t open;
        double close, volume;
    };
    std::vector<Read> bars;
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        bars.push_back({context.script_bar_open_ms, bar.close, bar.volume});
    }
};

// Minutes from 07:00. Give the extra input at 09:30 a distinct volume.
void append(std::vector<Bar>& feed, int first, int last) {
    for (int at = first; at <= last; at += 15) {
        const double price = 100 + at;
        feed.push_back({price, price, price, price, at == 150 ? 10.0 : 1.0, origin + at * minute});
    }
}

struct Slot {
    int open, last_input;
    double volume;
};

bool check(const std::vector<Bar>& feed, const char* hours, const char* tf,
           std::initializer_list<Slot> expected) {
    Chart host;
    auto spec = r4_test::spec("session-end");
    spec.session = hours;
    spec.input_tf = "15";
    spec.script_tf = tf;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied) {
        std::cerr << "NOT COMPARED " << tf << ": expected setup applied, got rejection "
                  << host.last_error() << '\n';
        return false;
    }
    host.run(feed.data(), static_cast<int>(feed.size()));
    const auto state = host.native_state().kind;
    if (state != NativeLifecycleKind::Completed) {
        std::cerr << "NOT COMPARED " << tf << ": expected completed run, got state "
                  << static_cast<int>(state) << ' ' << host.last_error() << '\n';
        return false;
    }
    const auto& bars = host.bars;
    for (std::size_t i = 1; i < bars.size(); ++i) {
        if (bars[i].open <= bars[i - 1].open) {
            std::cerr << "FAIL " << tf << ": expected increasing chart opens, got "
                      << bars[i - 1].open << " then " << bars[i].open << '\n';
            return false;
        }
    }
    if (bars.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << tf << ": expected " << expected.size()
                  << " bars, got " << bars.size() << '\n';
        return false;
    }
    std::size_t i = 0;
    for (const auto& slot : expected) {
        const auto& bar = bars[i++];
        const auto open = origin + slot.open * minute;
        const double close = 100 + slot.last_input;
        if (bar.open != open || bar.close != close || bar.volume != slot.volume) {
            std::cerr << "FAIL " << tf << ": expected open/close/volume " << open << '/'
                      << close << '/' << slot.volume << ", got " << bar.open << '/'
                      << bar.close << '/' << bar.volume << '\n';
            return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    // The break counts on the clock. Only the first day has a 09:30 input.
    constexpr auto hours = "0700-0800U0830-0930";
    std::vector<Bar> feed;
    append(feed, 0, 45);
    append(feed, 90, 150);
    append(feed, day, day + 45);
    append(feed, day + 90, day + 135);
    // Each row gives the chart open, the last input open and the sum of volumes.
    bool ok = check(feed, hours, "15", {
        {0, 0, 1}, {15, 15, 1}, {30, 30, 1}, {45, 45, 1}, {90, 90, 1}, {105, 105, 1},
        {120, 120, 1}, {135, 135, 1}, {150, 150, 10},
        {day, day, 1}, {day + 15, day + 15, 1}, {day + 30, day + 30, 1}, {day + 45, day + 45, 1},
        {day + 90, day + 90, 1}, {day + 105, day + 105, 1},
        {day + 120, day + 120, 1}, {day + 135, day + 135, 1}});
    ok &= check(feed, hours, "30", {
        {0, 15, 2}, {30, 45, 2}, {90, 105, 2}, {120, 135, 2}, {150, 150, 10},
        {day, day + 15, 2}, {day + 30, day + 45, 2},
        {day + 90, day + 105, 2}, {day + 120, day + 135, 2}});
    ok &= check(feed, hours, "45", {
        {0, 30, 3}, {45, 45, 1}, {90, 120, 3}, {135, 150, 11},
        {day, day + 30, 3}, {day + 45, day + 45, 1},
        {day + 90, day + 120, 3}, {day + 135, day + 135, 1}});
    ok &= check(feed, hours, "60", {
        {0, 45, 4}, {60, 105, 2}, {120, 150, 12},
        {day, day + 45, 4}, {day + 60, day + 105, 2}, {day + 120, day + 135, 2}});
    ok &= check(feed, hours, "240", {{0, 150, 18}, {day, day + 135, 8}});

    // The first open is clipped to 07:30. The grid still counts from 07:00.
    constexpr auto anchored = "0730-0900A0700U1000-1200";
    std::vector<Bar> later;
    append(later, 30, 105);
    append(later, 180, 285);
    ok &= check(later, anchored, "60", {{30, 45, 2}, {60, 105, 4}, {180, 225, 4}, {240, 285, 4}});
    ok &= check(later, anchored, "240", {{30, 225, 10}, {240, 285, 4}});
    return ok ? 0 : 1;
}
