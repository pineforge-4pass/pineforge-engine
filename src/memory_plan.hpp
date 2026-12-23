// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/native_run_spec.hpp>

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// What one run holds outside its stores, counted before the run from the
// sizes of the engine's own records. Counting writes nothing to the host.
namespace pineforge::detail {

// The run that is asked about: its chart rows and its two timeframes.
struct MemoryRun {
    std::uint64_t bars = 0;
    std::string input_tf, script_tf;
};

// A bit of open_places names a place where the run can go above the count.
struct OpenPlace {
    static constexpr std::uint32_t covers = 1u << 0;        // more exit names than counted
    static constexpr std::uint32_t lot_exits = 1u << 1;     // the same names, once for every open lot
    static constexpr std::uint32_t session_texts = 1u << 2; // a session text with more windows than counted
    static constexpr std::uint32_t text_search = 1u << 3;   // a pattern longer than counted
    static constexpr std::uint32_t lots = 1u << 4;          // more open lots than position_bytes counts
    static constexpr std::uint32_t labels = 1u << 6;        // an id or comment longer than counted
    static constexpr std::uint32_t orders = 1u << 7;        // more waiting orders than order_bytes counts
    static constexpr std::uint32_t lists = 1u << 8;         // objects, lists or texts that list_bytes leaves out
};

struct MemoryParts {
    std::uint64_t fixed = 0, feed = 0, request = 0, position = 0, order = 0, script = 0, list = 0;
    std::uint32_t open = 0;
    // The counts a source host states for the kernel's own records.
    std::uint64_t lots = 0;        // open at one time
    std::uint64_t cuts = 0;        // fills that can each take a part of one lot; 0: not stated
    std::uint64_t made_exits = 0;  // exits in all beside those cuts
    std::uint64_t label_bytes = 0; // the longest id or comment
    std::optional<std::uint64_t> pattern_bytes; // the longest pattern of a search
    std::optional<std::uint64_t> chart_rows;    // the chart's own rows, beside a finer input
    // In work files only: the text that one chart bar adds to the run's warnings,
    // and all that the run keeps there for the bar, the text included.
    std::uint64_t bar_text = 0, bar_rows = 0;
};

// A sum or a product that no longer fits stays at the largest number.
constexpr std::uint64_t plus(std::uint64_t a, std::uint64_t b) noexcept {
    constexpr auto most = std::numeric_limits<std::uint64_t>::max();
    return b > most - a ? most : a + b;
}
template<class... More>
constexpr std::uint64_t plus(std::uint64_t a, std::uint64_t b, More... more) noexcept {
    return plus(plus(a, b), static_cast<std::uint64_t>(more)...);
}
constexpr std::uint64_t times(std::uint64_t a, std::uint64_t b) noexcept {
    constexpr auto most = std::numeric_limits<std::uint64_t>::max();
    return b && a > most / b ? most : a * b;
}

// The slots of a list that takes `rows` rows one by one. A full list doubles
// and its old block lives until the rows have moved: under three slots a row.
constexpr std::uint64_t growing_slots(std::uint64_t rows) noexcept { return times(rows, 3); }

// Characters that fit inside the string object are part of its own size.
inline std::uint64_t text_heap(std::uint64_t length) noexcept {
    return length > std::string().capacity() ? plus(length, 1) : 0;
}
inline std::uint64_t heap_bytes(const std::string& text) noexcept {
    return text_heap(text.capacity());
}
template<class T>
std::uint64_t heap_bytes(const std::vector<T>& rows) noexcept {
    return times(rows.capacity(), sizeof(T));
}
// The list, its names, bars, times and columns.
std::uint64_t feed_heap_bytes(const std::vector<NativeInstrumentFeed>& feeds) noexcept;

// A tree node carries four words beside its value, a hash node at most two.
template<class Map>
constexpr std::uint64_t node_bytes = sizeof(typename Map::value_type) + 4 * sizeof(void*);

// The parsed session arguments that one thread keeps (session_time.cpp).
std::uint64_t session_argument_bytes() noexcept;

// What one pattern search holds for a pattern of up to `length` characters; 0:
// no upper number. Null until a module that calls the search is loaded
// (str_match.cpp).
extern std::uint64_t (*text_search_bytes)(std::uint64_t length);

} // namespace pineforge::detail

namespace pineforge::native_calendar {
inline namespace native_calendar_v2 {
// The calendars that one thread keeps for session texts of up to `length`
// characters (native_calendar.cpp). `made`: the script makes texts as it runs.
std::uint64_t kept_calendar_bytes(std::size_t length, bool made);
}
} // namespace pineforge::native_calendar
