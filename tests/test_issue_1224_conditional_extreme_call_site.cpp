// Measured on TradingView with owned scripts (2026-12-02): an na input takes
// no slot, so the answer is the extreme of the last `length` present values
// (na only in warm-up, no restart), and the newest equal value wins. Rows
// without their own date carry this measurement.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>

#include <pineforge/na.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/ta.hpp>

namespace {

using pineforge::is_na;
using pineforge::na;
using pineforge::source::PineFixedHighest;
using pineforge::source::PineFixedHighestBars;
using pineforge::source::PineFixedLowest;
using pineforge::source::PineFixedLowestBars;
using pineforge::source::SeriesHighest;
using pineforge::source::SeriesHighestBars;
using pineforge::source::SeriesLowest;
using pineforge::source::SeriesLowestBars;
using pineforge::ta::BarContextScope;

constexpr int kLength = 10;
constexpr int kLastBar = 25;

double low_at(int bar) {
    if (bar == 1) return 20.0;
    if (bar == 3) return 40.0;
    if (bar == 13) return 10.0;
    return 100.0 + bar;
}

double series_minimum(int bar) {
    if (bar < kLength - 1) return na<double>();
    double best = low_at(bar);
    for (int i = bar - kLength + 1; i < bar; ++i) {
        best = std::min(best, low_at(i));
    }
    return best;
}

bool expect_low(const char* row, const char* site, int bar, double expected, double actual) {
    if (actual == expected || (is_na(actual) && is_na(expected))) return true;
    std::fprintf(stderr, "FAIL %s (%s), bar %d: expected %.17g, got %.17g\n",
                 row, site, bar, expected, actual);
    return false;
}

bool check_position_runs(PineFixedLowest* twin) {
    const char* row = twin ? "twin" : "position-runs";
    PineFixedLowest conditional(kLength);
    std::deque<double> calls;
    bool ok = true;
    for (int bar = 0; bar <= kLastBar; ++bar) {
        BarContextScope scope(bar, 0);
        const double low = low_at(bar);
        if (twin && !expect_low(row, "every bar", bar, series_minimum(bar), twin->compute(low))) {
            ok = false;
        }
        // Calls on bars 0..11 and 16..25. The first run fills the window.
        if (bar >= 12 && bar <= 15) continue;
        calls.push_back(low);
        if (calls.size() > kLength) calls.pop_front();
        const double expected = calls.size() == kLength
            ? *std::min_element(calls.begin(), calls.end()) : na<double>();
        if (!expect_low(row, "conditional", bar, expected, conditional.compute(low))) {
            ok = false;
        }
    }
    if (ok) std::printf("PASS %s\n", row);
    return ok;
}

bool check_every_bar() {
    const char* row = "every-bar control";
    PineFixedLowest lowest(kLength);
    bool ok = true;
    for (int bar = 0; bar <= kLastBar; ++bar) {
        BarContextScope scope(bar, 0);
        if (!expect_low(row, "every bar", bar, series_minimum(bar), lowest.compute(low_at(bar)))) {
            ok = false;
        }
    }
    if (ok) std::printf("PASS %s\n", row);
    return ok;
}

// Read the expected window directly from the schedule, newest call first.
// Warmup uses chart bars; only a call can contribute a source value.
template<class Extreme, class Schedule, class Source>
bool check_schedule(const char* row, int length, bool maximum, int last_bar,
                    int expected_calls, Schedule calls, Source source) {
    Extreme site(length);
    bool ok = true;
    int visits = 0;
    for (int bar = 0; bar <= last_bar; ++bar) {
        BarContextScope scope(bar, 0);
        if (!calls(bar)) continue;
        ++visits;
        double expected = na<double>();
        if (bar >= length - 1) {
            int used = 0;
            for (int b = bar; b >= 0 && used < length; --b) {
                if (!calls(b)) continue;
                const double v = source(b);
                if (is_na(v)) continue;
                if (is_na(expected) || (maximum ? v > expected : v < expected)) expected = v;
                ++used;
            }
        }
        if (!expect_low(row, "window", bar, expected, site.compute(source(bar)))) ok = false;
    }
    if (visits != expected_calls) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %d calls, visited %d\n",
                     row, expected_calls, visits);
        return false;
    }
    if (ok) std::printf("PASS %s\n", row);
    return ok;
}

double rising(int bar) { return 100.0 + bar; }

bool check_cadence13() {
    return check_schedule<PineFixedLowest>("cadence 13 lowest", 10, false, 200, 16,
                                  [](int b) { return b % 13 == 5; }, rising);
}

bool check_cadence9() {
    return check_schedule<PineFixedHighest>("cadence 9 highest", 5, true, 84, 10,
                                   [](int b) { return b % 9 == 3; },
                                   [](int b) { return 300.0 - b; });
}

bool check_period49(const char* row, int end, int expected_calls) {
    return check_schedule<PineFixedLowest>(row, 10, false, 101, expected_calls, [end](int b) {
        const int m = b % 49;
        return m < 4 || (m >= 37 && m < end) || m == 48;
    }, rising);
}

template<class Source>
bool check_restart(const char* row, int run, int gap, Source source) {
    const int restart = run + gap;
    return check_schedule<PineFixedLowest>(row, kLength, false, restart + kLength - 1, run + kLength,
                                  [=](int b) { return b < run || b >= restart; }, source);
}

bool check_long_restart() {
    // The low at bar 6 has expired before the gap; bar 12 is still live.
    return check_restart("17 calls, gap 50", 17, 50, [](int b) {
        if (b == 6) return 20.0;
        if (b == 12) return 40.0;
        return rising(b);
    });
}

bool check_sparse_ticks() {
    const char* row = "sparse ticks";
    PineFixedLowest site(3);
    bool ok = true;
    for (int bar = 0; bar <= 13; ++bar) {
        BarContextScope scope(bar, 0);
        auto check = [&](const char* tick, double expected, double actual) {
            if (!expect_low(row, tick, bar, expected, actual)) ok = false;
        };
        if (bar == 0) check("warmup", na<double>(), site.compute(4.0));
        if (bar == 2) check("second call", 4.0, site.compute(9.0));
        if (bar == 5) {
            // expectation corrected: TradingView, measured 2026-12-02, returns the extremum of the call's own last 3 non-na values
            check("first tick", 4.0, site.compute(na<double>()));
            check("lower tick", 1.0, site.recompute(1.0));
            check("final tick", 4.0, site.recompute(10.0));
        }
        if (bar == 6) check("oldest call expires", 8.0, site.compute(8.0));
        if (bar == 8) check("na call", 8.0, site.compute(na<double>()));
        if (bar == 9) check("after na", 8.0, site.compute(12.0));
        if (bar == 13) check("first tick on a new bar", 8.0, site.recompute(14.0));
    }
    if (ok) std::printf("PASS %s\n", row);
    return ok;
}

// Six consecutive calls followed by 21 more. A longer length can reach
// back across the gap even after a shorter length has excluded those calls.
bool check_series_calls() {
    SeriesLowest low;
    SeriesHighest high;
    SeriesLowestBars low_bar;
    SeriesHighestBars high_bar;
    bool ok = true;
    std::deque<int> calls;
    const auto source = [](int b) { return b == 30 ? na<double>() : rising(b); };
    for (int bar = 0; bar <= 40; ++bar) {
        BarContextScope scope(bar, 0);
        if (bar >= 6 && bar < 20) continue;
        calls.push_back(bar);
        const int n = 8 + bar % 5;
        const auto tick = [&](int length, double src, bool again) {
            double best = na<double>(), offset = na<double>();
            // Only the current call can still change.
            int used = 0;
            for (auto it = calls.rbegin(); it != calls.rend() && used < length; ++it) {
                const double v = *it == bar ? src : source(*it);
                if (is_na(v)) continue;
                ++used;
                // expectation corrected: -21 -> 0 on the tied tick of bar 25, because rule 3 (measured 2026-12-03) picks 25 over 4.
                if (is_na(best) || v < best) { best = v; offset = *it - bar; }
            }
            // expectation corrected: na -> 100/-100 with offsets to bar 0 on bars 20..24,
            // because, measured on TradingView with owned scripts (2026-12-02), the window
            // uses the available calls after chart warmup.
            if (bar < length - 1) best = offset = na<double>();
            if (!expect_low("series calls", "lowest", bar, best,
                            again ? low.recompute(src, length) : low.compute(src, length))) ok = false;
            if (!expect_low("series calls", "highest", bar, -best,
                            again ? high.recompute(-src, length) : high.compute(-src, length))) ok = false;
            if (!expect_low("series calls", "lowestbars", bar, offset,
                            again ? low_bar.recompute(src, length) : low_bar.compute(src, length))) ok = false;
            if (!expect_low("series calls", "highestbars", bar, offset,
                            again ? high_bar.recompute(-src, length) : high_bar.compute(-src, length))) ok = false;
        };
        if (bar == 25) {
            tick(n, 1.0, false);
            tick(n + 1, na<double>(), true);
            tick(n, rising(4), true);   // tie with the oldest member on bar 4
        }
        tick(n, source(bar), bar == 25);
    }
    if (calls.size() != 27) {
        std::fprintf(stderr, "NOT COMPARED series calls: expected 27 calls, got %zu\n", calls.size());
        return false;
    }
    return ok;
}

bool check_fixed_offsets() {
    PineFixedLowest low(kLength);
    PineFixedHighest high(kLength);
    PineFixedLowestBars low_bar(kLength);
    PineFixedHighestBars high_bar(kLength);
    // expectation corrected: -13 -> -8 on bar 16, because rule 3 (measured 2026-12-03) picks bar 8 over 3.
    // expectation corrected: -14 -> -9 on the missing tick of 17, because rule 3 (measured 2026-12-03) still picks 8.
    bool ok = true;
    int visits = 0;
    std::deque<int> calls;
    const auto value = [](int b) {
        if (b == 19) return na<double>();
        return b == 8 ? 40.0 : low_at(b);
    };
    for (int bar = 0; bar <= kLastBar; ++bar) {
        BarContextScope scope(bar, 0);
        if (bar >= 12 && bar <= 15) continue;
        ++visits;
        const auto tick = [&](double src, bool again) {
            double best = na<double>(), offset = na<double>();
            auto window = calls;
            if (!is_na(src)) window.push_back(bar);
            if (window.size() > kLength) window.pop_front();
            if (bar >= kLength - 1) {
                for (int b : window) {
                    const double v = b == bar ? src : value(b);
                    if (is_na(best) || v <= best) {
                        best = v;
                        offset = b - bar;
                    }
                }
            }
            if (!expect_low("fixed offsets", "lowest", bar, best,
                            again ? low.recompute(src) : low.compute(src))) ok = false;
            if (!expect_low("fixed offsets", "highest", bar, -best,
                            again ? high.recompute(-src) : high.compute(-src))) ok = false;
            if (!expect_low("fixed offsets", "lowestbars", bar, offset,
                            again ? low_bar.recompute(src) : low_bar.compute(src))) ok = false;
            if (!expect_low("fixed offsets", "highestbars", bar, offset,
                            again ? high_bar.recompute(-src) : high_bar.compute(-src))) ok = false;
        };
        if (bar == 17) {
            tick(1.0, false);
            tick(na<double>(), true);
        }
        tick(value(bar), bar == 17);
        if (!is_na(value(bar))) calls.push_back(bar);
        if (calls.size() > kLength) calls.pop_front();
    }
    if (visits != 22) {
        std::fprintf(stderr, "NOT COMPARED fixed offsets: expected 22 calls, got %d\n", visits);
        return false;
    }
    return ok;
}

bool check_fourth_call_na() {
    PineFixedLowest low(3);
    bool ok = true;
    int visits = 0;
    std::deque<double> present;
    for (int bar = 0; bar <= 110; ++bar) {
        BarContextScope scope(bar, 0);
        if (bar % 2 != 0) continue;
        const double src = ++visits % 4 == 0 ? na<double>() : rising(bar);
        if (!is_na(src)) present.push_back(src);
        if (present.size() > 3) present.pop_front();
        const double best = bar < 2 ? na<double>() : present.front();
        if (!expect_low("every fourth call na", "lowest", bar, best, low.compute(src))) ok = false;
    }
    if (visits != 56) {
        std::fprintf(stderr, "NOT COMPARED fourth call na: expected 56 calls, got %d\n", visits);
        return false;
    }
    return ok;
}

bool check_every_bar_na() {
    const auto every = [](int) { return true; };
    const auto source = [](int bar) {
        constexpr double values[] = {4, 9, 2, 7, 1, 5, 8};
        return bar % 4 == 0 ? na<double>() : values[bar % 7];
    };
    const bool low = check_schedule<PineFixedLowest>("every bar with na, lowest", 5, false, 364, 365,
                                            every, source);
    const bool high = check_schedule<PineFixedHighest>("every bar with na, highest", 5, true, 364, 365,
                                              every, source);
    return low && high;
}

struct SeriesReading {
    int bar, length;
    double source, low, high, low_offset, high_offset;
};

template<std::size_t N>
bool check_series_readings(const char* row, const SeriesReading (&calls)[N]) {
    pineforge::source::SeriesLowest low;
    pineforge::source::SeriesHighest high;
    pineforge::source::SeriesLowestBars low_bar;
    pineforge::source::SeriesHighestBars high_bar;
    bool ok = true;
    for (const SeriesReading& call : calls) {
        BarContextScope scope(call.bar, 0);
        const auto check = [&](const char* site, double expected, double actual) {
            if (!expect_low(row, site, call.bar, expected, actual)) ok = false;
        };
        check("lowest", call.low, low.compute(call.source, call.length));
        check("highest", call.high, high.compute(call.source, call.length));
        check("lowestbars", call.low_offset, low_bar.compute(call.source, call.length));
        check("highestbars", call.high_offset, high_bar.compute(call.source, call.length));
    }
    return ok;
}

bool check_late_series_calls() {
    // The chart is warm before the first call. No call has a full window.
    constexpr SeriesReading calls[] = {
        {20,  8,  9, 9,  9,   0,  0},
        {24,  9,  4, 4,  9,   0, -4},
        {31, 10, 13, 4, 13,  -7,  0},
        {37, 11,  6, 4, 13, -13, -6},
    };
    return check_series_readings("late series calls", calls);
}

bool check_sparse_tied_offsets() {
    struct Call {
        int bar, length;
        double source;
        int fixed_high, fixed_low, series_high, series_low;
    };
    constexpr Call calls[] = {
        {10, 4,   12,   0,   0,  0,   0},
        {13, 3,    9,  -3,   0, -3,   0},
        {16, 2,    6,  -6,   0, -3,   0},
        {21, 2,    9, -11,  -5,  0,  -5},
        // expectation corrected: -12 -> -4 for both highs, because rule 3 (measured 2026-12-03) picks bar 21 over 13.
        {25, 4, -0.0,  -4,   0, -4,   0},
        {28, 3,    4,  -7,  -3, -7,  -3},
        // expectation corrected: -7 -> 0 for the fixed low, because rule 3 (measured 2026-12-03) picks bar 32 over 25.
        {32, 2, +0.0, -11,   0, -4,   0},
        // expectation corrected: -12 -> -5 for both lows, because rule 3 (measured 2026-12-03) still picks bar 32.
        {37, 4,    5,   0,  -5,  0,  -5},
        {43, 3,    7,   0, -11,  0, -11},
    };
    PineFixedHighestBars fixed_high(4);
    PineFixedLowestBars fixed_low(4);
    SeriesHighestBars series_high;
    SeriesLowestBars series_low;
    PineFixedLowest fixed_value(4);
    SeriesLowest series_value;
    bool ok = true;
    for (const Call& call : calls) {
        BarContextScope scope(call.bar, 0);
        const auto check = [&](const char* site, int expected, double actual) {
            if (!expect_low("sparse tied offsets", site, call.bar, expected, actual)) ok = false;
        };
        check("fixed highestbars", call.fixed_high, fixed_high.compute(call.source));
        check("fixed lowestbars", call.fixed_low, fixed_low.compute(call.source));
        check("series highestbars", call.series_high, series_high.compute(call.source, call.length));
        check("series lowestbars", call.series_low, series_low.compute(call.source, call.length));
        const double fixed = fixed_value.compute(call.source);
        const double series = series_value.compute(call.source, call.length);
        if (call.bar >= 32) {
            check("fixed lowest", 0, fixed);
            check("series lowest", 0, series);
            // expectation corrected: 1 -> 0 on 32 (fixed) and 37 (both), because rule 3 (measured 2026-12-03) picks +0.
            check("fixed lowest sign bit", 0, std::signbit(fixed));
            check("series lowest sign bit", 0, std::signbit(series));
        }
    }
    return ok;
}

struct TieReading {
    int bar, length, fixed, series;
};

template<class Schedule, std::size_t N>
bool check_tied_site(const char* row, Schedule calls, const TieReading (&readings)[N],
                     int na_bar = -1) {
    PineFixedHighestBars fixed_high(kLength);
    PineFixedLowestBars fixed_low(kLength);
    SeriesHighestBars series_high;
    SeriesLowestBars series_low;
    bool ok = true;
    int bar = 0;
    for (const TieReading& r : readings) {
        if (!calls(r.bar)) {
            std::fprintf(stderr, "NOT COMPARED %s, bar %d: expected a call, got none\n", row, r.bar);
            return false;
        }
        for (; bar <= r.bar; ++bar) {
            if (!calls(bar)) continue;
            BarContextScope scope(bar, 0);
            double value = bar == 3 || bar == 8 || bar == 12 ? 9.0 : 1.0;
            if (bar == na_bar) value = na<double>();
            const int length = bar == r.bar ? r.length : kLength;
            const double fixed_high_offset = fixed_high.compute(value);
            const double fixed_low_offset = fixed_low.compute(-value);
            const double series_high_offset = series_high.compute(value, length);
            const double series_low_offset = series_low.compute(-value, length);
            if (bar != r.bar) continue;
            if (!expect_low(row, "fixed highestbars", bar, r.fixed, fixed_high_offset)) ok = false;
            if (!expect_low(row, "fixed lowestbars", bar, r.fixed, fixed_low_offset)) ok = false;
            if (!expect_low(row, "series highestbars", bar, r.series, series_high_offset)) ok = false;
            if (!expect_low(row, "series lowestbars", bar, r.series, series_low_offset)) ok = false;
        }
    }
    return ok;
}

bool check_tied_sites() {
    // Equal highs on bars 3, 8 and 12 are equal lows when negated.
    constexpr TieReading every_bar[] = {
        {11,  9, -3, -3},
        {12,  5,  0,  0},
        {13, 10, -1, -1},
        {16, 10, -4, -4},
    };
    constexpr TieReading skip_six[] = {
        // expectation corrected: -8 -> -3 at both lengths, because rule 3 (measured 2026-12-03) picks bar 8 over 3.
        {11,  9, -3, -3},
        // expectation corrected: -9 -> 0 (fixed), -4 -> 0 (series), because rule 3 (measured 2026-12-03) picks bar 12.
        {12,  5,  0,  0},
        // expectation corrected: -10 -> -1 at both lengths, because rule 3 (measured 2026-12-03) picks bar 12 over 3.
        {13, 10, -1, -1},
        // expectation corrected: -8 -> -4 at both lengths, because rule 3 (measured 2026-12-03) picks bar 12 over 8.
        {16, 10, -4, -4},
    };
    // expectation corrected: -9 -> 0 (fixed), -4 -> 0 (series) at both sites, because rule 3 (measured 2026-12-03) picks 12.
    constexpr TieReading after_gap[] = {{12, 5, 0, 0}};
    const auto every = [](int) { return true; };
    const bool full = check_tied_site("every bar", every, every_bar);
    const bool skipped = check_tied_site("one skipped bar", [](int b) { return b != 6; }, skip_six);
    const bool late = check_tied_site("first call on bar 3", [](int b) { return b >= 3; }, after_gap);
    const bool missing = check_tied_site("na on bar 1", every, after_gap, 1);
    return full && skipped && late && missing;
}

bool check_series_history() {
    const double missing = na<double>();
    // Bar, length, source, low, high, offset to low, offset to high.
    const SeriesReading new_length[] = {
        {0, 2,   3, missing, missing, missing, missing},
        {1, 2,  13,   3, 13, -1,  0},
        {2, 2, -11, -11, 13,  0, -1},
        {3, 2,   6, -11,  6, -1,  0},
        {4, 2,   8,   6,  8, -1,  0},
        {5, 5,   2, -11, 13, -3, -4},  // The raising call sees bars 1 through 5.
        {6, 5,   4, -11,  8, -4, -2},
        {7, 5,   5,   2,  8, -2, -3},
        {8, 5,   1,   1,  8,  0, -4},
    };
    const SeriesReading restored_length[] = {
        {0, 6,  4, missing, missing, missing, missing},
        {1, 6,  0, missing, missing, missing, missing},
        {3, 6, -8, missing, missing, missing, missing},
        {4, 6, 12, missing, missing, missing, missing},
        {5, 6,  6, -8, 12, -2, -1},
        {6, 2,  7,  6,  7, -1,  0},
        {7, 2,  5,  5,  7,  0, -1},
        {8, 6,  9, -8, 12, -5, -4},  // Both extremes re-enter on this call.
    };
    const SeriesReading missing_source[] = {
        {0, 3,      -8, missing, missing, missing, missing},
        {1, 3,      12, missing, missing, missing, missing},
        {2, 3,       5, -8, 12, -2, -1},
        {3, 3, missing, -8, 12, -3, -2},
        {4, 3, missing, -8, 12, -4, -3},
        {5, 3,       2,  2, 12,  0, -4},
        {6, 3,       7,  2,  7, -1,  0},
    };
    const SeriesReading ties_after_skip[] = {
        {0, 4, 14, missing, missing, missing, missing},
        {1, 4, -3, missing, missing, missing, missing},
        {3, 4,  9, -3, 14, -2, -3},
        {4, 4, -3, -3, 14,  0, -4},  // Newest low ties the cached low.
        {5, 4,  9, -3,  9, -1,  0},  // High on bar 0 expires; bars 3 and 5 tie.
        {6, 2, -3, -3,  9,  0, -1},
        {7, 5,  6, -3,  9, -1, -2},  // Older equal values re-enter beside both winners.
    };
    const bool raised = check_series_readings("new largest length", new_length);
    const bool restored = check_series_readings("return to a longer length", restored_length);
    const bool gaps = check_series_readings("missing sources take no slot", missing_source);
    const bool tied = check_series_readings("ties after a skipped bar", ties_after_skip);
    return raised && restored && gaps && tied;
}

bool check_late_pin(const char* row, const SeriesReading (&calls)[8]) {
    const int length = calls[0].length;
    PineFixedHighest high(length);
    PineFixedLowest low(length);
    PineFixedHighestBars high_bar(length);
    PineFixedLowestBars low_bar(length);
    bool ok = check_series_readings(row, calls);
    for (const SeriesReading& call : calls) {
        BarContextScope scope(call.bar, 0);
        const auto check = [&](const char* site, double expected, double actual) {
            if (!expect_low(row, site, call.bar, expected, actual)) ok = false;
        };
        check("fixed highest", call.high, high.compute(call.source));
        check("fixed lowest", call.low, low.compute(call.source));
        check("fixed highestbars", call.high_offset, high_bar.compute(call.source));
        check("fixed lowestbars", call.low_offset, low_bar.compute(call.source));
    }
    return ok;
}

bool check_late_first_call_pins() {
    // pins: a late first call reads the calls so far (measured 2026-12-03)
    constexpr SeriesReading rising[] = {
        {50, 5,  2, 2,  2,  0, 0},
        {51, 5,  4, 2,  4, -1, 0},
        {52, 5,  6, 2,  6, -2, 0},
        {53, 5,  8, 2,  8, -3, 0},
        {54, 5, 10, 2, 10, -4, 0},
        {55, 5, 12, 4, 12, -4, 0},
        {56, 5, 14, 6, 14, -4, 0},
        {57, 5, 16, 8, 16, -4, 0},
    };
    constexpr SeriesReading falling[] = {
        {50, 5, 25, 25, 25, 0,  0},
        {51, 5, 21, 21, 25, 0, -1},
        {52, 5, 18, 18, 25, 0, -2},
        {53, 5, 14, 14, 25, 0, -3},
        {54, 5, 11, 11, 25, 0, -4},
        {55, 5,  7,  7, 21, 0, -4},
        {56, 5,  3,  3, 18, 0, -4},
        {57, 5, -2, -2, 14, 0, -4},
    };
    // No winning tie here: tied extremes are pinned by the rule 3 rows above.
    constexpr SeriesReading mixed[] = {
        {50, 5,  9,  9,  9,  0,  0},
        {51, 5, 12,  9, 12, -1,  0},
        {52, 5, -4, -4, 12,  0, -1},
        {53, 5,  9, -4, 12, -1, -2},
        {54, 5,  7, -4, 12, -2, -3},
        {55, 5,  3, -4, 12, -3, -4},
        {56, 5,  6, -4,  9, -4, -3},
        {57, 5,  1,  1,  9,  0, -4},
    };
    const bool rising_ok = check_late_pin("late rising", rising);
    const bool falling_ok = check_late_pin("late falling", falling);
    const bool mixed_ok = check_late_pin("late mixed with an interior tie", mixed);
    return rising_ok && falling_ok && mixed_ok;
}

}  // namespace

int main() {
    const bool runs_ok = check_position_runs(nullptr);
    PineFixedLowest twin(kLength);
    const bool twin_ok = check_position_runs(&twin);
    const bool control_ok = check_every_bar();
    const bool cadence13 = check_cadence13();
    const bool cadence9 = check_cadence9();
    const bool period49 = check_period49("period 49", 47, 34);
    const bool four_skip = check_period49("period 49 four skips", 44, 28);
    const bool long_restart = check_long_restart();
    const bool gap4 = check_restart("12 calls, gap 4", 12, 4, rising);
    const bool gap11 = check_restart("6 calls, gap 11", 6, 11, rising);
    const bool ticks = check_sparse_ticks();
    const bool varying = check_series_calls();
    const bool offsets = check_fixed_offsets();
    const bool fourth = check_fourth_call_na();
    const bool daily = check_every_bar_na();
    const bool late = check_late_series_calls();
    const bool ties = check_sparse_tied_offsets();
    const bool site_ties = check_tied_sites();
    const bool history = check_series_history();
    const bool late_pins = check_late_first_call_pins();
    return runs_ok && twin_ok && control_ok && cadence13 && cadence9 && period49
        && four_skip && long_restart && gap4 && gap11 && ticks && varying && offsets && fourth
        && daily && late && ties && site_ties && history && late_pins ? 0 : 1;
}
