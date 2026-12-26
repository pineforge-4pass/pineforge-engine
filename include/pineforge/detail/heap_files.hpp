#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <string>

// A sanitizer watches every block with an operator new of its own, so there the engine brings none.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || !defined(__linux__)
#define PINEFORGE_HEAP_FILES_NEW 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define PINEFORGE_HEAP_FILES_NEW 0
#else
#define PINEFORGE_HEAP_FILES_NEW 1
#endif
#else
#define PINEFORGE_HEAP_FILES_NEW 1
#endif

namespace pineforge::detail {

// The last resort of a process whose private memory has a limit (RLIMIT_DATA). When malloc has nothing
// left under it, the pages of the heap are written into files without a name, and each file is mapped
// shared over the same addresses. Every pointer stays right, and every block is still malloc's own, so
// any part of the process frees it as always. Shared pages of a file are not in the limit, and the
// system writes them out and reads them back as it needs its memory.
//
// It works in a process with one thread, on Linux, and only where files lie on a disk. Anywhere else, and
// in a process without a limit, nothing here does anything.
class HeapFiles {
public:
    // The folder for these files from now on. Without one, or where it is no disk, they lie where the engine's
    // work files usually do.
    static void place(const std::string& folder) noexcept;
    // Whether the heap can go into files here, also before there is a limit: one thread, a disk with room, and
    // a system that maps its files. It reads 8 MiB of an empty file at most to know. The folder is as for place().
    static bool possible(const std::string& folder) noexcept;
    // Behind a yes of possible(): the folder that it has found, and how many bytes may lie there. For a program that
    // gives out its blocks in a file of its own.
    struct Place { const char* folder = ""; std::uint64_t bytes = 0; };
    static Place found() noexcept;
    // The limit is the program's own, and nobody has asked for it. So when nothing can go to files, and not for
    // a full disk, the soft limit goes back to this former one, once, and the program goes on without its own.
    static void own_limit(std::uint64_t former) noexcept;
    static bool lifted() noexcept;
    // What has gone so far, and in how many moves.
    struct Moved { std::uint64_t bytes = 0, times = 0; };
    static Moved moved() noexcept;
    // malloc has refused. Moves what the heap holds, or 8 MiB of it at a time where the disk has little room left,
    // and says whether it is worth asking malloc again.
    static bool make_room() noexcept;
    // malloc has refused so many bytes. A block for them that free() takes, or null.
    static void* take(std::size_t bytes) noexcept;
    // In front of code that asks malloc by itself for about so many bytes, once a run has found a limit or the
    // program has set its own. That code never comes here, so a refusal would end the run. Or it would say
    // nothing, as where the C library reads a time zone, and go on with a wrong value.
    static void prepare(std::size_t bytes) noexcept {
        if (limited_.load(std::memory_order_relaxed)) make_sure(bytes);
    }
    // Whether malloc has a block of so many bytes now, whatever refuses it and however many threads there are.
    // Where it has none, the heap goes into files first, if it can. Anywhere but on Linux the answer is yes.
    static bool make_sure(std::size_t bytes) noexcept;

    // What operator new does with it. A block that finds room costs one comparison.
    static void* allocate(std::size_t bytes) {
        if (!bytes) bytes = 1;
        for (;;) {
            if (void* block = std::malloc(bytes)) return block;
            if (void* block = take(bytes)) return block;
            const auto handler = std::get_new_handler();
            if (!handler) throw std::bad_alloc();
            handler();
        }
    }

    // Around one run, for its work folder (empty: as before). While it stands only C++ code takes memory,
    // and what lies on the heap already moves last. At its end the caller gets room again, and one that has set
    // the limit for itself only some for C code.
    class Run {
    public:
        explicit Run(const std::string& folder) noexcept;
        Run(const Run&) = delete;
        Run& operator=(const Run&) = delete;
        ~Run();

    private:
        bool here_ = false, asked_ = false;
    };

private:
    static inline std::atomic<bool> limited_{false};
};

} // namespace pineforge::detail
