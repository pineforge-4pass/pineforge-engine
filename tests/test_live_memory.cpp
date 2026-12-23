// SPDX-License-Identifier: Apache-2.0
// The allocator of the tables that a run keeps alive. A container is as large
// with it as without, the run's number is what the tables hold on the heap, and
// each block goes back to the run it came from. Above the run's limit a block lies
// in its work file: on a disk, or in the one area that a closed profile has. Long names
// stay on the heap and take their room from the tables.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#define PINEFORGE_TEST_ALLOCATION_CENSUS
#include "global_allocation_replacement.hpp"
#include "kept_pages.hpp"
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/scratch_file.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <thread>
#include <type_traits>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__linux__)
// The two system calls behind a block in the file. Each error comes once.
namespace system_calls {
int next_space_error = 0, next_map_error = 0;
std::size_t maps = 0;
}
extern "C" int __real_fallocate(int fd, int mode, off_t offset, off_t length);
extern "C" void* __real_mmap(void* address, std::size_t length, int protection,
                             int flags, int fd, off_t offset);
extern "C" int __wrap_fallocate(int fd, int mode, off_t offset, off_t length) {
    if (const int error = std::exchange(system_calls::next_space_error, 0)) {
        errno = error;
        return -1;
    }
    return __real_fallocate(fd, mode, offset, length);
}
extern "C" void* __wrap_mmap(void* address, std::size_t length, int protection,
                             int flags, int fd, off_t offset) {
    ++system_calls::maps;
    if (const int error = std::exchange(system_calls::next_map_error, 0)) {
        errno = error;
        return MAP_FAILED;
    }
    return __real_mmap(address, length, protection, flags, fd, offset);
}
#endif

namespace {
namespace heap = global_allocation;
using pineforge::RunFailureCode;
using pineforge::RunFailureInfo;
using pineforge::detail::Live;
using pineforge::detail::LiveMemory;
using pineforge::detail::ScratchArena;
using pineforge::detail::ScratchRun;
using pineforge::detail::StoreMemory;

template<class T>
using Table = std::vector<T, Live<T>>;
using Text = std::basic_string<char, std::char_traits<char>, Live<char>>;
using Names = std::map<int, Text, std::less<int>, Live<std::pair<const int, Text>>>;
using Index = std::unordered_map<int, int, std::hash<int>, std::equal_to<int>,
                                 Live<std::pair<const int, int>>>;
struct Branch { Table<Branch> below; }; // a table of its own type, still incomplete here

static_assert(std::is_empty_v<Live<int>> && std::allocator_traits<Live<int>>::is_always_equal::value);
static_assert(std::is_same_v<std::allocator_traits<Live<int>>::rebind_alloc<double>, Live<double>>);
static_assert(sizeof(Table<int>) == sizeof(std::vector<int>));
static_assert(sizeof(Text) == sizeof(std::string));
static_assert(sizeof(Names) == sizeof(std::map<int, std::string>));
static_assert(sizeof(Index) == sizeof(std::unordered_map<int, int>));
static_assert(sizeof(Branch) == sizeof(std::vector<Branch>));
static_assert(std::is_nothrow_move_constructible_v<Table<int>>
              && std::is_nothrow_move_assignable_v<Table<int>>
              && std::is_nothrow_swappable_v<Table<int>>);

constexpr std::size_t segment = 1024 * 1024; // the file is mapped in steps of this size
constexpr std::size_t bookkeeping = 16 * 1024; // on the heap, for a few of them

void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

// Only what the work takes is recorded. What goes back counts at any time.
template<class Work>
void recorded(Work work) {
    struct Recording {
        Recording() { heap::recording = true; }
        ~Recording() { heap::recording = false; }
    } const recording;
    work();
}

template<class T>
void drop(Table<T>& table) { Table<T>().swap(table); }

template<class T>
std::size_t block(const Table<T>& table) {
    return table.capacity() ? table.capacity() * sizeof(T) + LiveMemory::head_bytes : 0;
}

std::size_t held() { return LiveMemory::current()->held(); }
std::size_t mapped() { return LiveMemory::current()->mapped(); }

std::shared_ptr<ScratchRun> run_with(LiveMemory::Limits limits, std::shared_ptr<StoreMemory> stores = {}) {
    return std::make_shared<ScratchRun>(0, std::string(), std::size_t{0}, std::move(stores), limits);
}

void nothing_left(const char* why) { require(heap::live_blocks == 0 && heap::live_bytes == 0, why); }

// The one area of a closed profile. The file behind it stays empty until it is used.
struct Area {
    explicit Area(std::uint64_t bytes) {
        require(file && ::ftruncate(::fileno(file), static_cast<off_t>(bytes)) == 0, "no file for an area");
        ScratchArena::attach(::fileno(file), bytes);
    }
    ~Area() {
        ScratchArena::detach();
        std::fclose(file);
    }
    std::FILE* file = std::tmpfile();
};

// Copies, moves and all kinds of growth, compared with plain vectors.
void random_tables(const std::shared_ptr<ScratchRun>& run) {
    LiveMemory* living = nullptr;
    {
        const ScratchRun::Scope scope(run);
        living = LiveMemory::current();
        require((living != nullptr) == (run != nullptr), "only a run counts");
        const auto limit = living ? living->limit() : LiveMemory::default_limit;
        const bool all_fit = limit == LiveMemory::default_limit;

        constexpr std::size_t count = 12;
        std::array<Table<std::uint64_t>, count> tables;
        std::array<std::vector<std::uint64_t>, count> expected;
        std::mt19937 random(7);
        recorded([&] { tables[0].reserve(1); });
        const auto own = heap::live_bytes - block(tables[0]); // the count itself, in a run
        require(!all_fit || (own != 0) == (living != nullptr), "a block outside a run has no count");

        for (int step = 0; step < 4000; ++step) {
            const std::size_t a = random() % count, b = random() % count;
            auto& table = tables[a];
            auto& plain = expected[a];
            const std::size_t extra = random() % 300;
            const std::uint64_t value = random();
            const std::size_t from = plain.empty() ? 0 : random() % plain.size();
            switch (random() % 7) {
            case 0:
                recorded([&] { for (std::size_t i = 0; i < extra; ++i) table.push_back(value + i); });
                for (std::size_t i = 0; i < extra; ++i) plain.push_back(value + i);
                break;
            case 1:
                recorded([&] { table = tables[b]; });
                plain = expected[b];
                break;
            case 2:
                if (a == b) break;
                recorded([&] { table = std::move(tables[b]); });
                plain = expected[b];
                tables[b].clear();
                expected[b].clear();
                break;
            case 3:
                table.swap(tables[b]);
                plain.swap(expected[b]);
                break;
            case 4:
                drop(table);
                plain.clear();
                break;
            case 5:
                table.erase(table.begin() + static_cast<std::ptrdiff_t>(from), table.end());
                plain.erase(plain.begin() + static_cast<std::ptrdiff_t>(from), plain.end());
                break;
            default:
                recorded([&] { table.insert(table.begin() + static_cast<std::ptrdiff_t>(from), extra, value); });
                plain.insert(plain.begin() + static_cast<std::ptrdiff_t>(from), extra, value);
                break;
            }
            std::size_t bytes = 0;
            for (std::size_t i = 0; i < count; ++i) {
                bytes += block(tables[i]);
                require(tables[i].size() == expected[i].size()
                        && std::equal(tables[i].begin(), tables[i].end(), expected[i].begin()),
                        "a table differs from a plain vector");
            }
            if (all_fit) {
                require(heap::live_bytes == bytes + own, "the tables hold another number of bytes than their blocks");
                require(!living || (living->held() == bytes && living->mapped() == 0),
                        "the run's number is not what its tables hold, or a block below the limit lies in the file");
            } else {
                require(living->held() <= limit && heap::live_bytes <= living->held() + bookkeeping,
                        "the tables hold more on the heap than the limit");
                require(bytes - living->held() <= living->mapped(), "a block lies neither on the heap nor in the file");
            }
        }
        for (auto& table : tables) drop(table);
        require(!living || (living->held() == 0 && living->mapped() <= segment), "bytes stay counted without a table");
    }
    require(!living || living->mapped() == 0, "an empty part of the file stays mapped after the run's work");
}

// The other containers, a text among them, and the alignment of a block.
void other_containers(std::size_t limit) {
    const bool counted = limit != 0;
    const ScratchRun::Scope scope(run_with(limit));
    require(held() == 0, "a new run holds bytes");
    Text text;
    recorded([&] { text.assign(15, 'a'); });
    require(held() == 0 && heap::live_blocks == 0, "a short text takes a block");
    recorded([&] { text.assign(100, 'b'); });
    require(held() == (counted ? text.capacity() + 1 + LiveMemory::head_bytes : 0), "a long text is not counted");
    const auto own = heap::live_bytes - held();

    Names names;
    Index index;
    Table<Branch> tree;
    Table<long double> wide;
    recorded([&] {
        for (int i = 0; i < 500; ++i) {
            names.emplace(i, Text(static_cast<std::size_t>(i), 'c'));
            index.emplace(i, 2 * i);
            tree.emplace_back().below.resize(3);
            wide.push_back(i);
        }
    });
    require(counted ? heap::live_bytes == held() + own : heap::live_bytes <= bookkeeping,
            "a map or an inner table is not counted");
    require(names.at(499) == Text(499, 'c') && index.at(499) == 998 && tree[499].below.size() == 3,
            "a container lost its rows");
    require(reinterpret_cast<std::uintptr_t>(wide.data()) % alignof(std::max_align_t) == 0,
            "a block lost its alignment");

    names.clear();
    Index().swap(index);
    drop(tree);
    drop(wide);
    Text().swap(text);
    require(held() == 0 && mapped() <= segment && (!counted || heap::live_bytes == own),
            "a map or an inner table stays counted");
}

// A caller may keep a copy. Its block goes back to the run it came from, not to
// the one at work, and the count of a run that is over ends with its last block.
void outlive_the_run() {
    Table<int> kept, other;
    Names names;
    auto first = std::make_shared<ScratchRun>(0);
    std::size_t own = 0; // the count itself
    {
        const ScratchRun::Scope scope(first);
        recorded([&] {
            kept.assign(1000, 7);
            other.assign(1000, 9);
            names.emplace(1, Text(100, 'a'));
        });
        own = heap::live_bytes - held();
    }
    require(LiveMemory::current() == nullptr, "a run counts after its scope");
    {
        const ScratchRun::Scope scope(std::make_shared<ScratchRun>(0));
        drop(other);
        require(held() == 0, "a block went to another run");
        const ScratchRun::Scope inner(first);
        require(held() > block(kept) && heap::live_bytes == held() + own,
                "a block did not go back to its run");
    }
    first.reset();
    require(heap::live_blocks != 0 && kept == Table<int>(1000, 7) && names.at(1) == Text(100, 'a'),
            "a copy ended with its run");
    kept.push_back(8); // grows outside a run
    require(kept.size() == 1001 && kept.back() == 8 && kept.front() == 7, "a copy lost its rows");
    names.clear();
    nothing_left("a block of a run that is over, or its count, stays");
}

// Another thread gives blocks back, while the run is at work and when it is over.
void second_thread() {
    std::array<Table<int>, 200> tables;
    const auto give_back = [&](std::size_t from, std::size_t to) {
        std::thread([&] { while (from < to) drop(tables[from++]); }).join();
    };
    auto run = std::make_shared<ScratchRun>(0);
    {
        const ScratchRun::Scope scope(run);
        recorded([&] { for (auto& table : tables) table.resize(100); });
        require(held() == tables.size() * block(tables[0]), "the run counts another number");
        give_back(0, 50);
        require(held() == 150 * block(tables[50]), "what another thread gave back stays counted");
        for (std::size_t i = 50; i < 100; ++i) drop(tables[i]);
        require(held() == 100 * block(tables[100]), "the run lost count after another thread");
    }
    run.reset();
    give_back(100, 199);
    require(heap::live_blocks == 2, "the last block and the count have to be left");
    give_back(199, 200);
    nothing_left("the count of a run that is over stays after its last block");
}

// Memory that the system refuses leaves the number as it was.
void refused_memory() {
    const ScratchRun::Scope scope(std::make_shared<ScratchRun>(0));
    Table<int> rows;
    recorded([&] { rows.resize(10); });
    const auto before = held();
    bool refused = false;
    heap::refusing = true;
    try { rows.reserve(1000); } catch (const std::bad_alloc&) { refused = true; }
    heap::refusing = false;
    require(refused && held() == before && rows.size() == 10, "a refused block is counted");

    bool too_long = false;
    try { (void)Live<std::uint64_t>().allocate(std::numeric_limits<std::size_t>::max() / 8); }
    catch (const std::bad_array_new_length&) { too_long = true; }
    require(too_long && held() == before, "a length past the address range is taken");
}

// The question that a table with a way of its own asks, and the limit to the byte.
void room_under_the_limit() {
    require(LiveMemory::fits(std::numeric_limits<std::size_t>::max()), "there is a limit outside a run");
    const auto one = 100 * sizeof(int) + LiveMemory::head_bytes;
    const ScratchRun::Scope scope(run_with(2 * one));
    Table<int> first, second, third;
    first.reserve(100);
    require(LiveMemory::fits(one) && !LiveMemory::fits(one + 1), "the room is not the limit less what is held");
    second.reserve(100);
    require(held() == 2 * one && mapped() == 0 && !LiveMemory::fits(1), "the last block that fits is not on the heap");
    third.reserve(1);
    require(held() == 2 * one && mapped() == segment, "a block above the limit is not in the file");
    drop(third);
    std::thread([&] { drop(first); }).join();
    third.reserve(100);
    require(held() == 2 * one, "what another thread gave back makes no room");
}

// Names that lie outside their strings stay on the heap. What they take above their share
// comes off the room of the tables, and a table can make room for them.
void names_beside_the_tables() {
    require(LiveMemory::text_bytes(std::string(15, 'n')) == 0, "a name in its string takes memory");
    require(LiveMemory::text_bytes(std::string(40, 'n')) == 64, "a name of 40 characters does not take 64 bytes");
    const std::string sentence = LiveMemory::names_reason + std::string("15 characters found no room; ");
    require(LiveMemory::names_sentence("refused: " + sentence + "the rest") == sentence
                && LiveMemory::names_sentence("std::bad_alloc").empty(), "another sentence about the names");

    const auto one = 100 * sizeof(int) + LiveMemory::head_bytes;
    constexpr std::size_t share = 1000;
    {
        const ScratchRun::Scope scope(run_with(4 * one));
        require(!LiveMemory::current()->counts_names(), "a run without a share counts names");
    }
    const ScratchRun::Scope scope(run_with({4 * one, share}));
    auto& run = *LiveMemory::current();
    const auto room = [](std::size_t bytes) { return LiveMemory::fits(bytes) && !LiveMemory::fits(bytes + 1); };
    require(run.counts_names() && run.limit() == 4 * one && room(4 * one),
            "a share for names takes room from the tables");
    Table<int> first(100, 1), second(100, 2), third(100, 3);
    require(!run.counted(1), "nobody counted, and there is a count");
    run.names(share, 1);
    require(run.counted(1) && !run.counted(2) && room(one), "names within their share take room from the tables");
    run.names(share + one - 1, 2);
    require(held() == 3 * one && room(1) && !run.crowded(), "names above their share leave the tables their room");

    run.names(share + 2 * one, 3);
    require(run.crowded() && run.name_room() == share + one && !LiveMemory::fits(0), "names without room are not seen");
    make_room(first);
    require(!run.crowded() && held() == 2 * one && mapped() == segment && first == Table<int>(100, 1),
            "a table makes no room, or loses a row");
    make_room(second);
    require(held() == 2 * one, "a table leaves the heap without a need");
    // Another thread's block counts as soon as somebody asks for room.
    std::thread([&] { drop(second); }).join();
    run.names(share + 3 * one, 4);
    require(!run.crowded() && room(0) && held() == one, "what another thread gave back makes no room for names");

    run.names(share + 5 * one, 5);
    make_room(third);
    require(run.crowded() && held() == 0 && run.name_room() == share + 4 * one, "the names have another room");
    first.push_back(4); // a table still grows, in the file
    require(held() == 0 && first.back() == 4 && first.front() == 1, "a table does not grow beside the names");
    run.names(0, 6);
    require(!run.crowded() && room(4 * one), "names that are gone keep their room");
}

// The count of a run with a share for names is there from its start.
void a_share_for_nothing() {
    std::shared_ptr<ScratchRun> run;
    recorded([&] { run = run_with({LiveMemory::default_limit, 1}); });
    run.reset();
}

// Blocks of all sizes side by side in the file, given back in any order.
void all_sizes() {
    LiveMemory* living = nullptr;
    const auto run = run_with(0);
    {
        const ScratchRun::Scope scope(run);
        living = LiveMemory::current();
        std::vector<Table<unsigned char>> tables(200);
        std::mt19937 random(11);
        const auto fill = [&](std::size_t i) {
            const std::size_t most = std::size_t{1} << (random() % 22); // up to two segments
            const std::size_t bytes = 1 + random() % most;
            recorded([&] { tables[i].assign(bytes, static_cast<unsigned char>(i)); });
            require(reinterpret_cast<std::uintptr_t>(tables[i].data()) % alignof(std::max_align_t) == 0,
                    "a block in the file has no alignment");
        };
        const auto give = [&](std::size_t i) {
            require(std::all_of(tables[i].begin(), tables[i].end(),
                                [i](unsigned char byte) { return byte == static_cast<unsigned char>(i); }),
                    "two blocks in the file overlap");
            drop(tables[i]);
        };
        for (std::size_t i = 0; i < tables.size(); ++i) fill(i);
        for (int step = 0; step < 1000; ++step) {
            const std::size_t i = random() % tables.size();
            give(i);
            if (step % 4) fill(i);
        }
        require(held() == 0 && heap::live_bytes <= 4 * bookkeeping, "blocks in the file hold memory on the heap");
        // Another thread gives the first half back, while the run is at work.
        std::exception_ptr failed;
        std::thread([&] {
            try { for (std::size_t i = 0; i < tables.size() / 2; ++i) give(i); }
            catch (...) { failed = std::current_exception(); }
        }).join();
        if (failed) std::rethrow_exception(failed);
        for (std::size_t i = tables.size() / 2; i < tables.size(); ++i) give(i);
        require(living->mapped() <= segment, "the file stays mapped without a block in it");
    }
    require(living->mapped() == 0, "an empty part of the file stays mapped after the run's work");
}

// A block in the file keeps the file and its run, until the last one is back.
void outlive_the_run_in_its_file() {
    Table<int> kept, other;
    auto run = run_with(0);
    const std::weak_ptr<ScratchRun> file = run;
    {
        const ScratchRun::Scope scope(run);
        recorded([&] {
            kept.assign(1000, 7);
            other.assign(500000, 9);
        });
        require(held() == 0 && mapped() > segment, "a block is not in the file");
    }
    run.reset();
    require(!file.expired() && kept == Table<int>(1000, 7), "a copy ended with its run");
    kept.push_back(8); // grows outside a run, onto the heap
    require(kept.size() == 1001 && kept.back() == 8 && kept.front() == 7, "a copy lost its rows");
    require(!file.expired() && other.size() == 500000 && other.back() == 9, "the other copy lost its file");
    std::thread([&] { drop(other); }).join();
    require(file.expired(), "the file stays after its last block");
}

// One order that comes and goes on each bar maps the file once.
void one_order_a_bar() {
    const ScratchRun::Scope scope(run_with(0));
    Table<int> order;
    order.resize(10);
    drop(order);
    require(mapped() == segment, "an empty part of the file goes at once");
#if defined(__linux__)
    const auto before = system_calls::maps;
#endif
    for (int bar = 0; bar < 100; ++bar) {
        order.resize(10);
        drop(order);
    }
#if defined(__linux__)
    require(system_calls::maps == before, "each bar maps the file again");
#endif
}

// Up to one MiB of the file stays in memory from bar to bar. With more of it all pages
// go back when a bar is over, and the rows come again from the file.
void end_of_a_bar() {
    LiveMemory::end_bar(); // outside a run
    const ScratchRun::Scope scope(run_with(0));
    LiveMemory::end_bar(); // without a block in the file
    Table<int> small(100000, 3);
    LiveMemory::end_bar();
#if defined(__linux__)
    require(mapped() == segment && kept_pages::held(small.data()) >= small.size() * sizeof(int),
            "a small part of the file does not stay in memory");
#endif
    Table<int> large(1000000, 4);
    LiveMemory::end_bar();
#if defined(__linux__)
    require(kept_pages::stay() || (kept_pages::held(small.data()) == 0 && kept_pages::held(large.data()) == 0),
            "pages of the file stay in memory after a bar");
#endif
    require(small == Table<int>(100000, 3) && large == Table<int>(1000000, 4), "a row is lost with its page");
    large.push_back(5);
    LiveMemory::end_bar();
    require(large.size() == 1000001 && large.front() == 4 && large.back() == 5, "a table does not grow after a bar");
}

// A block that gets no space throws `Error` with the code, and the table stays as it was.
template<class Error>
void refused_space(Table<int>& rows, RunFailureCode code, const char* why) {
    const auto before = rows;
    const auto in_file = mapped();
    bool refused = false;
    try { rows.reserve(8 * segment); }
    catch (const Error& error) {
        const auto* failure = dynamic_cast<const RunFailureInfo*>(&error);
        refused = failure && failure->run_failure().code == code;
    }
    require(refused && rows == before && mapped() == in_file, why);
}

void full_area() {
    const Area area(16 * segment);
    {
        const ScratchRun::Scope scope(run_with(0));
        Table<int> rows(100, 3);
        refused_space<std::system_error>(rows, RunFailureCode::report_sink_failed,
                                         "an area without room gives another error");
        rows.resize(500000, 4);
        require(rows[99] == 3 && rows.back() == 4, "a table does not grow after a refusal");
    }
    require(ScratchArena::attached()->stats().bytes_used == 0, "a run leaves blocks in the area");
}

void limited_files() {
    ::setenv("PINEFORGE_WORK_FILE_LIMIT_BYTES", std::to_string(8 * segment).c_str(), 1);
    const auto run = run_with(0);
    ::unsetenv("PINEFORGE_WORK_FILE_LIMIT_BYTES");
    const ScratchRun::Scope scope(run);
    Table<int> rows(100, 3);
    refused_space<std::runtime_error>(rows, RunFailureCode::run_resource_quota_exceeded,
                                      "the file grows above the limit of the run's work files");
}

#if defined(__linux__)
void full_disk() {
    const auto stores = std::make_shared<StoreMemory>();
    const ScratchRun::Scope scope(run_with(0, stores));
    Table<int> rows(100, 3);
    system_calls::next_space_error = ENOSPC;
    refused_space<std::system_error>(rows, RunFailureCode::scratch_io_failed, "a full disk gives another error");
    system_calls::next_map_error = ENOMEM;
    refused_space<std::system_error>(rows, RunFailureCode::scratch_io_failed, "a refused map gives another error");
    rows.resize(500000, 4);
    require(rows[99] == 3 && rows.back() == 4 && stores->written() == 0, "a table does not grow after a refusal");

    // A file system without the call that makes space gets zeros written.
    system_calls::next_space_error = EOPNOTSUPP;
    Table<int> more(600000, 5);
    require(more.front() == 5 && more.back() == 5 && stores->written() >= more.size() * sizeof(int),
            "a file system that only writes makes no space");
}
#endif

void in_the_file() {
    for (const std::size_t limit : {std::size_t{0}, std::size_t{20000}}) {
        random_tables(run_with(limit));
        nothing_left("a run with blocks in the file leaves something behind");
    }
    other_containers(0);
    nothing_left("a map in the file leaves a block");
    all_sizes();
    nothing_left("a size leaves a block");
    outlive_the_run_in_its_file();
    nothing_left("a block that outlived its run leaves something behind");
    one_order_a_bar();
    end_of_a_bar();
}
} // namespace

int main() try {
    random_tables(nullptr);
    nothing_left("a table outside a run leaves a block");
    random_tables(std::make_shared<ScratchRun>(0));
    nothing_left("a run leaves a block or its count");
    other_containers(LiveMemory::default_limit);
    nothing_left("a map leaves a block");
    outlive_the_run();
    second_thread();
    refused_memory();
    nothing_left("a refused block leaves something behind");
    room_under_the_limit();
    names_beside_the_tables();
    a_share_for_nothing();
    nothing_left("a run without a name leaves its count");

    in_the_file();
    limited_files();
#if defined(__linux__)
    full_disk();
#endif
    {
        const Area area(128 * segment);
        in_the_file();
        require(ScratchArena::attached()->stats().bytes_used == 0, "a run leaves blocks in the area");
    }
    full_area();
    std::cout << "living memory: every block is counted, and above the limit it lies in the run's file\n";
    return 0;
} catch (const std::exception& error) {
    heap::recording = heap::refusing = false;
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
