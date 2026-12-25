#pragma once

#include <pineforge/detail/o1_store.hpp>
#include <pineforge/detail/script_store.hpp>
#include <pineforge/map_capacity.hpp>
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/script_string.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge {

namespace detail {

template <typename T>
using PineMapBare = std::remove_cv_t<std::remove_reference_t<T>>;

// A map method called on an na map ID: pine_na_reference. These raise the
// exception type and English the map always had; out of line and cold, so
// the methods that check stay as small as they were.
[[noreturn, gnu::noinline, gnu::cold]] inline void map_na_error(const char* what) {
    throw coded<std::runtime_error>(RunFailureCode::pine_na_reference,
                                    {{"object", "map"}}, what);
}

// A broken key index, an unreachable size or a checkpoint never taken: an
// engine invariant.
template <class Base>
[[noreturn, gnu::noinline, gnu::cold]] void map_invariant_error(const char* what) {
    throw coded<Base>(RunFailureCode::engine_invariant, {}, what);
}

template <typename T>
inline constexpr bool is_pine_map_key_v =
    std::is_integral_v<PineMapBare<T>> ||
    std::is_floating_point_v<PineMapBare<T>> ||
    std::is_enum_v<PineMapBare<T>> ||
    std::is_same_v<PineMapBare<T>, std::string> ||
    std::is_same_v<PineMapBare<T>, ScriptString>;

// A value that names an object by an ID (a handle into an arena owned by the
// code that defines the handle) declares itself a reference with a nested type:
//
//     struct Handle {
//         std::int32_t id = -1;
//         using map_reference_value = void;
//     };
//
// A map keeps such a value in its slots as bytes, and a map checkpoint keeps
// which object each key refers to without copying or walking any object.  The
// owner of the objects checkpoints their state, each object once, so keys that
// referred to one object refer to that same object after a restore.  Only a
// trivially copyable, default-constructible type qualifies: the map holds it in
// its slots, never in the heap table that a checkpoint does not copy.  A type
// without the declaration is not taken: being trivially copyable does not say
// who restores the object an ID names.
template <typename T, typename = void>
struct MapReferenceValue : std::false_type {};

template <typename T>
struct MapReferenceValue<T, std::void_t<typename T::map_reference_value>>
    : std::bool_constant<std::is_trivially_copyable_v<T> &&
                         std::is_default_constructible_v<T>> {};

template <typename T>
inline constexpr bool is_pine_map_snapshot_value_v =
    !std::is_reference_v<T> &&
    (std::is_arithmetic_v<PineMapBare<T>> ||
     std::is_enum_v<PineMapBare<T>> ||
     std::is_same_v<PineMapBare<T>, std::string> ||
     std::is_same_v<PineMapBare<T>, ScriptString> ||
     MapReferenceValue<PineMapBare<T>>::value);

template <typename Key, bool = std::is_floating_point_v<PineMapBare<Key>>>
struct MapKeyIdentityAndStorage {
    using Identity = Key;
    static const Key& identity(const Key& key) noexcept { return key; }
    static const Key& stored(const Key& key) noexcept { return key; }
};

// Pine has one missing float key. NaN does not equal itself, so use an empty
// optional for its hash and equality, and one quiet NaN in the stored keys.
template <typename Key>
struct MapKeyIdentityAndStorage<Key, true> {
    using Float = PineMapBare<Key>;
    using Identity = std::optional<Float>;

    static Identity identity(Float key) noexcept {
        if (std::isnan(key)) return std::nullopt;
        return key;
    }

    static Float stored(Float key) noexcept {
        return identity(key).value_or(std::numeric_limits<Float>::quiet_NaN());
    }
};

// ---------------------------------------------------------------------------
// Map state over the shared O(1) script-state store (include/pineforge/detail/
// o1_store.hpp). For scalars, strings and enabled external codecs, the entry
// arena, the hash index and every retained string payload live in store
// objects, so the resident heap is the store's fixed page window however many
// pairs or payload bytes the script has put.  Only the handle (a few words) and
// the ids of its two arena objects are heap.
//
// Payload types.  A string (key or value) of up to kMapInlineBytes is held in
// its slot; a longer one is one immutable store object, written once and never
// changed while any map, snapshot or enumeration can still read it. Reference
// counts live beside the bytes in the Store. The entry slot holds inline
// values directly. Other values use an ElementSlots plane indexed by the
// very same slot, with a charged owning fallback. Store objects keep their declared
// bounds, but materialize data chunks only when a write reaches them; an
// unmaterialized chunk reads as zero.

inline constexpr const char* kMapStoreTransferError = "map store transfer is short";
inline constexpr const char* kMapSequenceRangeError = "map sequence index out of range";

inline constexpr std::size_t kMapInlineBytes = 24;

// A generated external UDT/collection codec can specialize this hook. The
// representation must contain stable Store ids/scalars only; retain/release
// own the representation independently of any C++ temporary. Encode/retain/
// release execute inside the caller's Store transaction. A codec must define
// its alias identity, recursive checkpoint and canonical hash contract in
// generated code; merely being trivially copyable does not prove that.
// Opaque legacy values retain their old shallow-copy semantics in the
// prepared handle table. Only ScriptString has a shipped codec here.
template <typename T>
struct MapExternalCodec {
    static constexpr bool enabled = false;
    using Rep = char;
};

template <>
struct MapExternalCodec<ScriptString> {
    static constexpr bool enabled = true;
    using Rep = ScriptString::Handle;
    static Rep encode(o1::Store& store, const ScriptString& text) {
        if (!text.store() || text.store() == &store) return text.pin();
        ScriptString copy(store, {}, text.size());
        copy.append(text);
        return copy.pin();
    }
    static ScriptString decode(o1::Store& store, Rep rep) {
        return ScriptString::from_handle(store, rep);
    }
    static void retain(o1::Store& store, Rep rep) {
        auto value = ScriptString::from_handle(store, rep);
        (void)value.pin();
    }
    static void release(o1::Store& store, Rep rep) { ScriptString::unpin(store, rep); }
};

// A string as a slot holds it: inline bytes, or the id of the immutable store
// object that holds all of them.
struct MapStringRep {
    o1::Id external;
    std::uint64_t length;
    char inline_bytes[kMapInlineBytes];
};
static_assert(std::is_trivially_copyable_v<MapStringRep>,
              "a string slot must be copyable as bytes");

template <typename T>
inline constexpr bool is_map_string_v = std::is_same_v<PineMapBare<T>, std::string>;

template <typename T>
inline constexpr bool is_map_inline_v =
    !is_map_string_v<T> && !MapExternalCodec<PineMapBare<T>>::enabled &&
    (MapReferenceValue<PineMapBare<T>>::value ||
     !ElementSlots<PineMapBare<T>>::uses_store()) &&
    std::is_trivially_copyable_v<PineMapBare<T>> &&
    std::is_default_constructible_v<PineMapBare<T>>;

// What a slot stores for a T: the T itself, a MapStringRep, or (a handle kept
// in the heap table) one unused byte.
template <typename T>
using MapRepOf = std::conditional_t<
    is_map_string_v<T>, MapStringRep,
    std::conditional_t<MapExternalCodec<PineMapBare<T>>::enabled,
                       typename MapExternalCodec<PineMapBare<T>>::Rep,
                       std::conditional_t<is_map_inline_v<T>, PineMapBare<T>, char>>>;

// A map read cache keeps only fixed-size Store representations.  Only positive
// lookups are cached: retaining absent query strings would make the cache
// footprint depend on key length.  The cache never owns a decoded std::string
// or handle value, so its footprint does not follow the map population.
inline constexpr std::size_t kMapReadCacheSlots = 8;

template <typename KeyRep, typename ValueRep, std::size_t Slots = kMapReadCacheSlots>
struct MapReadCache {
    static_assert(Slots != 0, "a map read cache needs at least one slot");

    struct Entry {
        std::uint64_t hash = 0;
        std::uint32_t slot = 0; // Low bits; Storage keeps the upper slot bits.
        bool valid = false;
        KeyRep key{};
        ValueRep value{};
    };
    static_assert(std::is_trivially_copyable_v<Entry>,
                  "map read cache entries must remain fixed-size bytes");

    std::array<Entry, Slots> entries{};
    std::size_t next = 0;
    std::uint64_t epoch = 0;

    static constexpr std::size_t capacity = Slots;

    void clear() noexcept {
        for (auto& entry : entries) entry.valid = false;
        next = 0;
    }

    // Round-robin replacement makes the cache's memory and replacement rule
    // independent of the map population.  The representations are borrowed
    // from the live map slot; the map slot owns any external payload.
    void record(std::uint64_t hash, std::uint32_t slot, const KeyRep& key,
                const ValueRep& value) noexcept {
        Entry& entry = entries[next];
        next = (next + 1) % Slots;
        entry.valid = false;
        entry.hash = hash;
        entry.slot = slot;
        std::memcpy(&entry.key, &key, sizeof(KeyRep));
        std::memcpy(&entry.value, &value, sizeof(ValueRep));
        entry.valid = true;
    }
};

[[nodiscard]] inline MapStringRep map_string_encode(o1::Store& store, const std::string& text) {
    MapStringRep rep{};
    rep.length = text.size();
    if (text.size() <= kMapInlineBytes) {
        if (!text.empty()) std::memcpy(rep.inline_bytes, text.data(), text.size());
        return rep;
    }
    const std::uint64_t references = 1;
    const o1::Id id = store.create(sizeof references + text.size(), 8);
    if (store.save(id, 0, &references, sizeof references) != sizeof references ||
        store.save(id, sizeof references, text.data(), text.size()) != text.size()) {
        map_invariant_error<std::runtime_error>(kMapStoreTransferError);
    }
    rep.external = id;
    return rep;
}

[[nodiscard]] inline std::string map_string_decode(const o1::Store& store,
                                                   const MapStringRep& rep) {
    std::string text(static_cast<std::size_t>(rep.length), '\0');
    if (rep.length <= kMapInlineBytes) {
        if (rep.length != 0) std::memcpy(&text[0], rep.inline_bytes, text.size());
        return text;
    }
    if (store.load(rep.external, sizeof(std::uint64_t), &text[0], text.size()) != text.size()) {
        map_invariant_error<std::runtime_error>(kMapStoreTransferError);
    }
    return text;
}

[[nodiscard]] inline bool map_string_equals(const o1::Store& store, const MapStringRep& rep,
                                            const std::string& text) {
    if (rep.length != text.size()) return false;
    if (rep.length <= kMapInlineBytes) {
        return text.empty() || std::memcmp(rep.inline_bytes, text.data(), text.size()) == 0;
    }
    char chunk[512];
    std::uint64_t done = 0;
    while (done < rep.length) {
        const std::size_t want =
            static_cast<std::size_t>(std::min<std::uint64_t>(sizeof chunk, rep.length - done));
        if (store.load(rep.external, sizeof(std::uint64_t) + done, chunk, want) != want) {
            map_invariant_error<std::runtime_error>(kMapStoreTransferError);
        }
        if (std::memcmp(chunk, text.data() + done, want) != 0) return false;
        done += want;
    }
    return true;
}

template <typename T>
[[nodiscard]] MapRepOf<T> map_encode(o1::Store& store, const T& value) {
    if constexpr (is_map_string_v<T>) {
        return map_string_encode(store, value);
    } else if constexpr (MapExternalCodec<PineMapBare<T>>::enabled) {
        return MapExternalCodec<PineMapBare<T>>::encode(store, value);
    } else if constexpr (is_map_inline_v<T>) {
        (void)store;
        return value;
    } else {
        (void)store;
        (void)value;
        return MapRepOf<T>{};
    }
}

template <typename T>
[[nodiscard]] T map_decode(o1::Store& store, const MapRepOf<T>& rep,
                           const std::shared_ptr<MapStoreHolder>& owner = {}) {
    if constexpr (is_map_string_v<T>) {
        return map_string_decode(store, rep);
    } else if constexpr (MapExternalCodec<PineMapBare<T>>::enabled) {
        auto value = MapExternalCodec<PineMapBare<T>>::decode(store, rep);
        if constexpr (std::is_same_v<PineMapBare<T>, ScriptString>)
            value.keep_store_alive(owner);
        return value;
    } else {
        (void)store;
        return rep;
    }
}

template <typename T>
struct MapVisitor {
    template<class Emit>
    static void visit(const std::shared_ptr<MapStoreHolder>& holder,
                      const MapRepOf<T>& rep, Emit&& emit) {
        auto& store = *holder->store;
        if constexpr (is_map_string_v<T>) {
            visit_script_bytes(rep.length, [&](std::uint64_t offset, char* dst, std::size_t n) {
                if (rep.length <= kMapInlineBytes)
                    std::memcpy(dst, rep.inline_bytes + offset, n);
                else if (store.load(rep.external, sizeof(std::uint64_t) + offset, dst, n) != n)
                    map_invariant_error<std::runtime_error>(kMapStoreTransferError);
            }, emit);
        } else {
            const auto value = map_decode<T>(store, rep, holder);
            emit(value);
        }
    }
};

template <typename T>
void map_retain(o1::Store& store, const MapRepOf<T>& rep) {
    if constexpr (is_map_string_v<T>) {
        if (rep.length <= kMapInlineBytes) return;
        std::uint64_t references = 0;
        if (store.load(rep.external, 0, &references, sizeof references) != sizeof references ||
            references == UINT64_MAX)
            map_invariant_error<std::runtime_error>(kMapStoreTransferError);
        ++references;
        if (store.save(rep.external, 0, &references, sizeof references) != sizeof references)
            map_invariant_error<std::runtime_error>(kMapStoreTransferError);
    } else if constexpr (MapExternalCodec<PineMapBare<T>>::enabled) {
        MapExternalCodec<PineMapBare<T>>::retain(store, rep);
    }
}

template <typename T>
void map_release(o1::Store& store, const MapRepOf<T>& rep) {
    if constexpr (is_map_string_v<T>) {
        if (rep.length <= kMapInlineBytes) return;
        std::uint64_t references = 0;
        if (store.load(rep.external, 0, &references, sizeof references) != sizeof references ||
            references == 0)
            map_invariant_error<std::runtime_error>(kMapStoreTransferError);
        if (--references == 0) store.release(rep.external);
        else if (store.save(rep.external, 0, &references, sizeof references) != sizeof references)
            map_invariant_error<std::runtime_error>(kMapStoreTransferError);
    } else if constexpr (MapExternalCodec<PineMapBare<T>>::enabled) {
        MapExternalCodec<PineMapBare<T>>::release(store, rep);
    }
}

// The first bytes of a map's entry object.  Slot links are slot index + 1,
// 0 meaning none.
struct MapHeader {
    std::uint64_t count;
    std::uint64_t head;
    std::uint64_t tail;
    std::uint64_t high_water;  // slots ever handed out
    std::uint64_t free_head;
    std::uint64_t capacity;
    std::uint64_t max_pairs;   // zero: no admission limit
    std::uint32_t bucket_bits;
    std::uint32_t named;       // nonzero: max_pairs isn't the default, so a state hash names it
};
static_assert(sizeof(MapHeader) == 64, "map header is 64 bytes");

inline constexpr std::uint64_t kMapNoBucket = ~std::uint64_t{0};

// The first bytes of a slot.  `bucket` doubles as the live mark and as the
// back reference the hash index is validated against: a bucket entry counts only
// when it names a slot below the high-water mark whose `bucket` is that bucket,
// so an index object needs no zero fill and a clear needs no walk.
struct MapLinks {
    std::uint64_t hash;
    std::uint64_t prev;
    std::uint64_t next;
    std::uint64_t chain;
    std::uint64_t bucket;
};
static_assert(sizeof(MapLinks) == 40, "map slot links are 40 bytes");

// A store object that holds an enumeration or a snapshot, released with its
// last reference.  `count` is the number of elements (an enumeration) or of
// bytes (a snapshot).
struct MapImage {
    MapImage(std::shared_ptr<MapStoreHolder> owner, o1::Id object, std::uint64_t extent) noexcept
        : holder(std::move(owner)), id(object), count(extent) {}
    MapImage(const MapImage&) = delete;
    MapImage& operator=(const MapImage&) = delete;
    ~MapImage() {
        try {
            std::lock_guard<std::recursive_mutex> lock(holder->mutex);
            if (holder->store->alive(id)) {
                auto tx = holder->store->begin_cleanup();
                if (cleanup) cleanup(*holder->store, id, count);
                holder->store->release(id);
                tx->commit();
            }
        } catch (const o1::RollbackOnly&) {
            holder->store->note_cleanup_skipped(o1::CleanupSkip::rollback_only);
        } catch (...) {
            holder->store->note_cleanup_skipped(o1::CleanupSkip::failed);
        }
    }

    std::shared_ptr<MapStoreHolder> holder;
    o1::Id id;
    std::uint64_t count;
    void (*cleanup)(o1::Store&, o1::Id, std::uint64_t) = nullptr;
};

// The result of keys() and values(): the elements as they were when it was
// made, read one at a time from a store object.  Nothing of the map's payload is
// copied into the heap until an element is asked for, and later changes to the
// map do not reach it.
template <typename Elem>
class MapSequence {
    using Rep = MapRepOf<Elem>;

public:
    using value_type = Elem;
    using size_type = std::size_t;

    class const_iterator {
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = Elem;
        using difference_type = std::ptrdiff_t;
        using pointer = void;
        using reference = Elem;

        const_iterator() = default;

        Elem operator*() const { return sequence_->at(index_); }
        const_iterator& operator++() {
            ++index_;
            return *this;
        }
        const_iterator operator++(int) {
            const_iterator previous = *this;
            ++index_;
            return previous;
        }
        friend bool operator==(const const_iterator& lhs, const const_iterator& rhs) noexcept {
            return lhs.sequence_ == rhs.sequence_ && lhs.index_ == rhs.index_;
        }
        friend bool operator!=(const const_iterator& lhs, const const_iterator& rhs) noexcept {
            return !(lhs == rhs);
        }

    private:
        friend class MapSequence;
        const_iterator(const MapSequence* sequence, std::size_t index) noexcept
            : sequence_(sequence), index_(index) {}

        const MapSequence* sequence_ = nullptr;
        std::size_t index_ = 0;
    };

    MapSequence() = default;
    MapSequence(std::shared_ptr<MapImage> image, std::size_t count) noexcept
        : image_(std::move(image)), count_(count) {}

    [[nodiscard]] std::size_t size() const noexcept { return count_; }
    [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
    [[nodiscard]] const_iterator begin() const noexcept { return const_iterator(this, 0); }
    [[nodiscard]] const_iterator end() const noexcept { return const_iterator(this, count_); }

private:
    Rep read_rep(std::size_t index) const {
        Rep rep{};
        if (image_->holder->store->load(image_->id, index * sizeof(Rep), &rep, sizeof(Rep)) !=
            sizeof(Rep)) {
            map_invariant_error<std::runtime_error>(kMapStoreTransferError);
        }
        return rep;
    }
public:
    [[nodiscard]] Elem at(std::size_t index) const {
        if (index >= count_) map_invariant_error<std::runtime_error>(kMapSequenceRangeError);
        std::lock_guard<std::recursive_mutex> lock(image_->holder->mutex);
        return map_decode<Elem>(*image_->holder->store, read_rep(index), image_->holder);
    }
    // Borrow one element (or one chunk of a std::string) per callback.
    template<class Emit>
    void visit(Emit&& emit) const {
        if (empty()) return;
        std::lock_guard<std::recursive_mutex> lock(image_->holder->mutex);
        for (std::size_t i = 0; i < count_; ++i)
            MapVisitor<Elem>::visit(image_->holder, read_rep(i),
                                    [&](const auto& value) { emit(i, value); });
    }
    [[nodiscard]] Elem operator[](std::size_t index) const { return at(index); }
    [[nodiscard]] Elem front() const { return at(0); }
    [[nodiscard]] Elem back() const { return at(count_ - 1); }

    // For a consumer that needs the whole sequence in a contiguous container:
    // this is the one place the elements are materialized, on request.
    operator std::vector<Elem>() const {
        std::vector<Elem> result;
        result.reserve(count_);
        for (std::size_t index = 0; index != count_; ++index) result.push_back(at(index));
        return result;
    }

    template <typename Alloc>
    friend bool operator==(const MapSequence& lhs, const std::vector<Elem, Alloc>& rhs) {
        if (lhs.size() != rhs.size()) return false;
        for (std::size_t index = 0; index != rhs.size(); ++index) {
            if (!(lhs.at(index) == rhs[index])) return false;
        }
        return true;
    }
    friend bool operator==(const MapSequence& lhs, const MapSequence& rhs) {
        if (lhs.size() != rhs.size()) return false;
        for (std::size_t index = 0; index != lhs.size(); ++index)
            if (!(lhs.at(index) == rhs.at(index))) return false;
        return true;
    }
    friend bool operator!=(const MapSequence& lhs, const MapSequence& rhs) {
        return !(lhs == rhs);
    }
    template <typename Alloc>
    friend bool operator==(const std::vector<Elem, Alloc>& lhs, const MapSequence& rhs) {
        return rhs == lhs;
    }
    template <typename Alloc>
    friend bool operator!=(const MapSequence& lhs, const std::vector<Elem, Alloc>& rhs) {
        return !(lhs == rhs);
    }
    template <typename Alloc>
    friend bool operator!=(const std::vector<Elem, Alloc>& lhs, const MapSequence& rhs) {
        return !(rhs == lhs);
    }

private:
    std::shared_ptr<MapImage> image_;
    std::size_t count_ = 0;
};

} // namespace detail

template <typename T>
inline constexpr bool is_pine_map_snapshot_value_v =
    detail::is_pine_map_snapshot_value_v<T>;

// TradingView reports the change at the loop, when it takes the next pair.
// Keep the provider code separate from the words, as for MapCapacityError.
class MapIterationError : public coded<std::runtime_error> {
public:
    static constexpr const char* code = "RE10057";
    const std::int64_t bar_index;

    MapIterationError()
        : coded<std::runtime_error>(RunFailureCode::strategy_runtime_error, {},
              run_error_bar_prefix() +
              "Cannot modify a map while iterating over its key-value pairs with a `for...in` "
              "loop. Loop through a `copy()` of the map or its `keys()` array, or use a `for` "
              "or `while` loop instead."),
          bar_index(run_error_bar_index()) {}
};

// PineMap models a Pine map ID, not a value-owned C++ associative container.
// Copying the handle therefore aliases the same backing store.  Pine's
// map.copy() operation is represented by copy(), which allocates a distinct
// store and copies the entries into it.
//
// The pairs live in two objects of the shared script-state store: an entry
// arena grown in fixed slot steps, in which a doubly linked list holds the
// authoritative entry sequence (so overwrites never move an existing key and
// removals do not disturb the relative order of survivors), and a power-of-two
// hash table sized for at most 3/4 load at the reserved capacity. Rehash changes
// only bucket/chain links. Both roots keep stable Store ids; their extents,
// geometry and optional pair limit roll back with the entries. No population-
// sized heap scratch is used. A removed slot is the next one a put reuses.
template <typename Key, typename Value>
class PineMap {
    static_assert(detail::is_pine_map_key_v<Key>,
                  "PineMap key must be a Pine fundamental or enum type");

public:
    // Legacy spelling of the TV parity preset, NOT the default admission policy.
    static constexpr int max_pairs = 50'000;
    static constexpr std::uint64_t growth_step_pairs = 4096;
    static constexpr bool snapshot_supported =
        detail::is_pine_map_snapshot_value_v<Value>;

private:
    using StoreId = detail::o1::Id;
    using KeyPolicy = detail::MapKeyIdentityAndStorage<Key>;
    using KeyRep = detail::MapRepOf<Key>;
    using ValueRep = detail::MapRepOf<Value>;
    static_assert(std::is_trivially_copyable_v<KeyRep> &&
                      std::is_trivially_copyable_v<ValueRep>,
                  "map external representations must be copyable as Store bytes");
    using ReadCache = detail::MapReadCache<KeyRep, ValueRep>;

public:
    static constexpr std::size_t hot_read_cache_slots =
        detail::kMapReadCacheSlots;
    static constexpr std::size_t hot_read_cache_bytes = sizeof(ReadCache);

private:

    // Only the slot number goes in the read cache for these values.
    static constexpr bool kHeapValue =
        !detail::is_map_string_v<Value> && !detail::is_map_inline_v<Value> &&
        !detail::MapExternalCodec<detail::PineMapBare<Value>>::enabled;

    static constexpr std::uint64_t kHeaderBytes = sizeof(detail::MapHeader);
    static constexpr std::uint64_t kKeyOffset = sizeof(detail::MapLinks);
    static constexpr std::uint64_t kValueOffset = kKeyOffset + sizeof(KeyRep);
    static constexpr std::uint64_t kSlotBytes = (kValueOffset + sizeof(ValueRep) + 7) / 8 * 8;

    static constexpr const char* kNaIdError =
        "map operation on na ID";
    static constexpr const char* kInvalidSnapshotError =
        "map restore from invalid snapshot";

    // The roots a map's state hangs from.  Swapping them cannot fail, which is
    // what lets a replacement be built completely before it takes the place of
    // live state.
    struct EntryRoot {
        StoreId id = detail::o1::kNullId;
        void swap(EntryRoot& other) noexcept { std::swap(id, other.id); }
    };
    struct IndexRoot {
        StoreId id = detail::o1::kNullId;
        void swap(IndexRoot& other) noexcept { std::swap(id, other.id); }
    };

    static_assert(noexcept(std::declval<EntryRoot&>().swap(
                      std::declval<EntryRoot&>())),
                  "PineMap ordered storage must support no-throw swap");
    static_assert(noexcept(std::declval<IndexRoot&>().swap(
                      std::declval<IndexRoot&>())),
                  "PineMap index must support no-throw swap");

    struct Storage {
        std::shared_ptr<detail::MapStoreHolder> holder;
        EntryRoot entries;
        IndexRoot index;
        // Shared by aliases. The read cache's epoch tracks Store rollbacks,
        // not changes to this map's keys.
        std::uint64_t key_version = 0;
        ReadCache read_cache;
        // Keep 64-bit slot addressing without growing the fixed ReadCache layout.
        std::array<std::uint32_t, ReadCache::capacity> read_cache_slot_high{};
        std::optional<detail::ElementSlots<Value>> heap_values;

        Storage() = default;
        Storage(const Storage&) = delete;
        Storage& operator=(const Storage&) = delete;
        ~Storage() {
            if (!holder) return;
            try {
                std::lock_guard<std::recursive_mutex> lock(holder->mutex);
                // Return the cleanup slot before heap_values destroys nested maps.
                auto tx = holder->store->begin_cleanup();
                if (entries.id != detail::o1::kNullId && holder->store->alive(entries.id)) {
                    release_entries(*this, load_header(*this));
                    holder->store->release(entries.id);
                }
                if (index.id != detail::o1::kNullId && holder->store->alive(index.id))
                    holder->store->release(index.id);
                tx->commit();
            } catch (const detail::o1::RollbackOnly&) {
                holder->store->note_cleanup_skipped(detail::o1::CleanupSkip::rollback_only);
            } catch (...) {
                holder->store->note_cleanup_skipped(detail::o1::CleanupSkip::failed);
            }
        }

        detail::o1::Store& store() const { return *holder->store; }
    };

    using ValuesResult =
        std::conditional_t<kHeapValue, std::vector<Value>, detail::MapSequence<Value>>;

public:
    // Snapshot is deliberately opaque.  Besides a copy of the entries held in a
    // store object, it retains the original backing-store identity.  restore()
    // mutates that store in place before reattaching the receiving handle, which
    // both rolls back existing aliases and handles a map variable that was
    // rebound after the snapshot, including a variable rebound to Pine na.
    // restore() is an internal generated-checkpoint hook rather than a Pine map
    // method, so a valid snapshot may reattach a null receiver.
    //
    // The copy is made page by page inside the store: no heap copy of the
    // entries or of any payload exists at any time.  A string payload object is
    // immutable, so the copy shares it.  The snapshot is reusable: restoring
    // does not consume it.
    //
    // Value is copied according to its normal C++ copy semantics.  This is a
    // complete deep checkpoint for primitive Pine key/value instantiations.
    // A reference value (detail::MapReferenceValue) is copied as the ID it
    // holds: a restore puts back which object each key refers to, the owner of
    // the objects puts back their state, and keys that shared one object share
    // it again.  Collections, and object handles that do not declare themselves
    // references, require a recursive, alias-aware checkpoint supplied by the
    // code generator.
    class Snapshot {
        static_assert(snapshot_supported,
                      "PineMap::Snapshot supports primitive Pine values only; "
                      "UDT and collection handles require recursive codegen checkpointing");

        std::shared_ptr<Storage> identity_;
        std::shared_ptr<detail::MapImage> state_;

        Snapshot(std::shared_ptr<Storage> identity, std::shared_ptr<detail::MapImage> state)
            : identity_(std::move(identity)), state_(std::move(state)) {}

        friend class PineMap;

    public:
        Snapshot(const Snapshot&) = default;
        Snapshot& operator=(const Snapshot&) = default;
        Snapshot(Snapshot&&) = default;
        Snapshot& operator=(Snapshot&&) = default;
    };

    // The default value represents Pine na.  map.new<K,V>() is the operation
    // that allocates an actual map ID.
    PineMap() noexcept = default;

    PineMap(const PineMap&) noexcept = default;
    PineMap& operator=(const PineMap&) noexcept = default;

    // A Pine map is an ID.  Treat C++ moves like ordinary Pine assignment so
    // compiler-generated std::move paths cannot invalidate the source handle.
    PineMap(PineMap&& other) noexcept : storage_(other.storage_) {}

    PineMap& operator=(PineMap&& other) noexcept {
        if (this != &other) storage_ = other.storage_;
        return *this;
    }

    [[nodiscard]] static PineMap new_() {
        return new_(detail::list_limits().map.maximum(), detail::list_limits().map.named());
    }
    // Explicit per-map override; zero is unlimited. The default overload takes
    // the current run's creation policy once, never at each subsequent put.
    [[nodiscard]] static PineMap new_(std::uint64_t maximum) { return new_(maximum, maximum != 0); }
    [[nodiscard]] static PineMap new_(std::uint64_t maximum, bool named) {
        auto storage = std::make_shared<Storage>();
        storage->holder = detail::map_current_store();
        std::lock_guard<std::recursive_mutex> lock(storage->holder->mutex);
        if constexpr (kHeapValue) storage->heap_values.emplace(storage->holder->elements());
        auto tx = storage->store().scope();
        create_objects(*storage, maximum, named);
        tx.commit();
        return PineMap(std::move(storage));
    }

    [[nodiscard]] bool is_na() const noexcept { return !storage_; }

    // Returns the previous value, or the value type's Pine na sentinel when
    // the key is inserted for the first time.
    Value put(Key key, Value value) {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        storage.read_cache.clear();
        auto tx = storage.store().scope();
        bool inserted = false;
        Value previous = [&] {
            try {
                return put_locked(storage, key, std::move(value), nullptr, &inserted);
            } catch (...) {
                // Undo an owned transaction now. A joined scope marks the
                // outer transaction rollback-only; its owner rolls it back.
                tx.rollback();
                throw;
            }
        }();
        tx.commit();
        if (inserted) ++storage.key_version;
        return previous;
    }

    [[nodiscard]] Value get(const Key& key) const {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        const std::uint64_t hash = hash_key(key);
        if (Located seen; locate_near(storage, key, hash, seen)) {
            if (seen.slot == 0) return pineforge::na<Value>();
            if constexpr (kHeapValue) return storage.heap_values->get(seen.slot - 1);
            else return detail::map_decode<Value>(storage.store(), seen.value, storage.holder);
        }
        if (const auto* cached = find_cached(storage, key, hash))
            return read_cached_value(storage, *cached);
        const detail::MapHeader header = load_header(storage);
        const Located found = locate(storage, header, key, hash);
        if (found.slot == 0) return pineforge::na<Value>();
        const std::uint64_t slot = found.slot - 1;
        if constexpr (kHeapValue) {
            record_cache(storage, hash, slot, found.key, ValueRep{});
            return storage.heap_values->get(slot);
        } else {
            const ValueRep rep = load_value_rep(storage, slot);
            record_cache(storage, hash, slot, found.key, rep);
            return detail::map_decode<Value>(storage.store(), rep, storage.holder);
        }
    }

    // Callbacks borrow a value only for the call and must not mutate this
    // map. std::string is delivered as consecutive byte views.
    template<class Emit>
    bool visit_value(const Key& key, Emit&& emit) const {
        auto& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        const auto found = locate(storage, load_header(storage), key, hash_key(key));
        if (!found.slot) return false;
        visit_slot(storage, found.slot - 1, emit);
        return true;
    }

    template<class Emit>
    void visit_values(Emit&& emit) const {
        auto& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        std::uint64_t at = load_header(storage).head;
        for (std::size_t i = 0; at; ++i) {
            visit_slot(storage, at - 1, [&](const auto& value) { emit(i, value); });
            at = load_links(storage, at - 1).next;
        }
    }

    // Returns the removed value, or the value type's Pine na sentinel when no
    // such key exists.
    Value remove(const Key& key) {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        storage.read_cache.clear();
        auto tx = storage.store().scope();
        detail::MapHeader header = load_header(storage);
        const Located found = locate(storage, header, key, hash_key(key));
        if (found.slot == 0) { tx.commit(); return pineforge::na<Value>(); }

        const std::uint64_t slot = found.slot - 1;
        const detail::MapLinks links = load_links(storage, slot);
        Value previous = read_value(storage, slot);
        detail::map_release<Key>(storage.store(), load_key_rep(storage, slot));
        if constexpr (!kHeapValue)
            detail::map_release<Value>(storage.store(), load_value_rep(storage, slot));

        // Out of the hash chain.
        if (found.previous == 0) {
            save_bucket(storage, found.bucket, links.chain);
        } else {
            detail::MapLinks before = load_links(storage, found.previous - 1);
            before.chain = links.chain;
            save_links(storage, found.previous - 1, before);
        }
        // Out of the entry sequence.
        if (links.prev != 0) {
            detail::MapLinks before = load_links(storage, links.prev - 1);
            before.next = links.next;
            save_links(storage, links.prev - 1, before);
        } else {
            header.head = links.next;
        }
        if (links.next != 0) {
            detail::MapLinks after = load_links(storage, links.next - 1);
            after.prev = links.prev;
            save_links(storage, links.next - 1, after);
        } else {
            header.tail = links.prev;
        }
        // The slot is the next one a put reuses.
        detail::MapLinks dead{};
        dead.next = header.free_head;
        dead.bucket = detail::kMapNoBucket;
        save_links(storage, slot, dead);
        header.free_head = slot + 1;
        header.count -= 1;
        save_header(storage, header);
        if constexpr (kHeapValue) storage.heap_values->erase(slot);
        tx.commit();
        ++storage.key_version;
        return previous;
    }

    [[nodiscard]] bool contains(const Key& key) const {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        const std::uint64_t hash = hash_key(key);
        if (Located seen; locate_near(storage, key, hash, seen)) return seen.slot != 0;
        if (find_cached(storage, key, hash) != nullptr) return true;
        const detail::MapHeader header = load_header(storage);
        const Located found = locate<true>(storage, header, key, hash);
        if (found.slot == 0) return false;
        record_cache(storage, hash, found.slot - 1, found.key, found.value);
        return true;
    }

    // The pair count as a Pine signed 64-bit integer.
    [[nodiscard]] std::int64_t size() const {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        const detail::MapHeader header = load_header(storage);
        if (header.count > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            detail::map_invariant_error<std::overflow_error>(
                "map.size: result exceeds int64 range");
        }
        return static_cast<std::int64_t>(header.count);
    }

    [[nodiscard]] std::uint64_t key_version() const {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        return storage.key_version;
    }

    void check_key_version(std::uint64_t expected) const {
        if (key_version() != expected) throw MapIterationError();
    }

    // Generated state hashes provide their type-specific canonical scalar,
    // UDT and alias-aware handle folds. Enumerate logical insertion order
    // directly, without a keys()/values() image or whole-payload vector.
    // Visitors must not mutate this map.
    template <class Sink, class HashKey, class HashValue>
    void hash_into(Sink& sink, HashKey hash_key_value, HashValue hash_value) const {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        const auto header = load_header(storage);
        sink.u(header.count);
        for (std::uint64_t at = header.head; at != 0;) {
            {
                detail::ScriptCacheCharge pin;
                hash_key_value(sink, read_key(storage, at - 1, pin));
            }
            {
                detail::ScriptCacheCharge pin;
                hash_value(sink, read_value(storage, at - 1, &pin));
            }
            at = load_links(storage, at - 1).next;
        }
        // Keep the default map's canonical fold byte-identical. An explicit
        // policy changes future admission and therefore participates in state.
        if (header.named != 0) {
            sink.u(UINT64_C(0x6d61702d6c696d31));
            sink.u(header.max_pairs);
        }
    }

    void clear() {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        storage.read_cache.clear();
        auto tx = storage.store().scope();
        // Release payload ownership before resetting the arena. Its scalar
        // geometry and hash domain remain prepared for reuse.
        auto header = load_header(storage);
        const bool had_keys = header.count != 0;
        release_entries(storage, header);
        header.count = header.head = header.tail = header.high_water = header.free_head = 0;
        save_header(storage, header);
        if constexpr (kHeapValue) storage.heap_values->clear();
        tx.commit();
        if (had_keys) ++storage.key_version;
    }

    // Existing target keys retain their positions.  New keys are appended in
    // source insertion order.  Iterating a map into itself is a no-op.
    void put_all(const PineMap& source) {
        Storage& target = require_storage();
        Storage& from = source.require_storage();
        if (storage_ == source.storage_) return;

        std::unique_lock<std::recursive_mutex> target_lock(target.holder->mutex, std::defer_lock);
        std::unique_lock<std::recursive_mutex> source_lock(from.holder->mutex, std::defer_lock);
        if (target.holder == from.holder) {
            target_lock.lock();
        } else {
            std::lock(target_lock, source_lock);
        }

        target.read_cache.clear();
        const detail::MapHeader source_header = load_header(from);
        const detail::MapHeader target_header = load_header(target);
        std::uint64_t new_keys = 0;
        for (std::uint64_t at = source_header.head; at != 0;) {
            detail::ScriptCacheCharge key_pin;
            const Key key = read_key(from, at - 1, key_pin);
            if (locate(target, target_header, key, hash_key(key)).slot == 0) {
                ++new_keys;
                if (target_header.max_pairs != 0 &&
                    new_keys > target_header.max_pairs - target_header.count) {
                    // Refuse at the FIRST inadmissible distinct key, before
                    // overwrites or payload ownership have changed.
                    detail::map_capacity_error(target_header.max_pairs,
                                               target_header.max_pairs + 1);
                }
            }
            at = load_links(from, at - 1).next;
        }

        auto tx = target.store().scope();
        for (std::uint64_t at = source_header.head; at != 0;) {
            detail::ScriptCacheCharge key_pin, value_pin, previous_pin;
            const Key key = read_key(from, at - 1, key_pin);
            (void)put_locked(target, key, read_value(from, at - 1, &value_pin), &previous_pin);
            at = load_links(from, at - 1).next;
        }
        tx.commit();
        target.key_version += new_keys;
    }

    // The keys in insertion order, as of now.  A virtual sequence over a store
    // object: no heap vector of the keys exists unless the caller converts it.
    [[nodiscard]] detail::MapSequence<Key> keys() const {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        auto tx = storage.store().scope();
        const detail::MapHeader header = load_header(storage);
        auto image = make_image(storage, static_cast<std::uint64_t>(header.count) * sizeof(KeyRep));
        fill_image<Key>(storage, header, image->id, [&storage](std::uint64_t slot) {
            return load_key_rep(storage, slot);
        });
        image->cleanup = &release_sequence<Key>;
        tx.commit();
        return detail::MapSequence<Key>(std::move(image), header.count);
    }

    // The values in insertion order, as of now.  Strings and trivially copyable
    // values come back as a virtual sequence over a store object, which shares
    // the immutable string payloads rather than copying them.  A handle value is
    // a few words, so its sequence is the plain vector of those handles.
    [[nodiscard]] ValuesResult values() const {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        const detail::MapHeader header = load_header(storage);
        if constexpr (kHeapValue) {
            auto pin = storage.holder->elements().pin();
            std::vector<Value> result;
            result.reserve(header.count);
            for (std::uint64_t at = header.head; at != 0;) {
                storage.heap_values->visit(at - 1, [&](const Value& value) {
                    result.push_back(value);
                });
                at = load_links(storage, at - 1).next;
            }
            pin.account(result);
            return result;
        } else {
            auto tx = storage.store().scope();
            auto image = make_image(storage,
                                    static_cast<std::uint64_t>(header.count) * sizeof(ValueRep));
            fill_image<Value>(storage, header, image->id, [&storage](std::uint64_t slot) {
                return load_value_rep(storage, slot);
            });
            image->cleanup = &release_sequence<Value>;
            tx.commit();
            return detail::MapSequence<Value>(std::move(image), header.count);
        }
    }

    [[nodiscard]] PineMap copy() const {
        // The outer map ID is independent.  Values use their regular copy
        // semantics: primitive values are independent, while a handle-valued
        // entry continues to alias that nested handle (Pine's shallow object
        // copy behavior).  Recursive checkpoint cloning belongs to generated
        // UDT/collection state, not map.copy().  The arena is copied inside the
        // store; a string payload is immutable, so both maps share it.
        Storage& source = require_storage();
        auto storage = std::make_shared<Storage>();
        storage->holder = source.holder;
        std::lock_guard<std::recursive_mutex> lock(source.holder->mutex);
        auto tx = source.store().scope();
        const detail::MapHeader header = load_header(source);
        create_objects(*storage, header.max_pairs, header.named != 0);
        resize_exact(*storage, storage->entries.id, arena_bytes(header.capacity));
        copy_range(source.store(), source.entries.id, storage->entries.id,
                   kHeaderBytes + static_cast<std::uint64_t>(header.high_water) * kSlotBytes);
        rebuild_index(*storage, header);
        retain_entries(*storage, header);
        if constexpr (kHeapValue) storage->heap_values.emplace(*source.heap_values);
        tx.commit();
        return PineMap(std::move(storage));
    }

    template <typename T = Value,
              std::enable_if_t<
                  detail::is_pine_map_snapshot_value_v<T> &&
                  std::is_same_v<T, Value>, int> = 0>
    [[nodiscard]] Snapshot snapshot() const {
        Storage& storage = require_storage();
        std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
        auto tx = storage.store().scope();
        const detail::MapHeader header = load_header(storage);
        const std::uint64_t bytes =
            kHeaderBytes + static_cast<std::uint64_t>(header.high_water) * kSlotBytes;
        auto image = make_image(storage, bytes);
        copy_range(storage.store(), storage.entries.id, image->id, bytes);
        image_entry_refs(storage.store(), image->id, true);
        image->cleanup = &release_snapshot;
        tx.commit();
        return Snapshot(storage_, std::move(image));
    }

    template <typename T = Value,
              std::enable_if_t<
                  detail::is_pine_map_snapshot_value_v<T> &&
                  std::is_same_v<T, Value>, int> = 0>
    void restore(const Snapshot& snapshot) {
        if (!snapshot.identity_ || !snapshot.state_) {
            detail::map_invariant_error<std::runtime_error>(kInvalidSnapshotError);
        }
        {
            // The snapshot's copy is laid back over the original identity's
            // arena and its hash chains re-linked, so every alias of that
            // identity sees the restored contents.  The snapshot is untouched
            // and can be restored again.
            Storage& storage = *snapshot.identity_;
            std::lock_guard<std::recursive_mutex> lock(storage.holder->mutex);
            storage.read_cache.clear();
            auto tx = storage.store().scope();
            detail::MapHeader header{};
            read_exact(storage.store(), snapshot.state_->id, 0, &header, sizeof header);
            release_entries(storage, load_header(storage));
            resize_exact(storage, storage.entries.id, arena_bytes(header.capacity));
            copy_range(storage.store(), snapshot.state_->id, storage.entries.id,
                       snapshot.state_->count);
            retain_entries(storage, header);
            rebuild_index(storage, header);
            tx.commit();
        }
        storage_ = snapshot.identity_;
    }

private:
    // Where a key sits in its hash chain: the slot (index + 1, 0 if absent), the
    // slot before it in the chain, the chain's first slot and the bucket.
    struct Located {
        std::uint64_t slot = 0;
        std::uint64_t previous = 0;
        std::uint64_t head = 0;
        std::uint64_t bucket = 0;
        KeyRep key{};
        ValueRep value{}; // Filled with the value by locate<true> for contains().
    };

    [[nodiscard]] Storage& require_storage() const {
        if (!storage_) detail::map_na_error(kNaIdError);
        return *storage_;
    }

    explicit PineMap(std::shared_ptr<Storage> storage)
        : storage_(std::move(storage)) {}

    static void create_objects(Storage& storage, std::uint64_t maximum, bool named) {
        detail::o1::Store& store = storage.store();
        storage.entries.id = store.create(kHeaderBytes, 8);
        storage.index.id = store.create(sizeof(std::uint64_t), 8);
        detail::MapHeader header{};
        header.max_pairs = maximum; header.named = named;
        if (maximum != 0 || named) save_header(storage, header);
        // Zero capacity and one implicit-zero bucket until the first put.
    }

    static std::uint64_t arena_bytes(std::uint64_t capacity) {
        if (capacity > (std::numeric_limits<std::uint64_t>::max() - kHeaderBytes) / kSlotBytes)
            throw coded<std::bad_alloc>(RunFailureCode::out_of_memory, {}, std::bad_alloc{});
        return kHeaderBytes + capacity * kSlotBytes;
    }

    static void resize_exact(Storage& storage, StoreId id, std::uint64_t bytes) {
        if (!storage.store().resize(id, bytes))
            detail::map_invariant_error<std::runtime_error>(detail::kMapStoreTransferError);
    }

    static std::uint32_t bucket_bits_for(std::uint64_t capacity) {
        std::uint32_t bits = 0;
        std::uint64_t buckets = 1;
        while (capacity > buckets / 2 + buckets / 4) {
            // Check address arithmetic, not an admission policy.
            if (buckets > std::numeric_limits<std::uint64_t>::max() /
                              (2 * sizeof(std::uint64_t)))
                throw coded<std::bad_alloc>(RunFailureCode::out_of_memory, {}, std::bad_alloc{});
            buckets *= 2;
            ++bits;
        }
        return bits;
    }

    static void grow(Storage& storage, detail::MapHeader& header) {
        const auto addressable =
            (std::numeric_limits<std::uint64_t>::max() - kHeaderBytes) / kSlotBytes;
        if (header.capacity >= addressable)
            throw coded<std::bad_alloc>(RunFailureCode::out_of_memory, {}, std::bad_alloc{});
        std::uint64_t step = std::min(growth_step_pairs, addressable - header.capacity);
        if (header.max_pairs != 0)
            step = std::min(step, header.max_pairs - header.capacity);
        header.capacity += step;
        resize_exact(storage, storage.entries.id, arena_bytes(header.capacity));
        const auto bits = bucket_bits_for(header.capacity);
        if (bits != header.bucket_bits) {
            header.bucket_bits = bits;
            rebuild_index(storage, header);
        }
        // Payload codecs may read this map while encoding the new pair. Publish
        // consistent geometry before entering a codec, with count unchanged.
        save_header(storage, header);
    }

    static void read_exact(const detail::o1::Store& store, StoreId id, std::uint64_t offset,
                           void* destination, std::size_t bytes) {
        if (store.load(id, offset, destination, bytes) != bytes) {
            detail::map_invariant_error<std::runtime_error>(detail::kMapStoreTransferError);
        }
    }

    static void write_exact(detail::o1::Store& store, StoreId id, std::uint64_t offset,
                            const void* source, std::size_t bytes) {
        if (store.save(id, offset, source, bytes) != bytes) {
            detail::map_invariant_error<std::runtime_error>(detail::kMapStoreTransferError);
        }
    }

    // Copies a prefix of one store object into another through one stack
    // buffer.
    static void copy_range(detail::o1::Store& store, StoreId from, StoreId to,
                           std::uint64_t bytes) {
        unsigned char buffer[4096];
        std::uint64_t done = 0;
        while (done < bytes) {
            const std::size_t chunk =
                static_cast<std::size_t>(std::min<std::uint64_t>(sizeof buffer, bytes - done));
            read_exact(store, from, done, buffer, chunk);
            write_exact(store, to, done, buffer, chunk);
            done += chunk;
        }
    }

    static detail::MapHeader load_header(Storage& storage) {
        detail::MapHeader header{};
        read_exact(storage.store(), storage.entries.id, 0, &header, sizeof header);
        return header;
    }

    static void save_header(Storage& storage, const detail::MapHeader& header) {
        write_exact(storage.store(), storage.entries.id, 0, &header, sizeof header);
    }

    static std::uint64_t slot_offset(std::uint64_t slot) {
        return kHeaderBytes + static_cast<std::uint64_t>(slot) * kSlotBytes;
    }

    static detail::MapLinks load_links(Storage& storage, std::uint64_t slot) {
        detail::MapLinks links{};
        read_exact(storage.store(), storage.entries.id, slot_offset(slot), &links, sizeof links);
        return links;
    }

    static void save_links(Storage& storage, std::uint64_t slot, const detail::MapLinks& links) {
        write_exact(storage.store(), storage.entries.id, slot_offset(slot), &links, sizeof links);
    }

    static KeyRep load_key_rep(Storage& storage, std::uint64_t slot) {
        KeyRep rep{};
        read_exact(storage.store(), storage.entries.id, slot_offset(slot) + kKeyOffset, &rep,
                   sizeof rep);
        return rep;
    }

    static ValueRep load_value_rep(Storage& storage, std::uint64_t slot) {
        ValueRep rep{};
        read_exact(storage.store(), storage.entries.id, slot_offset(slot) + kValueOffset, &rep,
                   sizeof rep);
        return rep;
    }

    static void save_value_rep(Storage& storage, std::uint64_t slot, const ValueRep& rep) {
        write_exact(storage.store(), storage.entries.id, slot_offset(slot) + kValueOffset, &rep,
                    sizeof rep);
    }

    // A whole slot in one store write.
    static void save_slot(Storage& storage, std::uint64_t slot, const detail::MapLinks& links,
                          const KeyRep& key, const ValueRep& value) {
        unsigned char raw[kSlotBytes] = {};
        std::memcpy(raw, &links, sizeof links);
        std::memcpy(raw + kKeyOffset, &key, sizeof key);
        std::memcpy(raw + kValueOffset, &value, sizeof value);
        write_exact(storage.store(), storage.entries.id, slot_offset(slot), raw, sizeof raw);
    }

    static std::uint64_t load_bucket(Storage& storage, std::uint64_t bucket) {
        std::uint64_t head = 0;
        read_exact(storage.store(), storage.index.id,
                   static_cast<std::uint64_t>(bucket) * sizeof head, &head, sizeof head);
        return head;
    }

    static void save_bucket(Storage& storage, std::uint64_t bucket, std::uint64_t head) {
        write_exact(storage.store(), storage.index.id,
                    static_cast<std::uint64_t>(bucket) * sizeof head, &head, sizeof head);
    }

    static std::uint64_t hash_key(const Key& key) {
        return static_cast<std::uint64_t>(
            std::hash<typename KeyPolicy::Identity>{}(KeyPolicy::identity(key)));
    }

    static std::uint64_t bucket_of(std::uint64_t hash, std::uint32_t bits) noexcept {
        return bits == 0 ? 0 : (hash * UINT64_C(0x9e3779b97f4a7c15)) >> (64 - bits);
    }

    static bool key_matches(detail::o1::Store& store, const KeyRep& rep, const Key& key) {
        if constexpr (detail::is_map_string_v<Key>) {
            return detail::map_string_equals(store, rep, key);
        } else if constexpr (detail::MapExternalCodec<detail::PineMapBare<Key>>::enabled) {
            return detail::map_decode<Key>(store, rep) == key;
        } else {
            (void)store;
            return KeyPolicy::identity(rep) == KeyPolicy::identity(key);
        }
    }

    static const typename ReadCache::Entry* find_cached(Storage& storage, const Key& key,
                                                         std::uint64_t hash) {
        // An outer Store rollback rewrites slots without calling a map mutator.
        // Check before touching borrowed external key/value representations.
        if (storage.read_cache.epoch != storage.store().rollback_epoch()) {
            storage.read_cache.clear();
            return nullptr;
        }
        // A hash is only a prefilter.  The complete stored representation is
        // compared before a cache hit is accepted, including all string bytes.
        for (const auto& entry : storage.read_cache.entries) {
            if (entry.valid && entry.hash == hash &&
                key_matches(storage.store(), entry.key, key))
                return &entry;
        }
        return nullptr;
    }

    static Value read_cached_value(Storage& storage, const typename ReadCache::Entry& entry) {
        if constexpr (kHeapValue) {
            const auto cache_index = &entry - storage.read_cache.entries.data();
            const std::uint64_t slot =
                (std::uint64_t{storage.read_cache_slot_high[cache_index]} << 32) | entry.slot;
            return storage.heap_values->get(slot);
        } else {
            return detail::map_decode<Value>(storage.store(), entry.value, storage.holder);
        }
    }

    static void record_cache(Storage& storage, std::uint64_t hash, std::uint64_t slot,
                             const KeyRep& key, const ValueRep& value) {
        storage.read_cache.epoch = storage.store().rollback_epoch();
        storage.read_cache_slot_high[storage.read_cache.next] =
            static_cast<std::uint32_t>(slot >> 32);
        storage.read_cache.record(hash, static_cast<std::uint32_t>(slot), key, value);
    }

    static Key read_key(Storage& storage, std::uint64_t slot, detail::ScriptCacheCharge& pin) {
        const auto rep = load_key_rep(storage, slot);
        if constexpr (detail::is_map_string_v<Key>)
            pin.pin(detail::script_cache_slot(), rep.length);
        return detail::map_decode<Key>(storage.store(), rep, storage.holder);
    }

    static Value read_value(Storage& storage, std::uint64_t slot,
                            detail::ScriptCacheCharge* pin = nullptr) {
        if constexpr (kHeapValue) {
            return storage.heap_values->get(slot);
        } else {
            const auto rep = load_value_rep(storage, slot);
            if constexpr (detail::is_map_string_v<Value>) {
                if (pin) pin->pin(detail::script_cache_slot(), rep.length);
            }
            return detail::map_decode<Value>(storage.store(), rep, storage.holder);
        }
    }

    template<class Emit>
    static void visit_slot(Storage& storage, std::uint64_t slot, Emit&& emit) {
        if constexpr (kHeapValue)
            storage.heap_values->visit(slot, std::forward<Emit>(emit));
        else
            detail::MapVisitor<Value>::visit(storage.holder, load_value_rep(storage, slot), emit);
    }

    static void set_heap_value(Storage& storage, std::uint64_t slot, Value&& value) {
        if (slot >= storage.heap_values->size()) storage.heap_values->resize(slot + 1);
        storage.heap_values->set(slot, value);
    }

    // Walks the key's bucket.  A bucket entry counts only if it names a slot
    // below the high-water mark that is itself in that bucket.
    template <bool WithValue = false>
    static Located locate(Storage& storage, const detail::MapHeader& header, const Key& key,
                          std::uint64_t hash) {
        Located found;
        found.bucket = bucket_of(hash, header.bucket_bits);
        std::uint64_t at = load_bucket(storage, found.bucket);
        std::uint64_t before = 0;
        bool first = true;
        while (at != 0 && at <= header.high_water) {
            const detail::MapLinks links = load_links(storage, at - 1);
            if (links.bucket != found.bucket) break;
            if (first) {
                found.head = at;
                first = false;
            }
            if (links.hash == hash) {
                if constexpr (WithValue && !kHeapValue) {
                    // contains() needs the value only for cache fill. Fetch
                    // the adjacent reps in the existing key read, adding no
                    // Store calls to its uncached lookup.
                    unsigned char raw[sizeof(KeyRep) + sizeof(ValueRep)];
                    read_exact(storage.store(), storage.entries.id,
                               slot_offset(at - 1) + kKeyOffset, raw, sizeof raw);
                    std::memcpy(&found.key, raw, sizeof(KeyRep));
                    std::memcpy(&found.value, raw + sizeof(KeyRep), sizeof(ValueRep));
                } else {
                    found.key = load_key_rep(storage, at - 1);
                }
                if (key_matches(storage.store(), found.key, key)) {
                    found.slot = at;
                    found.previous = before;
                    return found;
                }
            }
            before = at;
            at = links.chain;
        }
        return found;
    }

    // Finds a key with its value while all that it has to read lies near. This is
    // no slower than a look into the read cache, so that one isn't used. False:
    // something doesn't lie near, and nothing is known.
    static bool locate_near(Storage& storage, const Key& key, std::uint64_t hash,
                            Located& found) {
        auto& store = storage.store();
        detail::MapHeader header;
        if (!store.read_near(storage.entries.id, 0, &header, sizeof header)) return false;
        const std::uint64_t bucket = bucket_of(hash, header.bucket_bits);
        std::uint64_t at = 0;
        if (!store.read_near(storage.index.id, bucket * sizeof at, &at, sizeof at)) return false;
        while (at != 0 && at <= header.high_water) {
            unsigned char raw[kSlotBytes];
            if (!store.read_near(storage.entries.id, slot_offset(at - 1), raw, sizeof raw))
                return false;
            detail::MapLinks links;
            std::memcpy(&links, raw, sizeof links);
            if (links.bucket != bucket) break;
            if (links.hash == hash) {
                std::memcpy(&found.key, raw + kKeyOffset, sizeof(KeyRep));
                std::memcpy(&found.value, raw + kValueOffset, sizeof(ValueRep));
                if (key_matches(store, found.key, key)) {
                    found.slot = at;
                    break;
                }
            }
            at = links.chain;
        }
        return true;
    }

    static Value put_locked(Storage& storage, const Key& key, Value value,
                            detail::ScriptCacheCharge* previous_pin,
                            bool* inserted = nullptr) {
        detail::MapHeader before = load_header(storage);
        const std::uint64_t hash = hash_key(key);
        Located found = locate(storage, before, key, hash);
        if (found.slot != 0) {
            const std::uint64_t slot = found.slot - 1;
            Value previous = read_value(storage, slot, previous_pin);
            if constexpr (kHeapValue) {
                set_heap_value(storage, slot, std::move(value));
            } else {
                const ValueRep old = load_value_rep(storage, slot);
                save_value_rep(storage, slot,
                               detail::map_encode<Value>(storage.store(), value));
                detail::map_release<Value>(storage.store(), old);
            }
            return previous;
        }

        if (before.max_pairs != 0 && before.count >= before.max_pairs) {
            detail::map_capacity_error(before.max_pairs, before.count + 1);
        }
        if (before.free_head == 0 && before.high_water == before.capacity) {
            grow(storage, before);
            found = locate(storage, before, key, hash);
        }

        // Encode payloads inside the caller's transaction before linking the
        // new slot. An allocation or I/O error rolls these objects back too.
        const KeyRep key_rep = detail::map_encode<Key>(storage.store(), KeyPolicy::stored(key));
        const ValueRep value_rep = detail::map_encode<Value>(storage.store(), value);
        detail::MapHeader after = before;
        std::uint64_t slot = 0;
        if (before.free_head != 0) {
            slot = before.free_head - 1;
            after.free_head = load_links(storage, slot).next;
        } else {
            slot = before.high_water;
            after.high_water = before.high_water + 1;
        }
        if constexpr (kHeapValue) set_heap_value(storage, slot, std::move(value));

        detail::MapLinks links{};
        links.hash = hash;
        links.prev = before.tail;
        links.next = 0;
        links.chain = found.head;
        links.bucket = found.bucket;
        after.count = before.count + 1;
        after.tail = slot + 1;
        if (before.tail == 0) after.head = slot + 1;
        save_slot(storage, slot, links, key_rep, value_rep);
        if (before.tail != 0) {
            const std::uint64_t next = slot + 1;
            write_exact(storage.store(), storage.entries.id,
                        slot_offset(before.tail - 1) + offsetof(detail::MapLinks, next), &next,
                        sizeof next);
        }
        save_bucket(storage, found.bucket, slot + 1);
        save_header(storage, after);
        if (inserted) *inserted = true;
        return pineforge::na<Value>();
    }

    static void release_entries(Storage& storage, const detail::MapHeader& header) {
        for (std::uint64_t at = header.head; at != 0;) {
            detail::map_release<Key>(storage.store(), load_key_rep(storage, at - 1));
            if constexpr (!kHeapValue)
                detail::map_release<Value>(storage.store(), load_value_rep(storage, at - 1));
            at = load_links(storage, at - 1).next;
        }
    }

    static void retain_entries(Storage& storage, const detail::MapHeader& header) {
        for (std::uint64_t at = header.head; at != 0;) {
            detail::map_retain<Key>(storage.store(), load_key_rep(storage, at - 1));
            if constexpr (!kHeapValue)
                detail::map_retain<Value>(storage.store(), load_value_rep(storage, at - 1));
            at = load_links(storage, at - 1).next;
        }
    }

    static void image_entry_refs(detail::o1::Store& store, StoreId image, bool retain) {
        detail::MapHeader header{};
        read_exact(store, image, 0, &header, sizeof header);
        for (std::uint64_t at = header.head; at != 0;) {
            const auto offset = slot_offset(at - 1);
            detail::MapLinks links{};
            KeyRep key{};
            ValueRep value{};
            read_exact(store, image, offset, &links, sizeof links);
            read_exact(store, image, offset + kKeyOffset, &key, sizeof key);
            read_exact(store, image, offset + kValueOffset, &value, sizeof value);
            if (retain) {
                detail::map_retain<Key>(store, key);
                if constexpr (!kHeapValue) detail::map_retain<Value>(store, value);
            } else {
                detail::map_release<Key>(store, key);
                if constexpr (!kHeapValue) detail::map_release<Value>(store, value);
            }
            at = links.next;
        }
    }

    static void release_snapshot(detail::o1::Store& store, StoreId image, std::uint64_t) {
        image_entry_refs(store, image, false);
    }

    template <typename Elem>
    static void release_sequence(detail::o1::Store& store, StoreId image, std::uint64_t bytes) {
        using Rep = detail::MapRepOf<Elem>;
        for (std::uint64_t offset = 0; offset < bytes; offset += sizeof(Rep)) {
            Rep rep{};
            read_exact(store, image, offset, &rep, sizeof rep);
            detail::map_release<Elem>(store, rep);
        }
    }

    // A fresh zero table under the SAME id. Store rollback restores both its
    // old extent and its old bytes. Walking insertion order changes only the
    // bucket/chain fields; no key/value is decoded or retained/released.
    static void rebuild_index(Storage& storage, const detail::MapHeader& header) {
        resize_exact(storage, storage.index.id, 0);
        resize_exact(storage, storage.index.id,
                     (std::uint64_t{1} << header.bucket_bits) * sizeof(std::uint64_t));
        for (std::uint64_t at = header.head; at != 0;) {
            auto links = load_links(storage, at - 1);
            links.bucket = bucket_of(links.hash, header.bucket_bits);
            links.chain = load_bucket(storage, links.bucket);
            save_links(storage, at - 1, links);
            save_bucket(storage, links.bucket, at);
            at = links.next;
        }
    }

    static std::shared_ptr<detail::MapImage> make_image(Storage& storage, std::uint64_t bytes) {
        const StoreId id = storage.store().create(bytes == 0 ? 1 : bytes, 8);
        return std::make_shared<detail::MapImage>(storage.holder, id, bytes);
    }

    // Writes one rep per entry, in insertion order, through one stack buffer.
    template <typename Elem, typename Fetch>
    static void fill_image(Storage& storage, const detail::MapHeader& header, StoreId image,
                           Fetch fetch) {
        using Rep = detail::MapRepOf<Elem>;
        constexpr std::size_t kPerChunk = std::max<std::size_t>(1, 4096 / sizeof(Rep));
        Rep chunk[kPerChunk] = {};
        std::size_t filled = 0;
        std::uint64_t written = 0;
        for (std::uint64_t at = header.head; at != 0;) {
            const Rep rep = fetch(at - 1);
            detail::map_retain<Elem>(storage.store(), rep);
            chunk[filled++] = rep;
            at = load_links(storage, at - 1).next;
            if (filled == kPerChunk) {
                write_exact(storage.store(), image, written * sizeof(Rep), chunk,
                            filled * sizeof(Rep));
                written += filled;
                filled = 0;
            }
        }
        if (filled != 0) {
            write_exact(storage.store(), image, written * sizeof(Rep), chunk, filled * sizeof(Rep));
        }
    }

    std::shared_ptr<Storage> storage_;
};

template <typename Key, typename Value>
inline bool is_na(const PineMap<Key, Value>& map) noexcept {
    return map.is_na();
}

} // namespace pineforge
