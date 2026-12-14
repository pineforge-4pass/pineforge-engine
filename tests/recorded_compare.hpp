#pragma once

#include <charconv>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>

namespace pineforge::order_machine {

// Tests use one fraction of a quantity step or the money value of a tick
// when comparing results with recorded values.
inline constexpr double F = 1e-6;

inline constexpr double units_allowance(double step) noexcept {
    return F * step;
}

inline constexpr double money_allowance(double tick, double units, double point_value) noexcept {
    return F * tick * units * point_value;
}

// Keep the recorded decimal text: trailing zeros also count as printed places.
inline bool equal_as_printed(double played, std::string_view recorded) {
    const bool negative = recorded.find('-') == 0;
    if (negative || recorded.find('+') == 0) recorded.remove_prefix(1);
    const auto dot = recorded.find('.');
    const auto places = dot == recorded.npos ? 0 : recorded.size() - dot - 1;

    // Round half up on the shortest decimal, without scaling the binary value.
    // Fixed notation needs room for the leading zeros of a subnormal double.
    using Limits = std::numeric_limits<double>;
    char text[Limits::max_exponent10 + Limits::digits];
    const auto result = std::to_chars(text, text + sizeof text, std::abs(played),
                                      std::chars_format::fixed);
    if (result.ec != std::errc{} || !std::isfinite(played)) return false;
    std::string digits(text, result.ptr);
    const auto point = digits.find('.');
    const auto keep = (point == digits.npos ? digits.size() : point) + places;
    if (point != digits.npos) digits.erase(point, 1);
    const bool up = keep < digits.size() && digits[keep] >= '5';
    digits.resize(keep, '0');
    if (up) {
        auto i = keep;
        while (i && digits[i - 1] == '9') digits[--i] = '0';
        if (i) ++digits[i - 1];
        else digits.insert(0, 1, '1');
    }
    if (negative != (played < 0) && digits.find_first_not_of('0') != digits.npos) return false;
    if (places) digits.insert(digits.size() - places, 1, '.');
    return digits.compare(places ? recorded : recorded.substr(0, dot)) == 0;
}

} // namespace pineforge::order_machine
