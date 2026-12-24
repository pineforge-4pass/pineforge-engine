#include <pineforge/magnifier.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// docs/pages/magnifier.md, "Where the samples lie", is the written rule of the samples that a bar's own way gets. This
// test works each of them out from that text and asks the library for the same: for all six modes, up to 13 samples and
// for 32, on bars that go to the low first and to the high first, that open or close at a corner, whose even places lie
// on corners, and on one that never moves. Then it does the same with the number of samples by volume.

namespace {
using namespace pineforge;
using Mode = MagnifierDistribution;

constexpr Mode modes[]{Mode::UNIFORM, Mode::COSINE, Mode::TRIANGLE, Mode::ENDPOINTS, Mode::FRONT_LOADED,
                       Mode::BACK_LOADED};
constexpr const char* names[]{"uniform", "cosine", "triangle", "endpoints", "front loaded", "back loaded"};

struct Named {
    const char* name;
    Bar bar;
};
const std::vector<Named> bars{{"nearer to its low", {100, 110, 94, 96, 1000, 0}},
                              {"nearer to its high", {109, 112, 90, 110, 1000, 0}},
                              {"as far from both", {100, 110, 90, 105, 1000, 0}},
                              {"that opens at its low", {100, 108, 100, 104, 1000, 0}},
                              {"that opens at its high", {108, 108, 100, 103, 1000, 0}},
                              {"that closes at its high", {102, 111, 100, 111, 1000, 0}},
                              {"that only rises", {100, 110, 100, 110, 1000, 0}},
                              {"with corners at a fifth and four fifths", {100, 100.4, 99.8, 100.2, 1000, 0}},
                              {"that never moves", {100, 100, 100, 100, 1000, 0}}};

// "A bar's way goes from its open to the nearer of high and low, on to the other one and to the close. Where both are
// equally far, the low comes first."
struct Way {
    std::vector<double> corners, legs;
    double length = 0;

    explicit Way(const Bar& bar) {
        const bool high_first = bar.high - bar.open < bar.open - bar.low;
        corners = {bar.open, high_first ? bar.high : bar.low, high_first ? bar.low : bar.high, bar.close};
        for (std::size_t i = 0; i + 1 < corners.size(); ++i) {
            legs.push_back(std::fabs(corners[i + 1] - corners[i]));
            length += legs.back();
        }
    }
    // "A place on the way is told by its part t of the whole length, measured in price."
    double price(double t) const {
        double left = t * length;
        for (std::size_t i = 0; i < legs.size(); ++i) {
            if (left <= legs[i] && legs[i] > 0)
                return corners[i] + (corners[i + 1] - corners[i]) * left / legs[i];
            left -= legs[i];
        }
        return corners.back();
    }
    // "Of two at the same place [...] one counts."
    std::vector<double> places() const {
        std::vector<double> all{0};
        double gone = 0;
        for (const double leg : legs) {
            gone += leg;
            if (leg > 0) all.push_back(gone / length);
        }
        return all;
    }
};

// The places of n samples in their order, from two samples on.
std::vector<double> places_of(const Way& way, Mode mode, int n) {
    std::vector<double> places;
    const auto corners = way.places();
    const int more = n - static_cast<int>(corners.size());
    if (mode == Mode::ENDPOINTS && more >= 0) {
        places = corners;
        for (int k = 1; k <= more; ++k) {
            const double t = k / (more + 1.0);
            // "Such a place that is a corner as well (they differ by less than 1e-12) counts once."
            const bool corner = std::any_of(corners.begin(), corners.end(),
                                            [t](double at) { return std::fabs(at - t) < 1e-12; });
            if (!corner) places.push_back(t);
        }
        // "If m samples are left over then, they lie at the places k / (N + 1) with k from N - m to N - 1."
        const int left = n - static_cast<int>(places.size());
        for (int k = n - left; k < n; ++k) places.push_back(k / (n + 1.0));
        std::sort(places.begin(), places.end());
        return places;
    }
    for (int i = 0; i < n; ++i) {
        const double u = i / (n - 1.0), pi = std::acos(-1.0);
        double t = u;
        if (mode == Mode::COSINE) t = (1 - std::cos(pi * u)) / 2;
        if (mode == Mode::TRIANGLE) t = u <= 0.5 ? std::sqrt(u / 2) : 1 - std::sqrt((1 - u) / 2);
        if (mode == Mode::FRONT_LOADED) t = u * u;
        if (mode == Mode::BACK_LOADED) t = 1 - (1 - u) * (1 - u);
        places.push_back(t);
    }
    return places;
}

bool check(const Named& one, std::size_t which, int asked) {
    const Way way(one.bar);
    const int n = std::max(asked, 2);  // "Fewer than two samples count as two."
    const auto name = std::to_string(asked) + " samples, " + names[which] + ", of a bar " + one.name;
    const auto got = sample_price_path(one.bar, asked, modes[which]);
    if (got.size() != static_cast<std::size_t>(n)) {
        std::cerr << "FAIL " << name << ": expected " << n << " of them, got " << got.size() << '\n';
        return false;
    }
    if (got.front() != one.bar.open || got.back() != one.bar.close) {
        std::cerr << "FAIL " << name << ": expected them to begin with the open and to end with the close, got "
                  << got.front() << " and " << got.back() << '\n';
        return false;
    }
    const auto places = places_of(way, modes[which], n);
    for (std::size_t i = 0; i < got.size(); ++i) {
        const double want = way.price(places[i]);
        if (std::fabs(got[i] - want) < 1e-9) continue;
        std::cerr << "FAIL " << name << ", number " << i << " at the place " << places[i] << ": expected " << want
                  << ", got " << got[i] << '\n';
        return false;
    }
    return true;
}

// "With volume_weighted a bar has `samples` times its volume over the mean volume, but at least a quarter and at most
// four times `samples`, rounded to a whole number, a half away from zero. Without a volume or a mean volume it has
// `samples`. That number is then held between" the two limits.
struct Weighted {
    int samples;
    double volume, mean;
    int least, most, expected;
};
constexpr Weighted by_volume[]{{8, 1000, 1000, 2, 64, 8},   {8, 1500, 1000, 2, 64, 12},  {10, 1250, 1000, 2, 64, 13},
                               {6, 750, 1000, 2, 64, 5},    {8, 100, 1000, 2, 64, 2},    {16, 100, 1000, 2, 64, 4},
                               {8, 9000, 1000, 2, 64, 32},  {40, 9000, 1000, 2, 64, 64}, {8, 100, 1000, 5, 64, 5},
                               {8, 9000, 1000, 2, 20, 20},  {8, 0, 1000, 2, 64, 8},      {8, 1000, 0, 2, 64, 8},
                               {8, 1000, 1000, 1, 64, 2},   {8, 1000, 1000, 9, 4, 2}};

bool check(const Weighted& row) {
    Bar bar = bars.front().bar;
    bar.volume = row.volume;
    const auto got = sample_price_path_volume_weighted(bar, row.samples, row.mean, row.least, row.most, Mode::UNIFORM);
    if (got == sample_price_path(bar, row.expected, Mode::UNIFORM)) return true;
    std::cerr << "FAIL " << row.samples << " samples for a volume of " << row.volume << " beside a mean of " << row.mean
              << ", from " << row.least << " to " << row.most << ": expected the " << row.expected
              << " of the bar without a weight, got " << got.size() << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Named& one : bars)
        for (std::size_t which = 0; which < std::size(modes); ++which) {
            for (int asked = 0; asked <= 13; ++asked) ok &= check(one, which, asked);
            ok &= check(one, which, 32);
        }
    for (const Weighted& row : by_volume) ok &= check(row);
    return ok ? 0 : 1;
}
