#pragma once

// What trades on one date of the exchange's clock, and what counts as early and as late trading there: what trades
// ahead of the hours of the date and behind them. Only a market whose hours keep within one date has such trading. What
// trades between two nights belongs to neither of them.

#include "trading_day.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

namespace pineforge::internal {

// The hours of early and late trading that are promised where nobody told any, as release 2.0.2 had them.
inline const std::string usual_extended_hours = "0400-2000";

// The date of a moment on this clock, in days since 1970.
std::int64_t date_on_clock(std::int64_t ms, const std::string& tz);

struct TradingOnDate {
    std::int64_t date = 0;             // in days since 1970
    // The midnights around it. If the next day opens on this very evening, the date ends there.
    std::int64_t from = 0, until = 0;
    // What the text of the hours alone makes of this date. One that it leaves out, such as a Saturday, has the hours of
    // the next one that it names.
    TradingDay usual;
    // The day that trades on this date, with its parts there. Trading on a day off belongs to a later day. Where nobody
    // `trades` on it these are the usual hours.
    TradingDay day;
    bool trades = false;
    // Nobody has traded in the hours of this date. Its day is the evening behind them, up to the last row.
    bool evening_alone = false;
    // Early trading begins and late trading ends here, with the `extended_hours`. Without any there is none. A day that
    // closes sooner than the text says ends its late trading as much sooner. But hours with dates in them say it of
    // each date themselves.
    std::int64_t early_from = 0, late_until = 0;
    // The same end by these hours alone. An evening alone can go on behind it.
    std::int64_t extended_until = 0;

    bool early(std::int64_t ms) const noexcept { return early_from <= ms && ms < day.parts.front().from; }
    // A closing auction still belongs to the hours.
    bool late(std::int64_t ms) const noexcept {
        const auto& last = day.parts.back();
        return (evening_alone ? last.from : std::max(last.to, last.late_until)) <= ms && ms < late_until;
    }
};

// The date of this moment. None on hours over midnight, on a date that has some of its own, and behind the opening of
// the next day.
std::optional<TradingOnDate> trading_on_date(std::int64_t ms, const std::string& tz, const std::string& session,
                                             const std::string& extended_hours);

}  // namespace pineforge::internal
