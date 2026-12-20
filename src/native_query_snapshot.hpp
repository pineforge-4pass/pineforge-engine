#pragma once

#include <pineforge/detail/scratch_array.hpp>
#include <pineforge/pineforge.h>
#include <cstring>
#include <string_view>

namespace pineforge::detail {

// C count/get is a snapshot, not a cursor over a book which may since have
// changed. Size both extents before publishing either. No row of the native
// book, or pointer into its decode window, survives the callback.
template<class Row>
class NativeQuerySnapshot {
    ScratchArray<Row> rows_;
    ScratchArray<char> text_;
public:
    template<class Walk>
    void capture(std::size_t bytes, Walk walk, const char* Row::*label, const char* Row::*comment) {
        std::size_t count = 0, length = 0;
        walk([&](const Row&, std::string_view a, std::string_view b) {
            if (count == std::numeric_limits<std::size_t>::max())
                throw std::length_error("native query row count");
            ++count;
            for (auto s : {a, b}) {
                if (s.size() >= std::numeric_limits<std::size_t>::max() - length)
                    throw std::length_error("native query text extent");
                length += s.size() + 1;
            }
        });
        ScratchArray<Row> rows(count, bytes);
        ScratchArray<char> text(length, bytes - rows.resident_bytes());
        std::size_t i = 0, offset = 0;
        const auto copy = [&](std::string_view s) {
            if (s.size() >= length - offset) throw std::logic_error("native query grew");
            char* dest = text.data() + offset;
            if (!s.empty()) std::memcpy(dest, s.data(), s.size());
            dest[s.size()] = '\0';
            offset += s.size() + 1;
            return dest;
        };
        walk([&](Row row, std::string_view a, std::string_view b) {
            if (i == count) throw std::logic_error("native query grew");
            row.*label = copy(a);
            row.*comment = copy(b);
            rows[i++] = row;
        });
        if (i != count || offset != length) throw std::logic_error("native query shrank");
        rows.discard_pages();
        text.discard_pages();
        rows_.swap(rows);
        text_.swap(text);
    }
    std::size_t size() const noexcept { return rows_.size(); }
    const Row& operator[](std::size_t i) const noexcept { return rows_[i]; }
    std::size_t resident_bytes() const noexcept {
        return rows_.resident_bytes() + text_.resident_bytes();
    }
};
} // namespace pineforge::detail
