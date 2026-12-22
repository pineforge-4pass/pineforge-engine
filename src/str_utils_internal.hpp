#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <regex>

namespace pineforge::detail {

// One UTF-16 unit of a UTF-8 text.
struct TextUnit {
    std::array<char, 4> bytes{};  // what the unit's part holds
    std::size_t size = 0;
    std::uint64_t next = 0;       // the byte where the following unit begins
    bool half = false;            // half of a character above U+FFFF
};

// The unit that begins at byte `at`; at the end of the text it is empty. A
// character above U+FFFF is two units: the first begins where the character
// does, the second two bytes later, and each holds its surrogate as a
// three-byte sequence of its own. A character that was cut short is one unit,
// which ends where the next character begins. `read(offset, destination,
// count)` copies up to `count` bytes of the text and returns how many.
template <class Read>
TextUnit text_unit(std::uint64_t at, Read&& read) {
    TextUnit unit;
    // Reads the character that begins at `from` into unit.bytes and returns its
    // width: the lead byte and the continuation bytes the lead announces, as
    // far as the text has them.
    const auto character = [&](std::uint64_t from) -> std::size_t {
        const std::size_t got = read(from, unit.bytes.data(), unit.bytes.size());
        if (got == 0) return 0;
        const auto lead = static_cast<unsigned char>(unit.bytes[0]);
        const std::size_t announced = lead >= 0xF8 ? 1 : lead >= 0xF0 ? 4
            : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        std::size_t width = 1;
        while (width < announced && width < got
               && (static_cast<unsigned char>(unit.bytes[width]) & 0xC0) == 0x80) ++width;
        return width;
    };
    // Two bytes into a whole four-byte character is its second half.
    const bool second = at >= 2 && character(at - 2) == 4;
    unit.size = second ? 4 : character(at);
    unit.next = at + unit.size;
    if (unit.size < 4) return unit;
    const auto byte = [&](std::size_t i) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(unit.bytes[i]));
    };
    const std::uint32_t above = ((byte(0) & 0x07) << 18 | (byte(1) & 0x3F) << 12
                                 | (byte(2) & 0x3F) << 6 | (byte(3) & 0x3F)) - 0x10000;
    const std::uint32_t half = second ? 0xDC00 + (above & 0x3FF) : 0xD800 + (above >> 10);
    unit.bytes = {static_cast<char>(0xE0 | half >> 12),
                  static_cast<char>(0x80 | (half >> 6 & 0x3F)),
                  static_cast<char>(0x80 | (half & 0x3F))};
    unit.size = 3;
    unit.next = at + 2;
    unit.half = true;
    return unit;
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
