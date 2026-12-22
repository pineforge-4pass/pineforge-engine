#pragma once

#include <cstddef>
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

} // namespace pineforge::detail
