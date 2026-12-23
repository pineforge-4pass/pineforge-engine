#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/pineforge.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <exception>
#include <limits>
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

// The bodies stand in the library, so a strategy does not compile them again.
void copy_error(char* error, std::size_t capacity, const char* message) noexcept;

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

std::string number(double value);

template <typename Integer, std::enable_if_t<std::is_integral_v<Integer>
    && !std::is_same_v<Integer, bool>, int> = 0>
inline std::string number(Integer value) { return std::to_string(value); }
std::string number(bool value);

std::int64_t parse_integer(std::string_view value, int bits = 32);
std::int64_t integer(const std::string& value, int bits = 32);
double real(const std::string& value);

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

std::string validate(const Setting& setting, const std::string& value,
                     const SettingChoices& choices);
std::string validate(const Setting& setting, const std::string& value);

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

std::string quote(const std::string& value);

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

std::string describe(const Setting& setting, const std::string& effective);
void describe_receipt(const Setting& setting, std::string_view effective,
                      const SettingChoices& choices, char* json, std::size_t capacity,
                      std::size_t* required,
                      std::size_t window = CacheDefaults::TextWindows::chunk_bytes);
void receipt(const std::string& document, char* json, std::size_t capacity,
             std::size_t* required);

}
