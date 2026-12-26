#pragma once

// For which trading day does a row stand that a file has stamped so? One answer for every file and for whoever reads
// it: the run's own rows, the exchange's days, weeks and months beside them, a second feed, and the files of another
// symbol by the days of that one. It is always one of the days of trading_day.hpp, under the same scope as these.

#include "trading_day.hpp"

#include <pineforge/timeframe.hpp>  // RowStamps

#include <cstdint>
#include <optional>
#include <string>

namespace pineforge::internal {

// `how` says where the file stamps its rows. That is found out once for the whole file (row_stamps), since a single
// stamp can look like an opening and like a close.
//
// RowStamps::plain, where the row opens, or its date. The first of these that fits:
// - A day opens at the stamp: that day. The stamp says itself on which evening it opens, and no price is asked.
// - The stamp is a midnight, by the exchange's clock or by UTC, and carries only a date: the day of this date, also
//   while the day in front of it still trades. If the date has no day, the next one behind it.
// - A day holds the stamp: that day, in a break between two of its parts as well.
// - Between two days: the one that opens next, also behind a day that has closed early.
//
// RowStamps::own_close, where the row ends: the day that ends at the stamp. If none does, the last one that has opened
// ahead of it. That one has closed early, or the stamp lies behind its end.
//
// RowStamps::close_before and RowStamps::last_close, a close in front of the row: the next day behind the one that ends
// at the stamp or, if none does, behind the date on which the stamp lies by the exchange's clock. So Monday's row can
// have a stamp on the Sunday or on the Friday.
//
// A row of a week, a month or several days has the stamp of one of its days: of the last one where it ends at its
// stamp, else mostly of the first one. It gives this day, and the week that holds this day is the row's own. Two rows
// can stand for one day. Each of them gets it here, and which one a request shows is another question.
//
// The rows of a file that the midnight of another place cuts are no days (FileCut). Each of them lasts from its stamp
// up to the next one, so nobody asks here for which day it stands.
//
// A date that the exchange's daily file passes over has no day, and what trades on it is a part of another one. The
// days know this already, and nobody has to look into the file for it again. Whether the market trades at a moment is
// no question about a row: trading_day_at() and TradingDay::trades_at() say it.
//
// None where the hours can't be read or no such day is known.
std::optional<TradingDay> trading_day_of_row(std::int64_t stamp, RowStamps how, const std::string& tz,
                                             const std::string& session);

}  // namespace pineforge::internal
