// The source layer's indicators at a call site that skips bars: the history of
// the source moves with the bars, what an indicator accumulates with the calls.
#include "ta_call_clock_rows.hpp"

#include <pineforge/source/pine_ta_cci.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_ma.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>

namespace {

using namespace ta_call_clocks;
namespace source = pineforge::source;

void held_source() {
    play("mom", [] { return source::PineMom(3); }, [](const Site& s) { return change(s, 3); });
    play("roc", [] { return source::PineRoc(3); }, [](const Site& s) { return roc(s, 3); });

    // Each bar of the gap shows the 3 given before it.
    long_gap("mom", source::PineMom(3), 5.0 - 3.0);
}

// The first value stands on bar n, and a call without a number repeats the
// answer before it.
double pine_rci(const Site& site, int n) {
    if (!site.given()) return site.calls().size() > 1 ? pine_rci(site.before(), n) : kMissing;
    return site.bar() < n ? kMissing : rci(site, n);
}

// The number of a call's bar: the chart's, or how many computes came before.
struct BarNumber {
    long long bar = -1;
    long long operator()(bool advance) {
        const auto& chart = pineforge::ta::bar_context();
        return bar = chart.installed ? chart.bar_index : bar + advance;
    }
};

// A class that takes its length with the call: `fixed`, or where that is 0 one
// of 2, 3, 4 and 5 in turn, by the number of the bar.
template <class Series>
struct ByLength {
    int fixed;
    Series object{};
    BarNumber bar{};

    static int at(int fixed, long long bar) {
        return fixed != 0 ? fixed : 2 + static_cast<int>(bar % 4);
    }
    double length(bool advance) { return at(fixed, bar(advance)); }
    double compute(double value) { return object.compute(value, length(true)); }
    double recompute(double value) { return object.recompute(value, length(false)); }
    void observe_owned_storage(pineforge::OwnedStorage& out) const noexcept {
        object.observe_owned_storage(out);
    }
};

// Every call has the clocks of the fixed length, whatever the length was before.
template <class Series, class Rule>
void by_length(const char* name, Rule rule, double after_a_long_gap) {
    for (const int fixed : {5, 0})
        play(name, [fixed] { return ByLength<Series>{fixed}; }, [rule, fixed](const Site& s) {
            return rule(s, ByLength<Series>::at(fixed, s.bar()));
        });
    // The values and their bars each begin with room for 1,024.
    long_gap(name, ByLength<Series>{2}, after_a_long_gap, 3 * 1024);
}

// alma and linreg take more than a length with the call.
struct Alma {
    source::SeriesAlma object;
    double compute(double value, double length) { return object.compute(value, 0.85, 6.0, length); }
    double recompute(double value, double length) { return object.recompute(value, 0.85, 6.0, length); }
    void observe_owned_storage(pineforge::OwnedStorage& out) const noexcept {
        object.observe_owned_storage(out);
    }
};
struct Linreg {
    source::SeriesLinreg object;
    double compute(double value, double length) { return object.compute(value, 0.0, length); }
    double recompute(double value, double length) { return object.recompute(value, 0.0, length); }
    void observe_owned_storage(pineforge::OwnedStorage& out) const noexcept {
        object.observe_owned_storage(out);
    }
};

// What an older round left in a place after a change of length is not measured.
// A line on which only the last n + 1 calls lie is the same either way.
double linreg_after_a_change(const Site& site, int n) {
    const double all = linreg(site, n, 0.0), latest = linreg(site.last(n + 1), n, 0.0);
    return all == latest || (std::isnan(all) && std::isnan(latest)) ? all : kUnsettled;
}

void lengths_with_the_call() {
    // After 3 and 5 the mean is 4, and both values are 1 from it. Each bar of the
    // gap shows the 3.
    by_length<source::SeriesWma>("wma by length", wma, (3.0 * 1.0 + 5.0 * 2.0) / 3.0);
    by_length<source::SeriesDev>("dev by length", dev, 1.0);
    by_length<source::SeriesCci>("cci by length", cci, (5.0 - 4.0) / (0.015 * 1.0));
    by_length<source::SeriesCog>("cog by length", cog, -(5.0 * 1.0 + 3.0 * 2.0) / (3.0 + 5.0));
    by_length<source::SeriesMom>("mom by length", change, 5.0 - 3.0);
    by_length<source::SeriesRoc>("roc by length", roc, (5.0 - 3.0) / 3.0 * 100.0);
    by_length<source::SeriesPercentrank>("percentrank by length", percentrank, 100.0);
    const auto bell = [](const Site& s, int n) { return alma(s, n, 0.85, 6.0); };
    Site gap;
    for (const Call& call : {Call{0, 3.0}, Call{1000000000000, 5.0}}) gap.give(call);
    by_length<Alma>("alma by length", bell, bell(gap, 2));

    play("linreg by length", [] { return ByLength<Linreg>{5}; },
         [](const Site& s) { return linreg(s, 5, 0.0); });
    play("linreg by length", [] { return ByLength<Linreg>{0}; }, [](const Site& s) {
        return linreg_after_a_change(s, ByLength<Linreg>::at(0, s.bar()));
    });
    // The million millionth bar comes right after the first one in a ring of
    // three places, so the line goes through the 3 and the 5.
    long_gap("linreg by length", ByLength<Linreg>{2}, 5.0, 3 * 1024);
}

// How many bars a pivot has to stand out before and behind it. A fraction is
// cut toward zero.
struct Strengths {
    double left, right;
};
Strengths two_and_two(long long) { return {2.0, 2.0}; }
// 0 to 2 before and 0 to 3 behind, and every eighth bar has no such pair.
Strengths by_bar(long long bar) {
    if (bar % 16 == 0) return {1.0, -1.0};
    if (bar % 8 == 0) return {kMissing, 1.0};
    return {bar % 3 ? bar % 3 + 0.9 : -0.9, bar % 4 + 0.9};
}

// pivothigh and pivotlow take their strengths with the call.
template <class Series>
struct ByStrengths {
    Strengths (*at)(long long);
    Series object{};
    BarNumber bar{};

    double compute(double value) {
        const Strengths now = at(bar(true));
        return object.compute(value, now.left, now.right);
    }
    double recompute(double value) {
        const Strengths now = at(bar(false));
        return object.recompute(value, now.left, now.right);
    }
    void observe_owned_storage(pineforge::OwnedStorage& out) const noexcept {
        object.observe_owned_storage(out);
    }
};

// A call without a pair of strengths has no value, but its source counts.
double pivot_at(const Site& site, const Strengths& now, bool high) {
    if (!(now.left > -1.0 && now.right > -1.0)) return kMissing;
    return pivot(site, static_cast<int>(now.left), static_cast<int>(now.right), high);
}

void pivots_by_strengths() {
    for (const auto at : {&two_and_two, &by_bar}) {
        play("pivothigh by strengths", [at] { return ByStrengths<source::SeriesPivotHigh>{at}; },
             [at](const Site& s) { return pivot_at(s, at(s.bar()), true); });
        play("pivotlow by strengths", [at] { return ByStrengths<source::SeriesPivotLow>{at}; },
             [at](const Site& s) { return pivot_at(s, at(s.bar()), false); });
    }
    // The 5 stands above the 3 before it, however long ago that was. The values
    // and their bars each begin with room for 1,024.
    long_gap("pivothigh by strengths", ByStrengths<source::SeriesPivotHigh>{[](long long) {
        return Strengths{1.0, 0.0};
    }}, 5.0, 3 * 1024);

    // A run that may look four bars back admits 2 and 2, and stops at 3 and 2.
    const pineforge::detail::TaLookbackScope limit(4);
    source::SeriesPivotHigh capped;
    double got = kMissing;
    for (const double value : {1.0, 2.0, 5.0, 4.0, 3.0}) got = capped.compute(value, 2.0, 2.0);
    check("pivothigh by strengths", "a limit of four bars", "one call", {4, 3.0}, got, 5.0);
    try {
        got = capped.compute(2.0, 3.0, 2.0);
    } catch (const pineforge::RunFailureInfo& error) {
        if (error.run_failure().code == pineforge::RunFailureCode::pine_runtime_limit) return;
    }
    ++failures;
    std::printf("FAIL pivothigh by strengths: five bars back pass a limit of four\n");
}

// supertrend takes its factor and its period with the call.
struct Trend {
    source::PineSupertrend object;
    auto compute(double high, double low, double close) { return object.compute(2.0, 2.0, high, low, close); }
    auto recompute(double high, double low, double close) { return object.recompute(2.0, 2.0, high, low, close); }
};

void whole_bars() {
    play_bars("dmi", [] { return source::PineFixedDmi(3, 2); },
              [](const BarSite& s) { return dmi(s, 3, 2); });
    play_bars("supertrend", [] { return Trend{}; },
              [](const BarSite& s) { return supertrend(s, 2.0, 2); });
    const auto make = [] { return source::PineSar(0.02, 0.02, 0.2); };
    const auto line = [](const BarSite& s) { return fields(sar(s, 0.02, 0.02, 0.2)); };
    play_bars("sar", make, line);
    // Recorded on TradingView with these holes: the rule gives each of its values.
    play_bars("sar", make, line, {{"the recorded holes", true, true, reached_from_the_start()}});
}

// The same rule in whole numbers. Each bar lies 10 above the one before, and from bar 4 on
// the line would go up to the last high at once. A low of the two bars before holds it back.
void sar_over_skipped_bars() {
    struct Row {
        long long bar;
        double line;
    };
    const Row rows[]{
        {0, kMissing},
        {1, 0.0},
        {2, 0.0},
        {4, 20.0},    // bar 3 was skipped: it shows the low of bar 2, like bar 2 itself
        {7, 40.0},    // two bars were skipped: both show the low of bar 4
        {12, 70.0},   // four bars: the last two of them show the low of bar 7
        {13, 70.0},   // bar 12 has a low of 120, but bar 11 was skipped and shows that of bar 7
        {14, 120.0},  // the two calls before
    };
    for (const bool rises : {true, false}) {
        const char* const way = rises ? "rising" : "falling";
        // The falling chart is the mirror image, and there the highs hold the line back.
        const auto side = [rises](double price) { return rises ? price : 1000.0 - price; };
        source::PineSar once(0.8, 0.2, 1.0), again(0.8, 0.2, 1.0);
        for (const Row& row : rows) {
            const pineforge::ta::BarContextScope chart(row.bar, 0);
            const double low = side(10.0 * row.bar), high = side(10.0 * row.bar + 2.0);
            const Quote at{std::max(low, high), std::min(low, high), side(10.0 * row.bar + 1.0)};
            const Call call{row.bar, at.close};
            check("sar", way, "one call", call, once.compute(at.high, at.low, at.close), side(row.line));
            again.compute(at.high + 7.0, at.low - 5.0, at.close + 3.0);
            check("sar", way, "called again", call, again.recompute(at.high, at.low, at.close),
                  side(row.line));
        }
    }
}

// The functions below never look at the bars. Their volume, their high and
// their low are made from the source.
double volume(double x) { return 1.0 + std::fmod(x, 4.0); }

template <class Object>
struct OnVolume {
    Object object;
    double compute(double x) { return object.compute(x, volume(x)); }
    double recompute(double x) { return object.recompute(x, volume(x)); }
};

template <class Object>
struct OnRange {
    Object object;
    double compute(double x) { return object.compute(x, x + 3.0, x - 2.0); }
    double recompute(double x) { return object.recompute(x, x + 3.0, x - 2.0); }
};

// The last n calls, the newest first. What a missing source does is another
// matter: once a site was given one, its values aren't checked here.
template <class Rule>
auto last_calls(std::size_t n, Rule rule) {
    return [n, rule](const Site& site) {
        const std::vector<Call> given = site.numbers(static_cast<int>(site.calls().size()));
        return given.size() < site.calls().size() ? kUnsettled : rule(site, given, std::min(n, given.size()));
    };
}

// vwma(x, 5): the mean of source * volume over the mean of the volume
double vwma(const Site&, const std::vector<Call>& calls, std::size_t n) {
    if (n < 5) return kMissing;
    double products = 0.0, volumes = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        products += calls[i].source * volume(calls[i].source);
        volumes += volume(calls[i].source);
    }
    return products / 5.0 / (volumes / 5.0);
}

// mfi(x, 5): source * volume of the calls above the call before them, against
// that of the calls below it. The first call has none before it and counts on
// both sides.
double mfi(const Site&, const std::vector<Call>& calls, std::size_t n) {
    if (n < 5) return kMissing;
    double rises = 0.0, falls = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const bool first = i + 1 == calls.size();
        const double x = calls[i].source, before = first ? x : calls[i + 1].source;
        if (first || x > before) rises += x * volume(x);
        if (first || x < before) falls += x * volume(x);
    }
    return falls == 0.0 ? 100.0 : 100.0 - 100.0 / (1.0 + rises / falls);
}

// stoch(x, high, low, 5) and wpr(5): x between the highest high and the lowest
// low, from the chart's fifth bar on
Quote span(const Site& site, const std::vector<Call>& calls, std::size_t n) {
    if (site.bar() < 4) return {kMissing, kMissing, kMissing};
    double high = calls[0].source, low = high;
    for (std::size_t i = 1; i < n; ++i) {
        high = std::max(high, calls[i].source);
        low = std::min(low, calls[i].source);
    }
    return {high + 3.0, low - 2.0, calls[0].source};
}
double stoch(const Site& site, const std::vector<Call>& calls, std::size_t n) {
    const Quote all = span(site, calls, n);
    return 100.0 * (all.close - all.low) / (all.high - all.low);
}
double wpr(const Site& site, const std::vector<Call>& calls, std::size_t n) {
    const Quote all = span(site, calls, n);
    return (all.high - all.close) / (all.high - all.low) * -100.0;
}

void by_calls() {
    play("vwma", [] { return OnVolume<source::PineFixedVwma>{source::PineFixedVwma(5)}; },
         last_calls(5, vwma), false);
    play("mfi", [] { return OnVolume<source::PineFixedMfi>{source::PineFixedMfi(5)}; },
         last_calls(5, mfi), false);
    play("stoch", [] { return OnRange<source::PineFixedStoch>{source::PineFixedStoch(5)}; },
         last_calls(5, stoch));
    play("wpr", [] { return OnRange<source::PineFixedWpr>{source::PineFixedWpr(5)}; },
         last_calls(5, wpr));
}

// vwap(x): the sums begin anew at the first call of a day, here of eight bars.
void sums_of_a_day() {
    pineforge::ta::VWAP once, again;
    double products = 0.0, volumes = 0.0;
    long long day = -1;
    for (const Call& call : with_gap(recorded_calls(60))) {
        const std::int64_t time = call.bar * (86400000 / 8);
        if (call.bar / 8 != day) products = volumes = 0.0;
        day = call.bar / 8;
        const double x = call.source;
        products += x * volume(x);
        volumes += volume(x);
        check("vwap", "a gap of six bars", "one call", call, once.compute(x, volume(x), time), products / volumes);
        again.compute(x + 7.0, 9.0, time);
        check("vwap", "a gap of six bars", "called again", call, again.recompute(x, volume(x), time),
              products / volumes);
    }
}

}  // namespace

int main() {
    held_source();
    play("rci", [] { return source::PineRci(5); }, [](const Site& s) { return pine_rci(s, 5); });
    play("cci", [] { return source::PineCci(5); }, [](const Site& s) { return cci(s, 5); });

    lengths_with_the_call();
    pivots_by_strengths();
    whole_bars();
    sar_over_skipped_bars();
    by_calls();
    sums_of_a_day();
    return result();
}
