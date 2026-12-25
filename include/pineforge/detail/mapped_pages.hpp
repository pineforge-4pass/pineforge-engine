#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/mman.h>

namespace pineforge::detail {

// Gives back the pages of a file that is mapped shared, once a reader or a
// writer is done with them. The addresses stay valid and the file keeps every
// byte. False, with errno, when the system refuses.
//
// On ARM the engine doesn't hand memory back to the system during a run. Some
// Linux kernels handle that wrongly.
inline bool give_back_pages(void* start, std::size_t bytes) noexcept {
#if defined(__linux__) && defined(__aarch64__)
    (void)start;
    (void)bytes;
    return true;
#else
    return ::madvise(start, bytes, MADV_DONTNEED) == 0;
#endif
}

// Asks the system to put large pages under the whole 2 MiB pieces of this
// memory: the first use of each then costs one page fault and not 512. The rest
// of the memory stays as it is, so nothing outside it is ever taken. It is a
// wish, and a system that has none to give goes on as before.
inline void prefer_large_pages(void* start, std::size_t bytes) noexcept {
#if defined(__linux__) && defined(__x86_64__) && defined(MADV_HUGEPAGE)
    constexpr std::uintptr_t page = std::uintptr_t{1} << 21;
    const auto from = reinterpret_cast<std::uintptr_t>(start);
    const auto first = (from + page - 1) & ~(page - 1), end = (from + bytes) & ~(page - 1);
    if (first < end) (void)::madvise(reinterpret_cast<void*>(first), end - first, MADV_HUGEPAGE);
#else
    (void)start;
    (void)bytes;
#endif
}

} // namespace pineforge::detail
