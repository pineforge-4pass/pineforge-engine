#pragma once

#include "report_sink_format.hpp"
#include "report_sink_output.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

namespace pineforge {
namespace report_sink {

// The encodings of a column, by the number with which it begins.
enum class Form : std::uint8_t { plain, offset, steps, bends, decimal, sum, texts };

// Writes the rows of a run as the blocks of a result file. The rows of each
// table wait in a place of their own, column by column, and become a block
// when the place is full, after 4,096 rows at the latest, and at the end. A
// first pass finds the encoding and the bytes of each column, a second one
// writes them, so no block is held twice. No row allocates anything.
struct Blocks : Output, Records {
    explicit Blocks(const pf_report_sink_v1& sink);
    explicit Blocks(const pf_report_sink_fd_v1& sink);

    void write_header(const RecordSet& set);
    void write_e(const pf_equity_point_t& point);
    void write_t(std::int64_t n, const pf_trade_t& trade, std::uint64_t entry_incarnation,
                 std::int64_t close_cause, std::string_view entry_id,
                 std::string_view exit_id, std::string_view exit_comment);
    void write_trade_fields(std::int64_t n, const pf_trade_t& trade,
                            std::uint64_t entry_incarnation, std::int64_t close_cause,
                            const TradeFieldReader& fields);
    void write_o_from(std::int64_t row, std::int64_t open_ms, std::int64_t close_ms,
                      const LineWriter::ValueAt& values, std::int64_t count);
    void write_v(const pf_output_event_v1_t& event, std::string_view message);
    void write_k_from(const LineWriter::ValueAt& values, std::int64_t count);
    void write_x(const pf_trace_entry_t& entry, std::string_view name);
    void write_h(std::uint64_t value);
    Trailer write_trailer();
    void abandon();

private:
    static constexpr std::size_t most_rows = 4096;
    static constexpr std::size_t wide_bytes = 256 * 1024;  // curve, series, constants, hashes
    static constexpr std::size_t table_bytes = 64 * 1024;  // each of trades, events and trace
    static constexpr std::size_t text_bytes = 512 * 1024;  // the texts of those three

    // The tables by their place in `tables`.
    enum : std::size_t { equity, trades, series, events, constant, trace, hashes, table_count };

    // What the first pass finds for a column. Its k is tried first in the next block.
    struct Plan { std::uint32_t bytes; Form form; std::uint8_t k; };
    // One of the texts of a column, where it stands in texts_.
    struct Text { std::uint32_t sum, at, bytes; };
    // The rows of one table that wait for their block, column by column.
    struct Place {
        std::size_t columns, most, rows;
        Plan* plans;            // one for each column
        std::uint64_t* numbers; // whole numbers, and doubles by their bits
        Text* texts;            // the different texts, in the order of their first rows
        std::uint16_t* index;   // the text of each row, counted from 1; 0 for none
        std::array<std::size_t, 4> known; // how many texts each column has
    };
    // A column of doubles as whole numbers over a power of ten.
    struct Split { std::size_t bytes, there, odd, widest; bool exact, beyond; };

    void keep(const char* name, const char* origin, std::uint32_t more);
    void divide();
    void lay(std::size_t number, char* at, std::size_t bytes);

    void trade_row(std::int64_t n, const pf_trade_t& trade, std::uint64_t entry_incarnation,
                   std::int64_t close_cause, std::string_view entry_id,
                   std::string_view exit_id, std::string_view exit_comment);
    void take(std::size_t number, std::initializer_list<std::string_view> row);
    std::uint16_t text_number(Place& place, std::size_t column, std::string_view text);
    void add(std::size_t number, std::initializer_list<std::uint64_t> row);

    void close(std::size_t number);
    void close_texts();
    void close_all();

    std::size_t text_lengths(const Place& place, std::size_t column);
    Split split(const std::uint64_t* values, std::size_t rows, unsigned k, std::size_t limit);
    Split attempt(const std::uint64_t* values, std::size_t rows, unsigned k, Plan& best);
    Plan search(const std::uint64_t* values, std::size_t rows, unsigned before);
    void find_doubles(const std::uint64_t* values, std::size_t rows, Plan& plan);
    std::size_t find_sum(const Place& place);

    void put_bytes(const void* bytes, std::size_t count);
    template<class Number> void put_number(Number number);
    template<class Next> void put_packed(std::size_t count, Next next);
    void put_plain(const std::uint64_t* values, std::size_t count);
    void put_whole(const std::uint64_t* values, std::size_t count, bool with_sign,
                   bool with_plain);
    void put_doubles(const std::uint64_t* values, std::size_t rows, const Plan& plan);
    void put_sum(const Place& place);
    void put_texts(const Place& place, std::size_t column);
    void put_kind(std::string_view kind);
    void put_head(std::string_view kind, std::size_t rows, std::size_t columns,
                  std::uint64_t length);

    std::array<Place, table_count> places_{};
    std::string_view name_, origin_;  // in texts_, until the head is written
    bool long_name_ = false;
    std::uint32_t more_ = 0;
    std::uint64_t put_ = 0;           // bytes so far
    std::size_t text_used_ = 0;
    std::size_t runs_ = 0;            // the bases of the equity's sum
    Plan base_plan_{};
    std::array<std::uint16_t, most_rows> starts_;
    std::array<std::uint64_t, most_rows> bases_;
    std::array<std::uint64_t, most_rows> whole_, beside_; // one column at work
    alignas(8) std::array<char, wide_bytes + 3 * table_bytes> rows_;
    std::array<char, text_bytes> texts_;
};

} // namespace report_sink
} // namespace pineforge
