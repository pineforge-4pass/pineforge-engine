// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/detail/mapped_pages.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/native_order.hpp>
#include "../optional_window.hpp"

#include <exception>

namespace pineforge::source::memlink_a {
namespace store = order_machine::storage;

// A standing-order reader can retain string_views and wish pointers across
// other reads. Lend it file addresses, never pointers into a replaceable
// decode buffer. The next append ends that borrow. As for report rows, the
// extent is virtual; release touched pages without invalidating addresses.
class BorrowedBytes {
    using File = ::pineforge::detail::ScratchFile;
    File file_{File::IoRaiser::auxiliary};
    ::pineforge::detail::StoreLease lease_;
    ::pineforge::detail::OptionalWindow<char> prefix_;
    std::size_t end_ = 0;
    mutable char* view_ = nullptr;

    void unmap() {
        if (view_) ::munmap(std::exchange(view_, nullptr), end_);
    }
    char* data() const {
        if (prefix_) return prefix_.get();
        if (!view_) view_ = static_cast<char*>(file_.map_report_rows(end_));
        return view_;
    }
public:
    BorrowedBytes(std::size_t bytes, const std::string& directory, ScratchIoPolicy io)
        : prefix_(::pineforge::detail::optional_window<char>(
              lease_.resize(::pineforge::detail::Store::notes, bytes))) {
        if (!prefix_) lease_.reset();
        file_.bound_cache();
        file_.set_directory(directory);
        file_.set_scratch_io_policy(io);
    }
    ~BorrowedBytes() { unmap(); }
    std::size_t resident_bytes() const noexcept {
        return prefix_ ? prefix_.get_deleter().count : 0;
    }
    // Preserve offsets (including aligned wishes) without keeping a pointer
    // into the old host. The pool belongs to the saved note rows as well.
    store::Text snapshot(store::Pool& pool) const {
        const auto start = pool.allocate(end_);
        for (std::size_t at = 0; at < end_;) {
            const auto n = std::min<std::size_t>(4096, end_ - at);
            pool.write(start + at, data() + at, n);
            at += n;
        }
        release_pages();
        return {start, end_};
    }
    void restore(const store::Pool& pool, store::Text saved) {
        unmap();
        end_ = 0;
        std::array<char, 4096> block;
        while (end_ < saved.size) {
            const auto n = std::min(block.size(), saved.size - end_);
            pool.read(saved.offset + end_, block.data(), n);
            save(std::string_view(block.data(), n));
        }
    }
    store::Text save(std::string_view value, std::size_t align = 1) {
        if (value.empty()) return {};
        const auto padding = (align - end_ % align) % align;
        File::check_extent(end_, padding);
        const auto start = end_ + padding;
        File::check_extent(start, value.size());
        if (start + value.size() <= resident_bytes()) {
            std::memcpy(prefix_.get() + start, value.data(), value.size());
        } else {
            unmap();
            file_.open("order-link-views");
            file_.attribute(::pineforge::detail::Store::notes);
            if (prefix_) {
                if (end_) file_.write(0, prefix_.get(), end_);
                prefix_.reset();
                lease_.reset();
            }
            file_.write(start, value.data(), value.size());
        }
        end_ = start + value.size();
        return {start, value.size()};
    }
    std::string_view get(store::Text text, std::string* local = nullptr) const {
        if (!text.size) return "";
        // Only a borrow that outlives the reader needs a stable mapping.
        // After spill, read a transient label by offset, not by mapping
        // every earlier label again after each append.
        if (local && !prefix_) {
            local->resize(text.size);
            file_.read(text.offset, local->data(), text.size);
            return *local;
        }
        return {data() + text.offset, text.size};
    }
    store::Text save(const QuantityIntent& wish) {
        static_assert(std::is_trivially_copyable_v<QuantityIntent>);
        return save({reinterpret_cast<const char*>(&wish), sizeof(wish)}, alignof(QuantityIntent));
    }
    const QuantityIntent* wish(store::Text where, const QuantityIntent& value) const {
        return ::new (data() + where.offset) QuantityIntent(value);
    }
    void release_pages() const noexcept {
        if (view_) ::pineforge::detail::give_back_pages(view_, end_);
    }
};

// Each key has one address, in first-use order. Use the same allocation
// for the hash buckets: the bucket in slot i need not name key i.
class TextNumbers {
    struct Slot {
        store::Text key;
        std::size_t hash = 0, ref = 0; // zero ends the probe
    };
    store::Rows<Slot> slots_;
    std::size_t count_ = 0;

    static std::size_t vacant(const store::Rows<Slot>& slots, std::size_t hash) {
        const auto mask = slots.size() - 1;
        auto i = hash & mask;
        while (slots[i].ref) i = (i + 1) & mask;
        return i;
    }
    void grow() {
        const auto n = slots_.size();
        // A leg keeps the number of its comment in 32 bits.
        if (n > std::numeric_limits<std::uint32_t>::max() / 2)
            throw coded<std::length_error>(RunFailureCode::engine_invariant, {},
                                           "comment index capacity exhausted");
        store::Rows<Slot> next(slots_.pool());
        const auto capacity = n ? 2 * n : 8;
        next.reserve(capacity);
        for (std::size_t i = 0; i < count_; ++i) next.push_back({slots_[i].key});
        next.resize(capacity);
        for (const auto& old : slots_) {
            if (!old.ref) continue;
            const auto i = vacant(next, old.hash);
            next.set(i, {next[i].key, old.hash, old.ref});
        }
        slots_ = std::move(next);
    }
public:
    explicit TextNumbers(const store::Shared& pool) : slots_(pool) {}
    std::size_t size() const { return count_ + 1; } // empty text is implicit
    store::Text at(std::size_t ref) const {
        if (ref > count_)
            throw coded<std::out_of_range>(RunFailureCode::engine_invariant, {}, "order row");
        return ref ? slots_[ref - 1].key : store::Text{};
    }
    std::size_t intern(BorrowedBytes& bytes, std::string_view value) {
        if (value.empty()) return 0;
        const auto hash = std::hash<std::string_view>{}(value);
        if (slots_.empty()) grow();
        auto mask = slots_.size() - 1;
        auto i = hash & mask;
        for (;; i = (i + 1) & mask) {
            const auto slot = slots_[i];
            if (!slot.ref) break;
            if (slot.hash != hash) continue;
            std::string local;
            if (bytes.get(at(slot.ref), &local) == value) return slot.ref;
        }
        if (count_ >= slots_.size() - slots_.size() / 4) {
            grow();
            i = vacant(slots_, hash);
        }
        // The key and its bucket can share a slot. Read the bucket after
        // writing the key so neither half overwrites the other.
        auto row = slots_[count_];
        row.key = bytes.save(value);
        slots_.set(count_, row);
        slots_.set(i, {slots_[i].key, hash, count_ + 1});
        return ++count_;
    }
};

class Texts {
    BorrowedBytes& bytes_;
    const TextNumbers& numbers_;
public:
    Texts(BorrowedBytes& bytes, const TextNumbers& numbers) : bytes_(bytes), numbers_(numbers) {}
    std::size_t size() const { return numbers_.size(); }
    std::string_view operator[](std::size_t i) const {
        bytes_.release_pages();
        // The upper half of a leg's number names no text.
        return bytes_.get(numbers_.at(static_cast<std::uint32_t>(i)));
    }
    std::string_view at(std::size_t i) const { return (*this)[i]; }
};

// Use the native journal's existing wire format. An index stores a byte
// range, so moving an order to a new turn or carrying it into the next
// publication never needs another copy of its definition.
class EventSource final : public ::pineforge::detail::ScratchByteSource {
    const store::Pool& pool_;
    store::Text record_;
    mutable std::exception_ptr error_;
    using Status = ::pineforge::detail::ScratchStatus;
public:
    EventSource(const store::Pool& pool, store::Text record) : pool_(pool), record_(record) {}
    std::uint64_t size() const noexcept override { return record_.size; }
    Status read(std::uint64_t offset, ::pineforge::detail::ScratchBuffer to) const noexcept override {
        if (offset > size() || to.size > size() - offset) return Status::corrupt;
        try {
            pool_.read(record_.offset + offset, to.data, to.size);
            return Status::ok;
        } catch (...) {
            error_ = std::current_exception();
            return Status::io_error;
        }
    }
    template<class Event>
    Event load() const {
        std::array<std::byte, 4096> page;
        native_order::CommandEvent event;
        const auto status = native_order::decode_journal_record(*this, {page.data(), page.size()}, event);
        if (error_) std::rethrow_exception(error_);
        if (status != Status::ok || !std::holds_alternative<Event>(event))
            throw ::pineforge::detail::ScratchIoError(EIO, "order link event");
        return std::get<Event>(std::move(event));
    }
    static store::Text save(store::Pool& pool, const native_order::CommandEvent& event,
                            store::Text& room) {
        const auto source = native_order::encode_journal_record(event);
        if (source.size() > std::numeric_limits<std::size_t>::max())
            throw ::pineforge::detail::ScratchIoError(EFBIG, "order link event");
        const auto size = static_cast<std::size_t>(source.size());
        if (size > room.size) {
            const auto capacity = std::max(size, room.size * 2);
            room = {pool.allocate(capacity), capacity};
        }
        const auto start = room.offset;
        std::array<std::byte, 4096> page;
        for (std::size_t i = 0; i < size;) {
            const auto n = std::min(page.size(), size - i);
            if (source.read(i, {page.data(), n}) != Status::ok)
                throw ::pineforge::detail::ScratchIoError(EIO, "order link event");
            pool.write(start + i, page.data(), n);
            i += n;
        }
        return {start, size};
    }
    static store::Text save(store::Pool& pool, const native_order::CommandEvent& event) {
        store::Text room;
        return save(pool, event, room);
    }
};

class Accepted {
    using Ticket = order_machine::Ticket;
public:
    // The place can move. The ticket, price and quantities belong to
    // the call, including the rounding of its signed units.
    struct Record {
        Ticket place = 0, incarnation = 0;
        native_order::RunIdentity run;
        native_order::Birth birth;
        native_order::Trigger trigger;
        native_order::TriggerAnchor anchor;
        order_machine::Steps steps = 0;
        double signed_units = 0;
        Ticket call = 0, parent = 0, cover = 0;
        std::size_t index = 0, note = 0, text = 0;

        std::shared_ptr<native_order::RequestDefinition> definition(
                std::string_view label, std::string_view comment) const {
            using namespace native_order;
            auto value = std::make_shared<RequestDefinition>();
            value->handle = {run, incarnation};
            value->birth = birth;
            auto& request = value->request;
            request.label = label;
            request.comment = comment;
            request.call_ordinal = call;
            request.trigger = trigger;
            request.anchor = anchor;
            if (parent) {
                request.intent = HostSized{HostSizedKind::Close, std::nullopt};
                request.owner = WaitForApplied{{run, parent}, NativeArmVisibility::PendingUntilArmed,
                                              NativeArmFirstMatch::AfterArmPrint, NativeArmScope::Book};
                request.group = Member{cover, -1 - static_cast<std::int64_t>(index), GroupEffect::Reduce};
            } else {
                request.intent = Transact{signed_units};
            }
            return value;
        }
    };
private:
    // Ticket zero ends a probe. Row zero marks a deleted key.
    struct Index {
        struct Slot { Ticket key = 0; std::size_t row = 0; };
        store::Rows<Slot> slots;
        explicit Index(const store::Shared& pool) : slots(pool) {}
        std::pair<std::size_t, std::size_t> locate(Ticket key) const {
            const auto mask = slots.size() - 1;
            for (auto i = (key * 0x9e3779b97f4a7c15ULL) & mask;; i = (i + 1) & mask) {
                const auto slot = slots[i];
                if (!slot.key || slot.key == key) return {i, slot.row};
            }
        }
        std::size_t find(Ticket key) const {
            return slots.empty() ? 0 : locate(key).second;
        }
        void set(Ticket key, std::size_t row) { slots.set(locate(key).first, {key, row}); }
        void reset(std::size_t n) {
            slots.clear();
            slots.resize(n);
        }
    };
    struct Table {
        store::Rows<Record> rows;
        Index places, turns;
        std::size_t removed = 0;

        explicit Table(const store::Shared& pool) : rows(pool), places(pool), turns(pool) {}
        // Names are immutable. A snapshot owns its rows and both indexes.
        Table(const Table& other) : rows(other.rows), places(rows.pool()), turns(rows.pool()) {
            if (!rows.empty()) rebuild(other.places.slots.size());
        }
        Table(Table&&) noexcept = default;
        Table& operator=(Table&&) noexcept = default;
        Table& operator=(const Table& other) {
            if (this != &other) *this = Table(other);
            return *this;
        }
        void link(std::size_t i, const Record& row) {
            places.set(row.place, i + 1);
            turns.set(row.incarnation, i + 1);
        }
        void rebuild(std::size_t n) {
            places.reset(n);
            turns.reset(n);
            for (std::size_t i = 0; i < rows.size(); ++i) link(i, rows[i]);
            removed = 0;
        }
        void prepare() {
            const auto n = places.slots.size();
            // Erasing, moving or replacing a row leaves at most one old key
            // per index. Always leave a free bucket to end a probe.
            if (!n) rebuild(8);
            else if (rows.size() + removed >= n - n / 4)
                rebuild(rows.size() < n / 2 ? n : n * 2);
        }
        void set(const Record& row) {
            const auto n = places.find(row.place);
            const auto old = n ? rows[n - 1].incarnation : 0;
            if (n && old == row.incarnation) {
                rows.set(n - 1, row);
                return;
            }
            prepare();
            if (n) {
                turns.set(old, 0);
                ++removed;
            }
            if (n) rows.set(n - 1, row);
            else rows.push_back(row);
            link(n ? n - 1 : rows.size() - 1, row);
        }
        void erase(std::size_t i) {
            const auto old = rows[i];
            places.set(old.place, 0);
            turns.set(old.incarnation, 0);
            ++removed;
            if (i + 1 != rows.size()) {
                const auto last = rows.back();
                rows.set(i, last);
                link(i, last);
            }
            rows.pop_back();
        }
    };
    Table parents_, legs_;
    // Last published queue length less known departures. The second
    // count includes parents and deferred covers, less delivered parents;
    // a cancellation can only shrink that old set, never replenish it.
    std::size_t queued_ = 0, paired_ = 0;
    // Ticket frontier after reserving children (zero to recheck legs).
    Ticket through_ = 0;
    std::uint64_t revision_ = 0;

    // A group can withdraw another order without a call under its id.
    // Mark live reverse links with zero. Walk backwards so an erase can
    // only move a row whose link has already been restored.
    template<class Visit>
    void reconcile(Table& table, Visit visit) {
        if (table.rows.empty()) return;
        visit([&](Ticket place) {
            if (auto n = table.places.find(place)) table.turns.set(table.rows[n - 1].incarnation, 0);
        });
        for (auto n = table.rows.size(); n; --n) {
            const auto key = table.rows[n - 1].incarnation;
            if (table.turns.find(key)) table.erase(n - 1);
            else table.turns.set(key, n);
        }
    }
    // A caller without a note table lends the two names directly.
    struct Names { store::Text label, comment; };
    std::shared_ptr<native_order::RequestDefinition> read(const Record& row) const {
        Names names{};
        const auto& pool = *parents_.rows.pool();
        if (row.note) pool.read(row.note - 1, &names, sizeof names);
        return row.definition(pool.load(names.label), pool.load(names.comment));
    }
public:
    explicit Accepted(const store::Shared& pool) : parents_(pool), legs_(pool) {}
    bool count(Ticket place) const { return parents_.places.find(place) || legs_.places.find(place); }
    bool contains(Ticket incarnation) const {
        return parents_.turns.find(incarnation) || legs_.turns.find(incarnation);
    }
    Ticket incarnation(Ticket place) const {
        if (auto n = parents_.places.find(place)) return parents_.rows[n - 1].incarnation;
        if (auto n = legs_.places.find(place)) return legs_.rows[n - 1].incarnation;
        return place;
    }
    // The units that a waiting order was placed with. Its turn can have less left.
    std::optional<double> placed_units(Ticket place) const {
        const auto n = parents_.places.find(place);
        return n ? std::optional{parents_.rows[n - 1].signed_units} : std::nullopt;
    }
    void set(const Record& row) {
        (row.parent ? legs_ : parents_).set(row);
    }
    void set(Ticket place, const native_order::DefinitionRef& definition) {
        auto& pool = *parents_.rows.pool();
        const auto& request = definition->request;
        std::size_t note = 0;
        if (!request.label.empty() || !request.comment.empty()) {
            const Names names{pool.save(request.label), pool.save(request.comment)};
            note = pool.allocate(sizeof names) + 1;
            pool.write(note - 1, &names, sizeof names);
        }
        set(place, definition, note, 0);
    }
    void set(Ticket place, const native_order::DefinitionRef& definition,
             std::size_t note, order_machine::Steps steps) {
        const auto& request = definition->request;
        Record row;
        row.place = place;
        row.incarnation = definition->handle.incarnation;
        row.run = definition->handle.run;
        row.birth = definition->birth;
        row.trigger = request.trigger;
        row.anchor = request.anchor;
        row.call = request.call_ordinal;
        row.note = note;
        row.steps = steps;
        if (const auto* owner = std::get_if<native_order::WaitForApplied>(&request.owner)) {
            row.parent = owner->parent.incarnation;
            const auto& member = std::get<native_order::Member>(request.group);
            row.cover = member.group;
            row.index = static_cast<std::size_t>(-1 - member.cohort);
        } else {
            row.signed_units = std::get<native_order::Transact>(request.intent).signed_units;
        }
        set(row);
    }
    // In the same book as at the last look no leg has moved, come or gone.
    // True if this one looks the legs up again.
    bool retire(const order_machine::Machine& machine, Ticket previous, std::size_t added,
                bool same_book = false) {
        const auto before = machine.orders().size() - added;
        if (before != queued_ || (previous != through_ && machine.has_waiting_call())) {
            reconcile(parents_, [&](auto mark) {
                for (const auto& order : machine.orders())
                    if (!order.margin && !order.close) mark(order.place);
            });
        }
        // An amendment or moving trail can give a working leg a new
        // place without editing the queue. A cancellation can also
        // retire a leg without issuing a ticket or removing a parent.
        const bool look = !same_book
            && (revision_ != machine.order_revision() || machine.state().tail - through_ != added);
        if (look) {
            reconcile(legs_, [&](auto mark) {
                for (const auto& lot : machine.lots())
                    for (const auto& exit : lot.exits)
                        for (const auto& leg : exit.work) mark(leg.place);
            });
        }
        queued_ = machine.orders().size();
        revision_ = machine.order_revision();
        return look;
    }
    std::size_t parents() const { return parents_.rows.size(); }
    bool lost_pairs(std::size_t old_parents, std::size_t old_covers) const {
        return paired_ != old_parents + old_covers;
    }
    void published(Ticket tail, std::size_t covers) {
        through_ = tail;
        paired_ = parents() + covers;
    }
    void cancelled() {
        if (!legs_.rows.empty()) through_ = 0;
    }
    void requeue(Ticket old, Ticket place) {
        for (auto* table : {&parents_, &legs_}) {
            const auto n = table->places.find(old);
            if (!n) continue;
            table->prepare();
            auto row = table->rows[n - 1];
            table->places.set(old, 0);
            ++table->removed;
            row.place = place;
            table->rows.set(n - 1, row);
            table->places.set(place, n);
            return;
        }
    }
    void filled(const order_machine::Fill& fill) {
        // An exit fill can remove its siblings or spend another lot
        // without changing either the plain queue or the ticket tail.
        if (fill.owner || !fill.taken.empty()) through_ = 0;
        if (fill.owner) {
            if (const auto n = legs_.places.find(fill.place)) legs_.erase(n - 1);
        } else if (const auto n = parents_.places.find(fill.place)) {
            parents_.erase(n - 1);
            --queued_;
            // Fill delivery erases this parent's waiting children itself.
            --paired_;
        }
    }
    template<class Read>
    native_order::DefinitionRef take(Ticket place, Read read) {
        const auto n = parents_.places.find(place);
        if (!n) return {};
        auto value = read(parents_.rows[n - 1]);
        parents_.erase(n - 1);
        --queued_;
        return value;
    }
    native_order::DefinitionRef take(Ticket place) {
        return take(place, [this](const Record& row) { return read(row); });
    }
    template<class Read>
    std::shared_ptr<native_order::RequestDefinition> child(Ticket place, Read read) const {
        if (const auto n = legs_.places.find(place)) return read(legs_.rows[n - 1]);
        if (const auto n = legs_.turns.find(place)) return read(legs_.rows[n - 1]);
        return {};
    }
    native_order::DefinitionRef child(Ticket place) const {
        return child(place, [this](const Record& row) { return read(row); });
    }
};

class Activations {
    using Range = store::Range<store::Text>;
    store::Index<Range> owners_;
public:
    explicit Activations(const store::Shared& pool) : owners_(pool) {}
    void add(order_machine::Ticket owner, native_order::ActivatedEvent event) {
        auto range = owners_.find(owner).value_or(Range{});
        auto& pool = *owners_.pool();
        range.append(pool, EventSource::save(pool, std::move(event)));
        owners_.set(owner, range);
    }
    template<class Emit>
    void deliver(order_machine::Ticket owner, Emit emit) {
        const auto range = owners_.find(owner);
        if (!range) return;
        owners_.erase(owner);
        auto& pool = *owners_.pool();
        for (std::size_t i = 0; i < range->count; ++i)
            emit(EventSource(pool, range->get(pool, i)).load<native_order::ActivatedEvent>());
    }
};
} // namespace pineforge::source::memlink_a
