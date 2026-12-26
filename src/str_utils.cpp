#include <pineforge/str_utils.hpp>
#include <pineforge/detail/diagnostic_input.hpp>
#include <pineforge/price_grid.hpp>
#include <pineforge/run_failure.hpp>
#include "str_utils_internal.hpp"
#include "timezone.hpp"
#include "timezone_names.hpp"
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <new>
#include <stdexcept>
#include <string>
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
// A number has all the digits of its shortest round-trip spelling. Under a
// pattern str.tostring rounds those digits, a half up; without one, under a
// percent sign and in str.format the exact value is rounded. Kernel order,
// fill and settlement code never calls these.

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

// Collects a text in pieces, so that a long one needs no storage of its own.
template <class Output> class TextPieces {
public:
    explicit TextPieces(Output& output) : output_(output) {}
    void operator+=(char c) {
        if (size_ == data_.size()) flush();
        data_[size_++] = c;
    }
    void operator+=(std::string_view text) { for (const char c : text) *this += c; }
    void flush() {
        output_ += std::string_view(data_.data(), size_);
        size_ = 0;
    }
private:
    Output& output_;
    std::array<char, 256> data_{};
    std::size_t size_ = 0;
};

// Spells a number that isn't negative with the digits its text has. A whole number has all
// of them below 2^58. From there on its last digit is rounded to a zero, from 2^61 on its
// last two. From 2^63 on it has the fewest digits that lie closer to it than half the way
// to the next number.
std::to_chars_result spell_digits(char* first, char* last, double size) {
    if (size < 0x1p58) return std::to_chars(first, last, size);
    if (size < 0x1p63) {
        const std::uint64_t cut = size < 0x1p61 ? 10 : 100;
        return std::to_chars(first, last, (static_cast<std::uint64_t>(size) + cut / 2) / cut * cut);
    }
    const auto shortest = std::to_chars(first, last, size, std::chars_format::scientific);
    // The shortest spelling reads back, but it can lie exactly half-way. Without its factors
    // of two it then has 54 bits, one more than a number holds.
    const char* const exponent = std::find(first, shortest.ptr, 'e');
    std::uint64_t bits = 0;
    int places = -1;
    for (const char* at = first; at != exponent; ++at) {
        if (*at == '.') continue;
        bits = bits * 10 + static_cast<std::uint64_t>(*at - '0');
        ++places;
    }
    int zeros = 0;
    std::from_chars(exponent + 2, shortest.ptr, zeros);
    zeros -= places;
    while (bits % 2 == 0) bits /= 2;
    for (; zeros > 0 && bits >> 54 == 0; --zeros) bits *= 5;
    if (zeros != 0 || bits >> 53 != 1) return shortest;
    // Add digits until the spelling moves.
    std::to_chars_result longer{};
    do longer = std::to_chars(first, last, size, std::chars_format::scientific, ++places);
    while (*(std::find(first, longer.ptr, 'e') - 1) == '0');
    return longer;
}

// The digits of a number's text without the zeros at both ends, and the place of the
// decimal point in them. A zero has none.
struct NumberDigits {
    std::array<char, std::numeric_limits<double>::max_digits10 + 8> data{};
    std::int64_t count = 0, point = 0;
    // On both sides of the digits stand zeros.
    char operator[](std::int64_t at) const {
        return at >= 0 && at < count ? data[static_cast<std::size_t>(at)] : '0';
    }
};

NumberDigits number_digits(double size) {
    NumberDigits digits;
    char spelling[std::tuple_size_v<decltype(digits.data)>];
    const auto written = spell_digits(spelling, spelling + sizeof spelling, size);
    if (written.ec != std::errc{})
        throw coded<std::runtime_error>(RunFailureCode::engine_invariant, {},
                                        "shortest-decimal conversion failed");
    const char* const exponent = std::find(spelling, written.ptr, 'e');
    bool fraction = false;
    for (const char* at = spelling; at != exponent; ++at) {
        if (*at == '.') { fraction = true; continue; }
        const bool leading = digits.count == 0 && *at == '0';
        if (!leading) digits.data[static_cast<std::size_t>(digits.count++)] = *at;
        if (!fraction) ++digits.point;
        if (leading) --digits.point;
    }
    if (exponent != written.ptr) {
        int power = 0;
        std::from_chars(exponent + 2, written.ptr, power);
        digits.point += exponent[1] == '-' ? -power : power;
    }
    while (digits.count > 0 && digits[digits.count - 1] == '0') --digits.count;
    return digits;
}

// Cuts the digits behind the first `keep` of them. With `exact` the number itself decides
// about a single 5, for it can be less than the half or more. An exact half goes up; with
// `even` it goes to the even digit, unless the number is whole.
void cut_digits(NumberDigits& digits, std::int64_t keep, double size, bool exact, bool even) {
    if (keep >= digits.count) return;
    bool up = keep >= 0 && digits[keep] >= '5';
    if (up && exact && keep + 1 == digits.count && digits[keep] == '5') {
        char all[80];
        std::to_chars(all, all + sizeof all, size, std::chars_format::scientific, 60);
        all[1] = all[0]; // The point stood there.
        int side = 0;
        for (std::int64_t at = 0; at <= 60 && side == 0; ++at) side = all[at + 1] - digits[at];
        up = side > 0 || (side == 0 && (!even || size == std::floor(size)
                                        || digits[keep - 1] % 2 != 0));
    }
    digits.count = std::max<std::int64_t>(keep, 0);
    if (up) {
        while (digits.count > 0 && digits[digits.count - 1] == '9') --digits.count;
        if (digits.count > 0) {
            ++digits.data[static_cast<std::size_t>(digits.count - 1)];
        } else {
            digits.data[static_cast<std::size_t>(digits.count++)] = '1';
            ++digits.point;
        }
    }
    while (digits.count > 0 && digits[digits.count - 1] == '0') --digits.count;
    if (digits.count == 0) digits.point = 0;
}

// The number nearest to the digits of a number's text up to `places` behind the point.
double round_digits(double value, std::int64_t places) {
    NumberDigits digits = number_digits(std::fabs(value));
    if (digits.point + places >= digits.count) return value;
    cut_digits(digits, digits.point + places, value, false, false);
    char text[64] = "0";
    char* const end = std::copy_n(digits.data.begin(), digits.count, text + 1);
    *end = 'e';
    std::to_chars(end + 1, text + sizeof text - 1, digits.point - digits.count);
    return std::copysign(std::strtod(text, nullptr), value);
}

template <class Text>
bool stands_at(const Text& text, typename Text::size_type at, std::string_view sign) {
    for (const char c : sign) {
        if (at >= text.size() || text[at] != c) return false;
        ++at;
    }
    return true;
}

// The characters of a text in a number pattern, from `at` to one of the signs in `end`.
// Quotes hide a sign, and two of them are one.
template <class Text> struct PatternText {
    const Text& pattern;
    typename Text::size_type at;
    std::string_view end;
    bool quoted;
    char letter;
    // Takes the next character, if there is one.
    bool next() {
        for (; at < pattern.size(); ++at) {
            letter = pattern[at];
            if (letter != '\'') {
                if (!quoted && end.find(letter) != end.npos) return false;
            } else if (at + 1 < pattern.size() && pattern[at + 1] == letter) {
                ++at;
            } else {
                quoted = !quoted;
                continue;
            }
            ++at;
            return true;
        }
        return false;
    }
};

// A number pattern, read as Java's DecimalFormat reads it: a text, the places for the
// digits and a text again, and behind a ; the two texts of a number below zero. The texts
// stay in the pattern.
template <class Text> struct NumberPattern {
    using Index = typename Text::size_type;
    const Text& pattern;
    Index back_at = 0, below_front_at = 0, below_back_at = 0;
    bool own_below = false;                // A number below zero has two texts of its own.
    std::int64_t whole = 0, zeros = 0;     // The places in front of the point; those always written.
    std::int64_t places = 0, required = 0; // The same behind the point.
    bool point = false;
    std::int64_t group = -1;               // The places behind the last comma.
    std::int64_t power = 0;                // The digits an exponent has at least.
    double factor = 1;

    PatternText<Text> front() const { return {pattern, 0, "#0,.;", false, '\0'}; }
    PatternText<Text> back() const { return {pattern, back_at, ";", false, '\0'}; }
    PatternText<Text> below_front() const { return {pattern, below_front_at, "#0,.", false, '\0'}; }
    PatternText<Text> below_back() const { return {pattern, below_back_at, ";", false, '\0'}; }

    explicit NumberPattern(const Text& source) : pattern(source) {
        Index at = read_factor(front());
        for (; at < pattern.size(); ++at) {
            const char c = pattern[at];
            if (c == '0' || c == '#') {
                ++(point ? places : whole);
                if (c == '0') ++(point ? required : zeros);
                if (!point && group >= 0) ++group;
            } else if (c == ',') {
                if (!point) group = 0;
            } else if (c == '.') {
                point = true;
            } else {
                break;
            }
        }
        // Without any 0 the place in front of the point is written all the same, or else
        // the first one behind it.
        if (point && zeros + required == 0) {
            zeros = std::min<std::int64_t>(whole, 1);
            required = std::min<std::int64_t>(places, 1 - zeros);
        }
        if (whole + places > 0 && stands_at(pattern, at, "E0"))
            while (++at < pattern.size() && pattern[at] == '0') ++power;
        back_at = at;
        at = read_factor(back());
        if (at + 1 >= pattern.size()) return;
        below_front_at = at + 1;
        auto other = below_front();
        while (other.next()) {}
        for (at = other.at; at < pattern.size(); ++at)
            if (std::string_view("#0,.E").find(pattern[at]) == std::string_view::npos) break;
        below_back_at = at;
        own_below = !same(front(), below_front()) || !same(back(), below_back());
    }

    // Reads a text to its end. A % in it multiplies the number by 100, a ‰ by 1000.
    Index read_factor(PatternText<Text> text) {
        while (text.next()) {
            if (text.quoted) continue;
            if (text.letter == '%') factor = 100;
            if (stands_at(pattern, text.at - 1, "‰")) factor = 1000;
        }
        return text.at;
    }

    static bool same(PatternText<Text> a, PatternText<Text> b) {
        for (;;) {
            const bool more = a.next();
            if (more != b.next()) return false;
            if (!more) return true;
            if (a.letter != b.letter) return false;
        }
    }

    // In str.format the sign for a currency stands for the dollar.
    template <class Output>
    void write_text(PatternText<Text> text, bool message, Output& out) const {
        while (text.next()) {
            if (message && !text.quoted && stands_at(pattern, text.at - 1, "¤")) {
                text.next();
                out += '$';
            } else {
                out += text.letter;
            }
        }
    }

    template <class Output> void write_digits(const NumberDigits& digits, Output& out) const {
        std::int64_t first = digits.point, left = std::max(first, zeros);
        std::int64_t behind = required, exponent = 0;
        if (power > 0) {
            // With more places than zeros in front of the point the exponent is a multiple
            // of the places.
            const std::int64_t step = whole > std::max<std::int64_t>(zeros, 1) ? whole : 0;
            left = step ? 1 : zeros;
            if (digits.count > 0) {
                exponent = !step ? first - zeros
                    : (first > 0 ? first - 1 : first - step) / step * step;
                left = first = first - exponent;
            }
            behind = std::max<std::int64_t>(0, zeros + required - left);
        }
        const std::int64_t end = std::max(digits.count, first + behind);
        if (power == 0 && left <= 0 && end <= first) out += '0'; // under #E0 a zero has no digit
        for (; left > 0; --left) {
            out += digits[first - left];
            if (power == 0 && group > 0 && left > 1 && (left - 1) % group == 0) out += ',';
        }
        if (end > first || (point && places == 0)) out += '.';
        for (std::int64_t at = first; at < end; ++at) out += digits[at];
        if (power > 0) {
            char size[24];
            const char* const last = std::to_chars(size, size + sizeof size, std::abs(exponent)).ptr;
            out += exponent < 0 ? "E-" : "E";
            for (std::int64_t filled = last - size; filled < power; ++filled) out += '0';
            out += std::string_view(size, static_cast<std::size_t>(last - size));
        }
    }
};

// A number under a pattern. `message`: the pattern stands in str.format.
template <class Text, class Output>
void write_number(double value, const Text& pattern, bool message, Output& out) {
    if (std::isnan(value) || (!message && std::isinf(value))) {
        out += "NaN";
        return;
    }
    const NumberPattern<Text> form(pattern);
    if (!message) {
        // str.tostring rounds a number to the places of its pattern before it writes it: a 5
        // goes up by the written digits. With a percent sign, without a place and without a
        // point it leaves that out. A zero has no sign.
        if (form.point && form.whole + form.places > 0 && pattern.find('%') == Text::npos)
            value = round_digits(value, form.places);
        value += 0.0;
    }
    value *= form.factor;
    const double size = std::fabs(value);
    NumberDigits digits;
    if (!std::isinf(size)) {
        digits = number_digits(size);
        const std::int64_t before = form.power > 0 ? form.whole : digits.point;
        cut_digits(digits, before + form.places, size, true, message);
    }
    const bool below = std::signbit(value);
    const bool own = below && form.own_below;
    if (below && !own) out += '-';
    form.write_text(own ? form.below_front() : form.front(), message, out);
    if (std::isinf(size)) out += "∞";
    else form.write_digits(digits, out);
    form.write_text(own ? form.below_back() : form.back(), message, out);
}

// Only names ignore case. A custom pattern keeps its letters and blanks.
template <class Text>
bool keyword(const Text& name, std::string_view word) {
    if (name.size() != word.size()) return false;
    for (std::size_t i = 0; i < word.size(); ++i) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != word[i]) return false;
    }
    return true;
}

// A number in str.format, with the words for a style as patterns.
template <class Text, class Output>
void write_number_style(double value, const Text& style, Output& out) {
    const auto name = trim_blanks(style);
    const std::string_view pattern = name.empty() ? "#,##0.###"
        : keyword(name, "integer") ? "#,##0"
        : keyword(name, "percent") ? "#,##0%"
        : keyword(name, "currency") ? "¤#,##0.00" : "";
    if (pattern.empty()) write_number(value, style, true, out);
    else write_number(value, pattern, true, out);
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

// Read a signed 32-bit index directly from either kind of text. Leading
// zeros can be arbitrarily long, and blanks are not part of the number.
template <class Text>
std::size_t argument_position(const Text& digits) {
    const auto invalid = [&] {
        invalid_format("str.format", "unparseable", "can't parse argument number: ", digits);
    };
    if (digits.empty()) invalid();
    const bool negative = digits[0] == '-';
    typename Text::size_type i = negative || digits[0] == '+' ? 1 : 0;
    if (i == digits.size()) invalid();
    const std::uint32_t limit = std::numeric_limits<std::int32_t>::max() + (negative ? 1u : 0u);
    std::uint32_t position = 0;
    for (; i < digits.size(); ++i) {
        const int digit = digits[i] - '0';
        if (digit < 0 || digit > 9 || position > (limit - digit) / 10) invalid();
        position = position * 10 + digit;
    }
    if (negative && position != 0)
        invalid_format("str.format", "unparseable",
                       "negative argument number: -" + std::to_string(position));
    if (position >= 10000)
        invalid_format("str.format", "unparseable",
                       std::to_string(position) + " exceeds the ArgumentIndex implementation limit");
    return position;
}

enum class FormatType { plain, number, date, time, choice };

template <class Text>
FormatType format_type(const Text& token) {
    const auto name = trim_blanks(token);
    if (name.empty()) return FormatType::plain;
    if (keyword(name, "number")) return FormatType::number;
    if (keyword(name, "date")) return FormatType::date;
    if (keyword(name, "time")) return FormatType::time;
    if (keyword(name, "choice")) return FormatType::choice;
    invalid_format("str.format", "unparseable", "unknown format type: ", token);
}

// Read the index, type and style as slices. Quotes belong to the part they
// enclose, and hide commas and braces from the surrounding pattern.
template <class Text>
bool read_placeholder(const Text& fmt, typename Text::size_type& at, std::array<Text, 3>& parts) {
    using Index = typename Text::size_type;
    Index begin = ++at, depth = 1;
    std::size_t part = 0;
    bool quoted = false;
    for (; at < fmt.size(); ++at) {
        const char c = fmt[at];
        if (c == '\'') quoted = !quoted;
        if (quoted) continue;
        if (c == '{') ++depth;
        if (c == '}' && --depth == 0) {
            parts[part] = fmt.substr(begin, at - begin);
            ++at;
            return true;
        }
        if (c == ',' && part < 2) {
            parts[part++] = fmt.substr(begin, at - begin);
            begin = at + 1;
        } else if (c == ' ' && part == 1 && at == begin) {
            ++begin; // Even in a diagnostic, skip initial spaces before the type.
        }
    }
    if (depth == 1)
        invalid_format("str.format", "unparseable", "Unmatched braces in the pattern.");
    return false; // An unfinished inner brace takes the rest of the pattern with it.
}

template <class Text, class Output>
void write_calendar(double value, FormatType type, const Text& style, Output& result) {
    if (std::isnan(value)) value = 0;
    if (std::fabs(value) >= 9.2e18) {
        TextPieces<Output> pieces(result);
        write_number_style(value, std::string_view{}, pieces);
        pieces.flush();
        return;
    }
    const bool date = type == FormatType::date;
    const auto name = trim_blanks(style);
    std::string_view pattern;
    std::string custom;
    if (name.empty() || keyword(name, "medium")) pattern = date ? "MMM d, yyyy" : "h:mm:ss\u202Fa";
    else if (keyword(name, "short")) pattern = date ? "M/d/yy" : "h:mm\u202Fa";
    else if (keyword(name, "long")) pattern = date ? "MMMM d, yyyy" : "h:mm:ss\u202Fa z";
    else if (keyword(name, "full")) pattern = date ? "EEEE, MMMM d, yyyy" : "h:mm:ss\u202Fa zzzz";
    else if constexpr (std::is_same_v<Text, ScriptString>) {
        // Only this placeholder's calendar pattern needs a contiguous view.
        custom.resize(style.size());
        style.read(0, custom.data(), custom.size());
        pattern = custom;
    } else {
        pattern = style;
    }
    // The zone's spelling selects the UTC names for z and zzzz.
    visit_str_format_time(static_cast<long long>(value), pattern, "Etc/UTC",
                          [&](std::string_view part) { result += part; });
}

template <class Text, class Args, class Output>
void read_format(const Text& fmt, const Args& args, Output& result, bool render) {
    bool quoted = false;
    using Index = typename Text::size_type;
    for (Index i = 0; i < fmt.size();) {
        const char c = fmt[i];
        if (c == '\'') {
            if (i + 1 < fmt.size() && fmt[i + 1] == '\'') {
                if (render) result += '\'';
                i += 2;
            } else {
                quoted = !quoted;
                ++i;
            }
            continue;
        }
        if (quoted || c != '{') {
            if (render) result += c;
            ++i;
            continue;
        }
        const Index begin = i;
        std::array<Text, 3> parts{};
        if (!read_placeholder(fmt, i, parts)) break;
        const auto index = argument_position(parts[0]);
        const auto type = format_type(parts[1]);
        if (!render) continue;
        if (index >= args.size()) {
            result += '{';
            result += std::to_string(index);
            result += '}';
            continue;
        }
        const auto& arg = args[index];
        if (arg.kind == std::decay_t<decltype(arg)>::Kind::Text) {
            if (type == FormatType::number)
                invalid_format("str.format", "unsupported_combination",
                               "Cannot format given Object as a Number");
            if (type == FormatType::date || type == FormatType::time)
                invalid_format("str.format", "unsupported_combination",
                               "Cannot format given Object as a Date");
            result += arg.text;
        } else if (type == FormatType::choice) {
            result += fmt.substr(begin, i - begin);
        } else if (type == FormatType::date || type == FormatType::time) {
            write_calendar(arg.number, type, parts[2], result);
        } else {
            TextPieces<Output> pieces(result);
            if (type == FormatType::plain) parts[2] = Text{};
            write_number_style(arg.number, parts[2], pieces);
            pieces.flush();
        }
    }
}

// Validate before looking at arguments or sending a byte to a visitor.
// Rereading the same slices keeps even a stored pattern out of working memory.
template <class Text, class Args, class Output>
void format_values(const Text& fmt, const Args& args, Output& result) {
    read_format(fmt, args, result, false);
    if constexpr (std::is_same_v<Text, ScriptString>) {
        result = fmt;
        result.clear(); // Keep a compatibility Store owner with the result.
    }
    read_format(fmt, args, result, true);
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

// A price: the nearest unit of the scale, halves away from zero, then the nearest tick,
// halves up, with as many places as the scale has.
template <class Output>
static void write_tick(double value, double mintick, double pricescale, Output& out) {
    // A scale coarser than the tick says nothing about its places.
    const double move = std::round(mintick * pricescale);
    const auto grid = move >= 1 && std::isfinite(move)
        ? internal::PriceGrid::Counts{pricescale, move}
        : internal::PriceGrid{mintick}.counts();
    // At scale one, write whole numbers as they are, even between ticks.
    double amount = value;
    if (grid.scale != 1 || value != std::trunc(value)) {
        // Dividing by the unit can land on a different side of a half
        // than multiplying by the scale. Unit ties go away from zero;
        // tick ties go to the higher tick. The count stops at 2^63.
        const double unit = 1.0 / grid.scale;
        const double units = std::clamp(std::round(value / unit), -0x1p63, 0x1p63);
        const double ticks = std::floor(units / grid.move + 0.5);
        amount = ticks * grid.move;
    }
    const double price = std::fabs(amount / grid.scale);
    if (!std::isfinite(price)) {
        out += "NaN";
        return;
    }
    const std::int64_t places = std::max<std::int64_t>(number_digits(grid.scale).point - 1, 0);
    NumberDigits digits;
    if (std::fabs(amount) < 0x1p53 && grid.scale >= 1 && grid.scale < 0x1p60) {
        // Divide the whole count one decimal place at a time. The written
        // count never exceeds the original, since the power of ten is at
        // most the scale. The remainder decides an exact half without first
        // turning a fraction such as 3/20 into a double.
        const auto scale = static_cast<std::uint64_t>(grid.scale);
        const auto count = static_cast<std::uint64_t>(std::fabs(amount));
        auto written = count / scale;
        auto remainder = count % scale;
        for (std::int64_t place = 0; place < places; ++place) {
            remainder *= 10;
            written = written * 10 + remainder / scale;
            remainder %= scale;
        }
        if (2 * remainder > scale || (2 * remainder == scale && written % 2)) ++written;
        digits = number_digits(static_cast<double>(written));
        if (written > 0) digits.point -= places;
    } else {
        // A larger count can be wider than a number is exact: the price's own digits.
        digits = number_digits(price);
        cut_digits(digits, digits.point + places, price, true, true);
    }
    // A negative tick keeps its sign even when its displayed digits are zero.
    if (amount < 0) out += '-';
    const std::string_view whole = "0";
    NumberPattern<std::string_view> form(whole);
    form.places = form.required = places;
    form.write_digits(digits, out);
}

// str.tostring into an empty `output`.
template <class Text, class Output>
static Output number_text(double value, const Text& mode, double mintick, double pricescale,
                          Output output) {
    const auto code = format_code(mode);
    TextPieces<Output> out(output);
    if (code == DiagnosticCode::percentage) {
        write_number(value, std::string_view("0.00"), false, out);
        out += '%'; // The sign stands behind a missing number too.
    } else if (std::isinf(value) && code == DiagnosticCode::price_grid && mintick > 0) {
        out += value < 0 ? "-Infinity" : "Infinity";
    } else if (is_na(value) && code != DiagnosticCode::scaled) {
        out += "NaN";
    } else if (code == DiagnosticCode::price_grid && mintick > 0) {
        write_tick(value, mintick, pricescale, out);
        out.flush();
        return output;
    } else if (code == DiagnosticCode::scaled) {
        // An infinity gets the largest unit: NaNT.
        const double magnitude = std::fabs(value);
        double scale = 1;
        std::string_view unit;
        if (magnitude >= 1e12) { scale = 1e12; unit = "T"; }
        else if (magnitude >= 1e9) { scale = 1e9; unit = "B"; }
        else if (magnitude >= 1e6) { scale = 1e6; unit = "M"; }
        else if (magnitude >= 1e3) { scale = 1e3; unit = "K"; }
        write_number(value / scale, std::string_view(unit.empty() ? "#" : "#.###"), false, out);
        out += unit;
    } else if (mode.empty() || code == DiagnosticCode::price_grid) {
        // Without a pattern, or a positive tick: up to ten places, by the exact value, and
        // an exponent from 10^21 on and from 10^-21 down.
        const double size = std::fabs(value);
        const bool in_full = size == 0.0 || (size > 1e-21 && size < 1e21);
        write_number(value, std::string_view(in_full ? "#.##########" : "0.##########E0"), true, out);
    } else {
        write_number(value, mode, false, out);
    }
    out.flush();
    // A text that is nothing but a zero, such as 0 or 00, has no sign, unless it is a price's.
    if (output.size() > 1 && output[0] == '-') {
        auto end = output.size();
        while (end > 1 && (output[end - 1] == '0' || output[end - 1] == ',')) --end;
        if (end == 1) output = output.substr(1);
    }
    return output;
}

ScriptString str_tostring(detail::o1::Store& store, double value,
                          const ScriptString& mode, double mintick, double pricescale) {
    return number_text(value, mode, mintick, pricescale, ScriptString(store));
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
    const tz_util::ZoneName* zone_name = nullptr;
};

// Some zones mark winter as daylight time. Prefer an abbreviation that
// identifies just one of the two names, then fall back to the daylight flag.
const tz_util::ZoneName* zone_name_at(const tz_util::ZoneNames* names, const std::tm& local) {
    if (!names) return nullptr;
    if (local.tm_zone) {
        const std::string_view abbreviation = local.tm_zone;
        const bool matches_standard = abbreviation == names->standard.brief;
        const bool matches_daylight = abbreviation == names->daylight.brief;
        if (matches_standard != matches_daylight)
            return matches_daylight ? &names->daylight : &names->standard;
    }
    return local.tm_isdst > 0 ? &names->daylight : &names->standard;
}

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
        if (time.zone_name) {
            name(time.zone_name->brief, time.zone_name->full);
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

// A day before 15 October 1582 counts by the calendar of that time, in which every fourth year
// is a leap year (recorded on TradingView). The years from 1901 to 2099 have the same rule, with
// each day thirteen days later. So the date is read there, a number of times four years on. The
// weekday is the same in both calendars.
void read_by_the_old_calendar(std::tm& local, std::int64_t secs) {
    constexpr std::int64_t day = 86400, four_years = 1461 * day;
    secs += local.tm_gmtoff;
    if (secs >= -141427 * day) return;
    const std::int64_t times = 1 - secs / four_years;
    const time_t later = static_cast<time_t>(secs + times * four_years - 13 * day);
    std::tm date{};
    gmtime_r(&later, &date);
    local.tm_year = static_cast<int>(date.tm_year - 4 * times);
    local.tm_mon = date.tm_mon;
    local.tm_mday = date.tm_mday;
    local.tm_yday = date.tm_yday;
}

void format_time_to(long long timestamp_ms, std::string_view format,
                    const std::string& timezone_in, const TextOutput& output) {
    const std::string& timezone = tz_util::resolve_script_timezone(timezone_in, "format_time");
    const bool before = timestamp_ms % 1000 < 0; // the second began before it
    const time_t secs = static_cast<time_t>(timestamp_ms / 1000 - before);
    TimeFields time{{}, static_cast<int>(timestamp_ms % 1000 + before * 1000)};
    const auto* names = format.find('z') == format.npos ? nullptr : tz_util::zone_names(timezone);
    if (!timezone.empty() && timezone != "UTC" && timezone != "Etc/UTC") {
        tz_util::ScopedTimezone guard(timezone);
        localtime_r(&secs, &time.local);
        // Restoring the previous zone can invalidate tm_zone. Keep the table entry.
        time.zone_name = zone_name_at(names, time.local);
    } else {
        gmtime_r(&secs, &time.local);
        time.local.tm_gmtoff = 0;
        time.zone_name = zone_name_at(names, time.local);
    }
    read_by_the_old_calendar(time.local, secs);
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

std::string str_tostring(double value, const std::string& format_mode,
                         double mintick, double pricescale) {
    return number_text(value, std::string_view(format_mode), mintick, pricescale, std::string());
}

} // namespace pineforge
