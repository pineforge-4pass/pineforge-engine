#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Weeks and months on file can be cut some hours behind the opening of their first session. "On a chart of hours the
// prices of the rows show it: such a bar closes at the last price ahead of the next stamp, and the next bar opens with
// the row there" (docs/pages/mtf.md). But so does each whole bar that is stamped with its first row. Behind a Saturday
// that trades by itself, with Friday's night, the week or the month begins on Monday's morning, inside a session of the
// usual hours. That is one bar, and the others are stamped where the hours open. On the Sunday before there is a time
// at which each day opens, too, and a whole bar can be stamped there. A file that is cut can have some stamps there,
// too: at 22:00 UTC the hours of New York open in winter, and in summer it lies behind their opening. The dates and the
// prices are made up: the rows of an hour count from 1 on.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, day_ms = 24 * hour;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp a_monday = on(3, 5);
constexpr int weekday(Stamp date) { return static_cast<int>(((date - a_monday) % 7 + 7) % 7); }

struct Data {
    std::vector<Bar> rows, file;
};

void trade(std::vector<Bar>& rows, Stamp from, Stamp until) {
    for (Stamp at = from; at < until; at += hour) {
        const auto number = static_cast<double>(rows.size() + 1);
        rows.push_back({number, number + 0.5, number, number + 0.5, 1, at});
    }
}

// Each bar on file has the rows from its stamp up to the next one, and a volume of another source.
void write(Data& data, const std::vector<Stamp>& stamps) {
    for (const Bar& row : data.rows) {
        if (data.file.size() < stamps.size() && stamps[data.file.size()] <= row.timestamp) {
            data.file.push_back({row.open, row.high, row.low, row.close, 5000, stamps[data.file.size()]});
        }
        if (!data.file.empty()) data.file.back().high = data.file.back().close = row.close;
    }
}

// Eight hours ahead of UTC a date trades from 15:00 on the evening before to 5:00 and from 8:45 to 13:45, a Monday from
// Friday's evening on. But that evening belongs to the `saturday`, which trades by itself.
Data behind_a_saturday(Stamp first, Stamp last, Stamp saturday, bool of_weeks, bool from_sunday = false) {
    Data out;
    std::vector<Stamp> stamps;
    int month = 0;
    for (Stamp date = first; date <= last; ++date) {
        const int day = weekday(date);
        if (day > 4 && date != saturday) continue;
        const auto from = out.rows.size();
        if (date != saturday + 2) {
            const Stamp evening = (date - (day ? 1 : 3)) * day_ms + 7 * hour;
            trade(out.rows, evening, evening + 14 * hour);
        }
        trade(out.rows, date * day_ms + 45 * minute, date * day_ms + 5 * hour + 45 * minute);
        const int own = native_calendar::native_civil_date(date).month;
        const Stamp on_sunday = (date - 1) * day_ms + 7 * hour;
        if (of_weeks ? day == 0 : own != month)
            stamps.push_back(from_sunday && date == saturday + 2 ? on_sunday : out.rows[from].timestamp);
        month = own;
    }
    write(out, stamps);
    return out;
}

// In New York a date trades from 17:00 on the evening before to 17:00. The file is cut at 22:00 UTC on the last date of
// each month before. The clocks change on 11 March.
Data cut_at_one_time() {
    Data out;
    for (Stamp date = on(2, 1); date <= on(6, 15); ++date) {
        if (weekday(date) > 4) continue;
        const auto closes = [](Stamp day) { return day * day_ms + (day < on(3, 11) ? 22 : 21) * hour; };
        trade(out.rows, closes(date - 1), closes(date));
    }
    std::vector<Stamp> stamps;
    for (int month = 2; month <= 6; ++month) stamps.push_back((on(month, 1) - 1) * day_ms + 22 * hour);
    write(out, stamps);
    return out;
}

bool check(const char* name, const Data& data, CalendarPeriod unit, const char* zone, const char* hours, bool cut) {
    const bool got = internal::meet_at_stamps(data.file, unit, data.rows.data(), data.rows.size(), zone, hours);
    if (got == cut) return true;
    std::cerr << "FAIL [" << name << "]: a file of " << data.file.size() << " bars, expected "
              << (cut ? "cut" : "whole") << ", got " << (got ? "cut" : "whole") << '\n';
    return false;
}
}  // namespace

int main() {
    const char* const taipei = "Etc/GMT-8";
    const char* const nights = "1500-0500,0845-1345";
    bool ok = check("weeks, one behind a Saturday", behind_a_saturday(a_monday, on(4, 6), on(3, 24), true),
                    CalendarPeriod::WEEK, taipei, nights, false);
    ok &= check("weeks, one from a Sunday's evening on", behind_a_saturday(a_monday, on(4, 6), on(3, 24), true, true),
                CalendarPeriod::WEEK, taipei, nights, false);
    ok &= check("months, one behind a Saturday", behind_a_saturday(on(5, 1), on(7, 20), on(6, 30), false),
                CalendarPeriod::MONTH, taipei, nights, false);
    ok &= check("months from 22:00 UTC on", cut_at_one_time(), CalendarPeriod::MONTH, "America/New_York", "1700-1700",
                true);
    return ok ? 0 : 1;
}
