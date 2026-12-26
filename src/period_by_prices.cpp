#include "period_by_prices.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace pineforge::internal {
namespace {

using Prices = std::array<double, 4>;  // open, high, low, close

// How far a row of the file lies from a period of the run, and how much that period has moved from its low to its high.
struct Side {
    double apart = 0, range = 0;
};
using Three = std::array<Side, 3>;  // the period in front, the named one, the one behind

// Strict enough that no answer is wrong, at whatever row a file begins: beside another seller's factor or distance,
// prices some ticks beside, a dividend or a split inside a look, days that stand still, a file with the day session
// alone, days off that nobody has named. With 1.25 for ten rows, or 2 for five, a few answers are wrong. The last
// number keeps it silent where none of the three is right, as with the file of another symbol.
constexpr std::size_t rows_a_look = 10, fewest_a_look = 5;
constexpr double clearly = 1.5, clearly_in_a_short_look = 3, near_enough = 0.7;

// What the run's rows have in a period. None if they begin behind its opening or end ahead of its end.
std::optional<Prices> joined(const Bar* rows, std::size_t count, const PeriodSpan& span) {
    if (span.until <= span.from || rows[0].timestamp > span.from || rows[count - 1].timestamp < span.until)
        return std::nullopt;
    const auto ahead = [](const Bar& row, std::int64_t at) { return row.timestamp < at; };
    const Bar* row = std::lower_bound(rows, rows + count, span.from, ahead);
    if (row->timestamp >= span.until) return std::nullopt;
    Prices out{row->open, row->high, row->low, row->close};
    for (++row; row->timestamp < span.until; ++row) {
        out[1] = std::max(out[1], row->high);
        out[2] = std::min(out[2], row->low);
        out[3] = row->close;
    }
    return out;
}

// Whatever the height of the two. At and under zero there is no factor, and the middle of the row takes its place.
Side beside(const Bar& bar, const Prices& own) {
    const Prices told{bar.open, bar.high, bar.low, bar.close};
    const double all_told = told[0] + told[1] + told[2] + told[3], all_own = own[0] + own[1] + own[2] + own[3];
    const bool scaled = all_told > 0 && all_own > 0;
    Side out{0, own[1] - own[2]};
    for (std::size_t at = 0; at < told.size(); ++at)
        out.apart += std::abs(scaled ? told[at] * (all_own / all_told) - own[at]
                                     : told[at] - all_told / 4 - (own[at] - all_own / 4));
    return out;
}

// The one of the three that lies nearest over all rows of a look, if the next one lies `times` as far. A tie is none.
std::optional<int> nearest(const Three* look, std::size_t count, double times) {
    Three sum{};
    for (std::size_t row = 0; row < count; ++row)
        for (std::size_t at = 0; at < sum.size(); ++at) {
            sum[at].apart += look[row][at].apart;
            sum[at].range += look[row][at].range;
        }
    std::size_t best = 0;
    for (std::size_t at = 1; at < sum.size(); ++at)
        if (sum[at].apart < sum[best].apart) best = at;
    double next = std::numeric_limits<double>::infinity();
    for (std::size_t at = 0; at < sum.size(); ++at)
        if (at != best) next = std::min(next, sum[at].apart);
    if (!(next > sum[best].apart * times) || sum[best].apart > sum[best].range * near_enough) return std::nullopt;
    return static_cast<int>(best) - 1;
}

}  // namespace

std::optional<int> period_by_prices(const Bar* file, std::size_t file_count, const Bar* rows, std::size_t row_count,
                                    const NamedPeriod& named) {
    if (!row_count) return std::nullopt;
    std::vector<Three> looked;
    // Of a row that is dated ahead of the run's first one, the period in front can't be whole there.
    const auto ahead = [](const Bar& row, std::int64_t at) { return row.timestamp < at; };
    auto row = static_cast<std::size_t>(std::lower_bound(file, file + file_count, rows[0].timestamp, ahead) - file);
    const auto last = rows[row_count - 1].timestamp;
    for (; row < file_count && file[row].timestamp <= last && looked.size() < 2 * rows_a_look; ++row) {
        Three three{};
        bool whole = true;
        for (int steps = -1; steps <= 1 && whole; ++steps) {
            const auto span = named(row, steps);
            const auto own = span ? joined(rows, row_count, *span) : std::nullopt;
            auto& side = three[static_cast<std::size_t>(steps + 1)];
            if (own) side = beside(file[row], *own);
            whole = own && std::isfinite(side.apart);
        }
        if (whole) looked.push_back(three);
    }
    const auto count = std::min(rows_a_look, looked.size() / 2);
    if (count < fewest_a_look) return std::nullopt;
    const double times = count == rows_a_look ? clearly : clearly_in_a_short_look;
    const auto first = nearest(looked.data(), count, times);
    return first == nearest(looked.data() + count, count, times) ? first : std::nullopt;
}

}  // namespace pineforge::internal
