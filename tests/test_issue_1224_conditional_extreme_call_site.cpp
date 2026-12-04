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
// Warmup uses chart bars; only a call can contribute a source value. Derived
// from the September pins (include/pineforge/ta.hpp :193-199) on the site's
// executions: an na call answers na and drops every older value, so the walk
// stops at the newest na call.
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
                if (is_na(v)) break;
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
        // Changed expectations, per the September pins (include/pineforge/ta.hpp
        // :193-199) on the site's executions (length 3, lowest):
        //   bar 5, na tick:  an na input answers na                    (was 4)
        //   bar 5, 1 tick:   the tick replaces the na; 1 < 4           -> 1
        //   bar 5, 10 tick:  executions {4, 9, 10}                     -> 4
        //   bar 6:           the 4 is three executions old: {9, 10, 8} -> 8
        //   bar 8, na:       an na input answers na                    (was 8)
        //   bar 9:           the na dropped the older values: {12}     (was 8)
        //   bar 13:          {12, 14}                                  (was 8)
        if (bar == 5) {
            check("first tick", na<double>(), site.compute(na<double>()));
            check("lower tick", 1.0, site.recompute(1.0));
            check("final tick", 4.0, site.recompute(10.0));
        }
        if (bar == 6) check("oldest call expires", 8.0, site.compute(8.0));
        if (bar == 8) check("na call", na<double>(), site.compute(na<double>()));
        if (bar == 9) check("after na", 12.0, site.compute(12.0));
        if (bar == 13) check("first tick on a new bar", 12.0, site.recompute(14.0));
    }
    if (ok) std::printf("PASS %s\n", row);
    return ok;
}

// Six consecutive calls followed by 21 more, with a length that changes on
// every call. Changed expectations: main's series behaviour
// (SeriesWindowExtreme::update, "Fitted with no mismatch on 5,647 recorded
// calls of 35 call sites"). The window is the last `length` BARS; bars 6-19
// hold bar 5's 105. Lowest of the source 100 + bar (the highest forms get
// the negated source, so their values are negated and their offsets equal):
//   bars 0-5:    na / na, bar_index < length - 1
//   bar 20:      the cache {100, bar 0} has aged; a rescan of bars 13-20 finds
//                105 first on bar 13: 105 / -7
//   bars 21-24:  each longer length adds one older bar, 105 again, so the
//                cache stays on bar 13: 105 / -8, -9, -10, -11
//   bar 25:      ticks 1 (length 8), na (length 9), 104 (length 8) answer
//                1 / 0, na / 0 and 104 / 0; the last tick 125 finds the cache
//                aged and rescans bars 18-25: 105 / -7
//   bars 26-29:  105 on bar 18: -8, -9, -10, -11
//   bar 30:      an na source: na / 0, and the cache is dropped
//   bar 31:      length 9 > 8 walks the one bar it adds, bar 23, into the
//                empty cache: 123 / -8
//   bars 32-34:  123 on bar 23: -9, -10, -11
//   bar 35:      length 8, the cache has aged; the rescan of bars 28-35
//                restarts after the na on bar 30: 131 / -4
//   bar 36:      length 9 adds bar 28, whose 128 is below 131: 128 / -8
//   bars 37-39:  128 on bar 28: -9, -10, -11
//   bar 40:      length 8, aged; the rescan of bars 33-40: 133 / -7
// Before: the last `length` CALLS with the newest tie (bar 20: 100 / -20).
bool check_series_calls() {
    const double none = na<double>();
    struct Reading { double low, offset; };
    const auto reading = [none](int bar) -> Reading {
        if (bar < 20) return {none, none};
        if (bar <= 24) return {105.0, 13.0 - bar};
        if (bar <= 29) return {105.0, 18.0 - bar};
        if (bar == 30) return {none, 0.0};
        if (bar <= 34) return {123.0, 23.0 - bar};
        if (bar == 35) return {131.0, -4.0};
        if (bar <= 39) return {128.0, 28.0 - bar};
        return {133.0, -7.0};
    };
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
        const auto tick = [&](int length, double src, bool again, Reading expected) {
            const double best = expected.low, offset = expected.offset;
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
            tick(n, 1.0, false, {1.0, 0.0});               // 1 is below every held value
            tick(n + 1, na<double>(), true, {none, 0.0});  // an na source: na with offset 0
            tick(n, rising(4), true, {104.0, 0.0});        // 104 is below the cached 105
        }
        tick(n, source(bar), bar == 25, reading(bar));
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
    // Changed expectations, per the September pins (include/pineforge/ta.hpp
    // :193-199) on the site's executions (length 10; bars 12-15 are skipped,
    // bar 19 is na, bars 3 and 8 hold 40, bar 1 holds 20). Lowest / lowestbars
    // (the highest forms get the negated source: negated values, equal offsets):
    //   bars 0-8:   na, chart warmup
    //   bars 9-10:  the cached 20 of bar 1: offsets -8, -9
    //   bar 11:     bar 1 is ten executions old; the rescan of bars 2-11 finds
    //               40 on bars 3 and 8 and the oldest wins: 40 / -8
    //   bar 16:     the cache stays on bar 3: 40 / -13            (was -8)
    //   bar 17:     tick 1 answers 1 / 0; the na tick answers na  (was 40 / -9);
    //               the last tick finds bar 3 ten executions old and rescans
    //               bars 4-11, 16, 17: 40 on bar 8: 40 / -9
    //   bar 18:     40 / -10
    //   bar 19:     an na input answers na                        (was 40 / -11)
    //   bars 20-25: the na dropped the older values: 120 of bar 20,
    //               offsets 0 to -5                               (was 40 / -12 at bar 20)
    bool ok = true;
    int visits = 0;
    const double none = na<double>();
    struct Reading { double low, offset; };
    const auto reading = [none](int bar) -> Reading {
        if (bar < 9) return {none, none};
        if (bar <= 10) return {20.0, 1.0 - bar};
        if (bar == 11) return {40.0, -8.0};
        if (bar == 16) return {40.0, -13.0};
        if (bar <= 18) return {40.0, 8.0 - bar};
        if (bar == 19) return {none, none};
        return {120.0, 20.0 - bar};
    };
    const auto value = [](int b) {
        if (b == 19) return na<double>();
        return b == 8 ? 40.0 : low_at(b);
    };
    for (int bar = 0; bar <= kLastBar; ++bar) {
        BarContextScope scope(bar, 0);
        if (bar >= 12 && bar <= 15) continue;
        ++visits;
        const auto tick = [&](double src, bool again, Reading expected) {
            const double best = expected.low, offset = expected.offset;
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
            tick(1.0, false, {1.0, 0.0});
            tick(na<double>(), true, {none, none});
        }
        tick(value(bar), bar == 17, reading(bar));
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
        // Changed expectation, per the September pins (include/pineforge/ta.hpp
        // :193-199) on the site's executions: every fourth call is na, answers
        // na and drops the older values, so the low is the first value since it.
        //   bars 0, 2, 4:  na (warmup), 100, 100
        //   bar 6 (na):    na            (was 100)
        //   bars 8, 10, 12: 108, 108, 108 (was 102, 104, 108)
        //   bar 14 (na):   na            (was 108)
        if (is_na(src)) present.clear();
        else present.push_back(src);
        const double best = bar < 2 || present.empty() ? na<double>() : present.front();
        if (!expect_low("every fourth call na", "lowest", bar, best, low.compute(src))) ok = false;
    }
    if (visits != 56) {
        std::fprintf(stderr, "NOT COMPARED fourth call na: expected 56 calls, got %d\n", visits);
        return false;
    }
    return ok;
}

// Changed expectations through check_schedule's walk, per the September pins
// (include/pineforge/ta.hpp :193-199, pin-lowest-na-everybar 20/20). Length 5,
// inputs na, 9, 2, 7, na, 5, 8, 4, na, 2, 7, 1, na on bars 0-12:
//   bar:      0-3  4   5  6  7  8   9  10  11  12
//   lowest:   na   na  5  5  4  na  2  2   1   na
//   highest:  na   na  5  8  8  na  2  7   7   na
// The old walk skipped the na bars and read the last five present inputs.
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
    // The chart is warm before the first call. Changed expectations: main's
    // series behaviour (SeriesWindowExtreme::update, "Fitted with no mismatch
    // on 5,647 recorded calls of 35 call sites"). The site first executes
    // after the context's first bar, so a call whose length exceeds every
    // earlier length drops the cache and walks only the bars the longer
    // window adds; held bars: 20-23 hold 9, 24-30 hold 4, 31-36 hold 13.
    //   bar 20, length 8:  the only member is 9: 9 / 9, offsets 0 / 0
    //   bar 24, length 9:  the added bar 16 is before the first execution, so
    //                      the cache stays empty and the call answers its
    //                      source: 4 / 4, offsets 0 / 0      (high was 9 / -4)
    //   bar 31, length 10: the added bar 22 holds 9; 13 is above it:
    //                      low 9 / -9, high 13 / 0           (low was 4 / -7)
    //   bar 37, length 11: the added bar 27 holds 4; 6 is above it:
    //                      low 4 / -10, high 6 / 0           (was 4 / -13, 13 / -6)
    constexpr SeriesReading calls[] = {
        {20,  8,  9, 9,  9,   0,  0},
        {24,  9,  4, 4,  4,   0,  0},
        {31, 10, 13, 9, 13,  -9,  0},
        {37, 11,  6, 4,  6, -10,  0},
    };
    return check_series_readings("late series calls", calls);
}

bool check_sparse_tied_offsets() {
    struct Call {
        int bar, length;
        double source;
        int fixed_high, fixed_low, series_high, series_low;
    };
    // Changed expectations. Columns: bar, series length, source, fixed
    // highestbars, fixed lowestbars, series highestbars, series lowestbars.
    // Fixed (length 4), per the September pins (include/pineforge/ta.hpp
    // :193-199) on the site's executions; the compare is strict, so an equal
    // value never takes the cache and a rescan keeps the oldest:
    //   high: 12 of bar 10 is cached for four executions (0, -3, -6, -11);
    //         bar 25 rescans {9, 6, 9, -0}: the older 9, bar 13: -12 (was -4);
    //         bar 28 rescans {6, 9, -0, 4}: bar 21: -7; bar 32: -11;
    //         bar 37 rescans {-0, 4, +0, 5}: 0; bar 43: 7 is new: 0.
    //   low:  12, 9, 6 are each new (0, 0, 0); bar 21: 6 of bar 16: -5;
    //         bar 25: -0 is new: 0; bar 28: -3; bar 32: +0 is not below -0,
    //         bar 25 stays: -7 (was 0); bar 37: -12 (was -5); bar 43 rescans
    //         {4, +0, 5, 7}: +0 of bar 32: -11.
    // Series, main's behaviour (SeriesWindowExtreme::update, "Fitted with no
    // mismatch on 5,647 recorded calls of 35 call sites"): the window is the
    // last `length` BARS and a skipped bar holds the last source, so a rescan
    // finds the oldest held bar:
    //   high: bar 13 (3 bars: 12, 12, 9): bar 11: -2 (was -3); bar 16 (9, 6):
    //         -1 (was -3); bar 21 (6, 9): 0; bar 25 (9, 9, 9, -0): bar 22: -3
    //         (was -4); bar 28 (-0, -0, 4): 0 (was -7); bar 32 (4, +0): -1
    //         (was -4); bar 37: 5 is new: 0; bar 43: 7 is new: 0.
    //   low:  bars 10, 13, 16: new lows: 0; bar 21 (6, 9): bar 20: -1 (was -5);
    //         bar 25: -0 is new: 0; bar 28 (-0, -0, 4): bar 26: -2 (was -3);
    //         bar 32 (4, +0): 0; bar 37 (+0, +0, +0, 5): bar 34: -3 (was -5);
    //         bar 43 (5, 5, 7): bar 41: -2 (was -11).
    constexpr Call calls[] = {
        {10, 4,   12,   0,   0,  0,   0},
        {13, 3,    9,  -3,   0, -2,   0},
        {16, 2,    6,  -6,   0, -1,   0},
        {21, 2,    9, -11,  -5,  0,  -1},
        {25, 4, -0.0, -12,   0, -3,   0},
        {28, 3,    4,  -7,  -3,  0,  -2},
        {32, 2, +0.0, -11,  -7, -1,   0},
        {37, 4,    5,   0, -12,  0,  -3},
        {43, 3,    7,   0, -11,  0,  -2},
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
            // Changed expectations, same sources. Fixed: the cached -0 of bar
            // 25 stays on bars 32 and 37 (sign bit 1, was 0) and bar 43
            // rescans to the +0 of bar 32. Series: +0 on bars 32 and 37; on
            // bar 43 its three bars hold 5, 5, 7, so the low is 5 (was 0).
            check("fixed lowest", 0, fixed);
            check("series lowest", call.bar == 43 ? 5 : 0, series);
            check("fixed lowest sign bit", call.bar == 43 ? 0 : 1, std::signbit(fixed));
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
    // Equal highs on bars 3, 8 and 12 are equal lows when negated. Changed
    // expectations; columns: bar, series length on that bar, fixed, series.
    // Fixed (length 10), per the September pins (include/pineforge/ta.hpp
    // :193-199): the compare is strict, so bar 3 keeps the cache until it is
    // ten executions old, then the rescan keeps the oldest equal value, bar 8.
    //   every bar:        bar 11: 3 - 11 = -8; bar 12: -9; bar 13 rescans
    //                     bars 4-13: 8 - 13 = -5; bar 16: -8
    //   bar 6 skipped:    one execution fewer, so bar 3 still holds on bar 13:
    //                     -8, -9, -10; bar 14 rescans, so bar 16: 8 - 16 = -8
    //   first call on bar 3, and na on bar 1: bar 3 holds on bar 12: -9
    // Series, main's behaviour (SeriesWindowExtreme::update, "Fitted with no
    // mismatch on 5,647 recorded calls of 35 call sites"), last `length` BARS:
    //   bar 11, length 9:  bar 3 is 8 bars old, the cache stays: -8
    //   bar 12, length 5:  bar 3 has aged; the rescan of bars 8-12 keeps the
    //                      oldest 9, bar 8: -4
    //   bar 13, length 10: the bars the longer window adds (4-8) hold no
    //                      higher value: bar 8: -5
    //   bar 16, length 10: bar 8: -8
    // Before: -3, 0, -1, -4 in both columns (the newest tie).
    constexpr TieReading every_bar[] = {
        {11,  9, -8, -8},
        {12,  5, -9, -4},
        {13, 10, -5, -5},
        {16, 10, -8, -8},
    };
    constexpr TieReading skip_six[] = {
        {11,  9,  -8, -8},
        {12,  5,  -9, -4},
        {13, 10, -10, -5},
        {16, 10,  -8, -8},
    };
    // Before: 0 in both columns.
    constexpr TieReading after_gap[] = {{12, 5, -9, -4}};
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
    // Changed expectations: main's series behaviour (SeriesWindowExtreme::
    // update, "Fitted with no mismatch on 5,647 recorded calls of 35 call
    // sites"). An na source answers na with the offset 0 and drops the cache;
    // the next present source rescans, and the na bars reset the walk:
    //   bars 3, 4 (na): na / na, offsets 0 / 0  (was -8 / 12 with -3 / -2, -4 / -3)
    //   bar 5:          only 2 is newer than the na bars: 2 / 2, offsets 0 / 0
    //                                           (high was 12 / -4)
    //   bar 6:          {2, 7}: low 2 / -1, high 7 / 0
    const SeriesReading missing_source[] = {
        {0, 3,      -8, missing, missing, missing, missing},
        {1, 3,      12, missing, missing, missing, missing},
        {2, 3,       5, -8, 12, -2, -1},
        {3, 3, missing, missing, missing, 0, 0},
        {4, 3, missing, missing, missing, 0, 0},
        {5, 3,       2,  2,  2,  0,  0},
        {6, 3,       7,  2,  7, -1,  0},
    };
    // Changed expectations, same source. Bar 2 is skipped and holds bar 1's -3.
    //   bar 4: the low -3 ties the cached bar 1 and does not take it: -3 / -3
    //          (was 0); bar 0's 14 is four bars old, so the high rescans
    //          bars 1-4: 9 on bar 3: 9 / -1                 (was 14 / -4)
    //   bar 5: the low cache has aged; the rescan of bars 2-5 keeps the
    //          oldest -3, the held bar 2: -3 / -3 (was -1); the high 9 ties
    //          the cached bar 3: 9 / -2                     (was 0)
    const SeriesReading ties_after_skip[] = {
        {0, 4, 14, missing, missing, missing, missing},
        {1, 4, -3, missing, missing, missing, missing},
        {3, 4,  9, -3, 14, -2, -3},
        {4, 4, -3, -3,  9, -3, -1},
        {5, 4,  9, -3,  9, -3, -2},
        {6, 2, -3, -3,  9,  0, -1},
        {7, 5,  6, -3,  9, -1, -2},
    };
    const bool raised = check_series_readings("new largest length", new_length);
    const bool restored = check_series_readings("return to a longer length", restored_length);
    const bool gaps = check_series_readings("missing sources reset the window", missing_source);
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
    // A late first call reads the calls so far. Re-derived with no value
    // changed: the fixed rows per the September pins (include/pineforge/ta.hpp
    // :193-199), the series rows per main's SeriesWindowExtreme::update.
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
    // No winning tie here: tied extremes are covered by the tie rows above.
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
