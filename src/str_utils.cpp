#include <pineforge/str_utils.hpp>
#include <pineforge/detail/diagnostic_input.hpp>
#include <pineforge/order_action.hpp>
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
#include <utility>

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

// The only replacement that can feed a later token is the 'm' in
// MM -> %m. Apply the minute pass to the first pass's byte stream.
class TimeTokens {
public:
    explicit TimeTokens(std::string_view pattern) : input_(pattern) {}
    char peek() const { auto copy = *this; return copy.take(); }
    char take() {
        if (minute_) { minute_ = false; return 'M'; }
        const auto c = raw();
        if (c == 'm') {
            auto next = *this;
            if (next.raw() == 'm') {
                *this = next;
                minute_ = true;
                return '%';
            }
        }
        return c;
    }
private:
    std::string_view input_;
    char pending_ = 0;
    bool minute_ = false;
    char raw() {
        if (pending_) return std::exchange(pending_, '\0');
        if (input_.empty()) return 0;
        if (input_.size() >= 2) {
            switch (detail::input_code(input_.substr(0, 2))) {
            case DiagnosticCode::month_digits: pending_ = 'm'; break;
            case DiagnosticCode::date_digits: pending_ = 'd'; break;
            case DiagnosticCode::hour_digits: pending_ = 'H'; break;
            case DiagnosticCode::second_digits: pending_ = 'S'; break;
            default: break;
            }
            if (pending_) {
                input_.remove_prefix(2);
                return '%';
            }
            if (input_.size() >= 4 &&
                detail::input_code(input_.substr(0, 4)) == DiagnosticCode::year_digits) {
                input_.remove_prefix(4);
                pending_ = 'Y';
                return '%';
            }
        }
        const auto c = input_.front();
        input_.remove_prefix(1);
        return c;
    }
};

size_t time_format_directive_end(std::string_view fmt, size_t first) {
    size_t pos = first + 1;
    while (pos < fmt.size() && std::strchr("_-0^#", fmt[pos])) ++pos;
    while (pos < fmt.size() && fmt[pos] >= '0' && fmt[pos] <= '9') ++pos;
    if (pos < fmt.size() && (fmt[pos] == 'E' || fmt[pos] == 'O')) ++pos;
    if (pos < fmt.size()) ++pos;
    return pos;
}

// Render one libc directive. Keep the marker separate from the caller's
// bytes. For a wide field let libc choose the pad byte and sign placement
// on a short field, then extend its leading padding directly at the sink.
char time_directive(TimeTokens& tokens, const std::tm& fields, time_t seconds,
                    const TextOutput& output) {
    if (tokens.peek() == 's') {
        output += std::to_string(static_cast<long long>(seconds));
        return tokens.take();
    }
    const auto original = tokens;
    std::size_t length = 1;
    char flags[64] = " %";
    std::size_t pos = 2;
    char pad = 0;
    bool upper = false, invert = false;
    while (tokens.peek() && std::strchr("_-0^#", tokens.peek())) {
        const char c = tokens.take();
        if (c == '^') upper = true;
        else if (c == '#') invert = true;
        else pad = c;
        ++length;
    }
    if (pad) flags[pos++] = pad;
    if (upper) flags[pos++] = '^';
    if (invert) flags[pos++] = '#';
    std::size_t width = 0;
    constexpr auto maximum = static_cast<std::size_t>(std::numeric_limits<int>::max());
    while (tokens.peek() >= '0' && tokens.peek() <= '9') {
        const auto digit = static_cast<std::size_t>(tokens.take() - '0');
        width = width > (maximum - digit) / 10 ? maximum : width * 10 + digit;
        ++length;
    }
    constexpr auto work = CacheDefaults::TextWindows::time_work_bytes;
    constexpr auto probe = work / 2;
    if (width)
        pos = std::to_chars(flags + pos, flags + sizeof flags - 3, std::min(width, probe)).ptr - flags;
    if (tokens.peek() == 'E' || tokens.peek() == 'O') {
        flags[pos++] = tokens.take();
        ++length;
    }
    const char spec = tokens.take();
    if (spec) { flags[pos++] = spec; ++length; }
    char buffer[work];
    const auto written = std::strftime(buffer, sizeof buffer, flags, &fields);
    if (!written) throw coded<std::length_error>(time_format_storage_failure);
    std::string_view rendered(buffer + 1, written - 1);
    auto repeat = [&](std::size_t count, char byte) {
        // The unused end of the render window is also the padding buffer.
        const auto capacity = sizeof buffer - written;
        const auto n = std::min(capacity, count);
        std::memset(buffer + written, byte, n);
        while (count) {
            const auto piece = std::min(count, n);
            output += std::string_view(buffer + written, piece);
            count -= piece;
        }
    };
    // libc echoes unknown directives. Preserve the original spelling even
    // when the flag sequence was reduced or the width was rendered in parts.
    const std::string_view spelling(flags + 1, pos - 1);
    if (rendered.size() >= spelling.size() && rendered.substr(rendered.size() - spelling.size()) == spelling) {
        if (width > length && rendered.size() > spelling.size()) repeat(width - length, rendered.front());
        output += '%';
        auto copy = original;
        for (std::size_t i = 1; i < length; ++i) output += copy.take();
    } else {
        if (width > probe && rendered.size() == probe) {
            if (rendered.front() == '-' || rendered.front() == '+') {
                output += rendered.front();
                rendered.remove_prefix(1);
            }
            repeat(width - probe, rendered.front());
        }
        output += rendered;
    }
    return spec;
}

// Render the common case in one call. Token replacement never increases
// length, so the token buffer can be reused for the rendered bytes.
bool time_format_batch(std::string_view pattern, const std::tm& fields,
                       time_t seconds, const TextOutput& output, bool offsets) {
    constexpr auto work = CacheDefaults::TextWindows::time_work_bytes;
    if (pattern.size() >= work) return false;
    char buffer[work], marked[work];
    TimeTokens tokens(pattern);
    std::size_t size = 0;
    while (const char c = tokens.take()) buffer[size++] = c;
    const std::string_view fmt(buffer, size);
    marked[0] = ' ';
    std::size_t used = 1, directives = 0, width = 0;
    for (std::size_t pos = 0; pos < fmt.size();) {
        if (fmt[pos] == '%') {
            const auto start = pos;
            pos = time_format_directive_end(fmt, start);
            if (pos == start + 2 && fmt[start + 1] == 's') {
                const auto end = std::to_chars(marked + used, marked + work - 1,
                                               static_cast<long long>(seconds));
                if (end.ec != std::errc{}) return false;
                used = end.ptr - marked;
            } else {
                if (pos - start >= work - used) return false;
                std::memcpy(marked + used, fmt.data() + start, pos - start);
                used += pos - start;
                ++directives;
                std::size_t i = start + 1, digits = 0;
                while (i < pos && std::strchr("_-0^#", fmt[i])) ++i;
                while (i < pos && fmt[i] >= '0' && fmt[i] <= '9' && digits < work)
                    digits = 10 * digits + static_cast<unsigned>(fmt[i++] - '0');
                width = std::max(width, digits);
            }
        } else if (offsets && fmt[pos] == 'Z' && (!pos || fmt[pos - 1] != 'Z')
                   && (pos + 1 == fmt.size() || fmt[pos + 1] != 'Z')) {
            if (work - used <= 5) return false;
            const auto minutes = std::abs(fields.tm_gmtoff / 60);
            if (minutes / 60 >= 100) return false;
            marked[used++] = fields.tm_gmtoff < 0 ? '-' : '+';
            marked[used++] = static_cast<char>('0' + minutes / 600);
            marked[used++] = static_cast<char>('0' + minutes / 60 % 10);
            marked[used++] = static_cast<char>('0' + minutes % 60 / 10);
            marked[used++] = static_cast<char>('0' + minutes % 10);
            ++pos;
        } else {
            if (used == work - 1) return false;
            marked[used++] = fmt[pos++];
        }
    }
    marked[used] = '\0';
    const auto ceiling = used + 1 + directives * (width + 64);
    const auto written = std::strftime(buffer, std::min(work, ceiling), marked, &fields);
    if (!written) {
        if (ceiling <= work) throw coded<std::length_error>(time_format_storage_failure);
        return false;
    }
    output += std::string_view(buffer + 1, written - 1);
    return true;
}

void time_format_unquoted(std::string_view pattern, const std::tm& fields,
                          time_t unix_seconds, const TextOutput& output, bool offsets = true) {
    if (time_format_batch(pattern, fields, unix_seconds, output, offsets)) return;
    TimeTokens tokens(pattern);
    char previous = 0;
    while (char c = tokens.take()) {
        if (c == '%') {
            previous = time_directive(tokens, fields, unix_seconds, output);
            continue;
        }
        if (offsets && c == 'Z' && previous != 'Z' && tokens.peek() != 'Z') {
            const long minutes = fields.tm_gmtoff / 60;
            const long magnitude = minutes < 0 ? -minutes : minutes;
            output += fields.tm_gmtoff < 0 ? '-' : '+';
            const std::string hours = std::to_string(magnitude / 60);
            if (hours.size() < 2) output += '0';
            output += hours;
            output += static_cast<char>('0' + magnitude % 60 / 10);
            output += static_cast<char>('0' + magnitude % 10);
        } else {
            output += c;
        }
        previous = c;
    }
}

bool time_format_has_unmatched_quote(std::string_view pattern) {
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

void time_format_pattern(std::string_view format, const std::tm& fields,
                         time_t unix_seconds, const TextOutput& result) try {
    const auto pattern = format.substr(0, format.find('\0'));
    // Validate the supplied quotes before the raw directive scanner runs.
    // Both a quoted span and a doubled apostrophe consume a pair.
    if (std::count(pattern.begin(), pattern.end(), '\'') % 2 != 0)
        invalid_format("str.format_time", "unparseable",
                       "Invalid `format` value for the str.format_time() function: `" + std::string(pattern) + "`.");
    if (time_format_has_unmatched_quote(pattern)) {
        return time_format_unquoted(pattern, fields, unix_seconds, result, false);
    }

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
            time_format_unquoted(pattern.substr(pos), fields, unix_seconds, result);
            break;
        }
        time_format_unquoted(pattern.substr(pos, first_quote - pos), fields, unix_seconds, result);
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
} catch (const std::bad_alloc&) {
    throw coded<std::length_error>(time_format_storage_failure);
} catch (const std::length_error&) {
    throw coded<std::length_error>(time_format_storage_failure);
}

void format_time_to(long long timestamp_ms, std::string_view format,
                    const std::string& timezone_in, const TextOutput& output) {
    const std::string& timezone = tz_util::resolve_script_timezone(timezone_in, "format_time");
    const time_t secs = static_cast<time_t>(timestamp_ms / 1000 - (timestamp_ms % 1000 < 0));
    struct tm tm_buf;
    if (!timezone.empty() && timezone != "UTC" && timezone != "Etc/UTC") {
        tz_util::ScopedTimezone guard(timezone);
        localtime_r(&secs, &tm_buf);
        return time_format_pattern(format, tm_buf, secs, output);
    }
    gmtime_r(&secs, &tm_buf);
    tm_buf.tm_gmtoff = 0;
    // strftime may read TZ (libc is allowed to call tzset), so the UTC fields
    // are formatted under the environment lock too: no TZ switch, and no read
    // while another thread switches or restores.
    const tz_util::EnvironmentLock environment;
    time_format_pattern(format, tm_buf, secs, output);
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

void visit_str_split(std::string_view source, std::string_view separator,
                     const std::function<void(std::string_view, bool)>& emit, std::size_t window) {
    window = text_window(window);
    for (;;) {
        const auto pos = separator.empty() ? source.npos : source.find(separator);
        auto field = source.substr(0, pos);
        while (field.size() > window) {
            emit(field.substr(0, window), false);
            field.remove_prefix(window);
        }
        emit(field, true);
        if (pos == source.npos) break;
        source.remove_prefix(pos + separator.size());
    }
}

std::vector<std::string> str_split(const std::string& source,
                                        const std::string& separator) {
    if (separator.empty()) {
        return {source};
    }
    std::vector<std::string> result;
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
