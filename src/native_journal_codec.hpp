#pragma once
#include <pineforge/native_order.hpp>

namespace pineforge::native_order {
inline namespace native_order_v9 {
// The rows a run keeps in memory at most: requests, events, and events read back.
struct ResidentRows {
    static constexpr std::size_t book = 4096, events = 2048, decoded = 4 * 32;
};
struct PayloadCursor {
    using Kind = JournalPayloadPart::Kind;
    std::size_t bytes;
    void* context;
    JournalPayloadVisitor visitor;
    struct Cancelled {};
    void emit(const JournalPayloadPart& part) const {
        if (visitor && !visitor(context, part)) throw Cancelled{};
    }
    template<class Read>
    void text(Kind kind, std::uint64_t length, Read read) const {
        char buffer[4096];
        const auto capacity = std::clamp<std::size_t>(bytes, 1, sizeof(buffer));
        std::uint64_t offset = 0;
        do {
            const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(length - offset, capacity));
            if (!read(buffer, n)) return;
            emit({kind, offset, length, {buffer, n}});
            offset += n;
        } while (offset < length);
    }
    template<class Item>
    static constexpr Kind kind() {
        if constexpr (std::is_same_v<Item, RequestHandle>) return Kind::Opening;
        if constexpr (std::is_same_v<Item, EventId>) return Kind::Adjustment;
        return Kind::Incarnation;
    }
    template<class Item>
    void row(const Item& item, std::uint64_t i, std::uint64_t count) const {
        if constexpr (std::is_same_v<Item, std::uint64_t>) {
            emit({kind<Item>(), i, count, {}, 0, item});
        } else {
            const auto& key = item.run.session_key;
            const char* cursor = key.data();
            text(Kind::Session, key.size(), [&](char* p, std::size_t n) {
                std::copy_n(cursor, n, p);
                cursor += n;
                return true;
            });
            if constexpr (std::is_same_v<Item, RequestHandle>)
                emit({kind<Item>(), i, count, {}, item.run.run_number, item.incarnation});
            else emit({kind<Item>(), i, count, {}, item.run.run_number, item.ordinal});
        }
    }
};
detail::ScratchStatus visit_stored_payload(const detail::ScratchByteSource&,
    detail::ScratchBuffer, const PayloadCursor&);
// Validates each definition's own run and the framing without allocating decoded payloads.
detail::ScratchStatus scan_journal_record(const detail::ScratchByteSource&,
    detail::ScratchBuffer, const RunIdentity& run, std::uint64_t& ordinal) noexcept;
// The core records refused input as submitted. Only that inert request may
// contain undeclared enum numbers; executable definitions are always checked.
detail::ScratchStatus read_stored_journal_event(const detail::ScratchByteSource&,
    detail::ScratchBuffer, CommandEvent&, const SessionKey* session = nullptr);
}
}
