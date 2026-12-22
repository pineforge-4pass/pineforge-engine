#include <pineforge/array.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/script_store.hpp>
#include <pineforge/generic_matrix.hpp>
#include <pineforge/map.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

struct HostRecord {
    std::uint64_t ordinal = 0;
    std::string label;
};

struct HostOwned {
    std::string label;

    void observe_owned_storage(pineforge::OwnedStorage& out) const noexcept {
        pineforge::observe_owned_storage(out, label);
    }
};

struct NestedValue {
    std::string text;
    std::vector<double> prices;
    std::vector<std::vector<std::string>> groups;
    bool operator==(const NestedValue& other) const {
        return text == other.text && prices == other.prices && groups == other.groups;
    }
};

struct EncodeFailure {};

// A matrix view over the shared graph. It has no native row allocation;
// the shape is fixed by this fixture's one-column schema. The existing
// GenericMatrix alias contract is tested separately in test_ta_history_cache.
struct MatrixView {
    pineforge::detail::ObjectHandle object;
    int get(std::size_t row) const {
        return object.graph().scalar<int>(object.id(), row * sizeof(int));
    }
    void set(std::size_t row, int value) {
        object.graph().set_scalar(object.id(), value, row * sizeof(int));
    }
};

namespace pineforge {
template<> struct ElementSerialization<NestedValue> {
    static constexpr bool enabled = true;
    template<class Output>
    static void write(const NestedValue& value, Output& out) {
        out.element(value.text);
        out.element(value.prices);
        out.element(value.groups);
    }
    template<class Input>
    static NestedValue read(Input& input) {
        return {input.template element<std::string>(),
                input.template element<std::vector<double>>(),
                input.template element<std::vector<std::vector<std::string>>>()};
    }
};

template<> struct ElementSerialization<MatrixView> {
    static constexpr bool enabled = true;
    using object_handle = detail::ObjectHandle;
    static object_handle handle(const MatrixView& matrix) { return matrix.object; }
    static MatrixView from_handle(object_handle object) { return {object}; }
};

template<> struct ElementSerialization<HostRecord> {
    static constexpr bool enabled = true;

    template<class Output>
    static void write(const HostRecord& record, Output& out) {
        out.write(&record.ordinal, sizeof(record.ordinal));
        if (record.label == "throw after prefix") throw EncodeFailure{};
        out.write(record.label.data(), record.label.size());
    }
    template<class Input>
    static HostRecord read(Input& in) {
        HostRecord record;
        in.read(&record.ordinal, sizeof(record.ordinal));
        record.label.resize(static_cast<std::size_t>(in.remaining()));
        in.read(record.label.data(), record.label.size());
        return record;
    }
};
} // namespace pineforge

namespace {
using namespace pineforge;

// Series census, rows 556–591: pages are 1,024 observations, not bars.
constexpr std::size_t chunk = detail::WindowValues<double>::kChunk;
// Force the original spill boundaries independently of the default sizing test.
constexpr std::size_t run_pages = 64;
// Rows 560–564: keep a separate, finite owning allowance for standalone callers.
constexpr std::size_t standalone_pages = 128;
constexpr int length = static_cast<int>(chunk) + 5;

// Configure the run's 64 lines through the inclusive byte allowance. The
// standalone default can hold the whole 65-page spill witness.
std::size_t run_window_pages() {
    const auto budget = CacheDefaults::lines(CacheDefaults::ta_page_bytes, run_pages);
    return budget.lines(chunk * sizeof(double));
}

void require(bool ok, const char* row) {
    if (!ok) throw std::runtime_error(row);
}

void same(double actual, double reference, const char* row) {
    // D6: the large-cache run supplies every bit, including signed zero and na.
    require(std::memcmp(&actual, &reference, sizeof(double)) == 0, row);
}

template<class T>
void backed(const T& store, std::size_t pages, const char* row) {
    OwnedStorage storage;
    observe_owned_storage(storage, store);
    const auto bytes = storage.usage();
    // Memory rule: require a real spill, not an unobserved or empty store.
    require(bytes.complete() && bytes.backing_bytes > 0, row);
    // Memory rule: fixed control and transfer space are separate from payload.
    require(bytes.resident_payload_bytes <= pages * chunk * sizeof(double), row);
}

void host_serialization() {
    constexpr int count = 2 * static_cast<int>(chunk) + 3;
    const auto input = [](int i) {
        std::string label(i == count ? 3 * chunk * sizeof(double) : i % 13, 'r');
        if (!label.empty()) label[label.size() / 2] = '\0';
        return HostRecord{static_cast<std::uint64_t>(i), std::move(label)};
    };
    const auto check = [](const HostRecord& value, const HostRecord& expected) {
        // all encoded fields and bytes survive reload.
        require(value.ordinal == expected.ordinal && value.label == expected.label,
                "557 host record mismatch");
    };
    Series<HostRecord> history(count, {1});
    DynamicRingBuffer<HostRecord> ring(count, {0});
    for (int i = 0; i <= count; ++i) {
        history.push(input(i));
        ring.push_front(input(i));
    }
    ring.push_front(input(count + 1));
    const auto stats = history.cache_stats();
    // opt-in history spills, including the slot directory.
    require(stats.scratch_backed && stats.storage_complete && stats.backing_bytes > 0,
            "556 host directory did not spill");
    // a record larger than one page is not kept in the cache.
    require(stats.resident_payload_bytes <= chunk * sizeof(double), "557 host payload");
    auto checkpoint = history;
    bool failed = false;
    try { history.update({3, "throw after prefix"}); }
    catch (const EncodeFailure&) { failed = true; }
    // failed serialization cannot publish a truncated value.
    require(failed, "557 host writer not called");
    check(history.current(), input(count));
    history.update(input(0));
    check(history.current(), input(0));
    ring.resize(count + chunk);
    ring.resize(count - 1);
    // resize must honor bypass even when the ring wraps.
    backed(ring, 0, "559 host resize");
    for (int i = 0; i < count; ++i) {
        check(checkpoint[i], input(count - i));
        if (i < count - 1) check(ring[i], input(count + 1 - i));
    }
    detail::WindowValues<HostRecord> uniform(count, input(count), {1});
    failed = false;
    try { uniform.reset(count, {4, "throw after prefix"}); }
    catch (const EncodeFailure&) { failed = true; }
    // an initial value goes through the same writer.
    require(failed, "556 uniform writer not called");
    check(uniform.read(count - 1), input(count));
}

void unspecialized_host() {
    Series<HostOwned> history(2, {0});
    const HostOwned original{std::string(chunk, 'a')};
    history.push(original);
    auto copy = history;
    history.update({"replacement"});
    const auto stats = history.cache_stats();
    // without a codec the default remains owning, even at zero.
    require(!stats.scratch_backed && stats.backing_bytes == 0 && stats.resident_payload_bytes > 0,
            "557 unspecialized ownership");
    // owning values keep their ordinary copy semantics.
    require(copy.current().label == original.label && history.current().label == "replacement",
            "557 unspecialized copy");
}

void shared_object_history() {
    using detail::ObjectHandle;
    // one allowance for the graph, slots and checkpoints.
    constexpr std::size_t pages = 16;
    const auto allowance = CacheDefaults::lines(CacheDefaults::ta_page_bytes, pages);
    auto backing = detail::make_script_scratch_backing();
    auto store = detail::o1::Store::open(detail::ElementStore::shape(allowance), *backing);
    detail::o1::UdtGraph graph(*store);
    detail::ElementStore objects(graph);
    {
        // The matrix payload is larger than the store. This drives the ID
        // representation that the matrix adapter passes to history after glue.
        std::array<int, chunk> row{};
        row.fill(17);
        const auto rows = 2 * allowance.capacity_bytes / sizeof(row) + 1;
        MatrixView matrix{objects.make({1, rows * sizeof(row), 0})};
        {
            auto tx = graph.store().scope();
            for (std::size_t i = 0; i < rows; ++i)
                graph.write(matrix.object.id(), i * sizeof(row), row.data(), sizeof(row));
            tx.commit();
        }
        const auto cell = [&](ObjectHandle h) { return graph.scalar<int>(h.id()); };
        Series<MatrixView> history(2 * chunk + 1, {pages});
        history.push(matrix);
        {
            auto checkpoint = history;
            matrix.set(0, 23);
            // as in test_ta_history_cache:170: both copies see mutation.
            require(history[0].get(0) == 23 && checkpoint[0].get(0) == 23, "557 graph alias");
            // cold tail bytes also survive over-budget writes.
            require(checkpoint[0].get(rows * chunk - 1) == 17, "557 cold matrix tail");
            MatrixView replacement{objects.make({1, sizeof(int), 0})};
            replacement.set(0, 41);
            const auto hash = graph.hash_state();
            {
                auto tx = graph.begin();
                history.update(replacement);
                matrix.set(0, 31);
                tx->rollback();
            }
            // D6: rollback restores the binding and child bytes together.
            require(history[0].get(0) == 23 && graph.hash_state() == hash, "557 graph rollback");
            history.update(replacement);
            graph.collect();
            // replacement leaves the checkpoint's root alive.
            require(history[0].get(0) == 41 && checkpoint[0].get(0) == 23, "557 graph rebind");
            const auto bytes = graph.store().stats();
            const auto slots = history.cache_stats();
            const auto saved = checkpoint.cache_stats();
            // the same store spills and is charged once.
            require(bytes.bytes_backing > allowance.capacity_bytes &&
                        bytes.bytes_resident + slots.resident_metadata_bytes +
                            saved.resident_metadata_bytes <= allowance.capacity_bytes &&
                        slots.resident_payload_bytes + saved.resident_payload_bytes == 0,
                    "556 shared store budget");
        }
        const auto old = matrix.object.id();
        matrix = {};
        graph.collect();
        // the last history edge, not a native registry, kept the object.
        require(!graph.alive(old) && history.current().get(0) == 41, "557 retire old root");

        DynamicRingBuffer<ObjectHandle> ring(3, {pages});
        ring.push_front(history.current().object);
        ring.push_front({});
        ring.push_front(history.current().object);
        ring.resize(3 * chunk);
        ring.resize(2);
        graph.collect();
        // resizing moves bindings and preserves missing slots.
        require(cell(ring[0]) == 41 && ring[1].is_na(), "559 graph resize");

        auto parent = objects.make({2, 0, 2});
        objects.bind(parent, 0, history.current().object);
        const HostRecord record{37, std::string(chunk, 'z')};
        objects.put_value(parent, 1, record);
        const auto reloaded = objects.value<HostRecord>(parent, 1);
        // a container can share an ID and the host value codec.
        require(objects.child(parent, 0).id() == history.current().object.id() &&
                    reloaded.ordinal == record.ordinal && reloaded.label == record.label,
                "557 shared element codec");
    }
    graph.collect();
    // after the last history dies only graph control remains.
    require(graph.store().stats().objects_live == 1, "556 retained graph roots");
    graph.close();
}

void shared_collections() {
    using namespace pineforge::detail;
    using Value = SharedElement<NestedValue>;
    const auto allowance = CacheDefaults::lines(CacheDefaults::ta_page_bytes, 24);
    auto backing = make_script_scratch_backing();
    auto store = o1::Store::open(ElementStore::shape(allowance), *backing);
    o1::UdtGraph graph(*store);
    ElementStore objects(graph);
    {
        ElementStore::Scope budget(objects);
        MapStoreScope map_scope(std::make_shared<MapStoreHolder>(*store));
        NestedValue original{std::string(allowance.capacity_bytes + 7, 'm'),
                             std::vector<double>(allowance.capacity_bytes / sizeof(double), 1.25),
                             {{"", std::string("a\0b", 3)}, {}, {std::string(4097, 'c')}}};
        auto changed = original;
        changed.text[1] = '\0';
        changed.prices.back() = -23.5;
        changed.groups[0][1] = "new";
        auto map = PineMap<int, Value>::new_();
        {
            auto shared = Value::make(objects, original);
            map.put(1, shared);
            map.put(2, shared);
        }
        auto saved = map.copy();
        graph.collect();
        // both map values reload the same over-budget nested record.
        require(map.get(1).read() == original && map.get(2).read() == original, "507 nested map");
        // the map object alone exceeds its shared resident allowance.
        require(store->stats().bytes_backing > allowance.capacity_bytes &&
                    objects.charged_bytes() <= allowance.capacity_bytes, "507 map budget");
        const auto prior = graph.hash_state();
        {
            auto tx = graph.begin();
            map.get(2).write(changed);
            tx->rollback();
        }
        // D6: rollback restores shared payload bytes and the digest.
        require(saved.get(1).read() == original && map.get(2).read() == original &&
                    graph.hash_state() == prior, "508 nested rollback");
        map.get(1).write(changed);
        map.remove(1);
        graph.collect();
        // removal cannot sever the other holder or its shallow copy.
        require(map.get(2).read() == changed && saved.get(1).read() == changed, "508 map identity");
        auto matrix = GenericMatrix<Value>::new_(1, 2, Value::make(objects, original));
        auto detached = matrix.copy();
        // the matrix cell and its copy both reload the nested fields.
        require(matrix.get(0, 1).read() == original && detached.get(0, 0).read() == original,
                "520 nested matrix");
        // both matrix holders share the same spilled payload and budget.
        require(graph.payload_size(matrix.get(0, 1).handle().id()) > allowance.capacity_bytes &&
                    objects.charged_bytes() <= allowance.capacity_bytes, "520 matrix budget");
        matrix.get(0, 0).write(changed);
        matrix.set(0, 0, {});
        graph.collect();
        // replacing one cell keeps both surviving aliases live.
        require(matrix.get(0, 1).read() == changed && detached.get(0, 0).read() == changed,
                "519 matrix identity");
        ElementSlots<Value> slots(objects);
        slots.resize(3 * chunk);
        slots.set(chunk + 1, matrix.get(0, 1));
        const auto before = objects.range_loads();
        for (std::size_t slot = chunk; slot < chunk + 64; ++slot) {
            // the batched read keeps the exact occupied slot.
            require(slots.get(slot).is_na() == (slot != chunk + 1), "520 range value");
        }
        // adjacent indexed gets reload a range, not each slot.
        require(objects.range_loads() == before + 1, "520 edge range");
        {
            auto tx = graph.begin();
            slots.erase(chunk + 1);
            // rebinding invalidates the warm range.
            require(slots.get(chunk + 1).is_na(), "520 range invalidation");
            tx->rollback();
        }
        // reverted slots must not reuse the speculative page.
        require(slots.get(chunk + 1).read() == changed, "520 range rollback");
        auto copied = slots;
        slots.erase(chunk + 1);
        detached = {};
        matrix = {};
        graph.collect();
        // a copied slot alone keeps its child reachable.
        require(copied.get(chunk + 1).read() == changed, "524 slot lifetime");
        const auto hash = graph.hash_state();
        auto escaped = copied.get(chunk + 1);
        // D6: an owning read does not add durable graph state.
        require(graph.hash_state() == hash, "524 read changed digest");
        std::size_t present = 0;
        copied.visit_range(0, copied.size(), [&](const Value& v) { present += !v.is_na(); });
        // range traversal visits every slot, including holes.
        require(present == 1, "525 slot range");
        Series<std::vector<Value>> nested(3, {1});
        nested.push({copied.get(chunk + 1), {}, copied.get(chunk + 1)});
        copied.clear();
        graph.collect();
        auto aliases = nested.current();
        aliases.front().write(original);
        // nested handles retain identity and null edges through collection.
        require(aliases[1].is_na() && nested.current().back().read() == original,
                "527 nested collection references");
        aliases.clear();
        nested.clear();
        graph.collect();
        // the returned native handle still owns its referent.
        require(escaped.read() == original, "524 escaped reference");
        ScriptArray<Value> array(*store);
        array.push(escaped);
        auto array_copy = array.copy();
        array.get(0).write(changed);
        array.clear();
        escaped = {};
        graph.collect();
        // a surviving array binding owns the same mutable child.
        require(array_copy.get(0).read() == changed, "array shared child");
        ScriptArray<ScriptArray<Value>> outer(*store);
        outer.push(array_copy);
        array_copy.clear();
        graph.collect();
        auto inner = outer.get(0);
        inner.get(0).write(original);
        inner.clear();
        // child arrays detach, their shared reference cells still alias.
        require(outer.get(0).get(0).read() == original, "array of arrays");
        ScriptArray<NestedValue> values(*store);
        values.push(original);
        auto values_copy = values.copy();
        values.set(0, changed);
        // nested value cells use the codec and detach on replacement.
        require(values_copy.get(0) == original && values.get(0) == changed, "array nested values");
        ElementSlots<NestedValue> records(objects);
        records.append(original);
        records.append_from(records, 0);
        records.set(0, changed);
        // copying a value detaches on replacement, unlike a reference.
        require(records.get(0) == changed && records.get(1) == original, "521 value isolation");
        auto snapshot = records;
        records.fill(original);
        // fill replaces cells without overwriting the saved plane.
        require(records.get(0) == original && snapshot.get(0) == changed, "523 saved plane");
        records.restore(snapshot);
        // restore copies the original ordered bindings.
        require(records.get(0) == changed && records.get(1) == original, "523 restore plane");
        auto throwing = SharedElement<HostRecord>::make(objects, {8, "before"});
        const auto before_failure = graph.hash_state();
        bool failed = false;
        try { throwing.write({9, "throw after prefix"}); }
        catch (const EncodeFailure&) { failed = true; }
        // D6: an aborted prefix write restores the original object.
        require(failed && throwing.read().label == "before" && graph.hash_state() == before_failure,
                "507 codec rollback");
        Series<NestedValue> history(3, {1});
        history.push(original);
        // Series uses the very same nested codec.
        require(history.current() == original, "557 nested history");
        // the graph and resident holders share a budget smaller than one record.
        require(store->stats().bytes_backing > allowance.capacity_bytes &&
                    objects.charged_bytes() <= allowance.capacity_bytes, "507/520 shared residency");
    }
    graph.collect();
    // no rooted objects remain after all holders leave.
    require(store->stats().objects_live == 1, "507/520 final release");
    graph.close();
}

void owning_charges() {
    using namespace pineforge::detail;
    auto backing = make_script_scratch_backing();
    auto store = o1::Store::open(ElementStore::shape({}), *backing);
    o1::UdtGraph graph(*store);
    std::uint64_t reported = 0;
    ElementStore objects(graph);
    ElementStore::Scope budget(objects);
    objects.publish_to(&reported, [](void* p, std::uint64_t bytes) noexcept {
        *static_cast<std::uint64_t*>(p) = bytes;
    });
    const auto baseline = objects.charged_bytes();
    const HostOwned value{std::string(4 * chunk, 'p')};
    {
        ElementSlots<HostOwned> slots(objects);
        slots.append(value);
        // the owning fallback charges slots and nested bytes even over budget.
        require(objects.charged_bytes() != std::numeric_limits<std::uint64_t>::max() &&
                    objects.charged_bytes() >= baseline + sizeof(HostOwned) + value.label.size() &&
                    slots.get(0).label == value.label, "507 owning pin");
        const auto one = objects.charged_bytes();
        Series<HostOwned> history(3, {0});
        history.push(value);
        // Series must charge its own pinned page against the same counter.
        require(objects.charged_bytes() != std::numeric_limits<std::uint64_t>::max() &&
                    objects.charged_bytes() >= one + value.label.size(), "557 owning pin");
        // the external script budget sees the same inclusive charge.
        require(reported == objects.charged_bytes(), "507/557 published pin");
        const auto live = reported;
        {
            auto checkpoint = history;
            // sharing a page charges only its new directory.
            require(reported > live && reported - live < value.label.size(), "557 shared page");
            checkpoint.update(value);
            // a detached copy owns and charges its new payload.
            require(reported >= live + value.label.size(), "557 detached page");
        }
        // dropping a checkpoint releases both charges.
        require(reported == live, "557 checkpoint charge release");
    }
    // releasing the last owner releases its mandatory charge.
    require(reported == baseline && objects.charged_bytes() == baseline, "507/557 release pin");
    {
        struct Opaque { std::string field; };
        ElementSlots<Opaque> slots(objects);
        slots.append({"host storage has no observer"});
        // unknown bytes consume all headroom without refusing a write.
        require(reported == std::numeric_limits<std::uint64_t>::max() && slots.size() == 1,
                "507 unmeasurable owning pin");
    }
    // unknown pin accounting is reversible.
    require(reported == baseline, "507 opaque release");
    graph.close();
}

// Observe the named store alone, even when several windows serve an indicator.
// Like test_ta_vwma_invalid_length, use the member's actual type on both trees.
template<class Tag, auto Field>
struct Access { friend auto member(Tag) { return Field; } };
#define STORE(tag, owner, field) \
    struct tag { friend auto member(tag); }; \
    template struct Access<tag, &owner::field>

STORE(CallValues, detail::ExtremeCallWindow, values_);
STORE(CallBars, detail::ExtremeCallWindow, bars_);
STORE(SeriesValues, detail::SeriesCallWindow, values_);
STORE(SeriesBars, detail::SeriesCallWindow, bars_);
STORE(MedianSamples, ta::Median, buffer_);
STORE(MedianWork, ta::Median, scratch_);
STORE(ModeSamples, ta::Mode, buffer_);
STORE(Counts, ta::Mode, counts_);
STORE(Products, ta::VWMA, sv_buffer_);
STORE(Volumes, ta::VWMA, v_buffer_);
STORE(Weights, ta::ALMA, weights_);
STORE(AlmaSamples, ta::ALMA, buffer_);
STORE(RankInput, ta::RCI, buffer_);
STORE(Permutation, ta::RCI, order_);
STORE(Ranks, ta::RCI, price_rank_);
STORE(PositiveFlow, ta::MFI, pos_buffer_);
#undef STORE

struct Sample {
    double value;
    std::int64_t index;
    void observe_owned_storage(OwnedStorage&) const noexcept {}
};

void typed_pages() {
    // Rows 556/557: a fixed-width record must not build a full page directory.
    constexpr std::size_t count = 9 * chunk + 7;
    detail::WindowValues<Sample> small(count, {0.0, -1}, {1});
    detail::WindowValues<Sample> large(count, {0.0, -1}, {32});
    const auto initial_metadata = small.cache_stats().resident_metadata_bytes;
    for (std::size_t i = 0; i < count; ++i) {
        const Sample sample{(i % 2 ? -0.0 : 1.5), static_cast<std::int64_t>(i)};
        small.write(i, sample);
        large.write(i, sample);
    }
    auto copy = small;
    small.write(chunk, {5.0, -2});
    for (std::size_t i = 0; i < count; ++i) {
        const auto a = copy.read(i), b = large.read(i);
        same(a.value, b.value, "557 record payload");
        // D6: a new write cannot change the old checkpoint.
        require(a.index == b.index, "557 record index");
    }
    // Row 556: a never-written directory has only the fixed owner.
    require(initial_metadata == sizeof(small), "556 directory");
    // Row 557: the record width counts toward the allowance.
    backed(copy, 1, "557 checkpoint");
}

void text_history() {
    // Rows 556/557: enough small slots to fit, then one string larger than a page.
    DynamicRingBuffer<std::string> small(7, {1}), large(7, {128});
    for (const auto& x : {std::string("a\0b", 3), missing_text(), std::string(2 * chunk * sizeof(double), 'x')}) {
        small.push_front(x);
        large.push_front(x);
    }
    auto checkpoint = small;
    const auto original = large;
    small.update_front("new");
    large.update_front("new");
    small.resize(3 * chunk);
    large.resize(3 * chunk);
    for (std::size_t i = 0; i < large.size(); ++i) {
        // D6: include embedded zeros, the missing sentinel and checkpoint data.
        require(small[i] == large[i] && checkpoint[i] == original[i], "557 text bytes");
    }
    // Rows 557/559: the long text and resized slot directory are on scratch.
    backed(checkpoint, 1, "557 text payload");
    backed(small, 1, "559 text resize");
}

void resize_history() {
    constexpr auto count = (standalone_pages + 1) * chunk;
    DynamicRingBuffer<double> small(count, {standalone_pages}), large(count, {4 * standalone_pages});
    for (std::size_t i = 0; i < count + 3; ++i) {
        small.push_front(static_cast<double>(i));
        large.push_front(static_cast<double>(i));
    }
    auto checkpoint = small;
    for (auto n : {count + chunk, count - 2, chunk + 1}) {
        small.resize(n);
        large.resize(n);
        // Row 559: resizing keeps the newest logical suffix, in reverse order.
        require(small.size() == large.size(), "559 size");
        for (std::size_t i = 0; i < small.size(); ++i)
            same(small[i], large[i], "559 resize");
        if (n > standalone_pages * chunk) backed(small, standalone_pages, "559 residency");
        small.push_front(-0.0);
        large.push_front(-0.0);
    }
    // D6: resize must not rotate or retire the checkpoint's slots.
    same(checkpoint[count - 1], 3.0, "559 checkpoint");
}

template<class Window, class Values, class Bars>
void call_history(Values values, Bars bars, const char* value_row, const char* bar_row) {
    constexpr auto count = run_pages * chunk + 1;
    const auto pages = run_window_pages();
    Window small(0, {pages}), large(0, {4 * run_pages});
    for (std::size_t i = 0; i < count + 2; ++i) {
        const auto sample = [i](Window& w) {
            const double value = i == 0 ? 10.0 : static_cast<double>(i % 7);
            return w.sample(value, count, 1, true, true);
        };
        const auto a = sample(small), b = sample(large);
        same(a.value, b.value, value_row);
        // D6: rescan must return the same bar index on a tie.
        require(a.bars_back == b.bars_back, bar_row);
    }
    backed(small.*member(values), run_pages, value_row);
    backed(small.*member(bars), run_pages, bar_row);
    // Rows 560–563: the value and index windows share the single run allowance.
    backed(small, run_pages, value_row);
}

void fixed_extreme() {
    constexpr int span = static_cast<int>(run_pages * chunk);
    const auto pages = run_window_pages();
    ta::ExtremeRing small(span, {pages}), large(span, {2 * run_pages});
    for (int i = 0; i <= span; ++i) {
        const auto a = small.update(i == 0 ? 9.0 : 2.0, true, true);
        const auto b = large.update(i == 0 ? 9.0 : 2.0, true, true);
        same(a.value, b.value, "564 extreme");
        // D6: preserve the oldest tied bar selected by the rescan.
        require(a.bars_back == b.bars_back, "564 offset");
    }
    backed(small, run_pages, "564 ring");
}

template<class Make>
auto make_window(std::size_t pages, Make make) {
    WindowCacheScope scope({pages});
    return make();
}

template<class T>
double step(T& w, double x, bool replace) {
    if constexpr (std::is_same_v<T, ta::VWMA> || std::is_same_v<T, ta::MFI>) {
        const double volume = replace ? 5.25 : 7.75;
        return replace ? w.recompute(x, volume) : w.compute(x, volume);
    } else if constexpr (std::is_same_v<T, ta::Change>) {
        return replace ? w.recompute(x, length) : w.compute(x, length);
    } else {
        return replace ? w.recompute(x) : w.compute(x);
    }
}

template<class Make, class Observe>
void exercise(const char* row, Make make, Observe observe) {
    // Memory rule: one line versus a budget large enough for all the work arrays.
    auto small = make_window(1, make);
    auto large = make_window(16, make);
    for (int i = 0; i < length + 3; ++i) {
        const double x = i % 5 == 0 ? -0.0 : static_cast<double>(i % 2); // tied zeros span the median
        same(step(small, x, false), step(large, x, false), row);
        if (i == length - 1) {
            observe(small);
            if constexpr (std::is_same_v<decltype(small), ta::EMA>) {
                same(small.recompute(na<double>()), large.recompute(na<double>()), row);
                same(small.recompute(0.125), large.recompute(0.125), row);
            }
        }
    }
    auto copy = small;
    for (double x : {na<double>(), 17.25, -0.0}) {
        same(step(small, x, true), step(large, x, true), row);
    }
    same(step(copy, -0.0, true), step(large, -0.0, true), row);
}

template<class Make>
void samples(const char* row, Make make) {
    exercise(row, make, [row](const auto& w) {
        // Memory rule: even a lookback only five samples past a page must spill.
        backed(w, 1, row);
    });
}

void order_statistics() {
    exercise("567/568 median", [] { return ta::Median(length); }, [](const auto& w) {
        // Rows 567/568: simultaneous input and sorting work are both bounded.
        backed(w.*member(MedianSamples{}), 1, "567 median samples");
        // Row 568: with the only page assigned to input the work cache bypasses.
        backed(w.*member(MedianWork{}), 0, "568 median work");
    });
    exercise("569/570 mode", [] { return ta::Mode(length); }, [](const auto& w) {
        // Rows 569/570: the frequency table can exceed two slots per sample.
        backed(w.*member(ModeSamples{}), 1, "569 mode samples");
        // Row 570: no second allowance for the count table.
        backed(w.*member(Counts{}), 0, "570 frequency table");
    });
}

void averages() {
    samples("571 window sum", [] { return ta::SMA(length); });
    auto sum = make_window(1, [] { return KahanWindowSum(length); });
    KahanWindowSum replay(length);
    for (int i = 1; i <= length; ++i) {
        sum.push(i);
        replay.push(i);
    }
    sum.push(0.25);
    sum.unpush();
    // Row 571, D6: undo must restore the same oldest value as a fresh replay.
    same(sum.push(0.5), replay.push(0.5), "571 spill undo eviction");
    samples("572 seed", [] { return ta::EMA(length, ta::EmaSeeding::SimpleAverage); });
    constexpr int span = static_cast<int>(run_pages * chunk + 1);
    const auto pages = run_window_pages();
    ta::WMA small(span, {pages}), large(span, {2 * run_pages});
    for (int i = 0; i <= span; ++i) {
        same(small.compute(i), large.compute(i), "573 weighted mean");
    }
    backed(small, run_pages, "573 weights ring");
    exercise("574/575 VWMA", [] { return ta::VWMA(length); }, [](const auto& w) {
        // Rows 574/575: both members of every source/volume pair are charged.
        backed(w.*member(Products{}), 1, "574 products");
        // Row 575: the sole line belongs to the products.
        backed(w.*member(Volumes{}), 0, "575 volumes");
    });
    exercise("576/577 ALMA", [] { return ta::ALMA(length); }, [](const auto& w) {
        // Rows 576/577: precomputed coefficients must fit alongside live samples.
        backed(w.*member(Weights{}), 0, "576 weights");
        // Row 577: the samples retain at most the sole line.
        backed(w.*member(AlmaSamples{}), 1, "577 samples");
    });
}

void ranking() {
    exercise("588/589/590 RCI", [] { return ta::RCI(length); }, [](const auto& w) {
        // Rows 588–590: measure price input, sorted indices and ranks separately.
        backed(w.*member(RankInput{}), 1, "588 input");
        // Row 589: no additional resident line for the permutation.
        backed(w.*member(Permutation{}), 0, "589 permutation");
        // Row 590: no additional resident line for ranks.
        backed(w.*member(Ranks{}), 0, "590 ranks");
    });
}

void positive_flow() {
    const auto pages = run_window_pages();
    auto small = make_window(pages, [] { return ta::MFI(run_pages * chunk + 1); });
    // Row 591: the first write already selects backing for the full logical ring.
    small.compute(7.0, 3.0);
    backed(small.*member(PositiveFlow{}), run_pages, "591 finite run");
    exercise("591 MFI", [] { return ta::MFI(length); }, [](const auto& w) {
        // Row 591: exercise the seeded result and replacement at a smaller budget.
        backed(w.*member(PositiveFlow{}), 1, "591 positive flow");
    });
}
} // namespace

int main() {
    shared_collections();
    owning_charges();
    host_serialization();
    unspecialized_host();
    shared_object_history();
    typed_pages();
    text_history();
    resize_history();
    call_history<detail::ExtremeCallWindow>(CallValues{}, CallBars{}, "560 value", "561 bar");
    call_history<detail::SeriesCallWindow>(SeriesValues{}, SeriesBars{}, "562 value", "563 bar");
    fixed_extreme();
    samples("565 pivot high", [] { return ta::PivotHigh(length - 2, 1); });
    samples("566 pivot low", [] { return ta::PivotLow(length - 2, 1); });
    order_statistics();
    averages();
    samples("579 unbiased", [] { return ta::StdDev(length, false); });
    samples("580 variance", [] { return ta::Variance(length); });
    samples("581 deviation", [] { return ta::Dev(length); });
    samples("582 lag", [] { return ta::Change(1); });
    samples("583 momentum", [] { return ta::Mom(length); });
    samples("584 rate", [] { return ta::ROC(length); });
    // expectation corrected: rows 585/586 spill -> own no storage, because rising and
    // falling keep a count and the value before it, whatever the length.
    static_assert(std::is_trivially_copyable_v<ta::Rising> &&
                  std::is_trivially_copyable_v<ta::Falling>);
    samples("587 CCI", [] { return ta::CCI(length); });
    ranking();
    positive_flow();
}
