// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/detail/mapped_pages.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/native_order.hpp>
#include "../optional_window.hpp"

#include <cassert>
#include <exception>

namespace pineforge::source::memlink_a {
namespace store = order_machine::storage;

// A standing-order reader can retain string_views and wish pointers across
// other reads. Lend it file addresses, never pointers into a replaceable
// decode buffer. The next append ends that borrow, and so does the start of the
// next calculation. As for report rows, the extent is virtual; release touched
// pages without invalidating addresses.
class BorrowedBytes {
    using File = ::pineforge::detail::ScratchFile;
    File file_{File::IoRaiser::auxiliary};
    const std::size_t window_;
    ::pineforge::detail::StoreLease lease_;
    ::pineforge::detail::OptionalWindow<char> prefix_;
    std::size_t end_ = 0;
    std::size_t kept_ = 0; // so much stood here when the letters were last written anew
    mutable char* view_ = nullptr;

    void take_window() noexcept {
        prefix_ = ::pineforge::detail::optional_window<char>(
            lease_.resize(::pineforge::detail::Store::notes, window_));
        if (!prefix_) lease_.reset();
    }
    void unmap() noexcept {
        if (view_) ::munmap(std::exchange(view_, nullptr), end_);
    }
    char* data() const {
        if (prefix_) return prefix_.get();
        if (!view_) view_ = static_cast<char*>(file_.map_report_rows(end_));
        return view_;
    }
public:
    BorrowedBytes(std::size_t bytes, const std::string& directory, ScratchIoPolicy io) : window_(bytes) {
        take_window();
        file_.bound_cache();
        file_.set_directory(directory);
        file_.set_scratch_io_policy(io);
    }
    ~BorrowedBytes() { unmap(); }
    std::size_t resident_bytes() const noexcept {
        return prefix_ ? prefix_.get_deleter().count : 0;
    }
    // Letters are only added. They are written anew once they have grown to twice what stood
    // here the last time and by the window more, as the rows of a pool.
    bool due() const noexcept {
        return end_ / 2 > kept_ && end_ - 2 * kept_ > std::max<std::size_t>(window_, 64 * 1024);
    }
    void settle() noexcept { kept_ = end_; }
    // Empty again, with its window, and the file gives its room back.
    void clear() noexcept {
        unmap();
        end_ = 0;
        file_.clear();
        if (!prefix_) take_window();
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

// Each key keeps its number as long as something uses it, and a number that
// nothing uses goes to another key. Use the same allocation for the hash
// buckets: the bucket in slot i need not name key i.
class TextNumbers {
    struct Slot {
        store::Text key; // without letters the number is free, and the offset is the next free one
        std::uint64_t digest = 0; // of the key's letters
        std::uint32_t hash = 0, ref = 0; // the bucket; zero ends the probe
    };
    store::Rows<Slot> slots_;
    std::size_t count_ = 0;
    std::size_t free_ = 0; // the first free number, 0 without one
    std::size_t made_ = 0;

    static std::uint32_t bucket(std::string_view value) {
        return static_cast<std::uint32_t>(std::hash<std::string_view>{}(value));
    }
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
        for (std::size_t i = 0; i < count_; ++i) next.push_back({slots_[i].key, slots_[i].digest});
        next.resize(capacity);
        for (const auto& old : slots_)
            if (old.ref) link(next, old.hash, old.ref);
        slots_ = std::move(next);
    }
    static void link(store::Rows<Slot>& slots, std::uint32_t hash, std::uint32_t ref) {
        const auto i = vacant(slots, hash);
        auto row = slots[i];
        row.hash = hash;
        row.ref = ref;
        slots.set(i, row);
    }
    void put(BorrowedBytes& bytes, std::size_t ref, std::string_view value) {
        auto row = slots_[ref - 1];
        row.key = bytes.save(value);
        BrokerStateHashSink letters;
        letters.s(value);
        row.digest = letters.h;
        // The key and its bucket can share a slot. Read the bucket after
        // writing the key so neither half overwrites the other.
        slots_.set(ref - 1, row);
        link(slots_, bucket(value), static_cast<std::uint32_t>(ref));
    }
public:
    explicit TextNumbers(const store::Shared& pool) : slots_(pool) {}
    std::size_t size() const { return count_ + 1; } // empty text is implicit
    std::size_t made() const { return made_; }      // how often a text got a number
    store::Text at(std::size_t ref) const {
        if (ref > count_)
            throw coded<std::out_of_range>(RunFailureCode::engine_invariant, {}, "order row");
        return ref ? slots_[ref - 1].key : store::Text{};
    }
    // The same for the same letters, whatever number they have.
    std::uint64_t digest(std::size_t ref) const { return ref ? slots_[ref - 1].digest : 0; }
    std::size_t intern(BorrowedBytes& bytes, std::string_view value) {
        if (value.empty()) return 0;
        const auto hash = bucket(value);
        if (slots_.empty()) grow();
        const auto mask = slots_.size() - 1;
        for (auto i = hash & mask;; i = (i + 1) & mask) {
            const auto slot = slots_[i];
            if (!slot.ref) break;
            if (slot.hash != hash) continue;
            std::string local;
            if (bytes.get(at(slot.ref), &local) == value) return slot.ref;
        }
        const auto reused = free_;
        if (!reused && count_ >= slots_.size() - slots_.size() / 4) grow();
        const auto next = reused ? static_cast<std::size_t>(slots_[reused - 1].key.offset) : 0;
        const auto ref = reused ? reused : count_ + 1;
        put(bytes, ref, value);
        if (reused) free_ = next;
        else ++count_;
        ++made_;
        return ref;
    }
    // Takes the letters of the used numbers into `room` and frees the others, the lowest first.
    template<class Used>
    void sweep(const BorrowedBytes& bytes, store::Pool& room, Used used) {
        free_ = 0;
        for (auto i = slots_.size(); i-- > 0;) {
            const auto key = slots_[i].key;
            Slot row;
            if (key.size && used(i + 1)) {
                std::string local;
                row.key = room.save(bytes.get(key, &local));
            } else if (i < count_) {
                row.key.offset = free_;
                free_ = i + 1;
            }
            slots_.set(i, row);
        }
    }
    // Puts them back behind a sweep. Each text has the number that it had.
    void fill(BorrowedBytes& bytes, const store::Pool& room) {
        for (std::size_t i = 0; i < count_; ++i)
            if (const auto key = slots_[i].key; key.size) put(bytes, i + 1, room.load(key));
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
    // Most scripts have a few rows, twenty for ten open trades with a limit and a stop each. Their keys
    // stand side by side and are looked through. Only more rows than that have the two indexes: these lie
    // in the pool, and to find out which rows are gone each row is taken out of one and put in again.
    struct Table {
        static constexpr std::size_t few = 32;
        struct Keys { Ticket place = 0, incarnation = 0; };
        store::Rows<Record> rows;
        std::array<Keys, few> keys{};
        Index places, turns;
        std::size_t removed = 0;

        explicit Table(const store::Shared& pool) : rows(pool), places(pool), turns(pool) {}
        // The same rows in another pool, with both indexes built anew.
        Table(const Table& other, const store::Shared& pool) : rows(other.rows, pool), places(pool), turns(pool) {
            std::size_t n = 8;
            while (rows.size() >= n - n / 4) n *= 2;
            rebuild(n);
        }
        Table(Table&&) noexcept = default;
        Table& operator=(Table&&) noexcept = default;
        bool indexed() const { return !places.slots.empty(); }
        // One more than the row at this place or with this incarnation, zero without one.
        std::size_t at(Ticket place) const { return find(places, &Keys::place, place); }
        std::size_t of(Ticket incarnation) const { return find(turns, &Keys::incarnation, incarnation); }
        std::size_t find(const Index& index, Ticket Keys::*key, Ticket value) const {
            if (indexed()) return index.find(value);
            for (std::size_t i = 0; i < rows.size(); ++i)
                if (keys[i].*key == value) return i + 1;
            return 0;
        }
        Ticket incarnation(std::size_t i) const {
            return indexed() ? rows[i].incarnation : keys[i].incarnation;
        }
        void link(std::size_t i, const Record& row) {
            if (!indexed()) {
                keys[i] = {row.place, row.incarnation};
                return;
            }
            places.set(row.place, i + 1);
            turns.set(row.incarnation, i + 1);
        }
        void rebuild(std::size_t n) {
            if (rows.size() < few) n = 0; // one more finds its place without an index
            places.reset(n);
            turns.reset(n);
            for (std::size_t i = 0; i < rows.size(); ++i) link(i, rows[i]);
            removed = 0;
        }
        void prepare() {
            const auto n = places.slots.size();
            // Erasing, moving or replacing a row leaves at most one old key
            // per index. Always leave a free bucket to end a probe.
            if (!n ? rows.size() == few : rows.size() + removed >= n - n / 4)
                rebuild(rows.size() < n / 2 ? n : std::max(n, few) * 2);
        }
        void set(const Record& row) {
            const auto n = at(row.place);
            const auto old = n ? incarnation(n - 1) : 0;
            if (n && old == row.incarnation) {
                rows.set(n - 1, row);
                return;
            }
            prepare();
            if (n && indexed()) {
                turns.set(old, 0);
                ++removed;
            }
            if (n) rows.set(n - 1, row);
            else rows.push_back(row);
            link(n ? n - 1 : rows.size() - 1, row);
        }
        void move(std::size_t i, Ticket place) {
            if (indexed()) prepare();
            auto row = rows[i];
            if (indexed()) {
                places.set(row.place, 0);
                ++removed;
            }
            row.place = place;
            rows.set(i, row);
            link(i, row);
        }
        void erase(std::size_t i) {
            if (indexed()) {
                const auto old = rows[i];
                places.set(old.place, 0);
                turns.set(old.incarnation, 0);
                ++removed;
            }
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
    // The last few accepted requests, as the journal has them. A script that moves its
    // order takes back one of these, and nothing has to be made from the row.
    std::array<native_order::DefinitionRef, 4> latest_;
    std::size_t written_ = 0;

    // Where this order's request stands. Zero asks for a free place.
    native_order::DefinitionRef* latest(Ticket incarnation) {
        for (auto& request : latest_)
            if ((request ? request->handle.incarnation : 0) == incarnation) return &request;
        return nullptr;
    }
    void keep(const native_order::DefinitionRef& request) {
        auto* place = latest(request->handle.incarnation);
        if (!place) place = latest(0);
        if (!place) place = &latest_[written_++ % latest_.size()];
        *place = request;
    }

    // A group can withdraw another order without a call under its id.
    // Mark live reverse links with zero. Walk backwards so an erase can
    // only move a row whose link has already been restored.
    template<class Visit>
    void reconcile(Table& table, Visit visit) {
        if (table.rows.empty()) return;
        if (!table.indexed()) {
            std::array<bool, Table::few> live{};
            visit([&](Ticket place) {
                if (auto n = table.at(place)) live[n - 1] = true;
            });
            for (auto n = table.rows.size(); n; --n)
                if (!live[n - 1]) table.erase(n - 1);
            return;
        }
        visit([&](Ticket place) {
            if (auto n = table.places.find(place)) table.turns.set(table.rows[n - 1].incarnation, 0);
        });
        for (auto n = table.rows.size(); n; --n) {
            const auto key = table.rows[n - 1].incarnation;
            if (table.turns.find(key)) table.erase(n - 1);
            else table.turns.set(key, n);
        }
    }
    // Is there an order in the book for every accepted leg?
    bool all_stand(const order_machine::Machine& machine) const {
        std::size_t standing = 0;
        for (const auto& lot : machine.lots())
            for (const auto& exit : lot.exits)
                for (const auto& leg : exit.work) standing += legs_.at(leg.place) != 0;
        return standing == legs_.rows.size();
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
    // The same rows in another pool. The names of a caller without a note table stay behind.
    Accepted(const Accepted& other, const store::Shared& pool)
        : parents_(other.parents_, pool), legs_(other.legs_, pool), queued_(other.queued_),
          paired_(other.paired_), through_(other.through_), revision_(other.revision_) {}
    bool count(Ticket place) const { return parents_.at(place) || legs_.at(place); }
    bool contains(Ticket incarnation) const { return parents_.of(incarnation) || legs_.of(incarnation); }
    Ticket incarnation(Ticket place) const {
        if (auto n = parents_.at(place)) return parents_.incarnation(n - 1);
        if (auto n = legs_.at(place)) return legs_.incarnation(n - 1);
        return place;
    }
    // The units that a waiting order was placed with. Its turn can have less left.
    std::optional<double> placed_units(Ticket place) const {
        const auto n = parents_.at(place);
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
            keep(definition);
        }
        set(row);
    }
    // Where no leg has left the book since the last look, every row still stands for one.
    // True if this one looks the legs up again.
    bool retire(const order_machine::Machine& machine, Ticket previous, std::size_t added,
                bool none_left = false) {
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
        const bool look = !none_left
            && (revision_ != machine.order_revision() || machine.state().tail - through_ != added);
        assert(!none_left || all_stand(machine));
        if (look) {
            order_action::count_work(&order_action::TradeWork::leg_looks, legs_.rows.size());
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
    // Every row, for the note and the text that it names.
    template<class Visit>
    void each(Visit visit) const {
        for (const auto* table : {&parents_, &legs_})
            for (const auto& row : table->rows) visit(row);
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
            const auto n = table->at(old);
            if (!n) continue;
            table->move(n - 1, place);
            return;
        }
    }
    void filled(const order_machine::Fill& fill) {
        // An exit fill can remove its siblings or spend another lot
        // without changing either the plain queue or the ticket tail.
        if (fill.owner || !fill.taken.empty()) through_ = 0;
        if (fill.owner) {
            if (const auto n = legs_.at(fill.place)) legs_.erase(n - 1);
        } else if (const auto n = parents_.at(fill.place)) {
            parents_.erase(n - 1);
            --queued_;
            // Fill delivery erases this parent's waiting children itself.
            --paired_;
        }
    }
    template<class Read>
    native_order::DefinitionRef take(Ticket place, Read read) {
        const auto n = parents_.at(place);
        if (!n) return {};
        auto* const request = latest(parents_.incarnation(n - 1));
        native_order::DefinitionRef value = request ? std::move(*request) : read(parents_.rows[n - 1]);
        parents_.erase(n - 1);
        --queued_;
        return value;
    }
    native_order::DefinitionRef take(Ticket place) {
        return take(place, [this](const Record& row) { return read(row); });
    }
    template<class Read>
    std::shared_ptr<native_order::RequestDefinition> child(Ticket place, Read read) const {
        if (const auto n = legs_.at(place)) return read(legs_.rows[n - 1]);
        if (const auto n = legs_.of(place)) return read(legs_.rows[n - 1]);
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
    // The events that still wait for their opening, in another pool.
    Activations(const Activations& other, const store::Shared& pool)
        : owners_(other.owners_, pool, [](const store::Pool& from, store::Pool& to, const Range& waiting) {
              Range events;
              for (std::size_t i = 0; i < waiting.count; ++i) {
                  const auto event = waiting.get(from, i);
                  const auto start = to.allocate(event.size);
                  to.copy(start, from, event.offset, event.size);
                  events.append(to, {start, event.size});
              }
              return events;
          }) {}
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
