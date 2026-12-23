// Once room for a row has been made, the next one is asked for nothing until the tail is
// full: in a run that keeps an account of its memory, and in one that keeps none.
#include <pineforge/detail/native_rows.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace {
using pineforge::detail::NativeRowPrefix;
using pineforge::detail::StoreMemory;

int failures = 0;

void rows(const char* run) {
    constexpr std::size_t bytes = 1u << 20;
    NativeRowPrefix prefix;
    prefix.configure({}, {});
    std::vector<std::uint64_t> tail;
    for (std::size_t row = 0; row < 1000; ++row) {
        const bool full = tail.size() == tail.capacity();
        if (prefix.fits(tail, bytes) == full) {
            ++failures;
            std::printf("FAIL: %s, row %zu: %s\n", run, row,
                        full ? "a full tail takes one more" : "a tail with room is asked for more");
        }
        prefix.prepare(tail, bytes);
        tail.push_back(row);
    }
}
} // namespace

int main() {
    rows("a run without an account");
    StoreMemory::current() = std::make_shared<StoreMemory>();
    rows("a run with an account");
    StoreMemory::current().reset();
    if (!failures) std::puts("PASS");
    return failures != 0;
}
