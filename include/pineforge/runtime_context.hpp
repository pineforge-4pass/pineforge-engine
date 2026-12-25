#pragma once

#include <pineforge/bar.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/series.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#define PINEFORGE_HAS_RUNTIME_CONTEXT_SERVICE_V1 1

namespace pineforge {

namespace save { class Reader; class Writer; }

struct RuntimeSubdivision {
    int ratio = 1;
    int seconds = 0;
};

struct RuntimeContextHandle {
    std::uint64_t generation = 0;
    std::uint64_t serial = 0;
    std::uint64_t owner = 0;
    friend bool operator==(RuntimeContextHandle a, RuntimeContextHandle b) noexcept {
        return a.generation == b.generation && a.serial == b.serial && a.owner == b.owner;
    }
    friend bool operator!=(RuntimeContextHandle a, RuntimeContextHandle b) noexcept {
        return !(a == b);
    }
};

// A scope, not ownership of the array. The caller promises immutable input
// until this scope ends. Its destruction revokes every service binding before
// the caller may destroy/reuse the array. Multi-entry callers keep this scope
// alive themselves, or bind an owning RuntimeHistorySource instead.
class RuntimeBatchLease {
public:
    RuntimeBatchLease(const Bar* bars, std::size_t count);
    ~RuntimeBatchLease();
    RuntimeBatchLease(const RuntimeBatchLease&) = delete;
    RuntimeBatchLease& operator=(const RuntimeBatchLease&) = delete;
private:
    struct State;
    State* state_ = nullptr;
    friend class RuntimeContextService;
};

class RuntimeHistorySource {
public:
    virtual ~RuntimeHistorySource() = default;
    virtual std::uint64_t size() const = 0;
    virtual Bar read(std::uint64_t index) const = 0;
};

struct RuntimeHistoryOptions {
    // A spill threshold, never a refusal limit. Zero uses direct spill and
    // fixed IO buffers. Neither option is read by static request machinery.
    std::size_t runtimeHistoryResidentBytes = 64u * 1024u * 1024u;
    std::optional<std::uint64_t> runtimeHistoryBudgetBytes = std::nullopt;
    // A seekable disk filesystem. A memory-backed temp directory cannot
    // satisfy the resident-memory contract. Not used where the environment
    // keeps the work files of a run in memory (PINEFORGE_WORK_FILES).
    std::string runtimeHistorySpillDirectory = ".";
};

class RuntimeHistoryBudgetExhausted : public std::runtime_error, public RunFailureInfo {
public:
    RuntimeHistoryBudgetExhausted(std::uint64_t configured,
                                  std::uint64_t used, std::uint64_t needed);
    const std::uint64_t configured, used, needed;
};

struct RuntimeHistoryUsage {
    std::uint64_t accepted = 0;
    std::uint64_t accounted_bytes = 0;
    std::uint64_t resident_bytes = 0;
    std::uint64_t spool_bytes = 0;
    std::uint64_t contexts = 0;
    // Categories include evaluator ownership, not just the history provider.
    // A false complete flag makes accounted_bytes an unusable UINT64_MAX
    // sentinel. The separate categories remain observed lower bounds.
    OwnedStorageUsage owned_storage{};
};

class RuntimeStorageObservationIncomplete : public std::runtime_error, public RunFailureInfo {
public:
    explicit RuntimeStorageObservationIncomplete(OwnedStorageUsage usage);
    const OwnedStorageUsage observation;
};

struct RuntimeContextEvent {
    Bar bar{};
    std::uint64_t index = 0;
    // Exclusive accepted-input frontier of THIS callback. A nested request
    // must not read beyond it, even while its parent is catching up, unless a
    // RuntimeCallerScope stands for the bar that the parent gives out.
    std::uint64_t frontier = 0;
    // False: the caller of a RuntimeCallerScope asks, and all of its rows have
    // been given. `bar` is empty and `index` is the frontier.
    bool has_row = true;
};

class RuntimeContextService;
class RuntimeContextEvaluator {
public:
    virtual ~RuntimeContextEvaluator() = default;
    virtual void consume(RuntimeContextService&, RuntimeContextHandle,
                         const RuntimeContextEvent&) = 0;
    // Includes the concrete object and actual owned allocations, including
    // unused capacity and backing. Incomplete observations return UINT64_MAX.
    virtual std::uint64_t storage_bytes() const noexcept = 0;
    // Compose all evaluators into ONE observation to count shared ownership
    // once across contexts. Legacy scalar reporters cannot establish that
    // identity contract and stay explicitly incomplete under a hard budget.
    virtual void observe_owned_storage(OwnedStorage& out) const noexcept {
        out.incomplete(OwnedStorageUnsupported::legacy_evaluator);
    }
    // For a run that is saved and loaded whole (pineforge/save/run.hpp): all that this
    // evaluator keeps from one row to the next. The same bytes go into the state number of
    // the run. False says that the class does not tell; such a run comes back by playing its
    // inputs again.
    virtual bool save_state(save::Writer&) const { return false; }
};

struct RuntimeContextKey {
    std::uint64_t template_id = 0;
    std::string semantic_arguments;
    RuntimeContextHandle enclosing{};
};

// Provider-neutral contexts. No legacy subscription ids, Pine values or
// registry references cross this interface. Handles survive new registrations;
// reset/end_run invalidate them. One service belongs to one execution thread.
class RuntimeContextService {
public:
    using Factory = std::function<std::unique_ptr<RuntimeContextEvaluator>()>;
    RuntimeContextService();
    ~RuntimeContextService();
    RuntimeContextService(const RuntimeContextService&);             // policy only
    RuntimeContextService& operator=(const RuntimeContextService&);  // policy only

    void configure(RuntimeHistoryOptions);
    void enable_history();
    bool history_enabled() const noexcept;
    void reset();
    void end_run() noexcept;
    void bind_batch(const RuntimeBatchLease&);
    void bind_source(std::shared_ptr<const RuntimeHistorySource>);
    void begin_live();
    void accept_batch(std::uint64_t exclusive_frontier);
    void append_live(const Bar&);
    std::uint64_t accepted_frontier() const noexcept;
    std::uint64_t callback_frontier() const noexcept;
    std::uint64_t frontier_before(std::int64_t exclusive_time_ms) const;
    // A row that is accepted or that the running caller reads ahead, or none.
    std::optional<Bar> row(std::uint64_t index) const;
    // Hands out the accepted rows from this one on.
    void each_row(std::uint64_t first, const std::function<void(const Bar&)>& take) const;
    RuntimeContextHandle active_context() const noexcept;
    // The template_id of the key whose evaluator is being built, or none.
    std::optional<std::uint64_t> creating_template() const noexcept;

    RuntimeContextHandle get_or_create(const RuntimeContextKey&, const Factory&);
    void advance(RuntimeContextHandle, std::uint64_t exclusive_frontier);
    RuntimeContextEvaluator& published(RuntimeContextHandle);
    void release(RuntimeContextHandle);
    RuntimeHistoryUsage usage() const noexcept;

    // All contexts but not the rows, for a run that is saved between two inputs. False where a
    // context does not tell what it keeps.
    bool save_contexts(save::Writer&) const;
    // Makes them again, once the same rows are there. `build` gets the template_id of a key and
    // makes the evaluator anew from what its save_state has written.
    using Build = std::function<std::unique_ptr<RuntimeContextEvaluator>(std::uint64_t, save::Reader&)>;
    void load_contexts(save::Reader&, const Build& build);
    // One number for the live rows and for all that save_contexts writes, for the state number
    // of the run. None where the history is not enabled or the contexts can't be saved.
    std::optional<std::uint64_t> state_number() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    Impl& impl();
    friend class RuntimeCallerScope;
};

// A bar whose expression asks for contexts: one of a caller outside the service, such
// as an expression that was registered before the run, or one that a context gives out
// during its replay. While the scope lives, a context asked for outside a replay belongs
// to `caller`, which is not zero, and is shared with no other caller. Inside a replay it
// belongs to the context that replays. Each time the bar asks, one event without a row
// follows the rows: it can begin or end where no row does. It can have other rows than
// those that the replay has given so far, so it reads every accepted one, and
// frontier_before() finds its last. A caller that reads ahead also reads the rows of the
// bound batch or source that are not accepted yet: its bar is given out before its last
// row. A live history has none. A row that was read for one bar of a caller stays read for
// its later ones, also where such a bar ends ahead of that row.
class RuntimeCallerScope {
public:
    RuntimeCallerScope(RuntimeContextService&, std::uint64_t caller, bool reads_ahead);
    ~RuntimeCallerScope();
    RuntimeCallerScope(const RuntimeCallerScope&) = delete;
    RuntimeCallerScope& operator=(const RuntimeCallerScope&) = delete;
private:
    RuntimeContextService& service_;
    std::uint64_t previous_caller_ = 0;
    std::uint64_t previous_ahead_ = 0;
    RuntimeContextHandle previous_within_{};
};

} // namespace pineforge
