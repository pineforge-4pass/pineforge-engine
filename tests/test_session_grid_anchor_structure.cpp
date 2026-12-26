#include <pineforge/bar.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <cstdio>

namespace {
namespace nc = pineforge::native_calendar;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kDay = 1440 * kMinute;
constexpr std::int64_t kTuesday = 1704153600000LL;  // 2024-01-02 00:00 UTC

constexpr std::int64_t stamp(int hhmm) {
    return kTuesday + (hhmm / 100 * 60 + hhmm % 100) * kMinute;
}

enum class Sample { traded, gap };
// Whether windows joined by a comma lie on one grid or, read as written, each on its own.
enum class Reading { one_grid, as_written };

bool check(const char* session, const char* tf, int hhmm, int label, Sample sample = Sample::traded,
           Reading reading = Reading::one_grid) {
    const bool as_written = reading == Reading::as_written;
    const auto calendar = as_written ? nc::parse_session(session, "UTC", nc::as_written)
                                     : nc::parse_session(session, "UTC");
    const auto target = nc::parse_timeframe(tf);
    if (!calendar || !target) {
        std::printf("NOT COMPARED %s %s at %04d: need session=1 timeframe=1, got %d %d\n",
                    session, tf, hhmm, bool(calendar), bool(target));
        return false;
    }

    const pineforge::Bar bar{1, 1, 1, 1, 1, stamp(hhmm)};
    auto next = bar;
    next.timestamp += kDay;
    const bool traded = nc::in_session(*calendar, bar.timestamp);
    const bool next_traded = nc::in_session(*calendar, next.timestamp);
    const bool want_traded = sample == Sample::traded;
    if (traded != want_traded || next_traded != want_traded) {
        std::printf("NOT COMPARED %s %s at %04d: need membership %d %d, got %d %d\n",
                    session, tf, hhmm, want_traded, want_traded, traded, next_traded);
        return false;
    }

    auto agg = as_written ? pineforge::TimeframeAggregator(tf, "1", "UTC", session, nc::as_written)
                          : pineforge::TimeframeAggregator(tf, "1", "UTC", session);
    std::int64_t open;
    if (want_traded) {
        // Wednesday's input closes Tuesday's sparse aggregate.
        agg.feed(bar);
        const auto completed = agg.feed(next);
        if (!completed.is_complete || completed.sub_bar_count != 1) {
            std::printf("NOT COMPARED %s %s at %04d: need complete=1 children=1, got %d %d\n",
                        session, tf, hhmm, completed.is_complete, completed.sub_bar_count);
            return false;
        }
        open = completed.bar.timestamp;
    } else {
        // A gap has a grid label but no input bar to publish.
        open = agg.bucket_open_ms(bar.timestamp);
    }
    const auto interval = nc::interval_containing(*calendar, *target, bar.timestamp);
    if (!interval) {
        std::printf("NOT COMPARED %s %s at %04d: need interval=1, got 0\n", session, tf, hhmm);
        return false;
    }
    const auto expected = stamp(label);
    const bool ok = open == expected && interval->open_ms == expected;
    std::printf("%s %s %s at %04d: want %04d, aggregator %lld, calendar %lld\n",
                ok ? "PASS" : "FAIL", session, tf, hhmm, label,
                static_cast<long long>(open), static_cast<long long>(interval->open_ms));
    return ok;
}

bool check_night_and_day(const char* session, int night_label, int day_label) {
    const bool night = check(session, "60", 50, night_label);
    const bool day = check(session, "60", 855, day_label);
    return night && day;
}

bool check_traded_and_gap(const char* session, int at, int label, int gap_at, int gap_label) {
    const bool traded = check(session, "60", at, label);
    const bool gap = check(session, "60", gap_at, gap_label, Sample::gap);
    return traded && gap;
}
}  // namespace

int main() {
    bool ok = true;
    // Each expectation below is engine behaviour, not a TradingView measurement.
    // At 00:50 the cell starts at 16:40 + 8h = 00:40. At 08:55 it starts at the 08:10 reopen.
    ok &= check_night_and_day("1640-0430,0810-1355", 40, 810);
    // The weekday mask admits both dates: 16:40 + 8h = 00:40; 08:10 + 0h = 08:10.
    ok &= check_night_and_day("1640-0430,0810-1355:23456", 40, 810);
    // Day listed first: 00:50 is still 10 min into the 00:40 night cell, 08:55 is 45 min past 08:10.
    ok &= check_night_and_day("0810-1355,1640-0430", 40, 810);
    // The weekday mask admits the reversed pair too: 16:40 + 8h = 00:40; 08:10 + 0h = 08:10.
    ok &= check_night_and_day("0810-1355,1640-0430:23456", 40, 810);

    // 17:25 + 7h = 00:25 contains 00:50; 08:45 + 0h = 08:45 contains 08:55.
    ok &= check_night_and_day("1725-0500,0845-1345", 25, 845);
    // On these weekdays the cells still start at 17:25 + 7h = 00:25 and 08:45 + 0h = 08:45.
    ok &= check_night_and_day("1725-0500,0845-1345:23456", 25, 845);
    // 15:00 + 9h = 00:00 contains 00:50; the first day cell starts at 08:45.
    ok &= check_night_and_day("1500-0500,0845-1345", 0, 845);
    // The mask admits the same cells: 15:00 + 9h = 00:00 and 08:45 + 0h = 08:45.
    ok &= check_night_and_day("1500-0500,0845-1345:23456", 0, 845);
    // Day listed first: the same cells. One grid from 08:45 would have a cell at 00:45.
    ok &= check_night_and_day("0845-1345,1500-0500", 0, 845);

    // #1407: 09:30 + 1h = 10:30. After the close, 09:30 + 7h = 16:30, past the last cell at 15:30.
    ok &= check_traded_and_gap("0930-1600", 1035, 1030, 1640, 1630);
    // 17:00 + 1h = 18:00. The next day, +23h = 16:00, past the last traded cell at 15:00.
    ok &= check_traded_and_gap("1700-1600", 1820, 1800, 1620, 1600);
    // Both hourly grids have an 18:00 cell.
    ok &= check("1800-1700", "60", 1815, 1800);
    // expectation corrected: 17:00 -> 18:00, because the count begins where the hours begin.
    ok &= check("1800-1700", "240", 1815, 1800);
    // With hours from 17:00 it begins there, also when the first trade comes at 18:00.
    ok &= check("1700-1700", "240", 1815, 1700);
    // 09:15 + 1h = 10:15. After the close, +7h = 16:15, past the last traded cell at 15:15.
    ok &= check_traded_and_gap("0915-1530", 1025, 1015, 1620, 1615);

    // expectation corrected: 13:00 and 08:30 -> 12:30 and 08:00, because windows joined by a
    // comma count from the first one's open (native-engine.md: "Windows joined by a comma lie on
    // one grid").
    // 09:30 + 3h = 12:30 contains 13:10, despite trading reopening at 13:00.
    ok &= check("0930-1130,1300-1600", "60", 1310, 1230);
    ok &= check("0930-1200,1300-1600", "60", 1010, 930);
    // 18:00 + 18h = 12:00 at the reopen. In the gap, +9h = 03:00, past the last night cell at 01:00.
    ok &= check_traded_and_gap("1800-0200,1200-1300", 1210, 1200, 310, 300);
    // Count through the break from 19:00: 19:00 + 13h = 08:00 contains the traded minute 08:40.
    ok &= check("1900-0745,0830-1320", "60", 840, 800);
    // The count begins at 19:00 with 08:30 listed first, too, and the 19:00 cell contains 19:40.
    // expectation corrected: 19:30 -> 19:00, because "a part over midnight ends on its trading date,
    // wherever it stands in the text" (native-engine.md, "Session strings"), so the night opens the day.
    ok &= check("0830-1320,1900-0745", "60", 1940, 1900);

    // Read as written, each comma restarts at the next regular open.
    ok &= check("0930-1130,1300-1600", "60", 1310, 1300, Sample::traded, Reading::as_written);
    ok &= check("1900-0745,0830-1320", "60", 840, 830, Sample::traded, Reading::as_written);
    ok &= check("0830-1320,1900-0745", "60", 1940, 1900, Sample::traded, Reading::as_written);
    return ok ? 0 : 1;
}
