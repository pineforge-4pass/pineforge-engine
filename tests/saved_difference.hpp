#pragma once
// Where two objects save other bytes, for the text of a failure: " 3 7: ..." is the
// seventh member in the line of the class of the third one. In a list "[2]" is the
// third row. Empty when both save the same.
#include <pineforge/save/value.hpp>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace saved_test {

template<class T>
std::string difference(const T& one, const T& other);

template<class T> struct IsList : std::false_type {};
template<class T, class A> struct IsList<std::vector<T, A>> : std::true_type {};
template<class T> struct IsOwner : std::false_type {};
template<class T, class D> struct IsOwner<std::unique_ptr<T, D>> : std::bool_constant<pineforge::save::has_line<T>> {};

// The bytes around the first one that differs.
inline std::string around(const std::string& bytes, std::size_t at) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string text;
    const std::size_t from = at - std::min<std::size_t>(at, 16);
    for (std::size_t i = from; i < std::min(bytes.size(), at + 24); ++i) {
        if (i == at) text += '>';
        text += digits[static_cast<unsigned char>(bytes[i]) >> 4];
        text += digits[static_cast<unsigned char>(bytes[i]) & 15];
    }
    return text + " at " + std::to_string(at) + " of " + std::to_string(bytes.size()) + " bytes";
}
template<class Members, std::size_t... I>
std::string in_members(const Members& one, const Members& other, std::index_sequence<I...>) {
    std::string found;
    const auto look = [&found](std::size_t place, const auto& a, const auto& b) {
        if (!found.empty()) return;
        const auto within = difference(a, b);
        if (!within.empty()) found = " " + std::to_string(place) + within;
    };
    (look(I + 1, std::get<I>(one), std::get<I>(other)), ...);
    return found;
}
template<class T>
std::string difference(const T& one, const T& other) {
    std::string bytes[2];
    try {
        const T* objects[] = {&one, &other};
        for (int i = 0; i < 2; ++i) {
            pineforge::save::Writer out;
            pineforge::save::write(out, *objects[i]);
            bytes[i] = out.take();
        }
    } catch (const pineforge::save::Refused&) {
        return {}; // it can only be written with what stands around it
    }
    if (bytes[0] == bytes[1]) return {};
    std::string found;
    if constexpr (IsList<T>::value) {
        for (std::size_t i = 0; i < std::min(one.size(), other.size()) && found.empty(); ++i) {
            const typename T::value_type a = one[i], b = other[i];
            const auto within = difference(a, b);
            if (!within.empty()) found = "[" + std::to_string(i) + "]" + within;
        }
    } else if constexpr (IsOwner<T>::value) {
        if (one && other) found = " *" + difference(*one, *other);
        if (found == " *") found.clear();
    } else if constexpr (pineforge::save::has_line<T> && !pineforge::save::has_line_inside<T>) {
        const auto a = pineforge::save::tie_members(one), b = pineforge::save::tie_members(other);
        found = in_members(a, b, std::make_index_sequence<std::tuple_size_v<decltype(a)>>{});
    }
    if (!found.empty()) return found;
    const auto shorter = std::min(bytes[0].size(), bytes[1].size());
    std::size_t at = 0;
    while (at < shorter && bytes[0][at] == bytes[1][at]) ++at;
    return ": " + around(bytes[0], at) + " | " + around(bytes[1], at);
}

} // namespace saved_test
