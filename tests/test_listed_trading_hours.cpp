#include <pineforge/compat/pine/intraday_cap.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// A session text can list its hours by trading date. The hours of an instant
// are those of the listed date whose session opened last. A night opens on the
// listed date before its own: Monday's opens on Friday, and runs on into a
// Saturday that has no hours.
// The session flags and timeframe.change("D") were measured on TradingView.
// The hours, dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr char hong_kong[] = "Asia/Hong_Kong";
// Night 18:30-03:15 and day 10:15-14:30, joined by U or apart by a comma.
constexpr char joined[] = "1830F-0315U1015-1430:3456|1830F3-0315F2U1015-1430:2";
constexpr char apart[] = "1830F-0315,1015-1430:3456|1830F3-0315F2,1015-1430:2";
// The same market in one entry.
constexpr char joined_in_one[] = "1830F-0315U1015-1430:23456";
constexpr char apart_in_one[] = "1830F-0315,1015-1430:23456";
// A market that adds a night with Tuesday 2001-01-16.
constexpr char changed[] = "1015-1430:23456#20010116/1830F-0315U1015-1430:23456";
// Hours that name no days. Joined by U, the week opens on Sunday evening. The
// night opens a quarter of an hour later from Tuesday 2001-01-16.
constexpr char no_days[] = "1900-0745U0830-1315#20010116/1915-0745U0830-1315";

// Minutes from midnight on Friday 2001-01-12, on the exchange clock.
constexpr int step = 15, day = 24 * 60;
constexpr int morning = 10 * 60 + 15, last_by_day = 14 * 60 + 15;
constexpr int night = 18 * 60 + 30, last_by_night = day + 3 * 60;
constexpr int saturday = day, sunday = 2 * day, monday = 3 * day, tuesday = 4 * day;
constexpr int wednesday = 5 * day, thursday = 6 * day, week = 7 * day;
constexpr Stamp friday = native_calendar::native_civil_days(2001, 1, 12);

constexpr Stamp stamp(int minute) {
    return ((friday * 24 - 8) * 60 + minute) * 60'000;  // Hong Kong is at UTC+8
}

// The calendar alone: whose hours an instant reads, and whether they trade.
bool opened_last() {
    struct Instant {
        const char* name;
        const char* session;
        int minute, date;  // the trading date in days from Friday
        bool trades;
    };
    const Instant instants[] = {
        {"Friday's night, on Saturday", joined, saturday + 30, 3, true},
        {"Sunday noon", joined, monday - day / 2, 3, false},
        {"Monday by day", joined, monday + morning, 3, true},
        {"Monday's evening", joined, monday + night, 4, true},
        // Up to Monday the old hours have no night. The evening before the
        // change already reads the new date's.
        {"Friday's evening, old hours", changed, night, 0, false},
        {"the evening before the change", changed, monday + night, 4, true},
        // No days named: Friday's evening is shut and Sunday's is Monday's, in
        // the week of the change and in the next one.
        {"Friday's evening, no days named", no_days, 20 * 60, 0, false},
        {"Sunday's evening, no days named", no_days, sunday + 19 * 60, 3, true},
        {"Friday's evening, later night", no_days, week + 20 * 60, 7, false},
        {"Sunday's evening, later night", no_days, week + sunday + 19 * 60 + 15, 10, true},
    };
    bool ok = true;
    for (const auto& want : instants) {
        const auto calendar = native_calendar::parse_session(want.session, hong_kong);
        if (!calendar) {
            std::cerr << "NOT COMPARED " << want.name << ": the session was refused\n";
            return false;
        }
        const auto date = native_calendar::session_day_ordinal(*calendar, stamp(want.minute));
        const bool trades = native_calendar::in_session(*calendar, stamp(want.minute));
        if (date == friday + want.date && trades == want.trades) continue;
        std::cerr << "FAIL " << want.name << ": expected date " << friday + want.date << ", trades "
                  << want.trades << "; got " << date.value_or(-1) << ", " << trades << '\n';
        ok = false;
    }
    return ok;
}

// Where the day of the daily limits turns, from Friday 08:00 to Tuesday 08:00.
bool turns(const char* row, const char* session, const std::vector<int>& expected,
           bool also_while_closed = true) {
    const auto calendar = native_calendar::parse_session(session, hong_kong);
    if (!calendar) {
        std::cerr << "NOT COMPARED " << row << ": the session was refused\n";
        return false;
    }
    std::vector<int> got;
    bool rises = true;
    std::int64_t before = 0;
    for (int minute = 8 * 60; minute <= tuesday + 8 * 60; minute += step) {
        const auto at = stamp(minute);
        if (!also_while_closed && minute > 8 * 60 && !native_calendar::in_session(*calendar, at)) continue;
        const auto key = compat::pine::IntradayCap::session_day_key(at, session, hong_kong);
        if (minute > 8 * 60 && key != before) {
            got.push_back(minute);
            rises &= before < key;
        }
        before = key;
    }
    if (rises && got == expected) return true;
    std::cerr << "FAIL " << row << ": expected higher keys from minutes";
    for (int minute : expected) std::cerr << ' ' << minute;
    std::cerr << "; got" << (rises ? "" : " a lower one, new keys from");
    for (int minute : got) std::cerr << ' ' << minute;
    std::cerr << '\n';
    return false;
}

// What a script reads on the last bar before a pause and the first one after.
struct Pause {
    bool last, first, change;
};

class Chart final : public source::PineStrategyHost {
public:
    struct Row {
        Stamp time, date;
        bool market, first, last, change;
    };

    explicit Chart(const char* session) {
        set_syminfo_timezone(hong_kong);
        set_syminfo_session(session);
    }

    // The 15-minute bars of one window. The price counts the bars.
    void window(int first, int last) {
        for (int minute = first; minute <= last; minute += step) {
            const double price = 100 + static_cast<double>(bars_.size());
            bars_.push_back({price, price, price, price, 1, stamp(minute)});
        }
    }

    bool play(const char* row) {
        run(bars_.data(), static_cast<int>(bars_.size()), "15", "15");
        bool ok = !last_run_status() && last_error().empty() && rows_.size() == bars_.size();
        for (std::size_t i = 0; ok && i < bars_.size(); ++i) ok = rows_[i].time == bars_[i].timestamp;
        if (ok) return true;
        std::cerr << "NOT COMPARED " << row << ": expected status 0, no error, " << bars_.size()
                  << " bars at their own times; got " << last_run_status() << ", '" << last_error()
                  << "', " << rows_.size() << " bars\n";
        return false;
    }

    const Row& at(int minute) const {
        return *std::find_if(rows_.begin(), rows_.end(),
                             [&](const Row& row) { return row.time == stamp(minute); });
    }

    bool pause(const char* row, const char* name, int before, int after, const Pause& want) const {
        const Pause got{at(before).last, at(after).first, at(after).change};
        if (got.last == want.last && got.first == want.first && got.change == want.change) return true;
        std::cerr << "FAIL " << row << ", " << name << ": expected last/first/change " << want.last
                  << '/' << want.first << '/' << want.change << ", got " << got.last << '/'
                  << got.first << '/' << got.change << '\n';
        return false;
    }

    // The daily bars that the request has completed.
    const std::vector<Bar>& daily() const { return daily_; }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) daily_.push_back(bar);
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const bool change = !rows_.empty()
            && tf_change(rows_.back().time, time, "D", syminfo_.timezone, syminfo_.session);
        rows_.push_back({time, pine_time_tradingday_calendar(time), session_ismarket_,
                         session_isfirstbar_, session_islastbar_, change});
    }

    std::vector<Bar> bars_, daily_;
    std::vector<Row> rows_;
};

constexpr Pause new_day{true, true, true}, same_session{false, false, false};
// A comma starts a new session, but not a new day.
constexpr Pause new_session{true, true, false};

// Friday by day to Monday's night. Friday's night and Monday by day are one
// trading day, with the pause over the weekend inside it.
bool weekend(const char* row, const char* session, const Pause& over_the_weekend) {
    Chart chart(session);
    chart.window(morning, last_by_day);
    chart.window(night, last_by_night);
    chart.window(monday + morning, monday + last_by_day);
    chart.window(monday + night, monday + last_by_night);
    if (!chart.play(row)) return false;
    bool ok = chart.pause(row, "Friday's evening", last_by_day, night, new_day);
    ok &= chart.pause(row, "Monday's morning", last_by_night, monday + morning, over_the_weekend);
    ok &= chart.pause(row, "Monday's evening", monday + last_by_day, monday + night, new_day);

    const Stamp date = (friday + 3) * 86'400'000;
    for (int minute : {night, saturday + 30, monday + morning}) {
        const auto& got = chart.at(minute);
        if (got.market && got.date == date) continue;
        std::cerr << "FAIL " << row << ", minute " << minute << ": expected market 1, time_tradingday "
                  << date << "; got " << got.market << ", " << got.date << '\n';
        ok = false;
    }
    // Without a daily feed the request builds its bars from the chart's. Friday's
    // 17 bars come first. Monday's daily bar holds the 35 of the night and the
    // 17 by day, 52 in all, from the price 100 + 17 to 100 + 17 + 52 - 1.
    const auto& daily = chart.daily();
    const auto got = std::find_if(daily.begin(), daily.end(),
                                  [](const Bar& bar) { return bar.timestamp == stamp(night); });
    if (got != daily.end() && got->open == 117 && got->close == 168 && got->volume == 52) return ok;
    std::cerr << "FAIL " << row << ": expected a daily bar at " << stamp(night)
              << " with open/close/volume 117/168/52; got " << daily.size() << " daily bars";
    for (const auto& bar : daily)
        std::cerr << ", " << bar.timestamp << ' ' << bar.open << '/' << bar.close << '/' << bar.volume;
    std::cerr << '\n';
    return false;
}

// Wednesday is a holiday, so its hours belong to Thursday. That day begins with
// Tuesday's evening, and the evening after the holiday begins no other.
bool holiday() {
    constexpr char row[] = "joined, a holiday on Wednesday";
    Chart chart(joined);
    if (!chart.add_session_holiday(20010117)) {
        std::cerr << "NOT COMPARED " << row << ": the holiday was refused\n";
        return false;
    }
    for (int date : {tuesday, wednesday, thursday}) {
        chart.window(date + morning, date + last_by_day);
        chart.window(date + night, date + last_by_night);
    }
    if (!chart.play(row)) return false;
    bool ok = chart.pause(row, "Tuesday's evening", tuesday + last_by_day, tuesday + night, new_day);
    ok &= chart.pause(row, "Wednesday's evening", wednesday + last_by_day, wednesday + night, same_session);
    ok &= chart.pause(row, "Thursday's evening", thursday + last_by_day, thursday + night, new_day);
    return ok;
}

// Hours that name no days, joined by U: Monday's day begins with the first bar
// of Sunday's evening, in the week of the change and in the next one.
bool week_opens_on_sunday() {
    constexpr char row[] = "joined, no days named";
    constexpr int by_day = 8 * 60 + 30, last_bar = 13 * 60, last_at_night = 7 * 60 + 30;
    const auto evening = [](int start) { return start + sunday + 19 * 60 + (start ? 15 : 0); };
    Chart chart(no_days);
    for (int start : {0, week}) {
        chart.window(start + by_day, start + last_bar);  // Friday
        chart.window(evening(start), start + monday + last_at_night);
        chart.window(start + monday + by_day, start + monday + last_bar);
    }
    if (!chart.play(row)) return false;
    bool ok = true;
    for (int start : {0, week}) {
        const int midnight = start + monday;
        ok &= chart.pause(row, "Sunday's evening", start + last_bar, evening(start), new_day);
        ok &= chart.pause(row, "Monday's morning", midnight + last_at_night, midnight + by_day, same_session);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = opened_last();
    // Joined by U, a day begins with its night. After a comma every window is
    // a day of the limits. Midnight is neither.
    const std::vector<int> nights{night, monday + night};
    const std::vector<int> windows{morning, night, monday + morning, monday + night};
    ok &= turns("joined", joined, nights);
    ok &= turns("apart", apart, windows);
    ok &= weekend("joined", joined, same_session);
    ok &= weekend("apart", apart, new_session);
    ok &= holiday();
    ok &= week_opens_on_sunday();
    // One entry says the same. Its key also turns on the days without hours
    // after a comma, where no bar can read it.
    ok &= turns("joined, one entry", joined_in_one, nights);
    ok &= turns("apart, one entry", apart_in_one, windows, false);
    ok &= weekend("apart, one entry", apart_in_one, new_session);
    return ok ? 0 : 1;
}
