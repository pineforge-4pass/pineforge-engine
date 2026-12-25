#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/detail/store_memory.hpp>
#include <pineforge/detail/scratch_slab.hpp>
#include <pineforge/detail/scratch_arena.hpp>
#include <pineforge/detail/scratch_directory.hpp>
#include <pineforge/detail/work_files.hpp>
#include <pineforge/owned_storage.hpp>
#ifdef PINEFORGE_READ_COUNTERS
#include <pineforge/detail/read_counters.hpp>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/uio.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#if defined(__linux__)
#include <sys/vfs.h>
#endif

namespace pineforge::detail {

// Compatibility name for ledger/phase users of the report-scratch backend.
using ScratchIoError = ReportScratchIoError;

// Physical-file accounting shared with the command backing, whose syscalls
// bypass ScratchFile. Construct only in managed mode, before mkstemp. The host
// confirms the admitted inode before accepting created()'s COMMIT.
class ScratchFileQuota {
public:
    explicit ScratchFileQuota(QuotaArtifact artifact)
        : quota_(RunQuota::from_environment()), artifact_(artifact) {
        static std::atomic<std::uint64_t> generations{0};
        auto generation = generations.load(std::memory_order_relaxed);
        for (;;) {
            if (generation == std::numeric_limits<std::uint64_t>::max())
                throw coded<std::runtime_error>(RunFailureCode::run_quota_configuration_invalid,
                    {{"stage", "execution"}, {"reason", "counter_overflow"}, {"setting", "protocol"}},
                    "scratch quota object generation exhausted");
            if (generations.compare_exchange_weak(generation, generation + 1,
                                                   std::memory_order_relaxed)) break;
        }
        object_ = {static_cast<std::uint64_t>(::getpid()), generation + 1, 0, 0};
        creation_ = quota_.reserve(object_, {0, 1, 0, 0}, 0, 0,
                                   QuotaStage::execution, artifact_);
    }

    // A failed create proves that none of its reservation was realized.
    void create_failed() noexcept {
        const int saved_errno = errno;
        try { creation_.cancel(); } catch (...) {}
        errno = saved_errno;
    }
    // Return query errno to the caller's established I/O raiser. On a query
    // or protocol failure the unknown inode remains reserved for host cleanup.
    int created(int fd) {
        struct stat info{};
        int result;
        do { result = ::fstat(fd, &info); } while (result != 0 && errno == EINTR);
        if (result != 0) return errno;
        struct statvfs filesystem{};
        do { result = ::fstatvfs(fd, &filesystem); } while (result != 0 && errno == EINTR);
        if (result != 0) return errno;
        block_size_ = filesystem.f_bsize;
        (void)quota_rounded_extent(0, block_size_);
        object_.device = static_cast<std::uint64_t>(info.st_dev);
        object_.inode = static_cast<std::uint64_t>(info.st_ino);
        creation_.commit({0, 1, 0, 0}, 0, object_.device, object_.inode);
        registered_ = true;
        creation_.cancel();
        return 0;
    }
    void unlinked() noexcept { unlinked_ = true; }
    void borrow_descriptor() noexcept { borrowed_ = true; }
    // Only an exclusive, anonymous backing can prove last-close locally.
    // Borrowed descriptors/named residue stay with the host lease, even after
    // this owner closes; unlink or a failed close alone refunds nothing.
    void closed() noexcept {
        if (!registered_ || !unlinked_ || borrowed_) return;
        const int saved_errno = errno;
        try {
            quota_.release(object_, {charged_, 1, 0, 0}, charged_, 0,
                           QuotaStage::execution, artifact_);
            registered_ = false;
        } catch (...) {}
        errno = saved_errno;
    }

    class Growth {
    public:
        Growth(ScratchFileQuota& owner, std::uint64_t requested_end)
            : owner_(owner), realized_(owner.extent_) {
            owner.quota_.check();
            const auto requested = quota_rounded_extent(
                std::max(owner.extent_, requested_end), owner.block_size_);
            ticket_ = owner.quota_.reserve(owner.object_, {requested - owner.charged_, 0, 0, 0},
                owner.charged_, requested, QuotaStage::execution, owner.artifact_);
        }
        Growth(const Growth&) = delete;
        Growth& operator=(const Growth&) = delete;
        ~Growth() noexcept {
            const int saved_errno = errno;
            // Preserve the selected I/O exception/errno if reconciliation also
            // fails. The ticket then conservatively retains unknown growth.
            try { finish(); } catch (...) {}
            errno = saved_errno;
        }
        void wrote(std::uint64_t end) noexcept { realized_ = std::max(realized_, end); }
        void truncated(std::uint64_t bytes) noexcept { realized_ = bytes; }
        void finish() {
            if (finished_) return;
            finished_ = true;
            owner_.extent_ = realized_;
            const auto actual = quota_rounded_extent(realized_, owner_.block_size_);
            const auto committed = std::max(owner_.charged_, actual);
            ticket_.commit({committed - owner_.charged_, 0, 0, 0}, committed,
                           owner_.object_.device, owner_.object_.inode);
            owner_.charged_ = committed;
            ticket_.cancel();
            // A shrink is observed only after the successful sizing syscall.
            if (actual < committed) {
                owner_.quota_.release(owner_.object_, {committed - actual, 0, 0, 0},
                    committed, actual, QuotaStage::execution, owner_.artifact_);
                owner_.charged_ = actual;
            }
        }

    private:
        ScratchFileQuota& owner_;
        std::uint64_t realized_;
        QuotaTicket ticket_;
        bool finished_ = false;
    };

    // The containing ScratchFile counts this unique object, including the
    // inline client/ticket. Their shared endpoint is walked only once.
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        if (!out.visit(*this)) return;
        quota_.observe_owned_storage(out);
        creation_.observe_owned_storage(out);
    }

private:
    RunQuota quota_;
    QuotaObject object_;
    QuotaArtifact artifact_;
    QuotaTicket creation_;
    std::uint64_t block_size_ = 0;
    std::uint64_t extent_ = 0;
    std::uint64_t charged_ = 0;
    bool registered_ = false;
    bool unlinked_ = false;
    bool borrowed_ = false;
};

// One disk owner per evaluation. The intrusive list describes live files,
// never individual pages. A bounded directory can keep older extents in
// place when an append would otherwise have to move the entire prefix.
// The page cache is shared across all extents. Its most recently used line
// is first, so runs of scalar accesses do not walk the cache or copy a page.
class ScratchRun {
public:
    static constexpr std::size_t page_bytes = 8192;
    // Only the syscall fixture installs counters. Match at open, including
    // warmup, but charge only the physical calls its wrappers measure.
    struct IoCounter {
        const char* prefix;
        struct Calls {
            // Bytes requested and bytes transferred can differ on a short call.
            std::uint64_t calls = 0, bytes = 0, transferred = 0, errors = 0, short_io = 0;
            void record(std::size_t requested, ssize_t result) noexcept {
                ++calls;
                bytes += requested;
                if (result < 0) ++errors;
                else {
                    transferred += static_cast<std::uint64_t>(result);
                    short_io += static_cast<std::size_t>(result) != requested;
                }
            }
        };
        Calls pread{}, pwrite{};
    };
    class IoScope {
    public:
        template<std::size_t N>
        explicit IoScope(IoCounter (&counters)[N]) noexcept
            : counters_(counters), count_(N), previous_(std::exchange(observer_, this)) {
            static_assert(N <= std::numeric_limits<std::uint8_t>::max());
        }
        ~IoScope() { observer_ = previous_; }
        IoScope(const IoScope&) = delete;
        IoScope& operator=(const IoScope&) = delete;
        static IoCounter* current(int fd) noexcept {
            if (!observer_ || observer_->owner_.fd != fd) return nullptr;
            const auto tag = observer_->owner_.tag;
            return tag && tag <= observer_->count_ ? &observer_->counters_[tag - 1] : nullptr;
        }
    private:
        friend class ScratchRun;
        struct Owner { int fd; std::uint8_t tag; };
        IoCounter* counters_;
        std::size_t count_;
        IoScope* previous_;
        Owner owner_{-1, 0};
    };
    struct Part {
        std::shared_ptr<ScratchRun> run;
        Part* next = nullptr;
        std::uint64_t base = 0, size = 0, reserved = 0;
        std::uint64_t reads = 0, read_bytes = 0;
        bool mapped = false, external = false;
        std::uint8_t io_class = 0;
        StoreMemory::Traffic* traffic = nullptr;
        mutable std::uint16_t cached = 0; // head of this part's cache entries
        // The part keeps its own address when a borrower drops its view.
        int memory = -1;
        unsigned char* rows = nullptr;
        std::size_t row_bytes = 0;
        std::unique_ptr<ScratchFileQuota> quota; // standalone physical owner only
        std::unique_ptr<WorkFiles::File> counted; // the same, where the run has a limit
        ~Part();
    };

    // The pool also stages non-history stores. Small budgets retain their
    // one-eighth share, including zero. Never charge the pool per file.
    static constexpr std::size_t share(std::size_t budget) noexcept {
        const auto owner = std::min(budget, CacheDefaults::default_history_owner_bytes);
        return std::min(CacheDefaults::default_spill_bytes, std::max(budget / 8, budget - owner));
    }
    explicit ScratchRun(std::size_t budget, std::string directory = {},
                        std::size_t window_bytes = CacheDefaults::default_spill_bytes,
                        std::shared_ptr<StoreMemory> memory = {},
                        LiveMemory::Limits living = {},
                        std::size_t first_bytes = std::numeric_limits<std::size_t>::max())
        : directory_(std::move(directory)), budget_(budget),
          memory_(std::move(memory)), living_(living),
          most_slots_(std::min(Frames::maximum, std::min(pool_bytes(), window_bytes) / sizeof(Line))),
          slots_(std::min(most_slots_, first_bytes / sizeof(Line))) {}
    const std::shared_ptr<StoreMemory>& memory() const noexcept { return memory_; }
    bool limited() const noexcept { return memory_ && memory_->limited(); }
    std::size_t pool_bytes() const noexcept {
        return limited() ? memory_->limit(Store::pages) : share(budget_);
    }
#ifdef PINEFORGE_READ_COUNTERS
    friend struct read_counters::Probe;
    ~ScratchRun() {
        if (lines_.held && read_counters::observer) read_counters::observer->release(this);
    }
#endif
    bool funds(std::size_t pages) const noexcept {
        return limited() || (pool_bytes() >= sizeof(Line) &&
                             pages == CacheCapacity{budget_}.lines(page_bytes));
    }
    static std::optional<std::size_t> owning_budget(std::size_t pages) noexcept {
        if (active() && active()->funds(pages))
            return active()->limited() ? active()->budget_ : active()->budget_ - share(active()->budget_);
        return std::nullopt;
    }
    static std::shared_ptr<ScratchRun> current() noexcept { return active(); }
    static bool installed() noexcept { return active() != nullptr; }
    class Scope {
    public:
        explicit Scope(std::shared_ptr<ScratchRun> run) noexcept
            : previous_(std::exchange(active(), std::move(run))),
              prior_memory_(std::exchange(StoreMemory::current(), active() ? active()->memory_ : nullptr)),
              prior_living_(std::exchange(LiveMemory::current(), active() ? &active()->living_ : nullptr)) {}
        ~Scope() {
            if (auto* living = LiveMemory::current()) living->leave();
            LiveMemory::current() = prior_living_;
            StoreMemory::current() = std::move(prior_memory_);
            active() = std::move(previous_);
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        std::shared_ptr<ScratchRun> previous_;
        std::shared_ptr<StoreMemory> prior_memory_;
        LiveMemory* prior_living_;
    };
    bool has_directory() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return !directory_.empty();
    }
    void attach(const std::string& directory);
    int descriptor(bool borrow = true) const noexcept;
    void resize(Part& part, std::uint64_t bytes);
    void read(Part& part, std::uint64_t offset, void* data, std::size_t length);
    template<class Read>
    void read_source(Part& part, std::uint64_t extent, std::uint64_t offset,
                     void* data, std::size_t length, Read source);
    void invalidate(const Part& part) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        forget(part);
    }
    void write(Part& part, std::uint64_t offset, const void* data, std::size_t length);
    void write_positional(Part& part, std::uint64_t offset, const void* data, std::size_t length);
    void observe(OwnedStorage& out) const noexcept;
    void* pin_mapping(Part& part, std::size_t bytes);
    void* map_space(Part& part, std::size_t bytes);

private:
    friend class ScratchFile;
    inline static thread_local IoScope* observer_ = nullptr;
    static std::uint8_t io_class(const char* prefix) noexcept {
        if (observer_) {
            for (std::size_t i = 0; i < observer_->count_; ++i)
                if (std::strcmp(prefix, observer_->counters_[i].prefix) == 0)
                    return static_cast<std::uint8_t>(i + 1);
        }
        return 0;
    }
    // Scope the owner to the transfer, including retries and both sides
    // of a move, before the new extent is linked into the run.
    struct Transfer {
        IoScope* scope = observer_;
        IoScope::Owner previous;
        StoreMemory::Traffic* prior;
        Transfer(const Part& part, int fd) noexcept
            : prior(std::exchange(StoreMemory::target, part.traffic)) {
            if (scope) previous = std::exchange(scope->owner_, IoScope::Owner{fd, part.io_class});
        }
        ~Transfer() {
            StoreMemory::target = prior;
            if (scope) scope->owner_ = previous;
        }
    };
    struct Extent {
        Part* owner = nullptr;
        std::uint64_t first = 0, base = 0, length = 0;
    };
    // Borrow one frame as a directory, only once a move needs it.
    // Zero and single-slot budgets keep the contiguous representation.
    using Directory = std::array<Extent, page_bytes / sizeof(Extent)>;
    // One-based links and the inclusive last byte keep the hash, recency
    // and valid interval [begin, size()) within the frame's four words.
    using Index = std::uint16_t;
    struct Links { Index prev, next; };
    struct alignas(8) Line {
        Part* owner;
        std::uint64_t last;
        Index bucket, chain;
        Links age, sibling;
        std::uint16_t stamp;
        std::uint16_t begin : 15, changed : 1;
        union {
            std::array<unsigned char, page_bytes> data;
            Directory pieces;
        };
        // A page keeps the bytes it was allocated with: [begin, size()) tells
        // which of them have been written, and nothing reads the others.
        Line() noexcept {}
        std::uint64_t offset() const noexcept { return last - last % page_bytes; }
        std::size_t size() const noexcept { return last % page_bytes + 1; }
    };
    static_assert(sizeof(Line) == page_bytes + 32);
    struct Frames {
        static constexpr std::size_t maximum = std::numeric_limits<Index>::max() / 4;
        static constexpr std::size_t normal = CacheDefaults::default_spill_bytes / sizeof(Line);
        static constexpr std::size_t initial = 15, block = 128;
        // Only a view cutting through the last block can split it. Add
        // the rest in place when the view returns its share of the pool.
        struct Piece {
            std::unique_ptr<Line[]> data;
            std::size_t count = 0;
            std::unique_ptr<Piece> more;
            Line& operator[](std::size_t i) noexcept {
                if (i < count) return data[i];
                return (*more)[i - count];
            }
        };
        // Retain the ordinary inline directory. A larger allowance extends
        // the final piece, without a second lookup table or wider links.
        std::array<Piece, 1 + (normal - initial + block - 1) / block> pieces;
        // Used includes the directory frame. Only local pages need a first spill.
        std::size_t held = 0;
        Index issued = 0, base = 1, free = 0, used = 0, internal = 0;
        struct Queue { Index front = 0, back = 0, pending = 0; };
        Queue recent, outside;
        // During a clock rollover each old stamp and its replacement must
        // fit together in the upper half until all frames have been visited.
        static constexpr std::uint32_t half = UINT32_C(1) << 15;
        static_assert(2 * maximum < half);
        std::uint32_t clock = 0, origin = 0;
        Index pending_free = 0;

        Line& operator[](Index id) noexcept {
#ifdef PF_SCRATCH_LINE_WORK
            PF_SCRATCH_LINE_WORK();
#endif
            if (id <= initial) return pieces[0][id - 1];
            const auto i = id - initial - 1;
            const auto which = std::min<std::size_t>(i / block, pieces.size() - 2);
            return pieces[1 + which][i - which * block];
        }
        Index& bucket(const Part& part, std::uint64_t first) noexcept;
        void issue() noexcept;
        Index find(const Part& part, std::uint64_t first) noexcept;
        void remove(Queue& queue, Line& line) noexcept;
        void push(Queue& queue, Index id, Line& line) noexcept;
        Index newer(Index a, Index b) noexcept;
        void retire(Index id) noexcept;
        Index reuse(Index& root) noexcept;
        Index& available() noexcept { return free ? free : pending_free; }
        void advance() noexcept;
        void touch(Index id) noexcept;
        void erase(Index id) noexcept;
        Index insert(Part& part, std::uint64_t last) noexcept;
    };
    Directory* extents() const noexcept { return extents_; }
    static std::shared_ptr<ScratchRun>& active() noexcept { static thread_local std::shared_ptr<ScratchRun> slot; return slot; }
    mutable std::mutex mutex_;
    std::shared_ptr<ScratchFile> file_;
    std::string directory_;
    bool attached_ = false;
    Part* head_ = nullptr;
    const std::size_t budget_;
    std::shared_ptr<StoreMemory> memory_;
    LiveMemory living_;
    StoreLease page_charge_;
    std::size_t data_held_ = 0; // taken off the process's data limit for the views
    bool hold_data_limit(std::size_t views) noexcept;
    void account_pages() noexcept {
        if (memory_) page_charge_.resize(Store::pages,
            lines_.held * sizeof(Line) + view_bytes_ + split_bytes_);
    }
    // The pages that the run may have, and those that it takes for now.
    std::size_t most_slots_, slots_;
    std::size_t view_bytes_ = 0, split_bytes_ = 0;
    std::shared_ptr<WorkFiles> work_files_ = WorkFiles::start();
    Frames lines_;
    Directory* extents_ = nullptr;

    template<class Copy>
    void reserve(Part& part, std::uint64_t end, Copy copy);
    void reserve(Part& part, std::uint64_t end) {
        reserve(part, end, [](auto, auto, auto) { return false; });
    }
    void spill();
    bool grow() noexcept { return std::exchange(slots_, most_slots_) < most_slots_; }
    // While the run may have more pages, a file that can't be written doesn't end it. It goes
    // on in memory then, and the answer is false.
    template<class Write>
    bool write_or_grow(Write write) {
        try {
            write();
            return true;
        } catch (const AuxiliaryScratchIoError&) {
            if (!grow()) throw;
        } catch (const ReportScratchIoError&) {
            if (!grow()) throw;
        }
        return false;
    }
    std::size_t line_limit() const noexcept {
        return std::min(slots_, (pool_bytes() - view_bytes_ - split_bytes_) / sizeof(Line));
    }
    bool fit_rows(Part& part, std::uint64_t bytes) noexcept;
    void release_rows(Part& part) noexcept;
    void store_rows(Part& part);
    void write_locked(Part& part, std::uint64_t offset, const void* data, std::size_t length);
    static std::uint64_t capacity_for(std::uint64_t end) noexcept;
    void allocate_cache(std::size_t needed);
    bool stage(Part& part, std::uint64_t offset, const void* data, std::size_t length);
    void zero(Part& part, std::uint64_t end);
    static constexpr std::size_t batch_bytes = ScratchIoPolicy{}.write_batch_bytes;
    static constexpr std::size_t batch_pages = batch_bytes / page_bytes;
    static_assert(batch_pages && batch_pages * page_bytes == batch_bytes);
    void flush_pages(ScratchFile& file, Line& line);
    void write_back(Line& line);
    void write_back(Part& part);
    void forget(const Part& part) noexcept;
    bool copy_resident(const Part& part, std::uint64_t at, unsigned char* out,
                       std::size_t length) noexcept;
    Extent* spare_extent();
    void reserve_suffix(Part& part, std::uint64_t end);
    Extent span(const Part& part, std::uint64_t at) const noexcept;
    template<class TransferBytes>
    void transfer_bytes(const Part& part, std::uint64_t offset, std::size_t length,
                        TransferBytes transfer) const;
    void read_extent(const Part& part, std::uint64_t offset, unsigned char* out,
                     std::size_t length) const;
    std::uint64_t gap(std::uint64_t length, std::uint64_t base = 0) const noexcept;
    template<class Copy>
    void relocate(Part& part, std::uint64_t capacity, Copy copy);
    void unlink_part(Part& part) noexcept;
    void make_room();
    Index acquire(Part& part, std::uint64_t first);
    template<class Read>
    Line* lookup(Part& part, std::uint64_t first, std::size_t begin, std::size_t end, Read& source);
};

// Run-owned positional scratch: an anonymous, close-on-exec file for an empty
// owner, or checked slab copies when bound. Without a slab, open() selects an
// explicitly attached arena, or the original mkstemp/unlink/pwrite/pread backend.
// Sparse growth reads as zero in both modes, including reused arena chunks;
// reads beyond the logical end still fail with EIO. No implicit attachment
// or RAM fallback. clear() releases the region and its mapped windows.
class ScratchFile {
public:
    // Existing clean-read window; independent of the selected write quantum.
    static constexpr std::size_t kCacheBytes = 64 * 1024;

    enum class IoRaiser { report_sink, auxiliary };
    explicit ScratchFile(IoRaiser raiser = IoRaiser::report_sink) : io_raiser_(raiser) {}
    ScratchFile(const ScratchFile&) = delete;
    ScratchFile& operator=(const ScratchFile&) = delete;
    ScratchFile(ScratchFile&& other) noexcept { *this = std::move(other); }
    ScratchFile& operator=(ScratchFile&& other) noexcept {
        if (this != &other) {
            clear();
            fd_ = std::exchange(other.fd_, -1);
            disk_ = std::move(other.disk_);
            directory_ = std::move(other.directory_);
            slab_ = std::move(other.slab_);
            resource_ = other.resource_;
            arena_ = std::exchange(other.arena_, nullptr);
            region_ = std::move(other.region_);
            other.region_.size = 0;
            io_raiser_ = other.io_raiser_;
            cache_state_ = other.cache_state_;
            other.cache_state_ &= kBoundedCacheBit;
            scratch_io_policy_ = other.scratch_io_policy_;
        }
        return *this;
    }
    ~ScratchFile() { clear(); }

    // Binding is a begin/reset operation. Keep shared ownership, never a byte
    // view: every access below goes through the slab's checked copy API.
    void bind_scratch(const std::shared_ptr<ScratchSlab>& slab, ScratchResource resource) {
        if (slab) (void)slab->region(resource);
        clear();
        slab_ = slab;
        resource_ = resource;
        if (slab_) slab_->reset(resource_);
    }
    // Optional diagnostic identity; set before open(), including lazy opens.
    // Default unknown, retained by clear/reopen and moves; file mode ignores
    // it. ScratchFile remains noncopyable; owners cloning a store reapply it.
    // IdPairStore uses separate labels for its data and index files.
    // Another label is curve (equity scratch shared by SpillCurve/read windows).
    // Rehash replacement files inherit their index label before open();
    // prefixes are never identities.
    void set_store(ScratchStore store) noexcept { region_.store = store; }

    // Opt in before opening. Only the ledger/phase consumers request this;
    // existing scratch users keep their established I/O behavior.
    void bound_cache() {
        if (disk_backed()) throw std::logic_error("scratch cache policy changed after open");
        enable_bounded_cache();
    }
    // Capture before any backing is opened; clear/reopen and moves retain it.
    // The existing bounded-cache opt-in determines which disk files batch I/O.
    void set_scratch_io_policy(const ScratchIoPolicy& policy) {
        if (opened() || slab_)
            throw coded<std::invalid_argument>(RunFailureCode::setting_rejected,
                {{"input", "scratch_io_policy"}, {"reason", "frozen"}},
                "scratch I/O policy changed after open or binding");
        scratch_io_policy_ = policy;
    }
    const ScratchIoPolicy& scratch_io_policy() const noexcept { return scratch_io_policy_; }
    void set_directory(const std::string& value) {
        if (arena_) return;
        if (disk_backed() && directory_ != value)
            throw std::logic_error("scratch directory changed after spill");
        directory_ = value;
    }
    void clear() noexcept {
        if (arena_) arena_->release_region(region_);
        arena_ = nullptr;
        if (fd_ >= 0 && !shared_disk()) {
            if (disk_) disk_->counted.reset();
            if (::close(fd_) == 0 && quota()) quota()->closed();
        }
        fd_ = -1;
        disk_.reset();
        set_clean_bytes_read(0);
        reset_disk_write_bytes();
        // resource_ was validated at bind. Clearing reuses the same allocation
        // and binding; a later empty-owner bind explicitly restores disk mode.
        if (slab_) slab_->reset(resource_);
    }
    bool opened() const noexcept { return disk_backed() || arena_ != nullptr; }
    void attribute(Store id) noexcept {
        if (StoreMemory::observe && disk_ && disk_->run && disk_->run->memory())
            disk_->traffic = &disk_->run->memory()->traffic[static_cast<unsigned>(id)];
    }
    bool arena_backed() const noexcept { return arena_ != nullptr; }
    // Non-borrowing disk-backed file test; descriptor() borrows for real fd use.
    bool disk_backed() const noexcept { return fd_ >= 0 || shared_disk(); }
    bool run_owned() const noexcept { return disk_ && disk_->run; }
    bool shared_disk() const noexcept { return run_owned() && !disk_->external; }
    bool shares_history_cache(std::size_t pages) const noexcept {
        return disk_ && disk_->run && disk_->run->funds(pages);
    }
    std::uint64_t backing_reads() const noexcept { return disk_ ? disk_->reads : 0; }
    std::uint64_t backing_read_bytes() const noexcept { return disk_ ? disk_->read_bytes : 0; }
    // Get the offset before reading a shared extent through descriptor().
    // The descriptor alone also serves as a nonthrowing identity check.
    std::uint64_t mapping_offset() const {
        if (!shared_disk()) return 0;
        disk_io([&] {
            std::lock_guard<std::mutex> lock(disk_->run->mutex_);
            disk_->run->write_back(*disk_);
        });
        return disk_->base;
    }
    // Lend a completed numeric report a contiguous address range. The owner
    // must unmap it before closing or changing the extent of this file.
    void* map_report_rows(std::size_t bytes) const;
    // The same for a file of the run at work that holds nothing yet. The space is
    // made first, so a full disk is an error here and no signal at a later write.
    // The bytes are whatever stood there before.
    void* map_space(std::size_t bytes);
    int descriptor() const noexcept {
        if (shared_disk()) return disk_->run->descriptor();
        if (quota()) quota()->borrow_descriptor();
        return fd_;
    }
    // Backing extent diagnostic, not heap, allocated filesystem blocks or RSS.
    // Arena values include chunk rounding; disk values are current st_size.
    std::uint64_t storage_bytes() const {
        if (slab_) throw std::logic_error("scratch occupancy requires a file or arena");
        if (arena_) return region_.chunks.size() * ScratchArena::kChunkBytes;
        if (shared_disk()) return disk_->size;
        if (fd_ < 0) return 0;
        struct stat info{};
        int result;
        do { result = ::fstat(fd_, &info); } while (result != 0 && errno == EINTR);
        if (result != 0) io_error(errno, "scratch extent");
        if (info.st_size < 0) io_error(EIO, "scratch extent");
        return static_cast<std::uint64_t>(info.st_size);
    }
    // Inline ScratchFile storage belongs to the containing owner. Observe only
    // external requested C++ storage and an owned ordinary file's current
    // extent. In particular, descriptor() would change last-close ownership.
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        struct PreserveErrno {
            int value;
            ~PreserveErrno() { errno = value; }
        } preserve_errno{errno};
        if (!out.visit(*this)) return;
        ::pineforge::observe_owned_storage(out, directory_);
        if (out.claim(region_.chunks.data()))
            out.metadata(out.product(region_.chunks.capacity(), sizeof(std::uint32_t)));
        if (disk_ && out.claim(disk_.get())) out.metadata(sizeof(*disk_));
        if (disk_ && disk_->external) disk_->run->observe(out);
        if (shared_disk()) {
            out.backing(disk_->size);
            disk_->run->observe(out);
            return;
        }
        if (quota()) {
            if (out.claim(quota())) out.metadata(sizeof(*quota()));
            quota()->observe_owned_storage(out);
        }
        if (slab_) {
            // Shared slab/control ownership has no public observation contract.
            out.incomplete(OwnedStorageUnsupported::scratch_slab);
            return;
        }
        if (arena_) {
            // The attached arena and its fd are borrowed here. Only this
            // file's chunk-directory allocation above is known to be owned.
            out.incomplete(OwnedStorageUnsupported::scratch_arena);
            return;
        }
        if (fd_ >= 0) {
            // Avoid error rendering/allocations and preserve the caller's
            // errno as well as file contents, offset and quota borrowing state.
            struct stat info{};
            int result;
            do { result = ::fstat(fd_, &info); } while (result != 0 && errno == EINTR);
            if (result != 0 || info.st_size < 0)
                out.incomplete(OwnedStorageUnsupported::scratch_extent);
            else
                out.backing(static_cast<std::uint64_t>(info.st_size));
        }
    }
    // Rebase a positional file after its owner has proved a complete head
    // chunk dead. The owner translates its logical offsets; no borrowed view
    // escapes. Arena mode returns the chunks through the existing allocator.
    // Disk mode moves the surviving suffix in fixed windows, then truncates;
    // it works on disk filesystems without COLLAPSE_RANGE support as well.
    void release_prefix(std::uint64_t bytes) {
        if (bytes == 0) return;
        if (slab_) throw std::logic_error("scratch head release requires a file or arena");
        if (bytes % ScratchArena::kChunkBytes != 0)
            io_error(EINVAL, "scratch head release alignment");
        if (arena_) {
            arena_io([&] { arena_->release_prefix(region_, bytes); });
            return;
        }
        const auto extent = storage_bytes();
        if (bytes > extent) io_error(EINVAL, "scratch head release extent");
        std::array<unsigned char, kCacheBytes> window;
        const auto kept = extent - bytes;
        for (std::uint64_t offset = 0; offset < kept;) {
            const auto count = static_cast<std::size_t>(
                std::min<std::uint64_t>(window.size(), kept - offset));
            read(bytes + offset, window.data(), count);
            write(offset, window.data(), count);
            offset += count;
        }
        truncate(kept);
    }
    void truncate(std::uint64_t bytes) {
        if (slab_) throw std::logic_error("scratch truncate requires a file or arena");
        check_extent(bytes, 0, arena_ != nullptr, io_raiser_);
        if (arena_) {
            arena_io([&] { arena_->truncate(region_, bytes); });
            return;
        }
        if (shared_disk()) {
            disk_io([&] { disk_->run->resize(*disk_, bytes); });
            return;
        }
        std::optional<ScratchFileQuota::Growth> reservation;
        if (quota()) reservation.emplace(*quota(), bytes);
        int result;
        do { result = ::ftruncate(fd_, static_cast<off_t>(bytes)); }
        while (result != 0 && errno == EINTR);
        if (result != 0) io_error(errno, "report scratch truncate");
        if (reservation) {
            reservation->truncated(bytes);
            reservation->finish();
        }
    }
    void open(const char* prefix, const std::shared_ptr<WorkFiles>* files = nullptr) {
        if (slab_) return;
        if (opened()) return;
        if (auto* arena = ScratchArena::attached()) {
            if (mode() == QuotaMode::managed) RunQuota::from_environment().check();
            bind_arena_cache();
            arena_io([&] { arena->open_region(region_); });
            arena_ = arena;
            return;
        }
        if (auto run = ScratchRun::current()) {
            auto part = std::make_unique<ScratchRun::Part>();
            disk_io([&] { run->attach(directory_); });
            part->io_class = ScratchRun::io_class(prefix);
            if (StoreMemory::observe && run->memory())
                part->traffic = &run->memory()->transfers[prefix];
            part->run = std::move(run);
#ifdef PINEFORGE_READ_COUNTERS
            if (read_counters::observer) read_counters::observer->open(part.get(), prefix);
#endif
            disk_ = std::move(part);
            return;
        }
        const bool in_memory = work_files_in_memory();
        std::string refusal;
        int directory_error = 0;
        bool memory = false;
        const auto directory = in_memory ? std::string_view() :
            visit_scratch_directory(directory_, directory_error, memory,
            scratch_directory_filesystem_type, [&](std::string_view part) { refusal += part; });
        if (directory.empty() && !in_memory) {
            // Keep the resolver's errno and the established typed raiser for
            // bounded and unbounded stores alike.
            io_error(directory_error, refusal.c_str());
        }
        ScratchPath name;
        if (mode() == QuotaMode::managed) {
            const auto artifact = region_.store == ScratchStore::curve
                ? QuotaArtifact::curve : QuotaArtifact::table;
            disk_ = std::make_unique<ScratchRun::Part>();
            disk_->quota = std::make_unique<ScratchFileQuota>(artifact);
        } else if (auto counted = files ? *files : WorkFiles::next()) {
            // A run hands over its own count for its one file.
            disk_ = std::make_unique<ScratchRun::Part>();
            disk_->counted = std::make_unique<WorkFiles::File>(std::move(counted));
        }
        const int opened = in_memory ? open_memory_file() :
            name.build(directory, directory.back() == '/' ? "" : "/", prefix, "-XXXXXX")
            ? ::mkstemp(name.data()) : -1;
        if (opened < 0) {
            const int error = errno;
            if (quota()) quota()->create_failed();
            disk_.reset();
            if (refusal.empty()) io_error(error, "scratch create");
            io_error(error, scratch_create_message("scratch create", std::string(directory), refusal).c_str());
        }
        try {
            if (quota()) {
                const int error = quota()->created(opened);
                if (error != 0) io_error(error, "scratch backing");
            }
        } catch (...) {
            ::close(opened);
            ::unlink(name.data());
            disk_.reset();
            throw;
        }
        if (!in_memory && ::unlink(name.data()) != 0) {
            const int error = errno;
            ::close(opened);
            disk_.reset();
            io_error(error, "scratch unlink");
        }
        if (quota()) quota()->unlinked();
        if (::fcntl(opened, F_SETFD, FD_CLOEXEC) == -1) {
            const int error = errno;
            const int result = ::close(opened);
            if (result == 0 && quota()) quota()->closed();
            disk_.reset();
            io_error(error, "scratch cloexec");
        }
        fd_ = opened;
        if (disk_ && disk_->counted) disk_->counted->opened(fd_);
        if (bounded_cache_enabled() && !in_memory) {
#if defined(__linux__)
            struct statfs backing{};
            if (::fstatfs(fd_, &backing) != 0) {
                const int error = errno;
                clear();
                io_error(error, "scratch backing");
            }
            // These are memory filesystems, not an external row source.
            if (scratch_filesystem_is_memory(backing.f_type)) {
                clear();
                io_error(ENODEV, "scratch requires disk backing");
            }
            const int error = ::posix_fadvise(fd_, 0, 0, POSIX_FADV_RANDOM);
            if (error != 0) {
                clear();
                io_error(error, "scratch random access");
            }
#elif defined(__APPLE__)
            if (::fcntl(fd_, F_NOCACHE, 1) == -1) {
                const int error = errno;
                clear();
                io_error(error, "scratch uncached access");
            }
#endif
        }
    }
    // The count of the run in progress, else of the given one, else of the next one on this
    // thread. A writer that uses no ScratchFile adds its own file to it. Null without a limit.
    static std::shared_ptr<WorkFiles> work_files(const std::shared_ptr<ScratchRun>& last = nullptr) {
        const auto& run = ScratchRun::active() ? ScratchRun::active() : last;
        return run ? run->work_files_ : WorkFiles::next();
    }
    // The open file that holds these bytes, which is the one of the run where it keeps all in one. It is
    // -1 where no file does. Unlike descriptor() this borrows nothing.
    int number() const noexcept { return shared_disk() ? disk_->run->descriptor(false) : fd_; }
    // Explicit arena-only path. Reserve the whole chunk directory now, before
    // the first write; max_bytes may be zero (a sub-chunk arena share).
    // Ordinary open() and all existing report regions keep their policy.
    void open_bounded(const char* /*prefix*/, std::uint64_t max_bytes) {
        if (slab_)
            throw std::logic_error("bounded scratch requires an arena region");
        if (opened()) {
            if (!arena_ || region_.max_bytes != max_bytes)
                throw std::logic_error("bounded scratch policy changed after open");
            return;
        }
        auto* arena = ScratchArena::attached();
        if (!arena) throw std::logic_error("bounded scratch requires an attached arena");
        check_extent(max_bytes, 0, true, io_raiser_);
        if (mode() == QuotaMode::managed) RunQuota::from_environment().check();
        bind_arena_cache();
        arena_io([&] { arena->open_region(region_, max_bytes); });
        arena_ = arena;
    }
    // Monotone, zero-filled growth, for sparse hash indexes and similar
    // ftruncate users. Does not shrink or open the file. Arena mode claims
    // chunks without a sizing syscall; file mode uses fstat + ftruncate.
    // A bounded caller can supply the arena size required for this extent.
    // Only an exhaustion uses it; zero preserves report users' chunk demand.
    void ensure_size(std::uint64_t bytes, std::uint64_t needed_bytes_lower_bound = 0) {
        if (slab_) {
            slab_->extend(resource_, bytes);
            return;
        }
        check_extent(bytes, 0, arena_ != nullptr, io_raiser_);
        if (!opened()) throw std::logic_error("scratch growth before open");
        if (arena_) {
            arena_io([&] { arena_->ensure_size(region_, bytes, needed_bytes_lower_bound); });
            return;
        }
        if (shared_disk()) {
            if (bytes > disk_->size) truncate(bytes);
            return;
        }
        std::optional<ScratchFileQuota::Growth> reservation;
        if (quota()) reservation.emplace(*quota(), bytes);
        struct stat status{};
        int result;
        do { result = ::fstat(fd_, &status); } while (result != 0 && errno == EINTR);
        if (result != 0) io_error(errno, "scratch size");
        if (status.st_size >= static_cast<off_t>(bytes)) {
            if (reservation) reservation->finish();
            return;
        }
        do { result = ::ftruncate(fd_, static_cast<off_t>(bytes)); }
        while (result != 0 && errno == EINTR);
        if (result != 0) io_error(errno, "scratch resize");
        if (reservation) {
            reservation->truncated(bytes);
            reservation->finish();
        }
    }
    static void check_extent(std::uint64_t offset, std::size_t length, bool arena = false,
                             IoRaiser raiser = IoRaiser::report_sink) {
        const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
        if (offset > maximum || length > maximum - offset) {
            if (raiser == IoRaiser::auxiliary)
                throw AuxiliaryScratchIoError(EFBIG, "scratch offset exhausted");
            throw ReportScratchIoError(EFBIG, "scratch offset exhausted",
                                      {{"reason", arena ? "arena_io" : "scratch_io"}});
        }
    }
    // One positional transfer for adapters that already own a retry loop and
    // observe actual short transfers (IdPairScratchFile's fixture counters).
    // File mode returns the syscall result/errno, including EINTR; arena/slab
    // mode copies the same prefix or throws its existing typed failure.
    // No descriptor escape: even fixture prefix writes select the arena.
    ssize_t write_some(std::uint64_t offset, const void* data, std::size_t length) {
        check_extent(offset, length, arena_ != nullptr, io_raiser_);
        // This window-edge cap is inert for current users: IdPairScratchFile
        // does not enable bound_cache(), and cache-bound users call write().
        const auto count = std::min(length, bounded_cache_enabled()
            ? kCacheBytes - static_cast<std::size_t>(offset % kCacheBytes)
            : static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
        if (slab_) slab_->write_at(resource_, offset, data, count);
        else if (arena_) arena_io([&] { arena_->write(region_, offset, data, count); });
        else if (shared_disk()) {
            disk_io([&] { disk_->run->write(*disk_, offset, data, count); });
        } else {
            std::optional<ScratchFileQuota::Growth> reservation;
            if (quota()) reservation.emplace(*quota(), length == 0 ? 0 : offset + length);
            prepare_write();
            const auto chunk = admit(offset, write_transfer_size(count));
            const ssize_t written = ::pwrite(fd_, data, chunk, static_cast<off_t>(offset));
            if (written > 0 && StoreMemory::current()) StoreMemory::current()->transfer(true, written);
            if (written > 0) account_write(static_cast<std::uint64_t>(written));
            if (written > 0) count_pages(offset + static_cast<std::uint64_t>(written), static_cast<std::uint64_t>(written));
            if (reservation && written >= 0) {
                if (written > 0) reservation->wrote(offset + static_cast<std::uint64_t>(written));
            }
            if (written > 0 && bounded_cache_enabled()
                && scratch_io_policy_.write_batch_bytes == 0)
                flush_write_batch();
            if (reservation && written >= 0) {
                reservation->finish();
            }
            return written;
        }
        return static_cast<ssize_t>(count);
    }
    ssize_t read_some(std::uint64_t offset, void* data, std::size_t length) const {
        check_extent(offset, length, arena_ != nullptr, io_raiser_);
        // This window cap is likewise inert for current users: IdPairScratchFile
        // leaves bound_cache() off, and cache-bound users call read().
        const auto count = std::min(length, bounded_cache_enabled() ? kCacheBytes
            : static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
        if (slab_) slab_->read_at(resource_, offset, data, count);
        else if (arena_) read_arena(offset, data, count);
        else if (shared_disk()) {
            disk_io([&] { disk_->run->read(*disk_, offset, data, count); });
        }
        else {
            // Retry a failed discard before admitting another read batch.
            if (bounded_cache_enabled() && clean_bytes_read() == kCacheBytes)
                discard_clean_cache();
            const auto chunk = std::min(count, bounded_cache_enabled()
                ? kCacheBytes - clean_bytes_read()
                : static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
            const auto received = ::pread(fd_, data, chunk, static_cast<off_t>(offset));
            if (received > 0 && StoreMemory::current()) StoreMemory::current()->transfer(false, received);
            if (received > 0 && bounded_cache_enabled()) {
                add_clean_bytes(static_cast<std::uint32_t>(received));
                if (clean_bytes_read() == kCacheBytes) discard_clean_cache();
            }
            return received;
        }
        return static_cast<ssize_t>(count);
    }
    // A shared extent may have to move on growth. Its owner can supply the
    // old bytes from memory, one transfer at a time, without changing the
    // logical size. The callback runs under the lock and must not enter scratch.
    template<class Copy>
    void reserve_from_cache(std::uint64_t end, Copy copy) {
        if (!shared_disk() || end <= disk_->reserved) return;
        check_extent(end, 0, false, io_raiser_);
        disk_io([&] {
            std::lock_guard<std::mutex> lock(disk_->run->mutex_);
            disk_->run->reserve(*disk_, end, copy);
        });
    }
    // For stores whose offsets never escape as raw disk addresses. Reserve
    // the suffix before a page store sizes its file, just as for an append.
    void ensure_positional_size(std::uint64_t end) {
        if (shared_disk() && end > disk_->reserved) {
            check_extent(end, 0, false, io_raiser_);
            disk_io([&] {
                std::lock_guard<std::mutex> lock(disk_->run->mutex_);
                disk_->run->reserve_suffix(*disk_, end);
            });
        }
        ensure_size(end);
    }
    void write_positional(std::uint64_t offset, const void* data, std::size_t length) {
        if (!shared_disk()) return write(offset, data, length);
        check_extent(offset, length, false, io_raiser_);
        disk_io([&] { disk_->run->write_positional(*disk_, offset, data, length); });
    }
    void write(std::uint64_t offset, const void* data, std::size_t length) {
        if (slab_) {
            slab_->write_at(resource_, offset, data, length);
            return;
        }
        check_extent(offset, length, arena_ != nullptr, io_raiser_);
        if (arena_) {
            arena_io([&] { arena_->write(region_, offset, data, length); });
            return;
        }
        if (shared_disk()) {
            disk_io([&] { disk_->run->write(*disk_, offset, data, length); });
            return;
        }
        std::optional<ScratchFileQuota::Growth> reservation;
        if (quota() && length != 0) reservation.emplace(*quota(), offset + length);
        const auto* bytes = static_cast<const unsigned char*>(data);
        std::size_t written = 0;
        while (written < length) {
            prepare_write();
            const auto chunk = admit(offset + written, write_transfer_size(length - written));
            const ssize_t count = ::pwrite(fd_, bytes + written, chunk,
                                           static_cast<off_t>(offset + written));
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) io_error(count < 0 ? errno : EIO, "scratch write");
            if (StoreMemory::current()) StoreMemory::current()->transfer(true, count);
            written += static_cast<std::size_t>(count);
            if (reservation) reservation->wrote(offset + written);
            account_write(static_cast<std::uint64_t>(count));
            count_pages(offset + written, static_cast<std::uint64_t>(count));
            if (bounded_cache_enabled() && scratch_io_policy_.write_batch_bytes == 0)
                flush_write_batch();
        }
        if (reservation) reservation->finish();
    }
    void read(std::uint64_t offset, void* data, std::size_t length) const {
        if (slab_) {
            slab_->read_at(resource_, offset, data, length);
            return;
        }
        check_extent(offset, length, arena_ != nullptr, io_raiser_);
        if (arena_) {
            read_arena(offset, data, length);
            return;
        }
        if (shared_disk()) {
            disk_io([&] { disk_->run->read(*disk_, offset, data, length); });
            return;
        }
        auto* bytes = static_cast<unsigned char*>(data);
        std::size_t received = 0;
        while (received < length) {
            // Retry a failed discard before admitting another read batch.
            if (bounded_cache_enabled() && clean_bytes_read() == kCacheBytes)
                discard_clean_cache();
            const auto chunk = std::min(length - received, bounded_cache_enabled()
                ? kCacheBytes - clean_bytes_read()
                : static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
            const ssize_t count = ::pread(fd_, bytes + received, chunk,
                                          static_cast<off_t>(offset + received));
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) io_error(count < 0 ? errno : EIO, "scratch read");
            if (StoreMemory::current()) StoreMemory::current()->transfer(false, count);
            received += static_cast<std::size_t>(count);
            if (bounded_cache_enabled()) {
                add_clean_bytes(static_cast<std::uint32_t>(count));
                if (clean_bytes_read() == kCacheBytes) discard_clean_cache();
            }
        }
    }
    const std::string& directory() const noexcept { return directory_; }

private:
    friend class ScratchRun;
    ScratchFileQuota* quota() const noexcept { return disk_ ? disk_->quota.get() : nullptr; }
    // How much of a write may go in one piece. Refuses it when the run is over its limit.
    std::size_t admit(std::uint64_t offset, std::size_t bytes) const {
        return disk_ && disk_->counted ? disk_->counted->admit(offset, bytes) : bytes;
    }
    // In a container with a limit the pages of a file don't wait for the disk without an end.
    void count_pages(std::uint64_t end, std::uint64_t bytes) const {
        if (const int error = pages_written(fd_, bytes, end)) io_error(error, "scratch write");
    }
    void write_pages(std::uint64_t at, iovec* spans, std::size_t count, std::size_t bytes);
    void make_space(std::uint64_t at, std::size_t bytes);
    template<class Operation> void disk_io(Operation operation) const {
        try { operation(); }
        catch (const ReportScratchIoError& error) {
            if (io_raiser_ == IoRaiser::auxiliary) throw AuxiliaryScratchIoError(error);
            throw;
        }
    }
    void bind_arena_cache() {
        if (auto run = ScratchRun::current()) {
            disk_ = std::make_unique<ScratchRun::Part>();
            disk_->external = true;
            disk_->run = std::move(run);
        }
    }
    void read_arena(std::uint64_t offset, void* data, std::size_t length) const {
        arena_io([&] {
            if (!disk_ || offset > region_.size || length > region_.size - offset)
                return arena_->read(region_, offset, data, length);
            disk_->run->read_source(*disk_, region_.size, offset, data, length,
                [&](std::uint64_t at, void* bytes, std::size_t n) {
                    arena_->read(region_, at, bytes, n);
                });
        }, false);
    }
    template<class Operation> void arena_io(Operation operation, bool mutation = true) const {
        if (mutation && disk_) disk_->run->invalidate(*disk_);
        try { operation(); }
        catch (const ReportScratchIoError& error) {
            const auto& failure = error.run_failure();
            // The arena's capacity/backing contract is unchanged. I/O raised
            // for an auxiliary table retains that table's code and errno.
            if (io_raiser_ == IoRaiser::auxiliary
                && failure.code == RunFailureCode::report_sink_failed
                && failure.args && *failure.args == "{\"reason\":\"arena_io\"}")
                throw AuxiliaryScratchIoError(error);
            throw;
        }
    }
    [[noreturn]] void io_error(int error, const char* operation) const {
        if (io_raiser_ == IoRaiser::auxiliary)
            throw AuxiliaryScratchIoError(error, operation);
        throw ReportScratchIoError(error, operation, {{"reason", "scratch_io"}});
    }
    // The clean-read window stays fixed. Write batching counts successful
    // bytes, not touched pages, allocation size or physical memory.
    void discard_clean_cache() const {
        if (!bounded_cache_enabled()) return;
#if defined(__linux__)
        const int error = ::posix_fadvise(fd_, 0, 0, POSIX_FADV_DONTNEED);
        if (error != 0) io_error(error, "scratch discard cache");
#endif
        set_clean_bytes_read(0);
    }
    void prepare_write() {
        if (!bounded_cache_enabled() || disk_write_bytes() == 0) return;
        if (scratch_io_policy_.write_batch_bytes != 0
            && disk_write_bytes() < scratch_io_policy_.write_batch_bytes) return;
        flush_write_batch();
    }
    std::size_t write_transfer_size(std::size_t requested) const noexcept {
        const auto representable = std::min(requested,
            static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
        if (!bounded_cache_enabled() || scratch_io_policy_.write_batch_bytes == 0)
            return representable;
        return static_cast<std::size_t>(std::min<std::uint64_t>(representable,
            scratch_io_policy_.write_batch_bytes - disk_write_bytes()));
    }
    void account_write(std::uint64_t bytes) {
        if (!bounded_cache_enabled()) return;
        if (bytes > std::numeric_limits<std::uint64_t>::max() - disk_write_bytes())
            io_error(EOVERFLOW, "scratch write byte counter");
        disk_write_bytes() += bytes;
    }
    void flush_write_batch() {
        // A preconstructed owner may have opened before admission. Never
        // put a durability barrier in the evaluation's spill path either.
        if (ScratchRun::installed()) {
            reset_disk_write_bytes();
            return;
        }
        // Independent bounded files retain the explicit standalone policy.
#if defined(__linux__)
        int result;
        do { result = ::fdatasync(fd_); } while (result != 0 && errno == EINTR);
        if (result != 0) io_error(errno, "scratch flush cache window");
#elif defined(__APPLE__)
        // Preserve the established positive-policy F_NOCACHE path. Zero
        // additionally requires completion of the successful write transfer.
        if (scratch_io_policy_.write_batch_bytes == 0) {
            int result;
            do { result = ::fsync(fd_); } while (result != 0 && errno == EINTR);
            if (result != 0) io_error(errno, "scratch flush cache window");
        }
#endif
        // Only the successful byte count triggers sync; a far-back update
        // followed by a tail append cannot flush once per offset change.
        discard_clean_cache();
        reset_disk_write_bytes();
    }
    static constexpr std::uint32_t kBoundedCacheBit =
        std::uint32_t{1} << (std::numeric_limits<std::uint32_t>::digits - 1);
    static constexpr std::uint32_t kCleanBytesMask = kBoundedCacheBit - 1;

    bool bounded_cache_enabled() const noexcept {
        return (cache_state_ & kBoundedCacheBit) != 0;
    }
    void enable_bounded_cache() noexcept { cache_state_ |= kBoundedCacheBit; }
    std::uint32_t clean_bytes_read() const noexcept {
        return cache_state_ & kCleanBytesMask;
    }
    void set_clean_bytes_read(std::uint32_t bytes) const noexcept {
        cache_state_ = (cache_state_ & kBoundedCacheBit) | bytes;
    }
    void add_clean_bytes(std::uint32_t bytes) const noexcept {
        set_clean_bytes_read(clean_bytes_read() + bytes);
    }
    // Region::size is arena extent while arena_ is set and the disk write
    // counter otherwise; no operation observes both meanings at once.
    std::uint64_t& disk_write_bytes() noexcept { return region_.size; }
    std::uint64_t disk_write_bytes() const noexcept { return region_.size; }
    void reset_disk_write_bytes() noexcept { region_.size = 0; }

    int fd_ = -1;
    IoRaiser io_raiser_ = IoRaiser::report_sink;
    ScratchResource resource_ = ScratchResource::cohort;
    mutable std::uint32_t cache_state_ = 0;
    std::string directory_;
    // Physical backing only; logical table records and hash folds are shared
    // by both backends. No region base/payload pointer is retained here.
    std::shared_ptr<ScratchSlab> slab_;
    ScratchArena* arena_ = nullptr;
    ScratchArena::Region region_;
    // Read traffic stays 64 KiB; the disk-only counter remains a full
    // uint64_t in region_.size for every declared quantum.
    ScratchIoPolicy scratch_io_policy_{};
    // One pointer for the managed physical owner or a run's logical extent.
    std::unique_ptr<ScratchRun::Part> disk_;
};

inline void ScratchRun::attach(const std::string& directory) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (work_files_) work_files_->require_limit();
    if (attached_) return;
    if (work_files_in_memory()) {
        attached_ = true; // without a directory
        return;
    }
    // The result directory governs every part, even the first one opened.
    // Validate it only when a disk user actually attaches.
    const auto& requested = directory_.empty() ? directory : directory_;
    std::string refusal;
    int error = 0;
    auto selected = resolve_scratch_directory(requested, refusal, error);
    if (selected.empty()) throw ReportScratchIoError(error, refusal.c_str());
    if (!requested.empty()) {
        std::uint64_t type = 0;
        const int checked = scratch_directory_filesystem_type(selected.c_str(), type);
        if (checked && checked != ENOTSUP)
            throw ReportScratchIoError(checked, "scratch create");
    }
    directory_ = std::move(selected);
    attached_ = true;
}

inline int ScratchRun::descriptor(bool borrow) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!file_) return -1;
    return borrow ? file_->descriptor() : file_->fd_;
}

// Linear hashing: one bucket per issued frame. The low half of the
// directory doubles one bucket at a time, never by rehashing the cache.
inline ScratchRun::Index& ScratchRun::Frames::bucket(const Part& part, std::uint64_t first) noexcept {
    auto key = (reinterpret_cast<std::uintptr_t>(&part) >> 3) + first / page_bytes;
    key ^= key >> 16;
    key *= UINT64_C(0x9e3779b97f4a7c15);
    key ^= key >> 32;
    auto at = key & (2 * base - 1);
    if (at >= issued) at -= base;
    return (*this)[static_cast<Index>(at + 1)].bucket;
}

inline void ScratchRun::Frames::issue() noexcept {
    auto& fresh = (*this)[++issued];
    fresh.bucket = 0;
    fresh.sibling = {};
    free = issued;
    if (issued == 1) return;
    // Bucket numbers are one-based; the new bucket splits its low twin.
    auto& low = (*this)[issued - base].bucket;
    Index* link = &low;
    while (*link) {
        auto& line = (*this)[*link];
        if (&bucket(*line.owner, line.offset()) == &low) {
            link = &line.chain;
        } else {
            const auto id = *link;
            *link = line.chain;
            line.chain = fresh.bucket;
            fresh.bucket = id;
        }
    }
    if (issued == 2 * base) base = issued;
}

inline ScratchRun::Index ScratchRun::Frames::find(const Part& part, std::uint64_t first) noexcept {
    if (!part.cached) return 0;
    auto id = part.external ? outside.front : recent.front;
    const auto& hot = (*this)[id];
    if (hot.owner == &part && hot.offset() == first) return id;
    id = bucket(part, first);
    while (id) {
        const auto& line = (*this)[id];
        if (line.owner == &part && line.offset() == first) return id;
        id = line.chain;
    }
    return 0;
}

inline void ScratchRun::Frames::remove(Queue& queue, Line& line) noexcept {
    const auto pair = line.age;
    if (queue.pending && &(*this)[queue.pending] == &line) queue.pending = pair.next;
    if (pair.prev) (*this)[pair.prev].age.next = pair.next;
    else queue.front = pair.next;
    if (pair.next) (*this)[pair.next].age.prev = pair.prev;
    else queue.back = pair.prev;
}

inline void ScratchRun::Frames::push(Queue& queue, Index id, Line& line) noexcept {
    if (clock >= half - 1) advance();
    line.stamp = (++clock) ^ origin;
    line.age = {0, queue.front};
    if (queue.front) (*this)[queue.front].age.prev = id;
    else queue.back = id;
    queue.front = id;
}

inline ScratchRun::Index ScratchRun::Frames::newer(Index a, Index b) noexcept {
    if (!a || !b) return a ? a : b;
    return ((*this)[a].stamp ^ origin) > ((*this)[b].stamp ^ origin) ? a : b;
}

inline void ScratchRun::Frames::touch(Index id) noexcept {
    auto& line = (*this)[id];
    if (line.stamp == (clock ^ origin)) return;
    auto& queue = line.owner->external ? outside : recent;
    remove(queue, line);
    push(queue, id, line);
}

// A hole retains its position in the old recency order. Reuse the
// detached sibling links for a max heap, branching by successive stamp
// bits. Paths have at most 32 edges regardless of the number of slots.
inline void ScratchRun::Frames::retire(Index id) noexcept {
    auto* link = clock >= half && ((*this)[id].stamp ^ origin) < half ? &pending_free : &free;
    for (std::uint32_t bit = 1; *link; bit <<= 1) {
        auto& old = (*this)[*link];
        if (newer(id, *link) == id) {
            (*this)[id].sibling = old.sibling;
            std::swap(*link, id);
        }
        auto& children = (*this)[*link].sibling;
        link = ((*this)[id].stamp & bit) ? &children.next : &children.prev;
    }
    (*this)[id].sibling = {};
    *link = id;
}

inline ScratchRun::Index ScratchRun::Frames::reuse(Index& root) noexcept {
    const auto id = root;
    auto* link = &root;
    auto children = (*this)[id].sibling;
    for (;;) {
        const auto next = newer(children.prev, children.next);
        *link = next;
        if (!next) return id;
        auto& promoted = (*this)[next].sibling;
        const auto below = promoted;
        promoted = children;
        link = next == children.prev ? &promoted.prev : &promoted.next;
        children = below;
    }
}

// Before the recency clock wraps, merge the two recency queues and the
// holes newest-first, one entry per promotion. New promotions rank above
// the entire merge. Flipping the origin then makes the upper half low
// again without a pass over the cache, even on a very long live run.
inline void ScratchRun::Frames::advance() noexcept {
    if (clock == half - 1) {
        recent.pending = recent.front;
        outside.pending = outside.front;
        pending_free = std::exchange(free, Index{0});
        clock = half + maximum;
    }
    const auto id = newer(newer(recent.pending, outside.pending), pending_free);
    if (!id) {
        origin ^= half;
        clock -= half;
        return;
    }
    auto& line = (*this)[id];
    const auto top = half + static_cast<std::uint32_t>(maximum);
    if (id == pending_free) reuse(pending_free);
    else {
        auto& queue = line.owner->external ? outside : recent;
        queue.pending = line.age.next;
    }
    line.stamp = (top - (clock - top)) ^ origin;
    if (!line.owner) retire(id);
}

inline void ScratchRun::Frames::erase(Index id) noexcept {
    auto& line = (*this)[id];
    auto& part = *line.owner;
    auto* link = &bucket(part, line.offset());
    while (*link != id) link = &(*this)[*link].chain;
    *link = line.chain;
    const auto peer = line.sibling;
    if (peer.prev) (*this)[peer.prev].sibling.next = peer.next;
    else part.cached = peer.next;
    if (peer.next) (*this)[peer.next].sibling.prev = peer.prev;
    remove(part.external ? outside : recent, line);
    if (!part.external) --internal;
    --used;
    line.owner = nullptr;
    retire(id);
}

inline ScratchRun::Index ScratchRun::Frames::insert(Part& part, std::uint64_t last) noexcept {
    if (!available() && issued < held) issue();
    const auto id = reuse(available());
    auto& line = (*this)[id];
    line.owner = &part;
    line.last = last;
    line.begin = 0;
    line.changed = false;
    line.chain = std::exchange(bucket(part, line.offset()), id);
    line.sibling = {0, part.cached};
    if (part.cached) (*this)[part.cached].sibling.prev = id;
    part.cached = id;
    push(part.external ? outside : recent, id, line);
    if (!part.external) ++internal;
    ++used;
    return id;
}

// Only the run's physical file uses this path. The spans point at the
// original pages; on a short transfer resume within the first unsent one.
inline void ScratchFile::write_pages(std::uint64_t at, iovec* spans, std::size_t count,
                                     std::size_t bytes) {
    if (count == 1) return write(at, spans->iov_base, bytes);
    check_extent(at, bytes);
    std::optional<ScratchFileQuota::Growth> reservation;
    if (quota()) reservation.emplace(*quota(), at + bytes);
    admit(at, bytes); // a batch is always smaller than what may go in one piece
    while (count) {
        const auto n = ::pwritev(fd_, spans, static_cast<int>(count), static_cast<off_t>(at));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) io_error(n < 0 ? errno : EIO, "scratch write");
        if (StoreMemory::current()) StoreMemory::current()->transfer(true, n);
        at += static_cast<std::size_t>(n);
        if (reservation) reservation->wrote(at);
        count_pages(at, static_cast<std::uint64_t>(n));
        auto done = static_cast<std::size_t>(n);
        while (count && done >= spans->iov_len) {
            done -= spans->iov_len;
            ++spans;
            --count;
        }
        if (done) {
            spans->iov_base = static_cast<unsigned char*>(spans->iov_base) + done;
            spans->iov_len -= done;
        }
    }
    if (reservation) reservation->finish();
}

inline void ScratchRun::spill() {
    if (file_) return;
    // Only this physical file creates an inode and registers quota. Keep
    // the resident images authoritative until the entire migration succeeds.
    Scope physical(nullptr);
    auto file = std::make_shared<ScratchFile>();
    file->set_directory(directory_);
    file->bound_cache();
    // Creation belongs to the run. Only subsequent I/O belongs to a store.
    try {
        file->open("pineforge-run", &work_files_);
    } catch (const ReportScratchIoError& error) {
        throw AuxiliaryScratchIoError(error);
    }
    file->cache_state_ = 0; // buffered positional I/O, never a durability barrier
    // A retry starts with a new file, including pages sent before a
    // previous attempt failed. Shared rows stay with their live views.
    for (auto id = lines_.recent.back; id; id = lines_[id].age.prev)
        lines_[id].changed = true;
    for (auto id = lines_.recent.back; id;) {
        auto& line = lines_[id];
        id = line.age.prev;
        if (line.changed) flush_pages(*file, line);
    }
    file_ = std::move(file);
}

inline void ScratchRun::allocate_cache(std::size_t needed) {
    while (lines_.held < needed && lines_.held < line_limit()) {
        const auto at = lines_.held;
        const auto piece = at < Frames::initial ? 0 :
            std::min(lines_.pieces.size() - 1, 1 + (at - Frames::initial) / Frames::block);
        const auto end = piece + 1 == lines_.pieces.size()
            ? Frames::maximum : Frames::initial + piece * Frames::block;
        auto* block = &lines_.pieces[piece];
        while (block->more) block = block->more.get();
        if (block->count) {
            const auto available = pool_bytes() - view_bytes_ - split_bytes_ - at * sizeof(Line);
            if (available < sizeof(Frames::Piece) + sizeof(Line)) return;
            block->more.reset(new (std::nothrow) Frames::Piece);
            if (!block->more) {
                most_slots_ = slots_ = at;
                return;
            }
            split_bytes_ += sizeof(Frames::Piece);
            block = block->more.get();
        }
        const auto count = std::min(line_limit(), end) - at;
        block->data.reset(new (std::nothrow) Line[count]);
        if (!block->data) {
            most_slots_ = slots_ = at;
            return;
        }
        block->count = count;
        lines_.held += count;
        account_pages();
#ifdef PINEFORGE_READ_COUNTERS
        if (read_counters::observer)
            read_counters::observer->cache(this, lines_.held * sizeof(Line) + view_bytes_ + split_bytes_,
                                           pool_bytes(), sizeof(*this), "pool");
#endif
    }
}

inline bool ScratchRun::stage(Part& part, std::uint64_t offset, const void* data,
                              std::size_t length) {
    // Before the first spill the same LRU holds every byte, including
    // zero-filled gaps. An optional allocation failure goes straight to disk.
    const auto end = offset + length;
    const auto pages = [](std::uint64_t n) { return n / page_bytes + (n % page_bytes != 0); };
    const auto need = pages(std::max(part.size, end)) - pages(part.size);
    // Admit the entire write, including its gap, before modifying a page.
    if (!lines_.held) allocate_cache(1);
    if (need > line_limit() - lines_.internal) return false;
    allocate_cache(lines_.internal + static_cast<std::size_t>(need));
    if (need > lines_.held - lines_.internal) return false;
    auto at = std::min(part.size, offset);
    while (at < end) {
        const auto first = at - at % page_bytes;
        const auto last = std::min(end, first + page_bytes);
        Index id;
        if (first < part.size) {
            id = lines_.find(part, first);
        } else {
            // Staging takes the first reusable position in recency order.
            const auto guest = lines_.outside.front;
            if (guest && lines_.newer(guest, lines_.available()) == guest) lines_.erase(guest);
            id = lines_.insert(part, last - 1);
        }
        lines_.touch(id);
        auto& line = lines_[id];
        const auto start = data ? std::min(last, std::max(offset, at)) : last;
        if (start > at) std::memset(line.data.data() + (at - first), 0, start - at);
        if (start < last)
            std::memcpy(line.data.data() + (start - first),
                        static_cast<const unsigned char*>(data) + (start - offset), last - start);
        line.last = std::max(line.last, last - 1);
        at = last;
    }
    part.size = std::max(part.size, end);
    return true;
}

inline void ScratchRun::flush_pages(ScratchFile& file, Line& line) {
    const auto& part = *line.owner;
    const Transfer transfer(part, file.fd_);
#ifdef PINEFORGE_READ_COUNTERS
    const read_counters::Extent extent(&part);
#endif
    // Group by address, not age. Start at a batch boundary in a dense
    // run, but cross it to collect both ends of a shorter run.
    const auto position = [&](const Line& page) {
        const auto piece = span(part, page.offset());
        return piece.base + (page.offset() - piece.first);
    };
    std::array<Line*, 2 * batch_pages - 1> pages;
    std::size_t first = batch_pages - 1, past = first + 1;
    pages[first] = &line;
    auto at = position(line);
    const auto prepend = [&] {
        const auto& front = *pages[first];
        if (front.begin || !front.offset()) return false;
        const auto id = lines_.find(part, front.offset() - page_bytes);
        if (!id) return false;
        auto& prev = lines_[id];
        if (!prev.changed || prev.size() != page_bytes || position(prev) + page_bytes != at)
            return false;
        pages[--first] = &prev;
        at -= page_bytes;
        return true;
    };
    while (at % batch_bytes && past - first < batch_pages && prepend()) {}
    while (past - first < batch_pages) {
        const auto& back = *pages[past - 1];
        if (back.size() != page_bytes) break;
        const auto id = lines_.find(part, back.offset() + page_bytes);
        if (!id) break;
        auto& next = lines_[id];
        if (!next.changed || next.begin || position(next) != at + (past - first) * page_bytes)
            break;
        pages[past++] = &next;
    }
    while (past - first < batch_pages && prepend()) {}
    std::array<iovec, batch_pages> spans;
    std::size_t bytes = 0;
    for (auto i = first; i < past; ++i) {
        auto& page = *pages[i];
        const auto size = page.size() - page.begin;
        spans[i - first] = {page.data.data() + page.begin, size};
        bytes += size;
    }
    file.write_pages(at + pages[first]->begin, spans.data(), past - first, bytes);
    for (auto i = first; i < past; ++i) pages[i]->changed = false;
}

inline void ScratchRun::write_back(Line& line) {
    if (line.changed && file_) flush_pages(*file_, line);
}

inline void ScratchRun::write_back(Part& part) {
    if (!file_) return;
    // A descriptor reader asks for a snapshot at mapping_offset(). Keep
    // the shared rows live even when another part has opened the file.
    if (part.rows) {
        const Transfer transfer(part, file_->fd_);
#ifdef PINEFORGE_READ_COUNTERS
        const read_counters::Extent extent(&part);
#endif
        for (std::size_t at = 0; at < part.size;) {
            const auto n = std::min<std::size_t>(part.size - at, batch_bytes);
            file_->write(part.base + at, part.rows + at, n);
            at += n;
        }
        return;
    }
    for (auto id = part.cached; id; id = lines_[id].sibling.next)
        write_back(lines_[id]);
}

inline void ScratchRun::forget(const Part& part) noexcept {
    while (part.cached) lines_.erase(part.cached);
}

// Moves must not compete with the working set for cache slots. A miss
// leaves the caller free to refill the whole transfer from the old extent.
inline bool ScratchRun::copy_resident(const Part& part, std::uint64_t at, unsigned char* out,
                                      std::size_t length) noexcept {
    while (length) {
        const auto first = at - at % page_bytes;
        const auto id = lines_.find(part, first);
        if (!id) return false;
        const auto& line = lines_[id];
        const auto within = static_cast<std::size_t>(at - first);
        const auto n = std::min(length, page_bytes - within);
        if (line.begin > within || line.size() < within + n) return false;
        std::memcpy(out, line.data.data() + within, n);
        at += n;
        out += n;
        length -= n;
    }
    return true;
}

inline void ScratchRun::unlink_part(Part& part) noexcept {
    if (!part.reserved) return;
    if (auto* pieces = extents()) {
        auto* kept = pieces->data();
        for (const auto& piece : *pieces) {
            if (!piece.owner) break;
            if (piece.owner != &part) *kept++ = piece;
        }
        std::fill(kept, pieces->data() + pieces->size(), Extent{});
    }
    auto** at = &head_;
    while (*at != &part) at = &(*at)->next;
    *at = part.next;
    part.next = nullptr;
    part.reserved = 0;
}

inline ScratchRun::Extent* ScratchRun::spare_extent() {
    if (!file_ || lines_.held < 2) return nullptr;
    if (auto* pieces = extents()) {
        for (auto& piece : *pieces)
            if (!piece.owner) return &piece;
        return nullptr;
    }
    // Keep the frame's hash bucket live, but never reissue its payload.
    make_room();
    if (!lines_.available()) lines_.issue();
    auto& slot = lines_[lines_.reuse(lines_.available())];
    ++lines_.used;
    extents_ = ::new (&slot.pieces) Directory{};
    return extents_->data();
}

// Part::reserved counts the whole logical file. A suffix starts at the
// previous capacity; all boundaries therefore fall between cache pages.
inline ScratchRun::Extent ScratchRun::span(const Part& part, std::uint64_t at) const noexcept {
    Extent prefix{nullptr, 0, part.base, part.reserved};
    if (auto* pieces = extents()) {
        for (const auto& piece : *pieces) {
            if (!piece.owner) break;
            if (piece.owner != &part) continue;
            if (at >= piece.first && at - piece.first < piece.length) return piece;
            prefix.length = std::min(prefix.length, piece.first);
        }
    }
    return prefix;
}

template<class TransferBytes>
inline void ScratchRun::transfer_bytes(const Part& part, std::uint64_t offset, std::size_t length,
                                       TransferBytes transfer) const {
    for (std::size_t done = 0; done < length;) {
        const auto piece = span(part, offset + done);
        const auto within = offset + done - piece.first;
        const auto n = std::min<std::uint64_t>(length - done, piece.length - within);
        transfer(piece.base + within, done, n);
        done += n;
    }
}

inline void ScratchRun::read_extent(const Part& part, std::uint64_t offset, unsigned char* out,
                                    std::size_t length) const {
    transfer_bytes(part, offset, length, [&](auto pos, auto done, auto n) {
        file_->read(pos, out + done, n);
    });
}

inline std::uint64_t ScratchRun::gap(std::uint64_t length, std::uint64_t base) const noexcept {
    constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
    for (;;) {
        const auto start = base;
        const auto skip = [&](std::uint64_t pos, std::uint64_t bytes) {
            if (base < pos + bytes && (pos <= base || pos - base < length)) base = pos + bytes;
        };
        for (auto* other = head_; other; other = other->next)
            skip(other->base, span(*other, 0).length);
        if (auto* pieces = extents())
            for (const auto& piece : *pieces) {
                if (!piece.owner) break;
                skip(piece.base, piece.length);
            }
        if (length > maximum - base) return maximum;
        if (base == start) return base;
    }
}

inline ScratchRun::Part::~Part() {
    if (!run) return;
    std::lock_guard<std::mutex> lock(run->mutex_);
    if (rows) run->release_rows(*this);
    run->forget(*this);
    run->unlink_part(*this);
}

inline std::uint64_t ScratchRun::capacity_for(std::uint64_t end) noexcept {
    constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
    std::uint64_t capacity = 64 * 1024;
    while (capacity < end && capacity <= maximum / 2) capacity *= 2;
    return capacity < end ? maximum : capacity;
}

template<class Copy>
inline void ScratchRun::reserve(Part& part, std::uint64_t end, Copy copy) {
    // map_report_rows borrows the current extent only. Owners unmap before
    // changing its length and acquire their next view by logical offset.
    // In-place writes (including to a live view) must still bypass lookup.
    if (end > part.size) part.mapped = false;
    if (end <= part.reserved) return;
    constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
    // All bases are mapping-aligned. Reserving space does not itself grow
    // the file. Reuse gaps left by retired owners before extending its end.
    const auto capacity = capacity_for(end);
    if (part.reserved) {
        const auto extra = capacity - part.reserved;
        const auto after = part.base + part.reserved;
        if (span(part, 0).length == part.reserved && after <= maximum - extra
            && gap(extra, after) == after) {
            part.reserved = capacity;
            return;
        }
    }
    relocate(part, capacity, copy);
}

template<class Copy>
inline void ScratchRun::relocate(Part& part, std::uint64_t capacity, Copy copy) {
    const auto base = gap(capacity);
    if (base == static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()))
        throw ReportScratchIoError(EFBIG, "scratch extent growth");
    // The old address stays authoritative until a complete copy succeeds.
    // Cache keys name logical pages, so a move preserves hot lines.
    if (file_ && part.size && !part.rows) {
        const Transfer moving(part, file_->fd_);
#ifdef PINEFORGE_READ_COUNTERS
        const read_counters::Extent relocation(&part, true);
#endif
        std::array<unsigned char, ScratchFile::kCacheBytes> transfer;
        for (std::uint64_t at = 0; at < part.size;) {
            const auto n = std::min<std::uint64_t>(part.size - at, transfer.size());
            if (!copy(at, transfer.data(), n)) {
                for (auto page = at; part.cached && page < at + n; page += page_bytes)
                    if (const auto id = lines_.find(part, page)) write_back(lines_[id]);
                read_extent(part, at, transfer.data(), n);
            }
            file_->write(base + at, transfer.data(), n);
            at += n;
        }
        // A successful copy from memory also put those pages in the new file.
        for (auto id = part.cached; id; id = lines_[id].sibling.next)
            lines_[id].changed = false;
    }
    unlink_part(part);
    auto** at = &head_;
    while (*at && (*at)->base < base) at = &(*at)->next;
    part.base = base;
    part.reserved = capacity;
    part.next = *at;
    *at = &part;
}

inline void ScratchRun::zero(Part& part, std::uint64_t end) {
    // A new file hole is already zero. A gap in a recycled extent may
    // contain a previous owner's bytes; clear only that overlap.
    if (end <= part.size) return;
    const Transfer transfer(part, file_->fd_);
    const auto physical = file_->storage_bytes();
    static constexpr std::array<unsigned char, page_bytes> zeros{};
    transfer_bytes(part, part.size, end - part.size, [&](auto pos, auto, auto length) {
        const auto stale = physical > pos ? std::min(length, physical - pos) : 0;
        for (std::uint64_t at = 0; at < stale;) {
            std::array<iovec, batch_pages> spans;
            const auto start = at;
            std::size_t count = 0;
            while (at < stale && count < spans.size()) {
                const auto n = std::min<std::uint64_t>(stale - at, zeros.size());
                spans[count++] = {const_cast<unsigned char*>(zeros.data()), static_cast<std::size_t>(n)};
                at += n;
            }
            file_->write_pages(pos + start, spans.data(), count, at - start);
        }
        if (pos + length > physical) file_->ensure_size(pos + length);
    });
    part.size = end;
}

inline void ScratchRun::resize(Part& part, std::uint64_t bytes) {
#ifdef PINEFORGE_READ_COUNTERS
    const read_counters::Extent extent(&part);
#endif
    std::lock_guard<std::mutex> lock(mutex_);
    if (part.rows && bytes != part.size) {
        if (!bytes) {
            release_rows(part);
        } else {
            if (bytes > part.size) reserve(part, bytes);
            if (fit_rows(part, bytes)) {
                part.size = bytes;
                return;
            }
            store_rows(part);
        }
    }
    if (bytes < part.size) {
        part.mapped = false;
        // Trim just the affected pages, or walk the owner's entries if
        // the removed range is wider than the whole cache.
        const auto first = bytes - bytes % page_bytes;
        const auto trim = [&](Index id) {
            auto& line = lines_[id];
            if (line.offset() + line.begin >= bytes) lines_.erase(id);
            else line.last = std::min(line.last, bytes - 1);
        };
        if (!bytes) {
            forget(part);
        } else if ((part.size - first) / page_bytes > lines_.used) {
            for (auto id = part.cached; id;) {
                const auto next = lines_[id].sibling.next;
                trim(id);
                id = next;
            }
        } else {
            for (auto at = first; at < part.size; at += page_bytes)
                if (const auto id = lines_.find(part, at)) trim(id);
        }
        part.size = bytes;
        if (!bytes) unlink_part(part);
    } else if (bytes > part.size) {
        reserve(part, bytes);
        while (!file_) {
            if (stage(part, part.size, nullptr, bytes - part.size)) return;
            write_or_grow([&] { spill(); });
        }
        zero(part, bytes);
    }
}

inline void ScratchRun::make_room() {
    allocate_cache(lines_.used + 1);
    if (lines_.used < lines_.held) return;
    // Only external lines may give way before the first successful spill.
    auto victim = lines_.outside.back;
    if (!victim && !file_ && !write_or_grow([&] { spill(); })) return make_room();
    const auto local = lines_.recent.back;
    if (file_ && (!victim || (local && lines_.newer(victim, local) == victim))) victim = local;
    if (!write_or_grow([&] { write_back(lines_[victim]); })) return make_room();
    lines_.erase(victim);
}

inline ScratchRun::Index ScratchRun::acquire(Part& part, std::uint64_t first) {
    if (!lines_.held || part.mapped) return 0;
    if (const auto id = lines_.find(part, first)) {
        lines_.touch(id);
        return id;
    }
    make_room();
    // Start with an empty interval at the page end. Only successfully
    // read or written bytes can extend it.
    const auto id = lines_.insert(part, first + page_bytes - 1);
    lines_[id].begin = page_bytes;
    return id;
}

template<class Read>
inline ScratchRun::Line* ScratchRun::lookup(Part& part, std::uint64_t first,
                                          std::size_t begin, std::size_t end, Read& source) {
    const auto id = acquire(part, first);
    if (!id) return nullptr;
    auto& line = lines_[id];
    if (line.begin <= begin && line.size() >= end) return &line;
    const auto length = std::min<std::uint64_t>(page_bytes, part.size - first);
    write_back(line);
    try {
        source(first, line.data.data(), length);
    } catch (...) {
        lines_.erase(id);
        throw;
    }
    ++part.reads;
    part.read_bytes += length;
    // A report goes over a store five times at most and needs no more pages for it. A run that
    // goes over one on every bar does.
    if (part.read_bytes / 8 > part.size) grow();
    line.begin = 0;
    line.last = first + length - 1;
    return &line;
}

inline void ScratchRun::read(Part& part, std::uint64_t offset, void* data, std::size_t length) {
    read_source(part, part.size, offset, data, length,
        [&](std::uint64_t at, void* out, std::size_t n) {
            const Transfer transfer(part, file_->fd_);
            read_extent(part, at, static_cast<unsigned char*>(out), n);
        });
}

template<class Read>
inline void ScratchRun::read_source(Part& part, std::uint64_t extent, std::uint64_t offset,
                                    void* data, std::size_t length, Read source) {
#ifdef PINEFORGE_READ_COUNTERS
    const read_counters::Extent reading(&part);
#endif
    std::lock_guard<std::mutex> lock(mutex_);
    if (part.external) {
        allocate_cache(1);
        part.size = extent;
    }
    if (offset > part.size || length > part.size - offset)
        throw ReportScratchIoError(EIO, "scratch read");
    if (part.rows) {
        if (length) std::memcpy(data, part.rows + offset, length);
        return;
    }
    auto* out = static_cast<unsigned char*>(data);
    while (length) {
        const auto first = offset - offset % page_bytes;
        const auto within = static_cast<std::size_t>(offset - first);
        const auto n = std::min(length, page_bytes - within);
        const auto* line = lookup(part, first, within, within + n, source);
        if (!line) {
            source(offset, out, length);
            ++part.reads;
            part.read_bytes += length;
            return;
        }
        std::memcpy(out, line->data.data() + within, n);
        out += n;
        offset += n;
        length -= n;
    }
}

inline void ScratchRun::write(Part& part, std::uint64_t offset, const void* data, std::size_t length) {
    if (!length) return;
#ifdef PINEFORGE_READ_COUNTERS
    const read_counters::Extent extent(&part);
#endif
    std::lock_guard<std::mutex> lock(mutex_);
    const auto end = offset + length;
    reserve(part, end, [&](auto at, auto* out, auto n) {
        return copy_resident(part, at, out, n);
    });
    write_locked(part, offset, data, length);
}

inline void ScratchRun::reserve_suffix(Part& part, std::uint64_t end) {
    if (!part.rows && part.reserved && end > part.reserved) {
        if (auto* piece = spare_extent()) {
            const auto capacity = capacity_for(end);
            const auto extra = capacity - part.reserved;
            const auto base = gap(extra);
            if (base == static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()))
                throw ReportScratchIoError(EFBIG, "scratch extent growth");
            *piece = {&part, part.reserved, base, extra};
            part.reserved = capacity;
        }
    }
}

inline void ScratchRun::write_positional(Part& part, std::uint64_t offset,
                                         const void* data, std::size_t length) {
    if (!length) return;
#ifdef PINEFORGE_READ_COUNTERS
    const read_counters::Extent extent(&part);
#endif
    std::lock_guard<std::mutex> lock(mutex_);
    const auto end = offset + length;
    reserve_suffix(part, end);
    reserve(part, end, [&](auto at, auto* out, auto n) {
        return copy_resident(part, at, out, n);
    });
    write_locked(part, offset, data, length);
}

inline void ScratchRun::write_locked(Part& part, std::uint64_t offset,
                                     const void* data, std::size_t length) {
    const auto end = offset + length;
    if (part.rows) {
        if (end <= part.size || fit_rows(part, end)) {
            std::memcpy(part.rows + offset, data, length);
            part.size = std::max(part.size, end);
            return;
        }
        store_rows(part);
    }
    while (!file_) {
        if (stage(part, offset, data, length)) return;
        write_or_grow([&] { spill(); });
    }
    const auto first = offset - offset % page_bytes;
    const auto last = end - 1 - (end - 1) % page_bytes;
    const auto* bytes = static_cast<const unsigned char*>(data);
    const auto direct = [&](std::size_t count) {
        const Transfer transfer(part, file_->fd_);
        transfer_bytes(part, offset, count, [&](auto pos, auto done, auto n) {
            file_->write(pos, bytes + done, n);
        });
    };
    if (length < page_bytes && lines_.held && !part.mapped && !part.external) {
        // A record can straddle two pages. Finish both admissions and any
        // disjoint write-back before changing either half of the record.
        const auto separate = [&](const Line& line) {
            return offset > line.last + 1 || end < line.offset() + line.begin;
        };
        const auto prepare = [&](std::uint64_t page) {
            auto& line = lines_[acquire(part, page)];
            if (separate(line)) write_back(line);
            return &line;
        };
        auto* head = prepare(first);
        auto* tail = first == last ? nullptr : prepare(last);
        zero(part, offset);
        const auto store = [&](Line& line) {
            const auto page = line.offset();
            const auto at = std::max(offset, page);
            const auto stop = std::min(end, page + page_bytes);
            const auto lo = static_cast<std::uint16_t>(at - page);
            if (separate(line)) {
                line.begin = lo;
                line.last = stop - 1;
            } else {
                line.begin = std::min(line.begin, lo);
                line.last = std::max(line.last, stop - 1);
            }
            std::memcpy(line.data.data() + lo, bytes + (at - offset), stop - at);
            line.changed = true;
        };
        // With only one page slot the second admission evicted the first.
        if (head == tail) direct(last - offset);
        else store(*head);
        if (tail) store(*tail);
    } else {
        // A direct write retires whole pages. Only the two ends can have
        // changed bytes that the transfer will not replace. No page behind
        // the end of the part is in memory, so nobody looks for one there.
        const auto held = part.size;
        const auto preserve = [&](std::uint64_t page) {
            if (page >= held) return;
            if (const auto id = lines_.find(part, page)) {
                auto& line = lines_[id];
                if (page + line.begin < offset || line.last >= end) write_back(line);
            }
        };
        if (offset != first) preserve(first);
        if (end % page_bytes) preserve(last);
        zero(part, offset);
        const auto discard = [&](bool complete) {
            for (auto page = first; part.cached && page <= last && page < held; page += page_bytes) {
                const auto id = lines_.find(part, page);
                if (id && (complete || !lines_[id].changed)) lines_.erase(id);
            }
        };
        try {
            direct(length);
        } catch (...) {
            // A short transfer can make clean copies stale. Changed lines
            // still own their bytes, even inside the requested range.
            discard(false);
            throw;
        }
        discard(true);
    }
    part.size = std::max(part.size, end);
}

inline void ScratchRun::store_rows(Part& part) {
    // Only the owner changing its extent can give up shared rows. Another
    // part spilling must not detach a view that can still be edited.
    spill();
    write_back(part);
    release_rows(part);
}

inline void ScratchRun::observe(OwnedStorage& out) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!out.visit(*this)) return;
    out.metadata(sizeof(*this) + (file_ ? sizeof(ScratchFile) : 0));
    pineforge::observe_owned_storage(out, directory_);
    out.payload(lines_.held * page_bytes + view_bytes_);
    out.metadata(lines_.held * (sizeof(Line) - page_bytes) + split_bytes_);
    if (file_ && file_->quota()) {
        out.metadata(sizeof(Part) + sizeof(ScratchFileQuota));
        file_->quota()->observe_owned_storage(out);
    }
}

// Some owners hand on only that a write failed. When a run went over the limit of its files,
// that is the reason of its failure: answers with its text and puts its code into value.
inline std::string work_file_reason(std::string text, RunFailureValue& value,
                                    const std::shared_ptr<ScratchRun>& last) {
    const auto files = ScratchFile::work_files(last);
    auto refusal = files ? files->refusal() : RunFailureValue{};
    if (refusal.code == RunFailureCode::none) return text;
    value = std::move(refusal);
    return files->message();
}
} // namespace pineforge::detail
