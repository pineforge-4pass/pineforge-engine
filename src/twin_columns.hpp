#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace pineforge {

// Several columns of a price file can answer to one name, as two joined tables give them. The last one is read. So the
// file is refused at the first row in which they differ, as text and as a number. price_rows in docker/pf_bars.py has
// the same rule and the same words for the Python programs.
//
// That refusal, to stand behind the file's name. The columns count from 1.
inline std::string twin_columns_text(std::uint64_t line, std::uint64_t one, std::uint64_t other,
                                     std::string_view name) {
    return " line " + std::to_string(line) + ": columns " + std::to_string(one) + " and " + std::to_string(other)
        + " are both read as " + std::string(name) + ", and they differ here; take one of them out or rename it";
}

} // namespace pineforge
