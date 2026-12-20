#pragma once

#include <cstddef>
#include <cstdint>

namespace pineforge::detail {
struct TextExtent { std::size_t offset, length; };

struct ActionRow {
    std::uint64_t sequence;
    std::int64_t timestamp;
    std::int32_t bar;
    bool entry, long_side;
    double quantity, price;
    TextExtent id, comment;
    std::uint64_t incarnation;
    std::size_t trade;
};

struct OutputEventRow {
    std::uint64_t sequence;
    std::int32_t output, bar;
    std::int64_t open, close;
    std::uint32_t ordinal, phase, confirmed;
    double value;
    std::uint64_t hash;
    bool present;
    TextExtent text;
};
} // namespace pineforge::detail
