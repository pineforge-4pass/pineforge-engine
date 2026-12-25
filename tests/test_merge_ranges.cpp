#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

// An aggregator says until when its inputs can only merge into the bar in
// progress. Whoever takes it at its word has to get the bars of somebody who
// asks about every input: over breaks, nights and weekends, holes in the feed,
// prints out of hours, both changes of the clock and listed days. The hours,
// dates and prices are made up.
//
// Each row is played twice: as a requested bar, and as a series of a program's
// own. There the hours end the bar that they cut, every print counts in a day,
// and a week or a month is dated by its first day with a bar. The weeks and the
// months of a chart itself are cut without naming the timeframes with each input.
// They are played like that, too, in every way.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, day_ms = 1440 * minute;

constexpr Stamp midnight(int year, int month, int day) {  // in UTC
    return native_calendar::native_civil_days(year, month, day) * day_ms;
}

// A date the symbol lists: with hours of its own, or as a holiday.
struct Listed {
    std::int32_t date;
    const char* hours = nullptr;
};

struct Row {
    const char* name;
    const char* zone;
    const char* hours;
    Stamp first;
    int days;
    int width;  // of an input, in minutes
    std::vector<Listed> dates = {};
    unsigned outside = 100;  // one print of so many out of hours is there
    bool charted = false;    // the bars themselves date the days, as on a chart
};

const Row rows[] = {
    {"around the clock in UTC", "UTC", "24x7", midnight(2030, 1, 31), 1, 1},
    {"around the clock for weeks and months", "UTC", "24x7", midnight(2030, 1, 20), 45, 60},
    {"around the clock over a clock that goes forward", "America/New_York", "24x7", midnight(2030, 3, 9), 3, 5},
    {"around the clock over a clock that goes back", "Europe/London", "24x7", midnight(2030, 10, 26), 3, 5},
    {"hours within a day", "America/New_York", "0930-1600", midnight(2030, 10, 31), 5, 1},
    {"hours within a day, over two months", "Europe/London", "0800-1630", midnight(2030, 3, 11), 60, 30},
    {"a break at noon", "Asia/Taipei", "0930-1130,1300-1600", midnight(2030, 1, 24), 14, 5},
    {"hours past midnight, the clock goes forward", "America/New_York", "1800-1700", midnight(2030, 3, 7), 5, 5},
    {"hours past midnight, the clock goes back", "America/New_York", "1800-1700", midnight(2030, 10, 27), 20, 15},
    {"an evening beside its day", "Asia/Taipei", "1500-0500,0845-1345", midnight(2030, 1, 24), 14, 15},
    {"an evening beside its day over two months, the clock goes forward", "America/Chicago",
     "1900-0745,0830-1320:23456", midnight(2030, 2, 25), 45, 15},
    {"an evening joined to its day", "Asia/Taipei", "1900-0745U0830-1320", midnight(2030, 1, 24), 8, 5},
    {"parts of every day, the clock goes forward", "America/New_York", "2000-0400,0600-1700:1234567",
     midnight(2030, 3, 9), 3, 5},
    {"parts of some days, the clock goes forward", "America/New_York", "2000-0400,0600-1700:12345",
     midnight(2030, 3, 7), 10, 15},
    {"a grid that begins before the hours", "America/New_York", "0930-1200A0900U1300-1600",
     midnight(2030, 1, 24), 14, 5},
    {"listed days", "America/New_York", "0930-1600:23456", midnight(2030, 11, 25), 10, 5,
     {{20301128}, {20301129, "0930-1300"}}},
    {"listed nights", "America/New_York", "1800-1700:23456", midnight(2030, 11, 25), 10, 15,
     {{20301128}, {20301129, "1800-1300"}}},
    {"listed days beside their evenings", "Asia/Taipei", "1500-0500,0845-1345", midnight(2030, 1, 24), 14, 15,
     {{20300129, "1500-0500,0845-1200"}, {20300131, "0845-1200"}, {20300205, "1500-0230"}}},
    {"prints through a break and the night", "America/New_York", "0900-1130U1400-1600",
     midnight(2030, 1, 24), 14, 5, {}, 1},
    {"an evening beside its day, dated by the bars", "Asia/Taipei", "1500-0500,0845-1345",
     midnight(2030, 1, 24), 40, 15, {}, 100, true},
    {"listed days beside their evenings, dated by the bars", "Asia/Taipei", "1500-0500,0845-1345",
     midnight(2030, 1, 24), 14, 15,
     {{20300129, "1500-0500,0845-1200"}, {20300131, "0845-1200"}, {20300205, "1500-0230"}}, 100, true},
};

const char* const targets[] = {"2", "3", "7", "45", "60", "240", "D", "3D", "W", "2W", "M"};

struct Way {
    const char* name;
    bool known;           // the next input is
    bool confirm, early;  // what feed() and set_early_close_completes() take
    Stamp chart;          // the width of the chart bars above the inputs
};

constexpr Way ways[] = {
    {"in a run", true, false, true, 0},
    {"in a run that confirms its closes", true, true, true, 0},
    {"for quotes below an hourly chart", true, true, false, 60 * minute},
    {"without a next input", false, false, true, 0},
    {"without a next input below an hourly chart", false, false, true, 60 * minute},
};

std::vector<Bar> inputs_of(const Row& row, const native_calendar::SessionCalendar& hours) {
    std::mt19937 chance(static_cast<unsigned>(row.days));
    const auto one_in = [&](unsigned n) { return chance() % n == 0; };
    const auto up_to = [&](unsigned n) { return static_cast<int>(chance() % (n + 1)); };
    std::vector<Bar> bars;
    for (Stamp ms = row.first; ms < row.first + row.days * day_ms; ms += row.width * minute) {
        if (one_in(300)) ms += up_to(40) * row.width * minute;
        if (one_in(20) || (!native_calendar::in_session(hours, ms) && !one_in(row.outside))) continue;
        const double open = 100 + up_to(80) / 8.0, close = 100 + up_to(80) / 8.0;
        const double high = std::max(open, close) + up_to(8) / 8.0, low = std::min(open, close) - up_to(8) / 8.0;
        bars.push_back({open, high, low, close, static_cast<double>(up_to(90)), ms});
    }
    return bars;
}

// All that an aggregator shows after an input.
struct Shown {
    AggregatedBar said;
    Bar current, last;
    bool partial = false;
};

Shown shown(const TimeframeAggregator& bars, const AggregatedBar& said) {
    return {said, bars.current(), bars.last_completed(), bars.has_pending_partial()};
}

bool same(const Bar& a, const Bar& b) { return std::memcmp(&a, &b, sizeof a) == 0; }

bool same(const Shown& a, const Shown& b) {
    const auto &x = a.said, &y = b.said;
    const auto &older = x.earlier_completion, &other = y.earlier_completion;
    return same(x.bar, y.bar) && x.is_complete == y.is_complete && x.sub_bar_count == y.sub_bar_count
        && x.current_reached_end == y.current_reached_end && older.has_value() == other.has_value()
        && (!older || (same(older->bar, other->bar) && older->sub_bar_count == other->sub_bar_count))
        && same(a.current, b.current) && same(a.last, b.last) && a.partial == b.partial;
}

std::ostream& operator<<(std::ostream& out, const Shown& shown) {
    const auto& said = shown.said;
    if (said.earlier_completion)
        out << "the bar of " << said.earlier_completion->bar.timestamp << " complete with "
            << said.earlier_completion->sub_bar_count << ", then ";
    return out << "the bar of " << said.bar.timestamp << (said.is_complete ? " complete" : " open") << " with "
               << said.sub_bar_count << " up to " << said.bar.close << (said.current_reached_end ? ", at its end" : "")
               << (shown.partial ? ", not given out" : "");
}

// `named`: each input comes with the texts of both timeframes.
bool same_bars(const Row& row, std::size_t number, bool own_series, bool named) {
    const auto hours = native_calendar::parse_session(row.hours, row.zone, native_calendar::as_written);
    if (!hours) {
        std::cerr << "NOT COMPARED " << row.name << ": expected hours that can be read, got '" << row.hours << "'\n";
        return false;
    }
    SymInfo symbol;
    symbol.timezone = row.zone;
    symbol.session = row.hours;
    for (const auto& listed : row.dates) {
        if (listed.hours) symbol.session_corrections.emplace_back(listed.date, listed.hours);
        else symbol.session_holidays.push_back(listed.date);
    }
    internal::EarlyOpenings openings;
    openings.hours = &*hours;
    internal::TradingCalendarScope dates(nullptr, nullptr, &symbol, &openings);
    if (own_series) dates.count_every_bar();

    const auto inputs = inputs_of(row, *hours);
    NativeDayPartition days;
    if (row.charted) {
        const auto count = static_cast<int>(inputs.size());
        const auto stamps = internal::two_leg_trading_day_stamps(row.zone, row.hours, inputs.data(), count);
        if (!build_native_day_partition(days, row.zone, row.hours, stamps, inputs.data(), count)) {
            std::cerr << "NOT COMPARED " << row.name << ": expected bars that date their days, got none\n";
            return false;
        }
        days.last_bound = stamps.back();
    }
    const NativeDayPartitionScope in_force(row.charted ? &days : nullptr);
    const auto width = std::to_string(row.width);
    std::size_t fed = 0, merged = 0;
    bool ok = true;
    for (const std::string target : targets) {
        // Its bars hold several inputs, and one of them fits into the row's days.
        const auto seconds = tf_to_seconds(target);
        if (seconds <= row.width * 60 || seconds > row.days * 86'400) continue;
        if (!named && target != "W" && target != "M") continue;
        const auto& way = ways[number++ % std::size(ways)];
        const auto next = [&](std::size_t i) {
            return way.known && i + 1 < inputs.size() ? std::optional(inputs[i + 1].timestamp) : std::nullopt;
        };
        const auto feed = [&](TimeframeAggregator& bars, std::size_t i) {
            const Stamp ms = inputs[i].timestamp;
            const auto close = way.chart ? std::optional((ms / way.chart + 1) * way.chart) : std::nullopt;
            const NativeCloseConfirmation confirmation{way.confirm, false, false, own_series};
            return named ? bars.feed(inputs[i], next(i), close, width, target, confirmation)
                         : bars.feed(inputs[i], next(i), close, confirmation);
        };
        TimeframeAggregator asking(target, width, row.zone, row.hours, native_calendar::as_written), told = asking;
        asking.set_early_close_completes(way.early);
        told.set_early_close_completes(way.early);
        asking.set_hours_end_bars(own_series);
        told.set_hours_end_bars(own_series);

        // Outside an engine call nothing is kept: each input has its questions.
        std::vector<Shown> want;
        bool all_asked = true;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            want.push_back(shown(asking, feed(asking, i)));
            all_asked &= want.back().said.merges.until == std::numeric_limits<Stamp>::min();
        }
        if (!all_asked) {
            ok = false;
            std::cerr << "NOT COMPARED " << row.name << " to " << target << ": expected questions for each input\n";
            continue;
        }

        const tz_util::ZoneRestoreScope call;  // the engine opens one for each of its calls
        MergeRange range;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            const bool merges = next(i) && told.merges(range, *next(i));
            AggregatedBar said{};
            if (merges) {
                // The count shows with the next input that is fed.
                said = {told.merge(inputs[i]), false, want[i].said.sub_bar_count};
            } else {
                said = feed(told, i);
                range = said.merges;
            }
            const auto got = shown(told, said);
            fed += way.known;
            merged += merges;
            if (same(want[i], got)) continue;
            ok = false;
            std::cerr << "FAIL " << row.name << ", " << width << " to " << target << ' ' << way.name
                      << (own_series ? ", a series of its own" : "") << (named ? "" : ", without the texts")
                      << ", the input at " << inputs[i].timestamp
                      << (merges ? ", merged" : ", fed") << ": expected " << want[i] << "; got " << got << '\n';
            break;
        }
    }
    // The ranges have to be of use, or the comparison shows nothing.
    if (merged * 10 >= fed) return ok;
    std::cerr << "NOT COMPARED " << row.name << (own_series ? ", a series of its own" : "")
              << (named ? "" : ", without the texts") << ": expected that a tenth of " << fed
              << " inputs only merge, got " << merged << '\n';
    return false;
}

}  // namespace

int main() {
    bool ok = true;
    for (const bool own_series : {false, true})
        for (const auto& row : rows) {
            ok = same_bars(row, static_cast<std::size_t>(&row - rows), own_series, true) && ok;
            // Where its own bars date the days, a chart cuts its bars by the hours all the same.
            for (std::size_t way = 0; way < std::size(ways) && !row.charted; ++way)
                ok = same_bars(row, way, own_series, false) && ok;
        }
    return ok ? 0 : 1;
}
