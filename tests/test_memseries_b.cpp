#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_ma.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

template<class Make>
auto construct(std::size_t pages, Make make, int length) {
    WindowCacheScope scope({pages});
    return make(length);
}

template<class Site, class... Args>
double call(Site& site, bool again, Args... args) {
    return again ? site.recompute(args...) : site.compute(args...);
}

template<std::size_t Arrays = 1, class Make, class Step>
bool compare(const char* name, std::size_t windows, Make make, Step step) {
    // Cross a page boundary with one line per array. Also exercise bypass
    // and, for a pair, the odd page that goes to the first array alone.
    for (std::size_t pages = 0; pages <= Arrays; ++pages) {
        constexpr auto chunk = detail::WindowValues<double>::kChunk;
        const int length = pages == Arrays ? static_cast<int>(chunk) + 7 : 37;
        auto small = construct(pages, make, length);
        auto large = construct(CacheDefaults::ta_default_pages, make, length);
        bool saw_value = false;
        for (int i = 0; i < length + 24; ++i) {
            // Exercise ties, missing values, the two signs of zero and replacement
            // both before and after wrap. Run outside either constructor scope.
            for (bool again : {false, true}) {
                if (again && i % 7 != 0 && i != length) continue;
                const double value = i == 3 || i == length + 12 ? na<double>()
                    : (i % 11 == 0 ? -0.0 : static_cast<double>((i * 13 + again) % 17));
                const double actual = step(small, value, i, again, length);
                const double expected = step(large, value, i, again, length);
                if (std::memcmp(&actual, &expected, sizeof(double)) != 0) {
                    std::fprintf(stderr, "FAIL %s pages=%zu call=%d repeat=%d: %a vs %a\n",
                                 name, pages, i, again, actual, expected);
                    return false;
                }
                saw_value |= std::isfinite(expected);
            }
        }
        OwnedStorage storage, resident;
        small.observe_owned_storage(storage);
        large.observe_owned_storage(resident);
        const auto usage = storage.usage();
        const auto ordinary = resident.usage();
        if (!usage.complete() || !ordinary.complete() || !saw_value) {
            std::fprintf(stderr, "NOT COMPARED %s: complete=%d/%d finite=%d, need all true\n",
                         name, usage.complete(), ordinary.complete(), saw_value);
            return false;
        }
        if (ordinary.backing_bytes != 0) {
            std::fprintf(stderr, "FAIL %s: default backing=%llu, expected resident\n",
                         name, static_cast<unsigned long long>(ordinary.backing_bytes));
            return false;
        }
        // Companion arrays split one allowance. Replay histories are separate windows.
        const auto budget = windows * pages * chunk * sizeof(double);
        if (usage.resident_payload_bytes > budget || usage.backing_bytes == 0) {
            std::fprintf(stderr, "FAIL %s pages=%zu: payload=%llu limit=%zu backing=%llu (need spill)\n",
                         name, pages, static_cast<unsigned long long>(usage.resident_payload_bytes),
                         budget, static_cast<unsigned long long>(usage.backing_bytes));
            return false;
        }
    }
    return true;
}

template<class Site>
auto fixed(int length) { return Site(length); }

template<class Site>
auto series(int) { return Site{}; }

// Change the requested length after the first full window, including on a repeat.
int requested(int i, bool again, int length) {
    return i > length + 6 || (i == length && again) ? length - 2 : length;
}

// The view must show all ranks in their order, including tied zeros and
// missing values. With caching off, none of them may remain resident.
bool ranks_in_order() {
    WindowCacheScope scope({0});
    ta::PercentileWindow ranks(4);
    const auto missing = na<double>();
    const auto infinity = std::numeric_limits<double>::infinity();
    const auto matches = [](const ta::PercentileWindow::RankedView& view,
                            std::initializer_list<double> expected) {
        if (view.size() != expected.size()) return false;
        std::size_t i = 0;
        for (const double value : expected) {
            const double held = view[i++];
            if (std::memcmp(&held, &value, sizeof(double)) != 0) return false;
        }
        return true;
    };
    // expectation corrected: separated zeros -> adjacent zeros, because the
    // first equal rank puts the arriving zero on the near side of the gap.
    if (ranks.repush_paged(-0.0).size() || ranks.push_paged(missing).size() || ranks.push_paged(0.0).size() ||
        !matches(ranks.push_paged(1), {-0.0, 0.0, missing, 1}) ||
        !matches(ranks.push_paged(-1), {-1, 0.0, missing, 1}) ||
        !matches(ranks.repush_paged(infinity), {0.0, missing, 1, infinity}) ||
        !matches(ranks.repush_paged(-infinity), {-infinity, 0.0, missing, 1})) {
        std::fprintf(stderr, "FAIL percentile ranks: warmup or replacement order\n");
        return false;
    }
    const auto result = ranks.push_paged(-0.0);
    if (!matches(result, {-infinity, 0.0, -0.0, 1})) {
        std::fprintf(stderr, "FAIL percentile ranks: eviction or signed zero order\n");
        return false;
    }
    OwnedStorage storage;
    ranks.observe_owned_storage(storage);
    const auto usage = storage.usage();
    if (!usage.complete()) {
        std::fprintf(stderr, "NOT COMPARED percentile ranks: complete=0 expected=1\n");
        return false;
    }
    if (!usage.backing_bytes || usage.resident_payload_bytes) {
        std::fprintf(stderr, "FAIL percentile ranks: expected nothing in memory\n");
        return false;
    }
    auto copy = construct(CacheDefaults::ta_default_pages, fixed<ta::PercentileWindow>, 64);
    copy = ranks;
    OwnedStorage checkpoint;
    copy.observe_owned_storage(checkpoint);
    const auto copied = checkpoint.usage();
    if (!copied.complete()) {
        std::fprintf(stderr, "NOT COMPARED percentile copy: complete=0 expected=1\n");
        return false;
    }
    if (copied.resident_payload_bytes || !copied.backing_bytes ||
        !matches(copy.repush_paged(missing), {-infinity, 0.0, 1, missing}) ||
        !matches(result, {-infinity, 0.0, -0.0, 1})) {
        std::fprintf(stderr, "FAIL percentile copy: ranks in memory or shared replacement\n");
        return false;
    }
    return true;
}

} // namespace

int main() {
    using namespace pineforge;
    bool ok = true;
    const auto unary = [](auto& site, double x, int, bool again, int) {
        return call(site, again, x);
    };
    // 599: one chronological store.
    ok &= compare("cog", 1, fixed<ta::COG>, unary);
    // 600: one input window, including missing values.
    ok &= compare("linreg", 1, fixed<ta::Linreg>,
        [](auto& site, double x, int i, bool again, int) {
            return call(site, again, x, i % 3);
        });
    // 600, 613: replay history and the rebuilt fixed window.
    ok &= compare("series_linreg", 2, series<source::SeriesLinreg>,
        [](auto& site, double x, int i, bool again, int n) {
            return call(site, again, x, i % 3, requested(i, again, n));
        });
    // 601: the preceding values and the current one share one ring.
    ok &= compare("percent_rank", 1, fixed<ta::PercentRank>, unary);
    // 601, 624: the history of the source alone.
    // expectation corrected: 2 -> 1, because the class ranks that history itself
    // and rebuilds no fixed window beside it.
    ok &= compare("series_percent_rank", 1, series<source::SeriesPercentrank>,
        [](auto& site, double x, int i, bool again, int n) {
            return call(site, again, x, requested(i, again, n));
        });
    // Both coordinates share the fixed window.
    ok &= compare<2>("correlation", 1, fixed<ta::Correlation>,
        [](auto& site, double x, int i, bool again, int) {
            return call(site, again, x, i % 19 + again);
        });
    ok &= compare<2>("series_correlation", 3, series<source::SeriesCorrelation>,
        [](auto& site, double x, int i, bool again, int n) {
            return call(site, again, x, i % 19 + again, requested(i, again, n));
        });
    const auto percentile = [](auto& site, double x, int i, bool again, int) {
        return call(site, again, x, (i % 5) * 25.0);
    };
    // Chronology and rank order share the fixed window.
    ok &= compare<2>("nearest_rank", 1, fixed<ta::PercentileNearestRank>, percentile);
    ok &= compare<2>("linear_interpolation", 1, fixed<ta::PercentileLinearInterpolation>, percentile);
    ok &= compare<2>("series_linear", 2, series<source::SeriesPercentileLinear>,
        [](auto& site, double x, int i, bool again, int n) {
            return call(site, again, x, 62.5, requested(i, again, n));
        });
    ok &= compare<2>("series_nearest", 2, series<source::SeriesPercentileNearestRank>,
        [](auto& site, double x, int i, bool again, int n) {
            return call(site, again, x, requested(i, again, n), 37.5);
        });
    // 612: the shared positional lag, including the missing position.
    ok &= compare("positional_lag", 1, fixed<source::PineMom>, unary);
    ok &= ranks_in_order();
    return ok ? 0 : 1;
}
