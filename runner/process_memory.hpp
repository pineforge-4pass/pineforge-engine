// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::runner {
constexpr std::uint64_t kib = 1024, mib = 1024 * kib;

// Stays at the largest number instead of starting again at zero.
std::uint64_t sum(std::initializer_list<std::uint64_t> parts);

// The mappings of this process now. The system counts writable private memory
// as data. Every other readable mapping counts whole, also where no page of it
// is resident yet. The stack is left out: it has a limit of its own.
struct Mapped { std::uint64_t data = 0, other = 0; };
Mapped mapped();

// The lines of a text file that are not empty, and the longest one, from one
// pass in small pieces. A file that is not there has none.
struct Lines { std::uint64_t count = 0, longest = 0; };
Lines count_lines(const std::string& path);

// The bits of pf_memory_plan_v1::open_places in words: where a run can need
// more than the engine counted.
std::string open_places(std::uint32_t bits);

// The memory one process needs for one run, part by part. Every part is an
// upper number in bytes. The backtest programs have the same rules and words in
// files of their own, batch_memory.cpp and docker/run_json.py: a change belongs
// into all three.
class ProcessMemory {
public:
    using Parts = std::vector<std::pair<const char*, std::uint64_t>>;
    virtual ~ProcessMemory() = default;

    // The number of this run, and the limit that `auto` takes.
    std::uint64_t number() const;
    void set_limit(std::uint64_t limit) { limit_ = limit; }
    // The memory of a container that runs nothing else and has a disk for its
    // files, in whole MiB.
    std::uint64_t container() const;

    // Refuses a limit below the smallest one for this run.
    void admit() const;
    // What the limit leaves to the engine's stores. Without a limit it is what
    // the number leaves.
    std::uint64_t stores() const;
    // From here on the system refuses this process what lies above the limit.
    // last: what is written to output when an allocation fails in code that
    // may not throw.
    void hold(int output, std::string last);
    std::string exhausted() const;
    // Gives back the reserve that hold() kept, so that the end can be written.
    void give_back() const;

protected:
    std::optional<std::uint64_t> limit_, store_limit_;
    std::uint64_t program_ = 0;
    // stores_: what the engine's stores may take at most, which is their own
    // limit, or else the sum of their default sizes.
    std::uint64_t stores_ = 0, smallest_stores_ = 0;
    // Counted in a part, mapped after hold(), and no data for the system.
    std::uint64_t mapped_later_ = 0;
    std::uint32_t open_ = 0; // where the engine did not count in full
    // What has no room under the limit goes to a file, and the caller has set
    // no number for the files of the run.
    bool moves_ = false;

    // store_limit: the one that was given for the engine's stores alone.
    ProcessMemory(std::optional<std::uint64_t> limit, std::optional<std::uint64_t> store_limit)
        : limit_(limit), store_limit_(store_limit) {}
    // Every part of this program but the spare and the stores, in their order.
    virtual Parts counted_parts() const = 0;
    // The program with its libraries, and its stack. threads: the stacks of
    // later threads.
    void count_program(std::uint64_t threads = 0);
    std::uint64_t counted() const;
    std::uint64_t spare() const;
    std::uint64_t others() const;  // every part but the engine's stores
    std::uint64_t minimum() const;
    // The last words of both sentences, where the engine has something to say.
    std::string not_counted() const;

private:
    std::uint64_t former_data_limit_ = 0; // of the system, before hold()
    std::uint64_t limit() const { return limit_.value_or(number()); }
    std::string parts(std::uint64_t stores) const;
};

// Freed blocks go back to the system instead of staying in the process.
void steady_allocator();
} // namespace pineforge::runner
