// A second row of a test over a store. With `--plain` the store keeps its
// objects in plain memory while they fit; the test has to see the same as before.
#pragma once

#include <pineforge/detail/o1_store.hpp>

#include <cstdint>
#include <cstring>

namespace plain_row {

inline bool on = false;

// False: the test doesn't know this argument.
inline bool read(int argc, char** argv) {
    on = argc == 2 && std::strcmp(argv[1], "--plain") == 0;
    return argc == 1 || on;
}

inline pineforge::detail::o1::Shape in_row(pineforge::detail::o1::Shape shape) {
    if (on) shape.plain_bytes = std::uint64_t{256} << 20;
    return shape;
}

} // namespace plain_row
