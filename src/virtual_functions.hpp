// SPDX-License-Identifier: Apache-2.0
// Has a program's class its own version of a virtual function, or does it run the one of its base?
#pragma once

#include <cstddef>
#include <cstring>

namespace pineforge::internal {

// The table of functions that an object's virtual calls go through. The first
// word of the object points to it, in the C++ ABI of GCC and Clang.
using FunctionTable = const unsigned char*;

inline FunctionTable functions_of(const void* object) noexcept {
    FunctionTable table = nullptr;
    std::memcpy(&table, object, sizeof table);
    return table;
}

// Would a virtual call of this function run the same version through both tables?
// It does if both hold the same address for it. A pointer to a virtual
// member function gives the offset of that entry and is marked by a low bit,
// in its first word or, on ARM, in its second. Any doubt answers no.
template <class Function>
bool same_version(FunctionTable own, FunctionTable base, Function function) noexcept {
    struct Place { std::ptrdiff_t entry, adjust; };
    if constexpr (sizeof(Place) == sizeof(Function)) {
        Place place;
        std::memcpy(&place, &function, sizeof place);
        if (!base || ((place.entry | place.adjust) & 1) == 0) return false;
        const auto at = place.entry & ~std::ptrdiff_t{1};
        return std::memcmp(own + at, base + at, sizeof(void (*)())) == 0;
    }
    return false;
}

} // namespace pineforge::internal
