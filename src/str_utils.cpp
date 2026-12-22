#include <pineforge/str_utils.hpp>
#include <pineforge/detail/diagnostic_input.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/run_failure.hpp>
#include "str_utils_internal.hpp"
#include "timezone.hpp"
#include "timezone_names.hpp"
#include <charconv>
#include <cmath>
#include <ctime>
#include <new>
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

std::size_t text_window(std::size_t bytes) {
    if (!bytes) throw std::invalid_argument("empty text window");
    return std::min(bytes, std::max<std::size_t>(1, detail::script_cache_slot()->policy.string_chars));
}

struct TextOutput {
    const TextVisitor& emit;
    std::size_t window;
    void operator+=(char c) const { emit({&c, 1}); }
    void operator+=(std::string_view text) const {
        while (!text.empty()) {
            const auto part = text.substr(0, window);
            emit(part);
            text.remove_prefix(part.size());
        }
    }
};

std::string_view trim_blanks(std::string_view value) {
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

DiagnosticCode format_code(std::string_view text) {
    return detail::input_code(text);
}

DiagnosticCode format_code(const ScriptString& text) {
    char bytes[detail::max_input_token];
    if (text.size() > sizeof(bytes)) return DiagnosticCode::none;
    const auto count = text.read(0, bytes, sizeof(bytes));
    return detail::input_code(std::string_view(bytes, count));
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
    template<class Output> void append_padding(Output& output) const;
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
NumberText script_pattern_text(double value, std::string_view pattern) {
    if (is_na(value)) return script_decimal_text(value, 0, 0, false);
    const auto fmt = trim_blanks(pattern);
    const size_t dot = fmt.find('.');
    const auto integer = fmt.substr(0, dot);
    const auto fraction = dot == std::string::npos ? std::string_view{} : fmt.substr(dot + 1);
    const auto places = std::count_if(fraction.begin(), fraction.end(),
        [](char c) { return c == '0' || c == '#'; });
    const auto required = std::count(fraction.begin(), fraction.end(), '0');
    const bool grouping = integer.find(',') != std::string::npos;
    const bool percent = fmt.find('%') != std::string::npos;
    return render_number_pattern(value, required, places, grouping, percent);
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

template<class Text>
NumberText number_style_text(double value, const Text& style) {
    // Unlike str.tostring, numeric placeholders distinguish infinity from NaN.
    if (is_na(value)) {
        NumberText result;
        if (std::isinf(value)) result.append(value < 0 ? "-∞" : "∞");
        else result.append("NaN");
        return result;
    }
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

// A missing argument keeps its placeholder. A number that cannot fit in
// a signed integer is invalid, regardless of how many arguments were given.
template <class Text>
std::uint64_t argument_position(const Text& digits) {
    const auto invalid = [&] {
        invalid_format("str.format", "unparseable", "can't parse argument number: ", digits);
    };
    if (digits.empty()) invalid();
    std::int64_t position = 0;
    for (typename Text::size_type i = 0; i < digits.size(); ++i) {
        const int digit = digits[i] - '0';
        if (digit < 0 || digit > 9 ||
            position > (std::numeric_limits<std::int64_t>::max() - digit) / 10)
            invalid();
        position = position * 10 + digit;
    }
    return static_cast<std::uint64_t>(position);
}

// One grammar for legacy and external strings. TextArgs borrows arguments;
// formatting an accumulated text no longer constructs owning argument copies.
template <class Text, class Args, class Output>
void format_values(const Text& fmt, const Args& args, Output& result) {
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
        const auto index = argument_position(trim_blanks(inside.substr(0, first_comma)));
        // Leave the placeholder intact if its argument is missing.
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
            if (type.compare("date") == 0)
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
            const auto rendered = number_style_text(arg.number, style);
            result += rendered.view();
            rendered.append_padding(result);
        }
        i = end + 1;
    }
}

} // namespace

void visit_str_format_values(std::string_view fmt, const std::vector<StrFormatValue>& args,
                             const TextVisitor& emit, std::size_t window) {
    TextOutput out{emit, text_window(window)};
    format_values(fmt, args, out);
}
void visit_str_format(std::string_view fmt, const std::vector<std::string>& args,
                      const TextVisitor& emit, std::size_t window) {
    TextOutput out{emit, text_window(window)};
    format_values(fmt, TextArgs<std::string>{args}, out);
}
std::string str_format_values(const std::string& fmt,
                              const std::vector<StrFormatValue>& args) {
    std::string result;
    format_values(std::string_view(fmt), args, result);
    return result;
}
std::string str_format(const std::string& fmt,
                            const std::vector<std::string>& args) {
    std::string result;
    format_values(std::string_view(fmt), TextArgs<std::string>{args}, result);
    return result;
}
ScriptString script_str_format_values(const ScriptString& fmt,
                                      const std::vector<ScriptStrFormatValue>& args) {
    ScriptString result;
    format_values(fmt, args, result);
    return result;
}
ScriptString script_str_format(const ScriptString& fmt, const std::vector<ScriptString>& args) {
    ScriptString result;
    format_values(fmt, TextArgs<ScriptString>{args}, result);
    return result;
}

static std::string tick_text(double value, double mintick) {
    // Round to the nearest tick, with ties away from zero. Keep every
    // decimal place of the tick, even when the price ends in zeros.
    const double rounded = std::round(value / mintick) * mintick;
    const int decimals = std::isfinite(mintick)
        ? order_action::SizeDecimal(mintick).decimal_places() : 0;
    std::ostringstream oss;
    oss.exceptions(std::ios_base::badbit); // else a failed allocation cuts the text short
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
//
// The pattern language of java.text.SimpleDateFormat with English names. A run
// of one letter is one field and its length the number of places. A text in
// single quotes and every sign that is no letter stand as they are.

namespace {

// Built before main so formatting allocation failures can copy the message.
const coded<std::length_error> time_format_storage_failure{
    RunFailureValue{RunFailureCode::out_of_memory, nullptr},
    "time format output exceeds available string storage"};
static_assert(std::is_nothrow_copy_constructible_v<decltype(time_format_storage_failure)>,
              "time format storage failure must not allocate when copied");

struct TimeFields {
    std::tm local;         // the calendar fields of the zone, with its offset
    int millisecond;
    std::string_view zone; // as the caller names it
};

// Gathers the text in one window of fixed size: a short text leaves in one
// piece, and a long one needs no further memory.
class TimeText {
public:
    explicit TimeText(const TextOutput& output) : output_(output) {}
    void operator+=(char c) {
        if (size_ == sizeof bytes_) flush();
        bytes_[size_++] = c;
    }
    void operator+=(std::string_view text) {
        for (const char c : text) *this += c;
    }
    // At least `places` digits, but by the documentation of
    // java.text.DecimalFormat a wide field ends at 309.
    void number(int value, std::size_t places) {
        char digits[std::numeric_limits<int>::digits10 + 1];
        const auto end = std::to_chars(digits, digits + sizeof digits, value).ptr;
        const std::string_view text(digits, static_cast<std::size_t>(end - digits));
        for (auto i = std::min<std::size_t>(places, 309); i > text.size(); --i) *this += '0';
        *this += text;
    }
    void flush() {
        output_ += std::string_view(bytes_, size_);
        size_ = 0;
    }
private:
    const TextOutput& output_;
    std::size_t size_ = 0;
    char bytes_[CacheDefaults::TextWindows::time_work_bytes];
};

// Writes the field of `places` equal letters. False: the letter has no meaning.
bool write_time_field(TimeText& text, const TimeFields& time, char letter, std::size_t places) {
    static constexpr std::string_view months[] = {
        "January", "February", "March", "April", "May", "June",
        "July", "August", "September", "October", "November", "December"};
    static constexpr std::string_view weekdays[] = {
        "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    const std::tm& at = time.local;
    const int year = at.tm_year + 1900, weekday = at.tm_wday, half_day = at.tm_hour % 12;
    const long minutes = at.tm_gmtoff / 60;
    // Weeks begin on Sunday, and the one that holds 1 January is the first of
    // its year, also for the days of December in it.
    const bool next_year = at.tm_mon == 11 && at.tm_mday + 6 - weekday > 31;
    // The week of a day that is counted from 1 in its month or year.
    const auto week = [&](int day) { return (day - weekday + 5) / 7 + 1; };
    const auto number = [&](int value) { text.number(value, places); };
    const auto name = [&](std::string_view brief, std::string_view full) {
        text += places < 4 ? brief : full;
    };
    const auto years = [&](int value) {
        if (value < 1) value = 1 - value; // the year before 1 is 1 BC
        number(places == 2 ? value % 100 : value);
    };
    const auto offset = [&](bool with_minutes, std::string_view between) {
        const int size = static_cast<int>(minutes < 0 ? -minutes : minutes);
        text += minutes < 0 ? '-' : '+';
        text.number(size / 60, 2);
        if (!with_minutes) return;
        text += between;
        text.number(size % 60, 2);
    };
    switch (letter) {
    case 'G': text += year < 1 ? "BC" : "AD"; break;
    case 'y': years(year); break;
    case 'Y': years(year + next_year); break;
    case 'M':
    case 'L':
        if (places < 3) number(at.tm_mon + 1);
        else name(months[at.tm_mon].substr(0, 3), months[at.tm_mon]);
        break;
    case 'w': number(next_year ? 1 : week(at.tm_yday + 1)); break;
    case 'W': number(week(at.tm_mday)); break;
    case 'D': number(at.tm_yday + 1); break;
    case 'd': number(at.tm_mday); break;
    case 'F': number((at.tm_mday - 1) / 7 + 1); break;
    case 'E': name(weekdays[weekday].substr(0, 3), weekdays[weekday]); break;
    case 'u': number(weekday ? weekday : 7); break;
    case 'a': text += at.tm_hour < 12 ? "AM" : "PM"; break;
    case 'H': number(at.tm_hour); break;
    case 'k': number(at.tm_hour ? at.tm_hour : 24); break;
    case 'K': number(half_day); break;
    case 'h': number(half_day ? half_day : 12); break;
    case 'm': number(at.tm_min); break;
    case 's': number(at.tm_sec); break;
    case 'S': number(time.millisecond); break;
    case 'z':
        if (const auto* names = tz_util::zone_names(time.zone)) {
            const auto& chosen = at.tm_isdst > 0 ? names->daylight : names->standard;
            name(chosen.brief, chosen.full);
        } else if (minutes == 0) {
            name("GMT", "Greenwich Mean Time");
        } else {
            text += "GMT";
            offset(true, ":");
        }
        break;
    case 'Z': offset(true, ""); break;
    case 'X':
        if (places > 3) return false;
        if (minutes == 0) text += 'Z';
        else offset(places > 1, places > 2 ? ":" : "");
        break;
    default: return false;
    }
    return true;
}

void time_format_pattern(std::string_view format, const TimeFields& time,
                         const TextOutput& result) try {
    const auto pattern = format.substr(0, format.find('\0'));
    TimeText text(result);
    bool quoted = false, valid = true;
    for (std::size_t at = 0; valid && at < pattern.size();) {
        const char c = pattern[at];
        if (c == '\'') {
            // Two quotes in a row are one quote, inside a quoted text as well.
            const bool pair = pattern.substr(at, 2) == "''";
            if (pair) text += c;
            else quoted = !quoted;
            at += pair ? 2 : 1;
        } else if (!quoted && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
            const auto end = std::min(pattern.find_first_not_of(c, at), pattern.size());
            valid = write_time_field(text, time, c, end - at);
            at = end;
        } else {
            text += c;
            ++at;
        }
    }
    if (quoted || !valid)
        invalid_format("str.format_time", "unparseable",
                       "Invalid `format` value for the str.format_time() function: `" + std::string(pattern) + "`.");
    text.flush();
} catch (const std::bad_alloc&) {
    throw coded<std::length_error>(time_format_storage_failure);
} catch (const std::length_error&) {
    throw coded<std::length_error>(time_format_storage_failure);
}

void format_time_to(long long timestamp_ms, std::string_view format,
                    const std::string& timezone_in, const TextOutput& output) {
    const std::string& timezone = tz_util::resolve_script_timezone(timezone_in, "format_time");
    const bool before = timestamp_ms % 1000 < 0; // the second began before it
    const time_t secs = static_cast<time_t>(timestamp_ms / 1000 - before);
    TimeFields time{{}, static_cast<int>(timestamp_ms % 1000 + before * 1000), timezone};
    if (!timezone.empty() && timezone != "UTC" && timezone != "Etc/UTC") {
        tz_util::ScopedTimezone guard(timezone);
        localtime_r(&secs, &time.local);
    } else {
        gmtime_r(&secs, &time.local);
        time.local.tm_gmtoff = 0;
    }
    time_format_pattern(format, time, output);
}

} // namespace

std::string str_format_time(long long timestamp_ms,
                            const std::string& format,
                            const std::string& timezone_in) {
    std::string result;
    const TextVisitor append = [&](std::string_view part) { result += part; };
    format_time_to(timestamp_ms, format, timezone_in, {append, result.max_size()});
    return result;
}

void visit_str_format_time(long long timestamp_ms, std::string_view format,
                           const std::string& timezone_in, const TextVisitor& emit,
                           std::size_t window) {
    format_time_to(timestamp_ms, format, timezone_in, {emit, text_window(window)});
}

// ---------- str.split ----------
//
// An empty separator splits into UTF-16 units; an empty source is one empty
// part, as with any other separator.

namespace {

detail::TextUnit unit_at(std::string_view text, std::uint64_t at) {
    return detail::text_unit(at, [&](std::uint64_t offset, char* bytes, std::size_t count) {
        return text.copy(bytes, count, static_cast<std::size_t>(offset));
    });
}

} // namespace

void visit_str_split(std::string_view source, std::string_view separator,
                     const std::function<void(std::string_view, bool)>& emit, std::size_t window) {
    window = text_window(window);
    const auto emit_field = [&](std::string_view field) {
        while (field.size() > window) {
            emit(field.substr(0, window), false);
            field.remove_prefix(window);
        }
        emit(field, true);
    };
    if (separator.empty()) {
        std::uint64_t at = 0;
        do {
            const auto unit = unit_at(source, at);
            emit_field({unit.bytes.data(), unit.size});
            at = unit.next;
        } while (at < source.size());
        return;
    }
    for (;;) {
        const auto pos = source.find(separator);
        emit_field(source.substr(0, pos));
        if (pos == source.npos) break;
        source.remove_prefix(pos + separator.size());
    }
}

std::vector<std::string> str_split(const std::string& source,
                                        const std::string& separator) {
    std::vector<std::string> result;
    if (separator.empty()) {
        std::uint64_t at = 0;
        do {
            const auto unit = unit_at(source, at);
            result.emplace_back(unit.bytes.data(), unit.size);
            at = unit.next;
        } while (at < source.size());
        return result;
    }
    size_t start = 0;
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
    const auto code = format_code(std::string_view(format_mode));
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
    const auto rendered = script_pattern_text(value, std::string_view(format_mode));
    std::string result(rendered.view());
    rendered.append_padding(result);
    return result;
}

namespace {

void NumberText::append(std::string_view text) {
    std::memcpy(data.data() + size, text.data(), text.size());
    size += text.size();
}

template<class Output> void NumberText::append_padding(Output& output) const {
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
