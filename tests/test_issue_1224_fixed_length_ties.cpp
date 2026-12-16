// Ties: measured on TradingView with owned scripts (2026-12-02): the newest
// equal value of the last `length` present calls wins.
#include <cstdio>
#include <deque>

#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/ta.hpp>

namespace {

struct Sample {
    int bar;
    double value;
};

bool compare(const char* call, const char* type, int bar, double got, int expected) {
    if (got == expected) {
        std::printf("%s %s %d: ok\n", call, type, bar);
        return true;
    }
    std::printf("%s %s %d: FAIL got %.17g expected %d\n", call, type, bar, got, expected);
    return false;
}

// measured on TradingView with owned scripts, 2026-12-03
bool check_call(const char* call, bool sparse) {
    constexpr int length = 5;
    constexpr int bars = 24;
    constexpr double source[] = {3, 1, 2, 1, 3, 2};
    pineforge::source::PineFixedLowestBars low(length);
    pineforge::source::PineFixedHighestBars high(length);
    std::deque<Sample> window;
    bool ok = true;
    int compared = 0;
    for (int bar = 0; bar < bars; ++bar) {
        if (sparse && bar % 3 == 2) continue;
        pineforge::ta::BarContextScope chart(bar, 0);
        const double value = source[bar % 6];
        const double got_low = low.compute(value);
        const double got_high = high.compute(value);
        window.push_back({bar, value});
        if (window.size() > length) window.pop_front();
        if (window.size() < length) continue;
        Sample lowest = window.front();
        Sample highest = window.front();
        for (const Sample& s : window) {
            // Recorded on TradingView (TA reading).
            if (s.value <= lowest.value) lowest = s;
            // Recorded on TradingView (TA reading).
            if (s.value >= highest.value) highest = s;
        }
        if (!compare(call, "PineFixedLowestBars", bar, got_low, lowest.bar - bar)) ok = false;
        if (!compare(call, "PineFixedHighestBars", bar, got_high, highest.bar - bar)) ok = false;
        ++compared;
    }
    const int expected = (sparse ? bars - bars / 3 : bars) - (length - 1);
    if (compared != expected) {
        std::fprintf(stderr, "NOT COMPARED %s: %d bars per type, expected %d\n", call, compared, expected);
        return false;
    }
    return ok;
}

}  // namespace

int main() {
    const bool a = check_call("A", false);
    const bool b = check_call("B", true);
    return a && b ? 0 : 1;
}
