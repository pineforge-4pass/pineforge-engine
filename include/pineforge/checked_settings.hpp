#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/pineforge.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge::checked_settings {

/** A thrown legacy setter's original message, propagated to native begin. */
class LatchedSettingsFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Error {
    int status;
    const char* message;
};

inline void require(bool condition, const char* message,
                    int status = PF_SETTINGS_INVALID_ARGUMENT) {
    if (!condition) throw Error{status, message};
}

inline void copy_error(char* error, std::size_t capacity, const char* message) noexcept {
    if (!error || capacity == 0) return;
    const auto count = std::min(capacity - 1, std::strlen(message));
    std::memcpy(error, message, count);
    error[count] = '\0';
}

template <typename Function>
int boundary(char* error, std::size_t capacity, Function&& function) noexcept {
    copy_error(error, capacity, "");
    try {
        std::forward<Function>(function)();
        return PF_SETTINGS_OK;
    } catch (const Error& failure) {
        copy_error(error, capacity, failure.message);
        return failure.status;
    } catch (const std::exception& failure) {
        copy_error(error, capacity, failure.what());
    } catch (...) {
        copy_error(error, capacity, "unknown C++ exception");
    }
    return PF_SETTINGS_EXCEPTION;
}

inline std::string number(double value) {
    if (!std::isfinite(value)) return "na";
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
    return stream.str();
}

template <typename Integer, std::enable_if_t<std::is_integral_v<Integer>
    && !std::is_same_v<Integer, bool>, int> = 0>
inline std::string number(Integer value) { return std::to_string(value); }
inline std::string number(bool value) { return value ? "true" : "false"; }

inline std::int64_t parse_integer(std::string_view value, int bits = 32) {
    require(!value.empty(), "expected an integer");
    if (value.find_first_of(".eE") != std::string::npos) {
        std::size_t offset = 0;
        const bool negative = value[offset] == '-';
        if (value[offset] == '+' || negative) ++offset;
        // Retain only the significant prefix. Discarded places can only
        // contribute trailing zeros if the scaled number is an int64_t.
        char prefix[20];
        prefix[0] = '-';
        std::size_t significant = 0, last_nonzero = 0;
        const auto scan = [&] {
            const auto begin = offset;
            while (offset < value.size() && value[offset] >= '0' && value[offset] <= '9') {
                const char digit = value[offset++];
                if (!significant && digit == '0') continue;
                if (++significant <= 19) prefix[significant] = digit;
                if (digit != '0') last_nonzero = significant;
            }
            return offset - begin;
        };
        const auto whole_digits = scan();
        std::size_t fractional_digits = 0;
        if (offset < value.size() && value[offset] == '.') {
            ++offset;
            fractional_digits = scan();
        }
        require(whole_digits || fractional_digits, "expected an integer");
        std::int64_t exponent = 0;
        if (offset < value.size() && (value[offset] == 'e' || value[offset] == 'E')) {
            ++offset;
            const auto exponent_text = value.substr(offset);
            require(exponent_text.find_first_of(".eE") == std::string::npos, "invalid integer exponent");
            try {
                exponent = parse_integer(exponent_text);
            } catch (const Error&) {
                throw Error{PF_SETTINGS_INVALID_ARGUMENT, "invalid integer exponent"};
            }
            offset = value.size();
        }
        require(offset == value.size(), "invalid integer or trailing bytes");
        if (!significant) return 0;
        const auto places = static_cast<std::int64_t>(significant)
                          - static_cast<std::int64_t>(fractional_digits);
        require(places >= static_cast<std::int64_t>(last_nonzero) - exponent,
                "expected an integral value");
        require(places <= 19 - exponent, "integer out of range");
        const auto size = static_cast<std::size_t>(places + exponent);
        if (significant < size) std::fill(prefix + 1 + significant, prefix + 1 + size, '0');
        return parse_integer({prefix + !negative, size + negative}, bits);
    }
    const char* begin = value.data();
    const char* end = begin + value.size();
    if (*begin == '+') {
        ++begin;
        require(begin != end && *begin != '-' && *begin != '+', "invalid integer sign");
    }
    require(begin != end && (*begin != '-' || begin + 1 != end), "expected an integer");
    std::int64_t parsed = 0;
    const auto result = std::from_chars(begin, end, parsed);
    require(result.ec != std::errc::result_out_of_range, "integer out of range");
    require(result.ec == std::errc{} && result.ptr == end, "invalid integer or trailing bytes");
    require(bits == 64 || (parsed >= std::numeric_limits<int>::min()
                          && parsed <= std::numeric_limits<int>::max()), "integer out of range");
    return parsed;
}

inline std::int64_t integer(const std::string& value, int bits = 32) {
    return parse_integer(value, bits);
}

inline double real(const std::string& value) {
    require(!value.empty(), "expected a finite decimal number");
    std::size_t offset = 0;
    if (value[offset] == '+' || value[offset] == '-') ++offset;
    bool digits = false;
    while (offset < value.size() && value[offset] >= '0' && value[offset] <= '9') {
        digits = true;
        ++offset;
    }
    if (offset < value.size() && value[offset] == '.') {
        ++offset;
        while (offset < value.size() && value[offset] >= '0' && value[offset] <= '9') {
            digits = true;
            ++offset;
        }
    }
    require(digits, "expected a finite decimal number");
    const auto mantissa_end = offset;
    if (offset < value.size() && (value[offset] == 'e' || value[offset] == 'E')) {
        ++offset;
        if (offset < value.size() && (value[offset] == '+' || value[offset] == '-')) ++offset;
        const auto exponent_begin = offset;
        while (offset < value.size() && value[offset] >= '0' && value[offset] <= '9') ++offset;
        require(offset != exponent_begin, "invalid numeric exponent");
    }
    require(offset == value.size(), "invalid number or trailing bytes");
    std::istringstream stream(value);
    stream.imbue(std::locale::classic());
    double parsed = 0;
    stream >> std::noskipws >> parsed;
    require(!stream.fail() && stream.eof() && std::isfinite(parsed), "number out of finite range");
    if (parsed == 0) {
        require(value.substr(0, mantissa_end).find_first_of("123456789") == std::string::npos,
                "number underflows to zero");
    }
    const auto canonical = number(parsed);
    try {
        std::size_t consumed = 0;
        const double roundtrip = std::stod(canonical, &consumed);
        require(consumed == canonical.size() && roundtrip == parsed,
                "number cannot be consumed by the strategy getter");
    } catch (const std::invalid_argument&) {
        throw Error{PF_SETTINGS_INVALID_ARGUMENT, "number cannot be consumed by the strategy getter"};
    } catch (const std::out_of_range&) {
        throw Error{PF_SETTINGS_INVALID_ARGUMENT, "number cannot be consumed by the strategy getter"};
    }
    return parsed;
}

struct Setting {
    std::string name;
    std::string type;
    std::string default_value;
    std::vector<std::string> options{};
    double minimum = std::numeric_limits<double>::quiet_NaN();
    double maximum = std::numeric_limits<double>::quiet_NaN();
    double step = std::numeric_limits<double>::quiet_NaN();
    int integer_bits = 32;
    bool supported = true;
    std::vector<std::string> option_values{};
    std::string kind{};
};

// A host may supply a paged table in place of the two owning vectors.
// Borrow one field at a time, valid until the next lookup. The two passes
// of a receipt must observe the same bytes.
class ChoiceTable {
public:
    using Lookup = std::string_view (*)(const void*, std::size_t);
    ChoiceTable(const void* source, std::size_t count, Lookup lookup)
        : source_(source), count_(count), lookup_(lookup) {}
    ChoiceTable(const std::vector<std::string>& rows)
        : ChoiceTable(&rows, rows.size(), [](const void* p, std::size_t i) -> std::string_view {
            return (*static_cast<const std::vector<std::string>*>(p))[i];
        }) {}
    std::size_t size() const { return count_; }
    std::string_view operator[](std::size_t i) const {
        require(i < count_, "invalid enum option");
        return lookup_(source_, i);
    }
    std::size_t find(std::string_view value) const {
        for (std::size_t i = 0; i < count_; ++i)
            if ((*this)[i] == value) return i;
        return count_;
    }
private:
    const void* source_;
    std::size_t count_;
    Lookup lookup_;
};

struct SettingChoices {
    ChoiceTable options;
    ChoiceTable option_values;
};

inline std::string validate(const Setting& setting, const std::string& value,
                            const SettingChoices& choices) {
    require(setting.supported, "input cannot be honoured by this compiled strategy", PF_SETTINGS_UNSUPPORTED);
    std::string canonical;
    double numeric = 0;
    bool is_numeric = false;
    if (setting.type == "bool") {
        require(value == "true" || value == "false" || value == "1" || value == "0", "invalid boolean");
        canonical = (value == "true" || value == "1") ? "true" : "false";
    } else if (setting.type == "int") {
        const auto parsed = integer(value, setting.integer_bits);
        canonical = number(parsed);
        numeric = static_cast<double>(parsed);
        is_numeric = true;
    } else if (setting.type == "float") {
        numeric = real(value);
        canonical = number(numeric);
        is_numeric = true;
    } else if (setting.type == "enum") {
        const auto found = choices.options.find(value);
        std::int64_t index = 0;
        try {
            index = found == choices.options.size() ? integer(value)
                : !choices.option_values.size() ? static_cast<std::int64_t>(found)
                : parse_integer(choices.option_values[found]);
        } catch (const Error&) {
            throw Error{PF_SETTINGS_INVALID_ARGUMENT, "invalid enum option"};
        }
        canonical = number(index);
        require(!choices.option_values.size()
            ? index >= 0 && static_cast<std::size_t>(index) < choices.options.size()
            : choices.option_values.find(canonical) != choices.option_values.size(), "invalid enum option");
        return canonical;
    } else {
        canonical = value;
    }
    if (is_numeric) {
        require(!std::isfinite(setting.minimum) || numeric >= setting.minimum, "value below minimum");
        require(!std::isfinite(setting.maximum) || numeric <= setting.maximum, "value above maximum");
    }
    if (choices.options.size()) {
        require(choices.options.find(canonical) != choices.options.size(), "invalid input option");
    }
    return canonical;
}

inline std::string validate(const Setting& setting, const std::string& value) {
    return validate(setting, value, {setting.options, setting.option_values});
}

template<class Write>
void visit_quoted(std::string_view value, Write&& write) {
    constexpr char hex[] = "0123456789abcdef";
    write("\"");
    std::size_t start = 0;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto byte = static_cast<unsigned char>(value[i]);
        if (byte >= 0x20 && byte != '"' && byte != '\\') continue;
        if (i != start) write(value.substr(start, i - start));
        if (byte < 0x20) {
            const char escape[]{'\\', 'u', '0', '0', hex[byte >> 4], hex[byte & 15]};
            write(std::string_view(escape, sizeof escape));
        } else {
            write("\\");
            write(value.substr(i, 1));
        }
        start = i + 1;
    }
    if (start < value.size()) write(value.substr(start));
    write("\"");
}

inline std::string quote(const std::string& value) {
    std::string result;
    visit_quoted(value, [&](std::string_view part) { result += part; });
    return result;
}

template<class Emit>
void visit_description(const Setting& setting, std::string_view effective,
                       const SettingChoices& choices, Emit&& emit,
                       std::size_t window = CacheDefaults::TextWindows::chunk_bytes) {
    require(window != 0, "empty output window");
    auto write = [&](std::string_view part) {
        while (!part.empty()) {
            auto chunk = part.substr(0, window);
            emit(chunk);
            part.remove_prefix(chunk.size());
        }
    };
    write("{\"name\":");
    visit_quoted(setting.name, write);
    write(",\"type\":");
    visit_quoted(setting.type, write);
    write(",\"kind\":");
    visit_quoted(setting.kind.empty() ? setting.type : setting.kind, write);
    write(",\"default\":");
    visit_quoted(setting.default_value, write);
    write(",\"effective_value\":");
    visit_quoted(effective, write);
    write(setting.supported ? ",\"supported\":true" : ",\"supported\":false");
    auto array = [&](const ChoiceTable& table) {
        write("[");
        for (std::size_t i = 0; i < table.size(); ++i) {
            if (i) write(",");
            visit_quoted(table[i], write);
        }
        write("]");
    };
    write(",\"options\":");
    array(choices.options);
    write(",\"option_values\":");
    array(choices.option_values);
    auto constraint = [&](std::string_view key, double value) {
        write(key);
        if (std::isfinite(value)) write(number(value));
        else write("null");
    };
    constraint(",\"min\":", setting.minimum);
    constraint(",\"max\":", setting.maximum);
    constraint(",\"step\":", setting.step);
    write("}");
}

inline std::string describe(const Setting& setting, const std::string& effective) {
    std::string result;
    visit_description(setting, effective, {setting.options, setting.option_values},
                      [&](std::string_view part) { result += part; });
    return result;
}

inline void describe_receipt(const Setting& setting, std::string_view effective,
                             const SettingChoices& choices, char* json, std::size_t capacity,
                             std::size_t* required,
                             std::size_t window = CacheDefaults::TextWindows::chunk_bytes) {
    require(required != nullptr, "required byte count pointer is null");
    std::size_t bytes = 1;
    visit_description(setting, effective, choices, [&](std::string_view part) {
        require(part.size() <= std::numeric_limits<std::size_t>::max() - bytes, "receipt too large");
        bytes += part.size();
    }, window);
    *required = bytes;
    if (!json || capacity < bytes) {
        if (json && capacity) json[0] = '\0';
        throw Error{PF_SETTINGS_BUFFER_TOO_SMALL, "receipt buffer too small"};
    }
    std::size_t pos = 0;
    visit_description(setting, effective, choices, [&](std::string_view part) {
        require(part.size() < bytes - pos, "setting changed during receipt");
        std::memcpy(json + pos, part.data(), part.size());
        pos += part.size();
    }, window);
    require(pos + 1 == bytes, "setting changed during receipt");
    json[pos] = '\0';
}

inline void receipt(const std::string& document, char* json, std::size_t capacity,
                    std::size_t* required) {
    require(required != nullptr, "required byte count pointer is null");
    *required = document.size() + 1;
    if (!json || capacity < *required) {
        if (json && capacity) json[0] = '\0';
        throw Error{PF_SETTINGS_BUFFER_TOO_SMALL, "receipt buffer too small"};
    }
    std::memcpy(json, document.c_str(), *required);
}

}
