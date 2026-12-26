#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/trading_day_of_row.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A file stamps its rows where they open, with their dates alone, where they end, or at the close in front of them. For
// which trading day such a row stands is asked in one place (src/trading_day_of_row.hpp), and it is always one of the
// days that the list of trading days has. The hours and the dates are made up.

namespace {
using namespace pineforge;
using internal::RowStamps;
using Stamp = std::int64_t;

constexpr char zone[] = "America/New_York";  // five hours behind UTC in all of January
constexpr Stamp minute = 60'000;
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);  // the 1st is a Monday

// A clock on a day of January 2029, such as 1830. 2400 is the midnight behind the day.
constexpr Stamp at(int day, int clock) {
    return ((before_january + day) * 1440 + clock / 100 * 60 + clock % 100 + 300) * minute;
}
constexpr Stamp midnight_by_utc(int day) { return (before_january + day) * 1440 * minute; }

struct Row {
    const char* name;
    RowStamps how;
    Stamp stamp;
    int day;  // of January, 0 for none
};
struct Market {
    const char* name;
    std::string hours;
    std::vector<std::int32_t> off;
    std::vector<std::pair<std::int32_t, std::string>> own;  // hours of single dates
    SessionDates list;                                      // of all trading days
    std::vector<Row> rows;
};

constexpr auto plain = RowStamps::plain, own_close = RowStamps::own_close, close_before = RowStamps::close_before,
               last_close = RowStamps::last_close;

// The 24th is a Wednesday off, and Friday, the 26th, is over at noon.
const std::vector<Market> markets{
    {"an evening in front of each day", "1800-1700:23456", {20290124}, {{20290126, "1800-1200"}}, {},
     {{"at its opening", plain, at(22, 1800), 23},
      {"at a Monday's opening", plain, at(21, 1800), 22},
      {"a date", plain, at(23, 0), 23},
      {"a date by UTC, an hour behind the opening", plain, midnight_by_utc(23), 23},
      {"a date that is off", plain, at(24, 0), 25},
      {"a Sunday's date", plain, at(28, 0), 29},
      {"inside the day", plain, at(23, 1000), 23},
      {"between two days", plain, at(22, 1730), 23},
      {"between two days, with a day off", plain, at(23, 1730), 25},
      {"behind an early close", plain, at(26, 1500), 29},
      {"where it ends", own_close, at(23, 1700), 23},
      {"where it ends early", own_close, at(26, 1200), 26},
      {"at the usual close of a day that has ended early", own_close, at(26, 1700), 26},
      {"at the midnight behind it", own_close, at(23, 2400), 23},
      {"at the close in front", close_before, at(22, 1700), 23},
      {"at the close in front, with a day off", last_close, at(23, 1700), 25},
      {"at an early close in front", last_close, at(26, 1200), 29},
      {"at the usual close, and the day in front has ended early", last_close, at(26, 1700), 29},
      {"on the Sunday in front", close_before, at(28, 1700), 29},
      {"with the date in front of its own", last_close, at(22, 0), 23}}},
    {"early and late trading", "0400-2000:23456", {}, {}, {},
     {{"a date by UTC, while the day in front still trades", plain, midnight_by_utc(23), 23},
      {"in the night", plain, at(22, 2300), 23}}},
    {"a break at noon", "0930-1200,1300-1600:23456", {}, {}, {}, {{"in the break", plain, at(23, 1230), 23}}},
    {"round the clock", "24x7", {}, {}, {},
     {{"at a midnight that opens a day", plain, at(24, 0), 24},
      {"at the midnight that ends it", own_close, at(24, 0), 23}}},
    // It leaves the 24th out, and the 25th is short.
    {"a list of all trading days", "0930-1600:23456", {}, {},
     {{at(23, 930), at(23, 1600)}, {at(25, 1100), at(25, 1300)}, {at(26, 930), at(26, 1600)}},
     {{"a date that isn't on it", plain, at(24, 0), 25},
      {"at a late opening", plain, at(25, 1100), 25},
      {"at the usual opening of a day that opens late", plain, at(25, 930), 25},
      {"where a short day ends", own_close, at(25, 1300), 25},
      {"at that close", close_before, at(25, 1300), 26}}},
    {"hours that can't be read", "no hours", {}, {}, {},
     {{"a date", plain, at(23, 0), 0}, {"a close", last_close, at(23, 1700), 0}}},
};

std::string text(const std::optional<internal::TradingDay>& day) {
    return day ? "January " + std::to_string(day->date - before_january) : "no day";
}

bool check(const Market& market, const Row& row) {
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = market.hours;
    symbol.session_holidays = market.off;
    symbol.session_corrections = market.own;
    // The run has shown its rows, and none of them lies on the day off.
    const internal::RowsOfRun rows;
    const internal::TradingCalendarScope scope(nullptr, &market.list, &symbol, nullptr, nullptr, nullptr, nullptr,
                                               nullptr, nullptr, false, nullptr, &rows);
    const auto got = internal::trading_day_of_row(row.stamp, row.how, symbol.timezone, symbol.session);
    const auto right = row.day ? "January " + std::to_string(row.day) : std::string("no day");
    if (text(got) == right) return true;
    std::cerr << "FAIL " << market.name << ", " << row.name << ": expected " << right << ", got " << text(got) << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const auto& row : market.rows) ok &= check(market, row);
    return ok ? 0 : 1;
}
