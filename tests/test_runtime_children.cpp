// SPDX-License-Identifier: Apache-2.0
// The finer bars that a coarse one stands for are the same to the last bit as
// those of the walk that compared every equal time with the turning points.
#include <pineforge/runtime_children.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge;

int failures = 0;

// The former walk with its own price on the path, kept as it was.
double former_price(double t, double p0, double p1, double p2, double p3,
                    double len0, double len1, double len2, double total) {
    if (total <= 0.0) return p0;
    double d = t * total;
    if (d <= len0) {
        double frac = (len0 > 0.0) ? d / len0 : 0.0;
        return p0 + frac * (p1 - p0);
    }
    d -= len0;
    if (d <= len1) {
        double frac = (len1 > 0.0) ? d / len1 : 0.0;
        return p1 + frac * (p2 - p1);
    }
    d -= len1;
    double frac = (len2 > 0.0) ? d / len2 : 0.0;
    return p2 + frac * (p3 - p2);
}

struct Former {
    std::vector<Bar> children;
    int met = 0;  // turning points that are equal times as well
};

void former_walk(const Bar& bar, int ratio, int seconds, Former& out) {
    out.children.clear();
    out.met = 0;
    if (ratio == 1) return;
    const bool high_first = std::abs(bar.high - bar.open) < std::abs(bar.open - bar.low);
    const double p0 = bar.open, p3 = bar.close;
    const double p1 = high_first ? bar.high : bar.low;
    const double p2 = high_first ? bar.low : bar.high;
    const double len0 = std::fabs(p1 - p0);
    const double len1 = std::fabs(p2 - p1);
    const double len2 = std::fabs(p3 - p2);
    const double total = len0 + len1 + len2;
    const auto n = static_cast<std::int64_t>(ratio) + 1;
    double mandatory[4]{};
    int kept = 0;
    mandatory[kept++] = 0.0;
    if (total > 0) {
        mandatory[kept++] = len0 / total;
        mandatory[kept++] = (len0 + len1) / total;
    }
    mandatory[kept++] = 1.0;
    std::sort(mandatory, mandatory + kept);
    kept = static_cast<int>(std::unique(mandatory, mandatory + kept) - mandatory);
    if (n < kept) {
        kept = 2;
        mandatory[1] = 1.0;
    }
    const int uniform_count = static_cast<int>(n - kept);
    const auto turning = [&](double t) {
        return std::find(mandatory, mandatory + kept, t) != mandatory + kept;
    };
    std::int64_t extra_index = n;
    for (int i = 1; i <= uniform_count; ++i) {
        const double t = static_cast<double>(i) / (uniform_count + 1);
        if (turning(t)) --extra_index;
    }
    out.met = static_cast<int>(n - extra_index);
    int mandatory_index = 0, uniform_index = 1;
    const auto next_time = [&] {
        double uniform = 2;
        while (uniform_index <= uniform_count) {
            const double t = static_cast<double>(uniform_index) / (uniform_count + 1);
            if (!turning(t)) {
                uniform = t;
                break;
            }
            ++uniform_index;
        }
        const double extra = extra_index < n ? static_cast<double>(extra_index) / (n + 1) : 2;
        if (mandatory_index < kept && mandatory[mandatory_index] <= std::min(uniform, extra))
            return mandatory[mandatory_index++];
        if (extra < uniform) { ++extra_index; return extra; }
        ++uniform_index;
        return uniform;
    };
    next_time();
    double close = bar.open;
    for (int index = 0; index < ratio; ++index) {
        const double open = close;
        close = index == ratio - 1 ? bar.close
            : former_price(next_time(), p0, p1, p2, p3, len0, len1, len2, total);
        const double slice = bar.volume / static_cast<double>(ratio);
        const double volume = index == ratio - 1 ? bar.volume - slice * (ratio - 1) : slice;
        out.children.push_back({open, std::max(open, close), std::min(open, close), close, volume,
                                bar.timestamp + static_cast<std::int64_t>(index) * seconds * 1000});
    }
}

// C++ leaves the sign and the contents of a missing number to the compiler
// where two of them meet, so two missing numbers are equal.
bool same(double a, double b) {
    return std::memcmp(&a, &b, sizeof a) == 0 || (std::isnan(a) && std::isnan(b));
}

bool same(const Bar& a, const Bar& b) {
    return same(a.open, b.open) && same(a.high, b.high) && same(a.low, b.low)
        && same(a.close, b.close) && same(a.volume, b.volume) && a.timestamp == b.timestamp;
}

void report(const Bar& bar, int ratio, std::size_t index, const Bar& before, const Bar& now) {
    if (++failures > 10) return;
    std::fprintf(stderr, "ratio %d, child %zu of %a %a %a %a, volume %a, time %lld\n"
                 "  before %a %a %a %a %a %lld\n  now    %a %a %a %a %a %lld\n",
                 ratio, index, bar.open, bar.high, bar.low, bar.close, bar.volume,
                 static_cast<long long>(bar.timestamp), before.open, before.high, before.low,
                 before.close, before.volume, static_cast<long long>(before.timestamp), now.open,
                 now.high, now.low, now.close, now.volume, static_cast<long long>(now.timestamp));
}

void compare(const Bar& bar, int ratio, int seconds, Former& former) {
    former_walk(bar, ratio, seconds, former);
    const auto children = runtime_children(bar, {ratio, seconds});
    std::size_t index = 0;
    for (const auto& child : children) {
        if (index < former.children.size() && !same(former.children[index], child))
            return report(bar, ratio, index, former.children[index], child);
        if (++index > former.children.size()) break;  // one too many is enough
    }
    if (index != former.children.size() || children.size() != former.children.size()) {
        ++failures;
        std::fprintf(stderr, "ratio %d: %zu children, before %zu\n", ratio, index,
                     former.children.size());
    }
}

struct Draw {
    std::mt19937_64 random{20261223};

    int below(int n) { return static_cast<int>(random() % static_cast<std::uint64_t>(n)); }
    double fraction() { return static_cast<double>(random() >> 11) * 0x1.0p-53; }

    // Prices on a grid of ticks. In a narrow range many legs have no length,
    // and many turning points fall together or on an equal time.
    Bar ticks(int range, double tick) {
        const int open = below(5000) - 1000;
        const int close = open + below(2 * range + 1) - range;
        const int high = std::max(open, close) + below(range + 1);
        const int low = std::min(open, close) - below(range + 1);
        return {open * tick, high * tick, low * tick, close * tick, below(1000) * 0.125, 0};
    }
    // One or two turning points on equal times of this ratio. Of two, one can
    // stand half a step beside.
    Bar on_equal_times(int ratio) {
        const bool two = below(3) > 0;
        const int parts = std::max(two ? 3 : 2, ratio - (two ? 2 : 1));
        const int left = two ? 1 + below(parts - 2) : 0;
        const int right = left + 1 + below(parts - left - 1);
        const int beside = two ? below(3) : 0;
        const double first = beside == 1 ? left - 0.5 : left;
        const double second = beside == 2 ? right + 0.5 : right;
        // The path goes to the nearer extreme first, so the second one lies
        // farther out on the same side or far enough on the other.
        const double step = below(2) ? 0.25 : -0.25;
        const double open = 1000, near = open + step * first;
        const double far = near + (second > 3 * first ? -step : step) * (second - first);
        const double close = far + step * (parts - second);
        return {open, std::max(near, far), std::min(near, far), close, 1.0 + below(100), 0};
    }
    Bar any_size() {
        const double scale = std::ldexp(1.0, below(200) - 100);
        double p[4];
        for (double& price : p) price = scale * (fraction() - 0.25);
        if (below(5)) {
            const double high = std::max({p[0], p[1], p[2], p[3]});
            p[2] = std::min({p[0], p[1], p[2], p[3]});
            p[1] = high;
        }
        return {p[0], p[1], p[2], p[3], scale * fraction(), 0};
    }
    // One or two fields missing, endless, or at the edge of what a number holds.
    Bar odd() {
        using limits = std::numeric_limits<double>;
        const double values[] = {limits::quiet_NaN(), limits::infinity(), -limits::infinity(),
                                 limits::max(), -limits::max(), limits::min(),
                                 limits::denorm_min(), 0.0, -0.0};
        Bar bar = ticks(4, 0.25);
        double* const fields[] = {&bar.open, &bar.high, &bar.low, &bar.close, &bar.volume};
        for (int i = below(2); i >= 0; --i) *fields[below(5)] = values[below(9)];
        return bar;
    }
    Bar next(int ratio) {
        Bar bar;
        switch (below(8)) {
            case 0: bar = ticks(1, 0.25); break;
            case 1: bar = ticks(3, 0.01); break;
            case 2: bar = ticks(12, 0.25); break;
            case 3: bar = ticks(300, 0.1); break;
            case 4: case 5: bar = on_equal_times(ratio); break;
            case 6: bar = any_size(); break;
            default: bar = odd(); break;
        }
        bar.timestamp = (static_cast<std::int64_t>(below(2000001)) - 1000000) * 60000;
        return bar;
    }
};

void every_child_is_the_same(int bars, long limit) {
    Former former;
    for (const int ratio : {1, 2, 3, 4, 5, 7, 15, 60, 240, 1440}) {
        Draw draw;
        long met[3]{};
        const long count = std::min<long>(bars, std::max(1L, limit / ratio));
        for (long i = 0; i < count; ++i) {
            const Bar bar = draw.next(ratio);
            compare(bar, ratio, 1 + draw.below(300), former);
            ++met[former.met];
        }
        std::printf("ratio %d: %ld bars, %ld with one turning point on an equal time, %ld with two\n",
                    ratio, count, met[1], met[2]);
        // One turning point can meet an equal time from three children on, two from five on.
        if ((met[1] > 0) != (ratio > 2) || (met[2] > 0) != (ratio > 4)) {
            ++failures;
            std::fprintf(stderr, "ratio %d: the bars miss a case\n", ratio);
        }
    }
}

// A copy goes on by itself, and both forms of the step lead to the same child.
void steps_and_copies() {
    const auto children = runtime_children({100, 103, 98, 101, 70, 60000}, {7, 60});
    auto it = children.begin();
    int seen = 0;
    for (const auto& child : children) {
        auto copy = it;
        const auto left = it++;
        const bool passed = left == copy && left != it && same(*left, child) && same(copy->close, child.close)
            && ++copy == it && (it == children.end() || same(*copy, *it));
        if (!passed) {
            ++failures;
            std::fprintf(stderr, "child %d: a copy or a step went elsewhere\n", seen);
        }
        ++seen;
    }
    if (seen != 7 || children.size() != 7 || it != children.end()) {
        ++failures;
        std::fprintf(stderr, "%d of 7 children, size %zu\n", seen, children.size());
    }
}

void refusals() {
    for (const RuntimeSubdivision wrong : {RuntimeSubdivision{0, 60}, RuntimeSubdivision{-3, 60},
                                           RuntimeSubdivision{5, 0}, RuntimeSubdivision{5, -60}}) {
        try {
            (void)runtime_children({1, 1, 1, 1, 1, 0}, wrong);
        } catch (const std::invalid_argument&) {
            continue;
        }
        ++failures;
        std::fprintf(stderr, "ratio %d of %d seconds was taken\n", wrong.ratio, wrong.seconds);
    }
}
}  // namespace

// Two optional numbers: the bars for each ratio, and the children for each ratio at most.
int main(int argc, char** argv) {
    every_child_is_the_same(argc > 1 ? std::atoi(argv[1]) : 20000,
                            argc > 2 ? std::atol(argv[2]) : 1000000L);
    steps_and_copies();
    refusals();
    if (failures) std::fprintf(stderr, "%d failures\n", failures);
    return failures ? 1 : 0;
}
