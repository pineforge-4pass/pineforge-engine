#pragma once
#include <pineforge/detail/element_store.hpp>
#include <pineforge/detail/live_memory.hpp>
#include <pineforge/owned_storage.hpp>
#include <pineforge/detail/read_through_cache.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/store_memory.hpp>
#include <pineforge/run_failure.hpp>
#include <array>
#include <atomic>
#include <deque>
#include <vector>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include "na.hpp"

namespace pineforge {

// Numeric windows share the run's default byte budget, converted to complete
// 1024-double lines. Zero bypasses; explicit kKeepResident opts out of spill.
struct WindowCacheCapacity {
    static constexpr std::size_t kKeepResident = std::numeric_limits<std::size_t>::max();
    std::size_t pages = CacheDefaults::ta_default_pages;
    // Captured with the existing evaluation context at owner construction.
    // Later scope changes never retune an existing window or its COW clone.
    ScratchIoPolicy scratch_io_policy{};

    constexpr std::size_t page_limit() const noexcept { return pages; }
    // Split off the run's shared scratch frames before dividing an owner's
    // space. An explicit subwindow already has its own page count.
    std::size_t private_pages() const noexcept {
        const auto owner = detail::ScratchRun::owning_budget(pages);
        return owner ? CacheCapacity{*owner}.lines(CacheDefaults::ta_page_bytes) : pages;
    }
};

inline WindowCacheCapacity& window_cache_capacity() {
    // Preserve the ambient, unscoped marker for hosts inspecting scope restoration.
    static thread_local WindowCacheCapacity capacity{WindowCacheCapacity::kKeepResident};
    return capacity;
}

// Constructor default for call sites built inside an evaluation context.
// Objects latch it at construction; restoring the scope cannot resize them.
class WindowCacheScope {
    inline static thread_local std::size_t depth_ = 0;
    WindowCacheCapacity previous_;
public:
    explicit WindowCacheScope(WindowCacheCapacity capacity)
        : previous_(window_cache_capacity()) {
        ++depth_;
        window_cache_capacity() = capacity;
    }
    ~WindowCacheScope() {
        window_cache_capacity() = previous_;
        --depth_;
    }
    static WindowCacheCapacity current() {
        auto capacity = window_cache_capacity();
        // An explicit unlimited scope and the absence of a scope have the
        // same raw marker. Only the latter inherits the standalone default.
        if (!depth_ && capacity.pages == WindowCacheCapacity::kKeepResident)
            capacity.pages = WindowCacheCapacity{}.pages;
        return capacity;
    }
    WindowCacheScope(const WindowCacheScope&) = delete;
    WindowCacheScope& operator=(const WindowCacheScope&) = delete;
};

struct WindowCacheStats {
    std::uint64_t hits = 0, misses = 0, evictions = 0, bypass_reads = 0;
    std::uint64_t backing_reads = 0, backing_read_bytes = 0;
    std::uint64_t backing_writes = 0, backing_write_bytes = 0;
    std::uint64_t backing_read_attempts = 0, backing_write_attempts = 0;
    std::uint64_t allocation_bypasses = 0, io_errors = 0;
    std::size_t resident_payload_bytes = 0, resident_metadata_bytes = 0;
    std::size_t workspace_bytes = 0;
    std::uint64_t backing_bytes = 0, logical_payload_bytes = 0;
    bool storage_complete = true;
    bool scratch_backed = false;
    // Reads and writes that went through the page table, a walk through a page in
    // memory as one: none while a window lies flat. Values copied so that two
    // windows each have their own.
    std::uint64_t page_looks = 0, copied_values = 0;
};

namespace detail {

// A window of up to one page lies flat, in one block with a place for every
// value, when the run has room for it. The block counts as held from the
// moment it is made until it is given back.
template<class T>
class FlatBlock {
    T* data_ = nullptr;
    std::size_t count_ = 0;
    StoreLease lease_;
public:
    // What a flat window of so many values holds, the head of its block among
    // it. The one place to ask, also for a plan of the run's memory.
    static constexpr std::size_t bytes(std::size_t count) noexcept {
        return LiveMemory::head_bytes + count * sizeof(T);
    }

    FlatBlock() = default;
    FlatBlock(FlatBlock&& other) noexcept
        : data_(std::exchange(other.data_, nullptr)), count_(std::exchange(other.count_, 0)),
          lease_(std::move(other.lease_)) {}
    FlatBlock& operator=(FlatBlock&& other) noexcept {
        if (this != &other) {
            release();
            data_ = std::exchange(other.data_, nullptr);
            count_ = std::exchange(other.count_, 0);
            lease_ = std::move(other.lease_);
        }
        return *this;
    }
    ~FlatBlock() { release(); }
    // Null when the run has no room for so many values. The places are not
    // filled yet.
    T* make(std::size_t count) {
        release();
        StoreLease lease;
        if (lease.resize(Store::history, bytes(count), false) != bytes(count)) return nullptr;
        data_ = Live<T>{}.allocate(count);
        count_ = count;
        lease_ = std::move(lease);
        return data_;
    }
    void release() noexcept {
        if (data_) Live<T>{}.deallocate(data_, count_);
        data_ = nullptr;
        count_ = 0;
        lease_.reset();
    }
};

// The places a window has written since it was equal to another one. If both
// kept their lists since, they can differ at those places only, and the way
// back from one to the other costs those places and not the window.
struct WindowNotes {
    static constexpr std::size_t kPlaces = 8;
    // Drawn when another window first has to know whose places these are.
    mutable std::atomic<std::uint64_t> name{0};
    // All changes so far, and how many there were at the last moment of
    // equality. More than kPlaces between them: the list says nothing.
    std::uint64_t changes = 0;
    mutable std::atomic<std::uint64_t> equal{0};
    std::array<std::size_t, kPlaces> places{};
    // The window this one was made equal to, and the changes of both then.
    std::uint64_t source = 0, source_changes = 0, own_changes = 0;

    static constexpr auto relaxed = std::memory_order_relaxed;
    std::uint64_t named() const noexcept {
        auto known = name.load(relaxed);
        if (known) return known;
        static std::atomic<std::uint64_t> drawn{0};
        const auto next = 1 + drawn.fetch_add(1, relaxed);
        return name.compare_exchange_strong(known, next, relaxed) ? next : known;
    }
    bool holds(std::uint64_t since) const noexcept { return changes - since <= kPlaces; }
    // False when more places changed than the list holds.
    bool add(std::size_t index) noexcept {
        const auto since = equal.load(relaxed);
        if (!holds(since)) return false;
        for (auto i = since; i != changes; ++i)
            if (places[i % kPlaces] == index) return true;
        if (changes - since == kPlaces) return false;
        places[changes++ % kPlaces] = index;
        return true;
    }
    void all_changed() noexcept { changes += kPlaces + 1; }
    void take(WindowNotes& other) noexcept {
        name.store(other.name.load(relaxed), relaxed);
        changes = other.changes;
        equal.store(other.equal.load(relaxed), relaxed);
        places = other.places;
        source = other.source;
        source_changes = other.source_changes;
        own_changes = other.own_changes;
        other.name.store(0, relaxed);
        other.source = 0;
        other.all_changed();
    }
};

// A host type without an encoding stays owning. Charge its page once even
// when checkpoints share it; each directory has its own, smaller charge.
// Fixed and serializable types need no account field on the numeric path.
template<class T>
inline constexpr bool fixed_window_record = std::is_trivially_copyable_v<T>
    && std::is_default_constructible_v<T> && std::is_copy_assignable_v<T>
    && sizeof(T) <= CacheDefaults::ta_page_bytes;

template<class T, bool = !ElementSerialization<T>::enabled && !fixed_window_record<T>>
struct WindowPin {};

template<class T>
struct WindowPin<T, true> {
    ElementPin charge;
    WindowPin() : charge(ElementStore::current_pin()) {}
    WindowPin(const WindowPin& other) : charge(other.charge.sibling()) {}
    WindowPin(WindowPin&&) noexcept = default;
    WindowPin& operator=(WindowPin&&) noexcept = default;
};

// Host codecs take precedence over the fixed-record representation.
template<class T, bool = needs_element_graph<T>>
class WindowValues : private WindowPin<T> {
    template<class> friend class TaSlots;
    static constexpr bool text_slot = std::is_same_v<T, std::string>;
    static constexpr bool encoded = ElementSerialization<T>::enabled;
    static constexpr bool host_slot = encoded && !text_slot;
    // Keep codec bytes on resident pages: a host value need not be copyable.
    using ResidentValue = std::conditional_t<host_slot, std::string, T>;
    static constexpr bool can_spill = !encoded && fixed_window_record<T>;
    static constexpr bool pinned = !encoded && !can_spill;
    void charge_directory() noexcept {
        if constexpr (pinned)
            this->charge.account(initial_, pages_.capacity() * sizeof(std::shared_ptr<Page>));
    }
public:
    static constexpr std::size_t kChunk = (can_spill || text_slot)
        ? std::min<std::size_t>(1024, CacheDefaults::ta_page_bytes / sizeof(T)) : 1024;

    explicit WindowValues(WindowCacheCapacity capacity = WindowCacheScope::current())
        : capacity_(capacity) { charge_directory(); }
    WindowValues(std::size_t size, T initial,
                 WindowCacheCapacity capacity = WindowCacheScope::current())
        : capacity_(capacity) { reset(size, std::move(initial)); }
    // What runs seldom stands behind the class. For the plain types the library
    // has it, and a file that uses a window neither builds nor holds it again.
    WindowValues(const WindowValues& other);
    WindowValues& operator=(const WindowValues& other);
    WindowValues(WindowValues&& other) noexcept(std::is_nothrow_move_constructible_v<T>);
    WindowValues& operator=(WindowValues&& other) noexcept(std::is_nothrow_move_assignable_v<T>);
    ~WindowValues();

    void reset(std::size_t size, T initial) {
        if constexpr (host_slot) {
            WindowValues next(capacity_);
            next.reset_storage(size, std::move(initial), 0);
            *this = std::move(next);
        } else {
            reset_storage(size, std::move(initial), 0);
        }
    }

    // Call histories grow only at whole-page boundaries before ring wrap.
    // Share their full pages; a spilled replacement takes no read lines
    // while the old history still owns its allowance.
    WindowValues grown(std::size_t size, T initial) const;

    // Ring resize has one allowance, including the old ring. A new backing
    // receives write-through transfers without allocating any read lines.
    // Resident rings can share entire retained pages with their checkpoints.
    void resize_ring(std::size_t capacity, std::size_t keep, std::size_t& head);

private:
    void reset_storage(std::size_t size, T initial, std::size_t occupied);

    // The one question whether this window lies flat, asked at its first write.
    void decide();
    void leave_block() noexcept {
        flat_ = nullptr;
        open_.store(nullptr, std::memory_order_relaxed);
        block_.release();
    }
    // A write that can't go straight to its place: the first one, one that a
    // copy may have to hear of, one in pages.
    [[gnu::noinline]] void write_slowly(std::size_t index, T value);
    void put(std::size_t index, T value) {
        if (undecided_) decide();
        if (flat_) flat_[index] = value;
        else write_page(index, value);
    }
    // Without room for a second block the copy takes the way of a write.
    void copy_flat(const WindowValues& other);
    void take_flat(WindowValues& other) noexcept;
    // Both windows hold the same values now. From here on each notes what it
    // writes, until there are more places than its list holds.
    void made_equal_to(const WindowValues& other) noexcept {
        notes_.all_changed();
        notes_.source = other.notes_.named();
        notes_.source_changes = other.notes_.changes;
        notes_.own_changes = notes_.changes;
        note_writes();
        other.note_writes();
    }
    void note_writes() const noexcept {
        notes_.equal.store(notes_.changes, std::memory_order_relaxed);
        open_.store(nullptr, std::memory_order_relaxed);
    }
    // Several threads may copy one window at a time. Its read lines have one
    // owner, so a value on the work file is read past them.
    T read_for_copy(std::size_t index) const;
    // Takes the values of `other` in the memory this window has: the places
    // that can differ when both have listed them since they were equal, else
    // all of a block of the same length. False: neither is possible.
    bool go_back_to(const WindowValues& other);

public:
    T read(std::size_t index) const {
#ifdef PINEFORGE_READ_COUNTERS
        const read_counters::Access reading(this, index * sizeof(T), false);
#endif
        if constexpr (can_spill) {
            if (flat_) return flat_[index];
        }
        return read_page(index);
    }

    void write(std::size_t index, T value) {
#ifdef PINEFORGE_READ_COUNTERS
        const read_counters::Access writing(this, index * sizeof(T), true);
#endif
        if constexpr (can_spill) {
            if (T* const block = open_.load(std::memory_order_relaxed)) block[index] = value;
            else write_slowly(index, value);
        } else {
            write_page(index, std::move(value));
        }
    }

private:
    void look_at_page() const noexcept {
        page_looks_.store(page_looks_.load(std::memory_order_relaxed) + 1,
                          std::memory_order_relaxed);
    }
    [[gnu::noinline]] T read_page(std::size_t index) const;
    [[gnu::noinline]] const T* page_of(std::size_t page) const noexcept;
    [[gnu::noinline]] void write_page(std::size_t index, T value);
#ifdef PINEFORGE_READ_COUNTERS
    void report_resident() const {
        if (!read_counters::observer) return;
        OwnedStorage out;
        observe_owned_storage(out);
        const auto usage = out.usage();
        if (!usage.complete()) throw std::runtime_error("incomplete window observation");
        read_counters::observer->resident(this, usage.resident_bytes());
    }
#endif

public:
    // The owner has semantically retired this entire page. Copies retain
    // their own ownership; ordinary cache eviction never calls this method.
    void retire_page(std::size_t page);

    std::size_t size() const { return size_; }
    // All places in one block, for a loop that asks once where they lie. Null
    // when they lie elsewhere or when each read has to be told to an observer.
    const T* flat() const noexcept {
#ifdef PINEFORGE_READ_COUNTERS
        if (read_counters::observer) return nullptr;
#endif
        return flat_;
    }
    // The block of memory in which a place lies, all places or a page, and its number there:
    // for a loop that goes down and asks once for each block. The values stay where they are
    // until the next write. Null when they lie on the work file, when nothing is written
    // there yet or when each read has to be told to an observer.
    std::pair<const T*, std::size_t> block_of(std::size_t index) const noexcept {
        if (const T* const all = flat()) return {all, index};
        return {page_of(index / kChunk), index % kChunk};
    }
    WindowCacheCapacity cache_capacity() const { return capacity_; }
    ReadThroughCachePolicy read_cache_policy() const noexcept {
        const auto bytes = sizeof(T) * kChunk;
        const auto line = ReadThroughCache::line_bytes(bytes);
        const bool shared = backing_ && backing_->file.shares_history_cache(capacity_.pages);
        const auto requested = spilled_ && can_spill && !shared ? std::min(read_slots(), page_count()) : 0;
        // An unrepresentable optional budget reduces residency, never data.
        const auto slots = line ? std::min(requested,
            std::numeric_limits<std::size_t>::max() / line) : 0;
        return {slots * line, bytes, ReadThroughCacheReplacement::direct_mapped,
                ReadThroughCacheWritePolicy::write_through};
    }
    ReadThroughCacheStats read_cache_stats() const noexcept {
        return cache_ ? cache_->stats() : ReadThroughCacheStats{};
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept;
    WindowCacheStats cache_stats() const;

private:
    struct Page : WindowPin<T> {
        StoreLease lease;
        OwnedAllocator<Page> allocation;
        std::vector<ResidentValue> values;
        Page(const OwnedAllocator<Page>& owner, std::size_t size, const ResidentValue& initial,
             const WindowPin<T>& parent)
            : WindowPin<T>(parent), allocation(owner), values(size, initial) {}
        Page(const OwnedAllocator<Page>& owner, const Page& other)
            : WindowPin<T>(other), allocation(owner), values(other.values) {}
        void refresh() noexcept {
            if constexpr (pinned) {
                if (!this->charge) return;
                OwnedStorage out;
                allocation.observe_owned_storage(out);
                pineforge::observe_owned_storage(out, values);
                const auto usage = out.usage();
                this->charge.set(usage.resident_bytes(), usage.complete());
            }
        }
    };
    struct Backing {
        OwnedAllocator<Backing> allocation;
        ScratchFile file{ScratchFile::IoRaiser::auxiliary};
        std::uint64_t record_end = 0;
        // Checkpoint copies can read one backing from distinct owners.
        std::mutex io_mutex;
        Backing(const OwnedAllocator<Backing>& owner, const ScratchIoPolicy& policy)
            : allocation(owner) {
            file.bound_cache();
            file.set_scratch_io_policy(policy);
            file.open("pineforge-window-");
            file.attribute(Store::history);
        }
    };
    std::size_t page_count() const noexcept { return size_ / kChunk + (size_ % kChunk != 0); }
    std::size_t read_slots() const noexcept {
        if (sizeof(T) <= sizeof(double) || capacity_.pages != WindowCacheCapacity{}.pages)
            return capacity_.pages;
        return CacheCapacity{CacheDefaults::default_history_bytes}.lines(sizeof(T) * kChunk);
    }
    std::size_t owning_slots() const noexcept {
        const auto bytes = ScratchRun::owning_budget(capacity_.pages);
        if (!bytes && capacity_.pages != WindowCacheCapacity{}.pages) return capacity_.pages;
        // The lazy owning representation also pays for a shared control
        // block, its allocation ledger and a directory pointer per page.
        constexpr std::size_t owner_allowance = 256;
        return std::min(read_slots(), bytes.value_or(CacheDefaults::default_history_bytes) /
            (sizeof(T) * kChunk + owner_allowance));
    }
    std::size_t resident_slot(std::size_t page) const noexcept {
        if (pages_.size() == page_count() || page < (pages_.size() + 1) / 2) return page;
        const auto from_end = page_count() - page;
        return from_end <= pages_.size() / 2 ? pages_.size() - from_end : pages_.size();
    }
    std::size_t page_size(std::size_t page) const {
        return std::min(kChunk, size_ - page * kChunk);
    }
    void ensure_cache() const {
        if (cache_) return;
        cache_.emplace(read_cache_policy(),
            ReadThroughCacheBacking{const_cast<WindowValues*>(this), &cache_read, nullptr});
        require_cache_status(cache_->status());
    }
    static ReadThroughCacheKey cache_key(std::size_t page) noexcept {
        // A cache belongs to one owner/backing snapshot. Reset/copy/move
        // discard it; cloning preserves all bytes except the invalidated page.
        return {1, 0, static_cast<std::uint64_t>(page)};
    }
    static ReadThroughCacheIoResult cache_read(void* context, ReadThroughCacheKey key,
                                               ScratchBuffer destination) noexcept {
        auto& owner = *static_cast<WindowValues*>(context);
        if (key.backing_identity != 1 || key.generation != 0
            || key.page_number >= owner.page_count() || !destination.data
            || !destination.size || destination.size % sizeof(T) != 0
            || destination.size > owner.page_size(static_cast<std::size_t>(key.page_number)) * sizeof(T))
            return {ScratchStatus::programming_error};
        try {
            owner.read_backing(static_cast<std::size_t>(key.page_number) * kChunk,
                               destination.data, destination.size / sizeof(T));
            return {ScratchStatus::ok, destination.size};
        } catch (...) {
            // The status port is noexcept. Rethrow the original dynamic type,
            // errno and arena/resource fields immediately after get returns.
            owner.cache_failure_ = std::current_exception();
            return {ScratchStatus::io_error};
        }
    }
    static void require_cache_status(ScratchStatus status) {
        if (status != ScratchStatus::ok)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "window read cache contract failed");
    }
    static void add_counter(std::uint64_t& value, std::uint64_t count) noexcept {
        value += std::min(count, std::numeric_limits<std::uint64_t>::max() - value);
    }
    void absorb_cache_stats(const ReadThroughCacheStats& shared) noexcept {
        add_counter(stats_.hits, shared.hits);
        add_counter(stats_.misses, shared.misses);
        add_counter(stats_.evictions, shared.evictions);
        add_counter(stats_.bypass_reads, shared.bypass_reads);
        add_counter(stats_.allocation_bypasses, shared.allocation_bypass_count);
    }
    void clear_moved_from() noexcept {
        cache_.reset();
        cache_failure_ = nullptr;
        pages_.clear();
        size_ = 0;
        spilled_ = false;
        stats_ = {};
        page_looks_.store(0, std::memory_order_relaxed);
    }
    void read_backing(std::size_t index, void* values, std::size_t count) const {
        read_bytes(index * sizeof(T), values, count * sizeof(T));
    }
    void read_bytes(std::uint64_t offset, void* values, std::size_t bytes) const {
        std::lock_guard<std::mutex> lock(backing_->io_mutex);
        add_counter(stats_.backing_read_attempts, 1);
        try { backing_->file.read(offset, values, bytes); }
        catch (const std::system_error&) { add_counter(stats_.io_errors, 1); throw; }
        add_counter(stats_.backing_reads, 1);
        add_counter(stats_.backing_read_bytes, bytes);
    }
    void write_backing(Backing& backing, std::size_t index, const T* values,
                       std::size_t count) {
        write_bytes(backing, index * sizeof(T), values, count * sizeof(T));
    }
    void write_bytes(Backing& backing, std::uint64_t offset, const void* values,
                     std::size_t bytes) {
        std::lock_guard<std::mutex> lock(backing.io_mutex);
        add_counter(stats_.backing_write_attempts, 1);
        try { backing.file.write(offset, values, bytes); }
        catch (const std::system_error&) { add_counter(stats_.io_errors, 1); throw; }
        add_counter(stats_.backing_writes, 1);
        add_counter(stats_.backing_write_bytes, bytes);
    }
    static std::string resident_record(const T& value) {
        std::string bytes;
        if constexpr (encoded) {
            write_element(value, [&](std::uint64_t pos, const void* data, std::size_t n) {
                // Transfers append at the end or backpatch a nested field's length.
                bytes.replace(pos, n, static_cast<const char*>(data), n);
            });
        }
        return bytes;
    }
    // A fixed offset/length table precedes the encoded bytes in the same
    // ScratchFile. Only the caller's owning read materializes a result.
    struct RecordRef { std::uint64_t offset, length; };
    bool text_fits(const std::string& value, std::size_t pages) const noexcept {
        constexpr auto line = CacheDefaults::ta_page_bytes;
        const auto bytes = std::min(pages, std::numeric_limits<std::size_t>::max() / line) * line;
        const auto slot = bytes / (size_ + 1); // include the uniform initial value
        return slot > sizeof(T) && value.capacity() < slot - sizeof(T);
    }
    RecordRef record_ref(std::size_t index) const {
        RecordRef ref;
        read_bytes(index * sizeof(ref), &ref, sizeof(ref));
        return ref;
    }
    RecordRef append_record(Backing& dst, const T& value) {
        const auto offset = dst.record_end;
        std::uint64_t length = 0;
        if constexpr (encoded) {
            length = write_element(value,
                [&](std::uint64_t pos, const void* data, std::size_t count) {
                    if (pos + count > std::numeric_limits<std::uint64_t>::max() - offset)
                        throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
                            {{"resource", "layout"}}, "window record extent is not representable");
                    write_bytes(dst, offset + pos, data, count);
                });
        }
        dst.record_end += length;
        return {offset, length};
    }
    std::shared_ptr<Backing> new_record_backing() {
        OwnedAllocator<Backing> allocation;
        auto dst = std::allocate_shared<Backing>(allocation, allocation, capacity_.scratch_io_policy);
        dst->record_end = size_ * sizeof(RecordRef);
        return dst;
    }
    std::shared_ptr<Backing> initialize_records(const T& initial) {
        auto dst = new_record_backing();
        const auto uniform = append_record(*dst, initial);
        std::array<RecordRef, CacheDefaults::ta_page_bytes / sizeof(RecordRef)> block;
        block.fill(uniform);
        for (std::size_t i = 0; i < size_;) {
            const auto count = std::min(block.size(), size_ - i);
            write_bytes(*dst, i * sizeof(RecordRef), block.data(), count * sizeof(RecordRef));
            i += count;
        }
        return dst;
    }
    void transfer_records(const WindowValues& source, std::size_t src,
                          std::size_t start, std::size_t keep, Backing& dst) {
        // Copy only current records, never obsolete overwrites. Keep the old
        // backing alive through the last read, including on COW detachment.
        std::array<std::byte, CacheDefaults::ta_page_bytes> block;
        for (std::size_t i = 0; i < keep; ++i) {
            const auto old = source.record_ref(src);
            const RecordRef ref{dst.record_end, old.length};
            for (std::uint64_t pos = 0; pos < old.length;) {
                const auto n = static_cast<std::size_t>(
                    std::min<std::uint64_t>(block.size(), old.length - pos));
                source.read_bytes(old.offset + pos, block.data(), n);
                write_bytes(dst, dst.record_end, block.data(), n);
                dst.record_end += n;
                pos += n;
            }
            write_bytes(dst, (start + i) * sizeof(ref), &ref, sizeof(ref));
            if (++src == source.size_) src = 0;
        }
    }
    void spill_records() {
        if (backing_) {
            auto dst = new_record_backing();
            transfer_records(*this, 0, 0, size_, *dst);
            backing_ = std::move(dst);
            return;
        }
        if constexpr (text_slot) {
            auto dst = initialize_records(initial_);
            for (std::size_t p = 0; p < pages_.size(); ++p) {
                if (!pages_[p]) continue;
                auto index = p * kChunk;
                for (const auto& value : pages_[p]->values) {
                    const auto ref = append_record(*dst, value);
                    write_bytes(*dst, index++ * sizeof(ref), &ref, sizeof(ref));
                }
            }
            backing_ = std::move(dst);
            spilled_ = true;
            decltype(pages_){}.swap(pages_);
            std::string{}.swap(initial_);
        }
    }
    void make_writable_backing() {
        if (backing_ && backing_.unique()) return;
        OwnedAllocator<Backing> allocation;
        auto replacement = std::allocate_shared<Backing>(
            allocation, allocation, capacity_.scratch_io_policy);
        std::array<T, kChunk> transfer;
        if (!backing_ && pages_.empty()) transfer.fill(initial_);
        for (std::size_t page = 0; page != page_count(); ++page) {
            const auto count = page_size(page);
            if (backing_) {
                read_backing(page * kChunk, transfer.data(), count);
            } else if (!pages_.empty()) {
                const auto slot = resident_slot(page);
                if (slot < pages_.size() && pages_[slot])
                    std::copy_n(pages_[slot]->values.begin(), count, transfer.begin());
                else
                    transfer.fill(initial_);
            }
            write_backing(*replacement, page * kChunk, transfer.data(), count);
        }
        if (backing_) add_counter(stats_.copied_values, size_);
        // Copies/checkpoints share immutable bytes until a successful clone.
        backing_ = std::move(replacement);
    }

    WindowCacheCapacity capacity_;
    std::size_t size_ = 0;
    // Finite host windows keep even the uniform initial record on backing.
    ResidentValue initial_ = na<ResidentValue>();
    bool spilled_ = false;
    // Neither block nor pages yet: every place still holds `initial_`.
    bool undecided_ = false;
    std::vector<std::shared_ptr<Page>> pages_;
    std::shared_ptr<Backing> backing_;
    mutable std::optional<ReadThroughCache> cache_;
    mutable std::exception_ptr cache_failure_;
    mutable WindowCacheStats stats_;
    mutable std::atomic<std::uint64_t> page_looks_{0};
    WindowNotes notes_;
    FlatBlock<T> block_;
    // The values of a flat window, else null. `open_` is the same block while
    // nobody has to hear of a write. Last, beside the head of the ring.
    T* flat_ = nullptr;
    mutable std::atomic<T*> open_{nullptr};
};

template<class T, bool Graph>
WindowValues<T, Graph>::WindowValues(const WindowValues& other)
    : WindowPin<T>(other), capacity_(other.capacity_), size_(other.size_), initial_(other.initial_),
      spilled_(other.spilled_), pages_(other.pages_), backing_(other.backing_) {
    charge_directory();
    if constexpr (can_spill) {
        undecided_ = other.undecided_;
        if (other.flat_) copy_flat(other);
        made_equal_to(other);
    }
}

template<class T, bool Graph>
WindowValues<T, Graph>& WindowValues<T, Graph>::operator=(const WindowValues& other) {
    if (this == &other) return *this;
    if constexpr (can_spill) {
        if (go_back_to(other)) return *this;
    }
    WindowValues copy(other);
    *this = std::move(copy);
    return *this;
}

template<class T, bool Graph>
WindowValues<T, Graph>::WindowValues(WindowValues&& other)
        noexcept(std::is_nothrow_move_constructible_v<T>)
    : WindowPin<T>(std::move(other)), capacity_(other.capacity_), size_(other.size_),
      initial_(std::move(other.initial_)),
      spilled_(other.spilled_), pages_(std::move(other.pages_)),
      backing_(std::move(other.backing_)), stats_(other.stats_) {
    take_flat(other);
    absorb_cache_stats(other.read_cache_stats());
    other.clear_moved_from();
}

template<class T, bool Graph>
WindowValues<T, Graph>& WindowValues<T, Graph>::operator=(WindowValues&& other)
        noexcept(std::is_nothrow_move_assignable_v<T>) {
    if (this != &other) {
        // ReadThroughCache is immovable and its callback names this owner.
        // Reconstruct lazily instead of retaining the old owner's context.
        cache_.reset();
        cache_failure_ = nullptr;
        capacity_ = other.capacity_;
        size_ = other.size_;
        initial_ = std::move(other.initial_);
        spilled_ = other.spilled_;
        pages_ = std::move(other.pages_);
        WindowPin<T>::operator=(std::move(other));
        backing_ = std::move(other.backing_);
        take_flat(other);
        stats_ = other.stats_;
        absorb_cache_stats(other.read_cache_stats());
        other.clear_moved_from();
    }
    return *this;
}

template<class T, bool Graph>
WindowValues<T, Graph>::~WindowValues() = default;

template<class T, bool Graph>
WindowValues<T, Graph> WindowValues<T, Graph>::grown(std::size_t size, T initial) const {
    WindowValues next(size, std::move(initial), capacity_);
    if constexpr (host_slot) {
        if (spilled_) {
            next.transfer_records(*this, 0, 0, size_, *next.backing_);
            return next;
        }
    }
    std::size_t i = 0;
    if (!spilled_ && !next.spilled_ && pages_.size() == page_count()
        && next.pages_.size() == next.page_count()) {
        for (; i + kChunk <= size_; i += kChunk)
            next.pages_[i / kChunk] = pages_[i / kChunk];
    }
    for (; i < size_; ++i) next.write(i, read(i));
    return next;
}

template<class T, bool Graph>
void WindowValues<T, Graph>::resize_ring(std::size_t capacity, std::size_t keep, std::size_t& head) {
    WindowValues next(capacity_);
    if constexpr (pinned) next.charge = this->charge.sibling();
    std::size_t start = 0;
    if (keep) {
        // A cold old backing can fill a cache on the very first read.
        const auto limit = can_spill ? owning_slots() : capacity_.private_pages();
        auto occupied = spilled_ ? limit : flat_ ? page_count() : pages_.size();
        if constexpr (text_slot) {
            if (!spilled_) {
                // No observer allocation or string copies during sizing.
                std::size_t bytes = initial_.capacity() + 1;
                for (const auto& page : pages_) {
                    if (page) for (const auto& text : page->values)
                        bytes += sizeof(T) + text.capacity() + 1;
                }
                occupied = 1 + (bytes - 1) / CacheDefaults::ta_page_bytes;
            }
        }
        if (capacity_.pages != WindowCacheCapacity::kKeepResident)
            next.capacity_.pages = limit - std::min(limit, occupied);
        if constexpr (host_slot) next.reset(capacity, na<T>());
        else next.reset(capacity, initial_);
        // Keep the head in place when the retained interval still fits.
        // Otherwise pack the two wrapped spans into logical order.
        if (head <= std::min(size_, capacity) - keep) start = head;
        std::size_t src = head, dst = start;
        if constexpr (encoded) {
            if (spilled_ && backing_) {
                if (!next.backing_) next.spill_records();
                next.transfer_records(*this, head, start, keep, *next.backing_);
                keep = 0;
            }
        }
        for (std::size_t left = keep; left;) {
            const auto page = src / kChunk;
            const auto n = page_size(page);
            if (!text_slot && !spilled_ && !next.spilled_ && pages_.size() == page_count()
                && next.pages_.size() == next.page_count() && src % kChunk == 0
                && dst % kChunk == 0 && n <= left && n == next.page_size(dst / kChunk)) {
                next.pages_[dst / kChunk] = pages_[page];
                src += n;
                dst += n;
                left -= n;
            } else {
                next.write(dst++, read(src++));
                --left;
            }
            if (src == size_) src = 0;
        }
        next.capacity_ = capacity_;
    }
    *this = std::move(next);
    head = start;
}

template<class T, bool Graph>
void WindowValues<T, Graph>::reset_storage(std::size_t size, T initial, std::size_t occupied) {
    // This is representable storage geometry, never a data/cache limit.
    constexpr auto width = encoded ? std::max(sizeof(T), sizeof(RecordRef)) : sizeof(T);
    if (size > std::numeric_limits<std::size_t>::max() / width)
        throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
            {{"resource", "layout"}}, "window byte extent is not representable");
    size_ = size;
    if constexpr (!host_slot) initial_ = std::move(initial);
    const auto slots = owning_slots();
    spilled_ = can_spill && page_count() > slots - std::min(slots, occupied);
    if constexpr (text_slot) {
        const auto limit = capacity_.private_pages();
        spilled_ = size_ && !text_fits(initial_, limit - std::min(limit, occupied));
        if (StoreMemory::current() && StoreMemory::current()->limited()) spilled_ = size_ != 0;
    }
    if constexpr (host_slot)
        spilled_ = size_ && capacity_.pages != WindowCacheCapacity::kKeepResident;
    pages_.clear();
    backing_.reset();
    cache_.reset();
    cache_failure_ = nullptr;
    stats_ = {};
    page_looks_.store(0, std::memory_order_relaxed);
    if constexpr (can_spill) {
        leave_block();
        notes_.all_changed();
        // The first write asks for a block: a window that is declared
        // and never written holds nothing. A longer window keeps to
        // pages, holds only the written ones and shares them with copies.
        undecided_ = !spilled_ && size_ && size_ <= kChunk;
    }
    if (!spilled_) {
        if (!undecided_) pages_.resize(page_count());
    } else if (can_spill && !occupied && capacity_.pages == WindowCacheCapacity{}.pages) {
        // A large declaration alone is not a large run. Forward writers
        // start at zero; a newest-first ring writes zero and then wraps
        // to the far end. Keep both edges until a write needs the gap.
        pages_.resize(slots);
        spilled_ = false;
    } else {
        decltype(pages_){}.swap(pages_);
    }
    charge_directory();
    if constexpr (host_slot) {
        if (spilled_) backing_ = initialize_records(initial);
        else if (size_) initial_ = resident_record(initial);
    } else if constexpr (text_slot) {
        if (spilled_ && !initial_.empty()) spill_records();
        else if (!size_ || spilled_) std::string{}.swap(initial_);
    }
}

template<class T, bool Graph>
void WindowValues<T, Graph>::decide() {
    T* const block = block_.make(size_);
    if (block) std::uninitialized_fill_n(block, size_, initial_);
    else pages_.resize(page_count());
    flat_ = block;
    undecided_ = false;
#ifdef PINEFORGE_READ_COUNTERS
    if (block) report_resident();
#endif
}

template<class T, bool Graph>
void WindowValues<T, Graph>::write_slowly(std::size_t index, T value) {
    const bool heard = notes_.add(index);
    if (!heard) notes_.all_changed();
    put(index, value);
    if (!heard) open_.store(flat_, std::memory_order_relaxed);
}

template<class T, bool Graph>
void WindowValues<T, Graph>::copy_flat(const WindowValues& other) {
    add_counter(stats_.copied_values, size_);
    if (T* const block = block_.make(size_)) {
        std::uninitialized_copy_n(other.flat_, size_, block);
        flat_ = block;
        return;
    }
    pages_.resize(page_count());
    for (std::size_t i = 0; i < size_; ++i)
        if (std::memcmp(other.flat_ + i, &initial_, sizeof(T)) != 0)
            write_page(i, other.flat_[i]);
}

template<class T, bool Graph>
void WindowValues<T, Graph>::take_flat(WindowValues& other) noexcept {
    if constexpr (can_spill) {
        block_ = std::move(other.block_);
        flat_ = other.flat_;
        open_.store(other.open_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        undecided_ = other.undecided_;
        notes_.take(other.notes_);
        other.leave_block();
        other.undecided_ = false;
    }
    page_looks_.store(other.page_looks_.load(std::memory_order_relaxed),
                      std::memory_order_relaxed);
}

template<class T, bool Graph>
T WindowValues<T, Graph>::read_for_copy(std::size_t index) const {
    if (!spilled_ || !backing_) return read(index);
    T value;
    std::lock_guard<std::mutex> lock(backing_->io_mutex);
    backing_->file.read(index * sizeof(T), &value, sizeof(T));
    return value;
}

template<class T, bool Graph>
bool WindowValues<T, Graph>::go_back_to(const WindowValues& other) {
    const auto& theirs = other.notes_;
    std::uint64_t own = 0, others = 0;
    if (notes_.source && notes_.source == theirs.name.load(std::memory_order_relaxed)
        && notes_.holds(notes_.own_changes) && theirs.holds(notes_.source_changes)) {
        own = notes_.own_changes;
        others = notes_.source_changes;
    } else if (theirs.source && theirs.source == notes_.name.load(std::memory_order_relaxed)
               && notes_.holds(theirs.source_changes) && theirs.holds(theirs.own_changes)) {
        own = theirs.source_changes;
        others = theirs.own_changes;
    } else if (flat_ && other.flat_ && size_ == other.size_) {
        std::copy_n(other.flat_, size_, flat_);
        capacity_ = other.capacity_;
        initial_ = other.initial_;
        add_counter(stats_.copied_values, size_);
        made_equal_to(other);
        return true;
    } else {
        return false;
    }
    const auto bring = [&](std::size_t index) {
        put(index, other.read_for_copy(index));
        add_counter(stats_.copied_values, 1);
    };
    // Should one of them fail to come, this window equals no other.
    const auto last = notes_.changes;
    notes_.all_changed();
    for (; own != last; ++own) bring(notes_.places[own % WindowNotes::kPlaces]);
    for (; others != theirs.changes; ++others)
        bring(theirs.places[others % WindowNotes::kPlaces]);
    made_equal_to(other);
    return true;
}

template<class T, bool Graph>
T WindowValues<T, Graph>::read_page(std::size_t index) const {
    if constexpr (can_spill) {
        if (undecided_) return initial_;
    }
    look_at_page();
    const std::size_t page = index / kChunk, offset = index % kChunk;
    if (!spilled_) {
        const auto slot = resident_slot(page);
        const auto& value = slot < pages_.size() && pages_[slot]
            ? pages_[slot]->values[offset] : initial_;
        if constexpr (host_slot) {
            return read_element<T>(value.size(), [&](std::uint64_t pos, void* data, std::size_t n) {
                value.copy(static_cast<char*>(data), n, pos);
            });
        } else return value;
    }
    if constexpr (!host_slot) {
        if (!backing_) return initial_;
    }
    if constexpr (encoded) {
        const auto ref = record_ref(index);
        return read_element<T>(ref.length, [&](std::uint64_t pos, void* data, std::size_t n) {
            read_bytes(ref.offset + pos, data, n);
        });
    } else if constexpr (can_spill) {
        if (backing_->file.shares_history_cache(capacity_.pages)) {
            // A run has one LRU. Copy out just the requested value on
            // hits, rather than copying an entire page for every sample.
            T value;
            std::lock_guard<std::mutex> lock(backing_->io_mutex);
            auto& file = backing_->file;
            const auto reads = file.backing_reads(), bytes = file.backing_read_bytes();
            file.read(index * sizeof(T), &value, sizeof(T));
            const auto misses = file.backing_reads() - reads;
            add_counter(stats_.backing_reads, misses);
            add_counter(stats_.backing_read_attempts, misses);
            add_counter(stats_.backing_read_bytes, file.backing_read_bytes() - bytes);
            add_counter(misses ? stats_.misses : stats_.hits, 1);
            return value;
        }
        ensure_cache();
        std::array<T, kChunk> transfer;
        cache_failure_ = nullptr;
        const auto status = cache_->get_slice(cache_key(page),
            {reinterpret_cast<std::byte*>(transfer.data()), page_size(page) * sizeof(T)},
            offset * sizeof(T), sizeof(T));
        if (cache_failure_)
            std::rethrow_exception(std::exchange(cache_failure_, {}));
        require_cache_status(status);
        return transfer[offset];
    } else return initial_;
}

template<class T, bool Graph>
const T* WindowValues<T, Graph>::page_of(std::size_t page) const noexcept {
#ifdef PINEFORGE_READ_COUNTERS
    if (read_counters::observer) return nullptr;
#endif
    // A page of `bool` packs its values into bits.
    if constexpr (can_spill && !std::is_same_v<T, bool>) {
        const auto slot = resident_slot(page);
        if (slot < pages_.size() && pages_[slot]) {
            look_at_page();
            return pages_[slot]->values.data();
        }
    }
    return nullptr;
}

template<class T, bool Graph>
void WindowValues<T, Graph>::write_page(std::size_t index, T value) {
    look_at_page();
    const std::size_t page = index / kChunk, offset = index % kChunk;
    const auto slot = spilled_ ? pages_.size() : resident_slot(page);
    if constexpr (text_slot) {
        if (!spilled_ && !text_fits(value, capacity_.private_pages())) spill_records();
    }
    StoreLease lease;
    if constexpr (can_spill) {
        bool room = slot != pages_.size();
        if (!spilled_ && room && StoreMemory::current() &&
            (!pages_[slot] || !pages_[slot].unique())) {
            const auto bytes = page_size(page) * sizeof(T) + 256;
            room = lease.resize(Store::history, bytes, false) == bytes;
        }
        if (!spilled_ && !room) {
            make_writable_backing();
            std::vector<std::shared_ptr<Page>>{}.swap(pages_);
            spilled_ = true;
#ifdef PINEFORGE_READ_COUNTERS
            if (read_counters::observer) read_counters::observer->resident(this, 0);
#endif
        }
    }
    if (spilled_) {
        if constexpr (encoded) {
            if (!backing_ || !backing_.unique()) spill_records();
            const auto ref = append_record(*backing_, value);
            write_bytes(*backing_, index * sizeof(ref), &ref, sizeof(ref));
        } else if constexpr (can_spill) {
            // Invalidate first: a failed or partial write must not leave a warm tag.
            if (cache_) require_cache_status(cache_->invalidate(cache_key(page)));
            make_writable_backing();
            write_backing(*backing_, index, &value, 1);
        }
    } else {
        auto& stored = pages_[slot];
        if (!stored) {
            OwnedAllocator<Page> allocation;
            stored = std::allocate_shared<Page>(allocation, allocation, page_size(page), initial_,
                                                static_cast<const WindowPin<T>&>(*this));
            stored->lease = std::move(lease);
#ifdef PINEFORGE_READ_COUNTERS
            if constexpr (can_spill) report_resident();
#endif
        } else if (!stored.unique()) {
            OwnedAllocator<Page> allocation;
            stored = std::allocate_shared<Page>(allocation, allocation, *stored);
            stored->lease = std::move(lease);
            add_counter(stats_.copied_values, page_size(page));
        }
        if constexpr (host_slot) {
            stored->values[offset] = resident_record(value);
        } else if constexpr (pinned) {
            try { stored->values[offset] = std::move(value); }
            catch (...) { stored->refresh(); throw; }
            stored->refresh();
        } else {
            stored->values[offset] = std::move(value);
        }
    }
}

template<class T, bool Graph>
void WindowValues<T, Graph>::retire_page(std::size_t page) {
    if constexpr (can_spill) {
        // A flat window is one page: every place holds `initial_` again.
        if (flat_) {
            leave_block();
            undecided_ = true;
        }
        notes_.all_changed();
    }
    if (!spilled_) {
        const auto slot = resident_slot(page);
        if (slot < pages_.size()) pages_[slot].reset();
    }
    if (cache_) require_cache_status(cache_->invalidate(cache_key(page)));
}

template<class T, bool Graph>
void WindowValues<T, Graph>::observe_owned_storage(OwnedStorage& out) const noexcept {
    if (!out.visit(*this)) return;
    out.logical(out.product(size_, sizeof(T)));
    ::pineforge::observe_owned_storage(out, initial_);
    if (out.claim(flat_)) {
        out.payload(size_ * sizeof(T));
        out.metadata(LiveMemory::head_bytes);
    }
    // The pointer directory has its own capacity, including after clear().
    if (out.claim(pages_.data()))
        out.metadata(out.product(pages_.capacity(), sizeof(std::shared_ptr<Page>)));
    for (const auto& page : pages_) {
        if (!page || !out.claim(page.get())) continue;
        page->allocation.observe_owned_storage(out); // object + shared control allocation
        ::pineforge::observe_owned_storage(out, page->values);
    }
    if (cache_ && out.claim(&*cache_)) {
        // This immovable cache has one authoritative owner. Its public
        // counters contain the actual allocated metadata/payload bytes.
        const auto shared = read_cache_stats();
        out.metadata(shared.current_metadata_bytes);
        out.payload(shared.current_payload_bytes);
    }
    if (spilled_) out.workspace(encoded ? CacheDefaults::ta_page_bytes : sizeof(T) * kChunk);
    if (backing_ && out.claim(backing_.get())) {
        backing_->allocation.observe_owned_storage(out);
        backing_->file.observe_owned_storage(out);
    }
    if (cache_failure_) out.incomplete(OwnedStorageUnsupported::exception_state);
}

template<class T, bool Graph>
WindowCacheStats WindowValues<T, Graph>::cache_stats() const {
    auto result = stats_;
    const auto shared = read_cache_stats();
    add_counter(result.hits, shared.hits);
    add_counter(result.misses, shared.misses);
    add_counter(result.evictions, shared.evictions);
    add_counter(result.bypass_reads, shared.bypass_reads);
    add_counter(result.allocation_bypasses, shared.allocation_bypass_count);
    result.scratch_backed = spilled_;
    result.page_looks = page_looks_.load(std::memory_order_relaxed);
    OwnedStorage observation;
    observation.metadata(sizeof(*this));
    observe_owned_storage(observation);
    const auto owned = observation.usage();
    const auto bounded_size = [](std::uint64_t bytes) {
        return static_cast<std::size_t>(std::min<std::uint64_t>(
            bytes, std::numeric_limits<std::size_t>::max()));
    };
    result.workspace_bytes = bounded_size(owned.workspace_bytes);
    result.resident_metadata_bytes = bounded_size(owned.resident_metadata_bytes);
    result.resident_payload_bytes = bounded_size(owned.resident_payload_bytes);
    result.backing_bytes = owned.backing_bytes;
    result.logical_payload_bytes = owned.logical_payload_bytes;
    result.storage_complete = owned.complete();
    return result;
}

// The library has these (src/series.cpp).
extern template class WindowValues<double>;
extern template class WindowValues<bool>;
extern template class WindowValues<int>;
extern template class WindowValues<std::int64_t>;

// A history containing references is itself a rooted edge table. Its Store
// already owns the page budget. There is no second read cache, native handle
// directory or serialized image of a pointer. All-na histories stay lazy.
template<class T>
class WindowValues<T, true> {
    using Codec = ElementSerialization<T>;
    WindowCacheCapacity capacity_;
    std::size_t size_ = 0;
    ElementRoot table_;

    void materialize(o1::UdtGraph& graph) {
        table_ = ElementRoot(ElementStore(graph).make({0, 0, size_}));
    }

public:
    static constexpr std::size_t kChunk = 1024;
    explicit WindowValues(WindowCacheCapacity cache = WindowCacheScope::current()) : capacity_(cache) {}
    WindowValues(std::size_t size, T initial, WindowCacheCapacity cache = WindowCacheScope::current())
        : capacity_(cache) { reset(size, std::move(initial)); }

    void reset(std::size_t size, const T& initial) {
        WindowValues next(capacity_);
        next.size_ = size;
        if constexpr (uses_object_handle<T>) {
            const auto value = Codec::handle(initial);
            if (size && !value.is_na()) {
                auto& graph = value.graph();
                auto tx = graph.store().scope();
                next.materialize(graph);
                const auto table = next.table_.get();
                for (std::size_t i = 0; i < size; ++i)
                    graph.set_edge(table.id(), i, value.id());
                tx.commit();
            }
        } else if (size) {
            auto* store = ElementStore::current();
            if (!store)
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                                               "nested history requires an element store scope");
            auto tx = store->graph().store().scope();
            next.materialize(store->graph());
            const auto table = next.table_.get();
            store->put_value(table, 0, initial);
            const auto uniform = store->child(table, 0);
            for (std::size_t i = 1; i < size; ++i) store->bind(table, i, uniform);
            tx.commit();
        }
        *this = std::move(next);
    }
    T read(std::size_t index) const {
        if (!table_) return na<T>();
        const auto table = table_.get();
        ElementStore store(table.graph());
        const auto child = store.child(table, index);
        if (child.is_na()) return na<T>();
        if constexpr (uses_object_handle<T>) return Codec::from_handle(child);
        else return store.read<T>(child);
    }
    void write(std::size_t index, const T& value) {
        if constexpr (uses_object_handle<T>) {
            const auto object = Codec::handle(value);
            if (!table_ && object.is_na()) return;
            if (!table_) {
                auto& graph = object.graph();
                auto tx = graph.store().scope();
                ElementStore store(graph);
                const auto table = store.make({0, 0, size_});
                store.bind(table, index, object);
                ElementRoot root(table);
                tx.commit();
                table_ = std::move(root);
            } else {
                const auto table = table_.get();
                ElementStore(table.graph()).bind(table, index, object);
            }
        } else {
            const auto table = table_.get();
            ElementStore(table.graph()).put_value(table, index, value);
        }
    }
    void resize_ring(std::size_t capacity, std::size_t keep, std::size_t& head) {
        WindowValues next(capacity_);
        next.size_ = keep ? capacity : 0;
        if (keep && table_) {
            const auto source = table_.get();
            auto& graph = source.graph();
            auto tx = graph.store().scope();
            next.materialize(graph);
            const auto destination = next.table_.get();
            ElementStore store(graph);
            std::size_t dst = 0;
            const auto copy = [&](ObjectHandle child) { store.bind(destination, dst++, child); };
            const auto first = std::min(keep, size_ - head);
            store.visit_range(source, head, first, copy);
            store.visit_range(source, 0, keep - first, copy);
            tx.commit();
        }
        *this = std::move(next);
        head = 0;
    }
    void retire_page(std::size_t page) {
        if (!table_) return;
        const auto table = table_.get();
        auto& graph = table.graph();
        auto tx = graph.store().scope();
        const auto start = page * kChunk;
        ElementStore store(graph);
        for (std::size_t i = start; i < size_ && i - start < kChunk; ++i)
            store.bind(table, i, {});
        tx.commit();
    }
    std::size_t size() const noexcept { return size_; }
    WindowCacheCapacity cache_capacity() const noexcept { return capacity_; }
    ReadThroughCacheStats read_cache_stats() const noexcept { return {}; }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        if (out.visit(*this)) out.logical(out.product(size_, sizeof(o1::Id)));
    }
    WindowCacheStats cache_stats() const {
        WindowCacheStats stats;
        stats.scratch_backed = static_cast<bool>(table_);
        stats.resident_metadata_bytes = sizeof(*this);
        stats.logical_payload_bytes = size_ * sizeof(o1::Id);
        // The shared graph's backing and resident workspace are reported
        // once by its owner via Store::stats(), never per borrowed window.
        return stats;
    }
};

} // namespace detail

template<typename T>
class DynamicRingBuffer {
#ifdef PINEFORGE_READ_COUNTERS
    friend struct detail::read_counters::Probe;
#endif
    detail::WindowValues<T> buffer_;
    std::size_t head_ = 0;
    std::size_t size_ = 0;
    std::size_t capacity_ = 0;

    // Where the value at an offset lies in memory, see WindowValues::block_of().
    std::pair<const T*, std::size_t> block_at(std::size_t offset) const noexcept {
        const std::size_t slot = head_ + offset;
        return buffer_.block_of(slot < capacity_ ? slot : slot - capacity_);
    }

public:
    explicit DynamicRingBuffer(std::size_t capacity,
                               WindowCacheCapacity cache = WindowCacheScope::current())
        : buffer_(cache), capacity_(capacity) {}

    void push_front(T val) {
        if (buffer_.size() == 0) {
            if (capacity_ == 0) return;
            // Many declared Series never execute. Materialize on first write,
            // and again when a move took the window along.
            buffer_.reset(capacity_, na<T>());
        }
        if (size_ == 0) {
            buffer_.write(0, std::move_if_noexcept(val));
            size_ = 1;
            head_ = 0;
        } else {
            const auto next = (head_ == 0) ? capacity_ - 1 : head_ - 1;
            buffer_.write(next, std::move_if_noexcept(val));
            head_ = next;
            if (size_ < capacity_) {
                size_++;
            }
        }
    }

    void update_front(T val) {
        if (size_ == 0) {
            push_front(std::move_if_noexcept(val));
        } else {
            buffer_.write(head_, std::move_if_noexcept(val));
        }
    }

    // Reverse a push_front. At capacity the entering value overwrote the
    // oldest; restore it before moving the head back to the previous newest.
    void undo_push_front(std::optional<T> evicted) {
        if (size_ == 0) return;
        if (evicted) buffer_.write(head_, std::move_if_noexcept(*evicted));
        else --size_;
        head_ = size_ == 0 || head_ + 1 == capacity_ ? 0 : head_ + 1;
    }

    T operator[](std::size_t offset) const {
        if (offset >= size_) {
            return na<T>();
        }
        // offset < size_ <= capacity_ and head_ < capacity_, so
        // head_ + offset < 2 * capacity_: one conditional subtract
        // replaces the hardware divide of `% capacity_`.
        std::size_t idx = head_ + offset;
        if (idx >= capacity_) idx -= capacity_;
        return buffer_.read(idx);
    }

    // Oldest first. Where the values lie is asked once for each block, not at each of them.
    class Oldest {
        const DynamicRingBuffer* ring_;
        const T* values_;
        std::size_t left_, place_;

    public:
        explicit Oldest(const DynamicRingBuffer& ring)
            : ring_(&ring), values_(nullptr), left_(ring.size_), place_(0) {
            if (left_) std::tie(values_, place_) = ring.block_at(left_ - 1);
        }
        T operator*() const { return values_ ? values_[place_] : (*ring_)[left_ - 1]; }
        Oldest& operator++() {
            --left_;
            // Down to the first place of a block, then on at the end of the next one.
            if (place_) --place_;
            else if (left_) std::tie(values_, place_) = ring_->block_at(left_ - 1);
            return *this;
        }
    };
    Oldest oldest() const { return Oldest(*this); }

    std::size_t size() const { return size_; }
    std::size_t capacity() const { return capacity_; }
    WindowCacheCapacity cache_capacity() const { return buffer_.cache_capacity(); }
    WindowCacheStats cache_stats() const { return buffer_.cache_stats(); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        buffer_.observe_owned_storage(out);
    }
    // Optional read lines only; cache_stats() also counts fixed owner metadata.
    detail::ReadThroughCacheStats read_cache_stats() const noexcept {
        return buffer_.read_cache_stats();
    }

    void clear() {
        head_ = 0;
        size_ = 0;
        buffer_.reset(0, na<T>());
    }

    void resize(std::size_t new_capacity) {
        if (new_capacity == capacity_) return;
        const auto new_size = std::min(size_, new_capacity);
        buffer_.resize_ring(new_capacity, new_size, head_);
        capacity_ = new_capacity;
        size_ = new_size;
    }
};

/*
 * PineScript history indexing for transpiled series (close, open, user vars, etc.)
 *
 * Pine uses expr[k] with k = 0 on the current bar, k >= 1 meaning k bars into the past
 * (close[1] = previous bar). Newest values live at the front of the ring; operator[](k)
 * reads k steps into the past. Codegen emits the same k for _s_close[k] and Series vars.
 *
 * push() — new bar; update() — same bar (magnifier intrabar). Negative or out-of-range
 * offsets return na (insufficient history).
 */

template<typename T>
class Series {
#ifdef PINEFORGE_READ_COUNTERS
    friend struct detail::read_counters::Probe;
#endif
    DynamicRingBuffer<T> buf;

public:
    explicit Series(int max_len = 500, WindowCacheCapacity cache = WindowCacheScope::current())
        : buf(max_len, cache) {}

    void push(T value) {
        buf.push_front(std::move_if_noexcept(value));
    }

    void update(T value) {
        buf.update_front(std::move_if_noexcept(value));
    }

    T operator[](int offset) const {
        // An offset below zero becomes one past any size, so it reads na too.
        return buf[static_cast<std::size_t>(offset)];
    }

    T current() const {
        return (*this)[0];
    }

    int size() const {
        return static_cast<int>(buf.size());
    }
    WindowCacheCapacity cache_capacity() const { return buf.cache_capacity(); }
    WindowCacheStats cache_stats() const { return buf.cache_stats(); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        buf.observe_owned_storage(out);
    }

    void clear() {
        buf.clear();
    }
};

} // namespace pineforge
