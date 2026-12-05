// The native ta::HighestBars / ta::LowestBars (the default bar ring) on ties:
// the offset is that of the newest equal value.
#include <cstdio>
#include <deque>

#include <pineforge/na.hpp>
#include <pineforge/ta.hpp>

namespace {

constexpr int length = 5;
constexpr int bars = 24;

struct Sample {
    int bar;
    double value;
};

bool check_offset(const char* row, const char* type, int bar, double got, int expected,
                  int equal) {
    if (got == expected) {
        std::printf("%s %s %d: ok (%d equal in the window)\n", row, type, bar, equal);
        return true;
    }
    const int at = pineforge::is_na(got) ? -1 : bar + static_cast<int>(got);
    std::printf("%s %s %d: FAIL got %.17g (bar %d) expected %d (%d equal in the window)\n", row,
                type, bar, got, at, expected, equal);
    return false;
}

bool check_value(const char* row, const char* type, int bar, double got, double expected) {
    if (pineforge::is_na(expected) ? pineforge::is_na(got) : got == expected) return true;
    std::printf("%s %s %d: FAIL got %.17g expected %.17g\n", row, type, bar, got, expected);
    return false;
}

// The every-bar row of tests/test_issue_1224_fixed_length_ties.cpp, driven through
// the native classes: length 5, source {3, 1, 2, 1, 3, 2} repeating, 24 bars, a
// call on every bar.
// Expected offsets: derived from the measured rule; not measured on TradingView.
// The rule, the newest of equal extremes winning, was
// measured on TradingView with owned scripts (2026-12-02).
// ta::Highest / ta::Lowest keep the bar ring's values on the same calls.
bool check_rows(const char* row) {
    constexpr double source[] = {3, 1, 2, 1, 3, 2};
    pineforge::ta::LowestBars low_bars(length);
    pineforge::ta::HighestBars high_bars(length);
    pineforge::ta::Lowest low(length);
    pineforge::ta::Highest high(length);
    std::deque<Sample> window;
    bool ok = true;
    int offsets = 0;
    int values = 0;
    for (int bar = 0; bar < bars; ++bar) {
        pineforge::ta::BarContextScope chart(bar, 0);
        const double value = source[bar % 6];
        const double got_low = low_bars.compute(value);
        const double got_high = high_bars.compute(value);
        const bool warm = bar >= length - 1;
        const double na = pineforge::na<double>();
        if (!check_value(row, "Highest", bar, high.compute(value), warm ? 3.0 : na)) ok = false;
        if (!check_value(row, "Lowest", bar, low.compute(value), warm ? 1.0 : na)) ok = false;
        values += 2;
        window.push_back({bar, value});
        if (window.size() > length) window.pop_front();
        if (window.size() < length) continue;
        Sample lowest = window.front();
        Sample highest = window.front();
        for (const Sample& s : window) {
            if (s.value <= lowest.value) lowest = s;
            if (s.value >= highest.value) highest = s;
        }
        int lows = 0;
        int highs = 0;
        for (const Sample& s : window) {
            lows += s.value == lowest.value;
            highs += s.value == highest.value;
        }
        if (!check_offset(row, "LowestBars", bar, got_low, lowest.bar - bar, lows)) ok = false;
        if (!check_offset(row, "HighestBars", bar, got_high, highest.bar - bar, highs)) ok = false;
        ++offsets;
    }
    if (offsets != bars - (length - 1) || values != 2 * bars) {
        std::fprintf(stderr,
                     "NOT COMPARED %s: %d offset bars, expected %d; %d values, expected %d\n", row,
                     offsets, bars - (length - 1), values, 2 * bars);
        return false;
    }
    std::printf("%s: %d bars of offsets per type and %d values compared\n", row, offsets, values);
    return ok;
}

// An aged-out rescan: length 3, source {9, 5, 5, 1} repeating, 24 bars, a call
// on every bar; LowestBars and Lowest read the negated source. On bars 3, 7,
// ..., 23 the 9 has aged out and the bar's own 1 does not take the cache, so
// the rescan finds the 5 twice.
bool check_rescan_row(const char* row) {
    constexpr int rescan_length = 3;
    constexpr double source[] = {9, 5, 5, 1};
    pineforge::ta::LowestBars low_bars(rescan_length);
    pineforge::ta::HighestBars high_bars(rescan_length);
    pineforge::ta::Lowest low(rescan_length);
    pineforge::ta::Highest high(rescan_length);
    std::deque<Sample> window;
    bool ok = true;
    int offsets = 0;
    int values = 0;
    for (int bar = 0; bar < bars; ++bar) {
        pineforge::ta::BarContextScope chart(bar, 0);
        const double value = source[bar % 4];
        const double got_low = low_bars.compute(-value);
        const double got_high = high_bars.compute(value);
        const bool warm = bar >= rescan_length - 1;
        const double na = pineforge::na<double>();
        const double top = bar % 4 == 3 ? 5.0 : 9.0;
        if (!check_value(row, "Highest", bar, high.compute(value), warm ? top : na)) ok = false;
        if (!check_value(row, "Lowest", bar, low.compute(-value), warm ? -top : na)) ok = false;
        values += 2;
        window.push_back({bar, value});
        if (window.size() > rescan_length) window.pop_front();
        if (window.size() < rescan_length) continue;
        Sample highest = window.front();
        for (const Sample& s : window) {
            if (s.value >= highest.value) highest = s;
        }
        int highs = 0;
        for (const Sample& s : window) highs += s.value == highest.value;
        const int expected = highest.bar - bar;
        if (!check_offset(row, "LowestBars", bar, got_low, expected, highs)) ok = false;
        if (!check_offset(row, "HighestBars", bar, got_high, expected, highs)) ok = false;
        ++offsets;
    }
    if (offsets != bars - (rescan_length - 1) || values != 2 * bars) {
        std::fprintf(stderr,
                     "NOT COMPARED %s: %d offset bars, expected %d; %d values, expected %d\n", row,
                     offsets, bars - (rescan_length - 1), values, 2 * bars);
        return false;
    }
    std::printf("%s: %d bars of offsets per type and %d values compared\n", row, offsets, values);
    return ok;
}

}  // namespace

int main() {
    const bool every_bar = check_rows("A");
    const bool rescan = check_rescan_row("rescan");
    return every_bar && rescan ? 0 : 1;
}
