#include "engine_internal.hpp"

#include <pineforge/magnifier.hpp>
#include <pineforge/runtime_children.hpp>
#include <atomic>
#include <cmath>
#include <algorithm>

namespace pineforge {

namespace {
// The direct four-sample path's test switch and probe
// (internal::set_direct_endpoints, internal::count_endpoint_paths; the
// optional-hook and quiet-point changes). A sampler call only reads the mode: the shipped one is 0, direct and
// uncounted.
constexpr unsigned kEndpointsGeneralOnly = 1u;
constexpr unsigned kEndpointsCounting = 2u;
std::atomic<unsigned> endpoint_path_mode{0u};
std::atomic<std::uint64_t> endpoint_path_direct{0};
std::atomic<std::uint64_t> endpoint_path_general{0};
}  // namespace

namespace internal {
void set_direct_endpoints(bool enabled) noexcept {
    if (enabled) {
        endpoint_path_mode.fetch_and(~kEndpointsGeneralOnly, std::memory_order_relaxed);
    } else {
        endpoint_path_mode.fetch_or(kEndpointsGeneralOnly, std::memory_order_relaxed);
    }
}

void count_endpoint_paths(bool enabled) noexcept {
    if (!enabled) {
        endpoint_path_mode.fetch_and(~kEndpointsCounting, std::memory_order_relaxed);
        return;
    }
    endpoint_path_direct.store(0, std::memory_order_relaxed);
    endpoint_path_general.store(0, std::memory_order_relaxed);
    endpoint_path_mode.fetch_or(kEndpointsCounting, std::memory_order_relaxed);
}

EndpointPathCounts endpoint_path_counts() noexcept {
    EndpointPathCounts counts;
    counts.direct = endpoint_path_direct.load(std::memory_order_relaxed);
    counts.general = endpoint_path_general.load(std::memory_order_relaxed);
    return counts;
}
}  // namespace internal

// ─── path_at ─────────────────────────────────────────────────────────────────

namespace {

inline double price_at(double t, double p0, double p1, double p2, double p3,
                       double len0, double len1, double len2, double total) {
    if (total <= 0.0) return p0;  // degenerate: all points equal

    double d = t * total;  // distance along the path

    if (d <= len0) {
        // Segment 0: p0 -> p1
        double frac = (len0 > 0.0) ? d / len0 : 0.0;
        return p0 + frac * (p1 - p0);
    }
    d -= len0;
    if (d <= len1) {
        // Segment 1: p1 -> p2
        double frac = (len1 > 0.0) ? d / len1 : 0.0;
        return p1 + frac * (p2 - p1);
    }
    d -= len1;
    // Segment 2: p2 -> p3
    double frac = (len2 > 0.0) ? d / len2 : 0.0;
    return p2 + frac * (p3 - p2);
}

// ─── sample_price_path helpers (file-local) ──────────────────────────────────
//
// Bundles the four OHLC waypoints + the three segment lengths + total path
// length so ``compute_ohlc_path_legs`` can return them as one struct, sparing
// ``sample_price_path`` from juggling eight independent locals.
struct OhlcPathLegs {
    double p0, p1, p2, p3;
    double len0, len1, len2;
    double total;
};

// Construct the 3-segment OHLC waypoint path in the leg order the caller
// resolved: O -> H -> L -> C when `high_first`, otherwise O -> L -> H -> C.
// The public sampler resolves it with TradingView-style first-leg selection
// (internal::bar_path_uses_high_first: high first when the open is closer to
// the high, ties low-first), which mirrors the order-fill path exactly so
// magnifier sampling lines up with intra-bar fill resolution; the native
// intrabar driver passes the order its run declares (NativeRunSpec::
// path_order), so a forced order steers the sampling too.
OhlcPathLegs compute_ohlc_path_legs(const Bar& bar, bool high_first) {
    OhlcPathLegs legs;
    legs.p0 = bar.open;
    legs.p3 = bar.close;

    if (high_first) {
        // Open nearer high: O -> H -> L -> C
        legs.p1 = bar.high;
        legs.p2 = bar.low;
    } else {
        // Open nearer low (or tied): O -> L -> H -> C
        legs.p1 = bar.low;
        legs.p2 = bar.high;
    }

    legs.len0 = std::fabs(legs.p1 - legs.p0);
    legs.len1 = std::fabs(legs.p2 - legs.p1);
    legs.len2 = std::fabs(legs.p3 - legs.p2);
    legs.total = legs.len0 + legs.len1 + legs.len2;
    return legs;
}

// ENDPOINTS distribution: always include the exact turning points — t=0 (O),
// boundary0 = len0/total, boundary1 = (len0+len1)/total, t=1 (C) — and fill
// any remaining slots with uniform t-values, dedup'd against the mandatory
// set. Falls back to plain uniform when the bar is degenerate (total==0).
// `t_values` holds N values on entry and all N on return; the mandatory set
// (at most four) lives on the stack and the uniform fill is written straight
// into `t_values`, so no scratch outlives the call (the optional-hook and quiet-point changes: these were
// two thread_local vectors, a TLS-descriptor call per use in a dlopen'd
// strategy). The arithmetic, the dedup and both sorts are the ones they fed.
void fill_endpoints_t_values(std::vector<double>& t_values, int N,
                              double len0, double len1, double total) {
    if (total <= 0.0) {
        // Degenerate: all same price
        for (int i = 0; i < N; ++i)
            t_values[i] = static_cast<double>(i) / (N - 1);
        return;
    }
    double b0 = len0 / total;
    double b1 = (len0 + len1) / total;

    // Collect mandatory points
    double mandatory[4] = {0.0, b0, b1, 1.0};
    // Remove duplicates (e.g. if a segment has zero length)
    std::sort(mandatory, mandatory + 4);
    const int kept = static_cast<int>(std::unique(mandatory, mandatory + 4) - mandatory);

    if (N == kept) {
        // Exact match: use all mandatory points
        for (int i = 0; i < N; ++i)
            t_values[i] = mandatory[i];
        return;
    }
    if (N < kept) {
        // Fewer samples than mandatory points — use evenly spaced
        t_values[0] = 0.0;
        t_values[N - 1] = 1.0;
        for (int i = 1; i < N - 1; ++i)
            t_values[i] = static_cast<double>(i) / (N - 1);
        return;
    }
    // Start with mandatory, fill remaining with uniform
    int remaining = N - kept;
    int filled = 0;
    for (; filled < kept; ++filled)
        t_values[filled] = mandatory[filled];
    for (int i = 1; i <= remaining; ++i) {
        double t = static_cast<double>(i) / (remaining + 1);
        // Avoid duplicating mandatory points. A turn's time is a quotient of
        // price differences, so an even time that lies on it is seldom the
        // same number to the last bit.
        if (std::none_of(mandatory, mandatory + kept,
                         [t](double turn) { return std::fabs(t - turn) < 1e-12; }))
            t_values[filled++] = t;
    }
    // If we still need more (because some uniform pts coincided
    // with mandatory), fill with finer uniform
    while (filled < N) {
        double t = static_cast<double>(filled) / (N + 1);
        t_values[filled++] = t;
    }
    std::sort(t_values.begin(), t_values.end());
}

}  // namespace

double path_at(double t, double p0, double p1, double p2, double p3,
               double len0, double len1, double len2, double total) {
    return price_at(t, p0, p1, p2, p3, len0, len1, len2, total);
}

// ─── the finer bars that a coarse one stands for ─────────────────────────────

#ifndef NDEBUG
namespace internal { thread_local std::uint64_t lower_tf_syntheses_for_test = 0, child_time_quotients_for_test = 0; }
#endif

namespace {
// Every time of the walk is one quotient. A Debug build counts them.
inline double quotient(double part, double whole) {
#ifndef NDEBUG
    ++internal::child_time_quotients_for_test;
#endif
    return part / whole;
}
}  // namespace

RuntimeChildren::RuntimeChildren(const Bar& bar, RuntimeSubdivision subdivision)
    : bar_(bar), subdivision_(subdivision) {
    if (subdivision.ratio <= 0 || subdivision.seconds <= 0)
        throw std::invalid_argument("invalid runtime bar subdivision");
#ifndef NDEBUG
    ++internal::lower_tf_syntheses_for_test;
#endif
    const int ratio = subdivision.ratio;
    if (ratio == 1) { subdivision_.ratio = 0; return; }
    const auto legs = compute_ohlc_path_legs(bar, internal::bar_path_uses_high_first(bar));
    point_[0] = legs.p0; point_[1] = legs.p1; point_[2] = legs.p2; point_[3] = legs.p3;
    leg_[0] = legs.len0; leg_[1] = legs.len1; leg_[2] = legs.len2;
    length_ = legs.total;
    slice_ = bar.volume / static_cast<double>(ratio);
    last_volume_ = bar.volume - slice_ * (ratio - 1);

    // The turning points inside the path, each once. Two children have room
    // for one time between them, so two turning points are both left out.
    double turns[2]{};
    int inside = 0;
    if (legs.total > 0) {
        for (const double along : {legs.len0, legs.len0 + legs.len1}) {
            const double t = quotient(along, legs.total);
            if (t > 0 && t < 1 && (inside == 0 || t != turns[0])) turns[inside++] = t;
        }
    }
    if (inside >= ratio) inside = 0;
    parts_ = ratio - inside;

    // A turning point that is an equal time as well stands in that row
    // already, and fill_endpoints_t_values's finer time takes its place. Only
    // the nearest whole number can give the turning point as its quotient.
    int met = 0, single = 0;
    for (int i = 0; i < inside; ++i) {
        const int nearest = static_cast<int>(turns[i] * parts_ + 0.5);
        if (quotient(nearest, parts_) == turns[i]) ++met;
        else single_times_[single++] = turns[i];
    }
    const double times = static_cast<double>(ratio) + 1;
    for (; met > 0; --met) single_times_[single++] = quotient(times - met, times + 1);
    if (single_times_[1] < single_times_[0]) std::swap(single_times_[0], single_times_[1]);
}

RuntimeChildren::iterator RuntimeChildren::begin() const {
    iterator first(this, 0);
    if (subdivision_.ratio == 0) return first;
    first.index_ = -1;
    first.equal_time_ = quotient(1, parts_);
    first.child_.close = bar_.open;
    ++first;
    return first;
}

RuntimeChildren::iterator& RuntimeChildren::iterator::operator++() {
    const auto& p = *parent_;
    const int last = p.subdivision_.ratio - 1;
    if (++index_ > last) return *this;
    const double open = child_.close;
    double close = p.bar_.close, volume = p.last_volume_;
    if (index_ < last) {
        // The two rows of times rise. Only the time that is taken is replaced.
        double t = p.single_times_[single_];
        if (t < equal_time_) {
            ++single_;
        } else {
            t = equal_time_;
            equal_time_ = quotient(++equal_, p.parts_);
        }
        close = price_at(t, p.point_[0], p.point_[1], p.point_[2], p.point_[3],
                         p.leg_[0], p.leg_[1], p.leg_[2], p.length_);
        volume = p.slice_;
    }
    child_ = {open, std::max(open, close), std::min(open, close), close, volume,
              p.bar_.timestamp + static_cast<std::int64_t>(index_) * p.subdivision_.seconds * 1000};
    return *this;
}

// ─── the direct four-sample ENDPOINTS path ───────────────────────────────────

bool internal::sample_endpoints4(const Bar& bar, bool high_first, double out[4]) noexcept {
    const OhlcPathLegs legs = compute_ohlc_path_legs(bar, high_first);
    // fill_endpoints_t_values's own cases: a degenerate or non-finite path is
    // not this one.
    if (!(legs.total > 0.0) || !std::isfinite(legs.total)) return false;
    // Its mandatory times {0, b0, b1, 1} are already ascending on a finite
    // positive path -- 0 <= len0 <= len0 + len1 <= total, and rounding keeps
    // that order. Only equal times leave a slot for the general sampler
    // to fill with an interior point.
    const double b0 = legs.len0 / legs.total;
    const double b1 = (legs.len0 + legs.len1) / legs.total;
    if (b0 == 0.0 || b0 == b1 || b1 == 1.0) return false;
    // The four t-values mapped exactly as the general routine maps them, its
    // two endpoints written as it overwrites them.
    out[0] = legs.p0;
    out[1] = path_at(b0, legs.p0, legs.p1, legs.p2, legs.p3,
                     legs.len0, legs.len1, legs.len2, legs.total);
    out[2] = path_at(b1, legs.p0, legs.p1, legs.p2, legs.p3,
                     legs.len0, legs.len1, legs.len2, legs.total);
    out[3] = legs.p3;
    return true;
}

// ─── sample_price_path ───────────────────────────────────────────────────────

std::vector<double> sample_price_path(const Bar& bar, int n_samples,
                                       MagnifierDistribution dist) {
    std::vector<double> result;
    sample_price_path(bar, n_samples, dist, result);
    return result;
}

void sample_price_path(const Bar& bar, int n_samples,
                       MagnifierDistribution dist, std::vector<double>& out) {
    internal::sample_price_path_ordered(bar, internal::bar_path_uses_high_first(bar),
                                        n_samples, dist, out);
}

void internal::sample_price_path_ordered(const Bar& bar, bool high_first, int n_samples,
                                         MagnifierDistribution dist, std::vector<double>& out) {
    if (n_samples < 2) n_samples = 2;

    // Four ENDPOINTS samples of a bar whose four turning times are distinct
    // are the turning points themselves: taken directly, without the t-value
    // pass below (the optional-hook and quiet-point changes).
    if (n_samples == 4 && dist == MagnifierDistribution::ENDPOINTS) {
        const unsigned mode = endpoint_path_mode.load(std::memory_order_relaxed);
        double four[4];
        const bool direct = (mode & kEndpointsGeneralOnly) == 0
            && sample_endpoints4(bar, high_first, four);
        if (mode & kEndpointsCounting) {
            (direct ? endpoint_path_direct : endpoint_path_general)
                .fetch_add(1, std::memory_order_relaxed);
        }
        if (direct) {
            out.assign(four, four + 4);
            return;
        }
    }

    OhlcPathLegs legs = compute_ohlc_path_legs(bar, high_first);

    // Generate t-values based on distribution, into the caller's buffer
    // (assign keeps its capacity); they are mapped to prices in place below.
    int N = n_samples;
    out.assign(N, 0.0);
    std::vector<double>& t_values = out;

    switch (dist) {
    case MagnifierDistribution::UNIFORM:
        for (int i = 0; i < N; ++i)
            t_values[i] = static_cast<double>(i) / (N - 1);
        break;

    case MagnifierDistribution::COSINE:
        for (int i = 0; i < N; ++i)
            t_values[i] = 0.5 * (1.0 - std::cos(M_PI * i / (N - 1)));
        break;

    case MagnifierDistribution::TRIANGLE: {
        // Triangle CDF: denser at midpoints of each segment
        // Use a triangle distribution centered at t=0.5
        for (int i = 0; i < N; ++i) {
            double u = static_cast<double>(i) / (N - 1);  // uniform in [0,1]
            // Triangle CDF inverse: maps uniform to triangle-distributed
            if (u <= 0.5)
                t_values[i] = 0.5 * std::sqrt(2.0 * u);
            else
                t_values[i] = 1.0 - 0.5 * std::sqrt(2.0 * (1.0 - u));
        }
        break;
    }

    case MagnifierDistribution::ENDPOINTS:
        fill_endpoints_t_values(t_values, N, legs.len0, legs.len1, legs.total);
        break;

    case MagnifierDistribution::FRONT_LOADED: {
        // Quadratic easing toward 0 so sample density is highest near bar.open.
        // Useful when the user wants to emphasize opening-impulse price action
        // (e.g. breakout markets where most volume concentrates in the first
        // few ticks of the bar).
        for (int i = 0; i < N; ++i) {
            double u = static_cast<double>(i) / (N - 1);
            t_values[i] = u * u;
        }
        break;
    }

    case MagnifierDistribution::BACK_LOADED: {
        // Inverse of FRONT_LOADED — density highest near bar.close. Useful
        // for strategies expecting most intra-bar movement in the last part
        // of the bar (e.g. session-close runs).
        for (int i = 0; i < N; ++i) {
            double u = static_cast<double>(i) / (N - 1);
            t_values[i] = 1.0 - (1.0 - u) * (1.0 - u);
        }
        break;
    }
    }

    // Map t-values to prices, each in its own slot.
    for (int i = 0; i < N; ++i)
        out[i] = path_at(t_values[i], legs.p0, legs.p1, legs.p2, legs.p3,
                         legs.len0, legs.len1, legs.len2, legs.total);

    // Guarantee exact endpoints
    out[0] = legs.p0;
    out[N - 1] = legs.p3;
}

// ─── sample_price_path_volume_weighted ───────────────────────────────────────

static int volume_weighted_sample_count(const Bar& bar, int base_samples,
                                        double mean_volume, int min_samples,
                                        int max_samples) {
    // An invalid count or range gets just the two path endpoints, before scaling.
    if (base_samples < 2 || min_samples < 2 || max_samples < min_samples) return 2;
    int n = base_samples;
    // Only scale when we have a meaningful volume reference.
    if (mean_volume > 0.0 && bar.volume > 0.0) {
        double ratio = bar.volume / mean_volume;
        // Clamp the scaling factor to avoid wild swings on thin/bursty bars.
        if (ratio < 0.25) ratio = 0.25;
        if (ratio > 4.0) ratio = 4.0;
        n = static_cast<int>(std::round(base_samples * ratio));
    }
    if (n < min_samples) n = min_samples;
    if (n > max_samples) n = max_samples;
    return n;
}

std::vector<double> sample_price_path_volume_weighted(const Bar& bar,
                                                       int base_samples,
                                                       double mean_volume,
                                                       int min_samples,
                                                       int max_samples,
                                                       MagnifierDistribution dist) {
    int n = volume_weighted_sample_count(bar, base_samples, mean_volume,
                                         min_samples, max_samples);
    return sample_price_path(bar, n, dist);
}

void sample_price_path_volume_weighted(const Bar& bar,
                                       int base_samples,
                                       double mean_volume,
                                       int min_samples,
                                       int max_samples,
                                       MagnifierDistribution dist,
                                       std::vector<double>& out) {
    int n = volume_weighted_sample_count(bar, base_samples, mean_volume,
                                         min_samples, max_samples);
    sample_price_path(bar, n, dist, out);
}

void internal::sample_price_path_volume_weighted_ordered(
        const Bar& bar, bool high_first, int base_samples, double mean_volume,
        int min_samples, int max_samples, MagnifierDistribution dist,
        std::vector<double>& out) {
    int n = volume_weighted_sample_count(bar, base_samples, mean_volume,
                                         min_samples, max_samples);
    sample_price_path_ordered(bar, high_first, n, dist, out);
}

} // namespace pineforge
