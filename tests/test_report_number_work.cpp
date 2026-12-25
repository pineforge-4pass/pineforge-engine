// SPDX-License-Identifier: Apache-2.0
// The report writes a number that takes no exponent without asking the library
// to search for its digits, and its text is the one the library finds.
#include <pineforge/report_sink_writer.hpp>

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#include <iostream>
#include <string>

namespace {

using Search = std::to_chars_result (*)(char*, char*, double, std::chars_format);

std::size_t searches = 0;

Search library() {
    static const auto search =
        reinterpret_cast<Search>(dlsym(RTLD_NEXT, "_ZSt8to_charsPcS_dSt12chars_format"));
    return search;
}

} // namespace

// Count the searches for the shortest digits of a double.
namespace std {
to_chars_result to_chars(char* first, char* last, double value, chars_format format) noexcept {
    ++searches;
    return library()(first, last, value, format);
}
} // namespace std

namespace {

// The library's digits, with the point put where it belongs.
std::string expected(double value) {
    char text[64];
    const char* const end =
        library()(text, text + sizeof(text), value, std::chars_format::scientific).ptr;
    std::string digits;
    const char* at = text;
    for (; *at != 'e'; ++at)
        if (*at != '-' && *at != '.') digits += *at;
    const int exponent = std::atoi(std::string(at + 1, end).c_str());
    const std::string sign = std::signbit(value) ? "-" : "";
    if (exponent < 0) return sign + "0." + std::string(-exponent - 1, '0') + digits;
    const auto whole = static_cast<std::size_t>(exponent) + 1;
    if (digits.size() <= whole) digits.resize(whole + 1, '0');
    return sign + digits.substr(0, whole) + '.' + digits.substr(whole);
}

std::uint64_t next(std::uint64_t& state) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

double power_of_ten(std::uint64_t exponent) {
    double power = 1.0;
    while (exponent--) power *= 10.0;
    return power;
}

} // namespace

int main() {
    using pineforge::report_sink::f64;
    // A number with an exponent still needs the search, so it is counted.
    if (f64(0.00001) != "1e-05" || searches != 1) {
        std::cerr << "NOT COMPARED: " << searches << " searches for 0.00001\n";
        return 1;
    }
    searches = 0;
    std::uint64_t state = 88172645463325252ull;
    constexpr int count = 1000000;
    int wrong = 0;
    for (int i = 0; i < count;) {
        const auto kind = next(state) % 4;
        double value;
        if (kind < 2) {
            // Any double, or one of few binary digits: a power of two, or a
            // number that lies in the middle of two short texts.
            const auto cut = kind ? next(state) % 53 : 0;
            const std::uint64_t digits = (next(state) >> 11 | std::uint64_t{1} << 52) >> cut << cut;
            value = std::ldexp(static_cast<double>(digits), static_cast<int>(next(state) % 68) - 66);
        } else {
            // A price or a sum of up to fifteen digits, or what is left of one
            // after a few additions.
            const auto digits = static_cast<double>(next(state) % 1000000000000000);
            const double cut = power_of_ten(next(state) % 15), unit = power_of_ten(next(state) % 15);
            value = std::floor(digits / cut) / unit;
            for (auto steps = kind == 3 ? next(state) % 4 : 0; steps; --steps)
                value = std::nextafter(value, HUGE_VAL);
        }
        if (value != 0.0 && !(value >= 1e-4 && value < 1e16)) continue;
        if (next(state) % 2) value = -value;
        ++i;
        if (f64(value) != expected(value) && ++wrong <= 5)
            std::cerr << "FAIL: " << f64(value) << " for " << expected(value) << '\n';
    }
    if (searches) {
        std::cerr << "FAIL: " << searches << " searches for " << count
                  << " numbers without an exponent\n";
        return 1;
    }
    return wrong != 0;
}
