// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace pineforge::live {

// The memory of all C++ code in a live run that has a limit (RLIMIT_DATA): the
// script's own lists too, because a loaded library finds the operators new and
// delete of this program first. A part of it is private memory. A block that
// finds no room there is born in a file without a name, which is mapped shared.
// Such pages are not in the limit, and the system writes them out and reads
// them back as it needs its memory. No block ever moves, so any number of
// threads can take blocks, use them and give them back, also one of another
// thread. But the program has to stay one process: a child would write into the
// pages of its parent.
//
// The file leaves the last 64 MiB of its disk to the ledger and to the engine's
// work files. When it gets no more room, C++ code asks malloc and has what C code
// has left of the limit, so a run has no less than it would have without a file.
//
// Until start(), and in a run without a limit, both operators are malloc and
// free. C code asks malloc in any case.
class LiveHeap {
public:
    // Call it while the program has one thread. private_bytes: the most that
    // may be private, so that malloc finds the rest of the limit. The file lies
    // in this folder, a name that stays, and takes no more than file_bytes.
    // From then on HeapFiles is off (PINEFORGE_HEAP_FILES). False where the
    // system has no such range of addresses, or the user has set a limit for
    // them, and under a sanitizer, which has operators of its own: then nothing
    // changes.
    static bool start(std::uint64_t private_bytes, const char* folder, std::uint64_t file_bytes) noexcept;

    static bool on() noexcept { return bytes_ != 0; }
    // Whether take() made this block. Without start() no block is one.
    static bool holds(const void* block) noexcept {
        return reinterpret_cast<std::uintptr_t>(block) - from_ < bytes_;
    }
    // Null when neither the private part nor the disk has room.
    static void* take(std::size_t bytes) noexcept;
    static void give(void* block) noexcept;
    // Stands while the strategy works. It can write into any of its blocks then,
    // and nobody hears of it. In a small container a thread keeps the system's
    // brake for such a writer awake, and at the end the run waits here when too
    // many pages of the file are on their way to the disk.
    class Work {
    public:
        Work() noexcept;
        Work(const Work&) = delete;
        Work& operator=(const Work&) = delete;
        ~Work();
    };
    // Whether the disk, or the user's number for it, had no room for the file.
    static bool refused() noexcept { return refused_.load(std::memory_order_relaxed); }

private:
    // The range of addresses, set before there is a second thread.
    static inline std::uintptr_t from_ = 0;
    static inline std::size_t bytes_ = 0;
    static inline std::atomic<bool> refused_{false};
};

} // namespace pineforge::live
