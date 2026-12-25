// SPDX-License-Identifier: Apache-2.0
// The blocks of C++ code in a live run with a limit: private memory as far as it goes, then a file. Four threads
// take blocks of all sizes and give them back to each other, no byte is lost, and behind them the private part
// is one piece again. C code finds the rest of the limit however much C++ code has taken. In a small container
// new pages go to the disk while they are few, and somebody looks after those that are changed later. Behind a
// full disk C++ code gets what is left of the limit, and only then std::bad_alloc, never a signal. The file never
// fills the disk itself, where others need room too. A disk that has lost a page ends the program, whatever asked
// for memory.
#include "live_heap.hpp"

#include <pineforge/detail/heap_files.hpp>
#include <pineforge/detail/waiting_pages.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <list>
#include <new>
#include <stdexcept>
#include <string>
#include <sys/inotify.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

// The system's own calls, but for a disk that loses a page.
std::atomic<bool> loses{false};
extern "C" int sync_file_range(int file, off64_t from, off64_t bytes, unsigned int how) {
    if (!loses) return static_cast<int>(::syscall(SYS_sync_file_range, file, from, bytes, how));
    errno = EIO;
    return -1;
}
extern "C" int fdatasync(int file) {
    if (!loses) return static_cast<int>(::syscall(SYS_fdatasync, file));
    errno = EIO;
    return -1;
}
// The system's own answer, or a disk that has so much free room beside this file.
std::atomic<std::size_t> free_room{0};
extern "C" int fstatvfs(int file, struct statvfs* disk) noexcept {
    struct statfs found{};
    struct stat info{};
    if (::fstatfs(file, &found) != 0 || ::fstat(file, &info) != 0) return -1;
    *disk = {};
    disk->f_bsize = static_cast<unsigned long>(found.f_bsize);
    disk->f_blocks = found.f_blocks;
    disk->f_frsize = free_room ? 1 : static_cast<unsigned long>(found.f_frsize);
    disk->f_bavail = free_room ? free_room - static_cast<std::size_t>(info.st_size) : found.f_bavail;
    return 0;
}

namespace {
using pineforge::detail::HeapFiles;
using pineforge::detail::WaitingPages;
using pineforge::live::LiveHeap;
constexpr std::size_t kib = 1024, mib = 1024 * kib;

// It takes no memory while all is well.
void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

void start(std::size_t private_bytes) {
    const auto files = HeapFiles::found();
    require(LiveHeap::start(private_bytes, files.folder, files.bytes), "the heap does not start");
}

void limit(int resource, std::size_t bytes) {
    struct rlimit now{};
    require(::getrlimit(resource, &now) == 0, "NOT COMPARED: no limit of the system");
    now.rlim_cur = bytes;
    require(::setrlimit(resource, &now) == 0, "NOT COMPARED: the system sets no limit");
}

// The private memory of this process, as the system counts it for the limit.
std::size_t private_bytes() {
    std::ifstream status("/proc/self/status");
    for (std::string word; status >> word;) {
        std::size_t found = 0;
        if (word == "VmData:" && status >> found) return found * kib;
    }
    throw std::runtime_error("NOT COMPARED: the system does not say what this process has");
}

// A row of numbers that is the same for the same start.
struct Numbers {
    std::uint64_t state;
    std::uint64_t next() {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        return state * 0x2545F4914F6CDD1Dull;
    }
};

// Its words say which block it is and where in it they stand, so a lost byte shows, and a place that two have got.
struct Filled {
    char* at = nullptr;
    std::size_t bytes = 0;
    std::uint64_t name = 0;

    Filled() = default;
    explicit Filled(Numbers& numbers) {
        const auto kind = numbers.next() % 1000;
        const std::size_t most = kind < 700 ? 256 : kind < 900 ? 4 * kib : kind < 998 ? 32 * kib : 2 * mib;
        bytes = numbers.next() % (most + 1);
        name = numbers.next();
        at = static_cast<char*>(::operator new(bytes));
        require(reinterpret_cast<std::uintptr_t>(at) % __STDCPP_DEFAULT_NEW_ALIGNMENT__ == 0, "a block lies askew");
        each_word([](char* place, const void* word, std::size_t size) { std::memcpy(place, word, size); });
    }
    void give() {
        each_word([](const char* place, const void* word, std::size_t size) {
            require(std::memcmp(place, word, size) == 0, "a byte of a block has changed");
        });
        ::operator delete(at);
        *this = Filled();
    }

private:
    template<class Visit>
    void each_word(Visit visit) const {
        for (std::size_t place = 0; place < bytes; place += 8) {
            const std::uint64_t word = (name + place) * 0x9E3779B97F4A7C15ull;
            visit(at + place, &word, std::min<std::size_t>(8, bytes - place));
        }
    }
};

void threads_share_it() {
    start(2 * mib);
    void* const lowest = ::operator new(1);
    const auto first = reinterpret_cast<std::uintptr_t>(lowest);
    ::operator delete(lowest);
    std::array<std::atomic<Filled*>, 64> post{};
    std::array<std::thread, 4> threads;
    std::uint64_t seed = 0;
    for (auto& thread : threads)
        thread = std::thread([&post, numbers = Numbers{++seed * 0x9E3779B97F4A7C15ull}]() mutable {
            std::vector<Filled> mine(500);
            for (int i = 0; i < 100'000; ++i) {
                auto& block = mine[numbers.next() % mine.size()];
                if (block.at && numbers.next() % 4 == 0) { // another thread gives this one back
                    auto* const other = post[numbers.next() % post.size()].exchange(new Filled(block));
                    if (other) other->give();
                    delete other;
                } else if (block.at) {
                    block.give();
                }
                block = Filled(numbers);
            }
            for (auto& block : mine)
                if (block.at) block.give();
        });
    for (auto& thread : threads) thread.join();
    for (auto& slot : post) {
        auto* const last = slot.load();
        if (last) last->give();
        delete last;
    }
    const auto whole = reinterpret_cast<std::uintptr_t>(::operator new(2 * mib - 64 * kib));
    require(whole - first < 2 * mib, "the private part is in pieces, or a lost block lies in it");
}

void c_code_finds_the_rest() {
    constexpr std::size_t own = 8 * mib, rest = 8 * mib;
    limit(RLIMIT_DATA, private_bytes() + own + rest);
    start(own);
    const std::vector<std::string> texts(100'000, std::string(500, 't'));
    std::list<void*> blocks;
    for (std::size_t bytes = 0; bytes < rest * 3 / 4; bytes += 100 * kib) {
        blocks.push_back(std::malloc(100 * kib));
        require(blocks.back() != nullptr, "C code finds no room beside C++ code");
    }
    for (void* block : blocks) std::free(block);
    for (const auto& text : texts) require(text == texts.front() && text.back() == 't', "a text has changed");
}

// What this process has written into the heap's file and the disk doesn't have yet, as the system counts it.
std::size_t waiting_bytes() {
    std::ifstream maps("/proc/self/smaps");
    std::size_t found = 0;
    bool ours = false;
    for (std::string line; std::getline(maps, line);) {
        // Each mapping begins with its address, and the lines below it begin with a capital letter.
        if (line[0] < 'A' || line[0] > 'Z') ours = line.find("/pineforge-heap-") != line.npos;
        else if (ours && (line.rfind("Shared_Dirty:", 0) == 0 || line.rfind("Private_Dirty:", 0) == 0))
            found += std::stoul(line.substr(line.find(':') + 1));
    }
    return found * kib;
}

// The folder in which the system shows this program a container of 64 MiB, and the two files in it.
char group[] = "live-heap-XXXXXX", max_file[] = "live-heap-XXXXXX/memory.max",
     stat_file[] = "live-heap-XXXXXX/memory.stat";
void leave_container() {
    ::unlink(max_file);
    ::unlink(stat_file);
    ::rmdir(group);
}
void in_a_container() {
    require(::mkdtemp(group) != nullptr, "NOT COMPARED: no folder for the numbers of a container");
    for (char* file : {max_file, stat_file}) std::memcpy(file, group, std::strlen(group));
    std::ofstream(max_file) << 64 * mib << '\n';
    std::ofstream(stat_file) << "anon 0\nshmem 0\nkernel 0\n";
    static WaitingPages pages(group);
    WaitingPages::of_container() = &pages;
    std::atexit(leave_container); // it goes behind the heap's thread, which begins later and reads there
}

// Nobody can take back a page that waits for the disk, so a container that such pages fill up is ended by its
// system. Here the run writes as much into its file as the container has.
void a_small_container_never_fills_up() {
    in_a_container();
    start(mib);
    std::list<std::array<char, 1000>> blocks;
    std::size_t most = 0;
    for (std::size_t i = 0; i < 64 * kib; ++i) {
        blocks.emplace_back().fill('x');
        if (i % kib == 0) most = std::max(most, waiting_bytes());
    }
    std::cout << "of 64 MiB in the file " << most / kib << " KiB waited for the disk at most\n";
    require(most > 0, "NOT COMPARED: the system does not count the pages that wait");
    require(most <= 16 * mib, "more waits for the disk than a small container has room for");
}

// A list that is written over asks for no memory, so nobody hears of it. Only the system can hold such a writer. It
// goes by a sum that is made anew when somebody reads memory.stat, and else every two seconds. To open that file
// takes some memory of the container, which can be full just then, so it is open already.
void changed_pages_are_looked_after() {
    in_a_container();
    start(mib);
    std::vector<char> list(16 * mib);
    const int seen = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    require(seen >= 0 && ::inotify_add_watch(seen, stat_file, IN_ACCESS | IN_OPEN) >= 0,
            "NOT COMPARED: the system does not say who reads a file");
    int reads = 0, opened = 0;
    const LiveHeap::Work work;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (reads < 50 && std::chrono::steady_clock::now() < end) {
        for (std::size_t at = 0; at < list.size(); at += kib) ++list[at];
        alignas(struct inotify_event) char events[4096];
        for (auto got = ::read(seen, events, sizeof events); got > 0; got = ::read(seen, events, sizeof events))
            for (const char* at = events; at < events + got; at += sizeof(struct inotify_event))
                ++(reinterpret_cast<const struct inotify_event*>(at)->mask & IN_OPEN ? opened : reads);
    }
    require(reads >= 50, "nobody reads the container's numbers while a list is written over");
    require(opened == 0, "the container's numbers are opened again for each look");
}

// The addresses into which the heap's file is mapped.
std::size_t file_bytes() {
    std::ifstream maps("/proc/self/maps");
    std::size_t found = 0;
    for (std::string line; std::getline(maps, line);) {
        if (line.find("/pineforge-heap-") == line.npos) continue;
        char* at = nullptr;
        const auto from = std::strtoull(line.c_str(), &at, 16);
        found += std::strtoull(at + 1, nullptr, 16) - from;
    }
    return found;
}

// The ledger, the report's rows and the engine's work files can lie on the same disk, and a run ends when they have
// no room. Of this disk's 80 MiB the heap leaves them 64, and C++ code gets the rest from the limit.
void a_disk_is_never_filled_up() {
    free_room = 80 * mib;
    limit(RLIMIT_DATA, private_bytes() + 40 * mib);
    start(mib);
    std::list<std::array<char, 1000>> blocks;
    for (std::size_t i = 0; i < 40 * kib; ++i) blocks.emplace_back().fill('x');
    const auto taken = file_bytes();
    require(taken > 0, "NOT COMPARED: nothing went into the file");
    require(taken <= 16 * mib && LiveHeap::refused(), "the heap takes the last room of a disk that others need");
}

// The heap keeps many addresses. Where the user has limited them (ulimit -v) they would lack elsewhere.
void a_limit_for_addresses_is_kept() {
    limit(RLIMIT_AS, 32768 * mib);
    const auto files = HeapFiles::found();
    require(!LiveHeap::start(mib, files.folder, files.bytes), "the heap takes the addresses that a user has limited");
}

void a_full_disk_is_told() {
    limit(RLIMIT_FSIZE, 32 * mib);
    limit(RLIMIT_DATA, private_bytes() + 20 * mib);
    start(mib);
    std::list<std::array<char, 1000>> blocks;
    try {
        for (;;) blocks.emplace_back().fill(static_cast<char>(blocks.size() % 100));
    } catch (const std::bad_alloc&) {}
    // The file takes 32 MiB of these blocks, and the limit 20.
    require(LiveHeap::refused() && blocks.size() > 47'000 && blocks.size() < 54'000,
            "C++ code gets less than the disk and the limit have, or more");
    std::size_t count = 0;
    for (const auto& block : blocks)
        require(block[0] == static_cast<char>(++count % 100) && block[999] == block[0], "a block has changed");
    blocks.pop_front();
    require(LiveHeap::holds(std::string(500, 'x').data()), "room that came back is not used");
}

// The end that a run's last words come before.
[[noreturn]] void end_by_name() {
    leave_container();
    std::_Exit(7);
}

// Code that can do without memory must not go on behind a lost page either.
void a_lost_page_ends_the_program() {
    in_a_container();
    start(mib);
    std::set_terminate(end_by_name);
    loses = true;
    for (std::size_t i = 0; i < 64 * kib; ++i) (void)::operator new(1000, std::nothrow);
}

// A list that has its room and is only written over: the program looks after it behind each input.
void a_lost_page_of_an_old_list_ends_it() {
    in_a_container();
    start(mib);
    std::vector<char> list(48 * mib);
    std::set_terminate(end_by_name);
    loses = true;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < end) {
        const LiveHeap::Work work;
        for (std::size_t at = 0; at < list.size(); at += kib) ++list[at];
    }
}

// Each scene has a process of its own, because the heap starts once in each.
bool alone(void (*scene)(), int wanted = 0) {
    const auto child = ::fork();
    if (child == 0) {
        try {
            scene();
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            std::exit(1);
        }
        std::exit(0);
    }
    int end = 0;
    require(child > 0 && ::waitpid(child, &end, 0) == child, "NOT COMPARED: no process for a scene");
    if (WIFSIGNALED(end)) std::cerr << "FAIL: a scene ended by signal " << WTERMSIG(end) << '\n';
    return WIFEXITED(end) && WEXITSTATUS(end) == wanted;
}
} // namespace

int main() try {
    require(HeapFiles::possible(""), "NOT COMPARED: no folder for work files lies on a disk here");
    bool good = true;
    for (const auto scene : {threads_share_it, c_code_finds_the_rest, a_small_container_never_fills_up,
                             changed_pages_are_looked_after, a_full_disk_is_told, a_disk_is_never_filled_up,
                             a_limit_for_addresses_is_kept})
        good &= alone(scene);
    for (const auto scene : {a_lost_page_ends_the_program, a_lost_page_of_an_old_list_ends_it}) {
        if (alone(scene, 7)) continue;
        std::cerr << "FAIL: a program goes on behind a lost page\n";
        good = false;
    }
    return good ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
