#pragma once

#include "row_cells.hpp"
#include "stamp_units.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/detail/scratch_sequence.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace pineforge::detail::selected_capacity {

enum class CsvStatus { Ok, End, FormatError, IoError };
enum class CsvReason { None, Columns, Value, Syntax, Encoding };

struct CsvRead {
    CsvStatus status = CsvStatus::Ok;
    CsvReason reason = CsvReason::None;
    Bar bar{};
    std::uint64_t csv_bytes = 0;
    const char* message = "";
};

// Private, single-pass CHART CSV reader, following pf_bars.py's chart branch:
// UTF-8, case-sensitive named timestamp/open/high/low/close/volume columns,
// reordered/quoted columns and ignored extras. Duplicate names use the last
// column, like DictReader. A row in which they differ is a Value refusal with
// its line and both columns, as in pf_bars.py's price_rows. So is a row of
// another length than the header, with its line and both lengths, ahead of what
// is wrong with its cells (row_cells.hpp). Quotes, doubled
// quotes and embedded newlines follow its default, non-strict dialect. A
// quotation mark that is opened and never closed is a Syntax refusal with its
// line and column if a further row or a cell of a named column stands behind
// it, as there. So is one whose cell goes over a line end and has more text
// right behind its end.
// A byte order mark in front of the names belongs to none of them.
// Timestamp: ASCII int() spelling (outer whitespace, sign, decimal digits and
// single underscores between digits), representable as int64 milliseconds.
// One in micro- or nanoseconds is a Value refusal, a date of eight digits, too,
// and so is a whole file in seconds at its end (stamp_units.hpp). Nobody tells
// this reader a timeframe.
// OHLC and finite volume: [+-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][+-]?[0-9]+)?
// with outer ASCII numeric whitespace and underscores between digits.
// OHLC must be representable finite doubles. Volume must be nonnegative and
// finite, or [+-]?[nN][aA][nN] without a payload. Require low <= open/close
// <= high (a retained reader restriction, NOT a pf_bars.py requirement).
// Prices and timestamps may be negative. LF, CRLF, CR and EOF are accepted.
// Missing/empty chart volume is refused. time_close is an ignored chart extra;
// this interface cannot validate feed closes or derive them without a timeframe.
// An optional volume is not inferred from column shape.
// Non-ASCII numeric spelling and blank records have named Encoding/Syntax
// refusals; this is not the full Python int()/float()/DictReader input domain.
//
// One scratch field window and six column positions accompany one parsed Bar,
// and one position and value for each further column with one of the six names.
// There is no lexical byte cap; allocation and string-length failures propagate.
// No line/file string, seeking, second read or owning stream.
// csv_bytes is the actual octet count for this header/record, including its
// delimiters and terminator. Only an Ok result is a validated observation.
class CsvReader {
public:
    explicit CsvReader(std::istream& input) : input_(input) {}
    CsvRead read_header();
    CsvRead next();

private:
    static constexpr int kEnd = -1;
    static constexpr int kIo = -2;
    static constexpr int kInvalid = -3;
    static constexpr std::uint64_t kNoColumn = std::numeric_limits<std::uint64_t>::max();
    int read_byte(CsvRead& result, bool peek = false);
    bool read_field(int& value, std::uint64_t column, CsvRead& result);
    bool finish_line(int delimiter, CsvRead& result);
    bool last_row();
    bool twins_agree(unsigned seen, CsvRead& result);
    void refuse_unit(std::uint64_t line, std::int64_t stamp, CsvRead& result);

    // A column that has its name together with a later one, and what it says in the row at hand.
    struct Twin {
        std::uint64_t column;
        std::size_t name;
        std::optional<double> says;
    };

    std::istream& input_;
    ScratchSequence<char> field_;
    static_assert(ScratchSequence<char>::resident_capacity() == CacheDefaults::record_window_bytes);
    std::array<std::uint64_t, 6> columns_{
        kNoColumn, kNoColumn, kNoColumn, kNoColumn, kNoColumn, kNoColumn};
    std::vector<Twin> twins_;  // in the order of the header
    std::uint64_t names_ = 0;  // columns of the header, once it is read
    RowCells cells_;           // counts the cells of each row against them
    std::uint64_t line_ = 1;   // the line that is being read
    std::uint64_t ahead_ = 0;  // bytes of the record that are no character of that line
    std::string refusal_;      // holds CsvRead::message where it names a place
    StampUnits units_{0};      // the times of all rows so far
    std::uint64_t first_line_ = 0;  // of the first row
    std::int64_t first_stamp_ = 0;
    unsigned utf8_remaining_ = 0;
    unsigned utf8_min_ = 0x80;
    unsigned utf8_max_ = 0xbf;
    bool header_read_ = false;
    bool ended_ = false;
};

}  // namespace pineforge::detail::selected_capacity
