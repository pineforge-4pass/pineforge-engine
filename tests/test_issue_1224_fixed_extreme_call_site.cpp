// Measured on TradingView with owned scripts (2026-12-02): an na input takes
// no slot, so the answer is the extreme of the last `length` present values
// (na only in warm-up, no restart), and the newest equal value wins. Rows
// without their own date carry this measurement.
#include <cstdio>

#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/ta.hpp>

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

enum class Site { sparse_direct, sparse_bound, every_bar };

template <class Fixed, class Series>
bool check_row(const char* type, Site site) {
    const bool sparse = site != Site::every_bar;
    const char* row = site == Site::sparse_direct ? "sparse direct" :
                      site == Site::sparse_bound ? "sparse FirstCallBound" : "every-bar control";
    Fixed direct(kLength, ta::ExtremeWindow::CallWindow);
    source::FirstCallBound<Fixed> bound;
    const auto make = [] { return kLength; };
    Series series;
    int compared = 0;
    int mismatches = 0;

    for (int bar = 0; bar < kBars; ++bar) {
        if (sparse && bar % 9 > 1) continue;
        ta::BarContextScope chart(bar, 0);
        const double value = sample(bar);
        const double expected = series.compute(value, kLength);
        const auto compare = [&](const char* path, double actual) {
            ++compared;
            if (actual == expected || (pineforge::is_na(actual) && pineforge::is_na(expected)))
                return;
            if (++mismatches == 1)
                std::fprintf(stderr, "FAIL %s %s at bar %d: %s %.17g, series %.17g\n",
                             type, row, bar, path, actual, expected);
        };
        if (site != Site::sparse_bound) compare("direct", direct.compute(value));
        if (site != Site::sparse_direct) compare("FirstCallBound", bound.compute(make, value));
    }

    const int expected_count = sparse ? 2 * kPeriods : 2 * kBars;
    if (compared != expected_count) {
        std::fprintf(stderr, "NOT COMPARED %s %s: %d comparisons, expected %d\n",
                     type, row, compared, expected_count);
        return false;
    }
    if (mismatches != 0) return false;
    std::printf("PASS %s %s: %d comparisons\n", type, row, compared);
    return true;
}

template <class Fixed, class Series>
bool check_class(const char* type) {
    const bool direct = check_row<Fixed, Series>(type, Site::sparse_direct);
    const bool bound = check_row<Fixed, Series>(type, Site::sparse_bound);
    const bool control = check_row<Fixed, Series>(type, Site::every_bar);
    return direct && bound && control;
}

struct Row {
    const char* type;
    const char* path;
    int compared = 0;
    bool matches = true;

    void compare(int bar, double actual, double expected, const char* reference = "series",
                 bool require_na = false) {
        ++compared;
        if ((!require_na && actual == expected) ||
            (pineforge::is_na(actual) && pineforge::is_na(expected))) return;
        if (matches)
            std::fprintf(stderr, "FAIL %s %s at bar %d: fixed %.17g, %s %.17g%s\n",
                         type, path, bar, actual, reference, expected,
                         require_na ? " (both must be na)" : "");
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

template <class Fixed, class Series>
bool check_partial(const char* type) {
    constexpr int length = 10;
    source::PineFixedLength<Fixed> direct(length);
    source::FirstCallBound<Fixed> bound;
    const auto make = [] { return Fixed(length, ta::ExtremeWindow::CallWindow); };
    Series series;
    Row direct_row{type, "one of thirteen direct"};
    Row bound_row{type, "one of thirteen FirstCallBound"};

    for (int bar = 0; bar < 13 * 24; bar += 13) {
        ta::BarContextScope chart(bar, 0);
        const double value = sample(bar);
        const double expected = series.compute(value, length);
        direct_row.compare(bar, direct.compute(value), expected);
        bound_row.compare(bar, bound.compute(make, value), expected);
    }
    const bool a = direct_row.finish(24);
    const bool b = bound_row.finish(24);
    return a && b;
}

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

    for (int bar = 0; bar < kBars; ++bar) {
        if (bar % 9 > 1) continue;
        ta::BarContextScope chart(bar, 0);
        const double low = sample(bar);
        const double high = low + 4.0;
        const double close = low + 1.0;
        stoch_row.compare(bar, stoch.compute(close, high, low),
                          series_stoch.compute(close, high, low, kLength));
        range_row.compare(bar, range.compute(low), series_range.compute(low, kLength));
        wpr_row.compare(bar, wpr.compute(close, high, low),
                        series_wpr.compute(close, high, low, kLength));
    }
    const bool a = stoch_row.finish(2 * kPeriods);
    const bool b = range_row.finish(2 * kPeriods);
    const bool c = wpr_row.finish(2 * kPeriods);
    return a && b && c;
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
bool check_input(const char* name, int length, int bars, int calls, Called called, Input input,
                 bool require_na = false) {
    FixedCalls<Fixed> fixed(length);
    Series series;
    Row direct{name, "direct"}, bound{name, "FirstCallBound"};
    for (int bar = 0; bar < bars; ++bar) {
        if (!called(bar)) continue;
        ta::BarContextScope chart(bar, 0);
        const double value = input(bar);
        const double expected = series.compute(value, length);
        const Answers got = fixed.compute(value);
        direct.compare(bar, got.direct, expected, "series", require_na);
        bound.compare(bar, got.bound, expected, "series", require_na);
    }
    const bool a = direct.finish(calls);
    const bool b = bound.finish(calls);
    return a && b;
}

bool burst_call(int bar) {
    const int phase = bar % 49;
    return phase < 4 || (37 <= phase && phase <= 46) || phase == 48;
}

double burst_low(int bar) {
    const int phase = bar % 49;
    // At bar 48 the window still includes bar 38. The old ring would read
    // bar 3's value from the slot for bar 47 instead.
    if (phase == 3) return -100.0;
    if (phase == 38) return -200.0;
    return -10.0 - phase;
}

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
    FixedCalls<Fixed> every(kLength), present(kLength);
    Series series;
    Row daily_direct{daily_name, "direct"}, daily_bound{daily_name, "FirstCallBound"};
    Row skip_direct{skip_name, "direct"}, skip_bound{skip_name, "FirstCallBound"};
    for (int bar = 0; bar < periods * 8; ++bar) {
        ta::BarContextScope chart(bar, 0);
        const double value = gap_input(bar);
        const Answers got = every.compute(value);
        const double expected = series.compute(value, kLength);
        daily_direct.compare(bar, got.direct, expected);
        daily_bound.compare(bar, got.bound, expected);
        if (!pineforge::is_na(value)) {
            const Answers skipped = present.compute(value);
            skip_direct.compare(bar, got.direct, skipped.direct, "present calls");
            skip_bound.compare(bar, got.bound, skipped.bound, "present calls");
        }
    }
    const bool a = daily_direct.finish(periods * 8);
    const bool b = daily_bound.finish(periods * 8);
    const bool c = skip_direct.finish(periods * 7);
    const bool d = skip_bound.finish(periods * 7);
    return a && b && c && d;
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
    const bool empty_low = check_input<ta::Lowest, source::SeriesLowest>(
        "Lowest always na", 10, 24, 24, every_bar, missing, true);
    const bool empty_offset = check_input<ta::HighestBars, source::SeriesHighestBars>(
        "HighestBars always na", 10, 24, 24, every_bar, missing, true);
    const bool leading = check_input<ta::Lowest, source::SeriesLowest>(
        "Lowest leading na", kLength, 24, 24, every_bar,
        [](int bar) { return bar < 7 ? pineforge::na<double>() : sample(bar); });
    return low && offset && low_gaps && offset_gaps && empty_low && empty_offset && leading;
}

}  // namespace

int main() {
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
    return low && high && low_bars && high_bars && partial_low && partial_high &&
           partial_low_bars && partial_high_bars && composites && bursts_and_missing ? 0 : 1;
}
