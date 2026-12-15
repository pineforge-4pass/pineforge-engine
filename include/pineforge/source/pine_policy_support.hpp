#pragma once

#include <pineforge/array.hpp>
#include <pineforge/order_action.hpp>

#include <cmath>
#include <cstddef>
#include <string>

namespace pineforge::source {

inline double tv_money_round(double value) {
    return order_action::money_round(value);
}

inline double tv_money_floor_lot(double qty, double step) {
    if (!(step > 0.0) || !std::isfinite(qty) || qty <= 0.0) return qty;
    double floored = std::floor(qty / step) * step;
    if (step == 0.01) {
        const double cent_candidate = std::floor(qty * 100.0) * step;
        if (cent_candidate > floored && cent_candidate <= qty)
            floored = cent_candidate;
    }
    return floored < qty ? floored : qty;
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
