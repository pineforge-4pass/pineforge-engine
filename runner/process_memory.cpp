// SPDX-License-Identifier: Apache-2.0
#include "process_memory.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <new>
#include <stdexcept>
#include <string_view>
#include <sys/resource.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#ifdef __linux__
#include <link.h>
#include <sys/auxv.h>
#endif

namespace pineforge::runner {
namespace {
// All that the program holds when it starts beside the mapped program files: its
// first heap, the tables of its libraries and the small blocks of the system. It
// counts in whole steps of this size, so that two starts of one run have the
// same number.
constexpr std::uint64_t start_step = 8 * mib;
// The usual stack of a main thread. A script can recurse as deep as before.
constexpr std::uint64_t stack_bytes = 8 * mib;
// Kept back from the run, so that a failure can still be written.
constexpr std::uint64_t reserve = 512 * kib;
// What the number of a run has above its smallest limit: free room for what the
// script makes up, and more for the engine's stores. With the smallest stores a
// run gives the same lines, but it can take many times as long.
constexpr std::uint64_t script_room = 16 * mib, store_room = 48 * mib;
// So much the stores get above their smallest sizes, also at the smallest limit. With
// those alone they have no memory for the few rows of an open entry and of the waiting
// orders, and a run reads and writes these in its files again, dozens of times for each
// trade. The size is that of a backtest (runner/batch_memory.cpp).
constexpr std::uint64_t least_store_room = 4 * mib;
// What a container holds besides this process: the shell that waits for it and
// the system's own pages, then small files and the last block of every file.
constexpr std::uint64_t container_room = 8 * mib + 4 * mib;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// Never raises a limit that the caller has set. Returns the former one.
std::uint64_t lower(int resource, std::uint64_t bytes) {
    struct rlimit limit{};
    check(!::getrlimit(resource, &limit), "cannot read a limit of the system");
    const std::uint64_t former = limit.rlim_cur;
    limit.rlim_cur = std::min(former, bytes);
    check(!::setrlimit(resource, &limit), "cannot set a limit of the system");
    return former;
}

// The memory of the program and its libraries, from the tables in their files:
// the same for the same files, whatever else is mapped.
std::uint64_t program_files() {
    std::uint64_t bytes = 0;
#ifdef __linux__
    ::dl_iterate_phdr([](dl_phdr_info* info, std::size_t, void* total) {
        // The code that the system maps by itself is no file, and each system has its own.
        const auto system = ::getauxval(AT_SYSINFO_EHDR);
        if (system && info->dlpi_addr == system) return 0;
        const auto page = static_cast<std::uint64_t>(::getpagesize());
        for (int i = 0; i < info->dlpi_phnum; ++i) {
            const auto& piece = info->dlpi_phdr[i];
            if (piece.p_type != PT_LOAD) continue;
            const std::uint64_t first = piece.p_vaddr / page, end = (piece.p_vaddr + piece.p_memsz + page - 1) / page;
            *static_cast<std::uint64_t*>(total) += (end - first) * page;
        }
        return 0;
    }, &bytes);
#endif
    return bytes;
}

// An allocation that fails in code that may not throw reaches no handler. Its
// line is made while there is memory and written from here.
struct LastWord {
    int output = -1;
    std::string line;
    std::terminate_handler next = nullptr;
} last_word;
void write_last_word() {
    try {
        if (const auto error = std::current_exception()) std::rethrow_exception(error);
    } catch (const std::bad_alloc&) {
        for (std::string_view rest = last_word.line; !rest.empty();) {
            const auto written = ::write(last_word.output, rest.data(), rest.size());
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) break;
            rest.remove_prefix(static_cast<std::size_t>(written));
        }
        ::_exit(1);
    } catch (...) {}
    last_word.next();
}
} // namespace

std::uint64_t sum(std::initializer_list<std::uint64_t> parts) {
    std::uint64_t total = 0;
    for (const auto n : parts) total = n > UINT64_MAX - total ? UINT64_MAX : total + n;
    return total;
}

Mapped mapped() {
    std::ifstream maps("/proc/self/maps");
    if (!maps) throw std::runtime_error("counting memory without /proc/self/maps");
    Mapped result;
    for (std::string line; std::getline(maps, line);) {
        std::uint64_t start = 0, end = 0;
        char rights[5]{};
        check(std::sscanf(line.c_str(), "%" SCNx64 "-%" SCNx64 " %4s", &start, &end, rights) == 3,
              "cannot read /proc/self/maps");
        constexpr std::string_view stack = "[stack]";
        if ((rights[0] != 'r' && rights[1] != 'w') || (line.size() > stack.size() &&
             std::string_view(line).substr(line.size() - stack.size()) == stack)) continue;
        (rights[1] == 'w' && rights[3] == 'p' ? result.data : result.other) += end - start;
    }
    return result;
}

Lines count_lines(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::array<char, 64 * kib> piece;
    Lines lines;
    std::uint64_t line = 0;
    while (in.read(piece.data(), piece.size()) || in.gcount())
        for (auto at = piece.data(), end = at + in.gcount(); at != end; ++at) {
            const bool ends = *at == '\n' || *at == '\r';
            lines.count += ends && line;
            line = ends ? 0 : line + 1;
            lines.longest = std::max(lines.longest, line);
        }
    lines.count += line != 0;
    return lines;
}

std::string open_places(std::uint32_t bits) {
    constexpr const char* names[] = {"exit names", "exits on open lots", "session texts", "text patterns",
        "open lots", nullptr, "ids or comments", "waiting orders",
        "objects of the script's own types, texts in lists", "removed drawings"};
    std::string text;
    for (std::uint32_t bit = 0; bit < 32; ++bit) {
        if (!(bits >> bit & 1u)) continue;
        if (!text.empty()) text += ", ";
        if (bit < std::size(names) && names[bit]) text += names[bit];
        else text += "bit " + std::to_string(bit);
    }
    return text;
}

void ProcessMemory::count_program(std::uint64_t threads) {
    const auto now = mapped();
    const auto all = now.data + now.other, files = program_files();
    const auto held = all > files ? all - files : 0;
    program_ = files + (held / start_step + 1) * start_step + stack_bytes + threads;
}

std::uint64_t ProcessMemory::counted() const {
    std::uint64_t total = 0;
    for (const auto& part : counted_parts()) total = sum({total, part.second});
    return total;
}
// What the allocator needs on top of the blocks it hands out.
std::uint64_t ProcessMemory::spare() const { return 2 * mib + counted() / 50; }
std::uint64_t ProcessMemory::others() const { return sum({counted(), spare()}); }
std::uint64_t ProcessMemory::minimum() const { return sum({others(), smallest_stores_}); }

std::uint64_t ProcessMemory::number() const {
    return sum({others(), store_limit_.value_or(smallest_stores_ + store_room), script_room});
}
std::uint64_t ProcessMemory::container() const {
    return sum({number(), container_room, mib - 1}) / mib * mib;
}

// Of what the limit leaves above the smallest one the stores get half, or all
// but the script's room if that is more, and no less than their least room.
std::uint64_t ProcessMemory::stores() const {
    const auto left = limit() > minimum() ? limit() - minimum() : 0;
    const auto more = std::max({left / 2, left - std::min(left, script_room), moves_ ? least_store_room : 0});
    return std::min(stores_, sum({smallest_stores_, more}));
}

std::string ProcessMemory::parts(std::uint64_t stores) const {
    auto list = counted_parts();
    list.emplace_back("spare", spare());
    list.emplace_back("stores", stores);
    std::string text;
    for (const auto& [name, bytes] : list)
        text += (text.empty() ? "" : ", ") + std::string(name) + " " + std::to_string(bytes);
    return text;
}
std::string ProcessMemory::not_counted() const {
    return open_ ? "; not counted in full: " + open_places(open_) : "";
}

void ProcessMemory::admit() const {
    if (limit() >= minimum()) return;
    throw std::runtime_error("the process memory limit of " + std::to_string(limit()) + " bytes is below the " +
                             std::to_string(minimum()) + " bytes that this run needs: " + parts(smallest_stores_) +
                             "; raise --process-memory-limit" + not_counted());
}

void ProcessMemory::hold(int output, std::string last) {
    lower(RLIMIT_STACK, stack_bytes);
    // The system counts data only, so everything else is taken off first. It
    // reads a limit of 0 as no limit.
    const auto fixed = sum({mapped().other, mapped_later_, stack_bytes, reserve});
    former_data_limit_ = lower(RLIMIT_DATA, limit() > fixed ? limit() - fixed : 1);
    last_word = {output, std::move(last), std::set_terminate(write_last_word)};
}
std::string ProcessMemory::exhausted() const {
    return "the run needed more memory than its process memory limit of " + std::to_string(limit()) +
        " bytes, which was divided into " + parts(stores());
}
void ProcessMemory::give_back() const {
    struct rlimit data{};
    if (::getrlimit(RLIMIT_DATA, &data)) return;
    data.rlim_cur = std::min<std::uint64_t>(former_data_limit_, data.rlim_cur + reserve);
    ::setrlimit(RLIMIT_DATA, &data);
}

void steady_allocator() {
#ifdef __GLIBC__
    ::mallopt(M_ARENA_MAX, 1);
    ::mallopt(M_MMAP_THRESHOLD, 128 * 1024);
    ::mallopt(M_TRIM_THRESHOLD, 128 * 1024);
#endif
}
} // namespace pineforge::runner
