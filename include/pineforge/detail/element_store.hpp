#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/udt_graph.hpp>
#include <pineforge/element_serialization.hpp>
#include <pineforge/na.hpp>
#include <pineforge/owned_storage.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge::detail {

// One run account. The optional observer mirrors its absolute charge into
// the script cache's mandatory pin, so that other admissions see it too.
// Unknown nested ownership consumes all remaining optional headroom.
struct ElementCharges {
    using Publish = void (*)(void*, std::uint64_t) noexcept;
    std::uint64_t bytes = 0;
    std::size_t unknown = 0;
    void* context = nullptr;
    Publish publish = nullptr;
    // Only engine-created graphs have a run owner. Keep the backlink weak:
    // the run itself holds this account, but a detached root must hold the run.
    std::weak_ptr<void> run;
    // Single transfer range shared by every slot plane using this graph.
    std::array<o1::Id, 256> ids{};
    o1::Id table = o1::kNullId;
    std::uint64_t epoch = 0, edge_epoch = 0, first = 0, loads = 0;
    std::size_t count = 0;

    std::uint64_t total() const noexcept {
        return unknown ? std::numeric_limits<std::uint64_t>::max() : bytes;
    }
    void notify() const noexcept {
        if (publish) publish(context, total());
    }
    ~ElementCharges() {
        if (publish) publish(context, 0);
    }
};

// Pins never reject a call. Retaining a raw borrow or an opaque C++ value
// is mandatory; release the charge with its actual owner, including on throw.
class ElementPin {
    std::shared_ptr<ElementCharges> account_;
    std::shared_ptr<void> run_;
    std::uint64_t bytes_ = 0;
    bool unknown_ = false;
public:
    ElementPin() = default;
    explicit ElementPin(std::shared_ptr<ElementCharges> account)
        : account_(std::move(account)), run_(account_ ? account_->run.lock() : nullptr) {}
    ElementPin(const ElementPin&) = delete;
    ElementPin(ElementPin&& other) noexcept
        : account_(std::move(other.account_)), run_(std::move(other.run_)),
          bytes_(other.bytes_), unknown_(other.unknown_) {}
    ElementPin& operator=(ElementPin&& other) noexcept {
        if (this != &other) {
            set(0);
            account_ = std::move(other.account_);
            run_ = std::move(other.run_);
            bytes_ = other.bytes_;
            unknown_ = other.unknown_;
        }
        return *this;
    }
    ~ElementPin() { set(0); }
    explicit operator bool() const noexcept { return bool(account_); }
    ElementPin sibling() const noexcept { return ElementPin(account_); }
    void set(std::uint64_t bytes, bool complete = true) noexcept {
        if (!account_) return;
        auto& charges = *account_;
        charges.bytes -= bytes_;
        charges.unknown -= unknown_;
        const bool overflow = bytes > std::numeric_limits<std::uint64_t>::max() - charges.bytes;
        bytes_ = overflow ? 0 : bytes;
        unknown_ = !complete || overflow;
        charges.bytes += bytes_;
        charges.unknown += unknown_;
        charges.notify();
    }
    template<class T>
    void account(const T& value, std::uint64_t extra = 0) noexcept {
        if (!account_) return;
        OwnedStorage out;
        out.metadata(extra);
        pineforge::observe_owned_storage(out, value);
        const auto usage = out.usage();
        set(usage.resident_bytes(), usage.complete());
    }
};

// A borrowed reference, not a persisted record. Only the Id goes into an
// edge; the graph pointer identifies the run and never enters backing or a
// digest. As for every UdtGraph temporary, root it before a collection if
// no other root keeps it alive.
class ObjectHandle {
    friend class ElementStore;
    friend class ElementRoot;
    o1::UdtGraph* graph_ = nullptr;
    o1::Id id_ = o1::kNullId;
    ObjectHandle(o1::UdtGraph& graph, o1::Id id) : graph_(&graph), id_(id) {}
public:
    ObjectHandle() = default;
    bool is_na() const noexcept { return id_ == o1::kNullId; }
    o1::Id id() const noexcept { return id_; }
    o1::UdtGraph& graph() const {
        if (!graph_) throw std::logic_error("unbound element handle");
        return *graph_;
    }
};

// One view over the run's existing Store and graph. It opens no backing,
// allocates no directory and installs no additional cache. Parents use a
// graph edge per slot for both references and serialized value leaves.
class ElementStore {
    o1::UdtGraph& graph_;
    mutable std::shared_ptr<ElementCharges> charges_;
    static inline thread_local ElementStore* active_ = nullptr;
    struct Opener {
        void* context;
        ElementStore& (*open)(void*);
    };
    static inline thread_local Opener opener_{nullptr, nullptr};

    o1::Id local(ObjectHandle handle) const {
        if (!handle.is_na() && &handle.graph() != &graph_)
            throw std::invalid_argument("element belongs to a different graph");
        return handle.id();
    }

    ElementCharges* account() const noexcept {
        if (!charges_) charges_ = graph_.element_charges_.lock();
        return charges_.get();
    }

public:
    explicit ElementStore(o1::UdtGraph& graph) noexcept : graph_(graph) {}
    class Scope {
        ElementStore* previous_ = active_;
        Opener previous_opener_ = opener_;
    public:
        explicit Scope(ElementStore& store) {
            (void)store.pin();
            active_ = &store;
            opener_ = {};
        }
        // The run installs its scope before admission. Delay opening scratch
        // until a collection actually needs the graph, inside the run.
        Scope(void* context, ElementStore& (*open)(void*)) noexcept {
            active_ = nullptr;
            opener_ = {context, open};
        }
        ~Scope() { active_ = previous_; opener_ = previous_opener_; }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    };
    static ElementStore* current() {
        if (!active_ && opener_.open) active_ = &opener_.open(opener_.context);
        return active_;
    }
    o1::UdtGraph& graph() const noexcept { return graph_; }
    void bind_run(const std::shared_ptr<void>& owner) {
        if (auto* charges = account()) charges->run = owner;
    }
    std::shared_ptr<void> run_owner() const noexcept {
        const auto* charges = account();
        return charges ? charges->run.lock() : nullptr;
    }
    std::uint64_t range_loads() const noexcept {
        const auto* range = account();
        return range ? range->loads : 0;
    }
    std::uint64_t charged_bytes() const {
        const auto* charges = account();
        return charges ? charges->total() : graph_.store().stats().bytes_resident;
    }
    ElementPin pin() const {
        if (!account()) {
            const auto workspace = graph_.store().stats().bytes_resident;
            charges_ = std::make_shared<ElementCharges>();
            charges_->bytes = workspace + sizeof(ElementCharges);
            graph_.element_charges_ = charges_;
        }
        return ElementPin(charges_);
    }
    void publish_to(void* context, ElementCharges::Publish publish) {
        auto owner = pin();
        if (charges_->publish) charges_->publish(charges_->context, 0);
        charges_->context = context;
        charges_->publish = publish;
        charges_->notify();
    }
    static ElementPin current_pin() {
        auto* store = current();
        return store ? store->pin() : ElementPin{};
    }

    // Apply once when opening the shared Store. One 4 KiB store page per
    // 8 KiB history line leaves room for store metadata and work pages.
    // Store's two required slots remain fixed workspace at tiny settings.
    static o1::Shape shape(CacheCapacity allowance) noexcept {
        o1::Shape result;
        const auto pages = allowance.lines(CacheDefaults::ta_page_bytes);
        result.resident_pages = static_cast<std::uint32_t>(
            std::clamp<std::size_t>(pages, 2, o1::kMaxResidentPages));
        return result;
    }
    // The same share for a run with a memory limit. A store keeps its usual number of
    // pages, and what the share has for more of them is plain memory for the objects.
    // So both together take what pages alone would take. The most that a store may have
    // of pages is no end for plain memory. A share with few pages more keeps them.
    static o1::Shape plain_shape(CacheCapacity allowance) noexcept {
        auto result = shape(allowance);
        constexpr std::uint64_t usual = o1::Shape{}.resident_pages;
        const std::uint64_t pages = allowance.lines(CacheDefaults::ta_page_bytes);
        const std::uint64_t bytes = pages > usual ? (pages - usual) * result.page_bytes : 0;
        if (bytes < o1::kPlainMinimum) return result;
        result.resident_pages = static_cast<std::uint32_t>(usual);
        result.plain_bytes = bytes;
        result.plain_apart = true;
        return result;
    }

    ObjectHandle make(const o1::UdtType& type) const {
        return ObjectHandle(graph_, graph_.make(type));
    }
    o1::Id retain(ObjectHandle object) const { return graph_.root(local(object)); }
    ObjectHandle retained(o1::Id root) const {
        return ObjectHandle(graph_, graph_.edge(root, 0));
    }
    void release(o1::Id root) const { graph_.drop_root(root); }
    ObjectHandle child(ObjectHandle parent, std::uint64_t index) const {
        const auto id = local(parent);
        auto* range = account();
        if (!range) return ObjectHandle(graph_, graph_.edge(id, index));
        const auto epoch = graph_.store().rollback_epoch();
        if (range->table != id || range->epoch != epoch || range->edge_epoch != graph_.edge_epoch_ ||
            index < range->first || index - range->first >= range->count) {
            const auto n = graph_.edge_count(id);
            if (index >= n) throw std::out_of_range("element index outside slot table");
            const auto first = index - index % range->ids.size();
            const auto count = std::min<std::uint64_t>(range->ids.size(), n - first);
            range->count = 0;
            graph_.edges(id, first, range->ids.data(), count);
            range->table = id;
            graph_.cached_edges_ = id;
            range->epoch = epoch;
            range->edge_epoch = graph_.edge_epoch_;
            range->first = first;
            range->count = count;
            ++range->loads;
        }
        return ObjectHandle(graph_, range->ids[index - range->first]);
    }
    void bind(ObjectHandle parent, std::uint64_t index, ObjectHandle value) const {
        graph_.set_edge(local(parent), index, local(value));
    }
    void resize(ObjectHandle parent, std::uint64_t count) const {
        graph_.resize_edges(local(parent), count);
    }
    ObjectHandle copy(ObjectHandle parent) const {
        return ObjectHandle(graph_, graph_.copy_shallow(local(parent)));
    }
    ObjectHandle copy_deep(ObjectHandle parent) const {
        return ObjectHandle(graph_, graph_.copy_deep(local(parent)));
    }

    // Mutation keeps the ID. Backpatching a nested field's length must
    // never truncate its body. A failed codec poisons the joined transaction.
    template<class T>
    void write(ObjectHandle object, const T& value) const {
        const auto id = local(object);
        auto tx = graph_.store().scope();
        auto extent = graph_.payload_size(id);
        // Stage only the edge IDs in the existing Store. Extending the
        // payload then never shifts an ever-growing edge tail. Publish the
        // edges in bounded blocks after the final field length is known.
        std::uint64_t edges = 0;
        o1::Id pending = o1::kNullId;
        if constexpr (needs_element_graph<T>) resize(object, 0);
        const auto size = write_element(value,
            [&](std::uint64_t pos, const void* data, std::size_t count) {
                if (pos + count > extent) {
                    extent = pos + count;
                    graph_.resize_payload(id, extent);
                }
                graph_.write(id, pos, data, count);
            }, [&](ObjectHandle child) {
                const auto target = local(child);
                if (!pending) pending = graph_.store().create(sizeof(target), alignof(o1::Id));
                const auto offset = edges * sizeof(target);
                if ((edges && !graph_.store().resize(pending, offset + sizeof(target))) ||
                    graph_.store().write(pending, offset, &target, sizeof(target)) != sizeof(target))
                    throw std::logic_error("short nested element edge write");
                return edges++;
            });
        if (extent != size) graph_.resize_payload(id, size);
        if (pending) {
            resize(object, edges);
            std::array<o1::Id, 256> batch;
            for (std::uint64_t first = 0; first < edges;) {
                const auto n = std::min<std::uint64_t>(batch.size(), edges - first);
                const auto bytes = n * sizeof(o1::Id);
                if (graph_.store().read(pending, first * sizeof(o1::Id), batch.data(), bytes) != bytes)
                    throw std::logic_error("short nested element edge read");
                for (std::size_t i = 0; i < n; ++i) graph_.set_edge(id, first + i, batch[i]);
                first += n;
            }
            graph_.store().release(pending);
        }
        tx.commit();
    }
    template<class T>
    T read(ObjectHandle object) const {
        const auto id = local(object);
        std::array<o1::Id, 128> ids;
        std::uint64_t start = 0;
        std::size_t used = 0;
        return read_element<T>(graph_.payload_size(id),
            [&](std::uint64_t pos, void* data, std::size_t count) {
                graph_.read(id, pos, data, count);
            }, [&](std::uint64_t index) {
                if (index < start || index - start >= used) {
                    const auto n = graph_.edge_count(id);
                    if (index >= n) throw std::logic_error("nested element edge out of range");
                    start = index;
                    used = std::min<std::uint64_t>(ids.size(), n - index);
                    graph_.edges(id, index, ids.data(), used);
                }
                return ObjectHandle(graph_, ids[index - start]);
            });
    }

    // Replace a value atomically. A value is a new immutable leaf even
    // when the old leaf is shared by a snapshot or another container.
    template<class T>
    void put_value(ObjectHandle parent, std::uint64_t index, const T& value) const {
        auto tx = graph_.store().scope();
        const auto leaf = make({});
        write(leaf, value);
        bind(parent, index, leaf);
        tx.commit();
    }
    template<class T>
    T value(ObjectHandle parent, std::uint64_t index) const {
        return read<T>(child(parent, index));
    }
    template<class Visitor>
    void visit_range(ObjectHandle parent, std::uint64_t first, std::uint64_t count,
                     Visitor&& visitor) const {
        const auto id = local(parent);
        std::array<o1::Id, 256> ids;
        while (count) {
            const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(ids.size(), count));
            graph_.edges(id, first, ids.data(), take);
            for (std::size_t i = 0; i < take; ++i)
                visitor(ObjectHandle(graph_, ids[i]));
            first += take;
            count -= take;
        }
    }
};

// A native owner needs one registered root, independent of the number
// of slots. Copy the outer node on checkpoint, never the referenced graph.
// Calling code owns the graph through the last owner and all cleanup.
class ElementRoot {
    std::shared_ptr<void> run_;
    o1::UdtGraph* graph_ = nullptr;
    o1::Id root_ = o1::kNullId;
    o1::Id table_ = o1::kNullId;

    void release() noexcept {
        if (!graph_) return;
        auto& store = graph_->store();
        try {
            auto cleanup = store.begin_cleanup();
            // A rollback may have removed this speculative root already.
            if (graph_->alive(root_)) graph_->drop_root(root_);
            cleanup->commit();
        } catch (const o1::RollbackOnly&) {
            store.note_cleanup_skipped(o1::CleanupSkip::rollback_only);
        } catch (...) {
            store.note_cleanup_skipped(o1::CleanupSkip::failed);
        }
    }

public:
    ElementRoot() = default;
    explicit ElementRoot(ObjectHandle object) {
        if (object.is_na()) return;
        graph_ = &object.graph();
        run_ = ElementStore(*graph_).run_owner();
        root_ = graph_->root(object.id());
        table_ = object.id();
    }
    ElementRoot(const ElementRoot& other) : run_(other.run_) {
        if (!other.graph_) return;
        graph_ = other.graph_;
        auto tx = graph_->store().scope();
        table_ = graph_->copy_shallow(other.table_);
        root_ = graph_->root(table_);
        tx.commit();
    }
    ElementRoot(ElementRoot&& other) noexcept
        : run_(std::move(other.run_)), graph_(std::exchange(other.graph_, nullptr)),
          root_(other.root_), table_(other.table_) {}
    ElementRoot& operator=(ElementRoot other) noexcept {
        run_.swap(other.run_);
        std::swap(graph_, other.graph_);
        std::swap(root_, other.root_);
        std::swap(table_, other.table_);
        return *this;
    }
    ~ElementRoot() { release(); }
    explicit operator bool() const noexcept { return graph_ != nullptr; }
    ObjectHandle get() const {
        return graph_ ? ObjectHandle(*graph_, table_) : ObjectHandle{};
    }
};

// Native aliases share one collector pin. Persistent slots store only an
// edge, not a shared_ptr or a reference count in a native side table.
template<class T>
class SharedElement {
    struct Owner {
        ElementPin charge;
        o1::UdtGraph::NativePin root;
        Owner(ObjectHandle h, const OwnedAllocator<Owner>& allocation)
            : charge(ElementStore(h.graph()).pin()), root(h.graph(), h.id()) {
            OwnedStorage out;
            allocation.observe_owned_storage(out);
            const auto usage = out.usage();
            charge.set(usage.resident_bytes(), usage.complete());
        }
    };
    std::shared_ptr<Owner> owner_;
    ObjectHandle handle_;

public:
    SharedElement() = default;
    explicit SharedElement(ObjectHandle h) : handle_(h) {
        if (!h.is_na()) {
            OwnedAllocator<Owner> allocation;
            owner_ = std::allocate_shared<Owner>(allocation, h, allocation);
        }
    }
    SharedElement(const SharedElement&) = default;
    SharedElement& operator=(const SharedElement&) = default;
    static SharedElement make(ElementStore& store, const T& value) {
        auto tx = store.graph().store().scope();
        const auto h = store.make({});
        store.write(h, value);
        SharedElement result(h);
        tx.commit();
        return result;
    }
    ObjectHandle handle() const noexcept { return handle_; }
    bool is_na() const noexcept { return handle_.is_na(); }
    T read() const { return ElementStore(handle_.graph()).template read<T>(handle_); }
    void write(const T& value) const { ElementStore(handle_.graph()).write(handle_, value); }
    void observe_owned_storage(OwnedStorage&) const noexcept {} // Owner charges its own lifetime.
};

} // namespace pineforge::detail

namespace pineforge {

// Reference-mode specialization of the same collection trait. Container
// adapters supply these conversions to and from their graph-backed ID.
template<>
struct ElementSerialization<detail::ObjectHandle> {
    static constexpr bool enabled = true;
    using object_handle = detail::ObjectHandle;
    static object_handle handle(object_handle value) noexcept { return value; }
    static object_handle from_handle(object_handle value) noexcept { return value; }
};

template<class T>
struct ElementSerialization<detail::SharedElement<T>> {
    static constexpr bool enabled = true;
    using object_handle = detail::ObjectHandle;
    static object_handle handle(const detail::SharedElement<T>& value) noexcept {
        return value.handle();
    }
    static detail::SharedElement<T> from_handle(object_handle h) {
        return detail::SharedElement<T>(h);
    }
    template<class Sink>
    static void hash(const detail::SharedElement<T>& value, Sink& sink) {
        // Keep the host's logical hash contract, including its missing value.
        ElementSerialization<T>::hash(value.is_na() ? na<T>() : value.read(), sink);
    }
};

} // namespace pineforge

namespace pineforge::detail {

// The collection-facing slot plane. A copy detaches the plane; value
// updates replace one leaf, while reference updates rebind one edge.
// Existing native types with no codec keep their ordinary C++ semantics.
template<class T>
class ElementSlots {
    using Codec = ElementSerialization<T>;
    ElementStore* store_;
    ElementRoot slots_;
    ElementPin pin_;
    std::vector<T> owning_;

    void refresh() noexcept {
        if constexpr (!Codec::enabled) pin_.account(owning_);
    }
    T decode(ObjectHandle child) const {
        if (child.is_na()) return na<T>();
        if constexpr (uses_object_handle<T>) return Codec::from_handle(child);
        else return store_->read<T>(child);
    }
    void assign(ObjectHandle table, std::size_t slot, const T& value) {
        if constexpr (uses_object_handle<T>) store_->bind(table, slot, Codec::handle(value));
        else store_->put_value(table, slot, value);
    }

public:
    static constexpr bool spillable = Codec::enabled;
    static constexpr bool uses_store() noexcept { return spillable; }
    explicit ElementSlots(ElementStore& store) : store_(&store), pin_(store.pin()) {
        if constexpr (spillable) {
            auto tx = store.graph().store().scope();
            slots_ = ElementRoot(store.make({}));
            tx.commit();
        }
    }
    ElementSlots(const ElementSlots& other)
        : store_(other.store_), slots_(other.slots_), pin_(other.pin_.sibling()),
          owning_(other.owning_) { refresh(); }
    ElementSlots(ElementSlots&&) noexcept = default;
    ElementSlots& operator=(const ElementSlots& other) {
        if (this != &other) *this = ElementSlots(other);
        return *this;
    }
    ElementSlots& operator=(ElementSlots&&) noexcept = default;
    std::size_t size() const {
        if constexpr (spillable) return store_->graph().edge_count(slots_.get().id());
        else return owning_.size();
    }
    void resize(std::size_t count) {
        if constexpr (spillable) store_->resize(slots_.get(), count);
        else {
            owning_.resize(count);
            refresh();
        }
    }
    void reserve(std::size_t count) {
        // Graph slots materialize by range on demand, without a heap reserve.
        if constexpr (!spillable) {
            owning_.reserve(count);
            refresh();
        }
    }
    void fill(const T& value) {
        if constexpr (spillable) {
            const auto n = size();
            if (!n) return;
            auto tx = store_->graph().store().scope();
            const auto table = slots_.get();
            assign(table, 0, value);
            const auto child = store_->child(table, 0);
            for (std::size_t i = 1; i < n; ++i) store_->bind(table, i, child);
            tx.commit();
        } else {
            try { std::fill(owning_.begin(), owning_.end(), value); }
            catch (...) { refresh(); throw; }
            refresh();
        }
    }
    void restore(const ElementSlots& source) {
        if (this == &source) return;
        if constexpr (spillable) {
            auto tx = store_->graph().store().scope();
            const auto table = slots_.get();
            const auto count = source.size();
            store_->resize(table, count);
            std::size_t index = 0;
            source.store_->visit_range(source.slots_.get(), 0, count, [&](ObjectHandle child) {
                store_->bind(table, index++, child);
            });
            tx.commit();
        } else {
            auto replacement = source.owning_;
            owning_.swap(replacement);
            refresh();
        }
    }
    void set(std::size_t slot, const T& value) {
        if constexpr (spillable) assign(slots_.get(), slot, value);
        else {
            try { owning_.at(slot) = value; }
            catch (...) { refresh(); throw; }
            refresh();
        }
    }
    void append(const T& value) {
        if constexpr (spillable) {
            auto tx = store_->graph().store().scope();
            const auto table = slots_.get();
            const auto n = store_->graph().edge_count(table.id());
            store_->resize(table, n + 1);
            assign(table, n, value);
            tx.commit();
        } else {
            owning_.push_back(value);
            refresh();
        }
    }
    void append_from(const ElementSlots& source, std::size_t slot) {
        if constexpr (spillable) {
            if (&store_->graph() == &source.store_->graph()) {
                auto tx = store_->graph().store().scope();
                const auto child = store_->child(source.slots_.get(), slot);
                const auto table = slots_.get();
                const auto n = store_->graph().edge_count(table.id());
                store_->resize(table, n + 1);
                store_->bind(table, n, child);
                tx.commit();
                return;
            }
        }
        append(source.get(slot));
    }
    void append_range(const ElementSlots& source, std::size_t first, std::size_t count) {
        if (!count) return;
        const auto available = source.size();
        if (first > available || count > available - first)
            throw std::out_of_range("element source range");
        if constexpr (spillable) {
            auto tx = store_->graph().store().scope();
            const auto table = slots_.get();
            auto dst = size();
            if (count > std::numeric_limits<std::size_t>::max() - dst)
                throw std::length_error("element slot extent is not representable");
            store_->resize(table, dst + count);
            source.store_->visit_range(source.slots_.get(), first, count, [&](ObjectHandle child) {
                store_->bind(table, dst++, child);
            });
            tx.commit();
        } else {
            try {
                for (std::size_t i = 0; i < count; ++i)
                    owning_.push_back(source.owning_[first + i]);
            } catch (...) { refresh(); throw; }
            refresh();
        }
    }
    void erase(std::size_t slot) {
        if constexpr (spillable) store_->bind(slots_.get(), slot, {});
        else set(slot, T{});
    }
    void clear() { resize(0); }
    T get(std::size_t slot) const {
        if constexpr (spillable) return decode(store_->child(slots_.get(), slot));
        else return owning_.at(slot);
    }
    template<class Visitor>
    void visit_range(std::size_t first, std::size_t count, Visitor&& visitor) const {
        if constexpr (spillable) {
            auto temporary = pin_.sibling();
            store_->visit_range(slots_.get(), first, count, [&](ObjectHandle child) {
                const T decoded = decode(child);
                temporary.account(decoded);
                visitor(decoded);
                temporary.set(0);
            });
        } else {
            for (std::size_t i = 0; i < count; ++i) visitor(owning_.at(first + i));
        }
    }
    template<class Visitor>
    void visit(std::size_t slot, Visitor&& visitor) const {
        visit_range(slot, 1, std::forward<Visitor>(visitor));
    }
};

} // namespace pineforge::detail
