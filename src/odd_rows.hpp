#pragma once

#include <pineforge/pineforge.h>
#include <pineforge/report_sink_writer.hpp>

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <string>

namespace pineforge {

// Rows of a price file that stand out, counted while it is read. OddRows in docker/pf_bars.py has the same kinds and
// the same words for the Python programs.
//
// zero: a price of exactly 0. Some price files write a time without a trade as a row of noughts, and a run would trade
// at that price. A market that trades below 0, such as a spread, can stand at 0, too. So in its file it is a price.
// crossed: a low above the high. No right file has such a row.
// outside: an open or a close that lies outside of the high and the low. TradingView's own data has such rows. How an
// order fills inside of such a bar isn't known, so a chart can't have one. A request only shows the four prices.
// A row with a price of 0 can be one of the other two as well.
struct OddRows {
    struct Kind {
        std::int64_t count = 0, place = 0;  // of the first one: its line, or in a binary file its number
        pf_bar_t first{};
    };
    Kind zero, crossed, outside;
    bool below_zero = false;

    // `place` is only asked for the first row of a kind.
    template<class Place>
    void look(const pf_bar_t& bar, Place place) {
        const double least = std::min(bar.open, bar.close), most = std::max(bar.open, bar.close);
        if (bar.low > 0 && bar.low <= least && most <= bar.high) return;
        const auto count = [&](Kind& kind) {
            if (kind.count++) return;
            kind.place = place();
            kind.first = bar;
        };
        below_zero = below_zero || bar.low < 0 || least < 0 || bar.high < 0;
        if (bar.open == 0 || bar.high == 0 || bar.low == 0 || bar.close == 0) count(zero);
        if (bar.low > bar.high) count(crossed);
        else if (bar.low > least || most > bar.high) count(outside);
    }
};

// The time of such a row, to stand behind its place.
inline std::string odd_row_time(std::int64_t stamp) {
    const std::time_t seconds = stamp / 1000 - (stamp % 1000 < 0);
    std::tm calendar{};
    char text[32];
    const bool told = ::gmtime_r(&seconds, &calendar) && calendar.tm_year > 0 && calendar.tm_year < 1000
        && std::strftime(text, sizeof text, "%Y-%m-%d %H:%M UTC", &calendar);
    return " (" + (told ? std::string(text) : std::to_string(stamp)) + ")";
}
// What to do about a price of 0.
constexpr char kLeaveZeroOut[] = "If nothing traded then, leave the row out; if this market really trades at 0, say "
                                 "`trades_at_zero`: true in its facts";
// Which price of a crossed row, or of one of the kind `outside`, lies where.
inline std::string odd_price_text(const pf_bar_t& bar) {
    using report_sink::f64;
    if (bar.low > bar.high) return "the low " + f64(bar.low) + " lies above the high " + f64(bar.high);
    const bool open = bar.open < bar.low || bar.open > bar.high;
    const double price = open ? bar.open : bar.close;
    return (open ? "the open " : "the close ") + f64(price)
        + (price < bar.low ? " lies below the low " + f64(bar.low) : " lies above the high " + f64(bar.high));
}
// What to do about an open or a close outside of the high and the low, where that is refused.
constexpr char kWidenRow[] = ". TradingView's own data has such rows: widen high and low so that they hold open and "
                             "close, or take the row out";

} // namespace pineforge
