#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>
#include <string>

namespace pineforge {

// What a number of eight digits says in a column of times. Many files of days write a day as 20251201, and that is a
// date without a time, as 2025-12-01 is. But seconds have eight digits, too, from April 1970 to March 1973. A daily
// bar of those years opens on a whole five minutes, so its number ends in 00, which is no day of a month. A number
// that is neither a date nor a whole minute is no time at all. Made-up bars can stand on whole seconds, too.
enum class EightDigits { Time, Date, NoDate };
inline EightDigits eight_digits(std::int64_t number) {
    if (number < 10'000'000 || number > 99'999'999) return EightDigits::Time;
    const auto year = number / 10'000, month = number / 100 % 100, day = number % 100;
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    constexpr int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year >= 1900 && year <= 2100 && month >= 1 && month <= 12 && day >= 1
        && day <= days[month - 1] + (month == 2 && leap)) return EightDigits::Date;
    return number % 60 != 0 && number % 1'000 != 0 ? EightDigits::NoDate : EightDigits::Time;
}

// The times of a price file are milliseconds since 1970. Some exchanges write microseconds, and many programs seconds.
// A run that took them would have its bars thousands of years ahead or in January 1970, and a request would find no
// price for the chart's bars. So the file is refused. StampUnits in docker/pf_bars.py has the same rules and the same
// words for the Python programs.
class StampUnits {
    static constexpr std::int64_t end = 4'102'444'800'000, day = 86'400;
    std::int64_t width_, last_ = end;  // `end`: no row yet
    std::int64_t nearest_ = std::numeric_limits<std::int64_t>::max();  // the shortest way from one row to the next
    bool beside_ = true;               // whether every row lies beside 1970

    // Whether a time lies behind the year 2099. No bar opens there: by its size it is one in micro- or nanoseconds.
    static bool too_late(std::int64_t stamp) { return stamp >= end; }

public:
    // The length of a bar in seconds, or 0 where nobody has told the timeframe.
    explicit StampUnits(std::int64_t width) : width_(width) {}

    // Whether a number is no time in milliseconds, whatever the other rows have.
    static bool no_time(std::int64_t stamp) { return too_late(stamp) || eight_digits(stamp) != EightDigits::Time; }
    // Whether it lies in the seven weeks before or behind 1 January 1970, as all times of our days do in seconds.
    static bool beside_1970(std::int64_t stamp) { return -end / 1000 <= stamp && stamp <= end / 1000; }

    // The time of the next row. Nobody has looked yet whether the rows are in order, so each one counts.
    void add(std::int64_t stamp) {
        beside_ = beside_ && beside_1970(stamp);
        if (beside_ && last_ != end) nearest_ = std::min(nearest_, stamp - last_);
        last_ = stamp;
    }
    // Whether all of them are seconds. They lie beside 1970 then, and the bars stand a thousandth of their timeframe
    // apart, or of any usual one if nobody has told it. Both have to hold, because made-up bars often begin at 0 or at
    // 1,000. From one day to the next it can be 23 hours, where the clock changes, or five days, with a weekend and a
    // day off.
    bool seconds() const {
        if (!beside_ || last_ == end) return false;
        if (width_ <= 0) {
            constexpr std::int64_t usual[] = {60,    120,   180,   300,    600,    900, 1'800,
                                              2'700, 3'600, 7'200, 10'800, 14'400, day};
            return std::find(std::begin(usual), std::end(usual), nearest_) != std::end(usual);
        }
        if (width_ < day) return nearest_ == width_;
        return day * 5 / 6 <= nearest_ && nearest_ <= width_ + width_ / 28 + 4 * day;
    }

    // The refusal of such a time, to stand behind the file's name and the place of its row.
    static std::string text(std::int64_t stamp) {
        const std::string words = ": timestamp " + std::to_string(stamp);
        const auto eight = eight_digits(stamp);
        if (eight == EightDigits::Date)
            return words + " is a date without a time, which does not say when the bar opened; write that time in "
                           "milliseconds";
        if (eight == EightDigits::NoDate)
            return words + " is no date, and a price file has milliseconds; write each time in milliseconds since 1970";
        const std::string ours = ", and a price file has milliseconds; ", divide = "divide all times like this one by ";
        return words + " looks like " + (!too_late(stamp) ? "seconds" + ours + "multiply all times by 1000"
            : too_late(stamp / 1000) ? "nanoseconds" + ours + divide + "1000000"
                                     : "microseconds" + ours + divide + "1000");
    }
};

} // namespace pineforge
