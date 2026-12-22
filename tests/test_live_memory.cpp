// SPDX-License-Identifier: Apache-2.0
// The allocator of the tables that a run keeps alive. A container is as large
// with it as without, the run's number is what the tables hold on the heap, and
// each block goes back to the run it came from.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#define PINEFORGE_TEST_ALLOCATION_CENSUS
#include "global_allocation_replacement.hpp"
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/scratch_file.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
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
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
namespace heap = global_allocation;
using pineforge::detail::Live;
using pineforge::detail::LiveMemory;
using pineforge::detail::ScratchRun;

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

void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

// Only what the work takes is recorded. What goes back counts at any time.
template<class Work>
void recorded(Work work) {
    heap::recording = true;
    work();
    heap::recording = false;
}

template<class T>
void drop(Table<T>& table) { Table<T>().swap(table); }

template<class T>
std::size_t block(const Table<T>& table) {
    return table.capacity() ? table.capacity() * sizeof(T) + LiveMemory::head_bytes : 0;
}

std::size_t held() { return LiveMemory::current()->held(); }

void nothing_left(const char* why) { require(heap::live_blocks == 0 && heap::live_bytes == 0, why); }

// Copies, moves and all kinds of growth, compared with plain vectors.
void random_tables(bool in_a_run) {
    std::shared_ptr<ScratchRun> run;
    if (in_a_run) run = std::make_shared<ScratchRun>(0);
    const ScratchRun::Scope scope(run);
    require((LiveMemory::current() != nullptr) == in_a_run, "only a run counts");

    constexpr std::size_t count = 12;
    std::array<Table<std::uint64_t>, count> tables;
    std::array<std::vector<std::uint64_t>, count> expected;
    std::mt19937 random(7);
    recorded([&] { tables[0].reserve(1); });
    const auto own = heap::live_bytes - block(tables[0]); // the count itself, in a run
    require((own != 0) == in_a_run, "a block outside a run has no count");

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
        require(heap::live_bytes == bytes + own, "the tables hold another number of bytes than their blocks");
        require(!in_a_run || held() == bytes, "the run's number is not what its tables hold");
    }
    for (auto& table : tables) drop(table);
    require(!in_a_run || held() == 0, "bytes stay counted without a table");
}

// The other containers, a text among them, and the alignment of a block.
void other_containers() {
    const ScratchRun::Scope scope(std::make_shared<ScratchRun>(0));
    require(held() == 0, "a new run holds bytes");
    Text text;
    recorded([&] { text.assign(15, 'a'); });
    require(held() == 0 && heap::live_blocks == 0, "a short text takes a block");
    recorded([&] { text.assign(100, 'b'); });
    require(held() == text.capacity() + 1 + LiveMemory::head_bytes, "a long text is not counted");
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
    require(heap::live_bytes == held() + own, "a map or an inner table is not counted");
    require(names.at(499) == Text(499, 'c') && index.at(499) == 998 && tree[499].below.size() == 3,
            "a container lost its rows");
    require(reinterpret_cast<std::uintptr_t>(wide.data()) % alignof(std::max_align_t) == 0,
            "a block lost its alignment");

    names.clear();
    Index().swap(index);
    drop(tree);
    drop(wide);
    Text().swap(text);
    require(held() == 0 && heap::live_bytes == own, "a map or an inner table stays counted");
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
} // namespace

int main() try {
    random_tables(false);
    nothing_left("a table outside a run leaves a block");
    random_tables(true);
    nothing_left("a run leaves a block or its count");
    other_containers();
    nothing_left("a map leaves a block");
    outlive_the_run();
    second_thread();
    refused_memory();
    nothing_left("a refused block leaves something behind");
    std::cout << "living memory: every block is counted and goes back to its run\n";
    return 0;
} catch (const std::exception& error) {
    heap::recording = heap::refusing = false;
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
