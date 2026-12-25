#pragma once

#include <pineforge/detail/element_store.hpp>
#include <pineforge/detail/scratch_backing.hpp>
#include <memory>
#include <mutex>
#include <optional>

namespace pineforge::detail {

inline constexpr std::size_t script_store_minimum = 2 * 4096 + o1::kStoreReadCacheBytes;

// When nobody set a limit, all that a run keeps alive may take so many bytes of
// memory together: its orders, its lots, and what the script keeps in its store.
// What of the store doesn't fit into the rest goes to the scratch file.
inline constexpr std::uint64_t script_live_default = std::uint64_t{256} << 20;

// Compatibility owner for map.new() without an explicit run Store scope.
// Uses the existing scratch-file medium selection, with no logical byte cap.
// Run owners should instead bind their one shared o1::Store with MapStoreScope.
std::unique_ptr<ScratchBacking> make_script_scratch_backing();

// The graph borrows the same Store as entries and array cells. One mandatory
// pin mirrors its absolute total, including any opaque owners and row pins.
struct ScriptElements {
    std::shared_ptr<ScriptCacheBudget> budget;
    ScriptCacheCharge charge;
    o1::UdtGraph graph;
    ElementStore elements;

    ScriptElements(o1::Store& store, std::shared_ptr<ScriptCacheBudget> owner)
        : budget(std::move(owner)), graph(store), elements(graph) {
        elements.publish_to(this, [](void* context, std::uint64_t total) noexcept {
            auto& run = *static_cast<ScriptElements*>(context);
            run.charge.pin(run.budget, static_cast<std::size_t>(
                std::min<std::uint64_t>(total, std::numeric_limits<std::size_t>::max())));
        });
    }
    ~ScriptElements() { elements.publish_to(nullptr, nullptr); }
};

// One store plus its backing.  Maps created while a holder is current share it;
// the store is not thread-safe, so every map operation holds the mutex.
struct MapStoreHolder {
    MapStoreHolder() : MapStoreHolder(make_script_scratch_backing(), in_memory()) {}
    explicit MapStoreHolder(CacheCapacity allowance)
        : store(nullptr), run_shape(ElementStore::shape(allowance)), budget(script_cache_slot()) {}
    explicit MapStoreHolder(std::unique_ptr<ScratchBacking> supplied,
                            const o1::Shape& shape = {})
        : backing(std::move(supplied)),
          owned_store(o1::Store::open(shape, *backing)),
          store(owned_store.get()) {}
    explicit MapStoreHolder(o1::Store& borrowed) noexcept : store(&borrowed) {}
    MapStoreHolder(const MapStoreHolder&) = delete;
    MapStoreHolder& operator=(const MapStoreHolder&) = delete;

    static o1::Shape in_memory(o1::Shape shape = {}) noexcept {
        shape.plain_bytes = script_live_default;
        return shape;
    }

    std::unique_ptr<ScratchBacking> backing; // declared first: destroyed last
    std::unique_ptr<o1::Store> owned_store;
    o1::Store* store;
    std::recursive_mutex mutex;
    std::optional<o1::Shape> run_shape;
    std::shared_ptr<ScriptCacheBudget> budget;
    std::unique_ptr<ScriptElements> objects;

    void open_run(const std::shared_ptr<MapStoreHolder>& owner) {
        if (!run_shape || objects) return;
        // With a memory limit the store's pages and its plain memory share what the limit
        // has left for the script. A run that is only watched has pages alone.
        if (budget->pending_store.load(std::memory_order_relaxed)) {
            const auto limit = budget->policy.resident_bytes;
            const auto used = budget->used.load(std::memory_order_relaxed);
            *run_shape = ElementStore::plain_shape({limit - std::min(used, limit)});
        } else if (!budget->memory) {
            *run_shape = in_memory(*run_shape);
        }
        auto medium = make_script_scratch_backing();
        auto opened = o1::Store::open(*run_shape, *medium);
        auto next = std::make_unique<ScriptElements>(*opened, budget);
        next->elements.bind_run(owner);
        backing = std::move(medium);
        owned_store = std::move(opened);
        store = owned_store.get();
        objects = std::move(next);
        // The graph's actual workspace charge now replaces the reservation.
        budget->pending_store.store(0, std::memory_order_relaxed);
    }

    ElementStore& elements() {
        if (objects) return objects->elements;
        if (auto* active = ElementStore::current(); active && &active->graph().store() == store)
            return *active;
        objects = std::make_unique<ScriptElements>(*store, script_cache_slot());
        return objects->elements;
    }
};

inline std::shared_ptr<MapStoreHolder>& map_store_slot() {
    static thread_local std::shared_ptr<MapStoreHolder> slot;
    return slot;
}

// The store a map created now binds to: the one a MapStoreScope made current,
// else the calling thread's own, opened when the first map needs it and closed
// with the last map, snapshot or enumeration that still reads it (so a thread
// that runs one script after another does not carry the spilled bytes of the
// last into the next).
inline std::shared_ptr<MapStoreHolder> map_current_store() {
    if (auto& scoped = map_store_slot()) {
        scoped->open_run(scoped);
        return scoped;
    }
    if (auto* elements = ElementStore::current())
        return std::make_shared<MapStoreHolder>(elements->graph().store());
    static thread_local std::weak_ptr<MapStoreHolder> ambient;
    std::shared_ptr<MapStoreHolder> holder = ambient.lock();
    if (!holder) {
        holder = std::make_shared<MapStoreHolder>();
        ambient = holder;
    }
    return holder;
}

// Makes `holder` the store of every map created on this thread while the scope
// lives, so a run can own the store its script state lives in.
class MapStoreScope {
public:
    explicit MapStoreScope(std::shared_ptr<MapStoreHolder> holder)
        : previous_(map_store_slot()) {
        map_store_slot() = std::move(holder);
    }
    MapStoreScope(const MapStoreScope&) = delete;
    MapStoreScope& operator=(const MapStoreScope&) = delete;
    ~MapStoreScope() { map_store_slot() = std::move(previous_); }

private:
    std::shared_ptr<MapStoreHolder> previous_;
};

// A stream re-enters this scope for every delivery. Its run windows retain
// the holder across calls; an escaping container retains the same holder.
class ScriptRunScope {
    std::shared_ptr<MapStoreHolder> holder_;
    MapStoreScope maps_;
    ElementStore::Scope elements_;

    static ElementStore& open(void* context) {
        const auto& holder = static_cast<ScriptRunScope*>(context)->holder_;
        holder->open_run(holder);
        return holder->objects->elements;
    }
public:
    explicit ScriptRunScope(CacheCapacity allowance)
        : ScriptRunScope(std::make_shared<MapStoreHolder>(allowance)) {}
    explicit ScriptRunScope(std::shared_ptr<MapStoreHolder> holder)
        : holder_(std::move(holder)), maps_(holder_),
          elements_(this, holder_ && holder_->run_shape ? &open : nullptr) {}
};

} // namespace pineforge::detail
