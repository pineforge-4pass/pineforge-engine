#pragma once

#include <pineforge/array.hpp>
#include <pineforge/order_action.hpp>

#include <cstddef>
#include <string>

namespace pineforge::source {

inline double tv_money_round(double value) {
    return order_action::money_round(value);
}

inline const std::string& pine_enum_str_at(const std::string* table, std::size_t n,
                                           int idx) {
    namespace array = ::pineforge::detail::script_array;
    // A table without storage has no readable elements, as in ScriptArray::size().
    // Enum ordinals are absolute indices, as in ScriptArray::get_raw().
    const auto size = table ? n : 0;
    const auto index = array::index_integer(idx, size, "get");
    return table[array::checked(index, size, "get", false)];
}

} // namespace pineforge::source
