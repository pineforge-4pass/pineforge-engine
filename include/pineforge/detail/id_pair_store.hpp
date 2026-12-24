#pragma once

// Exact string / string-pair tables with no per-key RAM
// directory. Like the file of successor roots, scratch files are private,
// unlinked at creation, close-on-exec, and accessed with pread/pwrite.
#include <pineforge/detail/id_pair_scratch_file.hpp>
#include <pineforge/detail/id_table_read_cache.hpp>
#include <pineforge/detail/scratch_sequence.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unistd.h>
#include <utility>

namespace pineforge::detail {

// IdPairScratchFile and its errno-preserving auxiliary failure live in
// id_pair_scratch_file.hpp.
// One 40-byte record plus both strings per distinct key ever seen, and a
// 16-byte on-disk hash slot at <= 1/2 load (32..64 bytes/key after warmup).
// Replacing a value, erasing and recurring reuse the original record.
// Single keys and pairs are separate domains; ("x", "") is not single "x".
// Hash collisions are always resolved by comparing the complete byte strings.
template<class Value>
class IdPairStore {
    static_assert(std::is_integral_v<Value> && sizeof(Value) == 8,
                  "id auxiliary values are fixed-width 64-bit integers");
    using MemoryKey = std::pair<std::string, std::optional<std::string>>;
    using Probe = std::pair<std::string_view, std::optional<std::string_view>>;
    struct KeyLess {
        using is_transparent = void;
        bool operator()(const Probe& a, const Probe& b) const { return a < b; }
    };
    struct MemoryMap : std::map<MemoryKey, Value, KeyLess> {
        std::size_t budget = CacheDefaults::id_window_bytes;
        std::size_t charged = 0;
        bool spilled = false;
    };
    using Offsets = ScratchSequence<std::uint64_t>;
    bool in_memory() const noexcept { return memory_ && !memory_->spilled; }

    struct Slot {
        std::uint64_t hash = 0;
        std::uint64_t offset_plus_one = 0;
    };
    struct Header {
        std::uint64_t hash = 0;
        std::uint64_t first_size = 0;
        std::uint64_t second_size = 0;
        Value value = 0;
        std::uint64_t flags = 0;
    };
    static_assert(sizeof(Slot) == 16 && sizeof(Header) == 40,
                  "id scratch layout must have no padding");
    static constexpr std::uint64_t kLive = 1;
    static constexpr std::uint64_t kPair = 2;
    static constexpr std::uint64_t kInitialSlots = 64;

public:
    struct Entry {
        std::string first;
        Value second = 0;
        std::optional<std::string> from_entry;
    };

    // Streaming iteration owns only its current strings. It is invalidated
    // by mutation; no adapter caller keeps an iterator across a write.
    class const_iterator {
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = Entry;
        using difference_type = std::ptrdiff_t;
        using pointer = const Entry*;
        using reference = const Entry&;

        const_iterator() = default;
        reference operator*() const { return *entry_; }
        pointer operator->() const { return &*entry_; }
        const_iterator& operator++() {
            if (owner_->in_memory()) {
                ++memory_at_;
                load_memory();
            } else {
                offset_ = next_;
                load_disk();
            }
            return *this;
        }
        const_iterator operator++(int) {
            const_iterator before = *this;
            ++*this;
            return before;
        }
        bool operator==(const const_iterator& other) const {
            if (owner_ != other.owner_) return false;
            if (!entry_ || !other.entry_) return !entry_ && !other.entry_;
            return owner_->in_memory() ? memory_at_ == other.memory_at_ : offset_ == other.offset_;
        }
        bool operator!=(const const_iterator& other) const { return !(*this == other); }

    private:
        friend class IdPairStore;
        const_iterator(const IdPairStore* owner, bool end) : owner_(owner) {
            if (end) return;
            if (owner_->in_memory()) {
                memory_at_ = owner_->memory_->begin();
                load_memory();
            } else {
                if (owner_->memory_) order_ = owner_->fixture_order();
                load_disk();
            }
        }
        void load_memory() {
            entry_.reset();
            if (memory_at_ != owner_->memory_->end())
                entry_.emplace(Entry{memory_at_->first.first, memory_at_->second,
                                      memory_at_->first.second});
        }
        void load_disk() {
            entry_.reset();
            if (order_) {
                if (rank_ == order_->size()) return;
                offset_ = order_->at(rank_++);
            }
            while (offset_ < owner_->data_bytes_) {
                const Header header = owner_->read_header(offset_);
                next_ = offset_ + sizeof(Header) + header.first_size + header.second_size;
                if ((header.flags & kLive) != 0) {
                    Entry row;
                    row.first.resize(static_cast<std::size_t>(header.first_size));
                    owner_->read_data(offset_ + sizeof(Header), row.first.data(), row.first.size());
                    row.second = header.value;
                    if ((header.flags & kPair) != 0) {
                        row.from_entry.emplace(static_cast<std::size_t>(header.second_size), '\0');
                        owner_->read_data(offset_ + sizeof(Header) + header.first_size,
                                          row.from_entry->data(), row.from_entry->size());
                    }
                    entry_.emplace(std::move(row));
                    return;
                }
                offset_ = next_;
            }
        }
        const IdPairStore* owner_ = nullptr;
        std::uint64_t offset_ = 0;
        std::uint64_t next_ = 0;
        typename MemoryMap::const_iterator memory_at_{};
        std::shared_ptr<Offsets> order_;
        std::size_t rank_ = 0;
        std::optional<Entry> entry_;
    };

    IdPairStore() = default;
    explicit IdPairStore(std::size_t cache_bytes) : read_cache_(cache_bytes) {}
    explicit IdPairStore(IdTableReadCache::Policy cache) : read_cache_(cache) {}
    explicit IdPairStore(CacheCapacity capacity)
        : IdPairStore(IdTableReadCache::policy_for_capacity(capacity)) {}
    void set_cache_capacity(CacheCapacity capacity) {
        read_cache_.set_cache_capacity(capacity);
    }
    std::size_t resident_read_bytes() const noexcept { return read_cache_.resident_bytes(); }
    IdPairStore(const IdPairStore&) = delete;
    IdPairStore& operator=(const IdPairStore&) = delete;
    IdPairStore(IdPairStore&& other) noexcept { swap(other); }
    IdPairStore& operator=(IdPairStore&& other) noexcept {
        if (this != &other) {
            IdPairStore moved(std::move(other));
            swap(moved);
        }
        return *this;
    }

    void set_directory(const std::string& directory) {
        if ((data_.opened() || index_.opened()) && directory != directory_)
            throw std::logic_error("id table directory changed during run");
        directory_ = directory;
    }
    void clear() noexcept {
        read_cache_.release();
        data_.reset();
        index_.reset();
        data_bytes_ = 0;
        slots_ = 0;
        used_ = 0;
        size_ = 0;
        if (memory_) {
            memory_->clear();
            memory_->charged = 0;
            memory_->spilled = false;
        }
    }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    std::uint64_t disk_bytes() const noexcept { return data_bytes_ + slots_ * sizeof(Slot); }
    const_iterator begin() const { return const_iterator(this, false); }
    const_iterator end() const { return const_iterator(this, true); }

    void fixture_count_io(IdPairScratchFile::FixtureIO* io) noexcept {
        data_.fixture_count_io(io); index_.fixture_count_io(io);
    }

    // Explicit per-instance fixture seams, never chosen by the engine.
    // No global switch, environment knob, cached key roster or fallback on IO
    // failure. clear() preserves this choice for a second run on the host.
    void fixture_use_memory_reference(std::size_t bytes = CacheDefaults::id_window_bytes) {
        if (used_ != 0 || size_ != 0 || data_.opened() || index_.opened())
            throw std::logic_error("id table fixture backend changed after use");
        memory_ = std::make_unique<MemoryMap>();
        memory_->budget = bytes;
    }
    std::size_t fixture_resident_bytes() const noexcept {
        return memory_ ? memory_->charged : 0;
    }
    // Borrow fragments only for the call. A present empty second key gets
    // one zero-length fragment; an absent key gets no second callback.
    template<class Visit>
    void visit_parts(std::size_t bytes, Visit visit) const {
        std::array<char,512> buffer{};
        const auto width = std::clamp<std::size_t>(bytes,1,buffer.size());
        if (in_memory()) {
            for (const auto& row : *memory_) {
                const auto emit = [&](bool second, std::string_view key) {
                    std::size_t at = 0;
                    do {
                        const auto part = key.substr(at,width);
                        visit(second,at,part,row.second);
                        at += part.size();
                    } while (at < key.size());
                };
                emit(false,row.first.first);
                if (row.first.second) emit(true,*row.first.second);
            }
            return;
        }
        const auto order = memory_ ? fixture_order() : nullptr;
        for (std::uint64_t at = 0, rank = 0; order ? rank < order->size() : at < data_bytes_;) {
            if (order) at = order->at(rank++);
            const auto row = read_header(at);
            at += sizeof(Header);
            const auto emit = [&](bool second, std::uint64_t length) {
                std::uint64_t done = 0;
                do {
                    const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(length-done,width));
                    if (n) read_data(at+done,buffer.data(),n);
                    visit(second,done,std::string_view(buffer.data(),n),row.value);
                    done += n;
                } while (done < length);
                at += length;
            };
            if (!(row.flags & kLive)) { at += row.first_size + row.second_size; continue; }
            emit(false,row.first_size);
            if (row.flags & kPair) emit(true,row.second_size);
        }
    }
    void fixture_force_hash_collisions(std::uint64_t hash) {
        if (used_ != 0 || size_ != 0 || data_.opened() || index_.opened())
            throw std::logic_error("id table fixture hash changed after use");
        fixture_hash_ = hash;
    }

    std::optional<Value> lookup(std::string_view id) const { return lookup_key(id, std::nullopt); }
    std::optional<Value> lookup(std::string_view id, std::string_view from_entry) const {
        return lookup_key(id, from_entry);
    }
    Value at(const std::string& id) const {
        const auto found = lookup(id);
        if (!found) throw std::out_of_range("id auxiliary key is absent");
        return *found;
    }
    bool insert_or_assign(std::string_view id, Value value) {
        return assign_key(id, std::nullopt, value);
    }
    bool insert_or_assign(std::string_view id, std::string_view from_entry, Value value) {
        return assign_key(id, from_entry, value);
    }
    void min_assign(std::string_view id, Value value) {
        const auto old = lookup(id);
        if (!old || value < *old) insert_or_assign(id, value);
    }
    void min_assign(std::string_view id, std::string_view from_entry, Value value) {
        const auto old = lookup(id, from_entry);
        if (!old || value < *old) insert_or_assign(id, from_entry, value);
    }
    bool erase(std::string_view id) { return erase_key(id, std::nullopt); }
    bool erase(std::string_view id, std::string_view from_entry) {
        return erase_key(id, from_entry);
    }

private:
    void swap(IdPairStore& other) noexcept {
        using std::swap;
        // std::swap uses the cache's invalidating moves, never line transfer.
        swap(read_cache_, other.read_cache_);
        swap(data_, other.data_);
        swap(index_, other.index_);
        swap(directory_, other.directory_);
        swap(data_bytes_, other.data_bytes_);
        swap(slots_, other.slots_);
        swap(used_, other.used_);
        swap(size_, other.size_);
        swap(memory_, other.memory_);
        swap(fixture_hash_, other.fixture_hash_);
    }
    static MemoryKey memory_key(std::string_view first, std::optional<std::string_view> second) {
        return {std::string(first), second ? std::optional<std::string>{std::string(*second)}
                                           : std::nullopt};
    }
    // The fixture oracle iterates in std::map order, even after migration.
    // Sort record addresses, never key objects or their complete text.
    std::shared_ptr<Offsets> fixture_order() const {
        auto rows = std::make_shared<Offsets>();
        rows->set_directory(directory_);
        for (std::uint64_t at = 0; at < data_bytes_;) {
            const auto h = read_header(at);
            if (h.flags & kLive) rows->push_back(at);
            at += sizeof(Header) + h.first_size + h.second_size;
        }
        rows->stable_sort([&](std::uint64_t left, std::uint64_t right) {
            const auto a = read_header(left), b = read_header(right);
            left += sizeof(Header);
            right += sizeof(Header);
            const auto compare = [&](std::uint64_t x, std::uint64_t y) {
                std::array<char,512> l{}, r{};
                for (auto n = std::min(x,y); n;) {
                    const auto count = std::min<std::uint64_t>(l.size(),n);
                    read_data(left,l.data(),count);
                    read_data(right,r.data(),count);
                    const int cmp = std::char_traits<char>::compare(l.data(),r.data(),count);
                    if (cmp) return cmp;
                    left += count; right += count; n -= count;
                }
                return (x > y) - (x < y);
            };
            if (const int cmp = compare(a.first_size,b.first_size)) return cmp < 0;
            if ((a.flags ^ b.flags) & kPair) return !(a.flags & kPair);
            return compare(a.second_size,b.second_size) < 0;
        });
        return rows;
    }
    void spill_fixture() {
        IdPairStore next;
        next.directory_ = directory_;
        next.fixture_hash_ = fixture_hash_;
        for (const auto& row : *memory_)
            next.assign_key(row.first.first,row.first.second,row.second);
        // Publish only after a complete copy. Keep the fixture choice for clear().
        using std::swap;
        swap(data_,next.data_);
        swap(index_,next.index_);
        data_bytes_ = next.data_bytes_;
        slots_ = next.slots_;
        used_ = next.used_;
        memory_->clear();
        memory_->charged = 0;
        memory_->spilled = true;
    }
    static constexpr std::size_t node_charge = sizeof(typename MemoryMap::value_type)
        + 4 * sizeof(void*) + 2;
    static std::uint64_t key_hash(std::string_view first,
                                  std::optional<std::string_view> second) noexcept {
        std::uint64_t hash = 1469598103934665603ULL;
        const auto byte = [&hash](unsigned char value) {
            hash ^= value;
            hash *= 1099511628211ULL;
        };
        const auto string = [&byte](std::string_view value) {
            const auto length = static_cast<std::uint64_t>(value.size());
            for (unsigned shift = 0; shift < 64; shift += 8)
                byte(static_cast<unsigned char>(length >> shift));
            for (const unsigned char value_byte : value) byte(value_byte);
        };
        byte(second ? 1 : 0);
        string(first);
        if (second) string(*second);
        return hash;
    }
    std::uint64_t hash_for_key(std::string_view first,
                              std::optional<std::string_view> second) const noexcept {
        return fixture_hash_ ? *fixture_hash_ : key_hash(first, second);
    }
    void read_data(std::uint64_t offset, void* destination, std::size_t length) const {
        read_cache_.read(data_, data_.disk_backed(), data_bytes_, 0, offset, destination, length);
    }
    void write_data(std::uint64_t offset, const void* source, std::size_t length) {
        if (data_.disk_backed()) read_cache_.before_write(0, data_bytes_, offset, length);
        data_.write(offset, source, length);
    }
    void read_index(std::uint64_t offset, void* destination, std::size_t length) const {
        read_cache_.read(index_, index_.disk_backed(), slots_ * sizeof(Slot),
                         1, offset, destination, length);
    }
    void write_index(std::uint64_t offset, const void* source, std::size_t length) {
        if (index_.disk_backed()) read_cache_.before_write(1, slots_ * sizeof(Slot), offset, length);
        index_.write(offset, source, length);
    }
    Header read_header(std::uint64_t offset) const {
        if (offset > data_bytes_ || data_bytes_ - offset < sizeof(Header))
            throw IdPairStoreError(EIO, "id table truncated record");
        Header header;
        read_data(offset, &header, sizeof(header));
        const auto available = data_bytes_ - offset - sizeof(Header);
        if (header.first_size > available || header.second_size > available - header.first_size
            || (header.flags & ~(kLive | kPair)) != 0
            || ((header.flags & kPair) == 0 && header.second_size != 0))
            throw IdPairStoreError(EIO, "id table invalid record");
        return header;
    }
    bool equal_string(std::uint64_t offset, std::uint64_t length, std::string_view key) const {
        if (length != key.size()) return false;
        std::array<char, 512> buffer{};
        for (std::size_t at = 0; at < key.size();) {
            const auto count = std::min(buffer.size(), key.size() - at);
            read_data(offset + at, buffer.data(), count);
            if (key.compare(at, count, buffer.data(), count) != 0) return false;
            at += count;
        }
        return true;
    }
    // The first empty slot or the exact key's slot. Dead records retain
    // their slot, so erasing cannot break another key's probe chain.
    std::pair<std::uint64_t, Slot> locate(std::string_view first,
            std::optional<std::string_view> second, std::uint64_t hash) const {
        std::uint64_t at = hash & (slots_ - 1);
        for (std::uint64_t probes = 0; probes < slots_; ++probes) {
            Slot slot;
            read_index(at * sizeof(Slot), &slot, sizeof(slot));
            if (slot.offset_plus_one == 0) return {at, slot};
            if (slot.hash == hash) {
                const auto offset = slot.offset_plus_one - 1;
                const Header header = read_header(offset);
                if (header.hash != slot.hash)
                    throw IdPairStoreError(EIO, "id table mismatched index");
                if (((header.flags & kPair) != 0) == second.has_value()
                    && equal_string(offset + sizeof(Header), header.first_size, first)
                    && (!second || equal_string(offset + sizeof(Header) + header.first_size,
                                                header.second_size, *second))) return {at, slot};
            }
            at = (at + 1) & (slots_ - 1);
        }
        throw IdPairStoreError(EIO, "id table full index");
    }
    static void place_slot(IdPairScratchFile& index, std::uint64_t slots, const Slot& slot) {
        std::uint64_t at = slot.hash & (slots - 1);
        for (std::uint64_t probes = 0; probes < slots; ++probes) {
            Slot existing;
            index.read(at * sizeof(Slot), &existing, sizeof(existing));
            if (existing.offset_plus_one == 0) {
                index.write(at * sizeof(Slot), &slot, sizeof(slot));
                return;
            }
            at = (at + 1) & (slots - 1);
        }
        throw IdPairStoreError(EIO, "id table rehash overflow");
    }
    void grow_index() {
        constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())
            / sizeof(Slot);
        if (slots_ > maximum / 2) throw IdPairStoreError(EFBIG, "id table index exhausted");
        if (data_.disk_backed() || index_.disk_backed()) read_cache_.invalidate();
        const auto next_slots = slots_ == 0 ? kInitialSlots : slots_ * 2;
        IdPairScratchFile next(ScratchStore::erased_minima_idx);
        next.fixture_count_io(index_.fixture_io());
        next.open(directory_);
        next.resize(next_slots * sizeof(Slot)); // fresh sparse bytes read as zero
        std::array<Slot, 128> buffer{};
        for (std::uint64_t at = 0; at < slots_;) {
            const auto count = std::min<std::uint64_t>(buffer.size(), slots_ - at);
            index_.read(at * sizeof(Slot), buffer.data(),
                        static_cast<std::size_t>(count) * sizeof(Slot));
            for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i)
                if (buffer[i].offset_plus_one != 0) place_slot(next, next_slots, buffer[i]);
            at += count;
        }
        index_ = std::move(next); // publish only a complete replacement
        if (data_.disk_backed() || index_.disk_backed()) read_cache_.invalidate();
        slots_ = next_slots;
    }
    std::optional<Value> lookup_key(std::string_view first,
                                    std::optional<std::string_view> second) const {
        if (in_memory()) {
            const auto found = memory_->find(Probe{first, second});
            return found == memory_->end() ? std::nullopt : std::optional<Value>{found->second};
        }
        if (slots_ == 0) return std::nullopt;
        const auto found = locate(first, second, hash_for_key(first, second)).second;
        if (found.offset_plus_one == 0) return std::nullopt;
        const Header header = read_header(found.offset_plus_one - 1);
        return (header.flags & kLive) != 0 ? std::optional<Value>{header.value} : std::nullopt;
    }
    bool assign_key(std::string_view first, std::optional<std::string_view> second, Value value) {
        if (in_memory()) {
            const auto found = memory_->find(Probe{first,second});
            if (found != memory_->end()) {
                found->second = value;
                return false;
            }
            const auto left = memory_->budget - memory_->charged;
            const auto length = second ? second->size() : 0;
            if (left >= node_charge && first.size() <= left - node_charge
                && length <= left - node_charge - first.size()) {
                memory_->emplace(memory_key(first,second),value);
                memory_->charged += node_charge + first.size() + length;
                ++size_;
                return true;
            }
            spill_fixture();
        }
        const auto hash = hash_for_key(first, second);
        if (slots_ == 0) grow_index();
        auto found = locate(first, second, hash);
        if (found.second.offset_plus_one != 0) {
            const auto offset = found.second.offset_plus_one - 1;
            Header header = read_header(offset);
            const bool inserted = (header.flags & kLive) == 0;
            header.value = value;
            header.flags |= kLive;
            write_data(offset, &header, sizeof(header));
            if (inserted) ++size_;
            return inserted;
        }
        if (used_ >= slots_ / 2) {
            grow_index();
            found = locate(first, second, hash);
        }
        if (size_ == std::numeric_limits<std::size_t>::max())
            throw IdPairStoreError(EFBIG, "id table size exhausted");
        const auto second_size = second ? second->size() : 0;
        constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
        if (data_bytes_ > maximum - sizeof(Header)
            || first.size() > maximum - data_bytes_ - sizeof(Header)
            || second_size > maximum - data_bytes_ - sizeof(Header) - first.size())
            throw IdPairStoreError(EFBIG, "id table data exhausted");
        Header header{hash, static_cast<std::uint64_t>(first.size()),
                      static_cast<std::uint64_t>(second_size), value, kLive | (second ? kPair : 0)};
        data_.open(directory_);
        write_data(data_bytes_, &header, sizeof(header));
        write_data(data_bytes_ + sizeof(Header), first.data(), first.size());
        if (second)
            write_data(data_bytes_ + sizeof(Header) + first.size(), second->data(), second->size());
        const Slot slot{hash, data_bytes_ + 1};
        write_index(found.first * sizeof(Slot), &slot, sizeof(slot));
        data_bytes_ += sizeof(Header) + first.size() + second_size;
        ++used_;
        ++size_;
        return true;
    }
    bool erase_key(std::string_view first, std::optional<std::string_view> second) {
        if (in_memory()) {
            const auto found = memory_->find(Probe{first,second});
            if (found == memory_->end()) return false;
            memory_->charged -= node_charge + first.size() + (second ? second->size() : 0);
            memory_->erase(found);
            --size_;
            return true;
        }
        if (slots_ == 0) return false;
        const auto found = locate(first, second, hash_for_key(first, second)).second;
        if (found.offset_plus_one == 0) return false;
        const auto offset = found.offset_plus_one - 1;
        Header header = read_header(offset);
        if ((header.flags & kLive) == 0) return false;
        header.flags &= ~kLive;
        write_data(offset, &header, sizeof(header));
        --size_;
        return true;
    }

    IdPairScratchFile data_{ScratchStore::erased_minima};
    IdPairScratchFile index_{ScratchStore::erased_minima_idx};
    // Disabled unless the owner explicitly supplies a bounded capacity.
    // Data+index share one allocation.
    IdTableReadCache read_cache_;
    std::string directory_;
    std::uint64_t data_bytes_ = 0;
    std::uint64_t slots_ = 0;
    std::uint64_t used_ = 0; // distinct keys including erased keys
    std::size_t size_ = 0;  // live keys
    std::unique_ptr<MemoryMap> memory_; // allocated only by the explicit fixture seam
    std::optional<std::uint64_t> fixture_hash_; // collision oracle seam, physical only
};

} // namespace pineforge::detail
