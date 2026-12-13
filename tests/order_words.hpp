#pragma once

#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace order_words {
using pineforge::order_machine::Side;
using Words = std::vector<std::string>;

[[noreturn]] inline void invalid(const std::string& field, const std::string& value) {
    throw std::invalid_argument("expected " + field + ", got '" + value + "'");
}

inline Words split(const std::string& text, char delimiter) {
    Words result;
    std::size_t begin = 0;
    for (;;) {
        const auto end = text.find(delimiter, begin);
        result.push_back(text.substr(begin, end - begin));
        if (end == std::string::npos) return result;
        begin = end + 1;
    }
}

inline Words words(const std::string& text) {
    return text == "-" ? Words{} : split(text, ' ');
}

inline std::string join(const Words& parts, const std::string& separator = " ") {
    if (parts.empty()) return "-";
    std::string result = parts.front();
    for (std::size_t i = 1; i < parts.size(); ++i) result += separator + parts[i];
    return result;
}

template<class T>
T number(const std::string& text) {
    T value{};
    const auto end = text.data() + text.size();
    const auto read = std::from_chars(text.data(), end, value);
    if (read.ec != std::errc{} || read.ptr != end || !(value >= 0) || !std::isfinite(value))
        invalid("nonnegative number", text);
    return value;
}

inline Side side_of(const std::string& word) {
    if (word == "buy") return Side::Buy;
    if (word == "sell") return Side::Sell;
    invalid("buy or sell", word);
}

// In one slot the youngest id comes first, but lots of one id keep their order.
inline std::size_t lot_rank(const std::string& id, const Words& seen) {
    std::uint32_t hash = 0;
    for (unsigned char c : id) hash = 31U * hash + c;
    const auto slot = (hash ^ (hash >> 16)) & (seen.size() <= 12 ? 15U : 31U);
    const auto younger = std::find(seen.rbegin(), seen.rend(), id) - seen.rbegin();
    return slot * seen.size() + younger;
}

} // namespace order_words
