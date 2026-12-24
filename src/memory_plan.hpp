// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/order_machine.hpp>

#include <algorithm>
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

// An id counts at the longest one that the bounded profile takes
// (docs/pages/scratch-tables.md) when nothing proves a length.
constexpr std::uint64_t kIdBytes = 64;
// A usual session text is no longer than this.
constexpr std::size_t kSessionChars = 64;
// Orders, exits and lots that a script or a program makes up while it runs.
constexpr std::uint64_t kMostMade = 1000;

// The tables of orders, lots and exits are counted for all that can ever stand, and for one price that
// reaches all of it. A full book at rest takes little more than a quarter of that. So this much of them
// counts in memory, with half of what they have above the most that a run holds there, and never more than
// this most. The rest counts in the work file, where a run with a limit puts the rows that find no room
// (living_limits).
constexpr std::uint64_t kFirstTables = 64 * 1024 * 1024;
constexpr std::uint64_t tables_in_memory(std::uint64_t counted) noexcept {
    constexpr std::uint64_t most = LiveMemory::default_limit;
    return std::min({counted, kFirstTables + (counted - std::min(counted, most)) / 2, most});
}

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
    static constexpr std::uint32_t removed_drawings = 1u << 9; // an arena still keeps them, no part counts them
};

struct MemoryParts {
    std::uint64_t fixed = 0, feed = 0, request = 0, position = 0, order = 0, script = 0, list = 0;
    std::uint32_t open = 0;
    // The tables of the lots and of the orders, all of them. At its end memory_parts adds to position and
    // order what of them counts in memory, and the rest to live_files.
    std::uint64_t lot_tables = 0, order_tables = 0;
    // The part of position and order whose tables lie in the run's living memory, and
    // beside it the names in their rows.
    std::uint64_t living = 0, names = 0;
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
    // There too: all that Living counts, the names of one closed trade, and what of its
    // row and names goes back when the row is published.
    std::uint64_t live_files = 0, trade_names = 0, trade_returned = 0;
};

// The most that can be alive at one moment, and the characters of the longest names.
struct Living {
    std::uint64_t orders = 0;   // that wait
    std::uint64_t lots = 0;     // that are open
    std::uint64_t exits = 0;    // on these lots
    std::uint64_t children = 0; // exits that wait until their order has filled
    std::uint64_t terms = 0;    // the calls that these exits come from
    std::uint64_t letters = 0;  // of a name in the book, 0 where its names are numbers
    std::uint64_t texts = 0;    // of a name or a comment in an event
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
// The places of a list that has only ever doubled.
constexpr std::uint64_t list_rows(std::uint64_t rows) noexcept {
    std::uint64_t room = rows ? 1 : 0;
    while (room < rows) room = times(room, 2);
    return room;
}
// All that wait can have their turn at one price, and the row of a turn is a whole order.
// One list holds all of them, and a second one grows beside it with its old block.
inline std::uint64_t turn_bytes(std::uint64_t turns) noexcept {
    const auto places = list_rows(turns);
    return times(plus(times(places, 2), places / 2), order_machine::Machine::turn_bytes());
}

// The tables of order_machine::storage only add at the end of their file, and room that no
// row has taken yet counts too: an area holds a file up to its end. A list grows in pieces,
// and its rows stay where they are (list_rows). The files that get rows for the whole run
// are written anew once they have grown to twice what stood there the last time. So what
// stands counts twice in them, beside the room that the list gets in one bar.
constexpr std::uint64_t kept_rows(std::uint64_t rows) noexcept { return plus(times(rows, 2), list_rows(rows)); }
// A slice moves into a place of twice the size when it is full, and leaves the
// old ones behind: under four rows a row.
constexpr std::uint64_t slice_rows(std::uint64_t rows) noexcept {
    return rows ? times(list_rows(rows), 2) - 1 : 0;
}
// So does an index: its slots from the first eight on. It doubles when three quarters
// are taken, or half of them after rows have come and gone.
struct IndexSlots {
    std::uint64_t all = 0, last = 0;
};
constexpr IndexSlots index_slots(std::uint64_t rows, bool renewed) noexcept {
    IndexSlots slots;
    if (!rows) return slots;
    slots.last = slots.all = 8;
    while (slots.last < std::numeric_limits<std::uint64_t>::max()
           && (renewed ? slots.last / 2 <= rows : slots.last / 4 * 3 < rows)) {
        slots.last = times(slots.last, 2);
        slots.all = plus(slots.all, slots.last);
    }
    return slots;
}
// Rows that come and go need a second place of the last size, and the two take turns. This is
// also enough in a file that is written anew: only the place in use goes along.
constexpr std::uint64_t renewed_slots(std::uint64_t rows) noexcept {
    const auto slots = index_slots(rows, true);
    return plus(slots.all, slots.last);
}
// The rows of one round that starts with an empty index each time.
constexpr std::uint64_t round_slots(std::uint64_t rows) noexcept {
    const auto slots = index_slots(rows, false);
    return plus(slots.all, slots.last);
}

// The machine keeps every name of a lot for the whole run: its letters, 120 bytes in three
// lists and half a place of 48 in the table of names, which splits a place at the eighth name.
// All four lists have room for up to twice as much. A number has no row there.
constexpr std::uint64_t name_bytes(std::uint64_t letters) noexcept {
    return letters ? plus(letters, 2 * (120 + 48 / 2)) : 0;
}
// A closed trade leaves its names so often: four in its row, one beside the position, three in
// the published row, three with the fill of its exit and one as the first of its id. Short ones
// have room in its row.
constexpr std::uint64_t kTradeNames = 12;

// The events of one bar, which the request journal writes to a file and drops when the bar ends
// (native_order.cpp): what a placed order or exit takes in each, and what the event adds.
constexpr std::uint64_t kPlacedOrder = 180, kPlacedExit = 253;
constexpr std::uint64_t kAccepted = 13, kCancelled = 87, kStarted = 133, kFilled = 307, kArmed = 321;

// What the order machine, the fills of one bar and the events of these calls and fills keep
// in work files for all that is alive, as if no row of it were in memory (memory_plan.cpp).
// It has to hold whatever the orders and fills do: all of them can be cancelled and placed
// again, and all can have their turn at one price. A book that nothing changes takes a
// small part of it. The orders, lots and exits themselves lie in the run's living memory.
std::uint64_t machine_files(const Living& living) noexcept;

// Characters that fit inside the string object are part of its own size.
inline std::uint64_t text_heap(std::uint64_t length) noexcept {
    return length > std::string().capacity() ? plus(length, 1) : 0;
}
// The same as the heap gives it out: for a text in the engine's own rows, and for a name of
// the order machine, which is a string of its own when its row has no room for it.
inline std::uint64_t text_block(std::uint64_t length) noexcept {
    const auto bytes = std::min<std::uint64_t>(text_heap(length), LiveMemory::largest_block);
    return bytes ? LiveMemory::block_bytes(static_cast<std::size_t>(bytes)) : 0;
}
inline std::uint64_t name_block(std::uint64_t length) noexcept {
    const auto letters = text_block(length);
    return letters ? plus(letters, LiveMemory::block_bytes(sizeof(std::string))) : 0;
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
// One memory of trading days, for the hours of such a text.
std::uint64_t day_memory_bytes(std::size_t length);
}
} // namespace pineforge::native_calendar
