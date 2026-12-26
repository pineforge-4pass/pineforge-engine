// SPDX-License-Identifier: Apache-2.0
#include "live_heap.hpp"

#include <pineforge/detail/heap_files.hpp>

#if PINEFORGE_HEAP_FILES_NEW
#include <pineforge/detail/mapped_pages.hpp>
#include <pineforge/detail/waiting_pages.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <mutex>
#include <new>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace pineforge::live {
namespace {
using pineforge::detail::WaitingPages;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kib = 1024, mib = 1024 * kib;
// The range of addresses, or a half of it, a quarter and so on where the system
// has no such one. It takes no memory before something is mapped into it.
constexpr std::size_t widest = std::size_t{1} << 40, narrowest = std::size_t{1} << 34;
constexpr std::size_t largest_block = widest / 4;
// Each part grows by so much at a time.
constexpr std::size_t private_step = mib, file_step = 4 * mib;
// So much of its disk the file leaves free. The ledger, the report's rows and
// the engine's work files can lie there too. They grow with the inputs, and a
// run that has no room for them ends. Without this file it still has malloc.
constexpr std::uint64_t left_on_disk = 64 * mib;
// A private block from this size on gives its pages back to the system when it
// comes back, as one of malloc's does under a limit (steady_allocator()).
constexpr std::size_t own_pages = 128 * kib;

// One row of addresses, cut into places. A block lies in its place behind one
// word that tells the size of the place. A place that comes back is joined with
// its free neighbours at once and chained with others of about its size. So
// each call takes the same few steps, however many blocks there are.
class Row {
public:
    // The size of the place for so many bytes. From 1 KiB on it is rounded up to
    // the next chain, so a place that comes back always fits the next block of
    // the same size.
    static std::size_t place_for(std::size_t bytes) noexcept {
        const auto size = std::max((bytes + sizeof(std::size_t) + unit - 1) / unit * unit, sizeof(Place));
        const auto wide = size < exact ? unit : std::size_t{1} << (doubling(size) - 5);
        return (size + wide - 1) / wide * wide;
    }
    // The bytes of a block that no other place reads.
    static std::size_t bytes_of(const void* block) noexcept {
        return size_of(place_of(const_cast<void*>(block))) - head;
    }

    // size: from place_for(). Null when no free place is large enough.
    void* take(std::size_t size) noexcept {
        auto [line, column] = chain_of(size);
        auto columns = columns_[line] & (~std::uint32_t{0} << column);
        if (!columns) {
            const auto more = lines_ & (~std::uint64_t{0} << (line + 1));
            if (!more) return nullptr;
            line = static_cast<unsigned>(__builtin_ctzll(more));
            columns = columns_[line];
        }
        Place* const place = chains_[line][__builtin_ctz(columns)];
        unchain(place);
        const auto whole = size_of(place);
        // The place in front of a free one is in use, so this one has no mark now.
        if (whole - size >= sizeof(Place)) {
            place->size = size;
            chain(at(place, size), whole - size);
        } else {
            place->size = whole;
            at(place, whole)->size &= ~behind_free;
        }
        return &place->next;
    }

    void give(void* block) noexcept {
        Place* place = place_of(block);
        if (place->size & is_free) std::abort(); // it came back before
        auto size = size_of(place);
        if (Place* const next = at(place, size); next->size & is_free) {
            unchain(next);
            size += size_of(next);
        }
        if (place->size & behind_free) {
            const auto front = place->front;
            place = reinterpret_cast<Place*>(reinterpret_cast<char*>(place) - front);
            unchain(place);
            size += front;
        }
        chain(place, size);
    }

    // The next bytes of the row, which can be written already.
    void grow(void* from, std::size_t bytes) noexcept {
        if (!end_) {
            end_ = static_cast<Place*>(from);
            end_->size = 0;
            bytes -= head;
        }
        Place* const place = end_;
        place->size = bytes | (place->size & behind_free);
        end_ = at(place, bytes);
        end_->size = 0;
        give(&place->next);
    }
    // By how much the row has to grow for a place that it doesn't have.
    std::size_t lacks(std::size_t size) const noexcept {
        if (!end_) return size + head;
        return size - (end_->size & behind_free ? end_->front : 0);
    }

private:
    // The last two words belong to the block while the place is in use, and so
    // does the first word of the place behind it.
    struct Place {
        std::size_t front; // the size of the place in front, while that one is free
        std::size_t size;  // of this one, with the two marks
        Place* next;
        Place* previous;
    };
    static constexpr std::size_t unit = 16, head = 2 * sizeof(std::size_t);
    static constexpr std::size_t is_free = 1, behind_free = 2;
    // Below this size each unit has a chain, and from there on each doubling 32.
    static constexpr std::size_t exact = 512;
    static constexpr unsigned lines = 33;

    struct Chain {
        unsigned line, column;
    };
    static unsigned doubling(std::size_t size) noexcept {
        return 63u - static_cast<unsigned>(__builtin_clzll(size));
    }
    static Chain chain_of(std::size_t size) noexcept {
        if (size < exact) return {0, static_cast<unsigned>(size / unit)};
        const auto high = doubling(size);
        return {high - 8, static_cast<unsigned>(size >> (high - 5)) % 32};
    }
    static std::size_t size_of(const Place* place) noexcept { return place->size & ~(unit - 1); }
    static Place* at(Place* place, std::size_t bytes) noexcept {
        return reinterpret_cast<Place*>(reinterpret_cast<char*>(place) + bytes);
    }
    static Place* place_of(void* block) noexcept {
        return reinterpret_cast<Place*>(static_cast<char*>(block) - head);
    }

    void chain(Place* place, std::size_t size) noexcept {
        place->size = size | is_free;
        Place* const behind = at(place, size);
        behind->front = size;
        behind->size |= behind_free;
        const auto [line, column] = chain_of(size);
        Place*& first = chains_[line][column];
        place->previous = nullptr;
        place->next = first;
        if (first) first->previous = place;
        first = place;
        columns_[line] |= std::uint32_t{1} << column;
        lines_ |= std::uint64_t{1} << line;
    }
    void unchain(Place* place) noexcept {
        if (place->next) place->next->previous = place->previous;
        if (place->previous) {
            place->previous->next = place->next;
            return;
        }
        const auto [line, column] = chain_of(size_of(place));
        chains_[line][column] = place->next;
        if (place->next) return;
        columns_[line] &= ~(std::uint32_t{1} << column);
        if (!columns_[line]) lines_ &= ~(std::uint64_t{1} << line);
    }

    Place* end_ = nullptr;              // behind the last place, with the size 0
    std::uint64_t lines_ = 0;           // a bit for each line that has a free place
    std::uint32_t columns_[lines] = {}; // and in it one for each chain
    Place* chains_[lines][32] = {};
};

// The private memory or the file: its addresses, how many of them are in use,
// and how many may be.
struct Part {
    Row row;
    char* from = nullptr;
    std::size_t bytes = 0, room = 0;

    // Null when the part would have to grow over its room, or map() says no to
    // the next addresses.
    template<class Map>
    void* take(std::size_t size, std::size_t step, Map map) noexcept {
        if (void* const block = row.take(size)) return block;
        const auto more = (row.lacks(size) + step - 1) / step * step;
        if (more > room - bytes || !map(from + bytes, more)) return nullptr;
        row.grow(from + bytes, more);
        bytes += more;
        return row.take(size);
    }
};

struct Heap {
    std::mutex mutex;
    Part memory, disk; // the second one lies behind the first one
    int file = -1;
    const char* folder = nullptr;
    Clock::time_point ask_again{}; // the disk, which had no room
};
Heap heap;

bool map(void* at, std::size_t bytes, int kind, int file, off_t place) noexcept {
    return ::mmap(at, bytes, PROT_READ | PROT_WRITE, kind | MAP_FIXED, file, place) == at;
}

// No signal is delivered while this stands. A file that the user's limit for
// files refuses sends one that would end the program, where it should only say
// that there is no room, so that one goes.
class Quiet {
public:
    Quiet() noexcept {
        sigset_t all;
        ::sigfillset(&all);
        ::pthread_sigmask(SIG_SETMASK, &all, &before_);
    }
    Quiet(const Quiet&) = delete;
    Quiet& operator=(const Quiet&) = delete;
    ~Quiet() {
        sigset_t large;
        ::sigemptyset(&large);
        ::sigaddset(&large, SIGXFSZ);
        const struct timespec now{};
        while (::sigtimedwait(&large, nullptr, &now) > 0) {}
        ::pthread_sigmask(SIG_SETMASK, &before_, nullptr);
    }

private:
    sigset_t before_;
};

// The private memory of the process, as the system counts it for the limit, and
// its stack.
std::uint64_t private_bytes() noexcept {
    char text[256];
    const int file = ::open("/proc/self/statm", O_RDONLY | O_CLOEXEC);
    const auto got = file < 0 ? -1 : ::read(file, text, sizeof text - 1);
    if (file >= 0) ::close(file);
    text[got < 0 ? 0 : got] = 0;
    std::uint64_t pages = 0; // it is the sixth number
    char* at = text;
    for (int i = 0; i < 6; ++i) pages = std::strtoull(at, &at, 10);
    return pages * static_cast<std::uint64_t>(::getpagesize());
}

// The system lets a mapping over reserved addresses go above the limit. So the
// real number is asked here: when C code has taken more than its room, the
// private part ends where it is, and what comes next goes to the file.
bool lengthen_memory(void* at, std::size_t bytes) noexcept {
    struct rlimit limit{};
    const bool room = ::getrlimit(RLIMIT_DATA, &limit) != 0 || private_bytes() + bytes <= limit.rlim_cur;
    if (room && map(at, bytes, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) return true;
    heap.memory.room = heap.memory.bytes;
    return false;
}

// Whether the disk keeps enough room for the others. One that doesn't tell its
// size says 0 blocks, or nothing.
bool leaves_room(int file, std::size_t bytes) noexcept {
    struct statvfs disk{};
    return ::fstatvfs(file, &disk) != 0 || disk.f_blocks == 0
        || static_cast<std::uint64_t>(disk.f_bavail) * disk.f_frsize >= bytes + left_on_disk;
}

// The disk gives the file all its blocks at once, so no later write finds it
// full. A full disk can take long for its answer, so it is asked once a second.
bool lengthen_file(void* at, std::size_t bytes) noexcept {
    if (Clock::now() < heap.ask_again) return false;
    const Quiet quiet;
    if (heap.file < 0) {
        char name[4096];
        const int length = std::snprintf(name, sizeof name, "%s/pineforge-heap-XXXXXX", heap.folder);
        if (length > 0 && static_cast<std::size_t>(length) < sizeof name) heap.file = ::mkostemp(name, O_CLOEXEC);
        if (heap.file >= 0) ::unlink(name);
    }
    const auto place = static_cast<off_t>(heap.disk.bytes);
    bool good = heap.file >= 0 && leaves_room(heap.file, bytes);
    if (good && ::posix_fallocate(heap.file, place, static_cast<off_t>(bytes)) != 0) {
        good = false;
        if (::ftruncate(heap.file, place) != 0) {} // what it did get goes back
    }
    good = good && map(at, bytes, MAP_SHARED, heap.file, place);
    if (!good) heap.ask_again = Clock::now() + std::chrono::seconds(1);
    return good;
}

// Keeps the system's brake for writers awake while the strategy works
// (WaitingPages::add_up()). The thread begins with the file, and it sleeps
// while nothing goes on.
class Watch {
public:
    Watch() = default;
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;
    ~Watch() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            ends_ = true;
        }
        wake_.notify_one();
        if (begun_) ::pthread_join(thread_, nullptr);
    }

    // Each time that the file grows, until there is a thread.
    void begin() noexcept {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (begun_) return;
        const Quiet quiet; // the thread takes no signal that is meant for the run
        if (numbers_ < 0) numbers_ = WaitingPages::of_container()->open_numbers();
        begun_ = numbers_ >= 0 && ::pthread_create(&thread_, nullptr, run, this) == 0;
    }
    // 1 when some work of the strategy begins, and -1 at its end. One can stand
    // inside another.
    void strategy_works(int more) noexcept {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            works_ += more;
        }
        if (more > 0) wake_.notify_one();
    }

private:
    static void* run(void* watch) {
        static_cast<Watch*>(watch)->look_after_pages();
        return nullptr;
    }
    // Every 5 ms, and for 3 seconds behind the strategy's work: by the last sum
    // the brake would hold the next writer for up to two seconds, although the
    // disk has all by then.
    void look_after_pages() noexcept {
        std::unique_lock<std::mutex> lock(mutex_);
        for (int rounds = 0; !ends_;) {
            if (works_) rounds = 600;
            if (!rounds) {
                wake_.wait(lock);
                continue;
            }
            --rounds;
            lock.unlock();
            WaitingPages::add_up(numbers_);
            lock.lock();
            wake_.wait_for(lock, std::chrono::milliseconds(5), [this] { return ends_; });
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    int works_ = 0;
    bool ends_ = false, begun_ = false;
    int numbers_ = -1; // of the container, and open to the end
    pthread_t thread_{};
};

// Made by start() in a container with a limit. The end of the program waits for
// the thread.
Watch& watch() noexcept {
    static Watch only;
    return only;
}

// Some block can have lost its bytes. Nobody may go on from here, also not code
// that can do without the memory. The program says its last words and ends,
// because this is thrown where nothing may be thrown (ProcessMemory::hold()).
[[noreturn]] void lost_a_page() { throw std::bad_alloc(); }

} // namespace

bool LiveHeap::start(std::uint64_t private_bytes, const char* folder, std::uint64_t file_bytes) noexcept {
    if (bytes_) return false;
    // A user's limit for addresses (ulimit -v) has to hold all else, too.
    struct rlimit addresses{};
    if (::getrlimit(RLIMIT_AS, &addresses) == 0 && addresses.rlim_cur != RLIM_INFINITY) return false;
    void* from = MAP_FAILED;
    std::size_t range = widest;
    for (; range >= narrowest; range /= 2) {
        from = ::mmap(nullptr, range, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (from != MAP_FAILED) break;
    }
    if (from == MAP_FAILED) return false;
    heap.folder = folder;
    heap.memory.from = static_cast<char*>(from);
    heap.memory.room = std::min<std::uint64_t>(private_bytes, range / 2) / private_step * private_step;
    heap.disk.from = heap.memory.from + heap.memory.room;
    heap.disk.room = std::min<std::uint64_t>(file_bytes, range - heap.memory.room);
    from_ = reinterpret_cast<std::uintptr_t>(from);
    bytes_ = range;
    // The other way into files is off from now on, in a loaded library too: it
    // moves private pages while there is one thread, and these stay where they are.
    ::setenv("PINEFORGE_HEAP_FILES", "off", 1);
    pineforge::detail::HeapFiles::place({});
    if (WaitingPages::of_container()) (void)watch();
    return true;
}

void* LiveHeap::take(std::size_t bytes) noexcept {
    if (bytes > largest_block) return nullptr;
    const auto size = Row::place_for(bytes);
    const int error = errno;
    void* block = nullptr;
    std::size_t more = 0;
    {
        const std::lock_guard<std::mutex> lock(heap.mutex);
        block = heap.memory.take(size, private_step, lengthen_memory);
        if (!block) {
            const auto before = heap.disk.bytes;
            block = heap.disk.take(size, file_step, lengthen_file);
            more = heap.disk.bytes - before;
            if (!block) refused_.store(true, std::memory_order_relaxed);
        }
    }
    // In a small container somebody has to look after pages that are changed
    // later, and to send new ones to the disk.
    if (more && WaitingPages::of_container()) watch().begin();
    if (more && pineforge::detail::pages_written(heap.file, more) != 0) lost_a_page();
    errno = error;
    return block;
}

void LiveHeap::give(void* block) noexcept {
    const std::lock_guard<std::mutex> lock(heap.mutex);
    if (static_cast<char*>(block) >= heap.disk.from) return heap.disk.row.give(block);
    if (const auto bytes = Row::bytes_of(block); bytes >= own_pages) {
        // Whole pages behind the first words, which the row writes into.
        const auto page = static_cast<std::uintptr_t>(::getpagesize());
        const auto start = reinterpret_cast<std::uintptr_t>(block);
        const auto first = (start + 2 * page - 1) / page * page, end = (start + bytes) / page * page;
        (void)pineforge::detail::give_back_pages(reinterpret_cast<void*>(first), end - first);
    }
    heap.memory.row.give(block);
}

LiveHeap::Work::Work() noexcept {
    if (on() && WaitingPages::of_container()) watch().strategy_works(1);
}
LiveHeap::Work::~Work() {
    auto* const container = on() ? WaitingPages::of_container() : nullptr;
    if (!container) return;
    watch().strategy_works(-1);
    int file;
    std::size_t bytes;
    {
        const std::lock_guard<std::mutex> lock(heap.mutex);
        file = heap.file;
        bytes = heap.disk.bytes;
    }
    if (!bytes) return;
    container->changed(file, bytes);
    // Nothing more was written. This only asks whether a page was lost.
    if (container->wrote(file, 0) != 0) lost_a_page();
}

} // namespace pineforge::live

void* operator new(std::size_t bytes) {
    using pineforge::live::LiveHeap;
    if (LiveHeap::on())
        if (void* const block = LiveHeap::take(bytes)) return block;
    // malloc's: every block of a run without a limit, and behind a full disk what
    // C code has left of its room.
    return pineforge::detail::HeapFiles::allocate(bytes);
}
void operator delete(void* block) noexcept {
    using pineforge::live::LiveHeap;
    if (LiveHeap::holds(block)) LiveHeap::give(block);
    else std::free(block);
}
void operator delete(void* block, std::size_t) noexcept { ::operator delete(block); }

#else

namespace pineforge::live {
bool LiveHeap::start(std::uint64_t, const char*, std::uint64_t) noexcept { return false; }
void* LiveHeap::take(std::size_t) noexcept { return nullptr; }
void LiveHeap::give(void*) noexcept {}
LiveHeap::Work::Work() noexcept {}
LiveHeap::Work::~Work() {}
} // namespace pineforge::live

#endif
