#pragma once
// Indicators at a call site that skips bars. An indicator has two kinds of
// memory. What it accumulates itself moves when it is called. The history of
// its source moves with the bars, and a bar that skipped the call shows the
// value given last. Each function below is one built-in written out by that
// rule, measured on TradingView with owned scripts, 2026-12-22.
#include <pineforge/na.hpp>
#include <pineforge/owned_storage.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>

namespace ta_call_clocks {

const double kMissing = pineforge::na<double>();
// A value that no measurement settles: it isn't checked.
const double kUnsettled = std::numeric_limits<double>::infinity();

struct Call {
    long long bar;
    double source;
};

// The source of the recorded scripts at their call number i.
inline double made_up(long long i) { return (i * i * 11 + i * 17) % 101 + 1.0; }

struct Stream {
    const char* name;
    bool charted;   // whether the calls run under a bar context
    std::vector<Call> calls;
};

// The recorded charts reach the call on 5 bars of every 11.
inline std::vector<Call> recorded_calls(int count) {
    std::vector<Call> calls;
    for (long long bar = 0; static_cast<int>(calls.size()) < count; ++bar)
        if (bar * 7 % 11 < 5) calls.push_back({bar, made_up(static_cast<long long>(calls.size()))});
    return calls;
}

inline std::vector<Call> every_bar(int count) {
    std::vector<Call> calls;
    for (int i = 0; i < count; ++i) calls.push_back({i, made_up(i)});
    return calls;
}

// Every third source is missing.
inline std::vector<Call> with_missing(std::vector<Call> calls) {
    for (std::size_t i = 1; i < calls.size(); i += 3) calls[i].source = kMissing;
    return calls;
}

// Six more bars skip the call before call 30.
inline std::vector<Call> with_gap(std::vector<Call> calls) {
    for (std::size_t i = 30; i < calls.size(); ++i) calls[i].bar += 6;
    return calls;
}

inline const std::vector<Stream>& streams() {
    static const std::vector<Stream> all{
        {"recorded", true, recorded_calls(60)},
        {"a gap of six bars", true, with_gap(recorded_calls(60))},
        {"missing values", true, with_gap(with_missing(recorded_calls(60)))},
        {"every bar", true, every_bar(60)},
        {"every bar, missing values", true, with_missing(every_bar(60))},
        {"no context", false, every_bar(60)},
        {"no context, missing values", false, with_missing(every_bar(60))},
    };
    return all;
}

// One call site up to its latest call.
class Site {
    std::vector<Call> calls_;

public:
    void give(const Call& call) { calls_.push_back(call); }
    // Whether the site had been called i bars ago.
    bool reaches(long long i) const { return calls_.front().bar <= calls_.back().bar - i; }
    // source[i]: what the source showed i bars ago.
    double back(long long i) const {
        const long long bar = calls_.back().bar - i;
        for (auto call = calls_.rbegin(); call != calls_.rend(); ++call)
            if (call->bar <= bar) return call->source;
        return kMissing;
    }
    // The same where a missing value leaves the last number standing.
    double number_back(long long i) const {
        const long long bar = calls_.back().bar - i;
        for (auto call = calls_.rbegin(); call != calls_.rend(); ++call)
            if (call->bar <= bar && !std::isnan(call->source)) return call->source;
        return kMissing;
    }
    // The bar of the latest call. The chart has one more bar than that.
    long long bar() const { return calls_.back().bar; }
    // Whether the latest call has a number.
    bool given() const { return !std::isnan(calls_.back().source); }
    const std::vector<Call>& calls() const { return calls_; }
    // The site as it was before its latest call.
    Site before() const {
        Site site = *this;
        site.calls_.pop_back();
        return site;
    }
    // The site as if its last n calls were all it had.
    Site last(int n) const {
        Site site = *this;
        if (static_cast<int>(calls_.size()) > n) site.calls_.assign(calls_.end() - n, calls_.end());
        return site;
    }
    // The last n numbers given, the newest first, or all while there are fewer.
    std::vector<Call> numbers(int n) const {
        std::vector<Call> given;
        for (auto call = calls_.rbegin(); call != calls_.rend(); ++call)
            if (static_cast<int>(given.size()) < n && !std::isnan(call->source)) given.push_back(*call);
        return given;
    }
    // Of `places` places, one for each bar in turn, the one of the bar i bars
    // ago: what the latest call on a bar of that place wrote, 0 where none did.
    double place(long long i, int places, bool missing_is_written) const {
        for (auto call = calls_.rbegin(); call != calls_.rend(); ++call) {
            const long long rounds = bar() - call->bar - i;
            if (rounds >= 0 && rounds % places == 0 && (missing_is_written || !std::isnan(call->source)))
                return call->source;
        }
        return 0.0;
    }
};

// linreg(x, n, offset): the least squares line through the newest n of n + 1
// places, `offset` bars before its newest point
inline double linreg(const Site& site, int n, double offset) {
    if (site.bar() < n - 1) return kMissing;
    double x = 0.0, y = 0.0, xy = 0.0, xx = 0.0;
    for (int i = 0; i < n; ++i) {
        const double value = site.place(n - 1 - i, n + 1, true);
        x += i;
        y += value;
        xy += i * value;
        xx += i * i;
    }
    const double slope = (n * xy - x * y) / (n * xx - x * x);
    return (y - slope * x) / n + slope * (n - 1 - offset);
}

// rci(x, n): 100 times the correlation of the bar order with the ranks of the
// same places, equal values on their mean rank. A missing value isn't written.
inline double rci(const Site& site, int n) {
    const double middle = (n - 1) / 2.0, cube = n * (n * static_cast<double>(n) - 1.0);
    double distance = 0.0, cross = 0.0, spread = 0.0;
    bool ties = false;
    for (int t = 0; t < n; ++t) {
        int less = 0, equal = 0;
        for (int i = 0; i < n; ++i) {
            less += site.place(i, n + 1, false) < site.place(n - 1 - t, n + 1, false);
            equal += site.place(i, n + 1, false) == site.place(n - 1 - t, n + 1, false);
        }
        const double rank = less + (equal - 1) / 2.0;
        ties = ties || equal > 1;
        distance += (t - rank) * (t - rank);
        cross += (t - middle) * (rank - middle);
        spread += (rank - middle) * (rank - middle);
    }
    if (!ties) return (1.0 - 6.0 * distance / cube) * 100.0;
    return spread == 0.0 ? kMissing : 100.0 * cross / std::sqrt(cube / 12.0 * spread);
}

// pivothigh(x, left, right), pivotlow(x, left, right): source[right] where the
// extreme of the last left + right + 1 numbers, the newest of equals, was given
// right bars ago
inline double pivot(const Site& site, int left, int right, bool high) {
    if (site.bar() < left + right) return kMissing;
    Call best{-1, kMissing};
    for (const Call& call : site.numbers(left + right + 1))
        if (best.bar < 0 || (high ? call.source > best.source : call.source < best.source)) best = call;
    return best.bar == site.bar() - right ? site.back(right) : kMissing;
}

// change(x, n), mom(x, n): x - source[n]
inline double change(const Site& site, int n) { return site.back(0) - site.back(n); }

// roc(x, n): 100 * (x - source[n]) / source[n]
inline double roc(const Site& site, int n) {
    const double before = site.back(n);
    return (site.back(0) - before) / before * 100.0;
}

// swma(x): source[0..3] weighted 1, 2, 2, 1
inline double swma(const Site& site) {
    return (site.back(3) + 2.0 * site.back(2) + 2.0 * site.back(1) + site.back(0)) / 6.0;
}

// alma(x, n, offset, sigma): source[0..n-1] under a bell around offset * (n - 1).
// The exponent is volatile, because a compiler that knows it rounds its exp
// another way than the library does at run time.
inline double alma(const Site& site, int n, double offset, double sigma) {
    const double centre = offset * (n - 1), width = n / sigma;
    double sum = 0.0, weights = 0.0;
    for (int i = 0; i < n; ++i) {
        const volatile double exponent = -((i - centre) * (i - centre)) / (2.0 * width * width);
        const double weight = std::exp(exponent);
        weights += weight;
        sum += site.back(n - 1 - i) * weight;
    }
    return sum / weights;
}

// percentrank(x, n): how many of source[1..n] are at most x, over n
inline double percentrank(const Site& site, int n) {
    if (!site.reaches(n)) return kMissing;
    int count = 0;
    for (int i = 1; i <= n; ++i) count += site.back(i) <= site.back(0);
    // expectation corrected: count / n * 100 -> 100 * count / n (recorded on TradingView).
    return 100.0 * count / n;
}

// The sum of the last n numbers given, missing while there are fewer.
inline double total(const Site& site, int n) {
    const std::vector<Call> numbers = site.numbers(n);
    if (static_cast<int>(numbers.size()) < n) return kMissing;
    double sum = 0.0;
    for (auto call = numbers.rbegin(); call != numbers.rend(); ++call) sum += call->source;
    return sum;
}

// wma(x, n): source[i] weighted n - i, from the n-th number on. A missing value
// leaves the last number standing, but a call without a number has no value.
inline double wma(const Site& site, int n) {
    if (!site.given() || std::isnan(total(site, n))) return kMissing;
    double sum = 0.0, weights = 0.0;
    for (int i = n - 1; i >= 0; --i) {
        sum += site.number_back(i) * (n - i);
        weights += n - i;
    }
    return sum / weights;
}

// hma(x, n): wma(2 * wma(x, n / 2) - wma(x, n), sqrt(n)), the outer one over the
// history of what it is given
inline double hma(const Site& site, int n) {
    Site inner, outer;
    for (const Call& call : site.calls()) {
        inner.give(call);
        outer.give({call.bar, 2.0 * wma(inner, n / 2) - wma(inner, n)});
    }
    return wma(outer, static_cast<int>(std::sqrt(static_cast<double>(n))));
}

// dev(x, n): the mean distance of source[0..n-1] from the mean of the last n
// numbers given
inline double dev(const Site& site, int n) {
    const double mean = total(site, n) / n;
    double sum = 0.0;
    for (int i = n - 1; i >= 0; --i) sum += std::abs(site.back(i) - mean);
    return sum / n;
}

// cci(x, n): the distance of x from that mean, over 0.015 times dev(x, n)
inline double cci(const Site& site, int n) {
    return (site.back(0) - total(site, n) / n) / (0.015 * dev(site, n));
}

// cog(x, n): minus the sum of source[i] * (i + 1), over the sum of the last n
// numbers given
inline double cog(const Site& site, int n) {
    double sum = 0.0;
    for (int i = 0; i < n; ++i) sum += site.back(i) * (i + 1);
    return -sum / total(site, n);
}

// The chart of the functions that read whole bars: made-up whole prices.
struct Quote {
    double high, low, close;
};

inline Quote quote(long long bar) {
    const double close = 100.0 + (bar * bar * 11 + bar * 17) % 101;
    return {close + 1.0 + bar % 3, close - 1.0 - bar % 2, close};
}

struct Chart {
    const char* name;
    bool charted, closes;   // whether the calls have a bar context, and it the closes
    std::vector<long long> bars;
};

// From bar `first` on, 5 bars of every 11, and six more skip the call after 20.
inline std::vector<long long> reached_bars(long long first) {
    std::vector<long long> bars;
    for (long long bar = first; bars.size() < 40; ++bar)
        if (bar * 7 % 11 < 5) bars.push_back(bars.size() < 20 ? bar : bar + 6);
    return bars;
}

// The first two bars, and behind them 5 bars of every 11 without a further gap.
inline std::vector<long long> reached_from_the_start() {
    std::vector<long long> bars{0, 1};
    for (long long bar = 2; bars.size() < 40; ++bar)
        if (bar * 7 % 11 < 5) bars.push_back(bar);
    return bars;
}

inline const std::vector<Chart>& charts() {
    static const std::vector<Chart> all = [] {
        std::vector<long long> every(40);
        for (int bar = 0; bar < 40; ++bar) every[bar] = bar;
        return std::vector<Chart>{
            {"skipped bars", true, true, reached_bars(0)},
            {"first reached later", true, true, reached_bars(8)},
            {"a context without closes", true, false, reached_bars(8)},
            {"every bar", true, true, every},
            {"no context", false, false, every},
        };
    }();
    return all;
}

// One call site on that chart up to its latest call.
class BarSite {
    bool closes_;
    std::vector<long long> bars_;

public:
    explicit BarSite(bool closes) : closes_(closes) {}
    void give(long long bar) { bars_.push_back(bar); }
    // The bars that reached the call.
    const std::vector<long long>& bars() const { return bars_; }
    // close[1] at call i: the chart's, or that of the call before where nobody
    // gives the chart's.
    double close_before(std::size_t i) const {
        if (closes_) return bars_[i] ? quote(bars_[i] - 1).close : kMissing;
        return i ? quote(bars_[i - 1]).close : kMissing;
    }
    // What the bar `back` bars before call i shows: the last call up to there.
    std::optional<Quote> held(std::size_t i, long long back) const {
        for (std::size_t call = i; call-- > 0;)
            if (bars_[call] <= bars_[i] - back) return quote(bars_[call]);
        return {};
    }
    // tr(first) at every call: the range of its bar, that close included.
    std::vector<double> ranges(bool first) const {
        std::vector<double> all;
        for (std::size_t i = 0; i < bars_.size(); ++i) {
            const Quote at = quote(bars_[i]);
            const double before = close_before(i), range = at.high - at.low;
            all.push_back(!std::isnan(before)
                ? std::max({range, std::abs(at.high - before), std::abs(at.low - before)})
                : first ? range : kMissing);
        }
        return all;
    }
};

// rma(x, n) over the calls: the mean of the first n numbers, then
// (x + (n - 1) * rma[1]) / n
inline double rma(const std::vector<double>& calls, int n) {
    double sum = 0.0, average = kMissing;
    int count = 0;
    for (const double x : calls) {
        if (std::isnan(x)) continue;
        if (++count <= n) sum += x;
        if (count == n) average = sum / n;
        if (count > n) average = (x + (n - 1) * average) / n;
    }
    return average;
}

// ema(x, n) over the calls: the first number, then ema[1] + 2 / (n + 1) * (x - ema[1])
inline double ema(const std::vector<double>& calls, int n) {
    double average = kMissing;
    for (const double x : calls)
        if (!std::isnan(x)) average = std::isnan(average) ? x : average + 2.0 / (n + 1) * (x - average);
    return average;
}

// kc(close, n, factor): the ema of the close, and the ema of tr round it
inline std::vector<double> kc(const BarSite& site, int n, double factor) {
    std::vector<double> closes;
    for (const long long bar : site.bars()) closes.push_back(quote(bar).close);
    const double middle = ema(closes, n), reach = factor * ema(site.ranges(false), n);
    return {middle, middle + reach, middle - reach};
}

// dmi(n, m): the moves of the high and the low since the call before, over tr,
// each in an rma, and the rma of how far the two sides are apart
inline std::vector<double> dmi(const BarSite& site, int n, int m) {
    const std::vector<double> ranges = site.ranges(false);
    std::vector<double> ups, downs, apart;
    double plus = kMissing, minus = kMissing;
    for (std::size_t i = 1; i < ranges.size(); ++i) {
        const Quote at = quote(site.bars()[i]), before = quote(site.bars()[i - 1]);
        const double up = at.high - before.high, down = before.low - at.low;
        ups.push_back(up > down && up > 0.0 ? up : 0.0);
        downs.push_back(down > up && down > 0.0 ? down : 0.0);
        const double range = rma({ranges.begin(), ranges.begin() + i + 1}, n);
        plus = 100.0 * rma(ups, n) / range;
        minus = 100.0 * rma(downs, n) / range;
        if (std::isnan(plus)) continue;
        apart.push_back(plus + minus == 0.0 ? 0.0 : 100.0 * std::abs(plus - minus) / (plus + minus));
    }
    return {plus, minus, rma(apart, m)};
}

// supertrend(factor, n): the bands of the call before are held against close[1],
// and the direction is 1 while the chart has no more than n bars.
inline std::vector<double> supertrend(const BarSite& site, double factor, int n) {
    const std::vector<double> ranges = site.ranges(true);
    double upper = 0.0, lower = 0.0, line = 0.0, direction = 1.0;
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        const Quote at = quote(site.bars()[i]);
        const double before = site.close_before(i), middle = (at.high + at.low) / 2.0;
        const double reach = factor * rma({ranges.begin(), ranges.begin() + i + 1}, n);
        const double above = std::isnan(upper) ? 0.0 : upper, below = std::isnan(lower) ? 0.0 : lower;
        upper = middle + reach < above || before > above ? middle + reach : above;
        lower = middle - reach > below || before < below ? middle - reach : below;
        if (site.bars()[i] < n) direction = 1.0;
        else if (line == above) direction = at.close > upper ? -1.0 : 1.0;
        else direction = at.close < lower ? 1.0 : -1.0;
        line = direction < 0.0 ? lower : upper;
    }
    return {line, direction};
}

// sar(start, step, most): the line starts on the chart's second bar, and a site
// that this bar skipped has none. A bar that skips a later call shows the high and
// low of the call before it.
inline double sar(const BarSite& site, double start, double step, double most) {
    const std::vector<long long>& bars = site.bars();
    if (bars.size() < 2 || bars[0] != 0 || bars[1] != 1) return kMissing;
    double line = kMissing, extreme = kMissing, speed = start;
    bool rises = false;
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const Quote at = quote(bars[i]), before = quote(bars[i] - 1);
        bool begins = i == 1;
        if (begins) {
            rises = at.close > before.close;
            line = rises ? before.low : before.high;
            extreme = rises ? at.high : at.low;
        }
        line = line + speed * (extreme - line);
        if (rises ? line > at.low : line < at.high) {
            begins = true;
            rises = !rises;
            line = rises ? std::min(at.low, extreme) : std::max(at.high, extreme);
            extreme = rises ? at.high : at.low;
            speed = start;
        }
        if (!begins && (rises ? at.high > extreme : at.low < extreme)) {
            extreme = rises ? at.high : at.low;
            speed = std::min(speed + step, most);
        }
        // Never above the lows of the two bars before, or below their highs.
        for (const long long back : {1, 2})
            if (const auto held = site.held(i, back))
                line = rises ? std::min(line, held->low) : std::max(line, held->high);
    }
    return line;
}

inline int failures = 0;

inline void check(const char* name, const char* stream, const char* how, const Call& call,
                  double got, double want) {
    if (std::isinf(want)) return;
    if (std::isnan(want) ? std::isnan(got) : std::memcmp(&got, &want, sizeof got) == 0) return;
    ++failures;
    std::printf("FAIL %s, %s, %s, bar %lld: got %.17g, want %.17g\n", name, stream, how, call.bar,
                got, want);
}

// Holds a rule against what TradingView printed at the recorded stream's calls
// 2, 3 and so on, with six decimals.
template <class Rule>
void printed(const char* name, Rule rule, const std::vector<double>& values) {
    Site site;
    for (std::size_t i = 0; i < 2 + values.size(); ++i) {
        const Call& call = streams().front().calls[i];
        site.give(call);
        if (i < 2) continue;
        const double got = rule(site), want = values[i - 2];
        if (std::isnan(want) ? std::isnan(got)
                             : std::fabs(got - want) <= 6e-7 * std::max(1.0, std::fabs(want))) continue;
        ++failures;
        std::printf("FAIL the rule of %s, bar %lld: got %.17g, printed %.17g\n", name, call.bar,
                    got, want);
    }
}

// Plays every stream through three objects: called once a bar, called again
// with other values first, and computed twice. However often a bar calls, one
// sample stays, the last call's. An indicator that never looks at the bars
// counts every compute, so it gets one a bar.
template <class Make, class Rule>
void play(const char* name, Make make, Rule rule, bool looks_at_bars = true) {
    for (const Stream& stream : streams()) {
        auto once = make(), again = make(), twice = make();
        Site site;
        for (std::size_t i = 0; i < stream.calls.size(); ++i) {
            const Call& call = stream.calls[i];
            std::optional<pineforge::ta::BarContextScope> chart;
            if (stream.charted) chart.emplace(call.bar, 0);
            site.give(call);
            const double want = rule(site);
            check(name, stream.name, "one call", call, once.compute(call.source), want);
            // On a chart a bar can reach the call first when it is calculated again.
            if (stream.charted && looks_at_bars && i % 3 == 0) again.recompute(call.source + 7.0);
            else again.compute(call.source + 7.0);
            again.recompute(kMissing);
            check(name, stream.name, "called again", call, again.recompute(call.source), want);
            if (!stream.charted || !looks_at_bars) continue;
            twice.compute(call.source + 7.0);
            check(name, stream.name, "computed twice", call, twice.compute(call.source), want);
        }
    }
}

// The answers of an indicator on whole bars as a list.
inline std::vector<double> fields(double value) { return {value}; }
inline std::vector<double> fields(const pineforge::ta::KCResult& r) { return {r.middle, r.upper, r.lower}; }
inline std::vector<double> fields(const pineforge::ta::DMIResult& r) { return {r.diplus, r.diminus, r.adx}; }
inline std::vector<double> fields(const pineforge::ta::SupertrendResult& r) { return {r.value, r.direction}; }

// Plays every chart, or the ones named, through three objects in the same way.
template <class Make, class Rule>
void play_bars(const char* name, Make make, Rule rule, const std::vector<Chart>& on = charts()) {
    for (const Chart& chart : on) {
        auto once = make(), again = make(), twice = make();
        BarSite site(chart.closes);
        for (std::size_t i = 0; i < chart.bars.size(); ++i) {
            const long long bar = chart.bars[i];
            std::optional<pineforge::ta::BarContextScope> scope;
            if (chart.charted)
                scope.emplace(bar, 0, chart.closes && bar ? quote(bar - 1).close : kMissing);
            site.give(bar);
            const std::vector<double> want = rule(site);
            const Quote at = quote(bar), other{at.high + 7.0, at.low - 5.0, at.close + 3.0};
            const auto hold = [&](const char* how, const std::vector<double>& got) {
                for (std::size_t k = 0; k < want.size(); ++k)
                    check(name, chart.name, how, {bar, at.close}, got[k], want[k]);
            };
            hold("one call", fields(once.compute(at.high, at.low, at.close)));
            if (chart.charted && i % 3 == 0) again.recompute(other.high, other.low, other.close);
            else again.compute(other.high, other.low, other.close);
            again.recompute(kMissing, at.low, at.close);
            hold("called again", fields(again.recompute(at.high, at.low, at.close)));
            if (!chart.charted) continue;
            twice.compute(other.high, other.low, other.close);
            hold("computed twice", fields(twice.compute(at.high, at.low, at.close)));
        }
    }
}

// kc and kcw take a source beside the bar, here its close.
template <class Channel>
struct OnClose {
    Channel channel;
    auto compute(double high, double low, double close) { return channel.compute(close, high, low, close); }
    auto recompute(double high, double low, double close) { return channel.recompute(close, high, low, close); }
};

inline std::vector<double> kcw(const BarSite& site, int n, double factor) {
    const std::vector<double> bands = kc(site, n, factor);
    return {(bands[1] - bands[2]) / bands[0]};
}

// A gap of a million million bars costs the places of the window alone.
template <class Object>
void long_gap(const char* name, Object object, double want, std::size_t doubles = 64) {
    double got = kMissing;
    for (const Call& call : {Call{0, 3.0}, Call{1000000000000, 5.0}}) {
        pineforge::ta::BarContextScope chart(call.bar, 0);
        got = object.compute(call.source);
        if (call.bar) check(name, "a long gap", "one call", call, got, want);
    }
    pineforge::OwnedStorage storage;
    object.observe_owned_storage(storage);
    const auto usage = storage.usage();
    if (usage.complete() && usage.storage_bytes() <= doubles * sizeof(double)) return;
    ++failures;
    std::printf("FAIL %s, a long gap: %llu bytes held\n", name,
                static_cast<unsigned long long>(usage.storage_bytes()));
}

inline int result() {
    std::printf("%s: %d failing rows\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures != 0;
}

}  // namespace ta_call_clocks
