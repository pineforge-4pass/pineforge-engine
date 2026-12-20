#pragma once

#include <pineforge/detail/pinned_bytes.hpp>

#include <cstdint>
#include <limits>

namespace pineforge::detail {

class RunCacheDiagnostics;
inline thread_local RunCacheDiagnostics* active_run_cache_diagnostics = nullptr;

// One embedded registration per allocation owner; no diagnostic allocation.
// Readers disclose actual storage, so the sink never adds a second ledger
// byte counter or charges the command slab again when the core borrows it.
class RunCacheSource {
public:
    using Reader = std::uint64_t (*)(const void*) noexcept;
    RunCacheSource(const void* owner, Reader reader) noexcept;
    // Inputs persist across runs, including a begin that fails before
    // the first host callback. The binding outlives its registration.
    struct RetainedInput {
        const void* owner;
        Reader reader;
    };
    explicit RunCacheSource(const RetainedInput& input) noexcept
        : RunCacheSource(&input, read_input) {}
    ~RunCacheSource() noexcept { detach(); }
    RunCacheSource(const RunCacheSource&) = delete;
    RunCacheSource& operator=(const RunCacheSource&) = delete;
    void allocation_bypassed() const noexcept;

private:
    friend class RunCacheDiagnostics;
    static std::uint64_t read_input(const void* context) noexcept {
        const auto& input = *static_cast<const RetainedInput*>(context);
        return input.reader(input.owner);
    }
    void detach() noexcept;
    const void* owner_;
    Reader reader_;
    RunCacheDiagnostics* sink_ = nullptr;
    RunCacheSource* next_ = nullptr;
    RunCacheSource** previous_ = nullptr;
};

// The admitted run's production accounting sink for command-cache storage
// and the ledger's fixed workspace, directory and decoded-entry pages.
// Residency is a current snapshot, not a sum of peaks or backing-file bytes.
// Failure events survive owner release and reset only at the next admission.
class RunCacheDiagnostics {
public:
    RunCacheDiagnostics() = default;
    ~RunCacheDiagnostics() noexcept { while (first_) first_->detach(); }
    RunCacheDiagnostics(const RunCacheDiagnostics&) = delete;
    RunCacheDiagnostics& operator=(const RunCacheDiagnostics&) = delete;

    void begin_run() noexcept {
        // Only retained input readers survive. The distinct reader avoids
        // adding a lifetime field to every existing embedded cache source.
        for (auto* source = first_; source;) {
            auto* next = source->next_;
            if (source->reader_ != RunCacheSource::read_input) source->detach();
            source = next;
        }
        allocation_bypass_count_ = 0;
    }
    std::uint64_t resident_bytes() const noexcept {
        std::uint64_t total = 0;
        for (const auto* source = first_; source; source = source->next_) {
            const auto bytes = source->reader_(source->owner_);
            const auto available = std::numeric_limits<std::uint64_t>::max() - total;
            total += bytes <= available ? bytes : available;
        }
        return total;
    }
    std::uint64_t allocation_bypass_count() const noexcept {
        return allocation_bypass_count_;
    }
    // Add process-wide pins once when budgeting concurrent runs. The C cache
    // getter continues to report only this run's cache owners.
    static std::uint64_t pinned_bytes() noexcept { return PinnedBytes::live(); }
    std::uint64_t budget_bytes() const noexcept {
        const auto cache = resident_bytes();
        const auto available = std::numeric_limits<std::uint64_t>::max() - cache;
        const auto pins = pinned_bytes();
        return cache + (pins < available ? pins : available);
    }

private:
    friend class RunCacheSource;
    RunCacheSource* first_ = nullptr;
    std::uint64_t allocation_bypass_count_ = 0;
};

inline RunCacheSource::RunCacheSource(const void* owner, Reader reader) noexcept
    : owner_(owner), reader_(reader), sink_(active_run_cache_diagnostics) {
    if (!sink_) return;
    next_ = sink_->first_;
    previous_ = &sink_->first_;
    if (next_) next_->previous_ = &next_;
    sink_->first_ = this;
}

inline void RunCacheSource::detach() noexcept {
    if (!sink_) return;
    *previous_ = next_;
    if (next_) next_->previous_ = previous_;
    sink_ = nullptr;
    next_ = nullptr;
    previous_ = nullptr;
}

inline void RunCacheSource::allocation_bypassed() const noexcept {
    if (sink_ && sink_->allocation_bypass_count_ != std::numeric_limits<std::uint64_t>::max())
        ++sink_->allocation_bypass_count_;
}

class RunCacheDiagnosticsScope {
public:
    explicit RunCacheDiagnosticsScope(RunCacheDiagnostics& sink) noexcept
        : previous_(active_run_cache_diagnostics) {
        active_run_cache_diagnostics = &sink;
    }
    ~RunCacheDiagnosticsScope() noexcept { active_run_cache_diagnostics = previous_; }
    RunCacheDiagnosticsScope(const RunCacheDiagnosticsScope&) = delete;
    RunCacheDiagnosticsScope& operator=(const RunCacheDiagnosticsScope&) = delete;
private:
    RunCacheDiagnostics* previous_;
};

} // namespace pineforge::detail
