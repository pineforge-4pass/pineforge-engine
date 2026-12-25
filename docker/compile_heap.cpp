// SPDX-License-Identifier: Apache-2.0
// docker/entrypoint.sh puts this library in front of the C++ compiler's programs (LD_PRELOAD) in a container that is
// too small for them. The system can't take back memory that lies in no file, so there it would end the compiler. With
// this each program holds its own memory to a limit, and when that is used up, what lies there goes into files
// (heap_files.hpp). Every block keeps its address and its bytes, so the compiler writes the same library, only more
// slowly. When nothing more can go into files, as on a full disk, a program goes on as it does without this.
//
// The compiler's programs, and the libraries that they load, take memory by no other names than those at the end of
// this file: GCC 14.2 with binutils 2.44, read with `nm -D --undefined-only`. They ask sbrk() only where the heap ends.
// A child that comes from fork() shares the pages in files until it starts another program. Here only collect2 makes
// one, for the linker, which it starts at once, and collect2 itself is too small to have such pages.
//
// PINEFORGE_COMPILE_HEAP_BYTES  the limit for each program, in bytes. Without it nothing here does anything.
// PINEFORGE_COMPILE_HEAP_ASK    a number of bytes. The program does nothing but answer: it writes "files" if files
//                               here lie on a disk that has so much room, and ends.
// PINEFORGE_COMPILE_HEAP_LOG    a file that gets a line from each program: how much of its memory went into files.
#include <pineforge/detail/heap_files.hpp>
#include <pineforge/detail/scratch_directory.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__GLIBC__) // no other C library has its malloc under a second name
#include <fcntl.h>
#include <malloc.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#define PF_IN_FRONT extern "C" __attribute__((visibility("default")))

// The C library's own malloc, calloc and realloc under their other names.
extern "C" {
void* __libc_malloc(std::size_t);
void* __libc_calloc(std::size_t, std::size_t);
void* __libc_realloc(void*, std::size_t);
}

namespace {
using pineforge::detail::HeapFiles;

rlim_t former = 0;    // the limit that this program had before
bool held = false;    // it holds itself to one of its own
bool at_work = false; // the heap files are asked at this moment, and they ask for memory themselves

struct rlimit limit_now() noexcept {
    struct rlimit limit{RLIM_INFINITY, RLIM_INFINITY};
    ::getrlimit(RLIMIT_DATA, &limit);
    return limit;
}

// Whether files lie on a disk here that has so much room. As for the heap files, the first folder that isn't memory
// counts.
bool has_room(std::uint64_t bytes) noexcept {
    const char* const asked = std::getenv("TMPDIR");
    for (const char* const folder : {asked && *asked ? asked : "/tmp", "/tmp", "/var/tmp"}) {
        std::uint64_t type = 0;
        struct statvfs place{};
        if (pineforge::detail::scratch_directory_filesystem_type(folder, type) != 0
            || pineforge::detail::scratch_filesystem_is_memory(type) || ::statvfs(folder, &place) != 0) continue;
        return static_cast<std::uint64_t>(place.f_bavail) * place.f_frsize >= bytes && HeapFiles::possible("");
    }
    return false;
}

__attribute__((constructor)) void begin() noexcept {
    if (const char* const room = std::getenv("PINEFORGE_COMPILE_HEAP_ASK")) {
        const bool yes = has_room(std::strtoull(room, nullptr, 10));
        ::_exit(yes && ::dprintf(STDOUT_FILENO, "files\n") > 0 ? 0 : 1);
    }
    const char* const asked = std::getenv("PINEFORGE_COMPILE_HEAP_BYTES");
    const rlim_t bytes = asked ? std::strtoull(asked, nullptr, 10) : 0;
    auto limit = limit_now();
    if (!bytes || limit.rlim_cur < bytes || limit.rlim_max < bytes) return;
    // The programs of the compiler start one another, and each hands this limit on.
    former = limit.rlim_cur == bytes ? limit.rlim_max : limit.rlim_cur;
    // As in every program that holds itself to such a limit: one heap, and pages of its own for a large block.
    ::mallopt(M_ARENA_MAX, 1);
    ::mallopt(M_MMAP_THRESHOLD, 128 * 1024);
    ::mallopt(M_TRIM_THRESHOLD, 128 * 1024);
    // This one is for the files of the run, not for the compiler's.
    ::unsetenv("PINEFORGE_WORK_FILE_LIMIT_BYTES");
    limit.rlim_cur = bytes;
    held = ::setrlimit(RLIMIT_DATA, &limit) == 0;
}

void tell(bool gave_up) noexcept {
    const char* const log = std::getenv("PINEFORGE_COMPILE_HEAP_LOG");
    const int file = log ? ::open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644) : -1;
    if (file < 0) return;
    const auto moved = HeapFiles::moved();
    ::dprintf(file, "{\"program\":\"%s\",\"moved_bytes\":%llu,\"moves\":%llu,\"gave_up\":%s}\n",
              program_invocation_short_name, static_cast<unsigned long long>(moved.bytes),
              static_cast<unsigned long long>(moved.times), gave_up ? "true" : "false");
    ::close(file);
}

__attribute__((destructor)) void end() noexcept {
    if (held) tell(false);
}

// Nothing more can go into files. The program says so at once, for the system can end it from now on.
bool give_up() noexcept {
    auto limit = limit_now();
    limit.rlim_cur = std::min(former, limit.rlim_max);
    held = false;
    tell(true);
    return ::setrlimit(RLIMIT_DATA, &limit) == 0;
}

// malloc has refused so many bytes under the limit.
void* more(std::size_t bytes) noexcept {
    if (!held || at_work) return nullptr;
    at_work = true;
    void* const block = HeapFiles::take(bytes);
    at_work = false;
    return block || !give_up() ? block : __libc_malloc(bytes);
}

// The compiler takes most of its memory straight from the system, in pieces of a few MiB.
void* pages(void* at, std::size_t bytes, int may, int flags, int file, off_t place) noexcept {
    const auto ask = [&] {
        return reinterpret_cast<void*>(::syscall(SYS_mmap, at, bytes, static_cast<long>(may),
                                                 static_cast<long>(flags), static_cast<long>(file), place));
    };
    void* block = ask();
    if (block == MAP_FAILED && errno == ENOMEM && held && !at_work) {
        at_work = true;
        if (HeapFiles::make_room()) block = ask();
        if (block == MAP_FAILED) {
            // Larger than all the room. It has room for the moment in which its pages go into files.
            const auto limit = limit_now();
            auto raised = limit;
            raised.rlim_cur = std::min<rlim_t>(limit.rlim_cur + bytes, limit.rlim_max);
            if (::setrlimit(RLIMIT_DATA, &raised) == 0) block = ask();
            if (block != MAP_FAILED) HeapFiles::make_room();
            ::setrlimit(RLIMIT_DATA, &limit);
        }
        at_work = false;
        if (block == MAP_FAILED && give_up()) block = ask();
    }
    return block;
}
} // namespace

// Each asks the C library first, and only what that refuses under the limit goes on to the heap files. What they give
// is a block of malloc, too, so free() stays the C library's own.
PF_IN_FRONT void* malloc(std::size_t bytes) noexcept {
    void* const block = __libc_malloc(bytes);
    return block ? block : more(bytes);
}

PF_IN_FRONT void* calloc(std::size_t count, std::size_t size) noexcept {
    void* block = __libc_calloc(count, size);
    std::size_t bytes = 0;
    if (block || __builtin_mul_overflow(count, size, &bytes)) return block;
    block = more(bytes);
    if (block) std::memset(block, 0, bytes);
    return block;
}

PF_IN_FRONT void* realloc(void* old, std::size_t bytes) noexcept {
    void* block = __libc_realloc(old, bytes);
    if (block || !bytes) return block;
    block = more(bytes);
    if (block && old) {
        std::memcpy(block, old, std::min(bytes, ::malloc_usable_size(old)));
        std::free(old);
    }
    return block;
}

PF_IN_FRONT void* mmap(void* at, std::size_t bytes, int may, int flags, int file, off_t place) noexcept {
    return pages(at, bytes, may, flags, file, place);
}
PF_IN_FRONT void* mmap64(void* at, std::size_t bytes, int may, int flags, int file, off64_t place) noexcept {
    return pages(at, bytes, may, flags, file, place);
}
#endif
