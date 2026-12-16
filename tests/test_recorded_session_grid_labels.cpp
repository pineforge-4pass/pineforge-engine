// Check the regular open, the declared grid and the end of a session.
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/native_calendar_memo.hpp"

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>

namespace {
namespace nc = pineforge::native_calendar;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kDay = 24 * 60 * kMinute;
constexpr std::int64_t kMonday = 4 * kDay;  // 1970-01-05 00:00 UTC
constexpr int hm(int hour, int minute) { return 60 * hour + minute; }

struct Row {
    const char* windows;
    int minute;
    int label;
    int calendar_label = label;
};

bool check(const Row& row, const char* mask) {
    const std::string session = std::string(row.windows) + mask;
    const auto calendar = nc::parse_session(session, "UTC");
    const auto target = nc::parse_timeframe("240");
    const auto input_tf = nc::parse_timeframe("1");
    const auto at = kMonday + row.minute * kMinute;
    const auto want = kMonday + row.label * kMinute;
    const auto calendar_open = kMonday + row.calendar_label * kMinute;
    if (!calendar || !target || !input_tf || !nc::in_session(*calendar, at)
        || !nc::in_session(*calendar, at + kDay)) {
        std::printf("NOT COMPARED %s at %02d:%02d: expected two traded minutes\n",
                    session.c_str(), row.minute / 60, row.minute % 60);
        return false;
    }

    // The same traded minute on Tuesday closes Monday's sparse aggregate.
    const pineforge::Bar bar{1, 1, 1, 1, 1, at};
    auto next = bar;
    next.timestamp += kDay;
    pineforge::TimeframeAggregator agg("240", "1", "UTC", session);
    agg.feed(bar);
    const auto aggregate = agg.feed(next);

    pineforge::FixedPeriodClock clock;
    clock.cursor_ms = at;
    agg.observe_fixed(clock, bar);
    const auto fixed = agg.next_fixed_completion(clock, next.timestamp);

    nc::SessionDayMemo memo;
    const auto plain = nc::interval_containing(*calendar, *target, *input_tf, at);
    const auto cached = nc::interval_containing(*calendar, *target, *input_tf, at, memo);
    if (!aggregate.is_complete || aggregate.sub_bar_count != 1
        || !fixed || !fixed->is_complete || fixed->sub_bar_count != 1 || !plain || !cached) {
        std::printf("NOT COMPARED %s at %02d:%02d: missing completion or interval\n",
                    session.c_str(), row.minute / 60, row.minute % 60);
        return false;
    }

    const bool ok = aggregate.bar.timestamp == want && fixed->bar.timestamp == want
        && plain->open_ms == calendar_open && cached->open_ms == calendar_open;
    std::printf("%s %s at %02d:%02d want %02d:%02d, calendar %02d:%02d\n", ok ? "PASS" : "FAIL",
                session.c_str(), row.minute / 60, row.minute % 60, row.label / 60, row.label % 60,
                row.calendar_label / 60, row.calendar_label % 60);
    if (!ok) {
        std::printf("  ms from midnight: aggregator=%lld fixed=%lld calendar=%lld memo=%lld\n",
                    static_cast<long long>(aggregate.bar.timestamp - kMonday),
                    static_cast<long long>(fixed->bar.timestamp - kMonday),
                    static_cast<long long>(plain->open_ms - kMonday),
                    static_cast<long long>(cached->open_ms - kMonday));
    }
    return ok;
}
struct Cell {
    int at, open, close;
};

bool marked_hours(const char* session, int year, int first, int close,
                  std::initializer_list<Cell> cells, int minutes = 60) {
    const auto calendar = nc::parse_session(session, "UTC");
    const auto frame = nc::parse_timeframe(std::to_string(minutes));
    if (!calendar || !frame) {
        std::fprintf(stderr, "NOT COMPARED %s: expected session and timeframe, got %d and %d\n",
                     session, bool(calendar), bool(frame));
        return false;
    }
    const auto midnight = nc::native_civil_days(year, 1, 2) * kDay;
    const auto at = [midnight](int hhmm) { return midnight + hm(hhmm / 100, hhmm % 100) * kMinute; };
    nc::SessionDayMemo memo;
    bool ok = true;
    for (const auto& cell : cells) {
        const auto t = at(cell.at);
        const auto native = nc::interval_containing(*calendar, *frame, t);
        const auto cached = nc::interval_containing(*calendar, *frame, t, memo);
        const auto open = pineforge::session_intraday_bucket_open_ms(t, minutes * 60, "UTC", session);
        const auto end = pineforge::session_intraday_bucket_end_ms(t, minutes * 60, "UTC", session);
        const auto day = pineforge::CalendarPeriod::DAY;
        if (!native || !cached || native->open_ms != at(cell.open) || cached->open_ms != at(cell.open)
            || native->next_period_open_ms != at(cell.close) || cached->next_period_open_ms != at(cell.close)
            || open != at(cell.open) || end != at(cell.close)
            || pineforge::session_period_open_ms(t, "UTC", session, day) != at(first)
            || pineforge::session_period_close_ms(t, "UTC", session, day) != at(close)) {
            std::fprintf(stderr, "FAIL %s at %d: expected %d to %d, got %lld to %lld minutes\n",
                         session, cell.at, cell.open, cell.close,
                         static_cast<long long>((open - midnight) / kMinute),
                         static_cast<long long>((end - midnight) / kMinute));
            ok = false;
        }
    }
    return ok;
}

int hhmm(int minute) { return minute / 60 * 100 + minute % 60; }

bool joined_extensions() {
    // recorded TradingView session text
    const char* session = "0930-1200A0900E0920-1206U1300-1600E1300-1611";
    const auto calendar = nc::parse_session(session, "UTC");
    if (!calendar || calendar->windows().size() != 2) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 2 windows, got %zu\n", session,
                     calendar ? calendar->windows().size() : std::size_t{0});
        return false;
    }
    const auto& morning = calendar->windows().front();
    const auto& afternoon = calendar->windows().back();
    const auto line = [&](int hours) { return hhmm(morning.anchor_minutes() + 60 * hours); };
    const int first = hhmm(morning.start_minutes()), close = hhmm(afternoon.end_minutes());
    const int lunch = hhmm(morning.extended_end_minutes()), last = hhmm(afternoon.extended_end_minutes());
    // The next hourly cell is empty. The wider cell reaches the next open.
    bool ok = marked_hours(session, 2025, first, close,
        {{first, first, line(1)}, {line(1), line(1), line(2)}, {line(2), line(2), lunch},
         {line(4), line(4), line(5)}, {line(5), line(5), line(6)}, {line(6), line(6), last}});
    ok &= marked_hours(session, 2025, first, close,
        {{first, first, line(2)}, {line(2), line(2), line(4)},
         {line(4), line(4), line(6)}, {line(6), line(6), last}}, 120);
    return ok;
}

bool night_grid() {
    // Compare the same regular windows with and without a grid anchor.
    const char* anchored = "1715-0300A1700U0915-1200E0914-1200U1300-1630E1259-1630";
    const char* regular = "1715-0300U0915-1200E0914-1200U1300-1630E1259-1630";
    const auto calendar = nc::parse_session(anchored, "UTC");
    if (!calendar || calendar->windows().size() != 3) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 3 windows, got %zu\n", anchored,
                     calendar ? calendar->windows().size() : std::size_t{0});
        return false;
    }
    const int start = calendar->windows().front().start_minutes();
    const int first = hhmm(start), close = hhmm(24 * 60 + calendar->windows().back().end_minutes());
    const int hour = start - start % 60;
    bool ok = marked_hours(anchored, 2025, first, close,
        {{first, first, hhmm(hour + 60)}, {hhmm(hour + 60), hhmm(hour + 60), hhmm(hour + 120)}});
    ok &= marked_hours(regular, 2025, first, close,
        {{first, first, hhmm(start + 60)}, {hhmm(start + 60), hhmm(start + 60), hhmm(start + 120)}});
    return ok;
}

bool marked_sessions() {
    // Hours beyond 23 are on the next date.
    bool ok = marked_hours("1730-0300A1700U0930-1200U1300-1630", 2025, 1730, 4030,
        {{1730,1730,1800}, {1800,1800,1900}, {2659,2600,2700}, {3330,3300,3400},
         {3400,3400,3500}, {3559,3500,3600}, {3700,3700,3800}, {4000,4000,4030}});
    ok &= marked_hours("1730-0300U0930-1200U1300-1630", 2025, 1730, 4030,
        {{1730,1730,1830}, {2659,2630,2730}, {3330,3330,3430}, {3430,3430,3530},
         {3559,3530,3630}, {3700,3630,3730}, {4000,3930,4030}});
    for (const char* text : {"0930-1130S1300-1500", "0930-1130,1300-1500"})
        ok &= marked_hours(text, 2025, 930, 1500,
            {{930,930,1030}, {1030,1030,1130}, {1300,1300,1400}, {1400,1400,1500}});
    ok &= marked_hours("0930-1130E0925-1131S1300-1500E1300-1501", 2025, 930, 1500,
        {{930,930,1030}, {1129,1030,1131}, {1300,1300,1400}, {1459,1400,1501}});
    ok &= marked_hours("0930-1200A0900U1300-1600", 2025, 930, 1600,
        {{930,930,1000}, {1000,1000,1100}, {1100,1100,1200}, {1300,1300,1400}, {1500,1500,1600}});
    const char* dated = "0900-1100#20200101/0900-1130U1230-1530";
    ok &= marked_hours(dated, 2019, 900, 1100, {{900,900,1000}, {1059,1000,1100}});
    ok &= marked_hours(dated, 2025, 900, 1530, {{1129,1100,1200}, {1230,1200,1300}, {1500,1500,1530}});
    const char* changes = "0900-1100#20200102/0930-1130A0900#20250102/1000-1200";
    const auto parsed = nc::parse_session(changes, "UTC");
    if (!parsed || parsed->windows().size() != 3) {
        std::fprintf(stderr, "NOT COMPARED dated session: expected 3 windows, got %zu\n",
                     parsed ? parsed->windows().size() : std::size_t{0});
        return false;
    }
    const auto starts = [&](std::int64_t date, int expected) {
        const auto& windows = parsed->windows(date);
        if (windows.size() != 1) {
            std::fprintf(stderr, "NOT COMPARED day %lld: expected 1 window, got %zu\n",
                         static_cast<long long>(date), windows.size());
            return false;
        }
        return windows.front().start_minutes() == expected;
    };
    ok &= starts(nc::native_civil_days(2020, 1, 1), hm(9, 0));
    ok &= starts(nc::native_civil_days(2020, 1, 2), hm(9, 30));
    ok &= starts(nc::native_civil_days(2025, 1, 2), hm(10, 0));
    ok &= marked_hours(changes, 2020, 930, 1130, {{930,930,1000}, {1100,1100,1130}});
    ok &= marked_hours(changes, 2025, 1000, 1200, {{1000,1000,1100}, {1100,1100,1200}});
    return ok;
}
}  // namespace

int main() {
    // A comma restarts even in the last minutes of the previous day's cycle.
    constexpr Row rows[] = {
        {"1800-1700,1720-1740", hm(18, 15), hm(18, 0)},
        {"1800-1700,1720-1740", hm(17, 25), hm(17, 20)},
        // Session-grid special of #1407, kept for 2.0.0; a 1800-1700 session's day opens at 18:00 without it; removed in 2.0.1.
        {"1800-1700", hm(18, 15), hm(17, 0), hm(18, 0)},
        {"0930-1200,1300-1600,1630-1700", hm(13, 45), hm(13, 0)},
        {"0930-1200,1300-1600,1630-1700", hm(16, 45), hm(16, 30)},
        {"0930-1200,1300-1600", hm(13, 45), hm(13, 0)},
    };
    int failures = marked_sessions() ? 0 : 1;
    if (!joined_extensions()) ++failures;
    if (!night_grid()) ++failures;
    for (const auto& row : rows) {
        for (const char* mask : {"", ":23456"}) {
            if (!check(row, mask)) ++failures;
        }
    }
    return failures != 0;
}
