#pragma once
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <pineforge/cache_policy.hpp>
#include <pineforge/lent_text.hpp>
#include <pineforge/na.hpp>
#include <pineforge/script_string.hpp>

namespace pineforge {

// One argument of str_format_values: a number, which its placeholder's style
// renders, or a text, which is inserted as it is. A bool is its text, "true"
// or "false"; a signed integer's na is the number na.
struct StrFormatValue {
    enum class Kind { Number, Text };
    Kind kind;
    double number = 0.0;
    std::string text;

    template <class T, std::enable_if_t<std::is_arithmetic_v<T>
                                        && !std::is_same_v<T, bool>, int> = 0>
    StrFormatValue(T value) : kind(Kind::Number), number(static_cast<double>(value)) {
        if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) {
            if (value == std::numeric_limits<T>::min()) number = na<double>();
        }
    }
    StrFormatValue(bool value) : kind(Kind::Text), text(value ? "true" : "false") {}
    StrFormatValue(const std::string& value) : kind(Kind::Text), text(value) {}
    StrFormatValue(const LentText& value) : kind(Kind::Text), text(value) {}
    StrFormatValue(const char* value) : kind(Kind::Text), text(value) {}
};

// The external-string argument keeps text as a retained slice. In particular,
// building the format argument list never copies an accumulated text payload.
struct ScriptStrFormatValue {
    enum class Kind { Number, Text };
    Kind kind;
    double number = 0.0;
    ScriptString text;
    template <class T, std::enable_if_t<std::is_arithmetic_v<T>
                                        && !std::is_same_v<T, bool>, int> = 0>
    ScriptStrFormatValue(T value) : kind(Kind::Number), number(static_cast<double>(value)) {
        if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) {
            if (value == std::numeric_limits<T>::min()) number = na<double>();
        }
    }
    ScriptStrFormatValue(bool value) : kind(Kind::Text), text(value ? "true" : "false") {}
    ScriptStrFormatValue(ScriptString value) : kind(Kind::Text), text(std::move(value)) {}
    ScriptStrFormatValue(const char* value) : kind(Kind::Text), text(value) {}
};

// The source language's MessageFormat subset: `{i}` inserts argument i, and
// a number argument is rendered by `{i}` as the grouped "#,###.###" pattern
// and by `{i,number,<style>}` in the style -- none (the same pattern),
// `integer`, `percent` (x100, no fraction), `currency` ("$", two decimals,
// grouped) or a pattern (see str_tostring). The exact value is rounded, a half
// to the even digit, and a negative number that rounds to zero keeps its sign
// ("-0"). `{i,date}` and `{i,time}` read milliseconds since 1970 in UTC.
// Their optional style is `short`, `medium` (the default), `long`, `full`
// or a str_format_time pattern. A missing number means the epoch; a value
// of magnitude 9.2e18 or greater prints as a plain number.
// Text between single quotes is literal and `''` is one quote. A missing
// argument prints as `{i}`. A numeric `choice` keeps the written placeholder.
// Invalid indices (outside 0..9999 or with blanks), unknown types, malformed
// placeholders and incompatible arguments raise pine_invalid_argument.
std::string str_format_values(const std::string& fmt,
                              const std::vector<StrFormatValue>& args);

// str_format_values with every argument a text: `{i}` inserts args[i] as is.
// Use str_format_values for numbers, dates and times.
std::string str_format(const std::string& fmt,
                       const std::vector<std::string>& args);

// The time in the zone, by a pattern of java.text.SimpleDateFormat with English
// names and weeks that begin on Sunday. A run of one of the letters
// GyYMLwWDdFEuaHkKhmsSzZX is one field. A text in single quotes and every sign
// that is no letter stand as they are. Another letter and an unmatched quote
// raise pine_invalid_argument.
std::string str_format_time(long long timestamp_ms,
                            const std::string& format,
                            const std::string& timezone);

// Return the entire first match, even if the pattern has capture groups.
// No match returns empty text. An invalid or unsupported pattern throws
// pine_string_error with reason invalid_regex_pattern. Allocation failures
// propagate unchanged and reach out_of_memory; regular-expression library
// limits throw pine_string_error with reason regex_resource_limit, not retryable.
std::string str_match(const std::string& source,
                      const std::string& regex_pattern);

// The parts of the source between separators; an empty source is one empty
// part. An empty separator gives one part for each UTF-16 unit of the source:
// a character above U+FFFF is two units, and each half is held as its own
// three-byte sequence.
std::vector<std::string> str_split(const std::string& source,
                                   const std::string& separator);

// Views last for one callback. A window counts encoded bytes, not code
// points. Split signals the last slice of each field, even an empty one.
using TextVisitor = std::function<void(std::string_view)>;
void visit_str_format_values(std::string_view fmt, const std::vector<StrFormatValue>& args,
                             const TextVisitor& emit,
                             std::size_t window = ScriptCachePolicy{}.string_chars);
void visit_str_format(std::string_view fmt, const std::vector<std::string>& args,
                      const TextVisitor& emit,
                      std::size_t window = ScriptCachePolicy{}.string_chars);
void visit_str_format_time(long long timestamp_ms, std::string_view format,
                           const std::string& timezone, const TextVisitor& emit,
                           std::size_t window = ScriptCachePolicy{}.string_chars);
void visit_str_split(std::string_view source, std::string_view separator,
                     const std::function<void(std::string_view, bool)>& emit,
                     std::size_t window = ScriptCachePolicy{}.string_chars);

// A number's text, from its shortest round-trip decimal spelling, every
// scaling and rounding (half-up) done on those digits; the default rounds by
// the exact value, an exact half to the even digit. A whole number has all its
// digits below 2^58; from there to 2^63 its last digit or two are zeros. Any
// non-finite value prints as "NaN", but an infinite one as "Infinity" on the
// tick grid and as "NaNT" in "volume". A zero has no sign.
// format_mode:
//   ""         up to ten fraction digits, trailing zeros dropped
//              (0.1234567890123 -> "0.123456789", 1234.5 -> "1234.5"), with
//              an exponent from 10^21 on and from 10^-21 down (1e21 -> "1E21",
//              1e-21 -> "1E-21")
//   "percent"  two fraction digits and a "%": the value is not scaled
//              (1.005 -> "1.01%", 50 -> "50.00%"; a missing one is "NaN%")
//   "volume"   up to three fraction digits of the value in thousands,
//              millions, billions or trillions with a "K", "M", "B" or "T",
//              none below a thousand (1005 -> "1.005K", 12.34 -> "12")
//   "mintick"  Round to price units (halves away from zero, no more than 2^63
//              of them), then to ticks (halves up), keeping whole numbers as
//              they are at scale 1. The scale sets the number of decimal places
//              (64 gives one, 100 gives two), with ties to even; omit it or
//              pass zero to infer it from the tick, as for a scale coarser than
//              the tick. A non-positive tick uses the default.
//   otherwise  a pattern as Java's DecimalFormat reads it: a text, the places
//              for the digits and a text again (0.5 at "0.00 USD" -> "0.50
//              USD"), and behind a ';' the two texts of a number below zero
//              (-0.5 at "#.##;(#.##)" -> "(0.5)"). A '0' is always written, a
//              '#' only for a digit (0.5 at "#.00" -> ".50"); the places behind
//              the last ',' are a group, "E0" writes an exponent, and quotes
//              hide a sign. '%' multiplies by 100 (0.1234 at "#.##%" ->
//              "12.34%"): then, and under a pattern without a point, the exact
//              value is rounded, a half up (0.7 at "#E0" -> ".7E0"), and a
//              negative number that rounds to zero keeps its sign beside a text
//              (-0.3 at "0 lots" -> "-0 lots", but "000" at "000"). A per mille
//              sign multiplies by 1000, under a pattern with a point the
//              rounded number (0.1234 at two places -> 120)
std::string str_tostring(double value,
                         const std::string& format_mode = "",
                         double mintick = 0.0, double pricescale = 0.0);

ScriptString script_str_format_values(const ScriptString&,
                                      const std::vector<ScriptStrFormatValue>&);
ScriptString script_str_format(const ScriptString&, const std::vector<ScriptString>&);
ScriptString str_tostring(detail::o1::Store&, double value,
                          const ScriptString& format_mode = {}, double mintick = 0.0,
                          double pricescale = 0.0);

// Constrain the source argument so existing calls with C string literals still
// resolve to their std::string ABI. A ScriptString source selects this path
// without converting a literal to a different owning representation first.
template <class Text, std::enable_if_t<std::is_same_v<std::decay_t<Text>, ScriptString>, int> = 0>
inline ScriptString str_format_values(Text&& format, const std::vector<ScriptStrFormatValue>& args) {
    return script_str_format_values(format, args);
}
template <class Text, std::enable_if_t<std::is_same_v<std::decay_t<Text>, ScriptString>, int> = 0>
inline ScriptString str_format(Text&& format, const std::vector<ScriptString>& args) {
    return script_str_format(format, args);
}
template <class Text, std::enable_if_t<std::is_same_v<std::decay_t<Text>, ScriptString>, int> = 0>
inline ScriptStringParts str_split(Text&& source, const ScriptString& separator) {
    return ScriptStringParts(std::forward<Text>(source), separator);
}
template <class Text, std::enable_if_t<std::is_same_v<std::decay_t<Text>, ScriptString>, int> = 0>
inline ScriptStringParts str_split(Text&& source, std::string_view separator) {
    auto& store = source.store() ? *source.store() : ScriptStringScope::current();
    return ScriptStringParts(std::forward<Text>(source), ScriptString(store, separator));
}
template <class Text, std::enable_if_t<std::is_same_v<std::decay_t<Text>, ScriptString>, int> = 0>
inline ScriptStringParts str_split(Text&& source, const char* separator) {
    return str_split(std::forward<Text>(source), std::string_view(separator));
}
template <class Text, std::enable_if_t<std::is_same_v<std::decay_t<Text>, ScriptString>, int> = 0>
inline ScriptStringParts str_split(Text&& source, const std::string& separator) {
    return str_split(std::forward<Text>(source), std::string_view(separator));
}

// Deprecated `pine_*` spellings: exact inline forwards kept for generated code
// and the source adapter. New code calls the neutral names above.

inline std::string pine_str_format(const std::string& fmt,
                                   const std::vector<std::string>& args) {
    return str_format(fmt, args);
}

inline std::string pine_str_format_time(long long timestamp_ms,
                                        const std::string& format,
                                        const std::string& timezone) {
    return str_format_time(timestamp_ms, format, timezone);
}

inline std::string pine_str_match(const std::string& source,
                                  const std::string& regex_pattern) {
    return str_match(source, regex_pattern);
}

inline std::vector<std::string> pine_str_split(const std::string& source,
                                               const std::string& separator) {
    return str_split(source, separator);
}

inline std::string pine_str_tostring(double value,
                                     const std::string& format_mode = "",
                                     double mintick = 0.0, double pricescale = 0.0) {
    return str_tostring(value, format_mode, mintick, pricescale);
}

template <class Text, std::enable_if_t<std::is_same_v<std::decay_t<Text>, ScriptString>, int> = 0>
inline ScriptString pine_str_format(Text&& format, const std::vector<ScriptString>& args) {
    return script_str_format(format, args);
}
template <class Text, class Separator,
          std::enable_if_t<std::is_same_v<std::decay_t<Text>, ScriptString>, int> = 0>
inline ScriptStringParts pine_str_split(Text&& source, Separator&& separator) {
    return str_split(std::forward<Text>(source), std::forward<Separator>(separator));
}
inline ScriptString pine_str_tostring(detail::o1::Store& store, double value,
                                      const ScriptString& format = {}, double mintick = 0.0,
                                      double pricescale = 0.0) {
    return str_tostring(store, value, format, mintick, pricescale);
}

} // namespace pineforge
