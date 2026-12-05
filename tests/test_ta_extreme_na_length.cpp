#include <pineforge/na.hpp>
#include <pineforge/source/pine_ta_length.hpp>

#include <cstdio>

namespace {

namespace pf = pineforge;

const double na = pf::na<double>();

struct Expected {
    int bar;
    double a_highest;
    double a_lowest;
    double a_highestbars;
    double a_lowestbars;
    double f4_highest;
    double f4_lowest;
    double f4_highestbars;
    double f4_lowestbars;
    double g_highest;
    double g_lowest;
    double g_highestbars;
    double g_lowestbars;
};

struct Expected2 {
    int bar;
    double a2_highest;
    double a2_lowest;
    double a2_highestbars;
    double a2_lowestbars;
    double f2_highest;
    double f2_lowest;
    double f2_highestbars;
    double f2_lowestbars;
};

// src = (bar_index * 7) % 11, except na on bars 1, 2, 20 and 21.
double src_for(int bar) {
    if (bar == 1 || bar == 2 || bar == 20 || bar == 21) return na;
    return static_cast<double>((bar * 7) % 11);
}

// len = 3 + bar_index % 3.
double len_for(int bar) {
    return static_cast<double>(3 + bar % 3);
}

// guard source = (bar_index * 7) % 11.
double guard_src_for(int bar) {
    return static_cast<double>((bar * 7) % 11);
}

// src2 = (bar_index * 7) % 11, except na on bars 2 and 30.
double src2_for(int bar) {
    if (bar == 2 || bar == 30) return na;
    return static_cast<double>((bar * 7) % 11);
}

// measured on TradingView with owned scripts (2026-12-05)
const Expected expected[60] = {
    {0, na, na, na, na, na, na, na, na, na, na, na, na},
    {1, na, na, na, na, na, na, na, na, na, na, na, na},
    {2, na, na, na, na, na, na, na, na, na, na, na, na},
    {3, 10, 0, 0, -3, 10, 0, 0, -3, 10, 3, 0, -1},
    {4, 10, 0, -1, -4, 10, 0, -1, -4, 10, 3, -1, -2},
    {5, 10, 0, -2, -5, 10, 0, -2, -5, 10, 2, -2, 0},
    {6, 9, 2, 0, -1, 10, 2, -3, -1, 9, 2, 0, -1},
    {7, 9, 2, -1, -2, 9, 2, -1, -2, 9, 2, -1, -2},
    {8, 9, 1, -2, 0, 9, 1, -2, 0, 9, 1, -2, 0},
    {9, 8, 1, 0, -1, 9, 1, -3, -1, 8, 1, 0, -1},
    {10, 8, 1, -1, -2, 8, 1, -1, -2, 8, 1, -1, -2},
    {11, 8, 0, -2, 0, 8, 0, -2, 0, 8, 0, -2, 0},
    {12, 7, 0, 0, -1, 8, 0, -3, -1, 7, 0, 0, -1},
    {13, 7, 0, -1, -2, 7, 0, -1, -2, 7, 0, -1, -2},
    {14, 10, 0, 0, -3, 10, 0, 0, -3, 10, 0, 0, -3},
    {15, 10, 3, -1, -2, 10, 3, -1, -2, 10, 3, -1, -2},
    {16, 10, 2, -2, 0, 10, 2, -2, 0, 10, 2, -2, 0},
    {17, 10, 2, -3, -1, 10, 2, -3, -1, 10, 2, -3, -1},
    {18, 9, 2, -1, -2, 9, 2, -1, -2, 9, 2, -1, -2},
    {19, 9, 1, -2, 0, 9, 1, -2, 0, 9, 1, -2, 0},
    {20, 9, 1, -3, -1, 9, 1, -3, -1, 9, 1, -3, -1},
    {21, 9, 1, -4, -2, 9, 1, -4, -2, 8, 1, -1, -2},
    {22, 9, 0, -5, 0, 9, 0, -5, 0, 8, 0, -2, 0},
    {23, 9, 0, -6, -1, 7, 0, 0, -1, 8, 0, -3, -1},
    {24, 7, 0, -1, -2, 7, 0, -1, -2, 7, 0, -1, -2},
    {25, 10, 0, 0, -3, 10, 0, 0, -3, 10, 0, 0, -3},
    {26, 10, 0, -1, -4, 10, 3, -1, -2, 10, 0, -1, -4},
    {27, 10, 2, -2, 0, 10, 2, -2, 0, 10, 2, -2, 0},
    {28, 10, 2, -3, -1, 10, 2, -3, -1, 10, 2, -3, -1},
    {29, 10, 2, -4, -2, 9, 2, -1, -2, 10, 2, -4, -2},
    {30, 9, 1, -2, 0, 9, 1, -2, 0, 9, 1, -2, 0},
    {31, 9, 1, -3, -1, 9, 1, -3, -1, 9, 1, -3, -1},
    {32, 9, 1, -4, -2, 8, 1, -1, -2, 9, 1, -4, -2},
    {33, 8, 0, -2, 0, 8, 0, -2, 0, 8, 0, -2, 0},
    {34, 8, 0, -3, -1, 8, 0, -3, -1, 8, 0, -3, -1},
    {35, 8, 0, -4, -2, 7, 0, -1, -2, 8, 0, -4, -2},
    {36, 10, 3, 0, -1, 10, 0, 0, -3, 10, 3, 0, -1},
    {37, 10, 3, -1, -2, 10, 3, -1, -2, 10, 3, -1, -2},
    {38, 10, 2, -2, 0, 10, 2, -2, 0, 10, 2, -2, 0},
    {39, 9, 2, 0, -1, 10, 2, -3, -1, 9, 2, 0, -1},
    {40, 9, 2, -1, -2, 9, 2, -1, -2, 9, 2, -1, -2},
    {41, 9, 1, -2, 0, 9, 1, -2, 0, 9, 1, -2, 0},
    {42, 8, 1, 0, -1, 9, 1, -3, -1, 8, 1, 0, -1},
    {43, 8, 1, -1, -2, 8, 1, -1, -2, 8, 1, -1, -2},
    {44, 8, 0, -2, 0, 8, 0, -2, 0, 8, 0, -2, 0},
    {45, 7, 0, 0, -1, 8, 0, -3, -1, 7, 0, 0, -1},
    {46, 7, 0, -1, -2, 7, 0, -1, -2, 7, 0, -1, -2},
    {47, 10, 0, 0, -3, 10, 0, 0, -3, 10, 0, 0, -3},
    {48, 10, 3, -1, -2, 10, 3, -1, -2, 10, 3, -1, -2},
    {49, 10, 2, -2, 0, 10, 2, -2, 0, 10, 2, -2, 0},
    {50, 10, 2, -3, -1, 10, 2, -3, -1, 10, 2, -3, -1},
    {51, 9, 2, -1, -2, 9, 2, -1, -2, 9, 2, -1, -2},
    {52, 9, 1, -2, 0, 9, 1, -2, 0, 9, 1, -2, 0},
    {53, 9, 1, -3, -1, 9, 1, -3, -1, 9, 1, -3, -1},
    {54, 8, 1, -1, -2, 8, 1, -1, -2, 8, 1, -1, -2},
    {55, 8, 0, -2, 0, 8, 0, -2, 0, 8, 0, -2, 0},
    {56, 8, 0, -3, -1, 8, 0, -3, -1, 8, 0, -3, -1},
    {57, 7, 0, -1, -2, 7, 0, -1, -2, 7, 0, -1, -2},
    {58, 10, 0, 0, -3, 10, 0, 0, -3, 10, 0, 0, -3},
    {59, 10, 0, -1, -4, 10, 3, -1, -2, 10, 0, -1, -4},
};

// measured on TradingView with owned scripts (2026-12-05)
const Expected2 expected2[60] = {
    {0, na, na, na, na, na, na, na, na},
    {1, na, na, na, na, na, na, na, na},
    {2, na, na, na, na, na, na, na, na},
    {3, 10, 0, 0, -3, 10, 0, 0, -3},
    {4, 10, 0, -1, -4, 10, 0, -1, -4},
    {5, 10, 0, -2, -5, 10, 2, -2, 0},
    {6, 9, 2, 0, -1, 10, 2, -3, -1},
    {7, 9, 2, -1, -2, 9, 2, -1, -2},
    {8, 9, 1, -2, 0, 9, 1, -2, 0},
    {9, 8, 1, 0, -1, 9, 1, -3, -1},
    {10, 8, 1, -1, -2, 8, 1, -1, -2},
    {11, 8, 0, -2, 0, 8, 0, -2, 0},
    {12, 7, 0, 0, -1, 8, 0, -3, -1},
    {13, 7, 0, -1, -2, 7, 0, -1, -2},
    {14, 10, 0, 0, -3, 10, 0, 0, -3},
    {15, 10, 3, -1, -2, 10, 3, -1, -2},
    {16, 10, 2, -2, 0, 10, 2, -2, 0},
    {17, 10, 2, -3, -1, 10, 2, -3, -1},
    {18, 9, 2, -1, -2, 9, 2, -1, -2},
    {19, 9, 1, -2, 0, 9, 1, -2, 0},
    {20, 9, 1, -3, -1, 9, 1, -3, -1},
    {21, 8, 1, -1, -2, 8, 1, -1, -2},
    {22, 8, 0, -2, 0, 8, 0, -2, 0},
    {23, 8, 0, -3, -1, 8, 0, -3, -1},
    {24, 7, 0, -1, -2, 7, 0, -1, -2},
    {25, 10, 0, 0, -3, 10, 0, 0, -3},
    {26, 10, 0, -1, -4, 10, 3, -1, -2},
    {27, 10, 2, -2, 0, 10, 2, -2, 0},
    {28, 10, 2, -3, -1, 10, 2, -3, -1},
    {29, 10, 2, -4, -2, 9, 2, -1, -2},
    {30, 9, 2, -2, -3, 9, 2, -2, -3},
    {31, 9, 2, -3, -4, 9, 2, -3, -4},
    {32, 9, 2, -4, -5, 9, 4, -4, 0},
    {33, 8, 0, -2, 0, 8, 0, -2, 0},
    {34, 8, 0, -3, -1, 8, 0, -3, -1},
    {35, 8, 0, -4, -2, 7, 0, -1, -2},
    {36, 10, 3, 0, -1, 10, 0, 0, -3},
    {37, 10, 3, -1, -2, 10, 3, -1, -2},
    {38, 10, 2, -2, 0, 10, 2, -2, 0},
    {39, 9, 2, 0, -1, 10, 2, -3, -1},
    {40, 9, 2, -1, -2, 9, 2, -1, -2},
    {41, 9, 1, -2, 0, 9, 1, -2, 0},
    {42, 8, 1, 0, -1, 9, 1, -3, -1},
    {43, 8, 1, -1, -2, 8, 1, -1, -2},
    {44, 8, 0, -2, 0, 8, 0, -2, 0},
    {45, 7, 0, 0, -1, 8, 0, -3, -1},
    {46, 7, 0, -1, -2, 7, 0, -1, -2},
    {47, 10, 0, 0, -3, 10, 0, 0, -3},
    {48, 10, 3, -1, -2, 10, 3, -1, -2},
    {49, 10, 2, -2, 0, 10, 2, -2, 0},
    {50, 10, 2, -3, -1, 10, 2, -3, -1},
    {51, 9, 2, -1, -2, 9, 2, -1, -2},
    {52, 9, 1, -2, 0, 9, 1, -2, 0},
    {53, 9, 1, -3, -1, 9, 1, -3, -1},
    {54, 8, 1, -1, -2, 8, 1, -1, -2},
    {55, 8, 0, -2, 0, 8, 0, -2, 0},
    {56, 8, 0, -3, -1, 8, 0, -3, -1},
    {57, 7, 0, -1, -2, 7, 0, -1, -2},
    {58, 10, 0, 0, -3, 10, 0, 0, -3},
    {59, 10, 0, -1, -4, 10, 3, -1, -2},
};

void print_value(double value) {
    if (pf::is_na(value)) {
        std::fputs("na", stderr);
    } else {
        std::fprintf(stderr, "%.17g", value);
    }
}

void compare(int bar, const char* name, double expected_value, double produced, int& failures) {
    const bool matches = pf::is_na(expected_value)
        ? pf::is_na(produced)
        : (!pf::is_na(produced) && produced == expected_value);
    if (matches) return;
    std::fprintf(stderr, "bar %d %s expected ", bar, name);
    print_value(expected_value);
    std::fputs(" produced ", stderr);
    print_value(produced);
    std::fputc('\n', stderr);
    ++failures;
}

}

int main() {
    pf::source::SeriesHighest a_highest;
    pf::source::SeriesLowest a_lowest;
    pf::source::SeriesHighestBars a_highestbars;
    pf::source::SeriesLowestBars a_lowestbars;

    pf::source::PineFixedHighest f4_highest(4);
    pf::source::PineFixedLowest f4_lowest(4);
    pf::source::PineFixedHighestBars f4_highestbars(4);
    pf::source::PineFixedLowestBars f4_lowestbars(4);

    pf::source::SeriesHighest g_highest;
    pf::source::SeriesLowest g_lowest;
    pf::source::SeriesHighestBars g_highestbars;
    pf::source::SeriesLowestBars g_lowestbars;

    int failures = 0;
    for (int bar = 0; bar != 60; ++bar) {
        const Expected& row = expected[bar];
        if (row.bar != bar) {
            std::fprintf(stderr, "bar %d table bar %d\n", bar, row.bar);
            ++failures;
        }

        const double src = src_for(bar);
        const double len = len_for(bar);
        const double guard_src = guard_src_for(bar);

        const double a_high = a_highest.compute(src, len);
        const double a_low = a_lowest.compute(src, len);
        const double a_highbars = a_highestbars.compute(src, len);
        const double a_lowbars = a_lowestbars.compute(src, len);

        const double f4_high = f4_highest.compute(src);
        const double f4_low = f4_lowest.compute(src);
        const double f4_highbars = f4_highestbars.compute(src);
        const double f4_lowbars = f4_lowestbars.compute(src);

        const double g_high = g_highest.compute(guard_src, len);
        const double g_low = g_lowest.compute(guard_src, len);
        const double g_highbars = g_highestbars.compute(guard_src, len);
        const double g_lowbars = g_lowestbars.compute(guard_src, len);

        compare(bar, "A_highest", row.a_highest, a_high, failures);
        compare(bar, "A_lowest", row.a_lowest, a_low, failures);
        compare(bar, "A_highestbars", row.a_highestbars, a_highbars, failures);
        compare(bar, "A_lowestbars", row.a_lowestbars, a_lowbars, failures);
        compare(bar, "F4_highest", row.f4_highest, f4_high, failures);
        compare(bar, "F4_lowest", row.f4_lowest, f4_low, failures);
        compare(bar, "F4_highestbars", row.f4_highestbars, f4_highbars, failures);
        compare(bar, "F4_lowestbars", row.f4_lowestbars, f4_lowbars, failures);
        compare(bar, "G_highest", row.g_highest, g_high, failures);
        compare(bar, "G_lowest", row.g_lowest, g_low, failures);
        compare(bar, "G_highestbars", row.g_highestbars, g_highbars, failures);
        compare(bar, "G_lowestbars", row.g_lowestbars, g_lowbars, failures);
    }

    pf::source::SeriesHighest a2_highest;
    pf::source::SeriesLowest a2_lowest;
    pf::source::SeriesHighestBars a2_highestbars;
    pf::source::SeriesLowestBars a2_lowestbars;

    pf::source::PineFixedHighest f2_highest(4);
    pf::source::PineFixedLowest f2_lowest(4);
    pf::source::PineFixedHighestBars f2_highestbars(4);
    pf::source::PineFixedLowestBars f2_lowestbars(4);

    for (int bar = 0; bar != 60; ++bar) {
        const Expected2& row = expected2[bar];
        if (row.bar != bar) {
            std::fprintf(stderr, "bar %d table bar %d\n", bar, row.bar);
            ++failures;
        }

        const double src2 = src2_for(bar);
        const double len = len_for(bar);

        const double a2_high = a2_highest.compute(src2, len);
        const double a2_low = a2_lowest.compute(src2, len);
        const double a2_highbars = a2_highestbars.compute(src2, len);
        const double a2_lowbars = a2_lowestbars.compute(src2, len);

        const double f2_high = f2_highest.compute(src2);
        const double f2_low = f2_lowest.compute(src2);
        const double f2_highbars = f2_highestbars.compute(src2);
        const double f2_lowbars = f2_lowestbars.compute(src2);

        compare(bar, "A2_highest", row.a2_highest, a2_high, failures);
        compare(bar, "A2_lowest", row.a2_lowest, a2_low, failures);
        compare(bar, "A2_highestbars", row.a2_highestbars, a2_highbars, failures);
        compare(bar, "A2_lowestbars", row.a2_lowestbars, a2_lowbars, failures);
        compare(bar, "F2_highest", row.f2_highest, f2_high, failures);
        compare(bar, "F2_lowest", row.f2_lowest, f2_low, failures);
        compare(bar, "F2_highestbars", row.f2_highestbars, f2_highbars, failures);
        compare(bar, "F2_lowestbars", row.f2_lowestbars, f2_lowbars, failures);
    }
    return failures == 0 ? 0 : 1;
}
