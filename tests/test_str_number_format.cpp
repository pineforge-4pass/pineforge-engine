// R5 lane B-ENGINE: the engine's number text follows the rule TradingView's
// tapes pin, the one the codegen formatter emits (lane C6b).
//
// A number has all the digits of its shortest spelling, however wide the pattern is.
// Percent, volume and patterns round half-up on those digits; the default, str_format_values
// and a pattern with a percent sign round the exact value.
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
#include <pineforge/native_host.hpp>
#include <pineforge/str_utils.hpp>

#include <cmath>
#include <cstddef>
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
    // Recorded on TradingView (2026-12-23), from a number of a running script.
    // expectation corrected: 1.01% -> 1%, because the number times 100 is rounded, and the
    // double 1.005 is less than the half.
    row("c6b_pattern_percent_tie", str_tostring(0.01005, "#.##%"), "1%");
    row("c6b_pattern_percent_above", str_tostring(std::nextafter(0.01005, 1.0), "#.##%"),
        "1.01%");
    row("c6b_preset_percent_below", fmt1("{0,number,percent}", std::nextafter(0.125, 0.0)),
        "12%");
    // expectation corrected: 13% -> 12%, because str.format rounds a half to the even digit.
    // Recorded on TradingView (2026-12-23), from a number of a running script.
    row("c6b_preset_percent_tie", fmt1("{0,number,percent}", 0.125), "12%");
    row("c6b_currency_below", fmt1("{0,number,currency}", std::nextafter(1.005, 0.0)), "$1.00");
    // expectation corrected: $1.01 -> $1.00, because the double 1.005 is 1.00499999999999989...
    // Recorded on TradingView (2026-12-23), from a number of a running script.
    row("c6b_currency_tie", fmt1("{0,number,currency}", 1.005), "$1.00");
    row("c6b_currency_negative", fmt1("{0,number,currency}", -1234.567), "-$1,234.57");
    // expectation corrected: 1K, 1.01K, 1.01K -> 1.005K, because "volume" writes three places.
    // Recorded on TradingView for 1005 (2026-12-23); its two neighbours follow from the rule.
    row("c6b_volume_below", str_tostring(std::nextafter(1005.0, 0.0), "volume"), "1.005K");
    row("c6b_volume_tie", str_tostring(1005.0, "volume"), "1.005K");
    row("c6b_volume_above", str_tostring(std::nextafter(1005.0, 2000.0), "volume"), "1.005K");
    row("c6b_volume_small", str_tostring(12.34, "volume"), "12");
    row("c6b_volume_trillion", str_tostring(1e12, "volume"), "1T");
    row("c6b_format_grouped", fmt1("{0}", 1234.56789), "1,234.568");
    row("c6b_nan", str_tostring(nan, "#.##"), "NaN");
    // Recorded on TradingView (2026-12-23), from numbers of a running script.
    row("c6b_positive_inf", str_tostring(inf, "#.##"), "NaN");
    row("c6b_negative_inf", str_tostring(-inf, "#.##"), "NaN");
    // O1: the negative division prints NaN in the default format.
    const double close = 37.0;
    row("negative_quotient_default", str_tostring(-1.0 / (close - close)), "NaN");
    row("c6b_nan_percent_pattern", str_tostring(nan, "#.##%"), "NaN");
}

void decimal_pattern_rows() {
    // The numbers reach these calls as a running script has them. TradingView rounds a number
    // written in the source to 16 places before the script runs, so a text recorded from a
    // written number belongs to the rounded one.

    // Recorded on TradingView from the default of an input (2026-12-23).
    // expectation corrected: 0.1234567890123403 -> 0.12345678901234025, because the recording
    // of 2026-12-02 read a written number. The next two rows are that recording.
    row("pattern_twenty_places_seventeen_digits", str_tostring(0.12345678901234025, "#.####################"),
        "0.12345678901234025");
    // measured on TradingView with owned scripts (2026-12-02): 0.12345678901234025, written
    row("pattern_twenty_places_sixteen_digits", str_tostring(0.1234567890123403, "#.####################"),
        "0.1234567890123403");
    // measured on TradingView with owned scripts (2026-12-02): 0.12345678901234025, written
    row("pattern_twenty_required_places_sixteen_digits", str_tostring(0.1234567890123403, "0.00000000000000000000"),
        "0.12345678901234030000");
    row("pattern_twenty_places_short_value", str_tostring(0.1, "#.####################"),
        "0.1");
    row("pattern_fifteen_places_rounding", str_tostring(1.0 / 7.0, "#.###############"),
        "0.142857142857143");

    // Recorded on TradingView, divided while the script runs (2026-12-23).
    // expectation corrected: 0.1428571428571428 -> 0.14285714285714285, because the recording
    // of 2026-12-05 read a written quotient.
    row("pattern_wide_repeating_optional", str_tostring(1.0 / 7.0, "#.####################"),
        "0.14285714285714285");
    // Recorded on TradingView, divided while the script runs (2026-12-23).
    // expectation corrected: 0.14285714285714280000 -> 0.14285714285714285000, because the
    // recording of 2026-12-05 read a written quotient.
    row("pattern_wide_repeating_required", str_tostring(1.0 / 7.0, "0.00000000000000000000"),
        "0.14285714285714285000");
    // Recorded on TradingView, divided while the script runs (2026-12-23).
    row("format_wide_repeating", fmt1("{0,number,#.####################}", 1.0 / 7.0),
        "0.14285714285714285");

    // measured on TradingView with owned scripts (2026-12-05): 0.12345678901230045, written
    row("pattern_wide_below_tie_even_optional",
        str_tostring(0.1234567890123004, "#.####################"), "0.1234567890123004");
    // measured on TradingView with owned scripts (2026-12-05): 0.12345678901230045, written
    row("pattern_wide_below_tie_even_required",
        str_tostring(0.1234567890123004, "0.00000000000000000000"), "0.12345678901230040000");

    // measured on TradingView with owned scripts (2026-12-05): 0.12345678901230055, written
    row("pattern_wide_below_tie_odd_optional",
        str_tostring(0.1234567890123005, "#.####################"), "0.1234567890123005");
    // measured on TradingView with owned scripts (2026-12-05): 0.12345678901230055, written
    row("pattern_wide_below_tie_odd_required",
        str_tostring(0.1234567890123005, "0.00000000000000000000"), "0.12345678901230050000");

    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_short_decimal_optional", str_tostring(0.3, "#.####################"),
        "0.3");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_short_decimal_required", str_tostring(0.3, "0.00000000000000000000"),
        "0.30000000000000000000");

    // Recorded on TradingView, added while the script runs (2026-12-23).
    // expectation corrected: 0.3 -> 0.30000000000000004, because the recording of 2026-12-05
    // read a written sum.
    row("pattern_wide_sum_optional", str_tostring(0.1 + 0.2, "#.####################"),
        "0.30000000000000004");
    // Recorded on TradingView, added while the script runs (2026-12-23).
    // expectation corrected: 0.30000000000000000000 -> 0.30000000000000004000, because the
    // recording of 2026-12-05 read a written sum.
    row("pattern_wide_sum_required", str_tostring(0.1 + 0.2, "0.00000000000000000000"),
        "0.30000000000000004000");

    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_integer_optional", str_tostring(99999999999999984.0, "#.####################"),
        "99999999999999984");
    // measured on TradingView with owned scripts (2026-12-05)
    row("pattern_wide_integer_required", str_tostring(99999999999999984.0, "0.00000000000000000000"),
        "99999999999999984.00000000000000000000");

    // Recorded on TradingView, divided while the script runs (2026-12-23).
    // expectation corrected: 0.1234512329101562 -> 0.12345123291015625, because the recording
    // of 2026-12-05 read a written quotient.
    row("pattern_wide_last_five_optional", str_tostring(16181.0 / 131072.0, "#.####################"),
        "0.12345123291015625");
    // Recorded on TradingView, divided while the script runs (2026-12-23).
    // expectation corrected: 0.12345123291015620000 -> 0.12345123291015625000, because the
    // recording of 2026-12-05 read a written quotient.
    row("pattern_wide_last_five_required", str_tostring(16181.0 / 131072.0, "0.00000000000000000000"),
        "0.12345123291015625000");
    // Recorded on TradingView, divided while the script runs (2026-12-23).
    // expectation corrected: 0.1234664916992188 -> 0.12346649169921875, because the recording
    // of 2026-12-05 read a written quotient.
    row("pattern_wide_last_five_odd_optional", str_tostring(16183.0 / 131072.0, "#.####################"),
        "0.12346649169921875");
    // Recorded on TradingView, divided while the script runs (2026-12-23).
    // expectation corrected: 0.12346649169921880000 -> 0.12346649169921875000, because the
    // recording of 2026-12-05 read a written quotient.
    row("pattern_wide_last_five_odd_required", str_tostring(16183.0 / 131072.0, "0.00000000000000000000"),
        "0.12346649169921875000");

    // Seventeen digits above a million: ten places are enough for all of them.
    // Recorded on TradingView (2026-12-23).
    row("pattern_ten_places_seventeen_digits", str_tostring(1234567.1234567892, "#.##########"),
        "1234567.1234567892");
    // Recorded on TradingView, multiplied while the script runs (2026-12-14).
    row("pattern_twenty_places_large_seventeen_digits",
        str_tostring(14636698788954.111, "#.####################"), "14636698788954.111");
    // Seventeen digits under 38 zeros, above and below 1.
    // Recorded on TradingView, multiplied while the script runs (2026-12-14).
    row("pattern_thirty_eight_required_above_one",
        str_tostring(100000.00000000003, "0.00000000000000000000000000000000000000"),
        "100000.00000000003000000000000000000000000000");
    // Recorded on TradingView, divided while the script runs (2026-12-14).
    row("pattern_thirty_eight_required_below_one",
        str_tostring(0.0030001000000000003, "0.00000000000000000000000000000000000000"),
        "0.00300010000000000030000000000000000000");

    // A last 5 behind the pattern goes up by the written digits. The exact value of the first
    // number lies below the half, that of the second above it.
    // Recorded on TradingView (2026-12-23).
    row("pattern_ten_places_five_below", str_tostring(0.12345678915, "#.##########"), "0.1234567892");
    // Recorded on TradingView (2026-12-23).
    row("pattern_ten_places_five_above", str_tostring(1.12345678905, "#.##########"), "1.1234567891");
}

// Without a pattern a number is rounded to ten places by its exact value, and an exact half
// goes to the even digit. With ten places in a pattern a 5 goes up by the written digits.
// Every text here is recorded on TradingView (2026-12-23), from numbers of a running script.
void default_rounding_rows() {
    const char* const ten = "#.##########";
    row("default_exact_half_even", str_tostring(1.0 / 2048.0), "0.0004882812");
    row("pattern_exact_half_even", str_tostring(1.0 / 2048.0, ten), "0.0004882813");
    row("default_exact_half_odd", str_tostring(3.0 / 2048.0), "0.0014648438");
    row("default_exact_half_negative", str_tostring(-1.0 / 2048.0), "-0.0004882812");
    row("pattern_exact_half_negative", str_tostring(-1.0 / 2048.0, ten), "-0.0004882813");
    // The exact values of the next two lie below and above the half.
    row("default_five_below", str_tostring(0.12345678915), "0.1234567891");
    row("default_five_above", str_tostring(1.12345678905), "1.1234567891");
    row("default_five_below_whole", str_tostring(12.00000000005), "12");
    row("pattern_five_below_whole", str_tostring(12.00000000005, ten), "12.0000000001");
    // A single digit behind the last place.
    row("default_five_alone_above", str_tostring(0.00000000005), "0.0000000001");
    // Without a tick, "mintick" is the same text.
    row("default_mintick_without_tick", str_tostring(0.12345678915, "mintick"), "0.1234567891");
}

// A whole number has all its digits below 2^58. From there on its last digit is rounded to a
// zero, from 2^61 on its last two. From 2^63 on it has the fewest digits that lie closer to it
// than half the way to the next number.
// Every text here is recorded on TradingView (2026-12-14 and 2026-12-23), from numbers of a
// running script.
void large_whole_rows() {
    const char* const twenty = "#.####################";
    row("whole_below_2_58", str_tostring(254156141371026592.0, twenty), "254156141371026592");
    row("whole_2_58_down", str_tostring(321651588986383232.0, "#"), "321651588986383230");
    row("whole_2_58_up", str_tostring(321651588986428288.0, twenty), "321651588986428290");
    row("whole_2_58_negative", str_tostring(-321651588986383232.0, "#"), "-321651588986383230");
    row("whole_2_61_down", str_tostring(4572054341706527744.0, "#"), "4572054341706527700");
    row("whole_2_61_up", str_tostring(4572054341706528768.0, twenty), "4572054341706528800");
    row("whole_2_63", str_tostring(9870088943345180672.0, "#"), "9870088943345180000");
    row("whole_twenty_six_digits", str_tostring(12345678901234567000000000.0, "#"),
        "12345678901234566000000000");
    // The shortest spelling that reads back, 2e23 and 3.52730930014912e19, lies exactly half-way.
    row("whole_half_way", str_tostring(200000000000000000000000.0, "#"),
        "199999999999999980000000");
    row("whole_half_way_one_digit_more", str_tostring(35273093001491202048.0, twenty),
        "35273093001491202000");
    row("whole_2_61_default", str_tostring(4572054341706527744.0), "4572054341706527700");
    row("whole_2_61_format", fmt1("{0}", 4572054341706527744.0), "4,572,054,341,706,527,700");
}

// Without a pattern a number of 10^21 and more is written with an exponent, and with up to ten
// places in front of it, and so is one of 10^-21 and less that isn't zero. With a pattern and
// in str.format the number is written out.
// Every text here is recorded on TradingView (2026-12-23), from numbers of a running script.
void default_exponent_rows() {
    row("exponent_not_yet", str_tostring(9.9e20), "990000000000000000000");
    row("exponent_first", str_tostring(1e21), "1E21");
    row("exponent_first_format", fmt1("{0}", 1e21), "1,000,000,000,000,000,000,000");
    row("exponent_negative", str_tostring(-1e21), "-1E21");
    row("exponent_one_place", str_tostring(9.9e22), "9.9E22");
    row("exponent_ten_places", str_tostring(-1234567890123456700000.0), "-1.2345678901E21");
    row("exponent_half_way", str_tostring(200000000000000000000000.0), "2E23");
    row("small_exponent_not_yet", str_tostring(1.1e-21), "0");
    row("small_exponent_first", str_tostring(1e-21), "1E-21");
    row("small_exponent_ten_places", str_tostring(-1.23456789012345e-300), "-1.2345678901E-300");
    row("small_exponent_pattern", str_tostring(1e-300, "#.##########"), "0");
    row("small_exponent_format", fmt1("{0}", -1e-300), "-0");
}

// "percent" always writes two places, and its sign behind a missing number too.
// Every text here is recorded on TradingView (2026-12-23), from numbers of a running script.
void percent_rows() {
    row("percent_whole", str_tostring(50.0, "percent"), "50.00%");
    row("percent_one_place", str_tostring(50.5, "percent"), "50.50%");
    row("percent_negative_half", str_tostring(-0.005, "percent"), "-0.01%");
    row("percent_negative_zero", str_tostring(-0.004, "percent"), "0.00%");
    row("percent_missing", str_tostring(na<double>(), "percent"), "NaN%");
}

// "volume" writes up to three places of the thousands, millions, billions or trillions. A 5
// behind the last place goes up. The number itself chooses the unit, not its rounded text.
// Every text here is recorded on TradingView (2026-12-23), from numbers of a running script.
void volume_rows() {
    row("volume_three_places", str_tostring(12345.0, "volume"), "12.345K");
    row("volume_rounded_up", str_tostring(1000.5, "volume"), "1.001K");
    row("volume_negative", str_tostring(-1234567.0, "volume"), "-1.235M");
    row("volume_next_unit_not_yet", str_tostring(999999.9, "volume"), "1000K");
    row("volume_no_unit_yet", str_tostring(999.9, "volume"), "1000");
    row("volume_negative_zero", str_tostring(-0.0004, "volume"), "0");
}

// An infinity is written like a missing number, but "mintick" writes it out and "volume" puts
// the unit of the largest numbers behind the NaN. In str.format it has a sign of its own.
// Every text here is recorded on TradingView (2026-12-23), from numbers of a running script.
void infinite_rows() {
    const double inf = std::numeric_limits<double>::infinity();
    // expectation corrected: NaN -> Infinity, because TradingView writes an infinite price out.
    row("mintick_infinite", str_tostring(inf, "mintick", 0.01), "Infinity");
    row("mintick_infinite_negative", str_tostring(-inf, "mintick", 0.01), "-Infinity");
    row("volume_infinite", str_tostring(-inf, "volume"), "NaNT");
    row("percent_infinite", str_tostring(-inf, "percent"), "NaN%");
    row("currency_infinite", fmt1("{0,number,currency}", -inf), "-$∞");
}

// A pattern is a text, the places for the digits and a text again, as Java's DecimalFormat
// reads it. Every text here is recorded on TradingView (2026-12-23), from numbers of a running
// script.
void pattern_rows() {
    const double big = 1234567.891;
    row("places_two_zeros", str_tostring(5, "00"), "05");
    row("places_two_zeros_negative", str_tostring(-5, "00"), "-05");
    row("places_zeros_in_groups", str_tostring(5, "0,000"), "0,005");
    row("places_group_of_four", str_tostring(big, "#,####"), "123,4568");
    // Without a 0 in front of the point a number below one has no digit there. A pattern
    // without any 0 writes one all the same, and a point without a place behind it stays.
    row("places_no_leading_zero", str_tostring(0.5, "#.00"), ".50");
    row("places_no_leading_zero_of_zero", str_tostring(0, "#.00"), ".00");
    row("places_leading_digit", str_tostring(0.5, "#.##"), "0.5");
    row("places_none_in_front", str_tostring(0.5, ".##"), ".5");
    row("places_none_behind", str_tostring(12.34, "#.1"), "12.1");

    // The text around the digits. Quotes hide a sign, and two of them are one.
    row("around_dollar", str_tostring(big, "$#,##0.00"), "$1,234,567.89");
    row("around_dollar_negative", str_tostring(-big, "$#,##0.00"), "-$1,234,567.89");
    row("around_unit", str_tostring(0.5, "#.## USD"), "0.5 USD");
    row("around_blanks", str_tostring(0.5, " #.## "), " 0.5 ");
    row("around_quoted_percent", str_tostring(0.5, "#.##'%'"), "0.5%");
    row("around_quoted_place", str_tostring(0.5, "'#'#.##"), "#0.5");
    row("around_two_quotes", str_tostring(0.5, "#.## o''clock"), "0.5 o'clock");
    row("around_missing", str_tostring(na<double>(), "$#.##"), "NaN");

    // Behind a ; stand the two texts of a number below zero. Its places don't count.
    row("halves_above", str_tostring(0.5, "+#.##;-#.##"), "+0.5");
    row("halves_below", str_tostring(-0.5, "#.##;(#.##)"), "(0.5)");
    row("halves_rounded_zero", str_tostring(-0.004, "+#.##;-#.##"), "+0");
    row("halves_places", str_tostring(-0.5, "up 0.00;down 0.0"), "down 0.50");
    row("halves_empty", str_tostring(-0.5, "x#.##;"), "-x0.5");

    // An exponent. The number is rounded to the places of the pattern first, by its written
    // digits, then to the digits that count, by its exact value.
    row("exponent_pattern", str_tostring(big, "0.###E0"), "1.235E6");
    row("exponent_pattern_rounded_first", str_tostring(0.00012, "0.###E0"), "0E0");
    row("exponent_pattern_exact_value", str_tostring(10.35, "0.##E0"), "1.03E1");
    row("exponent_pattern_of_three", str_tostring(big, "##0.##E0"), "1.2346E6");
    row("exponent_pattern_two_digits", str_tostring(12345, "00.#E00"), "12.3E03");
    row("exponent_pattern_negative", fmt1("{0,number,##0.###E0}", 0.00012345), "123.45E-6");
    // Without a point nothing is rounded first (recorded): 0.7 keeps its digit and doesn't become 1.
    row("exponent_pattern_without_a_point", str_tostring(0.7, "#E0"), ".7E0");
    // The same without an exponent: 0.0678 is 67.8 per mille before it is rounded, and a number
    // below zero that is written as zero keeps its sign beside a text. Nothing but a zero has none.
    row("per_mille_without_a_point", str_tostring(0.0678, "#‰"), "68‰");
    row("sign_beside_a_text", str_tostring(-0.3, "0 lots"), "-0 lots");
    row("zero_by_itself", str_tostring(-0.3, "#"), "0");
    row("zero_by_itself_three_places", str_tostring(-0.3, "000"), "000");
    row("zero_by_itself_volume", str_tostring(-0.3, "volume"), "0");
    // With an exponent, without a point and without any 0 a zero has no digit (recorded).
    row("exponent_pattern_of_a_zero", str_tostring(0, "#E00"), "E00");

    // With a percent sign the number times 100 is rounded, by its exact value; a half goes up.
    // A number below zero then keeps its sign when it is written as zero.
    row("percent_times_hundred", str_tostring(0.07, "#.####################%"), "7.000000000000001%");
    row("percent_below_half", str_tostring(0.50545, "#.##%"), "50.54%");
    row("percent_exact_half", str_tostring(0.00125, "#.##%"), "0.13%");
    row("percent_in_front", str_tostring(0.5, "%#.##"), "%50");
    row("percent_rounded_zero", str_tostring(-0.00004, "0.00%"), "-0.00%");
    row("percent_zero", str_tostring(-0.0, "0.00%"), "0.00%");
    // The same without any place.
    row("word_half", str_tostring(1234.5, "x"), "x1235");
    row("word_price", str_tostring(50.5, "price"), "price51");
    row("word_price_rounded_zero", str_tostring(-0.004, "price"), "-price0");
    row("word_per_mille", str_tostring(0.12345, "‰"), "‰123");
    // With a per mille sign the number is rounded to the places of the pattern first, then
    // multiplied by 1000.
    row("per_mille", str_tostring(0.5, "#.##‰"), "500‰");
    row("per_mille_rounded_first", str_tostring(0.12345, "#.##‰"), "120‰");
    row("per_mille_rounded_half", str_tostring(0.0005, "#.##‰"), "0‰");
    row("per_mille_rounded_zero", str_tostring(-0.00001, "#.##‰"), "0‰");

    // In str.format a half goes to the even digit, and a number below zero keeps its sign when
    // it is written as zero, under every pattern.
    row("message_zeros", fmt1("{0,number,000.0}", 5.25), "005.2");
    row("message_no_leading_zero", fmt1("{0,number,#.00}", 0.5), ".50");
    row("message_dollar", fmt1("{0,number,$#,##0.00}", big), "$1,234,567.89");
    row("message_currency_sign", fmt1("{0,number,¤#.##}", 0.5), "$0.5");
    row("message_halves", fmt1("{0,number,#.##;(#.##)}", -0.5), "(0.5)");
    row("message_per_mille", fmt1("{0,number,#.##‰}", 0.12345), "123.45‰");
    // This text is an older recording.
    row("message_blank", fmt1("{0, number, #.#}", 1.25), " 1.2");
    row("message_negative_zero", fmt1("{0}", -0.0004), "-0");
    row("message_negative_zero_places", fmt1("{0,number,0.00}", -0.004), "-0.00");
    row("message_negative_zero_integer", fmt1("{0,number,integer}", -0.4), "-0");
    row("message_negative_zero_percent", fmt1("{0,number,percent}", -0.004), "-0%");
    row("message_negative_zero_currency", fmt1("{0,number,currency}", -0.004), "-$0.00");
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
    // expectation corrected: x -> error, because an argument number admits no blanks.
    row("text_index_blanks", format_failure([] { str_format("{ 0 }", {"x"}); }),
        "Error before the first bar: can't parse argument number:  0 ");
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
    // expectation corrected: literal -> error, because the index must fit a signed 32-bit integer.
    row("text_last_index", format_failure([] { str_format("{9223372036854775807}", {"x"}); }),
        "Error before the first bar: can't parse argument number: 9223372036854775807");
    row("text_first_overflow", format_failure([] {
        str_format("{9223372036854775808}", {"x"});
    }), "Error before the first bar: can't parse argument number: 9223372036854775808");
    row("values_mixed", str_format_values("{0}: {1,number,integer} ({2})",
                                          {"lots", 12345.5, false}), "lots: 12,346 (false)");
    // expectation corrected: error -> 1/1/70, because 1.5 milliseconds is on the first UTC day.
    row("values_other_type", str_format_values("{0,date,short}", {1.5}), "1/1/70");
    row("values_int_na", str_format_values("{0}", {na<int>()}), "NaN");
    row("values_unsigned_zero", str_format_values("{0}", {0u}), "0");
    // 10^600 exceeds the double range. The product is positive infinity,
    // so the numeric placeholder prints ∞ without a leading sign.
    const double x = 1e300 * 1e300;
    row("values_positive_overflow", fmt1("{0}", x), "∞");
}

void mintick_rows() {
    // A price exactly between two ticks can move off the half when rounded
    // to a whole number of price units first.
    struct Price {
        const char* name;
        int scale;
        int move;
        double value;
        const char* text;
    };
    // These scales also follow from the decimal spelling of the tick.
    const Price decimal[] = {
        // The double 1.005 divided by 0.01 is just below 100.5.
        {"below_half", 100, 1, 1.005, "1.00"},
        // 37.5 units become 38, so the tick count is 2. Likewise -37.5
        // becomes -38 and -12.5 becomes -13, past the half in both cases.
        {"quarter_positive", 100, 25, 0.375, "0.50"},
        {"quarter_negative", 100, 25, -0.375, "-0.50"},
        {"quarter_below_zero", 100, 25, -0.125, "-0.25"},
        // With a move of two, -3 and -1 units are exact half ticks.
        // The upper ticks are -1 and 0, and zero has no sign.
        {"upper_negative", 100, 2, -0.03, "-0.02"},
        {"upper_zero", 100, 2, -0.01, "0.00"},
        {"unit_half", 1, 1, 2.5, "3"},
        {"whole_five", 1, 5, 3, "3"},
        {"fraction_five", 1, 5, 3.2, "5"},
        {"whole_ten", 1, 10, 5, "5"},
        {"negative_whole_ten", 1, 10, -7, "-7"},
        // 4.6 first becomes 5 units, then the upper of two ticks.
        {"two_rounds", 1, 10, 4.6, "10"},
        {"fraction_ten", 1, 10, 5.156, "10"},
        // The very next double after 3 is not whole. It becomes 3 units,
        // which is closer to 0 than to 10.
        {"next_after_three", 1, 10, above(3), "0"},
        {"whole_hundred", 1, 100, 150, "150"},
        {"fraction_hundred", 1, 100, 150.5, "200"},
        // Adjacent doubles are 128 apart here, so the 3 is lost.
        {"large_whole", 1, 10, 1e18 + 3, "1000000000000000000"},
        {"plain_whole", 1, 10, 1e21, "1000000000000000000000"},
        // Dividing by 0.0000001 gives 1.5 units, rounded to 2.
        {"seven_places", 10000000, 1, 0.00000015, "0.0000002"},
    };
    for (const auto& p : decimal) {
        const double tick = double(p.move) / p.scale;
        rows.push_back({std::string("mintick_inferred_") + p.name,
                        str_tostring(p.value, "mintick", tick), p.text});
    }

    // Prices on the quarter grid and ties on either side of zero.
    row("mintick_on_quarter", str_tostring(1.5, "mintick", 0.25), "1.50");
    row("mintick_tie_even", str_tostring(1.375, "mintick", 0.25), "1.50");
    row("mintick_tie_even_negative", str_tostring(-1.375, "mintick", 0.25), "-1.50");
    row("mintick_tie_odd", str_tostring(1.125, "mintick", 0.25), "1.25");
    row("mintick_tie_odd_negative", str_tostring(-1.125, "mintick", 0.25), "-1.25");

    // Derived: neither a whole part nor a long run of zeros hides a fraction.
    row("mintick_above_one", str_tostring(5, "mintick", 2.5), "5.0");
    row("mintick_small_step", str_tostring(1e-16, "mintick", 1e-16), "0.0000000000000001");

    // A tick alone cannot distinguish 1/64 from 15625/1000000.
    const Price named[] = {
        // One place: both exact halves go to the even digit.
        {"even_down", 64, 1, 0.25, "0.2"},
        {"even_up", 64, 1, 0.75, "0.8"},
        // Three units are exactly 3/20. At one place this is a half,
        // even though the double nearest to 0.15 lies below it.
        {"exact_fraction", 20, 1, 0.15, "0.2"},
        // A negative tick keeps its sign even when no digit survives.
        {"negative_one_tick", 64, 1, -0.015625, "-0.0"},
        {"thirty_seconds", 32, 1, 1.03125, "1.0"},
        {"eighths", 8, 1, 2.625, "3"},
        // The scale, not the reduced fraction 1/4, supplies three places.
        {"trailing_zero", 1000, 250, 0.375, "0.500"},
        // At this scale -375 and -125 are whole units, so these really
        // are tick ties. Both go to the higher tick.
        {"quarter_upper", 1000, 250, -0.375, "-0.250"},
        {"quarter_zero", 1000, 250, -0.125, "0.000"},
        // A half of a unit at scale 128 rounds away from zero. The price
        // is now -1/128, which needs the second place to show a nonzero digit.
        {"half_unit", 128, 1, -1.0 / 256, "-0.01"},
    };
    const detail::o1::Shape shape{};
    std::vector<std::byte> storage(256 * shape.page_bytes);
    detail::FixedMemoryScratchBacking backing({storage.data(), storage.size()}, shape.page_bytes);
    auto store = detail::o1::Store::open(shape, backing);
    const ScriptString mode(*store, "mintick");
    const auto check_price = [&](const Price& p) {
        const double tick = double(p.move) / p.scale;
        rows.push_back({std::string("mintick_named_") + p.name,
                        str_tostring(p.value, "mintick", tick, p.scale), p.text});
        rows.push_back({std::string("mintick_stored_") + p.name,
                        pine_str_tostring(*store, p.value, mode, tick, p.scale).to_std_string(),
                        p.text});
    };
    for (const auto& p : decimal) check_price(p);
    for (const auto& p : named) check_price(p);

    // Text preserves a whole number at scale 1. Numeric rounding moves
    // that same number to the nearest tick.
    struct Host final : NativeStrategyHost {
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
        std::string compare(double value) const {
            return pine_str_tostring(value, "mintick", price_tick_at(value),
                                     get_syminfo_metadata("pricescale"))
                + " / " + str_tostring(round_to_mintick(value));
        }
    } host;
    host.set_syminfo_mintick(1.0 / 64);
    // Missing metadata leaves the decimal spelling of 0.015625 in charge.
    row("mintick_missing_scale", host.compare(0.25), "0.250000 / 0.25");
    host.set_syminfo_metadata("pricescale", 64);
    row("mintick_symbol_scale", host.compare(0.25), "0.2 / 0.25");
    host.set_syminfo_mintick(10);
    host.set_syminfo_metadata("pricescale", 1);
    row("mintick_text_and_math", host.compare(5), "5 / 10");

    // With an inferred decimal scale, keep every place of the tick.
    struct Tick {
        double step;
        const char* one;
        const char* zero;
        const char* large;
        const char* tie = one;
        std::string negative_tie = std::string("-") + one;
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
        // expectation corrected: ±0.03125 -> 0.00000, because 0.015625
        // divided by 0.00001 is just below 1562.5. The nearest 1562
        // units fall short of half a tick of 3125 units in either direction.
        {1.0/32, "0.03125",    "0.00000",    "1000100.03125", "0.00000", "0.00000"},
        {1.0/64, "0.015625",   "0.000000",   "1000100.015625"},
        {1e-8,   "0.00000001", "0.00000000", "1000100.00000001"},
    };
    for (const auto& tick : ticks) {
        const auto check = [&](const char* name, double price, const std::string& want) {
            rows.push_back({std::string("mintick_") + tick.one + "_" + name,
                            str_tostring(price, "mintick", tick.step), want});
        };
        check("on", tick.step, tick.one);
        check("tie", tick.step / 2, tick.tie);
        check("negative_tie", -tick.step / 2, tick.negative_tie);
        check("zero", 0.0, tick.zero);
        // expectation corrected: "-0.00" -> "0.00", because TradingView writes no sign
        // there. Recorded (2026-12-23) for -0.004 at a tick of 0.01.
        check("negative_zero", -0.0, tick.zero);
        check("large", 1'000'100 + tick.step, tick.large);
    }

    row("mintick_basic", str_tostring(1.23456, "mintick", 0.01), "1.23");
    row("mintick_round_up", str_tostring(1.236, "mintick", 0.01), "1.24");
    // expectation corrected: 0.2 -> 0.25, because a quarter needs two places.
    row("mintick_quarter", str_tostring(0.3, "mintick", 0.25), "0.25");
    row("mintick_half", str_tostring(12345.678, "mintick", 0.5), "12345.5");
    row("mintick_negative", str_tostring(-2.345, "mintick", 0.01), "-2.35");
    // Recorded on TradingView (2026-12-23), from a number of a running script.
    // expectation corrected: "-0.00" -> "0.00", because the old text wasn't recorded.
    row("mintick_negative_zero", str_tostring(-0.004, "mintick", 0.01), "0.00");
    row("mintick_whole", str_tostring(1837.6, "mintick", 1.0), "1838");
    row("mintick_fine", str_tostring(0.000123456, "mintick", 0.00001), "0.00012");
    row("mintick_large", str_tostring(123456789.126, "mintick", 0.01), "123456789.13");
    // A text has no more than 2^63 ticks. Recorded on TradingView (2026-12-23), from numbers
    // of a running script.
    row("mintick_large_whole", str_tostring(1e15, "mintick", 0.01), "1000000000000000.00");
    row("mintick_most_ticks", str_tostring(1e17, "mintick", 0.01), "92233720368547760.00");
    row("mintick_most_ticks_negative", str_tostring(-1e20, "mintick", 0.01),
        "-92233720368547760.00");
    // The number behind this price is 1234567890123456.75: its text has the price's digits.
    row("mintick_own_digits", str_tostring(1234567890123456.7, "mintick", 0.01),
        "1234567890123456.80");
    row("mintick_nan", str_tostring(na<double>(), "mintick", 0.01), "NaN");
    // A scale coarser than the tick is no scale of this tick: the tick gives the places.
    row("mintick_coarser_scale", str_tostring(1.2344, "mintick", 0.001, 100), "1.234");
}

}  // namespace

int main(int argc, char** argv) {
    c6b_battery();
    decimal_pattern_rows();
    default_rounding_rows();
    large_whole_rows();
    default_exponent_rows();
    percent_rows();
    volume_rows();
    infinite_rows();
    pattern_rows();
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
