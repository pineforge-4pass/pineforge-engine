#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace pineforge {

// A row of a price file has a cell for each name of its header. A download that broke off ends in the middle of a row,
// and half a number would be the last close. A comma too many, as in 1,234.50, moves each cell behind it into the next
// column. So the file is refused at the first such row. Two kinds of files are read all the same: one that has the
// volume in no row, where that is the header's last name, and one with empty cells behind the last name, as
// spreadsheets write them. price_rows in docker/pf_bars.py has the same rule and words for the Python programs.
class RowCells {
public:
    struct Row { std::uint64_t line; std::size_t cells; };

    // Looks at nothing.
    RowCells() = default;
    // How many cells the header has, how many up to the last one with a name, and whether that is the volume's.
    RowCells(std::size_t cells, std::size_t names, bool volume_last)
        : cells_(cells), names_(names), volume_last_(volume_last) {}

    std::size_t cells() const { return cells_; }
    std::size_t names() const { return names_; }

    // The row for which the file is refused, if the next one shows it: that one, or an earlier one without the volume
    // that this one has. `beyond`: a text stands in a cell that the header doesn't have.
    std::optional<Row> wrong(const Row& row, bool beyond) {
        if (!names_) return std::nullopt;
        if (row.cells < names_ && volume_last_ && row.cells + 1 == names_ && !whole_) {
            if (!without_volume_) without_volume_ = row;
            return std::nullopt;
        }
        return row.cells < names_ || beyond ? row : wrong_behind_whole();
    }
    // The same behind rows that have a cell for each name and none beyond.
    std::optional<Row> wrong_behind_whole() {
        whole_ = true;
        return without_volume_;
    }

    // The refusal, to stand behind the file's name. `last`: only line ends stand behind this row.
    std::string text(const Row& row, bool last) const {
        const auto count = [](std::size_t n, const char* what) {
            return std::to_string(n) + ' ' + what + (n == 1 ? "" : "s");
        };
        return " line " + std::to_string(row.line) + " has " + count(row.cells, "cell") + " and the header has "
            + count(names_, "name")
            + (row.cells >= names_ ? ": a column has no name, or there is a comma too many, as in 1,234.50"
                : last ? ": the file ends in the middle of a row, or a comma is missing" : ": a comma is missing");
    }

private:
    std::size_t cells_ = 0, names_ = 0;
    bool volume_last_ = false, whole_ = false;  // whether a row had a cell for each name
    std::optional<Row> without_volume_;         // the first such row
};

}  // namespace pineforge
