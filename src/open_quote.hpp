#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pineforge {

// A quotation mark at the start of a cell of a price file opens it. If nothing closes it, all that stands behind the
// mark belongs to this one cell, the rows of the file too. price_rows in docker/pf_bars.py has the same rules and the
// same words for the Python programs.

// Where the mark stands that these whole rows leave open, or npos. A doubled mark is a character of its cell.
inline std::size_t open_quote(std::string_view rows) {
    for (std::size_t at = 0; at < rows.size(); ++at) {
        if (rows[at] == '"') {
            auto end = rows.find('"', at + 1);
            while (end != rows.npos && end + 1 < rows.size() && rows[end + 1] == '"') end = rows.find('"', end + 2);
            if (end == rows.npos) return at;
            at = end;
        }
        at = rows.find_first_of(",\r\n", at);
        if (at == rows.npos) break;
    }
    return rows.npos;
}

// Whether the text behind an open mark has more in it than the rest of its own line: rows, which would be lost.
inline bool holds_rows(std::string_view behind) {
    const auto end = behind.find_first_of("\r\n");
    return end != behind.npos && behind.find_first_not_of(" \t\r\n\v\f", end) != behind.npos;
}

// The column behind this start of a line. It counts characters, as an editor does, and no byte order mark.
inline std::uint64_t column_behind(std::string_view ahead) {
    if (ahead.substr(0, 3) == "\xef\xbb\xbf") ahead.remove_prefix(3);
    std::uint64_t column = 1;
    for (const char c : ahead) column += (c & 0xC0) != 0x80;
    return column;
}

// The refusal of the file, to stand behind its name.
inline std::string open_quote_text(std::uint64_t line, std::uint64_t column) {
    return " line " + std::to_string(line) + ", column " + std::to_string(column)
        + ": a quotation mark is opened here and never closed, so the rest of the file can't be read; "
          "take it out or close it";
}

} // namespace pineforge
