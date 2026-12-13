#pragma once

#include <pineforge/order_action.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace order_words {
using pineforge::QuantityIntent;
using pineforge::order_machine::Machine;
using pineforge::order_machine::Price;
using pineforge::order_machine::Side;
using pineforge::order_machine::Steps;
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

inline QuantityIntent wish(const std::string& text, double step) {
    if (text == "all") return QuantityIntent::all();
    if (text == "half") return QuantityIntent::fraction(1, 2);
    if (text == "quarter") return QuantityIntent::fraction(1, 4);
    const auto units = number<double>(text);
    return units > 0 && pineforge::order_action::asked_step_count(units, step) == 0
        ? QuantityIntent::all() : QuantityIntent::units(units);
}

inline std::string close_key(std::size_t index) {
    return "Close entry(s) order strategy.close_" + std::to_string(index);
}

inline std::string close_key(const std::string& line) {
    if (line == "all") return "Close position order";
    if (line.compare(0, 4, "line") != 0) invalid("close line", line);
    const auto n = number<int>(line.substr(4));
    if (!n) invalid("line starting at one", line);
    return close_key(n - 1);
}

inline std::string kind(Price::Kind price) {
    if (price == Price::Market) return "mkt";
    if (price == Price::Limit) return "lim";
    if (price == Price::StopLimit) return "sl";
    return "stp"; // includes a trail
}

inline std::string amount(Steps steps, std::size_t places) {
    auto digits = std::to_string(steps);
    const auto start = steps < 0 ? 1U : 0U;
    while (digits.size() < start + places + 1) digits.insert(start, 1, '0');
    digits.insert(digits.size() - places, 1, '.');
    while (digits.back() == '0') digits.pop_back();
    if (digits.back() == '.') digits.pop_back();
    return digits;
}

// Leave just the order in which these ids first had lots.
inline void remember(Machine& machine, const std::string& id, double step) {
    for (auto side : {Side::Buy, Side::Sell}) {
        machine.start();
        machine.order({id, id, 2, 0}, side, step);
        machine.jump(1);
    }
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
