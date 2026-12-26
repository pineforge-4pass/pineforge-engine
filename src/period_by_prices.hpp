#pragma once

// Which period does a row of a file hold, if the file bears dates and no times? Its prices say it. This knows no
// calendar: whoever asks says from when to when the periods last.
//
// The date of such a row can name another period than the one whose prices it has. A day that opens on the evening
// before is often dated by that evening, a stamp with its time cut off, and holds the day behind the one that the date
// names. pandas' resample("W") dates a week by the Sunday behind it, and such a row holds the week in front of the one
// that begins then. No date tells the kinds apart: from Monday to Friday they look the same.
//
// So the rows of the file are laid beside what the run's own rows have in the period that the date names, in the one in
// front of it and in the one behind. Each row's four prices are scaled to those of the period, so that another seller's
// factor, a dividend or a split between the two sources doesn't count: the shape of the row does, not its height.

#include <pineforge/bar.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>

namespace pineforge::internal {

// A period from its opening to its end, in the time of the run's rows.
struct PeriodSpan {
    std::int64_t from, until;
};

// The period that lies `steps` away from the one named by the date of row `row` of the file: 0 is that one, -1 the one
// in front, 1 the one behind. A date without a period of its own, such as a Sunday, has none at 0, the last one ahead
// of it at -1 and the next one behind it at 1. None where nobody knows it.
using NamedPeriod = std::function<std::optional<PeriodSpan>(std::size_t row, int steps)>;

// 0: each row of the file holds the period that its date names. -1: the one in front of it. 1: the one behind it.
// None: the prices don't say it, and the date speaks.
//
// Asked once for a whole file. Two looks of ten rows each have to say the same, and in each one the best of the three
// has to be near and clearly the best. A file that shares fewer rows with the run gets two shorter looks and a stricter
// measure, down to five rows a look. So a part of a file can say nothing where the whole one speaks, but never
// something else. A row counts if the run has all three periods from their opening to their end. A file that knows the
// closes alone says nothing.
//
// Both kinds of rows lie in the order of their time.
std::optional<int> period_by_prices(const Bar* file, std::size_t file_count, const Bar* rows, std::size_t row_count,
                                    const NamedPeriod& named);

}  // namespace pineforge::internal
