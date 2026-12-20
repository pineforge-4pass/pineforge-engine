#pragma once

#include <pineforge/detail/ta_sample_storage.hpp>

namespace pineforge::detail {

// Every call takes a position, even when its value is missing. Retire the
// oldest first so a full window never grows to make room for a spare slot.
inline void append_window_sample(TaSamples& samples, double value, std::size_t limit) {
    if (!limit) return;
    if (samples.size() == limit) samples.pop_front();
    samples.push_back(value);
}

} // namespace pineforge::detail
