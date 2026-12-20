// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/order_machine.hpp>
#include <pineforge/native_order.hpp>
#include "../optional_window.hpp"

#include <exception>
#include <sys/mman.h>

namespace pineforge::source::memlink_a {
namespace store = order_machine::storage;

// A standing-order reader can retain string_views and wish pointers across
// other reads. Lend it file addresses, never pointers into a replaceable
// decode buffer. The next append ends that borrow. As for report rows, the
// extent is virtual; release touched pages without invalidating addresses.
class BorrowedBytes {
    using File = ::pineforge::detail::ScratchFile;
    File file_{File::IoRaiser::auxiliary};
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
        : prefix_(::pineforge::detail::optional_window<char>(bytes)) {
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
            if (prefix_) {
                if (end_) file_.write(0, prefix_.get(), end_);
                prefix_.reset();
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
        if (view_) ::madvise(view_, end_, MADV_DONTNEED);
    }
};

class Texts {
    BorrowedBytes& bytes_;
    store::Rows<store::Text> rows_;
public:
    Texts(BorrowedBytes& bytes, const store::Shared& pool) : bytes_(bytes), rows_(pool) {
        rows_.push_back({});
    }
    void push_back(std::string_view text) { rows_.push_back(bytes_.save(text)); }
    const store::Rows<store::Text>& rows() const { return rows_; }
    void restore(store::Rows<store::Text> rows) { rows_ = std::move(rows); }
    std::size_t size() const { return rows_.size(); }
    std::string_view operator[](std::size_t i) const {
        bytes_.release_pages();
        return bytes_.get(rows_[i]);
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
    static store::Text save(store::Pool& pool, const native_order::CommandEvent& event) {
        const auto source = native_order::encode_journal_record(event);
        if (source.size() > std::numeric_limits<std::size_t>::max())
            throw ::pineforge::detail::ScratchIoError(EFBIG, "order link event");
        const auto size = static_cast<std::size_t>(source.size());
        const auto start = pool.allocate(size);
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
};

class Accepted {
    using Ticket = order_machine::Ticket;
    struct Record { Ticket incarnation; store::Text definition; };
    using Table = store::Index<Record>;
    Table places_, legs_;
    store::Index<Ticket> turns_;
    // Last published queue length less known departures. The second
    // count includes parents and deferred covers, less delivered parents;
    // a cancellation can only shrink that old set, never replenish it.
    std::size_t queued_ = 0, paired_ = 0;
    // Ticket frontier after reserving children (zero to recheck legs).
    Ticket through_ = 0;
    std::uint64_t revision_ = 0;

    void put(Table& table, Ticket place, const Record& record) {
        table.set(place, record);
        turns_.set(record.incarnation, place);
    }
    // A group can withdraw another order without a call under its id.
    // Mark live reverse links with the unused place zero, then unlink
    // only the missing tickets. Neither pass allocates another table.
    template<class Visit>
    void reconcile(Table& table, Visit visit) {
        if (table.empty()) return;
        visit([&](Ticket place) {
            if (auto record = table.find(place)) turns_.update(record->incarnation, 0);
        });
        table.erase_if([&](Ticket place) {
            const auto key = table.at(place).incarnation;
            if (!turns_.at(key)) {
                turns_.update(key, place);
                return false;
            }
            turns_.erase(key);
            return true;
        });
    }
    native_order::DefinitionRef read(const Record& record) const {
        return EventSource(*places_.pool(), record.definition).load<native_order::AcceptedEvent>().definition;
    }
public:
    explicit Accepted(const store::Shared& pool) : places_(pool), legs_(pool), turns_(pool) {}
    bool count(Ticket place) const { return places_.count(place) || legs_.count(place); }
    bool contains(Ticket incarnation) const { return turns_.count(incarnation); }
    Ticket incarnation(Ticket place) const {
        if (auto record = places_.find(place)) return record->incarnation;
        if (auto record = legs_.find(place)) return record->incarnation;
        return place;
    }
    void set(Ticket place, const native_order::DefinitionRef& definition) {
        const auto bytes = EventSource::save(*places_.pool(),
            native_order::AcceptedEvent{definition->birth.acceptance_ordinal, definition});
        auto& table = std::holds_alternative<native_order::WaitForApplied>(definition->request.owner)
            ? legs_ : places_;
        put(table, place, {definition->handle.incarnation, bytes});
    }
    void retire(const order_machine::Machine& machine, Ticket previous, std::size_t added) {
        const auto before = machine.orders().size() - added;
        if (before != queued_ || (previous != through_ && machine.has_waiting_call())) {
            reconcile(places_, [&](auto mark) {
                for (const auto& order : machine.orders())
                    if (!order.margin && !order.close) mark(order.place);
            });
        }
        // An amendment or moving trail can give a working leg a new
        // place without editing the queue. A cancellation can also
        // retire a leg without issuing a ticket or removing a parent.
        if (revision_ != machine.order_revision() || machine.state().tail - through_ != added) {
            reconcile(legs_, [&](auto mark) {
                for (const auto& lot : machine.lots())
                    for (const auto& exit : lot.exits)
                        for (const auto& leg : exit.work) mark(leg.place);
            });
        }
        queued_ = machine.orders().size();
        revision_ = machine.order_revision();
    }
    std::size_t parents() const { return places_.size(); }
    bool lost_pairs(std::size_t old_parents, std::size_t old_covers) const {
        return paired_ != old_parents + old_covers;
    }
    void published(Ticket tail, std::size_t covers) {
        through_ = tail;
        paired_ = places_.size() + covers;
    }
    void cancelled() {
        if (!legs_.empty()) through_ = 0;
    }
    void requeue(Ticket old, Ticket place) {
        auto& table = places_.count(old) ? places_ : legs_;
        if (auto record = table.find(old)) {
            table.erase(old);
            put(table, place, *record);
        }
    }
    void filled(const order_machine::Fill& fill) {
        // An exit fill can remove its siblings or spend another lot
        // without changing either the plain queue or the ticket tail.
        if (fill.owner || !fill.taken.empty()) through_ = 0;
        if (fill.owner) {
            if (const auto record = legs_.find(fill.place)) {
                turns_.erase(record->incarnation);
                legs_.erase(fill.place);
            }
        } else if (const auto record = places_.find(fill.place)) {
            erase(fill.place, *record);
            // Fill delivery erases this parent's waiting children itself.
            --paired_;
        }
    }
    native_order::DefinitionRef take(Ticket place) {
        const auto record = places_.find(place);
        if (!record) return {};
        auto value = read(*record);
        erase(place, *record);
        return value;
    }
    native_order::DefinitionRef child(Ticket place) const {
        if (const auto record = legs_.find(place)) return read(*record);
        if (const auto turn = turns_.find(place)) return read(legs_.at(*turn));
        return {};
    }
private:
    void erase(Ticket place, const Record& record) {
        turns_.erase(record.incarnation);
        places_.erase(place);
        --queued_;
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
