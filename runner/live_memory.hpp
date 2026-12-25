// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "process_memory.hpp"
#include "stored_pipe.hpp"
#include <pineforge/memory_plan.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace pineforge::live {

// What a live run consists of, as far as its memory goes.
struct LiveRun {
    std::string history;         // the bar file it starts from
    std::size_t history_limit = 0; // of its bytes
    std::string folder;          // on a disk, for a history that comes through a pipe; empty without one
    bool native = false;         // a native module, which keeps no bars
    bool status_file = false;
    bool sender = false;         // the threads that send orders and read the control directory
    std::uint64_t receivers = 0; // of orders
    std::uint64_t at_once = 0;   // orders on their way to one receiver at a time
    bool feed_url = false;
    bool feed_snapshots = false; // the feed comes whole with every request
};

// The parts of one live run. None of them grows with the trades, the inputs or
// the time that the run takes.
class LiveMemory final : public runner::ProcessMemory {
public:
    // Make it with the library loaded and before the first bar is read. The
    // bar file is counted without keeping a bar.
    LiveMemory(const LiveRun& run, std::optional<std::uint64_t> limit,
               std::optional<std::uint64_t> store_limit);
    std::int64_t bars() const;
    // Where the history is to be read: the bar file, or the file that keeps its pipe. A start
    // that begins again reads it once more. Behind that nobody needs it, and the disk gets the
    // room of the kept one back.
    const std::string& history() const { return history_; }
    void forget_history() { pipe_.close(); }
    // The engine's answer for these bars and for one bar more. Asked twice,
    // the larger number stays.
    void add(const pf_memory_plan_v1& plan, const pf_memory_plan_v1& next_bar);
    std::uint64_t smallest_stores() const { return smallest_stores_; }
    // The parts and the number of this run, as one line of JSON.
    std::string document() const;

    // Looks for a disk where C++ code can go on in a file when its private memory
    // is used up. The stores get more there, so ask before stores() and hold(),
    // and while the program has one thread.
    void look_for_disk(const std::string& ledger_folder);
    // Holds the process to its limit, with the last words of this program. What
    // C++ code needs beyond it goes into that file (LiveHeap). Call it while the
    // program has one thread.
    void hold();
    // Gives back the reserve that hold() kept, and tells what happened. told: the engine's
    // own words. Its sentence about names that found no room comes first.
    std::string failure(const std::string& told) const;

private:
    std::uint64_t rows_ = 0, bars_ = 0, reading_ = 0, engine_ = 0;
    std::uint64_t input_ = 0, delivery_ = 0, web_ = 0, status_ = 0;
    std::string history_;
    runner::StoredPipe pipe_;
    std::uint64_t later_threads_ = 0; // of the part "program"
    std::string folder_;              // of LiveHeap's file, empty without one
    std::optional<pf_memory_plan_v1> plan_;
    Parts counted_parts() const override;
    std::uint64_t for_c_code() const;
    // folder: the disk that had no more room, empty where that isn't why the run ends.
    std::string ending(const std::string& told, const std::string& folder) const;
};

// For a total for the engine's stores that the engine has refused with this text: the smallest one,
// which stands there, when the total is below it. Says so on standard error. Else 0.
std::uint64_t smallest_total(std::uint64_t bytes, const char* refusal);

// Gives every later thread the stack that LiveMemory counts for it.
void steady_threads();

} // namespace pineforge::live
