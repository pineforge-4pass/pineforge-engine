#include <pineforge/runtime_context.hpp>
#include <pineforge/detail/id_pair_store.hpp>
#include <pineforge/detail/scratch_directory.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/save/value.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/vfs.h>
#endif
#if !defined(NDEBUG)
#include "runtime_context_test_hook.hpp"
#endif

namespace pineforge {

// The visited set belongs to the observer, never to an allocator in the
// measured graph. Keys are process-local, exact address/type pairs. The
// fixed scratch index compares all bytes even on a hash collision.
struct OwnedStorage::IdentityStore {
    detail::IdPairStore<std::uint64_t> seen;
    bool insert(Identity id) {
        const std::uintptr_t words[] = {reinterpret_cast<std::uintptr_t>(id.address),
                                        reinterpret_cast<std::uintptr_t>(id.kind)};
        const std::string_view key(reinterpret_cast<const char*>(words),sizeof(words));
        if (seen.lookup(key)) return false;
        return seen.insert_or_assign(key,1);
    }
};

bool OwnedStorage::claim_spilled(Identity identity) {
    if (!spilled_ || !spilled_.unique()) {
        auto copy = std::make_shared<IdentityStore>();
        if (spilled_) {
            // A copied walk may take a different path from its source.
            for (const auto& row : spilled_->seen) copy->seen.insert_or_assign(row.first,1);
        } else {
            for (const auto id : identities_) copy->insert(id);
        }
        spilled_ = std::move(copy);
        std::vector<Identity>().swap(identities_);
        // Reuse the released vector's allowance for index and key reads.
        spilled_->seen.set_cache_capacity(CacheCapacity{identity_bytes_});
    }
    return spilled_->insert(identity);
}

std::size_t OwnedStorage::spill_workspace() const noexcept {
    return sizeof(IdentityStore);
}
std::size_t OwnedStorage::spill_cache_bytes() const noexcept {
    return spilled_->seen.resident_read_bytes();
}

#if !defined(NDEBUG)
namespace detail {
namespace {
std::atomic<RuntimeHistoryUnnamedOpen> unnamed_open_replacement{nullptr};
}
RuntimeHistoryUnnamedOpen exchange_runtime_history_unnamed_open(
        RuntimeHistoryUnnamedOpen replacement) noexcept {
    return unnamed_open_replacement.exchange(replacement);
}
}  // namespace detail
#endif
namespace {
std::uint64_t checked_add(std::uint64_t a, std::uint64_t b) {
    if (b > std::numeric_limits<std::uint64_t>::max() - a)
        throw std::overflow_error("runtime history storage size overflow");
    return a + b;
}
[[noreturn]] void storage_error(const char* operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}
// An unnamed read-write file in `directory`: its descriptor, or -1 with errno
// set where the filesystem has no unnamed files.
int open_unnamed_spool(const std::string& directory) noexcept {
#if !defined(NDEBUG)
    if (const auto replacement = detail::unnamed_open_replacement.load())
        return replacement(directory.c_str());
#endif
#if defined(O_TMPFILE)
    return ::open(directory.c_str(), O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
#else
    errno = EOPNOTSUPP;
    return -1;
#endif
}
// What a filesystem without unnamed files answers: EOPNOTSUPP, and on older
// kernels EISDIR or EINVAL (the flag is unknown there).
bool unnamed_file_unsupported(int error) noexcept {
    return error == EOPNOTSUPP || error == EISDIR || error == EINVAL;
}
std::uint64_t next_owner() {
    static std::atomic<std::uint64_t> next{1};
    auto value = next.load(std::memory_order_relaxed);
    for (;;) {
        if (value == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("runtime context owner identity exhausted");
        if (next.compare_exchange_weak(value, value + 1, std::memory_order_relaxed))
            return value;
    }
}
void discard_pages(int file, std::uint64_t offset, std::uint64_t bytes) {
#if defined(POSIX_FADV_DONTNEED)
    static const auto page = [] {
        const long size = ::sysconf(_SC_PAGESIZE);
        if (size <= 0) throw std::runtime_error("runtime history page size unavailable");
        return static_cast<std::uint64_t>(size);
    }();
    const auto begin = offset - offset % page;
    const auto end = checked_add(checked_add(offset, bytes), page - 1) / page * page;
    const int error = ::posix_fadvise(file, static_cast<off_t>(begin),
                                    static_cast<off_t>(end - begin), POSIX_FADV_DONTNEED);
    if (error) throw std::system_error(error, std::generic_category(),
                                      "runtime history release cache");
#else
    (void)file; (void)offset; (void)bytes;
#endif
}
}

struct RuntimeBatchLease::State {
    const Bar* bars;
    std::size_t count;
    bool valid = true;
    std::size_t references = 1;
    void retain() noexcept { ++references; }
    void release() noexcept { if (--references == 0) delete this; }
};
RuntimeBatchLease::RuntimeBatchLease(const Bar* bars, std::size_t count) {
    if (!bars && count) throw std::invalid_argument("runtime batch input is null");
    state_ = new State{bars, count, true, 1};
}
RuntimeBatchLease::~RuntimeBatchLease() {
    state_->valid = false;
    state_->bars = nullptr;
    state_->count = 0;
    state_->release();
}

RuntimeHistoryBudgetExhausted::RuntimeHistoryBudgetExhausted(
        std::uint64_t configured_, std::uint64_t used_, std::uint64_t needed_)
    : std::runtime_error("runtime_history_budget_exhausted: configured="
          + std::to_string(configured_) + " used=" + std::to_string(used_)
          + " needed=" + std::to_string(needed_)),
      RunFailureInfo(RunFailureCode::runtime_history_budget_exhausted,
          {{"configured", std::to_string(configured_)},
           {"used", std::to_string(used_)},
           {"needed", std::to_string(needed_)}}),
      configured(configured_), used(used_), needed(needed_) {}

RuntimeStorageObservationIncomplete::RuntimeStorageObservationIncomplete(OwnedStorageUsage usage)
    : std::runtime_error("runtime context owned storage observation is incomplete"),
      RunFailureInfo(RunFailureCode::runtime_storage_observation_incomplete,
          {{"unsupported_flags", std::to_string(usage.unsupported)},
           {"resident_metadata_bytes_lower_bound",
            std::to_string(usage.resident_metadata_bytes)},
           {"resident_payload_bytes_lower_bound",
            std::to_string(usage.resident_payload_bytes)},
           {"backing_bytes_lower_bound", std::to_string(usage.backing_bytes)},
           {"overflow", usage.overflow}}),
      observation(usage) {}

struct RuntimeContextService::Impl {
    struct Creation {
        const RuntimeContextKey& key;
        Creation* previous;
    };
    struct Entry {
        RuntimeContextKey key;
        RuntimeContextHandle handle;
        std::unique_ptr<RuntimeContextEvaluator> evaluator;
        std::unique_ptr<Entry> next;
        std::uint64_t consumed = 0;
        std::uint64_t published_frontier = 0;
        bool advancing = false;
        bool failed = false;
        bool has_published = false;
        void observe_owned_storage(OwnedStorage& out) const noexcept {
            out.metadata(sizeof(Entry));
            pineforge::observe_owned_storage(out, key.semantic_arguments);
            evaluator->observe_owned_storage(out);
        }
    };
    RuntimeHistoryOptions options;
    const std::uint64_t owner = next_owner();
    std::uint64_t generation = 1, serial = 0, accepted = 0;
    std::uint64_t live_rows = 0;  // the check number of all rows of a live run, one step for each
    bool enabled = false, live = false, charged = false, storage_failed = false;
    RuntimeBatchLease::State* lease = nullptr;
    std::shared_ptr<const RuntimeHistorySource> source;
    std::unique_ptr<Bar[]> resident;
    std::size_t resident_capacity = 0;
    int spool = -1;
    detail::ScratchFile run_spool{detail::ScratchFile::IoRaiser::auxiliary};
    std::uint64_t spool_bytes = 0;
    std::unique_ptr<Entry> entries;
    Entry* active = nullptr;
    Creation* creating = nullptr;
    std::uint64_t active_frontier = 0;
    // The bar that asks (RuntimeCallerScope): its caller, the rows it can read ahead of the
    // accepted ones, and the context that gives it out, or none.
    std::uint64_t caller = 0, ahead = 0;
    RuntimeContextHandle within{};

    ~Impl() { clear(); }
    void clear() noexcept {
        // Iterative destruction also keeps destruction stack space bounded.
        while (entries) {
            auto retired = std::move(entries);
            entries = std::move(retired->next);
        }
        if (lease) lease->release();
        lease = nullptr;
        source.reset();
        resident.reset();
        resident_capacity = 0;
        if (spool >= 0) ::close(spool);
        run_spool.clear();
        spool = -1;
        spool_bytes = accepted = live_rows = 0;
        active = nullptr;
        creating = nullptr;
        active_frontier = 0;
        caller = ahead = 0;
        within = {};
        live = charged = storage_failed = false;
    }
    std::uint64_t bound_rows() const {
        return lease ? (lease->valid ? lease->count : 0) : source ? source->size() : 0;
    }
    std::uint64_t readable_rows() const noexcept { return std::max(accepted, ahead); }
    // Whether the caller of a scope asks here: in this context's replay, or outside every one.
    bool asks_in(const Entry* context) const noexcept {
        return caller && within == (context ? context->handle : RuntimeContextHandle{});
    }
    // How far whoever asks now can read.
    std::uint64_t reach() const noexcept {
        return active && !asks_in(active) ? active_frontier : readable_rows();
    }
    OwnedStorageUsage observation(const Entry* candidate = nullptr) const noexcept {
        OwnedStorage out;
        out.metadata(sizeof(Impl));
        pineforge::observe_owned_storage(out, options.runtimeHistorySpillDirectory);
        out.payload(out.product(resident_capacity, sizeof(Bar)));
        if (lease) out.metadata(sizeof(RuntimeBatchLease::State));
        // Caller-owned leases/sources are borrowed by this service; their
        // original OHLCV is not a new service-owned allocation.
        out.backing(spool_bytes);
        for (auto* e = entries.get(); e; e = e->next.get()) e->observe_owned_storage(out);
        if (candidate) candidate->observe_owned_storage(out);
        return out.usage();
    }
    void budget(std::uint64_t added = 0, std::uint64_t released = 0,
                const Entry* candidate = nullptr, bool force = false,
                std::optional<std::uint64_t> before_consume = std::nullopt) const {
        if ((!charged && !force) || !options.runtimeHistoryBudgetBytes) return;
        const auto current = observation();
        const auto proposed_storage = candidate ? observation(candidate) : current;
        if (!current.complete()) throw RuntimeStorageObservationIncomplete(current);
        if (!proposed_storage.complete())
            throw RuntimeStorageObservationIncomplete(proposed_storage);
        const auto used = before_consume.value_or(current.storage_bytes());
        if (released > proposed_storage.storage_bytes())
            throw std::logic_error("runtime history storage release exceeds ownership");
        const auto proposed = checked_add(proposed_storage.storage_bytes() - released, added);
        const auto bound = *options.runtimeHistoryBudgetBytes;
        if (proposed > bound) {
            throw RuntimeHistoryBudgetExhausted(bound, used,
                                                proposed > used ? proposed - used : 0);
        }
    }
    Entry& entry(RuntimeContextHandle h) const {
        if (!h.serial || h.generation != generation || h.owner != owner)
            throw std::logic_error("stale runtime context handle");
        for (auto* e = entries.get(); e; e = e->next.get())
            if (e->handle == h) return *e;
        throw std::logic_error("released runtime context handle");
    }
    // The contexts as they were made, so one that others lie in comes before them.
    std::vector<const Entry*> in_order() const {
        std::vector<const Entry*> found;
        for (auto* e = entries.get(); e; e = e->next.get()) found.push_back(e);
        std::reverse(found.begin(), found.end());
        return found;
    }
    // Who asks for a context, in numbers that mean the same in another process: the place of
    // the one around it in that order, from 1 on, or else the caller outside the service.
    static std::pair<std::uint64_t, std::uint64_t> asker(const std::vector<const Entry*>& contexts,
                                                         RuntimeContextHandle enclosing) {
        if (!enclosing.serial) return {0, enclosing.owner};
        const auto around = std::lower_bound(contexts.begin(), contexts.end(), enclosing.serial,
            [](const Entry* e, std::uint64_t serial) { return e->handle.serial < serial; });
        return {static_cast<std::uint64_t>(around - contexts.begin()) + 1, 0};
    }
    // Each replay (including a nested one) owns its transfer workspace.
    // Never prefetch an event beyond the frontier visible to this caller.
    struct ReadWindow {
        std::array<Bar, 64> bars;
        std::uint64_t first = 0, count = 0;
    };
    Bar read(std::uint64_t index, std::uint64_t frontier, ReadWindow& window) const {
        if (storage_failed) throw std::logic_error("runtime history storage previously failed");
        if (index >= readable_rows()) throw std::out_of_range("runtime history frontier");
        if (lease) {
            if (!lease->valid) throw std::logic_error("expired runtime batch lease");
            return lease->bars[index];
        }
        if (source) return source->read(index);
        if (spool < 0 && !run_spool.opened()) {
            if (index >= resident_capacity)
                throw std::out_of_range("runtime resident history extent");
            return resident[static_cast<std::size_t>(index)];
        }
        if (index >= window.first && index - window.first < window.count)
            return window.bars[index - window.first];
        const auto first = index - index % window.bars.size();
        const auto count = std::min<std::uint64_t>(frontier - first, window.bars.size());
        auto* out = reinterpret_cast<unsigned char*>(window.bars.data());
        std::size_t remaining = count * sizeof(Bar);
        auto offset = static_cast<off_t>(first * sizeof(Bar));
        if (run_spool.opened()) {
            run_spool.read(offset, out, remaining);
            remaining = 0;
        }
        while (remaining) {
            const auto n = ::pread(spool, out, remaining, offset);
            if (n < 0) { if (errno == EINTR) continue; storage_error("runtime history read"); }
            if (!n) throw std::runtime_error("runtime history short read");
            remaining -= static_cast<std::size_t>(n);
            out += n; offset += n;
        }
        if (spool >= 0) discard_pages(spool, first * sizeof(Bar), count * sizeof(Bar));
        window.first = first;
        window.count = count;
        return window.bars[index - first];
    }
    static void write_at(int file, const void* data, std::size_t count,
                         std::uint64_t offset) {
        const auto* cursor = static_cast<const unsigned char*>(data);
        while (count) {
            const auto n = ::pwrite(file, cursor, count, static_cast<off_t>(offset));
            if (n < 0) { if (errno == EINTR) continue; storage_error("runtime history write"); }
            if (!n) throw std::runtime_error("runtime history short write");
            cursor += n; count -= static_cast<std::size_t>(n); offset += n;
        }
    }
    void append(const Bar& bar) {
        if (storage_failed) throw std::logic_error("runtime history storage previously failed");
        if (accepted >= static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())
                            / sizeof(Bar))
            throw std::overflow_error("runtime history seek range exhausted");
        const auto required = checked_add(accepted, 1) * sizeof(Bar);
        const auto threshold = options.runtimeHistoryResidentBytes / sizeof(Bar);
        if (spool < 0 && !run_spool.opened() && accepted < threshold) {
            // Reserve a fixed policy window once. Never geometrically grow
            // event or index storage with the length of the input stream.
            if (!resident) {
                budget(threshold * sizeof(Bar));
                auto window = std::unique_ptr<Bar[]>(new Bar[threshold]);
                resident = std::move(window);
                resident_capacity = threshold;
            }
            resident[static_cast<std::size_t>(accepted)] = bar;
            ++accepted;
            return;
        }
        // During the spill both old resident and new disk storage exist.
        budget(required - spool_bytes);
        budget(required, resident_capacity * sizeof(Bar) + spool_bytes);
        if (run_spool.opened() || (spool < 0 && detail::ScratchRun::current())) {
            if (!run_spool.opened()) {
                detail::ScratchFile candidate{detail::ScratchFile::IoRaiser::auxiliary};
                candidate.set_directory(options.runtimeHistorySpillDirectory);
                candidate.open("pineforge-runtime");
                if (resident)
                    candidate.write(0, resident.get(), static_cast<std::size_t>(accepted) * sizeof(Bar));
                candidate.write(accepted * sizeof(Bar), &bar, sizeof bar);
                run_spool = std::move(candidate);
                resident.reset();
                resident_capacity = 0;
            } else {
                try { run_spool.write(accepted * sizeof(Bar), &bar, sizeof bar); }
                catch (...) { storage_failed = true; throw; }
            }
        } else if (spool < 0) {
            // An unnamed file where the filesystem has them; where it has none,
            // a named file that is removed at once. Every other refusal is raised.
            detail::ScratchPath path;
            bool named = false;
            const bool in_memory = detail::work_files_in_memory();
            int candidate = in_memory ? detail::open_memory_file()
                                      : open_unnamed_spool(options.runtimeHistorySpillDirectory);
            if (candidate < 0) {
                if (in_memory || !unnamed_file_unsupported(errno))
                    storage_error("runtime history create spool");
                if (!path.build(options.runtimeHistorySpillDirectory, "/", ".pineforge-runtime", "-XXXXXX"))
                    storage_error("runtime history create spool");
                candidate = ::mkstemp(path.data());
                if (candidate < 0) storage_error("runtime history create spool");
                named = true;
            }
            try {
                if (named) {
                    if (::unlink(path.data()) != 0) storage_error("runtime history unlink spool");
                    if (::fcntl(candidate, F_SETFD, FD_CLOEXEC) < 0)
                        storage_error("runtime history spool close-on-exec");
                }
#if defined(__linux__)
                struct statfs filesystem{};
                if (::fstatfs(candidate, &filesystem) != 0)
                    storage_error("runtime history spool filesystem");
                if (!in_memory && detail::scratch_filesystem_is_memory(filesystem.f_type))
                    throw std::runtime_error("runtime history spill directory is memory-backed");
#endif
                if (resident)
                    write_at(candidate, resident.get(), static_cast<std::size_t>(accepted) * sizeof(Bar), 0);
                write_at(candidate, &bar, sizeof bar, accepted * sizeof(Bar));
            } catch (...) { ::close(candidate); throw; }
            spool = candidate;
            resident.reset();
            resident_capacity = 0;
        } else {
            try {
                write_at(spool, &bar, sizeof bar, accepted * sizeof(Bar));
            } catch (...) {
                storage_failed = true;
                struct stat status{};
                if (::fstat(spool, &status) == 0 && status.st_size >= 0)
                    spool_bytes = static_cast<std::uint64_t>(status.st_size);
                throw;
            }
        }
        spool_bytes = required;
        ++accepted;
    }
};

RuntimeContextService::RuntimeContextService() = default;
RuntimeContextService::~RuntimeContextService() = default;
RuntimeContextService::Impl& RuntimeContextService::impl() {
    if (!impl_) impl_ = std::make_unique<Impl>();
    return *impl_;
}
void RuntimeContextService::configure(RuntimeHistoryOptions options) {
    auto& p = impl();
    if (p.accepted || p.entries || p.active || p.creating)
        throw std::logic_error("runtime history options changed during a run");
    p.options = std::move(options);
}
void RuntimeContextService::enable_history() { impl().enabled = true; }
bool RuntimeContextService::history_enabled() const noexcept { return impl_ && impl_->enabled; }
void RuntimeContextService::reset() {
    if (!impl_) return;
    auto& p = *impl_;
    if (p.active || p.creating)
        throw std::logic_error("runtime context reset during replay or creation");
    if (p.generation == std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("runtime context generation exhausted");
    p.clear();
    ++p.generation;
}
void RuntimeContextService::end_run() noexcept {
    if (!impl_) return;
    // Called only after all public-entry callbacks have unwound.
    if (impl_->active || impl_->creating) std::terminate();
    impl_->clear();
    // Serial numbers never repeat, even if the generation is exhausted.
    if (impl_->generation != std::numeric_limits<std::uint64_t>::max())
        ++impl_->generation;
}
void RuntimeContextService::bind_batch(const RuntimeBatchLease& lease) {
    auto& p = impl();
    if (p.accepted || p.entries || p.source || p.spool >= 0 || p.run_spool.opened() || p.live || p.lease)
        throw std::logic_error("runtime history already bound");
    if (!lease.state_->valid) throw std::logic_error("expired runtime batch lease");
    p.lease = lease.state_;
    p.lease->retain();
}
void RuntimeContextService::bind_source(std::shared_ptr<const RuntimeHistorySource> source) {
    if (!source) throw std::invalid_argument("runtime history source is null");
    auto& p = impl();
    if (p.accepted || p.entries || p.lease || p.live || p.source)
        throw std::logic_error("runtime history already bound");
    p.source = std::move(source);
}
void RuntimeContextService::begin_live() {
    auto& p = impl();
    if (p.accepted || p.lease || p.source || p.entries)
        throw std::logic_error("runtime history already bound");
    p.live = true;
}
void RuntimeContextService::accept_batch(std::uint64_t frontier) {
    auto& p = impl();
    const auto count = p.bound_rows();
    if (p.live || (!p.lease && !p.source) || (p.lease && !p.lease->valid))
        throw std::logic_error("runtime batch lease is not live");
    if (frontier < p.accepted || frontier > count)
        throw std::out_of_range("runtime batch frontier");
    p.accepted = frontier;
}
void RuntimeContextService::append_live(const Bar& bar) {
    auto& p = impl();
    if (!p.live) throw std::logic_error("runtime live history is not bound");
    p.append(bar);
    p.live_rows = save::check_number({reinterpret_cast<const char*>(&bar), sizeof bar}, p.live_rows);
}
std::uint64_t RuntimeContextService::accepted_frontier() const noexcept {
    return impl_ ? impl_->accepted : 0;
}
std::uint64_t RuntimeContextService::callback_frontier() const noexcept {
    return !impl_ ? 0 : impl_->active ? impl_->active_frontier : impl_->readable_rows();
}
std::uint64_t RuntimeContextService::frontier_before(std::int64_t instant) const {
    if (!impl_) return 0;
    Impl::ReadWindow window;
    const auto frontier = impl_->reach();
    // Mostly every row lies before the end of the bar that asks.
    if (frontier && impl_->read(frontier - 1, frontier, window).timestamp < instant) return frontier;
    std::uint64_t first = 0, last = frontier;
    while (first < last) {
        const auto middle = first + (last - first) / 2;
        if (impl_->read(middle, frontier, window).timestamp < instant) first = middle + 1;
        else last = middle;
    }
    return first;
}
std::optional<Bar> RuntimeContextService::row(std::uint64_t index) const {
    if (!impl_ || index >= impl_->readable_rows()) return std::nullopt;
    Impl::ReadWindow window;
    return impl_->read(index, impl_->readable_rows(), window);
}
void RuntimeContextService::each_row(std::uint64_t first, const std::function<void(const Bar&)>& take) const {
    Impl::ReadWindow window;
    for (auto at = first; at < accepted_frontier(); ++at) take(impl_->read(at, impl_->accepted, window));
}
RuntimeContextHandle RuntimeContextService::active_context() const noexcept {
    if (!impl_) return {};
    if (impl_->active) return impl_->active->handle;
    // No context has serial 0: this only tells the outside callers apart.
    return impl_->caller ? RuntimeContextHandle{impl_->generation, 0, impl_->caller}
                         : RuntimeContextHandle{};
}
RuntimeContextHandle RuntimeContextService::get_or_create(
        const RuntimeContextKey& key, const Factory& factory) {
    auto& p = impl();
    if (key.enclosing.serial) p.entry(key.enclosing);
    for (auto* e = p.entries.get(); e; e = e->next.get())
        if (e->key.template_id == key.template_id
            && e->key.semantic_arguments == key.semantic_arguments
            && e->key.enclosing == key.enclosing) return e->handle;
    for (auto* creation = p.creating; creation; creation = creation->previous)
        if (creation->key.template_id == key.template_id
            && creation->key.semantic_arguments == key.semantic_arguments
            && creation->key.enclosing == key.enclosing)
            throw std::logic_error("runtime context creation cycle");
    if (p.serial == std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("runtime context serial exhausted");
    auto candidate = std::make_unique<Impl::Entry>();
    candidate->key = key;
    Impl::Creation creation{key, p.creating};
    p.creating = &creation;
    try { candidate->evaluator = factory(); }
    catch (...) { p.creating = creation.previous; throw; }
    p.creating = creation.previous;
    if (!candidate->evaluator) throw std::invalid_argument("null runtime evaluator");
    if (key.enclosing.serial) p.entry(key.enclosing);
    p.budget(0, 0, candidate.get(), true);
    candidate->handle = {p.generation, ++p.serial, p.owner};
    const auto handle = candidate->handle;
    candidate->next = std::move(p.entries);
    p.entries = std::move(candidate);
    p.charged = true;
    return handle;
}
void RuntimeContextService::advance(RuntimeContextHandle handle, std::uint64_t frontier) {
    auto& p = impl();
    auto& e = p.entry(handle);
    if (frontier > p.reach() || (frontier < e.consumed && !p.asks_in(p.active)))
        throw std::out_of_range("runtime context accepted frontier");
    // Rows that an earlier bar of this caller has read can't be taken back.
    frontier = std::max(frontier, e.consumed);
    if (e.advancing) throw std::logic_error("runtime context replay cycle");
    if (e.failed) throw std::logic_error("runtime context replay previously failed");
    const auto previous = p.active;
    const auto previous_frontier = p.active_frontier;
    e.advancing = true;
    p.active = &e;
    try {
        Impl::ReadWindow window;
        const auto consume = [&](const RuntimeContextEvent& event) {
            p.active_frontier = event.frontier;
            std::optional<std::uint64_t> used;
            if (p.options.runtimeHistoryBudgetBytes) {
                const auto before = p.observation();
                if (!before.complete()) throw RuntimeStorageObservationIncomplete(before);
                used = before.storage_bytes();
            }
            e.evaluator->consume(*this, handle, event);
            p.budget(0, 0, nullptr, false, used);
        };
        while (e.consumed < frontier) {
            consume({p.read(e.consumed, frontier, window), e.consumed, e.consumed + 1});
            ++e.consumed;
        }
        if (p.asks_in(previous)) consume({{}, frontier, frontier, false});
        e.published_frontier = frontier;
        e.has_published = true;
        e.advancing = false;
        p.active = previous; p.active_frontier = previous_frontier;
    } catch (...) {
        e.failed = true; e.advancing = false;
        p.active = previous; p.active_frontier = previous_frontier;
        throw;
    }
}
RuntimeContextEvaluator& RuntimeContextService::published(RuntimeContextHandle handle) {
    auto& e = impl().entry(handle);
    if (e.advancing || e.failed || !e.has_published)
        throw std::logic_error("runtime context has no published result");
    return *e.evaluator;
}
void RuntimeContextService::release(RuntimeContextHandle handle) {
    auto& p = impl();
    auto& e = p.entry(handle);
    if (e.advancing) throw std::logic_error("release of advancing runtime context");
    for (auto* c = p.entries.get(); c; c = c->next.get())
        if (c->key.enclosing == handle)
            throw std::logic_error("runtime context still owns nested contexts");
    auto* link = &p.entries;
    while ((*link)->handle != handle) link = &(*link)->next;
    auto retired = std::move(*link);
    *link = std::move(retired->next);
}
RuntimeHistoryUsage RuntimeContextService::usage() const noexcept {
    if (!impl_) return {};
    const auto observed = impl_->observation();
    RuntimeHistoryUsage result{impl_->accepted, observed.storage_bytes(),
                                observed.resident_bytes(), impl_->spool_bytes, 0, observed};
    for (auto* e = impl_->entries.get(); e; e = e->next.get()) ++result.contexts;
    return result;
}
bool RuntimeContextService::save_contexts(save::Writer& out) const {
    const auto contexts = impl_ ? impl_->in_order() : std::vector<const Impl::Entry*>();
    out.count(contexts.size());
    for (const auto* context : contexts) {
        if (context->advancing || context->failed)
            throw save::Refused("a run is saved between two inputs, and here a request is under way or has failed");
        const auto [around, caller] = Impl::asker(contexts, context->key.enclosing);
        out.number(context->key.template_id);
        out.text(context->key.semantic_arguments);
        out.number(around);
        out.number(caller);
        out.number(context->consumed);
        out.number(context->published_frontier);
        out.number(context->has_published);
        if (!context->evaluator->save_state(out)) return false;
    }
    return true;
}
void RuntimeContextService::load_contexts(save::Reader& in, const Build& build) {
    auto& p = impl();
    std::vector<RuntimeContextHandle> made;
    for (auto left = in.count(); left; --left) {
        RuntimeContextKey key;
        key.template_id = in.number<std::uint64_t>();
        key.semantic_arguments = std::string(in.text());
        const auto around = in.number<std::uint64_t>();
        const auto caller = in.number<std::uint64_t>();
        if (around > made.size())
            throw save::Refused("the saved state holds a request ahead of the one that it lies in");
        if (around) key.enclosing = made[static_cast<std::size_t>(around - 1)];
        else if (caller) key.enclosing = {p.generation, 0, caller};
        const auto consumed = in.number<std::uint64_t>();
        const auto published = in.number<std::uint64_t>();
        if (consumed > p.accepted || published > p.accepted)
            throw save::Refused("the saved state holds a request that has read more rows than there are");
        const bool has_published = in.number<bool>();
        bool built = false;
        made.push_back(get_or_create(key, [&] {
            built = true;
            return build(key.template_id, in);
        }));
        if (!built) throw save::Refused("the saved state holds a request twice");
        auto& context = p.entry(made.back());
        context.consumed = consumed;
        context.published_frontier = published;
        context.has_published = has_published;
    }
}
std::optional<std::uint64_t> RuntimeContextService::state_number() const {
    if (!history_enabled()) return std::nullopt;
    // Block by block, so that the bytes never lie in memory at once.
    struct Sum final : save::Blocks {
        std::uint64_t number;
        explicit Sum(std::uint64_t begin) : number(begin) {}
        std::string take(std::string_view block) override {
            number = save::check_number(block, number);
            return {};
        }
    } sum(impl_->live_rows);
    save::Writer out(sum);
    out.number(impl_->accepted);
    try {
        if (!save_contexts(out)) return std::nullopt;
    } catch (const save::Refused&) {
        return std::nullopt;
    }
    const std::string rest = out.take_rest();
    return save::check_number(rest, sum.number);
}
// An engine copy keeps the configured history policy (the options and whether
// history is enabled) and none of the run: no registered context, no bound
// history, no spool, and a new owner identity, so a handle of the original
// never resolves in the copy. This is the engine's rule for its run-scoped
// members: copies retain only policy.
RuntimeContextService::RuntimeContextService(const RuntimeContextService& other) {
    if (!other.impl_) return;
    auto& p = impl();
    p.options = other.impl_->options;
    p.enabled = other.impl_->enabled;
}
RuntimeContextService& RuntimeContextService::operator=(const RuntimeContextService& other) {
    if (this == &other) return *this;
    if (impl_ && (impl_->active || impl_->creating))
        throw std::logic_error("runtime context assignment during replay or creation");
    impl_.reset();
    if (other.impl_) {
        auto& p = impl();
        p.options = other.impl_->options;
        p.enabled = other.impl_->enabled;
    }
    return *this;
}
std::optional<std::uint64_t> RuntimeContextService::creating_template() const noexcept {
    if (!impl_ || !impl_->creating) return std::nullopt;
    return impl_->creating->key.template_id;
}
RuntimeCallerScope::RuntimeCallerScope(
        RuntimeContextService& service, std::uint64_t caller, bool reads_ahead)
    : service_(service) {
    auto& p = service_.impl();
    if (!caller) throw std::invalid_argument("runtime caller is zero");
    // What a context has read ahead for its own caller, its bars can read, too.
    const auto ahead = reads_ahead ? p.bound_rows() : p.active ? p.ahead : 0;
    previous_caller_ = std::exchange(p.caller, caller);
    previous_ahead_ = std::exchange(p.ahead, ahead);
    previous_within_ = std::exchange(p.within, p.active ? p.active->handle : RuntimeContextHandle{});
}
RuntimeCallerScope::~RuntimeCallerScope() {
    if (auto* p = service_.impl_.get()) {
        p->caller = previous_caller_;
        p->ahead = previous_ahead_;
        p->within = previous_within_;
    }
}
} // namespace pineforge

// What save_contexts writes and load_contexts makes again, and why a loaded run does without
// the rest. scripts/check_saved_members.py asks for each new member here.
namespace pineforge::save {

PF_SAVED_BY_HAND(RuntimeContextHandle, serial, owner); // as the place of the one around it, or the caller
PF_SAVED_NOT(RuntimeContextHandle, generation, "a number of this process");
PF_SAVED_BY_HAND(RuntimeContextKey, template_id, semantic_arguments, enclosing);

PF_SAVED_BY_HAND(RuntimeContextService::Impl::Entry, key, evaluator, consumed, published_frontier, has_published);
PF_SAVED_NONE(RuntimeContextService::Impl::Entry, "made anew with the context", handle, next);
PF_SAVED_NONE(RuntimeContextService::Impl::Entry, "a run in which one of them is set is refused", advancing, failed);

PF_SAVED_BY_HAND(RuntimeContextService::Impl, entries);
PF_SAVED_NONE(RuntimeContextService::Impl, "from the start", options, enabled, live);
PF_SAVED_NONE(RuntimeContextService::Impl, "numbers of this process", owner, generation, serial);
PF_SAVED_NONE(RuntimeContextService::Impl, "counted again as the rows come back", accepted, live_rows);
PF_SAVED_NOT(RuntimeContextService::Impl, charged, "the first context sets it");
PF_SAVED_NOT(RuntimeContextService::Impl, storage_failed, "a run that has failed is not saved");
PF_SAVED_NONE(RuntimeContextService::Impl, "the rows of a run with a given end; a live run has none", lease, source);
PF_SAVED_NONE(RuntimeContextService::Impl, "where the rows lie; whoever loads the run appends them again", resident,
              resident_capacity, spool, run_spool, spool_bytes);
PF_SAVED_NONE(RuntimeContextService::Impl, "nothing between two inputs", active, creating, active_frontier, caller,
              ahead, within);

} // namespace pineforge::save
