#pragma once

#include <array>
#include <cwchar>
#include <locale>
#include <regex>
#include <string_view>

namespace pineforge::detail {

// Decode at most one scalar at a time. The standard char16_t facet converts
// UTF-8 to UTF-16 independently of the process locale. Keep the source slice
// for a single unit; a pair needs two separate byte strings.
struct SplitScalar {
    std::size_t bytes;
    std::array<char16_t, 2> units{};
    std::size_t size() const { return units[1] ? 2 : 1; }
};

template <class Text>
SplitScalar split_scalar(const Text& source, typename Text::size_type start) {
    using Codec = std::codecvt<char16_t, char, std::mbstate_t>;
    const auto& codec = std::use_facet<Codec>(std::locale::classic());
    char bytes[4];
    for (std::size_t n = 0; n < sizeof bytes && n < source.size() - start; ++n) {
        bytes[n] = source[start + n];
        std::mbstate_t state{};
        const char* next;
        char16_t decoded[2];
        char16_t* last;
        const auto status = codec.in(state, bytes, bytes + n + 1, next,
                                     decoded, decoded + 2, last);
        if (status == Codec::partial) continue;
        if (status != Codec::ok || next == bytes) break;
        SplitScalar scalar{static_cast<std::size_t>(next - bytes)};
        if (last == decoded + 2) scalar.units = {decoded[0], decoded[1]};
        return scalar;
    }
    return {0};
}

// Splitting into units needs a complete text value. Check the entire
// source before publishing a part, including for the lazy range.
template <class Text>
bool has_split_units(const Text& source) {
    typename Text::size_type start = 0;
    while (start < source.size()) {
        const auto scalar = split_scalar(source, start);
        if (!scalar.bytes) return false;
        start += scalar.bytes;
    }
    return !source.empty();
}

// An isolated surrogate cannot be a UTF-8 scalar. Preserve the exact unit
// in WTF-8; all other pieces remain slices in the original representation.
template <class Text>
Text split_part(const Text& source, typename Text::size_type start,
                const SplitScalar& scalar, std::size_t index) {
    const auto unit = scalar.units[index];
    if (!unit) return source.substr(start, scalar.bytes);
    const char bytes[] = {static_cast<char>(0xe0 | (unit >> 12)),
                          static_cast<char>(0x80 | ((unit >> 6) & 0x3f)),
                          static_cast<char>(0x80 | (unit & 0x3f))};
    auto result = source.substr(start, 0);
    result.clear();
    result += std::string_view(bytes, sizeof bytes);
    return result;
}

enum class RegexOutcome { invalid_pattern, resource_limit };

inline RegexOutcome classify_regex_error(std::regex_constants::error_type code) noexcept {
    switch (code) {
    case std::regex_constants::error_space:
    case std::regex_constants::error_complexity:
    case std::regex_constants::error_stack:
        return RegexOutcome::resource_limit;
    default:
        return RegexOutcome::invalid_pattern;
    }
}

} // namespace pineforge::detail
