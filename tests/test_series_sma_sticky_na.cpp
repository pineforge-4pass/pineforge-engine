#include <pineforge/source/pine_ta_length.hpp>

#include <cmath>
#include <cstdio>
#include <limits>

int main() {
    constexpr double m = std::numeric_limits<double>::max();
    constexpr double u = 0x1p971;  // spacing just below m
    constexpr double t = 3 * (u / 8);
    constexpr int end = 12 + 10;  // ten length-one calls after the stretch
    struct Row {
        const char* name;
        double sources[7];
        int first_na;
        double totals[12];  // full-window sums before first_na
    };
    // A running total that leaves the finite range stays na after the length falls.
    constexpr Row rows[] = {
        {"positive prefix", {m, m, -m, -m, t, t, m}, 1, {m}},
        {"negative prefix", {-m, -m, m, m, -t, -t, -m}, 1, {-m}},
        {"positive pair", {0, 0, 0, 0, 0, m, m}, 6, {0, 0, 0, 0, 0, m}},
        {"negative pair", {0, 0, 0, 0, 0, -m, -m}, 6, {0, 0, 0, 0, 0, -m}},
        {"one spacing above maximum", {0, 0, 0, 0, m, u, -m}, 5, {0, 0, 0, 0, m}},
        // Removing -m at j = 11 adds m to u before the next zero enters.
        {"removal", {0, 0, 0, 0, -m, u, m}, 11, {0, 0, 0, 0, -m, -m + u, u, u, u, u, u}},
        {"finite", {1, 2, 3, 4, 5, 6, 7}, end, {1, 3, 6, 10, 15, 21, 28, 27, 25, 22, 18, 13}},
    };

    const double missing = pineforge::na<double>();
    int failed = 0;
    const auto check = [&](const char* row, int call, double got, double expected) {
        if (got == expected || (std::isnan(expected) && std::isnan(got))) return;
        std::fprintf(stderr, "%s call=%d: got %a, expected %a\n", row, call, got, expected);
        ++failed;
    };
    for (const auto& row : rows) {
        pineforge::source::SeriesSma sma;
        for (int j = -10; j < end; ++j) {
            const bool stretch = j >= 0 && j < 12;
            const double source = j >= 0 && j < 7 ? row.sources[j] : 0.0;
            const double mean = stretch ? row.totals[j] / 7 : 0.0;
            check(row.name, j + 10, sma.compute(source, stretch ? 7 : 1),
                  j >= row.first_na ? missing : mean);
        }
    }

    // Start with an empty window. The second large source overflows.
    pineforge::source::SeriesSma sma;
    constexpr double large = 0x1p1023;
    for (int i = 0; i < 30; ++i) {
        const double source = i == 10 || i == 11 ? large : 0.0;
        const double mean = i == 10 ? large / 7 : 0.0;
        check("empty start", i, sma.compute(source, i < 20 ? 7 : 1),
              i < 6 || i >= 11 ? missing : mean);
    }
    return failed != 0;
}
