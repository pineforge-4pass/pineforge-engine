#include <pineforge/detail/heap_files.hpp>

#if defined(__linux__)
#include <pineforge/detail/scratch_directory.hpp>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <iterator>
#include <limits>
#include <utility>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/uio.h>
#include <unistd.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#endif

namespace pineforge::detail {

#if defined(__linux__)
namespace {

constexpr std::size_t kib = 1024, mib = 1024 * kib;
// From this size on malloc gives a block pages of its own (M_MMAP_THRESHOLD, as a limited program sets it).
constexpr std::size_t own_pages = 128 * kib;
// So much goes in one step, into a file of its own: the disk has that room back when nothing in it is in use.
constexpr std::size_t step = 4 * mib;
// Smaller pieces of the heap stay where they are.
constexpr std::size_t least = 64 * kib;
// One move goes on until so much is free again, as far as the heap has it. No single step of a run asks malloc
// for more by a way that doesn't come here: the largest is the workspace of a matrix, with less than 5 MiB.
constexpr std::size_t enough = 8 * mib;
// The work files of the run, the rows of its report and often the report itself lie on the same disk, and a run that
// has no room for them ends. So from the last bytes of a disk a move takes no more than what is wanted right then.
constexpr std::uint64_t last_bytes = 64 * mib;
// The caller of a run gets so much for what it does behind it, because a Python program asks malloc by itself. One
// that has set the limit for itself needs it only for C code: it asks here for all else, or takes the limit back.
constexpr std::size_t behind_a_run = 32 * mib, behind_own = mib;
// The most mappings of a process, where the system doesn't tell: Linux's own number.
constexpr std::size_t usual_mappings = 65530;

struct Range {
    std::uintptr_t from = 0, to = 0;
    bool fresh = false; // it came while a run was at work
    std::size_t bytes() const noexcept { return to - from; }
};

// All that this needs lies ready, for there is no memory left when it is asked.
struct Books {
    bool at_work = false; // pages move at this moment
    bool in_run = false, running = false; // a run is at work, and the list `before` tells what it has made
    bool held_back = false; // the last move took its share of the disk, so the heap can have more
    enum Place { unasked, disk, none } place = unasked;
    std::size_t count = 0, known = 0;
    std::size_t mappings = 0;   // of the whole process
    std::uint64_t in_files = 0; // bytes of the heap that lie in files now
    HeapFiles::Moved moved;
    Range found[512];
    Range before[512]; // what was there when the run began
    char text[64 * kib];
    char folder[4096];
};
Books books{};

// What other threads can ask too: a limit that the program has set for itself, the soft limit that it had
// before, whether it has that one back, and whether the last file found the disk full.
std::atomic<bool> own{false}, back{false}, full{false};
std::atomic<std::uint64_t> former{0};

std::uintptr_t address(const void* at) noexcept { return reinterpret_cast<std::uintptr_t>(at); }
std::uintptr_t page() noexcept { return static_cast<std::uintptr_t>(::getpagesize()); }

// The compiler knows what malloc gives: that it isn't null, and how large it is. This hides the block from it.
template<class T>
T* unseen(T* block) noexcept {
    __asm__("" : "+r"(block));
    return block;
}

bool limit_of(struct rlimit& limit) noexcept {
    return ::getrlimit(RLIMIT_DATA, &limit) == 0 && limit.rlim_cur != RLIM_INFINITY;
}

// While pages move nobody else may write into them.
bool one_thread() noexcept {
    struct stat tasks{};
    return ::stat("/proc/self/task", &tasks) == 0 && tasks.st_nlink == 3;
}

// Not a signal handler either. And a file that the caller's limit for files refuses sends a signal that would
// end the program, where it should only say that nothing can go.
struct Work {
    const int error = errno;
    sigset_t before;
    Work() noexcept {
        books.at_work = true;
        sigset_t all;
        ::sigfillset(&all);
        ::sigprocmask(SIG_SETMASK, &all, &before);
    }
    Work(const Work&) = delete;
    Work& operator=(const Work&) = delete;
    ~Work() {
        sigset_t large;
        ::sigemptyset(&large);
        ::sigaddset(&large, SIGXFSZ);
        const struct timespec now{};
        while (::sigtimedwait(&large, nullptr, &now) > 0) {}
        ::sigprocmask(SIG_SETMASK, &before, nullptr);
        books.at_work = false;
        errno = error;
    }
};

// A small file of the system.
const char* text_of(const char* path) noexcept {
    const int file = ::open(path, O_RDONLY | O_CLOEXEC);
    const auto got = file < 0 ? -1 : ::read(file, books.text, sizeof books.text - 1);
    if (file >= 0) ::close(file);
    books.text[got < 0 ? 0 : got] = 0;
    return books.text;
}
// A size of this process, in bytes.
std::uint64_t status(const char* name) noexcept {
    const char* const line = std::strstr(text_of("/proc/self/status"), name);
    return line ? std::strtoull(line + std::strlen(name), nullptr, 10) * kib : 0;
}
std::size_t most_mappings() noexcept {
    const auto told = std::strtoull(text_of("/proc/sys/vm/max_map_count"), nullptr, 10);
    return told ? told : usual_mappings;
}

void add(std::uintptr_t from, std::uintptr_t to, bool fresh) noexcept {
    if (to > from && to - from >= least && books.count < std::size(books.found))
        books.found[books.count++] = {from, to, fresh};
}

// Puts a piece of the heap into the list, what was there before the run apart from what the run has made.
void note(std::uintptr_t from, std::uintptr_t to) noexcept {
    for (std::size_t i = 0; books.running && i < books.known; ++i) {
        const auto& old = books.before[i];
        if (old.to <= from || old.from >= to) continue;
        add(from, old.from, true);
        add(std::max(from, old.from), std::min(to, old.to), false);
        from = std::max(from, old.to);
    }
    add(from, to, books.running);
}

// Lists the private memory that has no file. What changes while its pages move stays out: the stack, these
// books, and the thread's own few variables, which can lie right behind a block of the heap.
void look() noexcept {
    books.count = books.mappings = 0;
    books.in_files = 0;
    const int file = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (file < 0) return;
    const auto stack = address(&file), size = page();
    const auto whole = [&](std::uintptr_t first, std::uintptr_t end) {
        return Range{first / size * size, (end + size - 1) / size * size, false};
    };
    Range stay[] = {whole(address(&books), address(&books + 1)),
                    whole(address(&errno) - std::min(address(&errno), 16 * size), address(&errno) + 16 * size)};
    if (stay[1].from < stay[0].from) std::swap(stay[0], stay[1]);
    std::size_t held = 0;
    for (;;) {
        const auto got = ::read(file, books.text + held, sizeof books.text - held);
        if (got <= 0) break;
        held += static_cast<std::size_t>(got);
        char* line = books.text;
        char* const behind = books.text + held;
        while (auto* end = static_cast<char*>(std::memchr(line, '\n', static_cast<std::size_t>(behind - line)))) {
            *end = 0;
            char* at = line;
            std::uintptr_t from = std::strtoull(at, &at, 16);
            const std::uintptr_t to = std::strtoull(at + 1, &at, 16);
            line = end + 1;
            ++books.mappings;
            if (std::strstr(at, "/pineforge-heap-")) books.in_files += to - from;
            if (std::strncmp(at, " rw-p ", 6) || !std::strstr(at, " 00:00 0") || std::strstr(at, "[stack")
                || (from <= stack && stack < to)) continue;
            for (const auto& hole : stay) {
                if (hole.to <= from || hole.from >= to) continue;
                if (hole.from > from) note(from, hole.from);
                from = hole.to;
            }
            if (from < to) note(from, to);
        }
        held = static_cast<std::size_t>(behind - line);
        std::memmove(books.text, line, held);
        if (held == sizeof books.text) break; // no line is so long
    }
    ::close(file);
}

// A file without a name that has all its blocks, so no later write finds the disk full.
int file_of(std::size_t bytes) noexcept {
    char name[sizeof books.folder + 32];
    std::strcpy(name, books.folder);
    std::strcat(name, "/pineforge-heap-XXXXXX");
    const int file = ::mkostemp(name, O_CLOEXEC);
    if (file >= 0) ::unlink(name);
    const int error = file < 0 ? errno : ::posix_fallocate(file, 0, static_cast<off_t>(bytes));
    full = error == ENOSPC || error == EDQUOT;
    if (!error) return file;
    if (file >= 0) ::close(file);
    return -1;
}

bool map_over(int file, std::uintptr_t at, std::size_t bytes, std::size_t place) noexcept {
    return ::mmap(reinterpret_cast<void*>(at), bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, file,
                  static_cast<off_t>(place)) != MAP_FAILED;
}

// Writes the parts of a step behind each other into its file, each page by itself. What one call writes, newer
// systems keep in their memory in pages of up to 2 MiB, and one byte that changes later makes such a page wait for
// the disk whole. In a small container a few of them leave nothing that the system could take back.
bool write_pages(int file, const struct iovec* parts, int count) noexcept {
    const auto size = page();
    std::size_t place = 0;
    for (int i = 0; i < count; ++i) {
        const auto* const from = static_cast<const char*>(parts[i].iov_base);
        for (std::size_t at = 0; at < parts[i].iov_len; at += size, place += size)
            if (::pwrite(file, from + at, size, static_cast<off_t>(place)) != static_cast<ssize_t>(size)) return false;
    }
    return true;
}

// Moves a piece of the heap, or steps of it until this move has its share of the disk, and never more than the room
// that the user's number leaves. Answers with the bytes that went. The pages of a step are on the disk before the
// next one: in a small container the system would sooner end the process than wait for pages that are not.
//
// C code can make its own block larger with realloc(), which asks the system to stretch the pages, and in one
// file the next pages belong to another block. The system refuses that where the pages are not in one row, and
// realloc() copies then. So the parts of a step lie in its file from the last to the first, and no block with
// pages of its own fits into one part.
std::size_t to_files(const Range& range, std::size_t part, std::size_t share, std::size_t room) noexcept {
    std::size_t gone = 0;
    while (gone < std::min(range.bytes(), share)) {
        const auto from = range.from + gone;
        const auto size = std::min({step, range.bytes() - gone, (room - gone) / page() * page()});
        if (!size) break;
        struct iovec parts[step / own_pages];
        int count = 0;
        for (auto left = size; left; ++count) {
            const auto at = (left - 1) / part * part;
            parts[count] = {reinterpret_cast<void*>(from + at), left - at};
            left = at;
        }
        const int file = file_of(size);
        if (file < 0) break;
        bool good = write_pages(file, parts, count) && ::fdatasync(file) == 0;
        std::size_t place = 0;
        for (int i = 0; good && i < count; ++i) {
            good = map_over(file, address(parts[i].iov_base), parts[i].iov_len, place);
            place += parts[i].iov_len;
        }
        ::close(file); // the pages keep it, and it is gone with the last of them
        if (!good) break;
        gone += size;
    }
    return gone;
}

// Whether files in the folder of the books lie on a disk. A folder can be memory without looking like it,
// below an overlay. The pages of a mapped file show it: Linux counts them as RssShmem then, and as RssFile on
// a disk. It can show them late, so up to 8 MiB are read until it does. When nothing tells, it is a disk.
bool on_a_disk() noexcept {
    std::uint64_t type = 0;
    if (scratch_directory_filesystem_type(books.folder, type) != 0 || scratch_filesystem_is_memory(type)) return false;
    constexpr std::size_t probe = 8 * mib;
    const auto shared = status("RssShmem:"), usual = status("RssFile:");
    const int file = file_of(probe);
    if (file < 0) return false;
    auto* const view = ::mmap(nullptr, probe, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    ::close(file);
    if (view == MAP_FAILED) return false;
    bool memory = false;
    for (std::size_t seen = 0; seen < probe;) {
        for (const auto end = seen + mib; seen < end; seen += page())
            (void)static_cast<const volatile char*>(view)[seen];
        const auto more = static_cast<std::int64_t>(status("RssShmem:") - shared);
        const auto other = static_cast<std::int64_t>(status("RssFile:") - usual);
        // Less than half can be the program's own files, which are mapped too.
        if (2 * std::max(more, other) < static_cast<std::int64_t>(seen)) continue;
        memory = more > other;
        break;
    }
    ::munmap(view, probe);
    return !memory;
}

// The environment is read without the engine's lock for it: the code that asks for memory can hold that lock,
// and there is no other thread here.
bool is(const char* name, const char* value) noexcept {
    const char* const set = std::getenv(name);
    return set && std::strcmp(set, value) == 0;
}

// Nothing in this may ask for memory itself.
bool find_folder() noexcept {
    // A closed run writes no file, and a host's own count of its disk knows nothing of these.
    if (is("PINEFORGE_WORK_FILES", "memory") || is("PF_RUN_QUOTA_MODE", "managed")
        || std::getenv("PF_SCRATCH_ARENA_FD") || is("PINEFORGE_HEAP_FILES", "off")) return false;
    if (books.folder[0] && on_a_disk()) return true;
    const char* const asked = std::getenv("TMPDIR");
    for (const char* path : {asked && *asked ? asked : "/tmp", "/tmp", "/var/tmp"}) {
        if (std::strlen(path) >= sizeof books.folder) continue;
        std::strcpy(books.folder, path);
        if (on_a_disk()) return true;
    }
    return false;
}

// Whether the heap can go into files here at all. The folder is looked for once in each run.
bool may_move(struct rlimit& limit) noexcept { return limit_of(limit) && one_thread() && !books.at_work; }
bool has_a_disk() noexcept {
    if (books.place == Books::unasked) books.place = find_folder() ? Books::disk : Books::none;
    return books.place == Books::disk;
}

// A user who sets a limit for the work files means the disk, so what lies there of the heap counts in it. A
// program that has worked out that number by itself says "on": its own count must not end a run.
std::uint64_t room_on_disk() noexcept {
    const char* const set = std::getenv("PINEFORGE_WORK_FILE_LIMIT_BYTES");
    if (!set || !*set || is("PINEFORGE_HEAP_FILES", "on")) return std::numeric_limits<std::uint64_t>::max();
    const std::uint64_t limit = std::strtoull(set, nullptr, 10);
    return limit > books.in_files ? limit - books.in_files : 0;
}

// How much of the disk one move may take.
std::uint64_t share_of_disk(std::size_t wanted) noexcept {
    struct statvfs disk{};
    // One that doesn't tell its size has 0 blocks.
    if (::statvfs(books.folder, &disk) != 0 || disk.f_blocks == 0) return std::numeric_limits<std::uint64_t>::max();
    const auto free = static_cast<std::uint64_t>(disk.f_bavail) * disk.f_frsize;
    return std::max<std::uint64_t>(wanted, free - std::min(free, last_bytes));
}

std::size_t move_heap(std::size_t wanted) noexcept {
#if defined(__GLIBC__)
    // In a process that has not set it, large blocks can have come to share their pages with others.
    ::mallopt(M_MMAP_THRESHOLD, static_cast<int>(own_pages));
#endif
    const auto most = most_mappings();
    const auto share = share_of_disk(wanted);
    std::size_t gone = 0;
    // First what the run has made, then what was there before it, such as the bars.
    for (const bool fresh : {true, false}) {
        look();
        auto room = room_on_disk();
        for (std::size_t i = 0; i < books.count && gone < share; ++i) {
            const auto& range = books.found[i];
            // Where the disk has room for a whole range, all of it goes or nothing, as the user's number allows. Of
            // one that is larger a piece goes, and it can use that number up.
            const bool all = range.bytes() <= share - gone;
            if (range.fresh != fresh || (all && range.bytes() > room)) continue;
            // Small parts take many mappings. With half of them in use, what a run has made goes in whole
            // steps: that is C++ code's, and operator new has no realloc().
            const bool whole = fresh && books.mappings + range.bytes() / own_pages > most / 2;
            const auto moved = to_files(range, whole ? step : own_pages, share - gone, room);
            books.mappings += moved / (whole ? step : own_pages);
            room -= moved;
            gone += moved;
        }
        if (gone >= wanted) break;
    }
    books.held_back = gone >= share;
    books.moved.bytes += gone;
    books.moved.times += gone != 0;
    return gone;
}

// A block that is larger than all the room. malloc may have it for a moment, and it gets the pages of a file
// before anybody has written into it. Only malloc's own two words in front of it have to stay.
void* take_large([[maybe_unused]] std::size_t bytes, [[maybe_unused]] const struct rlimit& limit) noexcept {
    void* block = nullptr;
#if defined(__GLIBC__)
    look();
    if (bytes > room_on_disk() || bytes > std::numeric_limits<std::ptrdiff_t>::max() - 4 * mib) return nullptr;
    auto raised = limit;
    raised.rlim_cur = std::min<rlim_t>(limit.rlim_cur + bytes + 2 * mib, limit.rlim_max);
    if (::setrlimit(RLIMIT_DATA, &raised) != 0) return nullptr;
    block = unseen(std::malloc(bytes));
    if (block) {
        std::size_t words[2] = {};
        auto* const start = unseen(static_cast<char*>(block)) - sizeof words;
        // Only behind the beginning of a page: then the words can be read, whatever malloc this process has.
        if (address(start) % page() == 0) std::memcpy(words, start, sizeof words);
        // The size of the whole mapping, and a bit that says that it is one.
        const auto whole = words[1] & ~std::size_t{7};
        const bool alone = (words[1] & 2) && whole % page() == 0 && whole > bytes;
        const int file = alone ? file_of(whole) : -1;
        if (file >= 0 && map_over(file, address(start), whole, 0)) {
            std::memcpy(start, words, sizeof words);
            books.moved.bytes += whole;
            ++books.moved.times;
        } else {
            std::free(block);
            block = nullptr;
        }
        if (file >= 0) ::close(file);
    }
    ::setrlimit(RLIMIT_DATA, &limit);
#endif
    return block;
}

std::size_t room_for(std::size_t wanted) noexcept {
    struct rlimit limit{};
    if (!may_move(limit)) return 0;
    const Work work;
    return has_a_disk() ? move_heap(wanted) : 0;
}

// Nothing could go. A limit that nobody has asked for doesn't end a program that could go on without it. But
// where the disk is full too, there is no room anywhere.
bool lift() noexcept {
    struct rlimit limit{};
    if (full || !own.exchange(false) || ::getrlimit(RLIMIT_DATA, &limit) != 0) return false;
    limit.rlim_cur = std::min<rlim_t>(former, limit.rlim_max);
    back = ::setrlimit(RLIMIT_DATA, &limit) == 0;
    return back;
}

// malloc has refused: whether it is worth asking again.
bool relieve() noexcept { return room_for(enough) != 0 || lift(); }

// The C++ library makes texts by itself, and where something else has brought it along it asks its own
// operator new. That one calls this when malloc has refused, and asks malloc again behind it.
void more_room() {
    if (!relieve()) throw std::bad_alloc();
}

} // namespace

void HeapFiles::place(const std::string& folder) noexcept {
    if (!folder.empty() && folder.size() < sizeof books.folder) std::strcpy(books.folder, folder.c_str());
    books.place = Books::unasked;
}

bool HeapFiles::possible(const std::string& folder) noexcept {
    if (!one_thread() || books.at_work) return false;
    place(folder);
    const Work work;
    return has_a_disk();
}
HeapFiles::Place HeapFiles::found() noexcept { return {books.folder, room_on_disk()}; }

void HeapFiles::own_limit(std::uint64_t before) noexcept {
    former = before;
    back = false;
    own = true;
    limited_ = true; // C code gets room from here on, see prepare()
}
bool HeapFiles::lifted() noexcept { return back; }

HeapFiles::Moved HeapFiles::moved() noexcept { return books.moved; }

bool HeapFiles::make_room() noexcept { return relieve(); }

bool HeapFiles::make_sure(std::size_t bytes) noexcept {
    for (;;) {
        void* const block = unseen(std::malloc(bytes));
        const bool found = block != nullptr;
        std::free(block);
        if (found) return true;
        // In a run it can be the one of a program around this library, and that program keeps the count.
        const auto handler = std::get_new_handler();
        try {
            if (handler) handler();
            else if (!relieve()) return false;
        } catch (...) {
            return false; // nothing could go, and malloc refuses again
        }
    }
}

void* HeapFiles::take(std::size_t bytes) noexcept {
    struct rlimit limit{};
    void* block = nullptr;
    if (may_move(limit)) {
        const Work work;
        if (has_a_disk()) {
            // On a disk with little room one move can bring less than the heap has.
            while (move_heap(enough)) {
                block = std::malloc(bytes);
                if (block || !books.held_back) break;
            }
            if (!block && bytes >= own_pages) block = take_large(bytes, limit);
        }
    }
    if (!block && lift()) block = std::malloc(bytes);
    return block;
}

HeapFiles::Run::Run(const std::string& folder) noexcept {
    struct rlimit limit{};
    // Several runs side by side share the process, and there nothing moves.
    if (!may_move(limit) || books.in_run) return;
    here_ = books.in_run = true;
    limited_ = true; // and it stays so, for what follows a run in the same process
    place(folder);
    look();
    // With more pieces than the list holds, all of the heap counts as one that was there before.
    books.known = books.count;
    std::copy(books.found, books.found + books.count, books.before);
    books.running = books.count < std::size(books.found);
    asked_ = !std::get_new_handler();
    if (asked_) std::set_new_handler(more_room);
}

HeapFiles::Run::~Run() {
    if (!here_) return;
    if (asked_) {
        // Without it a program around this library makes the room.
        std::set_new_handler(nullptr);
        struct rlimit limit{};
        const std::size_t behind = own ? behind_own : behind_a_run;
        if (limit_of(limit) && status("VmData:") + behind > limit.rlim_cur) room_for(behind);
    }
    books.in_run = books.running = false;
}

#else

void HeapFiles::place(const std::string&) noexcept {}
bool HeapFiles::possible(const std::string&) noexcept { return false; }
HeapFiles::Place HeapFiles::found() noexcept { return {}; }
void HeapFiles::own_limit(std::uint64_t) noexcept {}
bool HeapFiles::lifted() noexcept { return false; }
HeapFiles::Moved HeapFiles::moved() noexcept { return {}; }
bool HeapFiles::make_room() noexcept { return false; }
bool HeapFiles::make_sure(std::size_t) noexcept { return true; }
void* HeapFiles::take(std::size_t) noexcept { return nullptr; }
HeapFiles::Run::Run(const std::string&) noexcept {}
HeapFiles::Run::~Run() = default;

#endif

} // namespace pineforge::detail
