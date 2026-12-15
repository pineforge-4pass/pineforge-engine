#include <pineforge/str_utils.hpp>
#include <pineforge/detail/diagnostic_input.hpp>
#include <pineforge/run_failure.hpp>
#include "str_utils_internal.hpp"
#include "timezone.hpp"
#include <charconv>
#include <cmath>
#include <ctime>
#include <new>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <iomanip>
#include <algorithm>
#include <array>
#include <cstring>
#include <system_error>
#include <type_traits>

namespace pineforge {

// ---------- number text ----------
//
// The published rendering of Pine's str.tostring / str.format numbers, which
// TradingView's exported tapes pin (the codegen formatter's rule, lane C6b).
// Decimal widths normally round half-up on the shortest round-trip spelling.
// Wide number patterns round the binary value to nearest at their precision
// limit. Kernel order, fill and settlement code never calls these.

namespace {

std::string trim_blanks(const std::string& value) {
    const size_t first = value.find_first_not_of(" \t");
    if (first == std::string::npos) return "";
    const size_t last = value.find_last_not_of(" \t");
    return value.substr(first, last - first + 1);
}

void increment_digits(std::string& digits) {
    for (size_t i = digits.size(); i > 0; --i) {
        if (digits[i - 1] != '9') {
            ++digits[i - 1];
            return;
        }
        digits[i - 1] = '0';
    }
    digits.insert(digits.begin(), '1');
}

// `value` times 10^decimal_shift with between min_fraction and max_fraction
// fraction digits, grouped by thousands when asked. A missing value prints
// as NaN; a value that rounds to zero has no sign.
std::string decimal_text(double value, int min_fraction, int max_fraction,
                         bool grouping, int decimal_shift = 0) {
    if (is_na(value)) return "NaN";
    max_fraction = std::max(0, max_fraction);
    min_fraction = std::max(0, std::min(min_fraction, max_fraction));

    char buffer[128];
    const auto converted = std::to_chars(buffer, buffer + sizeof buffer, value);
    if (converted.ec != std::errc{})
        throw coded<std::runtime_error>(RunFailureCode::engine_invariant, {},
                                        "shortest-decimal conversion failed");
    std::string spelling(buffer, converted.ptr);
    const bool negative = !spelling.empty() && spelling[0] == '-';
    if (negative) spelling.erase(0, 1);

    const size_t exponent_pos = spelling.find_first_of("eE");
    const std::string mantissa = spelling.substr(0, exponent_pos);
    int exponent = 0;
    if (exponent_pos != std::string::npos) {
        size_t i = exponent_pos + 1;
        bool exponent_negative = false;
        if (i < spelling.size() && (spelling[i] == '+' || spelling[i] == '-')) {
            exponent_negative = spelling[i] == '-';
            ++i;
        }
        for (; i < spelling.size(); ++i)
            exponent = exponent * 10 + (spelling[i] - '0');
        if (exponent_negative) exponent = -exponent;
    }

    std::string digits;
    int decimal_point = 0;
    bool after_point = false;
    for (char ch : mantissa) {
        if (ch == '.') {
            after_point = true;
        } else {
            digits += ch;
            if (!after_point) ++decimal_point;
        }
    }
    decimal_point += exponent + decimal_shift;
    const size_t leading_zeroes = digits.find_first_not_of('0');
    if (leading_zeroes == std::string::npos) {
        digits = "0";
        decimal_point = 1;
    } else {
        digits.erase(0, leading_zeroes);
        decimal_point -= static_cast<int>(leading_zeroes);
    }
    // Optional places beyond the shortest spelling cannot add digits.
    max_fraction = std::max(min_fraction, std::min(
        max_fraction, static_cast<int>(digits.size()) - decimal_point));
    std::string units;
    if (digits == "0") {
        units = "0";
    } else {
        const auto keep = static_cast<std::int64_t>(decimal_point) + max_fraction;
        if (keep < 0) {
            units = "0";
        } else if (keep == 0) {
            units = digits[0] >= '5' ? "1" : "0";
        } else if (keep >= static_cast<int>(digits.size())) {
            units = digits;
            units.append(static_cast<size_t>(keep) - digits.size(), '0');
        } else {
            units = digits.substr(0, static_cast<size_t>(keep));
            if (digits[static_cast<size_t>(keep)] >= '5') increment_digits(units);
        }
    }
    const bool nonzero = units.find_first_not_of('0') != std::string::npos;
    if (!nonzero) units = "0";
    if (units.size() <= static_cast<size_t>(max_fraction))
        units.insert(0, static_cast<size_t>(max_fraction) + 1 - units.size(), '0');
    const size_t integer_size = units.size() - static_cast<size_t>(max_fraction);
    std::string integer = units.substr(0, integer_size);
    std::string fraction = units.substr(integer_size);
    while (fraction.size() > static_cast<size_t>(min_fraction) && fraction.back() == '0')
        fraction.pop_back();
    if (grouping) {
        std::string grouped;
        for (size_t i = 0; i < integer_size; ++i) {
            if (i && (integer_size - i) % 3 == 0) grouped += ',';
            grouped += integer[i];
        }
        integer = grouped;
    }
    return (negative && nonzero ? "-" : "") + integer + (fraction.empty() ? "" : "." + fraction);
}

std::string pattern_text(double value, const std::string& pattern);

DiagnosticCode format_code(const std::string& text) {
    return detail::input_code(text);
}

DiagnosticCode format_code(const ScriptString& text) {
    char bytes[detail::max_input_token];
    if (text.size() > sizeof(bytes)) return DiagnosticCode::none;
    const auto count = text.read(0, bytes, sizeof(bytes));
    return detail::input_code(std::string_view(bytes, count));
}

// A `{i,number,<style>}` placeholder's style: none (three grouped decimals),
// integer, percent, currency, or a decimal pattern.
std::string number_style_text(double value, const std::string& style) {
    if (is_na(value)) return decimal_text(value, 0, 0, false);
    const std::string fmt = trim_blanks(style);
    if (fmt.empty()) return decimal_text(value, 0, 3, true);
    const auto code = format_code(fmt);
    if (code == DiagnosticCode::whole) return decimal_text(value, 0, 0, true);
    if (code == DiagnosticCode::percentage) return decimal_text(value, 0, 0, true, 2) + "%";
    if (code == DiagnosticCode::denomination) {
        const std::string digits = decimal_text(value, 2, 2, true);
        return digits[0] == '-' ? "-$" + digits.substr(1) : "$" + digits;
    }
    return pattern_text(value, fmt);
}

ScriptString trim_blanks(const ScriptString& value) {
    auto first = ScriptString::size_type{0}, last = value.size();
    while (first < last && (value[first] == ' ' || value[first] == '\t')) ++first;
    while (last > first && (value[last - 1] == ' ' || value[last - 1] == '\t')) --last;
    return value.substr(first, last - first);
}

// Fixed storage for the binary64 spelling, rounding carry, sign, point,
// grouping and affixes. The fraction bound allows subnormal exponents,
// significant digits and the twelve-place volume shift. Required zeros
// beyond that bound are written directly to the output.
struct NumberText {
    static constexpr std::size_t integer_digits =
        static_cast<std::size_t>(std::numeric_limits<double>::max_exponent10) + 4;
    static constexpr std::uint64_t fraction_digits = -std::numeric_limits<double>::min_exponent10
        + 2 * std::numeric_limits<double>::max_digits10 + 12;
    static constexpr std::size_t capacity = integer_digits + integer_digits / 3 + fraction_digits + 4;
    std::array<char, capacity> data{};
    std::size_t size = 0;
    std::uint64_t zero_padding = 0;
    bool deferred_percent() const noexcept { return zero_padding != 0 && data[size - 1] == '%'; }
    std::string_view view() const noexcept { return {data.data(), size - deferred_percent()}; }
    void append(char ch) { data[size++] = ch; }
    void append(std::string_view text);
    void append_padding(ScriptString& output) const;
    ScriptString to_script_string(detail::o1::Store& store) const;
};
NumberText script_decimal_text(double value, int min_fraction, int max_fraction,
                               bool grouping, int decimal_shift = 0,
                               int significant_digits = std::numeric_limits<int>::max()) {
    NumberText result;
    if (is_na(value)) { result.append("NaN"); return result; }
    max_fraction = std::clamp(max_fraction, 0, static_cast<int>(NumberText::fraction_digits));
    min_fraction = std::max(0, std::min(min_fraction, max_fraction));
    std::array<char, std::numeric_limits<double>::max_digits10 + 8> spelling{};
    const auto converted = std::to_chars(spelling.data(), spelling.data() + spelling.size(), value);
    if (converted.ec != std::errc{})
        throw coded<std::runtime_error>(RunFailureCode::engine_invariant, {},
                                        "shortest-decimal conversion failed");
    const auto spelling_size = static_cast<std::size_t>(converted.ptr - spelling.data());
    const bool negative = spelling[0] == '-';
    std::size_t exponent_at = negative ? 1 : 0;
    while (exponent_at < spelling_size && spelling[exponent_at] != 'e' &&
           spelling[exponent_at] != 'E') ++exponent_at;
    int exponent = 0;
    if (exponent_at != spelling_size) {
        auto at = exponent_at + 1;
        const bool minus = at < spelling_size && spelling[at] == '-';
        if (at < spelling_size && (spelling[at] == '-' || spelling[at] == '+')) ++at;
        for (; at < spelling_size; ++at) exponent = exponent * 10 + spelling[at] - '0';
        if (minus) exponent = -exponent;
    }
    // A shortest FIXED spelling can contain more digits than max_digits10
    // (e.g. an exactly representable 18-digit integer). It is still no longer
    // than the scientific alternative bounded by the spelling buffer.
    std::array<char, std::numeric_limits<double>::max_digits10 + 8> digits{};
    std::size_t digit_count = 0;
    int decimal_point = 0;
    bool after_point = false;
    for (std::size_t at = negative ? 1 : 0; at < exponent_at; ++at) {
        const auto ch = spelling[at];
        if (ch == '.') after_point = true;
        else {
            digits[digit_count++] = ch;
            if (!after_point) ++decimal_point;
        }
    }
    decimal_point += exponent + decimal_shift;
    std::size_t leading = 0;
    while (leading < digit_count && digits[leading] == '0') ++leading;
    if (leading == digit_count) {
        digits[0] = '0'; digit_count = 1; decimal_point = 1;
    } else {
        std::memmove(digits.data(), digits.data() + leading, digit_count - leading);
        digit_count -= leading;
        decimal_point -= static_cast<int>(leading);
    }
    std::array<char, NumberText::integer_digits + NumberText::fraction_digits> units{};
    std::size_t unit_count = 0;
    int keep = decimal_point + max_fraction;
    if (keep > significant_digits && decimal_point < significant_digits) {
        const auto rounded = std::to_chars(spelling.data(), spelling.data() + spelling.size(),
            value, std::chars_format::scientific, significant_digits - 1);
        if (rounded.ec != std::errc{})
            throw coded<std::runtime_error>(RunFailureCode::engine_invariant, {},
                                            "scientific decimal conversion failed");
        const char* at = spelling.data() + (negative ? 1 : 0);
        digit_count = 0;
        while (*at != 'e') {
            if (*at != '.') digits[digit_count++] = *at;
            ++at;
        }
        ++at;
        const bool negative_exponent = *at++ == '-';
        int rounded_exponent = 0;
        while (at != rounded.ptr) rounded_exponent = rounded_exponent * 10 + (*at++ - '0');
        // Rounding can carry into a new power of ten before the pattern shift.
        decimal_point = 1 + (negative_exponent ? -rounded_exponent : rounded_exponent) + decimal_shift;
        keep = decimal_point + max_fraction;
    }
    if ((digit_count == 1 && digits[0] == '0') || keep < 0) {
        units[unit_count++] = '0';
    } else if (keep == 0) {
        units[unit_count++] = digits[0] >= '5' ? '1' : '0';
    } else {
        const auto kept = static_cast<std::size_t>(keep);
        const auto copied = std::min(kept, digit_count);
        std::memcpy(units.data(), digits.data(), copied);
        unit_count = kept;
        std::fill(units.begin() + static_cast<std::ptrdiff_t>(copied),
                  units.begin() + static_cast<std::ptrdiff_t>(unit_count), '0');
        if (kept < digit_count && digits[kept] >= '5') {
            std::size_t at = unit_count;
            while (at != 0 && units[at - 1] == '9') units[--at] = '0';
            if (at != 0) ++units[at - 1];
            else {
                std::memmove(units.data() + 1, units.data(), unit_count);
                units[0] = '1'; ++unit_count;
            }
        }
    }
    bool nonzero = false;
    for (std::size_t at = 0; at < unit_count; ++at) nonzero = nonzero || units[at] != '0';
    if (!nonzero) { units[0] = '0'; unit_count = 1; }
    const auto max_digits = static_cast<std::size_t>(max_fraction);
    if (unit_count <= max_digits) {
        const auto padding = max_digits + 1 - unit_count;
        std::memmove(units.data() + padding, units.data(), unit_count);
        std::fill_n(units.data(), padding, '0');
        unit_count += padding;
    }
    const auto integer_size = unit_count - max_digits;
    auto fraction_size = max_digits;
    while (fraction_size > static_cast<std::size_t>(min_fraction) &&
           units[integer_size + fraction_size - 1] == '0') --fraction_size;
    if (negative && nonzero) result.append('-');
    for (std::size_t at = 0; at < integer_size; ++at) {
        if (grouping && at != 0 && (integer_size - at) % 3 == 0) result.append(',');
        result.append(units[at]);
    }
    if (fraction_size != 0) {
        result.append('.');
        result.append(std::string_view(units.data() + integer_size, fraction_size));
    }
    return result;
}

NumberText render_number_pattern(double value, std::uint64_t required, std::uint64_t places,
                                 bool grouping, bool percent) {
    // Wide patterns round the exact binary value to the nearest 16 significant
    // digits only when the integer part has fewer digits than that limit.
    constexpr int pattern_significant_digits = 16;
    const auto required_here = std::min(required, NumberText::fraction_digits);
    auto result = script_decimal_text(value, static_cast<int>(required_here),
        static_cast<int>(std::min(places, NumberText::fraction_digits)), grouping,
        percent ? 2 : 0, pattern_significant_digits);
    if (percent) result.append('%');
    result.zero_padding = required - required_here;
    return result;
}

// A decimal pattern: '0' is a required fraction digit and '#' an optional
// one, a ',' before the point groups by thousands, and a '%' anywhere scales
// by 100 and appends the sign.
std::string pattern_text(double value, const std::string& pattern) {
    if (is_na(value)) return decimal_text(value, 0, 0, false);
    const std::string fmt = trim_blanks(pattern);
    const size_t dot = fmt.find('.');
    const std::string integer = fmt.substr(0, dot);
    const std::string fraction = dot == std::string::npos ? "" : fmt.substr(dot + 1);
    const auto places = std::count_if(fraction.begin(), fraction.end(),
        [](char c) { return c == '0' || c == '#'; });
    const auto required = std::count(fraction.begin(), fraction.end(), '0');
    const bool grouping = integer.find(',') != std::string::npos;
    const bool percent = fmt.find('%') != std::string::npos;
    const auto rendered = render_number_pattern(value, required, places, grouping, percent);
    std::string result(rendered.view());
    result.append(static_cast<std::size_t>(rendered.zero_padding), '0');
    if (rendered.deferred_percent()) result += '%';
    return result;
}

NumberText script_pattern_text(double value, const ScriptString& pattern) {
    if (is_na(value)) return script_decimal_text(value, 0, 0, false);
    const auto fmt = trim_blanks(pattern);
    std::uint64_t required = 0, optional = 0;
    bool fraction = false, grouping = false, percent = false;
    std::array<char, ScriptString::chunk_bytes> buffer{};
    for (ScriptString::size_type offset = 0; offset < fmt.size();) {
        const auto n = fmt.read(offset, buffer.data(), buffer.size());
        for (std::size_t i = 0; i < n; ++i) {
            const char ch = buffer[i];
            if (ch == '.' && !fraction) { fraction = true; continue; }
            grouping = grouping || (!fraction && ch == ',');
            percent = percent || ch == '%';
            if (fraction) { required += ch == '0'; optional += ch == '#'; }
        }
        offset += n;
    }
    return render_number_pattern(value, required, required + optional, grouping, percent);
}

NumberText number_style_text(double value, const ScriptString& style) {
    if (is_na(value)) return script_decimal_text(value, 0, 0, false);
    const auto fmt = trim_blanks(style);
    if (fmt.empty()) return script_decimal_text(value, 0, 3, true);
    const auto code = format_code(fmt);
    if (code == DiagnosticCode::whole) return script_decimal_text(value, 0, 0, true);
    if (code == DiagnosticCode::percentage) {
        auto result = script_decimal_text(value, 0, 0, true, 2);
        result.append('%');
        return result;
    }
    if (code == DiagnosticCode::denomination) {
        auto result = script_decimal_text(value, 2, 2, true);
        const auto at = result.data[0] == '-' ? std::size_t{1} : std::size_t{0};
        std::memmove(result.data.data() + at + 1, result.data.data() + at, result.size - at);
        result.data[at] = '$'; ++result.size;
        return result;
    }
    return script_pattern_text(value, fmt);
}

template <class TextType> struct TextOnlyArg {
    enum class Kind { Text };
    Kind kind = Kind::Text;
    double number = 0;
    const TextType& text;
};
template <class Text> struct TextArgs {
    const std::vector<Text>& values;
    std::size_t size() const { return values.size(); }
    TextOnlyArg<Text> operator[](std::size_t i) const { return {TextOnlyArg<Text>::Kind::Text, 0, values[i]}; }
};

// The offending token belongs in the diagnostic, never in the failure
// vocabulary. Copy only that slice, and only on the error path.
template <class Text = std::string_view>
[[noreturn]] void invalid_format(const char* function, const char* rule,
                                std::string message, const Text& token = {}) {
    for (typename Text::size_type i = 0; i < token.size(); ++i) message += token[i];
    throw coded<std::runtime_error>(
        RunFailureCode::pine_invalid_argument, {{"function", function}, {"rule", rule}},
        run_error_bar_prefix() + message);
}

// Compare a decimal key against argument positions, without converting the
// key to a machine integer. Equal-length decimal strings sort numerically.
template <class Text>
size_t argument_position(const Text& digits, size_t count) {
    typename Text::size_type first = 0;
    while (first + 1 < digits.size() && digits[first] == '0') ++first;
    const auto key = digits.substr(first);
    size_t begin = 0, end = count;
    while (begin < end) {
        const auto mid = begin + (end - begin) / 2;
        char buffer[std::numeric_limits<size_t>::digits10 + 1];
        const auto converted = std::to_chars(buffer, buffer + sizeof buffer, mid);
        const std::string_view position(buffer, converted.ptr - buffer);
        const auto order = key.size() == position.size() ? key.compare(position)
            : key.size() < position.size() ? -1 : 1;
        if (order == 0) return mid;
        if (order < 0) end = mid;
        else begin = mid + 1;
    }
    return count;
}

// One grammar for legacy and external strings. TextArgs borrows arguments;
// formatting an accumulated text no longer constructs owning argument copies.
template <class Text, class Args>
Text format_values(const Text& fmt, const Args& args) {
    Text result;
    if constexpr (std::is_same_v<Text, ScriptString>) {
        result = fmt;
        result.clear(); // Keep a compatibility Store owner with the result.
    }
    bool quoted = false;
    using Index = typename Text::size_type;
    for (Index i = 0; i < fmt.size();) {
        const char c = fmt[i];
        if (c == '\'') {
            if (i + 1 < fmt.size() && fmt[i + 1] == '\'') {
                result += '\'';
                i += 2;
            } else {
                quoted = !quoted;
                ++i;
            }
            continue;
        }
        if (quoted || (c != '{' && c != '}')) {
            result += c;
            ++i;
            continue;
        }
        const Index end = c == '{' ? fmt.find('}', i + 1) : Text::npos;
        if (end == Text::npos)
            invalid_format("str.format", "unparseable", "Unmatched braces in the pattern.");
        const Text inside = fmt.substr(i + 1, end - i - 1);
        const Index first_comma = inside.find(',');
        const Text index_text = trim_blanks(inside.substr(0, first_comma));
        bool digits = !index_text.empty();
        for (Index j = 0; digits && j < index_text.size(); ++j)
            digits = index_text[j] >= '0' && index_text[j] <= '9';
        if (!digits)
            invalid_format("str.format", "unparseable", "can't parse argument number: ", index_text);

        const size_t index = argument_position(index_text, args.size());
        // Recorded on TradingView (text reading).
        if (index >= args.size()) {
            result += fmt.substr(i, end - i + 1);
            i = end + 1;
            continue;
        }
        const auto& arg = args[index];
        const bool text = arg.kind == std::decay_t<decltype(arg)>::Kind::Text;
        Index second_comma = Text::npos;
        if (first_comma != Text::npos) {
            second_comma = inside.find(',', first_comma + 1);
            const Text type = trim_blanks(inside.substr(
                first_comma + 1, second_comma - first_comma - 1));
            if (type == "date")
                invalid_format("str.format", "unsupported_combination",
                               "Cannot format given Object as a Date");
            if (format_code(type) == DiagnosticCode::numeric) {
                if (text)
                    invalid_format("str.format", "unsupported_combination",
                                   "Cannot format given Object as a Number");
            } else if (!text) {
                result += fmt.substr(i, end - i + 1);
                i = end + 1;
                continue;
            }
        }
        if (text) {
            result += arg.text;
        } else {
            const Text style = second_comma == Text::npos
                ? Text{} : inside.substr(second_comma + 1);
            if constexpr (std::is_same_v<Text, ScriptString>) {
                const auto rendered = number_style_text(arg.number, style);
                rendered.append_padding(result.append(rendered.view()));
            } else result += number_style_text(arg.number, style);
        }
        i = end + 1;
    }
    return result;
}

} // namespace

std::string str_format_values(const std::string& fmt,
                              const std::vector<StrFormatValue>& args) {
    return format_values(fmt, args);
}
std::string str_format(const std::string& fmt,
                            const std::vector<std::string>& args) {
    return format_values(fmt, TextArgs<std::string>{args});
}
ScriptString script_str_format_values(const ScriptString& fmt,
                                      const std::vector<ScriptStrFormatValue>& args) {
    return format_values(fmt, args);
}
ScriptString script_str_format(const ScriptString& fmt, const std::vector<ScriptString>& args) {
    return format_values(fmt, TextArgs<ScriptString>{args});
}

static std::string tick_text(double value, double mintick) {
    int decimals = 0;
    double mt = mintick;
    while (mt < 1.0 - 1e-10 && decimals < 15) {
        mt *= 10.0;
        ++decimals;
    }
    // Recorded on TradingView (text reading).
    double rounded = std::round(value / mintick) * mintick;
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(decimals) << rounded;
    return oss.str();
}

ScriptString str_tostring(detail::o1::Store& store, double value,
                          const ScriptString& mode, double mintick) {
    if (is_na(value) || mode.empty()) {
        const auto rendered = script_decimal_text(value, 0, 10, false);
        return ScriptString(store, rendered.view());
    }
    const auto code = format_code(mode);
    if (code == DiagnosticCode::price_grid && mintick > 0) {
        // Keep the legacy stream's locale and binary tick-rounding behavior
        // at this explicit bounded numeric boundary.
        return ScriptString(store, tick_text(value, mintick));
    }
    if (code == DiagnosticCode::price_grid) {
        const auto rendered = script_decimal_text(value, 0, 10, false);
        return ScriptString(store, rendered.view());
    }
    if (code == DiagnosticCode::percentage) {
        auto rendered = script_decimal_text(value, 0, 2, false);
        rendered.append('%');
        return ScriptString(store, rendered.view());
    }
    if (code == DiagnosticCode::scaled) {
        const double magnitude = std::fabs(value);
        int shift = 0;
        char unit = '\0';
        if (magnitude >= 1e12) { shift = -12; unit = 'T'; }
        else if (magnitude >= 1e9) { shift = -9; unit = 'B'; }
        else if (magnitude >= 1e6) { shift = -6; unit = 'M'; }
        else if (magnitude >= 1e3) { shift = -3; unit = 'K'; }
        auto rendered = script_decimal_text(value, 0, shift ? 2 : 0, false, shift);
        if (unit) rendered.append(unit);
        return ScriptString(store, rendered.view());
    }
    const auto rendered = script_pattern_text(value, mode);
    return rendered.to_script_string(store);
}

// ---------- str.format_time ----------

namespace {

// Built before main so formatting allocation failures can copy the message.
const coded<std::length_error> time_format_storage_failure{
    RunFailureValue{RunFailureCode::out_of_memory, nullptr},
    "time format output exceeds available string storage"};
static_assert(std::is_nothrow_copy_constructible_v<decltype(time_format_storage_failure)>,
              "time format storage failure must not allocate when copied");

std::string time_format_tokens(std::string fmt) {
    // Preserve the mapping order, including interactions with raw % directives.
    constexpr struct {
        DiagnosticCode token;
        std::size_t width;
        std::string_view specifier;
    } mappings[] = {
        {DiagnosticCode::year_digits, 4, "%Y"}, {DiagnosticCode::month_digits, 2, "%m"},
        {DiagnosticCode::date_digits, 2, "%d"}, {DiagnosticCode::hour_digits, 2, "%H"},
        {DiagnosticCode::minute_digits, 2, "%M"}, {DiagnosticCode::second_digits, 2, "%S"}
    };
    for (const auto& mapping : mappings) {
        size_t pos = 0;
        while (fmt.size() - pos >= mapping.width) {
            if (detail::input_code(std::string_view(fmt).substr(pos, mapping.width)) != mapping.token) {
                ++pos;
                continue;
            }
            fmt.replace(pos, mapping.width, mapping.specifier);
            pos += mapping.specifier.size();
        }
    }
    return fmt;
}

size_t time_format_directive_end(const std::string& fmt, size_t first) {
    size_t pos = first + 1;
    while (pos < fmt.size() && std::strchr("_-0^#", fmt[pos])) ++pos;
    while (pos < fmt.size() && fmt[pos] >= '0' && fmt[pos] <= '9') ++pos;
    if (pos < fmt.size() && (fmt[pos] == 'E' || fmt[pos] == 'O')) ++pos;
    if (pos < fmt.size()) ++pos;
    return pos;
}

std::string time_format_unix_seconds(const std::string& fmt, time_t unix_seconds) {
    // `%s` is the Unix timestamp, so do not let strftime reinterpret the
    // civil fields through the process timezone.
    const std::string seconds = std::to_string(static_cast<long long>(unix_seconds));
    std::string expanded;
    for (size_t pos = 0; pos < fmt.size();) {
        if (fmt[pos] != '%') {
            expanded += fmt[pos++];
            continue;
        }
        const size_t first = pos;
        pos = time_format_directive_end(fmt, first);
        if (pos == first + 2 && fmt[first + 1] == 's') {
            expanded += seconds;
        } else {
            expanded.append(fmt, first, pos - first);
        }
    }
    return expanded;
}

std::string time_format_chunk(const std::string& fmt, const std::tm& fields,
                              time_t unix_seconds) {
    // A marker distinguishes an empty expansion from insufficient storage.
    const std::string marked = " " + time_format_unix_seconds(fmt, unix_seconds);
    const size_t maximum = marked.max_size();
    size_t directives = 0;
    size_t largest_width = 0;
    for (size_t pos = 0; pos < fmt.size();) {
        if (fmt[pos++] != '%') continue;
        ++directives;
        while (pos < fmt.size() && std::strchr("_-0^#", fmt[pos])) ++pos;
        size_t width = 0;
        while (pos < fmt.size() && fmt[pos] >= '0' && fmt[pos] <= '9') {
            const size_t digit = static_cast<size_t>(fmt[pos++] - '0');
            width = width > (maximum - digit) / 10
                ? maximum : width * 10 + digit;
        }
        largest_width = std::max(largest_width, width);
        if (pos < fmt.size() && (fmt[pos] == 'E' || fmt[pos] == 'O')) ++pos;
        if (pos < fmt.size()) ++pos;
    }
    // Derive storage from every written width and directive, plus space for
    // ordinary fields, literals, the marker and NUL. This is not a fixed output
    // limit: a larger width increases the ceiling without being capped.
    const size_t per_directive = largest_width > maximum - 64
        ? maximum : largest_width + 64;
    if (marked.size() == maximum) throw coded<std::length_error>(time_format_storage_failure);
    size_t ceiling = marked.size() + 1;
    ceiling = directives > (maximum - ceiling) / per_directive
        ? maximum : ceiling + directives * per_directive;
    std::string buffer(marked.size(), '\0');
    for (;;) {
        const size_t written = std::strftime(
            buffer.data(), buffer.size(), marked.c_str(), &fields);
        if (written != 0) return buffer.substr(1, written - 1);
        if (buffer.size() == ceiling) {
            throw coded<std::length_error>(time_format_storage_failure);
        }
        const size_t next = buffer.size() > ceiling / 2
            ? ceiling : buffer.size() * 2;
        try {
            buffer.resize(next);
        } catch (const std::bad_alloc&) {
            throw coded<std::length_error>(time_format_storage_failure);
        } catch (const std::length_error&) {
            throw coded<std::length_error>(time_format_storage_failure);
        }
    }
}

std::string time_format_unquoted(const std::string& pattern, const std::tm& fields,
                                 time_t unix_seconds) {
    const std::string fmt = time_format_tokens(pattern);
    std::string expanded;
    for (size_t pos = 0; pos < fmt.size();) {
        if (fmt[pos] == '%') {
            const size_t first = pos;
            pos = time_format_directive_end(fmt, first);
            expanded.append(fmt, first, pos - first);
        } else if (fmt[pos] == 'Z' && (pos == 0 || fmt[pos - 1] != 'Z')
                   && (pos + 1 == fmt.size() || fmt[pos + 1] != 'Z')) {
            const long minutes = fields.tm_gmtoff / 60;
            const long magnitude = minutes < 0 ? -minutes : minutes;
            expanded += fields.tm_gmtoff < 0 ? '-' : '+';
            const std::string hours = std::to_string(magnitude / 60);
            if (hours.size() < 2) expanded += '0';
            expanded += hours;
            expanded += static_cast<char>('0' + magnitude % 60 / 10);
            expanded += static_cast<char>('0' + magnitude % 10);
            ++pos;
        } else {
            expanded += fmt[pos++];
        }
    }
    return time_format_chunk(expanded, fields, unix_seconds);
}

bool time_format_has_unmatched_quote(const std::string& pattern) {
    // Check whether consuming raw directives leaves a partial quoted span.
    bool quoted = false;
    for (size_t pos = 0; pos < pattern.size(); ++pos) {
        if (pattern[pos] == '\'') {
            if (quoted && pos + 1 < pattern.size() && pattern[pos + 1] == '\'') {
                ++pos;
            } else {
                quoted = !quoted;
            }
        } else if (!quoted && pattern[pos] == '%') {
            pos = time_format_directive_end(pattern, pos) - 1;
        }
    }
    return quoted;
}

std::string time_format_pattern(const std::string& format, const std::tm& fields,
                                time_t unix_seconds) try {
    const std::string pattern = format.substr(0, format.find('\0'));
    // Validate the supplied quotes before the raw directive scanner runs.
    // Both a quoted span and a doubled apostrophe consume a pair.
    if (std::count(pattern.begin(), pattern.end(), '\'') % 2 != 0)
        invalid_format("str.format_time", "unparseable",
                       "Invalid `format` value for the str.format_time() function: `" + pattern + "`.");
    if (time_format_has_unmatched_quote(pattern)) {
        return time_format_chunk(time_format_tokens(pattern), fields, unix_seconds);
    }

    std::string result;
    size_t pos = 0;
    while (pos < pattern.size()) {
        size_t first_quote = pos;
        while (first_quote < pattern.size() && pattern[first_quote] != '\'') {
            if (pattern[first_quote] == '%') {
                first_quote = time_format_directive_end(pattern, first_quote);
            } else {
                ++first_quote;
            }
        }
        if (first_quote == pattern.size()) {
            result += time_format_unquoted(pattern.substr(pos), fields, unix_seconds);
            break;
        }
        result += time_format_unquoted(pattern.substr(pos, first_quote - pos), fields,
                                       unix_seconds);
        pos = first_quote + 1;
        // Append quoted bytes directly so even a percent stays literal.
        while (pos < pattern.size()) {
            const char ch = pattern[pos++];
            if (ch == '\'') {
                if (pos == pattern.size() || pattern[pos] != '\'') break;
                ++pos;
            }
            result += ch;
        }
    }
    return result;
} catch (const std::bad_alloc&) {
    throw coded<std::length_error>(time_format_storage_failure);
} catch (const std::length_error&) {
    throw coded<std::length_error>(time_format_storage_failure);
}

} // namespace

std::string str_format_time(long long timestamp_ms,
                                 const std::string& format,
                                 const std::string& timezone_in) {
    const std::string& timezone = tz_util::resolve_script_timezone(timezone_in, "format_time");
    const time_t secs = static_cast<time_t>(timestamp_ms / 1000 - (timestamp_ms % 1000 < 0));
    struct tm tm_buf;
    if (!timezone.empty() && timezone != "UTC" && timezone != "Etc/UTC") {
        tz_util::ScopedTimezone guard(timezone);
        localtime_r(&secs, &tm_buf);
        return time_format_pattern(format, tm_buf, secs);
    }
    gmtime_r(&secs, &tm_buf);
    tm_buf.tm_gmtoff = 0;
    // strftime may read TZ (libc is allowed to call tzset), so the UTC fields
    // are formatted under the environment lock too: no TZ switch, and no read
    // while another thread switches or restores.
    const tz_util::EnvironmentLock environment;
    return time_format_pattern(format, tm_buf, secs);
}

// ---------- str.match ----------

namespace {

[[noreturn]] void throw_invalid_regex_pattern() {
    pine_string_stop("invalid_regex_pattern",
                     (run_error_bar_prefix()
                      + "Invalid regex pattern in the 'str.match' function.").c_str());
}

[[noreturn]] void throw_regex_resource_limit() {
    pine_string_stop("regex_resource_limit",
                     (run_error_bar_prefix()
                      + "A regular expression exceeds the limits of the engine's regular-expression library.")
                         .c_str());
}

} // namespace

std::string str_match(const std::string& source,
                           const std::string& regex_pattern) {
    try {
        std::regex re(regex_pattern);
        std::smatch match;
        if (std::regex_search(source, match, re)) {
            // Return first capture group if exists, else full match
            if (match.size() > 1) {
                return match[1].str();
            }
            return match[0].str();
        }
    } catch (const std::regex_error& error) {
        if (detail::classify_regex_error(error.code()) == detail::RegexOutcome::resource_limit) {
            throw_regex_resource_limit();
        }
        throw_invalid_regex_pattern();
    }
    return "";
}

// ---------- str.split ----------

std::vector<std::string> str_split(const std::string& source,
                                        const std::string& separator) {
    std::vector<std::string> result;
    size_t start = 0;
    if (separator.empty()) {
        if (!detail::has_split_units(source)) return {source};
        while (start < source.size()) {
            const auto scalar = detail::split_scalar(source, start);
            for (size_t i = 0; i < scalar.size(); ++i)
                result.push_back(detail::split_part(source, start, scalar, i));
            start += scalar.bytes;
        }
        return result;
    }
    size_t pos;
    while ((pos = source.find(separator, start)) != std::string::npos) {
        result.push_back(source.substr(start, pos - start));
        start = pos + separator.size();
    }
    result.push_back(source.substr(start));
    return result;
}

// ---------- str.tostring ----------

std::string str_tostring(double value,
                              const std::string& format_mode,
                              double mintick) {
    if (is_na(value) || format_mode.empty()) return decimal_text(value, 0, 10, false);
    const auto code = format_code(format_mode);
    if (code == DiagnosticCode::price_grid && mintick > 0.0) {
        return tick_text(value, mintick);
    }

    if (code == DiagnosticCode::percentage) {
        return decimal_text(value, 0, 2, false) + "%";
    }

    if (code == DiagnosticCode::scaled) {
        // The unit only chooses the shift; the digits are the value's own.
        const double magnitude = std::fabs(value);
        int decimal_shift = 0;
        const char* unit = "";
        if (magnitude >= 1.0e12) { decimal_shift = -12; unit = "T"; }
        else if (magnitude >= 1.0e9) { decimal_shift = -9; unit = "B"; }
        else if (magnitude >= 1.0e6) { decimal_shift = -6; unit = "M"; }
        else if (magnitude >= 1.0e3) { decimal_shift = -3; unit = "K"; }
        return decimal_text(value, 0, decimal_shift ? 2 : 0, false, decimal_shift) + unit;
    }

    // A mintick request without a positive tick also uses the default.
    if (code == DiagnosticCode::price_grid) {
        return decimal_text(value, 0, 10, false);
    }
    return pattern_text(value, format_mode);
}

namespace {

void NumberText::append(std::string_view text) {
    std::memcpy(data.data() + size, text.data(), text.size());
    size += text.size();
}

void NumberText::append_padding(ScriptString& output) const {
    if (zero_padding == 0) return;
    std::array<char, ScriptString::chunk_bytes> zeroes;
    zeroes.fill('0');
    for (auto left = zero_padding; left != 0;) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(left, zeroes.size()));
        output += std::string_view(zeroes.data(), count);
        left -= count;
    }
    if (deferred_percent()) output += '%';
}

ScriptString NumberText::to_script_string(detail::o1::Store& store) const {
    ScriptString output(store, view());
    append_padding(output);
    return output;
}

} // namespace

} // namespace pineforge
