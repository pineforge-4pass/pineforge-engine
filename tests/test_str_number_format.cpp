// R5 lane B-ENGINE: the engine's number text follows the rule TradingView's
// tapes pin, the one the codegen formatter emits (lane C6b).
//
// Default, percent, volume and narrow patterns round half-up on the shortest spelling.
// Wide number patterns can round the binary value to nearest instead.
// Rows, each an exact string:
//
//   c6b_*    the codegen formatter's 42-case edge battery, through the
//            engine's public calls: ties exact in binary64 (0.125, 2.5), ties
//            only in their shortest spelling (1.005, 1.015, 0.285), the
//            doubles just below and above a tie, grouping at 1e15 and 1e17,
//            negative ties and values rounding to zero, -0.0, NaN, the
//            infinities, required fraction zeros, the default, percent,
//            number-style percent and currency, volume, and a grouped
//            str.format;
//   tape_*   every numeric string of lane C6's three TradingView exports
//            (tests/fixtures/c6_tv_evidence in the codegen repository), the
//            tape's own text;
//   text_*   str_format with text arguments: quoting, kept placeholders and
//            no re-substitution of an inserted text;
//   mintick_*  tick rounding and the number of displayed decimal places.
//
// With an argument the rows are also written, one "name<TAB>text" line each,
// to that file: the lane runs it on macOS arm64 and on Linux x86-64 (Ubuntu,
// GCC 13) and the two files are byte-identical.
//
// Fail-before: on 8cf3be58 this TU does not compile (no str_format_values);
// the lane report records the first diagnostic and the rows the old
// str_tostring answers differently. Source-free: the kernel-only profile
// registers the row.
#include "str_format_failure.hpp"
#include <pineforge/na.hpp>
#include <pineforge/str_utils.hpp>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

struct Row {
    std::string name;
    std::string got;
    std::string want;
};

std::vector<Row> rows;

void row(const char* name, const std::string& got, const char* want) {
    rows.push_back({name, got, want});
}

double below(double x) { return std::nextafter(x, -std::numeric_limits<double>::infinity()); }
double above(double x) { return std::nextafter(x, std::numeric_limits<double>::infinity()); }

std::string fmt1(const char* format, double value) {
    return str_format_values(format, {value});
}

void c6b_battery() {
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    row("c6b_exact_0125", str_tostring(0.125, "#.##"), "0.13");
    row("c6b_exact_25", str_tostring(2.5, "#"), "3");
    row("c6b_short_1005", str_tostring(1.005, "#.##"), "1.01");
    row("c6b_short_1015", str_tostring(1.015, "#.##"), "1.02");
    row("c6b_short_0285", str_tostring(0.285, "#.##"), "0.29");
    // The literal is the same binary64 value as 1.005, whose shortest
    // spelling is "1.005": it ties upward.
    row("c6b_literal_10049999999999999", str_tostring(1.0049999999999999, "#.##"), "1.01");
    row("c6b_below_1005", str_tostring(below(1.005), "#.##"), "1");
    row("c6b_above_1005", str_tostring(above(1.005), "#.##"), "1.01");
    row("c6b_below_0125", str_tostring(below(0.125), "#.##"), "0.12");
    row("c6b_above_0125", str_tostring(above(0.125), "#.##"), "0.13");
    row("c6b_large_1e15", str_tostring(1e15, "#,###"), "1,000,000,000,000,000");
    row("c6b_large_half_1e15", str_tostring(999999999999999.5, "#,###"),
        "1,000,000,000,000,000");
    row("c6b_large_below_1e15", str_tostring(below(999999999999999.5), "#,###"),
        "999,999,999,999,999");
    row("c6b_large_above_1e15", str_tostring(above(999999999999999.5), "#,###"),
        "1,000,000,000,000,000");
    row("c6b_large_1e17", str_tostring(1e17, "#,###"), "100,000,000,000,000,000");
    row("c6b_large_below_1e17", str_tostring(below(1e17), "#,###"), "99,999,999,999,999,984");
    row("c6b_large_above_1e17", str_tostring(above(1e17), "#,###"), "100,000,000,000,000,016");
    row("c6b_negative_tie", str_tostring(-0.125, "#.##"), "-0.13");
    row("c6b_negative_rounded_zero", str_tostring(-std::nextafter(0.005, 0.0), "#.##"), "0");
    row("c6b_negative_005", str_tostring(-0.005, "#.##"), "-0.01");
    row("c6b_negative_zero", str_tostring(-0.0, "#.##"), "0");
    row("c6b_min_fraction", str_tostring(1.2, "#.00"), "1.20");
    row("c6b_default_tostring", str_tostring(0.1234567890123), "0.123456789");
    row("c6b_tostring_percent", str_tostring(1.005, "percent"), "1.01%");
    row("c6b_pattern_percent_below", str_tostring(std::nextafter(0.01005, 0.0), "#.##%"), "1%");
    row("c6b_pattern_percent_tie", str_tostring(0.01005, "#.##%"), "1.01%");
    row("c6b_pattern_percent_above", str_tostring(std::nextafter(0.01005, 1.0), "#.##%"),
        "1.01%");
    row("c6b_preset_percent_below", fmt1("{0,number,percent}", std::nextafter(0.125, 0.0)),
        "12%");
    row("c6b_preset_percent_tie", fmt1("{0,number,percent}", 0.125), "13%");
    row("c6b_currency_below", fmt1("{0,number,currency}", std::nextafter(1.005, 0.0)), "$1.00");
    row("c6b_currency_tie", fmt1("{0,number,currency}", 1.005), "$1.01");
    row("c6b_currency_negative", fmt1("{0,number,currency}", -1234.567), "-$1,234.57");
    row("c6b_volume_below", str_tostring(std::nextafter(1005.0, 0.0), "volume"), "1K");
    row("c6b_volume_tie", str_tostring(1005.0, "volume"), "1.01K");
    row("c6b_volume_above", str_tostring(std::nextafter(1005.0, 2000.0), "volume"), "1.01K");
    row("c6b_volume_small", str_tostring(12.34, "volume"), "12");
    row("c6b_volume_trillion", str_tostring(1e12, "volume"), "1T");
    row("c6b_format_grouped", fmt1("{0}", 1234.56789), "1,234.568");
    row("c6b_nan", str_tostring(nan, "#.##"), "NaN");
    // derived from the rule (TradingView reading I1, 2026-12-11); the old value had no TradingView reading
    row("c6b_positive_inf", str_tostring(inf, "#.##"), "NaN");
    // derived from the rule (TradingView reading I1, 2026-12-11); the old value had no TradingView reading
    row("c6b_negative_inf", str_tostring(-inf, "#.##"), "NaN");
    // O1: the negative division prints NaN in the default format.
    const double close = 37.0;
    row("negative_quotient_default", str_tostring(-1.0 / (close - close)), "NaN");
    row("c6b_nan_percent_pattern", str_tostring(nan, "#.##%"), "NaN");
}

void decimal_pattern_rows() {
    // measured on TradingView with owned scripts (2026-12-02)
    row("pattern_twenty_places_sixteen_digits", str_tostring(0.12345678901234025, "#.####################"),
        "0.1234567890123403");
    // measured on TradingView with owned scripts (2026-12-02)
    row("pattern_twenty_required_places_sixteen_digits", str_tostring(0.12345678901234025, "0.00000000000000000000"),
        "0.12345678901234030000");
    row("pattern_twenty_places_short_value", str_tostring(0.1, "#.####################"),
        "0.1");
    row("pattern_fifteen_places_rounding", str_tostring(1.0 / 7.0, "#.###############"),
        "0.142857142857143");

    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_repeating_optional", str_tostring(1.0 / 7.0, "#.####################"),
        "0.1428571428571428");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_repeating_required", str_tostring(1.0 / 7.0, "0.00000000000000000000"),
        "0.14285714285714280000");

    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_below_tie_even_optional",
        str_tostring(0.12345678901230045, "#.####################"), "0.1234567890123004");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_below_tie_even_required",
        str_tostring(0.12345678901230045, "0.00000000000000000000"), "0.12345678901230040000");

    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_below_tie_odd_optional",
        str_tostring(0.12345678901230055, "#.####################"), "0.1234567890123005");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_below_tie_odd_required",
        str_tostring(0.12345678901230055, "0.00000000000000000000"), "0.12345678901230050000");

    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_short_decimal_optional", str_tostring(0.3, "#.####################"),
        "0.3");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_short_decimal_required", str_tostring(0.3, "0.00000000000000000000"),
        "0.30000000000000000000");

    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_sum_optional", str_tostring(0.1 + 0.2, "#.####################"),
        "0.3");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_sum_required", str_tostring(0.1 + 0.2, "0.00000000000000000000"),
        "0.30000000000000000000");

    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_integer_optional", str_tostring(99999999999999984.0, "#.####################"),
        "99999999999999984");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_integer_required", str_tostring(99999999999999984.0, "0.00000000000000000000"),
        "99999999999999984.00000000000000000000");

    // An exact binary tie at the 17th significant digit rounds to even.
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_tie_even_digit_optional", str_tostring(16181.0 / 131072.0, "#.####################"),
        "0.1234512329101562");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_tie_even_digit_required", str_tostring(16181.0 / 131072.0, "0.00000000000000000000"),
        "0.12345123291015620000");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_tie_odd_digit_optional", str_tostring(16183.0 / 131072.0, "#.####################"),
        "0.1234664916992188");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_tie_odd_digit_required", str_tostring(16183.0 / 131072.0, "0.00000000000000000000"),
        "0.12346649169921880000");
}

// The numeric strings of the three C6 exports (BINANCE:ETHUSDT.P, whose tick
// is 0.01), each the Signal text TradingView printed.
void tape_rows() {
    // number_rendering.pine
    row("tape_dflt", str_tostring(1234.56789), "1234.56789");
    row("tape_pattern", str_tostring(1.2, "#.##"), "1.2");
    row("tape_zeros", str_tostring(1.2, "#.00"), "1.20");
    row("tape_percent", str_tostring(1.2345, "percent"), "1.23%");
    row("tape_volume", str_tostring(1250, "volume"), "1.25K");
    row("tape_mintick", str_tostring(1.2345, "mintick", 0.01), "1.23");
    row("tape_fmt_default", fmt1("{0}", 1234.56789), "1,234.568");
    row("tape_fmt_pattern", fmt1("{0,number,#.##}", 1234.56789), "1234.57");
    row("tape_fmt_integer", fmt1("{0,number,integer}", 1234.56789), "1,235");
    row("tape_fmt_percent", fmt1("{0,number,percent}", 0.1234), "12%");
    row("tape_fmt_currency", fmt1("{0,number,currency}", 1234.56789), "$1,234.57");
    row("tape_fmt_quote", fmt1("{0}", 1234.56789), "1,234.568");
    // number_edge.pine
    row("tape_vol2500", str_tostring(2500, "volume"), "2.5K");
    row("tape_vol1000", str_tostring(1000, "volume"), "1K");
    row("tape_vol12", str_tostring(12.34, "volume"), "12");
    row("tape_pc1", str_tostring(1.005, "percent"), "1.01%");
    row("tape_na", str_tostring(na<double>()), "NaN");
    row("tape_prec", str_tostring(0.1234567890123), "0.123456789");
    row("tape_group", str_tostring(1234.56789, "#,###.##"), "1,234.57");
    row("tape_negcurr", fmt1("{0,number,currency}", -1234.567), "-$1,234.57");
    row("tape_negpc", fmt1("{0,number,percent}", -0.1234), "-12%");
    row("tape_quoted", fmt1("'{0}' {0}", 2.5), "{0} 2.5");
    row("tape_fmtzero", fmt1("{0,number,#.00}", 1.2), "1.20");
    row("tape_bool", str_format_values("{0}", {true}), "true");
    // number_pattern.pine
    row("tape_mintick_trail", str_tostring(1.2, "mintick", 0.01), "1.20");
    row("tape_mintick_int", str_tostring(2, "mintick", 0.01), "2.00");
    row("tape_tostring_pcpat", str_tostring(0.1234, "#.##%"), "12.34%");
    row("tape_format_pcpat", fmt1("{0,number,#.##%}", 0.1234), "12.34%");
    row("tape_format_quote2", fmt1("''{0}", 2.5), "'2.5");
}

void text_rows() {
    row("text_basic", str_format("{0} is {1}", {"Hello", "world"}), "Hello is world");
    row("text_repeated", str_format("{0} and {0}", {"X"}), "X and X");
    row("text_missing", str_format("{0}", {}), "{0}");
    row("text_quoted", str_format("'{0}' {0}", {"a"}), "{0} a");
    row("text_quote_pair", str_format("it''s {0}", {"a"}), "it's a");
    // Recorded on TradingView (text reading).
    row("text_style_on_text", format_failure([] {
        str_format("{0,number,#.##} and {1}", {"1.2345", "x"});
    }), "Error before the first bar: Cannot format given Object as a Number");
    row("text_no_resubstitution", str_format("{0}{1}", {"{1}", "x"}), "{1}x");
    // Recorded on TradingView (text reading).
    row("text_unclosed", format_failure([] { str_format("a {0", {"x"}); }),
        "Error before the first bar: Unmatched braces in the pattern.");
    // Recorded on TradingView (text reading).
    row("text_not_an_index", format_failure([] { str_format("{a} {0}", {"x"}); }),
        "Error before the first bar: can't parse argument number: a");
    row("text_index_blanks", str_format("{ 0 }", {"x"}), "x");
    // Measured: an overflowing argument number is a parse error.
    row("values_index_overflow", format_failure([] {
        str_format_values("{10000000000000000000}", {7});
    }), "Error before the first bar: can't parse argument number: 10000000000000000000");
    // expectation corrected: literal -> error, because this index also overflows.
    row("text_huge_index", format_failure([] {
        str_format("{123456789012345678901234567890}", {"x"});
    }), "Error before the first bar: can't parse argument number: 123456789012345678901234567890");
    // Derived: only the value of the digits counts, not the length of the token.
    row("text_padded_index", str_format("{00000000000000000000001}:{2}", {"x", "y"}), "y:{2}");
    row("text_last_index", str_format("{9223372036854775807}", {"x"}), "{9223372036854775807}");
    row("text_first_overflow", format_failure([] {
        str_format("{9223372036854775808}", {"x"});
    }), "Error before the first bar: can't parse argument number: 9223372036854775808");
    row("values_mixed", str_format_values("{0}: {1,number,integer} ({2})",
                                          {"lots", 12345.5, false}), "lots: 12,346 (false)");
    // Recorded on TradingView (text reading).
    row("values_other_type", format_failure([] { str_format_values("{0,date,short}", {1.5}); }),
        "Error before the first bar: Cannot format given Object as a Date");
    row("values_int_na", str_format_values("{0}", {na<int>()}), "NaN");
    row("values_unsigned_zero", str_format_values("{0}", {0u}), "0");
    // 10^600 exceeds the double range. The product is positive infinity,
    // so the numeric placeholder prints ∞ without a leading sign.
    const double x = 1e300 * 1e300;
    row("values_positive_overflow", fmt1("{0}", x), "∞");
}

void mintick_rows() {
    // Measured: prices on the quarter grid and ties on either side of zero.
    row("mintick_on_quarter", str_tostring(1.5, "mintick", 0.25), "1.50");
    row("mintick_tie_even", str_tostring(1.375, "mintick", 0.25), "1.50");
    row("mintick_tie_even_negative", str_tostring(-1.375, "mintick", 0.25), "-1.50");
    row("mintick_tie_odd", str_tostring(1.125, "mintick", 0.25), "1.25");
    row("mintick_tie_odd_negative", str_tostring(-1.125, "mintick", 0.25), "-1.25");

    // Derived: neither a whole part nor a long run of zeros hides a fraction.
    row("mintick_above_one", str_tostring(5, "mintick", 2.5), "5.0");
    row("mintick_small_step", str_tostring(1e-16, "mintick", 1e-16), "0.0000000000000001");

    // Derived: keep every place of the tick, even for zero and large prices.
    // Half a tick rounds to a whole tick, away from zero in either direction.
    struct Tick {
        double step;
        const char* one;
        const char* zero;
        const char* large;
    };
    const Tick ticks[] = {
        {0.25,   "0.25",       "0.00",       "1000100.25"},
        {0.125,  "0.125",      "0.000",      "1000100.125"},
        {0.025,  "0.025",      "0.000",      "1000100.025"},
        {0.5,    "0.5",        "0.0",        "1000100.5"},
        {0.05,   "0.05",       "0.00",       "1000100.05"},
        {0.1,    "0.1",        "0.0",        "1000100.1"},
        {0.01,   "0.01",       "0.00",       "1000100.01"},
        {1e-5,   "0.00001",    "0.00000",    "1000100.00001"},
        {1,      "1",          "0",          "1000101"},
        {5,      "5",          "0",          "1000105"},
        {25,     "25",         "0",          "1000125"},
        {1.0/32, "0.03125",    "0.00000",    "1000100.03125"},
        {1.0/64, "0.015625",   "0.000000",   "1000100.015625"},
        {1e-8,   "0.00000001", "0.00000000", "1000100.00000001"},
    };
    for (const auto& tick : ticks) {
        const auto check = [&](const char* name, double price, const std::string& want) {
            rows.push_back({std::string("mintick_") + tick.one + "_" + name,
                            str_tostring(price, "mintick", tick.step), want});
        };
        check("on", tick.step, tick.one);
        check("tie", tick.step / 2, tick.one);
        check("negative_tie", -tick.step / 2, std::string("-") + tick.one);
        check("zero", 0.0, tick.zero);
        check("negative_zero", -0.0, std::string("-") + tick.zero);
        check("large", 1'000'100 + tick.step, tick.large);
    }

    row("mintick_basic", str_tostring(1.23456, "mintick", 0.01), "1.23");
    row("mintick_round_up", str_tostring(1.236, "mintick", 0.01), "1.24");
    // expectation corrected: 0.2 -> 0.25, because a quarter needs two places.
    row("mintick_quarter", str_tostring(0.3, "mintick", 0.25), "0.25");
    row("mintick_half", str_tostring(12345.678, "mintick", 0.5), "12345.5");
    row("mintick_negative", str_tostring(-2.345, "mintick", 0.01), "-2.35");
    row("mintick_negative_zero", str_tostring(-0.001, "mintick", 0.01), "-0.00");
    row("mintick_whole", str_tostring(1837.6, "mintick", 1.0), "1838");
    row("mintick_fine", str_tostring(0.000123456, "mintick", 0.00001), "0.00012");
    row("mintick_large", str_tostring(123456789.126, "mintick", 0.01), "123456789.13");
    row("mintick_nan", str_tostring(na<double>(), "mintick", 0.01), "NaN");
}

}  // namespace

int main(int argc, char** argv) {
    c6b_battery();
    decimal_pattern_rows();
    tape_rows();
    text_rows();
    mintick_rows();
    int failures = 0;
    for (const auto& r : rows) {
        const bool ok = r.got == r.want;
        if (!ok) ++failures;
        std::printf("%s %-32s %s%s%s\n", ok ? "ok  " : "FAIL", r.name.c_str(), r.got.c_str(),
                    ok ? "" : "  want ", ok ? "" : r.want.c_str());
    }
    if (argc > 1) {
        std::ofstream out(argv[1], std::ios::binary);
        for (const auto& r : rows) out << r.name << '\t' << r.got << '\n';
    }
    std::printf("test_str_number_format: %zu rows, %d failures\n", rows.size(), failures);
    return failures == 0 ? 0 : 1;
}
