// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "batch.hpp"
#include <pineforge/memory_plan.h>

namespace pineforge::batch {
// Read from a handle that has the settings of the run and never runs.
struct EngineMemory {
    std::optional<pf_memory_plan_v1> plan; // none: this library cannot count it
    std::uint64_t series = 0;              // recorded output columns
    std::uint64_t text = 0;                // bytes of its settings and output lists
};

// The memory one process needs for one run, part by part. Every part is an
// upper number in bytes. The bar files are counted without keeping a bar.
class ProcessMemory {
    std::uint64_t program_ = 0, bars_ = 0, reading_ = 0, engine_ = 0, outputs_ = 0, report_ = 0;
    std::uint64_t stores_ = 0, smallest_stores_ = 0, chart_rows_ = 0, text_ = 0, stack_ = 0;
    std::optional<std::uint64_t> limit_, store_limit_;
    std::optional<pf_memory_plan_v1> plan_;
    bool recorded_, held_ = false;
    std::uint64_t counted() const; // the six parts from program to report
    std::uint64_t spare() const;
    std::uint64_t others() const;  // every part but the engine's stores
    std::uint64_t minimum() const;
    string parts(std::uint64_t stores) const;
    string exhausted() const;
public:
    // Make it with the library loaded and before the first bar is read.
    ProcessMemory(const Options& o, const Inputs& in);
    int64_t chart_rows() const { return static_cast<int64_t>(chart_rows_); }
    // Asked twice, the larger number stays.
    void add(const EngineMemory& engine);
    std::optional<std::uint64_t> smallest_stores() const;
    Value document() const;

    // Refuses a limit below the smallest one for this run.
    void admit() const;
    // What the limit leaves to the engine's stores.
    std::uint64_t stores() const;
    // From here on the system refuses this process what lies above the limit.
    void hold(int output);
    bool held() const { return held_; }
    // Gives back the reserve that hold() kept, and tells what happened.
    Failure failure() const;
};

// Freed blocks go back to the system instead of staying in the process.
void steady_allocator();
// The digest of a file that is never held as a whole.
string file_sha(const string& path);
} // namespace pineforge::batch
