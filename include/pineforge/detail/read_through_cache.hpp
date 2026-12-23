#pragma once

#include <pineforge/detail/scratch_backing.hpp>
#include <pineforge/detail/store_memory.hpp>
#ifdef PINEFORGE_READ_COUNTERS
#include <pineforge/detail/read_counters.hpp>
#endif

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace pineforge::detail {

struct ReadThroughCacheKey {
    std::uint64_t backing_identity = 0;
    std::uint64_t generation = 0;
    std::uint64_t page_number = 0;
};
inline bool operator==(ReadThroughCacheKey a, ReadThroughCacheKey b) noexcept {
    return a.backing_identity == b.backing_identity && a.generation == b.generation
        && a.page_number == b.page_number;
}
inline bool operator!=(ReadThroughCacheKey a, ReadThroughCacheKey b) noexcept { return !(a == b); }

enum class ReadThroughCacheReplacement : std::uint32_t { direct_mapped, clock, lru };
enum class ReadThroughCacheWritePolicy : std::uint32_t { write_through, write_back };

struct ReadThroughCachePolicy {
    std::size_t capacity_bytes = 0;
    std::size_t page_size = 0;
    ReadThroughCacheReplacement replacement = ReadThroughCacheReplacement::direct_mapped;
    ReadThroughCacheWritePolicy write_policy = ReadThroughCacheWritePolicy::write_through;
};

// Completed bytes, including a prefix completed before failure. Only an
// explicit backing guarantee permits restoration of a failed put's old tag.
// A short "ok" is an I/O error, never a successful fill or an unchanged write.
struct ReadThroughCacheIoResult {
    ScratchStatus status = ScratchStatus::ok;
    std::size_t transferred_bytes = 0;
    bool unchanged_on_failure = false;
    const ReportScratchIoError* failure = nullptr;
};
struct ReadThroughCacheBacking {
    void* context = nullptr;
    ReadThroughCacheIoResult (*read)(void*, ReadThroughCacheKey, ScratchBuffer) noexcept = nullptr;
    ReadThroughCacheIoResult (*write)(void*, ReadThroughCacheKey, ScratchBytes) noexcept = nullptr;
};
struct ReadThroughCacheAllocator {
    void* context = nullptr;
    void* (*allocate)(void*, std::size_t) noexcept = nullptr;
    void (*deallocate)(void*, void*, std::size_t) noexcept = nullptr;

    // One charge per allocated piece. The owning run may have ended
    // before a retained reader finally releases its last piece.
    template<Store id>
    static ReadThroughCacheAllocator shared() noexcept {
        if (!StoreMemory::current()) return {};
        return {nullptr, [](void*, std::size_t bytes) noexcept -> void* {
            if (bytes > std::numeric_limits<std::size_t>::max() - sizeof(StoreLease)) return nullptr;
            StoreLease lease;
            if (lease.resize(id, bytes, false) != bytes) return nullptr;
            auto* block = ::operator new(bytes + sizeof(StoreLease), std::nothrow);
            if (!block) return nullptr;
            return ::new (block) StoreLease(std::move(lease)) + 1;
        }, [](void*, void* block, std::size_t) noexcept {
            auto* lease = static_cast<StoreLease*>(block) - 1;
            lease->~StoreLease();
            ::operator delete(lease);
        }};
    }
};

// The owner supplies journal ordering, rollback-only state and publication.
// Every write in write-back mode, including bypass, goes through this port.
// discard_allowed is affirmative only after owner rollback/abandonment.
struct ReadThroughCacheTransactionOrder {
    void* context = nullptr;
    ReadThroughCacheIoResult (*write)(void*, ReadThroughCacheKey, ScratchBytes) noexcept = nullptr;
    bool (*discard_allowed)(void*) noexcept = nullptr;
};
struct ReadThroughCacheStats {
    std::uint64_t get_calls = 0;
    std::uint64_t put_calls = 0;
    std::uint64_t pin_calls = 0;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t bypass_reads = 0;
    std::uint64_t backing_read_bytes = 0;
    std::uint64_t backing_write_bytes = 0;
    std::uint64_t evictions = 0;
    std::uint64_t dirty_evictions = 0;
    std::uint64_t allocation_bypass_count = 0;
    std::uint64_t current_pins = 0;
    std::uint64_t pin_high_water = 0;
    std::uint64_t current_payload_bytes = 0;
    std::uint64_t peak_payload_bytes = 0;
    std::uint64_t current_metadata_bytes = 0;
    std::uint64_t peak_metadata_bytes = 0;
    std::uint64_t current_bytes = 0;
    std::uint64_t peak_bytes = 0;
    std::uint64_t io_errors = 0;
    std::uint64_t flush_errors = 0;
};

// One serialized, exclusive owner; no callback may reenter this instance.
// Callbacks, contexts and all lease workspaces are borrowed. The cache must
// outlive its leases. Every span is a nonnull 1..page_size byte page PREFIX:
// no speculative tail read, padding, logical extent inference or negative
// cache. Owners chunk longer values and perform any intra-page slicing.
//
// Optional allocation contains ALL per-slot payload, tags, pins and policy
// metadata. The fixed control object and mandatory caller transfer workspace
// are disclosed separately. No directory or allocation grows with keys.
// Cache state, replacement state and statistics never enter logical hashes.
class ReadThroughCache {
    struct Slot {
        ReadThroughCacheKey key{};
        std::size_t valid_bytes = 0;
        std::uint64_t age = 0;
        // A live pin needs a ReadLease, much larger than eight bytes.
        // Even an address space full of leases fits in the low 61 bits.
        std::uint64_t pins : 61;
        std::uint64_t valid : 1;
        std::uint64_t dirty : 1;
        std::uint64_t recent : 1;
        Slot() noexcept : pins(0), valid(0), dirty(0), recent(0) {}
    };
    static constexpr std::size_t step = 16;
    // Preserve the old inclusive line charge. The former flag word now
    // funds the directory inside each allocation, even at full occupancy.
    static constexpr std::size_t metadata = sizeof(Slot) + sizeof(std::uint64_t);
    struct Piece {
        Piece* left = nullptr;
        Piece* right = nullptr;
        std::size_t first;
        int height = 1;
        explicit Piece(std::size_t index) noexcept : first(index) {}
    };
    static_assert(sizeof(Piece) <= step * (metadata - sizeof(Slot)));
    static_assert(sizeof(Piece) % alignof(Slot) == 0);
    static constexpr std::size_t no_slot = std::numeric_limits<std::size_t>::max();

public:
    class ReadLease {
    public:
        ReadLease() noexcept = default;
        ~ReadLease() noexcept { reset(); }
        ReadLease(const ReadLease&) = delete;
        ReadLease& operator=(const ReadLease&) = delete;
        ReadLease(ReadLease&& other) noexcept { *this = std::move(other); }
        ReadLease& operator=(ReadLease&& other) noexcept;
        ScratchStatus status() const noexcept { return status_; }
        explicit operator bool() const noexcept { return status_ == ScratchStatus::ok; }
        bool detached() const noexcept { return bool(*this) && slot_ == no_slot; }
        ScratchBytes value() const & noexcept { return bytes_; }
        ScratchBytes value() const && = delete;
        void reset() noexcept;

    private:
        friend class ReadThroughCache;
        explicit ReadLease(ScratchStatus status) noexcept : status_(status) {}
        ReadLease(ReadThroughCache* owner, std::size_t slot, ScratchBytes bytes) noexcept
            : owner_(owner), slot_(slot), bytes_(bytes), status_(ScratchStatus::ok) {}
        ReadThroughCache* owner_ = nullptr;
        std::size_t slot_ = no_slot;
        ScratchBytes bytes_{};
        ScratchStatus status_ = ScratchStatus::programming_error;
    };

    ReadThroughCache(ReadThroughCachePolicy policy, ReadThroughCacheBacking backing,
                     ReadThroughCacheAllocator allocator = {},
                     ReadThroughCacheTransactionOrder transaction = {}) noexcept
        : policy_(policy), backing_(backing), allocator_(allocator), transaction_(transaction) {
        const auto line = line_bytes(policy.page_size);
        if (!line || !backing.read || bool(allocator.allocate) != bool(allocator.deallocate)
            || (policy.replacement != ReadThroughCacheReplacement::direct_mapped
                && policy.replacement != ReadThroughCacheReplacement::clock
                && policy.replacement != ReadThroughCacheReplacement::lru)
            || (policy.write_policy != ReadThroughCacheWritePolicy::write_through
                && policy.write_policy != ReadThroughCacheWritePolicy::write_back)
            || (write_back() && !transaction.write)) {
            status_ = ScratchStatus::programming_error;
            return;
        }
        slots_ = policy.capacity_bytes / line;
    }
    ~ReadThroughCache() noexcept {
        // No flush, backing operation or implicit commit, even for dirty lines.
        if (!allocated_bytes_) return;
#ifdef PINEFORGE_READ_COUNTERS
        if (read_counters::observer) read_counters::observer->release(this);
#endif
        destroy(memory_);
        if (tail_) release(tail_, slots_ % step);
    }
    ReadThroughCache(const ReadThroughCache&) = delete;
    ReadThroughCache& operator=(const ReadThroughCache&) = delete;
    ReadThroughCache(ReadThroughCache&&) = delete;
    ReadThroughCache& operator=(ReadThroughCache&&) = delete;

    ScratchStatus status() const noexcept { return status_; }
    ReadThroughCachePolicy policy() const noexcept { return policy_; }
    ReadThroughCacheStats stats() const noexcept { return stats_; }
    const ReportScratchIoError* carried_failure() const noexcept { return failure_; }
    static constexpr std::size_t line_bytes(std::size_t page_size) noexcept {
        return page_size && page_size <= std::numeric_limits<std::size_t>::max() - metadata
            ? metadata + page_size : 0;
    }
    static std::size_t control_bytes() noexcept { return sizeof(ReadThroughCache); }
    std::size_t transfer_workspace_bytes() const noexcept { return policy_.page_size; }
    std::size_t slot_count() const noexcept { return slots_; }

    ScratchStatus get(ReadThroughCacheKey key, ScratchBuffer destination) noexcept {
        return get_slice(key, destination, 0, destination.size);
    }
    ReadLease pin(ReadThroughCacheKey key, ScratchBuffer caller_workspace) noexcept {
        increment(stats_.pin_calls);
        failure_ = nullptr;
        if (!valid_span(caller_workspace.data, caller_workspace.size))
            return ReadLease(ScratchStatus::programming_error);
        const auto loaded = load(key, caller_workspace, 0, caller_workspace.size);
        if (loaded.status != ScratchStatus::ok) return ReadLease(loaded.status);
        if (loaded.slot != no_slot) ++slot(loaded.slot).pins;
        increment(stats_.current_pins);
        if (stats_.current_pins > stats_.pin_high_water)
            stats_.pin_high_water = stats_.current_pins;
        return ReadLease(this, loaded.slot,
            {loaded.slot == no_slot ? caller_workspace.data : payload(loaded.slot),
             caller_workspace.size});
    }
    void unpin(ReadLease& lease) noexcept {
        if (lease.owner_ == this) lease.reset();
    }

    ScratchStatus put(ReadThroughCacheKey key, ScratchBytes source) noexcept {
        increment(stats_.put_calls);
        failure_ = nullptr;
        if (!valid_span(source.data, source.size) || (!write_back() && !backing_.write))
            return ScratchStatus::programming_error;
        const auto old = find(key);
        // A shorter prefix must first preserve any dirty suffix in backing.
        if (old != no_slot && slot(old).dirty && source.size < slot(old).valid_bytes) {
            const auto result = flush_slot(old);
            if (result != ScratchStatus::ok) return result;
        }
        const auto target = old != no_slot && !slot(old).pins ? old : choose(key);
        const bool dirty_victim = target != no_slot && target != old && slot(target).dirty;
        if (dirty_victim) {
            const auto result = flush_slot(target);
            if (result != ScratchStatus::ok) return result;
        }
        const Slot old_tag = old == no_slot ? Slot{} : slot(old);
        const Slot target_tag = target == no_slot ? Slot{} : slot(target);
        if (old != no_slot) invalidate_slot(old);
        if (target != no_slot) invalidate_slot(target);

        if (write_back() && target != no_slot) {
            count_eviction(target_tag, key, dirty_victim);
            install(target, key, source, true);
            return ScratchStatus::ok;
        }

        // Tags are already invalid. Bytes are untouched until complete I/O,
        // allowing restoration only under an explicit failure guarantee.
        const auto result = write(key, source, false);
        if (result.status != ScratchStatus::ok) {
            if (old != no_slot && (old_tag.dirty || result.unchanged_on_failure))
                slot(old) = old_tag;
            if (target != no_slot && target != old) slot(target) = target_tag;
            return result.status;
        }
        if (target != no_slot) {
            count_eviction(target_tag, key, dirty_victim);
            install(target, key, source, false);
        }
        return ScratchStatus::ok;
    }

    ScratchStatus invalidate(ReadThroughCacheKey key) noexcept {
        failure_ = nullptr;
        if (status_ != ScratchStatus::ok) return ScratchStatus::programming_error;
        const auto index = find(key);
        if (index == no_slot) return ScratchStatus::ok;
        if (slot(index).dirty) return ScratchStatus::programming_error;
        invalidate_slot(index);
        return ScratchStatus::ok;
    }
    ScratchStatus invalidate_all() noexcept {
        return invalidate_if([](const Slot&) noexcept { return true; });
    }
    ScratchStatus invalidate_from(std::uint64_t identity, std::uint64_t generation,
                                  std::uint64_t byte_offset) noexcept {
        if (status_ != ScratchStatus::ok) return ScratchStatus::programming_error;
        const auto first = byte_offset / policy_.page_size;
        return invalidate_if([=](const Slot& line) noexcept {
            return line.key.backing_identity == identity && line.key.generation == generation
                && line.key.page_number >= first;
        });
    }
    // Notify BEFORE owner I/O, including I/O that might partially fail.
    ScratchStatus on_append(std::uint64_t identity, std::uint64_t generation,
                            std::uint64_t old_size_bytes) noexcept {
        return invalidate_from(identity, generation, old_size_bytes);
    }
    ScratchStatus on_truncate(std::uint64_t identity, std::uint64_t generation,
                              std::uint64_t new_size_bytes) noexcept {
        return invalidate_from(identity, generation, new_size_bytes);
    }
    ScratchStatus on_generation_change(std::uint64_t identity,
                                       std::uint64_t new_generation) noexcept {
        return invalidate_if([=](const Slot& line) noexcept {
            return line.key.backing_identity == identity && line.key.generation != new_generation;
        });
    }
    ScratchStatus rebind(ReadThroughCacheBacking backing) noexcept {
        failure_ = nullptr;
        if (!backing.read) return ScratchStatus::programming_error;
        const auto result = invalidate_all();
        if (result != ScratchStatus::ok) return result;
        backing_ = backing;
        return ScratchStatus::ok;
    }
    ScratchStatus flush() noexcept {
        failure_ = nullptr;
        if (status_ != ScratchStatus::ok) return ScratchStatus::programming_error;
        ScratchStatus result = ScratchStatus::ok;
        visit([&](std::size_t i, Slot&) {
            result = flush_slot(i);
            return result == ScratchStatus::ok;
        });
        return result;
    }
    ScratchStatus discard_dirty() noexcept {
        failure_ = nullptr;
        if (status_ != ScratchStatus::ok) return ScratchStatus::programming_error;
        if (visit([](std::size_t, const Slot& line) { return !line.dirty; }))
            return ScratchStatus::ok;
        if (!transaction_.discard_allowed || !transaction_.discard_allowed(transaction_.context))
            return ScratchStatus::programming_error;
        visit([&](std::size_t i, Slot& line) {
            if (line.dirty) invalidate_slot(i);
            return true;
        });
        return ScratchStatus::ok;
    }

private:
    struct Loaded {
        ScratchStatus status;
        std::size_t slot = no_slot;
    };
    static void increment(std::uint64_t& counter, std::uint64_t count = 1) noexcept {
        const auto available = std::numeric_limits<std::uint64_t>::max() - counter;
        counter += count <= available ? count : available;
    }
    bool write_back() const noexcept {
        return policy_.write_policy == ReadThroughCacheWritePolicy::write_back;
    }
    bool valid_span(const void* data, std::size_t size) const noexcept {
        return status_ == ScratchStatus::ok && data && size && size <= policy_.page_size;
    }
    // AVL links live at the front of complete pieces. Only links rotate;
    // tags and payloads stay at the address handed to the first lease.
    static int height(const Piece* p) noexcept { return p ? p->height : 0; }
    static void update(Piece* p) noexcept {
        p->height = 1 + std::max(height(p->left), height(p->right));
    }
    static Piece* rotate(Piece* p, bool left) noexcept {
        auto& child = left ? p->right : p->left;
        auto* top = child;
        auto& middle = left ? top->left : top->right;
        child = middle;
        middle = p;
        update(p);
        update(top);
        return top;
    }
    static Piece* insert(Piece* p, Piece* fresh) noexcept {
        if (!p) return fresh;
        const bool left = fresh->first < p->first;
        auto& child = left ? p->left : p->right;
        child = insert(child, fresh);
        update(p);
        if (height(child) > height(left ? p->right : p->left) + 1) {
            if ((fresh->first < child->first) != left) child = rotate(child, left);
            return rotate(p, !left);
        }
        return p;
    }
    static std::byte* tags(Piece* piece) noexcept {
        return reinterpret_cast<std::byte*>(piece) + sizeof(Piece);
    }
    std::byte* locate(std::size_t i) const noexcept {
        const auto first = i - i % step;
        if (slots_ - first < step) return tail_;
        auto* p = memory_;
        while (p && p->first != first) p = first < p->first ? p->left : p->right;
        return p ? tags(p) : nullptr;
    }
    static Slot& tag(std::byte* start, std::size_t n) noexcept {
        return *std::launder(reinterpret_cast<Slot*>(start + n * sizeof(Slot)));
    }
    Slot& slot(std::size_t i) noexcept { return tag(locate(i), i % step); }
    std::byte* payload(std::size_t i) noexcept {
        const auto n = std::min(step, slots_ - (i - i % step));
        return locate(i) + n * sizeof(Slot) + (i % step) * policy_.page_size;
    }
    template<class F>
    static bool walk(Piece* p, F& fn) noexcept {
        if (!p) return true;
        if (!walk(p->left, fn)) return false;
        for (std::size_t i = 0; i < step; ++i)
            if (!fn(p->first + i, tag(tags(p), i))) return false;
        return walk(p->right, fn);
    }
    template<class F>
    bool visit(F fn) const noexcept {
        if (!walk(memory_, fn)) return false;
        if (tail_) {
            const auto n = slots_ % step;
            for (std::size_t i = 0; i < n; ++i)
                if (!fn(slots_ - n + i, tag(tail_, i))) return false;
        }
        return true;
    }
    void release(void* block, std::size_t count) noexcept {
        if (allocator_.deallocate)
            allocator_.deallocate(allocator_.context, block, count * line_bytes(policy_.page_size));
        else ::operator delete(block);
    }
    void destroy(Piece* p) noexcept {
        if (!p) return;
        destroy(p->left);
        destroy(p->right);
        release(p, step); // Piece and Slot are trivially destructible.
    }
    bool acquire(std::size_t i) noexcept {
        if (locate(i)) return true;
        if (stats_.allocation_bypass_count) return false;
        const auto first = i - i % step;
        const auto n = std::min(step, slots_ - first);
        const auto bytes = n * line_bytes(policy_.page_size);
        auto* block = allocator_.allocate ? allocator_.allocate(allocator_.context, bytes)
                                           : ::operator new(bytes, std::nothrow);
        if (!block) {
            if (!allocated_bytes_) slots_ = 0;
            increment(stats_.allocation_bypass_count);
            return false;
        }
        std::byte* start;
        if (n == step) {
            auto* piece = ::new (block) Piece(first);
            memory_ = insert(memory_, piece);
            start = tags(piece);
        } else {
            start = tail_ = static_cast<std::byte*>(block);
        }
        for (std::size_t j = 0; j < n; ++j)
            ::new (static_cast<void*>(start + j * sizeof(Slot))) Slot{};
        allocated_bytes_ += bytes;
        stats_.current_payload_bytes += n * policy_.page_size;
        stats_.current_metadata_bytes += n * metadata;
        stats_.current_bytes = allocated_bytes_;
        stats_.peak_payload_bytes = stats_.current_payload_bytes;
        stats_.peak_metadata_bytes = stats_.current_metadata_bytes;
        stats_.peak_bytes = stats_.current_bytes;
#ifdef PINEFORGE_READ_COUNTERS
        if (read_counters::observer)
            read_counters::observer->cache(this, allocated_bytes_, policy_.capacity_bytes,
                                           sizeof(*this), "read-through");
#endif
        return true;
    }
    std::size_t mapped(ReadThroughCacheKey key) const noexcept {
        const auto hash = key.page_number
            ^ (key.backing_identity * 0x9e3779b97f4a7c15ULL)
            ^ (key.generation * 0xbf58476d1ce4e5b9ULL);
        if ((slots_ & (slots_ - 1)) == 0)
            return static_cast<std::size_t>(hash) & (slots_ - 1);
        return static_cast<std::size_t>(hash % slots_);
    }
    std::size_t find(ReadThroughCacheKey key) const noexcept {
        if (!allocated_bytes_) return no_slot;
        if (policy_.replacement == ReadThroughCacheReplacement::direct_mapped) {
            const auto i = mapped(key);
            auto* start = locate(i);
            if (!start) return no_slot;
            const auto& line = tag(start, i % step);
            return line.valid && line.key == key ? i : no_slot;
        }
        std::size_t found = no_slot;
        visit([&](std::size_t i, const Slot& line) {
            if (line.valid && line.key == key) found = i;
            return found == no_slot;
        });
        return found;
    }
    std::size_t choose(ReadThroughCacheKey key) noexcept {
        if (!slots_) return no_slot;
        if (policy_.replacement == ReadThroughCacheReplacement::direct_mapped) {
            const auto i = mapped(key);
            return acquire(i) && !slot(i).pins ? i : no_slot;
        }
        // Associative policies fill consecutive slots, so a missing piece
        // is always the next empty range, never an eviction candidate.
        const auto held = allocated_bytes_ / line_bytes(policy_.page_size);
        for (std::size_t i = 0; i < held; ++i)
            if (!slot(i).valid && !slot(i).pins) return i;
        if (held < slots_) return acquire(held) ? held : no_slot;
        if (policy_.replacement == ReadThroughCacheReplacement::clock) {
            // Two bounded passes suffice: the first clears reference bits.
            for (unsigned pass = 0; pass < 2; ++pass) {
                for (std::size_t count = 0; count < slots_; ++count) {
                    const auto i = clock_hand_;
                    clock_hand_ = clock_hand_ + 1 == slots_ ? 0 : clock_hand_ + 1;
                    if (slot(i).pins) continue;
                    if (!slot(i).recent) return i;
                    slot(i).recent = false;
                }
            }
            return no_slot;
        }
        std::size_t victim = no_slot;
        for (std::size_t i = 0; i < held; ++i)
            if (!slot(i).pins && (victim == no_slot || slot(i).age > slot(victim).age))
                victim = i;
        return victim;
    }
    void touch(std::size_t i) noexcept {
        if (policy_.replacement == ReadThroughCacheReplacement::clock) {
            auto& line = slot(i);
            if (!line.recent) line.recent = true;
        } else if (policy_.replacement == ReadThroughCacheReplacement::lru) {
            visit([&](std::size_t j, Slot& line) {
                if (j != i && line.valid && line.age != std::numeric_limits<std::uint64_t>::max())
                    ++line.age;
                return true;
            });
            slot(i).age = 0;
        }
    }
    void invalidate_slot(std::size_t i) noexcept {
        slot(i).valid = false;
        slot(i).dirty = false;
        // Do not change pins, payload or an existing lease's snapshot.
    }
    void install(std::size_t i, ReadThroughCacheKey key, ScratchBytes bytes, bool dirty) noexcept {
        std::memmove(payload(i), bytes.data, bytes.size);
        auto& line = slot(i);
        line.key = key;
        line.valid_bytes = bytes.size;
        line.dirty = dirty;
        line.valid = true; // Publish only complete bytes.
        touch(i);
    }
    void count_eviction(const Slot& previous, ReadThroughCacheKey key, bool dirty) noexcept {
        if (previous.valid && previous.key != key) {
            increment(stats_.evictions);
            if (dirty) increment(stats_.dirty_evictions);
        }
    }
    ReadThroughCacheIoResult normalize(ReadThroughCacheIoResult result,
                                       std::size_t requested, bool reading) noexcept {
        const auto completed = result.transferred_bytes <= requested
            ? result.transferred_bytes : requested;
        increment(reading ? stats_.backing_read_bytes : stats_.backing_write_bytes, completed);
        if (result.transferred_bytes > requested) {
            result.status = ScratchStatus::programming_error;
            result.unchanged_on_failure = false;
        } else if (result.status == ScratchStatus::ok && result.transferred_bytes != requested) {
            result.status = ScratchStatus::io_error;
            result.unchanged_on_failure = false;
        }
        failure_ = result.status == ScratchStatus::ok ? nullptr : result.failure;
        if (result.status == ScratchStatus::io_error) increment(stats_.io_errors);
        return result;
    }
    ReadThroughCacheIoResult write(ReadThroughCacheKey key, ScratchBytes bytes,
                                   bool flushing) noexcept {
        const auto result = normalize(write_back()
            ? transaction_.write(transaction_.context, key, bytes)
            : backing_.write(backing_.context, key, bytes), bytes.size, false);
        if (flushing && result.status != ScratchStatus::ok) increment(stats_.flush_errors);
        return result;
    }
    ScratchStatus flush_slot(std::size_t i) noexcept {
        auto& line = slot(i);
        if (!line.valid || !line.dirty) return ScratchStatus::ok;
        const auto result = write(line.key, {payload(i), line.valid_bytes}, true);
        if (result.status == ScratchStatus::ok) line.dirty = false;
        // On ANY failure the dirty line stays valid and authoritative.
        return result.status;
    }
    template<class, bool> friend class WindowValues;
    friend class IdTableReadCache;
    friend class CachedScratchBacking;

    // The caller only consumes this slice of its workspace. Keep the
    // requested prefix for hit eligibility, backing reads and installation.
    ScratchStatus get_slice(ReadThroughCacheKey key, ScratchBuffer destination,
                            std::size_t offset, std::size_t length) noexcept {
        increment(stats_.get_calls);
        failure_ = nullptr;
        if (!valid_span(destination.data, destination.size) || offset > destination.size
            || length > destination.size - offset) return ScratchStatus::programming_error;
        return load(key, destination, offset, length).status;
    }
    Loaded load(ReadThroughCacheKey key, ScratchBuffer destination,
                std::size_t offset, std::size_t length) noexcept {
        // With no slots there is no victim or dirty prefix to preserve.
        if (!slots_) {
            increment(stats_.misses);
            increment(stats_.bypass_reads);
            return {normalize(backing_.read(backing_.context, key, destination),
                              destination.size, true).status};
        }
        const auto old = find(key);
        if (old != no_slot && slot(old).valid_bytes >= destination.size) {
            increment(stats_.hits);
            touch(old);
            std::memmove(destination.data + offset, payload(old) + offset, length);
            return {ScratchStatus::ok, old};
        }
        increment(stats_.misses);
        const auto target = old != no_slot && !slot(old).pins ? old : choose(key);
        const Slot previous = target == no_slot ? Slot{} : slot(target);
        const bool dirty_prefix = old != no_slot && slot(old).dirty;
        if (target != no_slot) {
            if (!previous.dirty) {
                count_eviction(previous, key, false);
                invalidate_slot(target);
            }
        } else {
            increment(stats_.bypass_reads);
        }
        if (old != no_slot && !dirty_prefix) invalidate_slot(old);
        // EVERY miss calls the reader, even if a later dirty eviction fails.
        // Keep authoritative dirty prefixes/victims until that I/O succeeds.
        const auto result = normalize(backing_.read(backing_.context, key, destination),
                                      destination.size, true);
        if (result.status != ScratchStatus::ok) return {result.status};
        if (dirty_prefix) {
            // A read longer than a pending prefix combines backing suffix
            // bytes with that authoritative prefix, without an implicit flush.
            std::memmove(destination.data, payload(old), slot(old).valid_bytes);
        }
        if (target != no_slot) {
            if (previous.dirty && target != old) {
                const auto flushed = flush_slot(target);
                if (flushed != ScratchStatus::ok) return {flushed};
                count_eviction(previous, key, true);
            }
            if (old != no_slot) invalidate_slot(old);
            invalidate_slot(target);
            install(target, key, {destination.data, destination.size}, dirty_prefix);
        }
        return {ScratchStatus::ok, target};
    }
    template<class Predicate>
    ScratchStatus invalidate_if(Predicate matches) noexcept {
        failure_ = nullptr;
        if (status_ != ScratchStatus::ok) return ScratchStatus::programming_error;
        // Precheck the entire selection: a refusal must not partly invalidate.
        if (!visit([&](std::size_t, const Slot& line) {
                return !line.valid || !line.dirty || !matches(line);
            })) return ScratchStatus::programming_error;
        visit([&](std::size_t i, Slot& line) {
            if (line.valid && matches(line)) invalidate_slot(i);
            return true;
        });
        return ScratchStatus::ok;
    }
    void release_pin(std::size_t i) noexcept {
        if (i != no_slot) --slot(i).pins;
        if (stats_.current_pins) --stats_.current_pins;
    }

    ReadThroughCachePolicy policy_;
    ReadThroughCacheBacking backing_;
    ReadThroughCacheAllocator allocator_;
    ReadThroughCacheTransactionOrder transaction_;
    ReadThroughCacheStats stats_{};
    ScratchStatus status_ = ScratchStatus::ok;
    const ReportScratchIoError* failure_ = nullptr;
    Piece* memory_ = nullptr;
    std::byte* tail_ = nullptr;
    std::size_t slots_ = 0;
    std::size_t allocated_bytes_ = 0;
    std::size_t clock_hand_ = 0;
};

inline ReadThroughCache::ReadLease& ReadThroughCache::ReadLease::operator=(
        ReadLease&& other) noexcept {
    if (this != &other) {
        reset();
        owner_ = other.owner_;
        slot_ = other.slot_;
        bytes_ = other.bytes_;
        status_ = other.status_;
        other.owner_ = nullptr;
        other.slot_ = no_slot;
        other.bytes_ = {};
        other.status_ = ScratchStatus::programming_error;
    }
    return *this;
}
inline void ReadThroughCache::ReadLease::reset() noexcept {
    if (owner_) owner_->release_pin(slot_);
    owner_ = nullptr;
    slot_ = no_slot;
    bytes_ = {};
    status_ = ScratchStatus::programming_error;
}

} // namespace pineforge::detail
