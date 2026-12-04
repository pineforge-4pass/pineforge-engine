#include <cstdio>

#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/ta.hpp>

// A fixed-length extreme at a sparse call site against the series-length
// class at the same site. The two differ there, so each has its own table:
//
// * Fixed (the call window FirstCallBound builds): derived from the September
//   pins (include/pineforge/ta.hpp :193-199) on the site's executions. The
//   window is the site's last `length` executions; an na execution answers
//   na and drops every older one; the compare is strict, so the oldest equal
//   value wins; the offset is the winning call's chart bar.
// * Series: main's rules (SeriesWindowExtreme::update, "Fitted with no
//   mismatch on 5,647 recorded calls of 35 call sites"). The window is the
//   last `length` BARS; a bar the site skipped holds the last executed
//   source; an na bar resets the walk; an na source answers na with the
//   offset 0; the oldest equal bar wins.
//
// On a site that runs on every bar the two give the same values.

namespace {

namespace ta = pineforge::ta;
namespace source = pineforge::source;

constexpr int kLength = 5;
constexpr int kPeriods = 23;
constexpr int kBars = 9 * kPeriods;

// Even bars have decreasing highs, odd bars increasing lows. All are positive
// and distinct, so an offset identifies the chart bar that supplied the value.
double sample(int bar) {
    return bar % 2 == 0 ? 2.0 * kBars - bar : 1.0 + bar;
}

struct Reading {
    double value;
    double offset;
};

template <class Fixed>
struct Kind;
template <>
struct Kind<ta::Lowest> {
    static constexpr bool maximum = false;
    static constexpr bool offset = false;
};
template <>
struct Kind<ta::Highest> {
    static constexpr bool maximum = true;
    static constexpr bool offset = false;
};
template <>
struct Kind<ta::LowestBars> {
    static constexpr bool maximum = false;
    static constexpr bool offset = true;
};
template <>
struct Kind<ta::HighestBars> {
    static constexpr bool maximum = true;
    static constexpr bool offset = true;
};

template <class Fixed>
double pick(const Reading& reading) {
    return Kind<Fixed>::offset ? reading.offset : reading.value;
}

// The fixed table by rule: the site's last `length` executions, newest first
// up to an na one, then read oldest first with a strict compare.
template <class Called, class Input>
Reading fixed_reading(bool maximum, int length, int bar, Called called, Input input) {
    const double none = pineforge::na<double>();
    if (bar < length - 1) return {none, none};
    int member[16];
    int count = 0;
    for (int b = bar; b >= 0 && count < length; --b) {
        if (!called(b)) continue;
        if (pineforge::is_na(input(b))) break;
        member[count++] = b;
    }
    if (count == 0) return {none, none};
    Reading best{input(member[count - 1]), static_cast<double>(member[count - 1] - bar)};
    for (int i = count - 2; i >= 0; --i) {
        const double v = input(member[i]);
        if (maximum ? v > best.value : v < best.value)
            best = Reading{v, static_cast<double>(member[i] - bar)};
    }
    return best;
}

// The series table by rule: the last `length` bars, oldest first with a
// strict compare; a skipped bar holds the last executed source.
template <class Called, class Input>
Reading series_reading(bool maximum, int length, int bar, Called called, Input input) {
    const double none = pineforge::na<double>();
    if (bar < length - 1) return {none, none};
    if (pineforge::is_na(input(bar))) return {none, 0.0};
    Reading best{none, none};
    bool valid = false;
    for (int b = bar - length + 1; b <= bar; ++b) {
        if (b < 0) continue;
        int held = b;
        while (held >= 0 && !called(held)) --held;
        if (held < 0) {
            valid = false;   // before the site's first execution
            continue;
        }
        const double v = input(held);
        if (pineforge::is_na(v)) {
            valid = false;
            continue;
        }
        if (!valid || (maximum ? v > best.value : v < best.value)) {
            valid = true;
            best = Reading{v, static_cast<double>(b - bar)};
        }
    }
    return valid ? best : Reading{none, 0.0};
}

struct Row {
    const char* type;
    const char* path;
    int compared = 0;
    bool matches = true;

    void compare(int bar, double actual, double expected, const char* reference = "table") {
        ++compared;
        if (actual == expected || (pineforge::is_na(actual) && pineforge::is_na(expected))) return;
        if (matches)
            std::fprintf(stderr, "FAIL %s %s at bar %d: got %.17g, %s %.17g\n",
                         type, path, bar, actual, reference, expected);
        matches = false;
    }

    bool finish(int expected) const {
        if (compared != expected) {
            std::fprintf(stderr, "NOT COMPARED %s %s: %d comparisons, expected %d\n",
                         type, path, compared, expected);
            return false;
        }
        if (matches) std::printf("PASS %s %s: %d comparisons\n", type, path, compared);
        return matches;
    }
};

bool two_of_nine(int bar) { return bar % 9 <= 1; }

// The two rules on the two-of-nine schedule (length 5), worked by hand for
// the first five periods as value / offset. Calls: bar 0: 414, bar 1: 2,
// bar 9: 10, bar 10: 404, bar 18: 396, bar 19: 20, bar 27: 28, bar 28: 386,
// bar 36: 378, bar 37: 38.
//   bar        9        10        18        19        27        28        36        37
//   fixed low  2/-8     2/-9      2/-17     2/-18     10/-18    20/-9     20/-17    20/-18
//   fixed high 414/-9   414/-10   414/-18   404/-9    404/-17   404/-18   396/-18   386/-9
//   series low 2/-4     2/-4      396/0     20/0      20/-4     20/-4     378/0     38/0
//   series hi  10/0     404/0     404/-4    404/-4    28/0      386/0     386/-4    386/-4
// Fixed, bar 27: the executions are bars 9, 10, 18, 19, 27 (10, 404, 396, 20,
// 28), so the low is 10 of bar 9 and the high 404 of bar 10. Series, bar 27:
// bars 23-26 hold bar 19's 20 and bar 27 holds 28, so the low is 20 on the
// oldest held bar 23 and the high is 28 on bar 27.
bool check_hand_tables() {
    struct Hand {
        int bar;
        Reading fixed_low, fixed_high, series_low, series_high;
    };
    const Hand hands[] = {
        {9,  {2, -8},   {414, -9},  {2, -4},  {10, 0}},
        {10, {2, -9},   {414, -10}, {2, -4},  {404, 0}},
        {18, {2, -17},  {414, -18}, {396, 0}, {404, -4}},
        {19, {2, -18},  {404, -9},  {20, 0},  {404, -4}},
        {27, {10, -18}, {404, -17}, {20, -4}, {28, 0}},
        {28, {20, -9},  {404, -18}, {20, -4}, {386, 0}},
        {36, {20, -17}, {396, -18}, {378, 0}, {386, -4}},
        {37, {20, -18}, {386, -9},  {38, 0},  {386, -4}},
    };
    Row row{"hand tables", "two of nine"};
    for (const Hand& hand : hands) {
        const Reading fixed_low = fixed_reading(false, kLength, hand.bar, two_of_nine, sample);
        const Reading fixed_high = fixed_reading(true, kLength, hand.bar, two_of_nine, sample);
        const Reading series_low = series_reading(false, kLength, hand.bar, two_of_nine, sample);
        const Reading series_high = series_reading(true, kLength, hand.bar, two_of_nine, sample);
        row.compare(hand.bar, fixed_low.value, hand.fixed_low.value);
        row.compare(hand.bar, fixed_low.offset, hand.fixed_low.offset);
        row.compare(hand.bar, fixed_high.value, hand.fixed_high.value);
        row.compare(hand.bar, fixed_high.offset, hand.fixed_high.offset);
        row.compare(hand.bar, series_low.value, hand.series_low.value);
        row.compare(hand.bar, series_low.offset, hand.series_low.offset);
        row.compare(hand.bar, series_high.value, hand.series_high.value);
        row.compare(hand.bar, series_high.offset, hand.series_high.offset);
    }
    return row.finish(8 * 8);
}

enum class Site { sparse_direct, sparse_bound, every_bar };

template <class Fixed, class Series>
bool check_row(const char* type, Site site) {
    const bool sparse = site != Site::every_bar;
    const bool maximum = Kind<Fixed>::maximum;
    const char* path = site == Site::sparse_direct ? "sparse direct" :
                       site == Site::sparse_bound ? "sparse FirstCallBound" : "every-bar control";
    const char* series_path = site == Site::sparse_direct ? "sparse direct, series class" :
                              site == Site::sparse_bound ? "sparse FirstCallBound, series class"
                                                         : "every-bar control, series class";
    const auto called = [sparse](int bar) { return !sparse || two_of_nine(bar); };
    Fixed direct(kLength, ta::ExtremeWindow::CallWindow);
    source::FirstCallBound<Fixed> bound;
    const auto make = [] { return kLength; };
    Series series;
    Row fixed_row{type, path};
    Row series_row{type, series_path};
    int calls = 0;

    for (int bar = 0; bar < kBars; ++bar) {
        if (!called(bar)) continue;
        ++calls;
        ta::BarContextScope chart(bar, 0);
        const double value = sample(bar);
        const double got_series = series.compute(value, kLength);
        series_row.compare(bar, got_series,
                           pick<Fixed>(series_reading(maximum, kLength, bar, called, sample)),
                           "series table");
        // A sparse row reads the executions table. An every-bar row stays
        // equal to the series class.
        const double expected = sparse
            ? pick<Fixed>(fixed_reading(maximum, kLength, bar, called, sample)) : got_series;
        const char* reference = sparse ? "executions table" : "series";
        if (site != Site::sparse_bound) fixed_row.compare(bar, direct.compute(value), expected, reference);
        if (site != Site::sparse_direct)
            fixed_row.compare(bar, bound.compute(make, value), expected, reference);
    }

    const bool a = fixed_row.finish(sparse ? 2 * kPeriods : 2 * kBars);
    const bool b = series_row.finish(calls);
    return a && b;
}

template <class Fixed, class Series>
bool check_class(const char* type) {
    const bool direct = check_row<Fixed, Series>(type, Site::sparse_direct);
    const bool bound = check_row<Fixed, Series>(type, Site::sparse_bound);
    const bool control = check_row<Fixed, Series>(type, Site::every_bar);
    return direct && bound && control;
}

// One call in thirteen bars, length 10 (calls: bar 0: 414, bar 13: 14,
// bar 26: 388, bar 39: 40, bar 52: 362), as value / offset. Fixed: the
// September pins (include/pineforge/ta.hpp :193-199) on the site's last ten
// executions. Series: main's rules (SeriesWindowExtreme::update) on the last
// ten bars, nine of them holding the previous call.
//   bar         13        26        39        52
//   fixed low   14/0      14/-13    14/-26    14/-39
//   fixed high  414/-13   414/-26   414/-39   414/-52
//   series low  14/0      14/-9     40/0      40/-9
//   series high 414/-9    388/0     388/-9    362/0
template <class Fixed, class Series>
bool check_partial(const char* type) {
    constexpr int length = 10;
    const bool maximum = Kind<Fixed>::maximum;
    const auto called = [](int bar) { return bar % 13 == 0; };
    source::PineFixedLength<Fixed> direct(length);
    source::FirstCallBound<Fixed> bound;
    const auto make = [] { return Fixed(length, ta::ExtremeWindow::CallWindow); };
    Series series;
    Row direct_row{type, "one of thirteen direct"};
    Row bound_row{type, "one of thirteen FirstCallBound"};
    Row series_row{type, "one of thirteen series class"};

    for (int bar = 0; bar < 13 * 24; bar += 13) {
        ta::BarContextScope chart(bar, 0);
        const double value = sample(bar);
        const double expected = pick<Fixed>(fixed_reading(maximum, length, bar, called, sample));
        direct_row.compare(bar, direct.compute(value), expected, "executions table");
        bound_row.compare(bar, bound.compute(make, value), expected, "executions table");
        series_row.compare(bar, series.compute(value, length),
                           pick<Fixed>(series_reading(maximum, length, bar, called, sample)),
                           "series table");
    }
    const bool a = direct_row.finish(24);
    const bool b = bound_row.finish(24);
    const bool c = series_row.finish(24);
    return a && b && c;
}

// Stoch, Range and WPR read the same two windows. The fixed forms read the
// executions table (September pins, include/pineforge/ta.hpp :193-199), and
// Range also waits for `length` executions (the first four calls, bars 0, 1,
// 9, 10, are na). The series forms follow main's rules
// (SeriesWindowExtreme::update): the series table, and no carried source
// for Stoch.
//   bar 18 (low 396, high 400, close 397):
//     fixed:  lowest low 2 (bar 1), highest high 418 (bar 0)
//             stoch 100 * (397 - 2) / 416, wpr (418 - 397) / 416 * -100,
//             range of the lows 414 - 2 = 412
//     series: bars 14-17 hold bar 10's 404 / 408, bar 18 holds 396 / 400
//             stoch 100 * (397 - 396) / (408 - 396), wpr (408 - 397) / 12 * -100,
//             range of the lows 404 - 396 = 8
bool check_composites() {
    source::PineFixedStoch stoch(kLength);
    source::PineFixedRange range(kLength);
    source::PineFixedWpr wpr(kLength);
    source::SeriesStoch series_stoch;
    source::SeriesRange series_range;
    source::SeriesWpr series_wpr;
    Row stoch_row{"Stoch", "two of nine"};
    Row range_row{"Range", "two of nine"};
    Row wpr_row{"WPR", "two of nine"};
    Row series_stoch_row{"Stoch", "two of nine, series class"};
    Row series_range_row{"Range", "two of nine, series class"};
    Row series_wpr_row{"WPR", "two of nine, series class"};
    const double none = pineforge::na<double>();
    const auto high_at = [](int bar) { return sample(bar) + 4.0; };
    const auto stoch_of = [none](double close, double hi, double lo) {
        if (pineforge::is_na(hi) || pineforge::is_na(lo) || hi - lo == 0.0) return none;
        return 100.0 * (close - lo) / (hi - lo);
    };
    const auto wpr_of = [none](double close, double hi, double lo) {
        if (pineforge::is_na(hi) || pineforge::is_na(lo) || hi == lo) return none;
        return (hi - close) / (hi - lo) * -100.0;
    };
    int calls = 0;

    for (int bar = 0; bar < kBars; ++bar) {
        if (!two_of_nine(bar)) continue;
        ++calls;
        ta::BarContextScope chart(bar, 0);
        const double low = sample(bar);
        const double high = low + 4.0;
        const double close = low + 1.0;

        const double fixed_hi = fixed_reading(true, kLength, bar, two_of_nine, high_at).value;
        const double fixed_lo = fixed_reading(false, kLength, bar, two_of_nine, sample).value;
        const double fixed_top = fixed_reading(true, kLength, bar, two_of_nine, sample).value;
        stoch_row.compare(bar, stoch.compute(close, high, low), stoch_of(close, fixed_hi, fixed_lo),
                          "executions table");
        wpr_row.compare(bar, wpr.compute(close, high, low), wpr_of(close, fixed_hi, fixed_lo),
                        "executions table");
        range_row.compare(bar, range.compute(low),
                          calls < kLength || pineforge::is_na(fixed_top) ? none : fixed_top - fixed_lo,
                          "executions table");

        const double series_hi = series_reading(true, kLength, bar, two_of_nine, high_at).value;
        const double series_lo = series_reading(false, kLength, bar, two_of_nine, sample).value;
        const double series_top = series_reading(true, kLength, bar, two_of_nine, sample).value;
        series_stoch_row.compare(bar, series_stoch.compute(close, high, low, kLength),
                                 stoch_of(close, series_hi, series_lo), "series table");
        series_wpr_row.compare(bar, series_wpr.compute(close, high, low, kLength),
                               wpr_of(close, series_hi, series_lo), "series table");
        series_range_row.compare(bar, series_range.compute(low, kLength),
                                 pineforge::is_na(series_top) ? none : series_top - series_lo,
                                 "series table");
    }
    const bool a = stoch_row.finish(2 * kPeriods);
    const bool b = range_row.finish(2 * kPeriods);
    const bool c = wpr_row.finish(2 * kPeriods);
    const bool d = series_stoch_row.finish(2 * kPeriods);
    const bool e = series_range_row.finish(2 * kPeriods);
    const bool f = series_wpr_row.finish(2 * kPeriods);
    return a && b && c && d && e && f;
}

struct Answers {
    double direct;
    double bound;
};

template <class Fixed>
class FixedCalls {
    int length_;
    Fixed direct_;
    source::FirstCallBound<Fixed> bound_;

public:
    explicit FixedCalls(int length) : length_(length), direct_(length, ta::ExtremeWindow::CallWindow) {}
    Answers compute(double value) {
        return {direct_.compute(value), bound_.compute([this] { return length_; }, value)};
    }
};

template <class Fixed, class Series, class Called, class Input>
bool check_input(const char* name, int length, int bars, int calls, Called called, Input input) {
    const bool maximum = Kind<Fixed>::maximum;
    FixedCalls<Fixed> fixed(length);
    Series series;
    Row direct{name, "direct"}, bound{name, "FirstCallBound"}, series_row{name, "series class"};
    for (int bar = 0; bar < bars; ++bar) {
        if (!called(bar)) continue;
        ta::BarContextScope chart(bar, 0);
        const double value = input(bar);
        const double expected = pick<Fixed>(fixed_reading(maximum, length, bar, called, input));
        const Answers got = fixed.compute(value);
        direct.compare(bar, got.direct, expected, "executions table");
        bound.compare(bar, got.bound, expected, "executions table");
        series_row.compare(bar, series.compute(value, length),
                           pick<Fixed>(series_reading(maximum, length, bar, called, input)),
                           "series table");
    }
    const bool a = direct.finish(calls);
    const bool b = bound.finish(calls);
    const bool c = series_row.finish(calls);
    return a && b && c;
}

bool burst_call(int bar) {
    const int phase = bar % 49;
    return phase < 4 || (37 <= phase && phase <= 46) || phase == 48;
}

// Bar 48 is the fifteenth execution of the first cycle. Fixed (September
// pins, include/pineforge/ta.hpp :193-199): its last ten executions are bars
// 38-46 and 48, so the low is bar 38's -200 (offset -10). Series (main's
// rules, SeriesWindowExtreme::update): its last ten bars are 39-48 (bar 47
// holds bar 46's -56), so the low is bar 48's own -58 (offset 0).
double burst_low(int bar) {
    const int phase = bar % 49;
    if (phase == 3) return -100.0;
    if (phase == 38) return -200.0;
    return -10.0 - phase;
}

// One na in eight bars, on phase 5. Length 5, lowest, bars 0-13 hold
// 40, 41, 42, 4, 90, na, 46, 47, 40, 41, 42, 4, 90, na:
//   bar:                  4  5   6   7   8   9   10  11  12  13
//   every bar (and series) 4  na  46  46  40  40  40  4   4   na
//   present calls only     4  -   4   4   4   40  40  4   4   -
// The na on bar 5 drops the older values of the every-bar site (September
// pins, include/pineforge/ta.hpp :193-199). The site that runs only on the
// present bars never executes it, so bars 6-8 still read bar 3's 4 among
// their last five executions. For the *Bars forms an na bar is na for the
// fixed site and 0 for the series class (main's rule,
// SeriesWindowExtreme::update).
double gap_input(int bar) {
    switch (bar % 8) {
        case 3: return 4.0;
        case 4: return 90.0;
        case 5: return pineforge::na<double>();
        default: return 40.0 + bar % 8;
    }
}

template <class Fixed, class Series>
bool check_gaps(const char* daily_name, const char* skip_name) {
    constexpr int periods = 4;
    const bool maximum = Kind<Fixed>::maximum;
    const auto every_bar = [](int) { return true; };
    const auto present_bar = [](int bar) { return !pineforge::is_na(gap_input(bar)); };
    FixedCalls<Fixed> every(kLength), present(kLength);
    Series series;
    Row daily_direct{daily_name, "direct"}, daily_bound{daily_name, "FirstCallBound"};
    Row daily_series{daily_name, "series class"};
    Row skip_direct{skip_name, "direct"}, skip_bound{skip_name, "FirstCallBound"};
    for (int bar = 0; bar < periods * 8; ++bar) {
        ta::BarContextScope chart(bar, 0);
        const double value = gap_input(bar);
        const Answers got = every.compute(value);
        const double expected =
            pick<Fixed>(fixed_reading(maximum, kLength, bar, every_bar, gap_input));
        daily_direct.compare(bar, got.direct, expected, "executions table");
        daily_bound.compare(bar, got.bound, expected, "executions table");
        daily_series.compare(bar, series.compute(value, kLength),
                             pick<Fixed>(series_reading(maximum, kLength, bar, every_bar, gap_input)),
                             "series table");
        if (!pineforge::is_na(value)) {
            const Answers skipped = present.compute(value);
            const double present_expected =
                pick<Fixed>(fixed_reading(maximum, kLength, bar, present_bar, gap_input));
            skip_direct.compare(bar, skipped.direct, present_expected, "executions table");
            skip_bound.compare(bar, skipped.bound, present_expected, "executions table");
        }
    }
    const bool a = daily_direct.finish(periods * 8);
    const bool b = daily_bound.finish(periods * 8);
    const bool c = skip_direct.finish(periods * 7);
    const bool d = skip_bound.finish(periods * 7);
    const bool e = daily_series.finish(periods * 8);
    return a && b && c && d && e;
}

bool check_bursts_and_missing() {
    constexpr int cycles = 3;
    const auto every_bar = [](int) { return true; };
    const auto missing = [](int) { return pineforge::na<double>(); };
    const bool low = check_input<ta::Lowest, source::SeriesLowest>(
        "Lowest irregular calls", 10, cycles * 49, cycles * 15, burst_call, burst_low);
    const bool offset = check_input<ta::HighestBars, source::SeriesHighestBars>(
        "HighestBars irregular calls", 10, cycles * 49, cycles * 15, burst_call,
        [](int bar) { return -burst_low(bar); });
    const bool low_gaps = check_gaps<ta::Lowest, source::SeriesLowest>(
        "Lowest with gaps", "Lowest present calls");
    const bool offset_gaps = check_gaps<ta::HighestBars, source::SeriesHighestBars>(
        "HighestBars with gaps", "HighestBars present calls");
    // Every input is na: the fixed forms answer na on every bar (September
    // pins, include/pineforge/ta.hpp :193-199). The series value is na too;
    // its *Bars offset is na in warmup and 0 after it (main's rule,
    // SeriesWindowExtreme::update).
    const bool empty_low = check_input<ta::Lowest, source::SeriesLowest>(
        "Lowest always na", 10, 24, 24, every_bar, missing);
    const bool empty_offset = check_input<ta::HighestBars, source::SeriesHighestBars>(
        "HighestBars always na", 10, 24, 24, every_bar, missing);
    const bool leading = check_input<ta::Lowest, source::SeriesLowest>(
        "Lowest leading na", kLength, 24, 24, every_bar,
        [](int bar) { return bar < 7 ? pineforge::na<double>() : sample(bar); });
    return low && offset && low_gaps && offset_gaps && empty_low && empty_offset && leading;
}

}  // namespace

int main() {
    const bool hand = check_hand_tables();
    const bool low = check_class<ta::Lowest, source::SeriesLowest>("Lowest");
    const bool high = check_class<ta::Highest, source::SeriesHighest>("Highest");
    const bool low_bars = check_class<ta::LowestBars, source::SeriesLowestBars>("LowestBars");
    const bool high_bars = check_class<ta::HighestBars, source::SeriesHighestBars>("HighestBars");
    const bool partial_low = check_partial<ta::Lowest, source::SeriesLowest>("Lowest");
    const bool partial_high = check_partial<ta::Highest, source::SeriesHighest>("Highest");
    const bool partial_low_bars = check_partial<ta::LowestBars, source::SeriesLowestBars>("LowestBars");
    const bool partial_high_bars = check_partial<ta::HighestBars, source::SeriesHighestBars>("HighestBars");
    const bool composites = check_composites();
    const bool bursts_and_missing = check_bursts_and_missing();
    return hand && low && high && low_bars && high_bars && partial_low && partial_high &&
           partial_low_bars && partial_high_bars && composites && bursts_and_missing ? 0 : 1;
}
