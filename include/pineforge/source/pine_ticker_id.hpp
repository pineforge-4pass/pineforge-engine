#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>

// Ticker IDs. The engine, its runners and every generated program take an ID
// apart and put one together here, so the same text has the same prefix and
// the same ticker wherever it comes from.
//
// An ID is a symbol: EXCHANGE:TICKER, or a ticker alone. An ID with data
// settings is "=" and a JSON object that holds the symbol as its member
// "symbol": ={"session":"extended","symbol":"EXCHANGE:TICKER"}. That member can
// be such an object itself, where one setting stands around another.
namespace pineforge::source {

namespace ticker_id_detail {

inline void append_utf8(std::string& text, std::uint32_t point) {
    const auto byte = [&text](std::uint32_t value) { text += static_cast<char>(value); };
    if (point < 0x80) return byte(point);
    if (point < 0x800) {
        byte(0xC0 | point >> 6);
    } else {
        if (point < 0x10000) {
            byte(0xE0 | point >> 12);
        } else {
            byte(0xF0 | point >> 18);
            byte(0x80 | (point >> 12 & 0x3F));
        }
        byte(0x80 | (point >> 6 & 0x3F));
    }
    byte(0x80 | (point & 0x3F));
}

// Reads the JSON text whose opening mark stands at `at`, and moves `at` behind
// its closing mark. False when the text has no end or holds an escape that
// JSON does not have.
inline bool read_text(std::string_view id, std::size_t& at, std::string& text) {
    constexpr std::string_view written = "\"\\/bfnrt";
    constexpr std::string_view meant = "\"\\/\b\f\n\r\t";
    // The four hexadecimal digits of a \u escape: one UTF-16 unit.
    const auto read_unit = [&](std::uint32_t& unit) {
        if (id.size() - at < 4) return false;
        const char* const digits = id.data() + at;
        at += 4;
        const auto read = std::from_chars(digits, digits + 4, unit, 16);
        return read.ec == std::errc{} && read.ptr == digits + 4;
    };
    text.clear();
    for (++at; at < id.size();) {
        const char next = id[at++];
        if (next == '"') return true;
        if (next != '\\') {
            text += next;
            continue;
        }
        if (at == id.size()) return false;
        const char escape = id[at++];
        const std::size_t known = written.find(escape);
        if (known != std::string_view::npos) {
            text += meant[known];
            continue;
        }
        std::uint32_t point = 0;
        if (escape != 'u' || !read_unit(point)) return false;
        if (point >= 0xD800 && point <= 0xDFFF) {
            // A character above U+FFFF is written as two units.
            std::uint32_t second = 0;
            if (point >= 0xDC00 || id.substr(at, 2) != "\\u") return false;
            at += 2;
            if (!read_unit(second) || second < 0xDC00 || second > 0xDFFF) return false;
            point = 0x10000 + ((point - 0xD800) << 10) + (second - 0xDC00);
        }
        append_utf8(text, point);
    }
    return false;
}

}  // namespace ticker_id_detail

// The symbol an ID names: the one its data settings hold, else the whole text.
// Settings that cannot be read hold none.
inline std::string ticker_id_symbol(const std::string& id) {
    if (id.compare(0, 2, "={") != 0) return id;
    constexpr const char* blanks = " \t\r\n";
    std::string text;
    for (std::size_t at = id.find('"'); at != std::string::npos; at = id.find('"', at)) {
        if (!ticker_id_detail::read_text(id, at, text)) break;
        // The name of a member stands in front of a colon.
        at = id.find_first_not_of(blanks, at);
        if (at == std::string::npos || id[at] != ':' || text != "symbol") continue;
        at = id.find_first_not_of(blanks, at + 1);
        if (at == std::string::npos || id[at] != '"') continue;
        if (!ticker_id_detail::read_text(id, at, text)) break;
        return text;
    }
    return id;
}

// The exchange of the symbol an ID names: what stands before its first colon.
// A symbol without a colon, or with no ticker after it, has none.
inline std::string ticker_id_prefix(const std::string& id) {
    const std::string symbol = ticker_id_symbol(id);
    const std::size_t colon = symbol.find(':');
    return colon == std::string::npos || colon + 1 == symbol.size()
        ? std::string() : symbol.substr(0, colon);
}

// The ticker of the symbol an ID names: what stands behind its first colon, or
// the whole symbol without one.
inline std::string ticker_id_ticker(const std::string& id) {
    const std::string symbol = ticker_id_symbol(id);
    const std::size_t colon = symbol.find(':');
    return colon == std::string::npos ? symbol : symbol.substr(colon + 1);
}

// The symbol of an exchange and a ticker. Without an exchange it is the ticker.
inline std::string make_ticker_id(const std::string& prefix, const std::string& ticker) {
    return prefix.empty() ? ticker : prefix + ":" + ticker;
}

}  // namespace pineforge::source
