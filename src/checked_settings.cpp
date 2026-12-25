#include <pineforge/checked_settings.hpp>

#include <iomanip>
#include <locale>
#include <sstream>

namespace pineforge::checked_settings {

void copy_error(char* error, std::size_t capacity, const char* message) noexcept {
    if (!error || capacity == 0) return;
    const auto count = std::min(capacity - 1, std::strlen(message));
    std::memcpy(error, message, count);
    error[count] = '\0';
}

std::string number(double value) {
    if (!std::isfinite(value)) return "na";
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
    return stream.str();
}

std::string number(bool value) { return value ? "true" : "false"; }

std::int64_t parse_integer(std::string_view value, int bits) {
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

std::int64_t integer(const std::string& value, int bits) {
    return parse_integer(value, bits);
}

double real(const std::string& value) {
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

std::string validate(const Setting& setting, const std::string& value,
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

std::string validate(const Setting& setting, const std::string& value) {
    return validate(setting, value, {setting.options, setting.option_values});
}

std::string quote(const std::string& value) {
    std::string result;
    visit_quoted(value, [&](std::string_view part) { result += part; });
    return result;
}

std::string describe(const Setting& setting, const std::string& effective) {
    std::string result;
    visit_description(setting, effective, {setting.options, setting.option_values},
                      [&](std::string_view part) { result += part; });
    return result;
}

void describe_receipt(const Setting& setting, std::string_view effective,
                      const SettingChoices& choices, char* json, std::size_t capacity,
                      std::size_t* required, std::size_t window) {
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

void receipt(const std::string& document, char* json, std::size_t capacity,
             std::size_t* required) {
    require(required != nullptr, "required byte count pointer is null");
    *required = document.size() + 1;
    if (!json || capacity < *required) {
        if (json && capacity) json[0] = '\0';
        throw Error{PF_SETTINGS_BUFFER_TOO_SMALL, "receipt buffer too small"};
    }
    std::memcpy(json, document.c_str(), *required);
}

} // namespace pineforge::checked_settings
