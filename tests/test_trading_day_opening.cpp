#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/engine_internal.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

// A trading day opens with its first piece of trading that has bars. The hours
// only tell which trading date a piece belongs to. A date with hours of its own
// is a trading date with exactly these hours, also when it is listed as off.
// Trading on any other date that is off belongs to the next trading date.
// time("D") and its change, time_close("D"), the trading date, ta.vwap and a
// daily request read that day. The session flags go session by session.
// Recorded on TradingView. The hours, dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr char hong_kong[] = "Asia/Hong_Kong";  // UTC+8 all year
constexpr Stamp minute = 60'000, day_ms = 1440 * minute;

// Days from Friday 2001-01-12.
enum Date {
    Wed10 = -2, Thu11, Fri12, Sat13, Sun14, Mon15, Tue16, Wed17, Thu18, Fri19, Sat20, Sun21, Mon22,
    Tue23
};
constexpr Stamp friday = native_calendar::native_civil_days(2001, 1, 12);

constexpr Stamp at(int date, int hhmm) {
    return (((friday + date) * 24 - 8) * 60 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// What the first bar of a piece begins, and whether its last bar ends a
// session. A holiday's piece can stop before its hours end: not compared.
enum Begins { Nothing, Session, Day };
enum Ends { Inside, Last, NotCompared };

// The bars from `first` to `last`, and the trading day that all of them read.
struct Piece {
    Stamp first, last;
    Stamp opens, closes;
    int date;
    Begins begins;
    Ends ends;
};

// A date that is off, or one with hours of its own.
struct Special {
    std::int32_t date;
    const char* hours = nullptr;
};

struct Row {
    const char* name;
    const char* session;
    int minutes;  // of a bar
    std::vector<Special> dates;
    std::vector<Piece> pieces;
    // time("D") of the chart bar after the last one, where a row asks for it.
    Stamp next_day = 0;
    // The run also gets a daily feed: one bar for each day, at its opening.
    bool daily_feed = false;
};

class Chart final : public source::PineStrategyHost {
public:
    struct Read {
        Stamp time, opens, closes, date;
        bool change, first, last;
        double vwap;
    };
    std::vector<Read> reads;
    std::vector<Bar> daily;       // the daily bars that the request has completed
    std::size_t first_daily = 0;  // the bars read before the first of them
    Stamp ask_at = 0, next_day = 0;

    explicit Chart(const char* session) {
        set_syminfo_timezone(hong_kong);
        set_syminfo_session(session);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (daily.empty()) first_daily = reads.size();
        daily.push_back(bar);
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const bool change = !reads.empty() && tf_change(reads.back().time, time, "D", tz, hours);
        reads.push_back({time, pine_time(time, "D", "", "", session_timeframe(), tz, hours),
                         pine_time_close(time, "D", "", "", session_timeframe(), tz, hours),
                         pine_time_tradingday_calendar(time), change, session_isfirstbar_,
                         session_islastbar_, vwap_.compute(bar.close, bar.volume, time, tz, hours)});
        if (time == ask_at) next_day = pine_time_offset(time, -1, "D", "", "", 0, false);
    }

    ta::VWAP vwap_;
};

std::ostream& operator<<(std::ostream& out, const Chart::Read& read) {
    return out << "opening/close/date " << read.opens << '/' << read.closes << '/' << read.date
               << ", change/first/last " << read.change << '/' << read.first << '/' << read.last
               << ", vwap " << read.vwap;
}

std::ostream& operator<<(std::ostream& out, const std::vector<Bar>& daily) {
    for (const auto& bar : daily)
        out << " [" << bar.timestamp << ' ' << bar.open << ' ' << bar.close << ' ' << bar.volume << ']';
    return out;
}

// Flat bars of volume 1. The price counts them.
std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    for (const auto& piece : row.pieces)
        for (Stamp time = piece.first; time <= piece.last; time += row.minutes * minute) {
            const double price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1, time});
        }
    return bars;
}

// Whether the run took the dates and every bar.
bool play(Chart& chart, const Row& row, const std::vector<Bar>& bars) {
    for (const auto& special : row.dates) {
        if (special.hours ? chart.add_session_correction(special.date, special.hours)
                          : chart.add_session_holiday(special.date)) continue;
        std::cerr << "NOT COMPARED " << row.name << ": " << special.date << " was refused\n";
        return false;
    }
    std::vector<Bar> days;
    for (const auto& piece : row.pieces)
        if (row.daily_feed && piece.begins == Day) days.push_back({100, 100, 100, 100, 1, piece.opens});
    if (!days.empty() && !chart.set_native_security_feed("D", days.data(), static_cast<int>(days.size()))) {
        std::cerr << "NOT COMPARED " << row.name << ": the daily feed was refused\n";
        return false;
    }
    if (row.next_day) chart.ask_at = bars.back().timestamp;
    const auto tf = std::to_string(row.minutes);
    chart.run(bars.data(), static_cast<int>(bars.size()), tf, tf);
    bool ok = !chart.last_run_status() && chart.last_error().empty() && chart.reads.size() == bars.size();
    for (std::size_t i = 0; ok && i < bars.size(); ++i) ok = chart.reads[i].time == bars[i].timestamp;
    if (ok) return true;
    std::cerr << "NOT COMPARED " << row.name << ": expected status 0, no error, " << bars.size()
              << " bars at their own times; got " << chart.last_run_status() << ", '" << chart.last_error()
              << "', " << chart.reads.size() << " bars\n";
    return false;
}

// What a row compares: the values the chart reads, or a daily request as well.
enum Compare { ChartOnly, WithRequest };

bool check(const Row& row, Compare what = WithRequest, std::size_t* first_daily = nullptr) {
    const auto bars = bars_of(row);
    Chart chart(row.session);
    if (!play(chart, row, bars)) return false;
    if (first_daily) *first_daily = chart.first_daily;

    bool ok = true;
    std::vector<Bar> days;  // the daily bars by hand
    double sum = 0;
    std::size_t i = 0;
    for (const auto& piece : row.pieces) {
        if (piece.begins == Day) {
            days.push_back({bars[i].open, 0, 0, 0, 0, piece.opens});
            sum = 0;
        }
        auto& today = days.back();
        bool told = false;
        for (; i < bars.size() && bars[i].timestamp <= piece.last; ++i) {
            const auto time = bars[i].timestamp;
            const bool starts = time == piece.first, ends = time == piece.last;
            const auto& got = chart.reads[i];
            today.close = bars[i].close;
            today.volume += 1;
            sum += bars[i].close;
            const Chart::Read want{time, piece.opens, piece.closes, (friday + piece.date) * day_ms,
                                   i > 0 && starts && piece.begins == Day, starts && piece.begins != Nothing,
                                   ends && (piece.ends == NotCompared ? got.last : piece.ends == Last),
                                   sum / today.volume};
            if (got.opens == want.opens && got.closes == want.closes && got.date == want.date
                && got.change == want.change && got.first == want.first && got.last == want.last
                && got.vwap == want.vwap) continue;
            // One line for each piece.
            if (!told) std::cerr << "FAIL " << row.name << ", bar " << i << " at " << time << ": expected "
                                 << want << "; got " << got << '\n';
            told = true;
            ok = false;
        }
    }

    // Requested bars count from midnight UTC of the run's first date on
    // (pineforge.h), so a day that opened before it is not among them.
    if (!days.empty() && days.front().timestamp < bars.front().timestamp / day_ms * day_ms) days.erase(days.begin());
    // The last day can still be open when the data ends.
    bool same = what == ChartOnly || (!chart.daily.empty()
        && (chart.daily.size() == days.size() || chart.daily.size() + 1 == days.size()));
    for (std::size_t k = 0; what == WithRequest && same && k < chart.daily.size(); ++k) {
        const auto &got = chart.daily[k], &want = days[k];
        same = got.timestamp == want.timestamp && got.open == want.open && got.close == want.close
            && got.volume == want.volume;
    }
    if (!same) {
        std::cerr << "FAIL " << row.name << ": expected the daily bars [opening, open, close, bars]" << days
                  << ", the last one perhaps not yet; got" << chart.daily << '\n';
        ok = false;
    }
    if (row.next_day && chart.next_day != row.next_day) {
        std::cerr << "FAIL " << row.name << ": expected the day of the next bar to open at " << row.next_day
                  << ", got " << chart.next_day << '\n';
        ok = false;
    }
    return ok;
}

bool check_all(std::initializer_list<Row> rows) {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok;
}

constexpr std::int32_t friday12 = 20010112, monday15 = 20010115, tuesday16 = 20010116;
constexpr std::int32_t wednesday17 = 20010117, thursday18 = 20010118, friday19 = 20010119;
constexpr char apart[] = "1900-0745,0830-1320", joined[] = "1900-0745U0830-1320";

// One window through the night, in hourly bars.
bool one_window() {
    constexpr char hours[] = "1700-1600";
    const Piece friday_day{at(Thu11, 1700), at(Fri12, 1500), at(Thu11, 1700), at(Fri12, 1600), Fri12, Day, Last};
    const Piece monday_night{at(Mon15, 1700), at(Tue16, 1500), at(Mon15, 1700), at(Tue16, 1600), Tue16, Day, Last};
    const Piece wednesday_day{at(Tue16, 1700), at(Wed17, 1500), at(Tue16, 1700), at(Wed17, 1600), Wed17, Day, Last};
    const Piece thursday_day{at(Wed17, 1700), at(Thu18, 1500), at(Wed17, 1700), at(Thu18, 1600), Thu18, Day, Last};
    // The holiday's piece opens the day. The session after it is a new session
    // of the same day.
    const std::vector<Piece> traded_monday{
        friday_day,
        {at(Sun14, 1700), at(Mon15, 1100), at(Sun14, 1700), at(Tue16, 1600), Tue16, Day, NotCompared},
        {at(Mon15, 1700), at(Tue16, 1500), at(Sun14, 1700), at(Tue16, 1600), Tue16, Session, Last},
        wednesday_day};
    // A daily feed has one bar for both sessions. The chart reads the same.
    bool ok = check({"a holiday with bars and a daily feed", hours, 60, {{monday15}}, traded_monday, 0, true},
                    ChartOnly);
    ok &= check_all({
        {"a holiday with bars", hours, 60, {{monday15}}, traded_monday},
        {"a holiday without bars", hours, 60, {{monday15}}, {friday_day, monday_night, wednesday_day}},
        {"two holidays, only the second with bars", hours, 60, {{monday15}, {tuesday16}},
         {friday_day,
          {at(Mon15, 1700), at(Tue16, 1100), at(Mon15, 1700), at(Wed17, 1600), Wed17, Day, NotCompared},
          {at(Tue16, 1700), at(Wed17, 1500), at(Mon15, 1700), at(Wed17, 1600), Wed17, Session, Last},
          thursday_day}},
        {"an early close on the day after a holiday", hours, 60, {{monday15}, {tuesday16, "1700-1200"}},
         {friday_day,
          {at(Sun14, 1700), at(Mon15, 1100), at(Sun14, 1700), at(Tue16, 1200), Tue16, Day, NotCompared},
          {at(Mon15, 1700), at(Tue16, 1100), at(Sun14, 1700), at(Tue16, 1200), Tue16, Session, Last},
          wednesday_day}},
        // Hours of its own make the date a trading date, and name its end.
        {"a holiday with hours of its own", hours, 60, {{monday15}, {monday15, "1700-1200"}},
         {friday_day,
          {at(Sun14, 1700), at(Mon15, 1100), at(Sun14, 1700), at(Mon15, 1200), Mon15, Day, Last},
          monday_night, wednesday_day}},
        // No date is off: every value is the one from before holidays were read.
        {"a short day and no holiday", hours, 60, {{wednesday17, "1700-1200"}},
         {monday_night,
          {at(Tue16, 1700), at(Wed17, 1100), at(Tue16, 1700), at(Wed17, 1200), Wed17, Day, Last},
          thursday_day}},
        {"a holiday without bars, trading by day", "0930-1600", 30, {{monday15}},
         {{at(Fri12, 930), at(Fri12, 1530), at(Fri12, 930), at(Fri12, 1600), Fri12, Day, Last},
          {at(Tue16, 930), at(Tue16, 1530), at(Tue16, 930), at(Tue16, 1600), Tue16, Day, Last}}},
    });
    return ok;
}

// Night 18:30-03:15 and day 10:15-14:30 joined by U: one session.
bool night_and_day() {
    constexpr char by_weekday[] = "1830F-0315U1015-1430:3456|1830F3-0315F2U1015-1430:2";
    constexpr char in_one_entry[] = "1830F-0315U1015-1430:23456";
    // Monday's hours begin on Friday evening. The Monday is off, so those bars
    // belong to the Tuesday, however the hours are written.
    const std::vector<Piece> from_friday_evening{
        {at(Fri12, 1015), at(Fri12, 1415), at(Thu11, 1830), at(Fri12, 1430), Fri12, Day, Last},
        {at(Fri12, 1830), at(Sat13, 300), at(Fri12, 1830), at(Tue16, 1430), Tue16, Day, Inside},
        {at(Mon15, 1830), at(Tue16, 300), at(Fri12, 1830), at(Tue16, 1430), Tue16, Nothing, Inside},
        {at(Tue16, 1015), at(Tue16, 1415), at(Fri12, 1830), at(Tue16, 1430), Tue16, Nothing, Last},
        {at(Tue16, 1830), at(Wed17, 300), at(Tue16, 1830), at(Wed17, 1430), Wed17, Day, Inside}};
    bool ok = check_all({
        {"the night before a holiday Friday", in_one_entry, 15, {{friday19}},
         {{at(Wed17, 1830), at(Thu18, 300), at(Wed17, 1830), at(Thu18, 1430), Thu18, Day, Inside},
          {at(Thu18, 1015), at(Thu18, 1415), at(Wed17, 1830), at(Thu18, 1430), Thu18, Nothing, Last},
          {at(Thu18, 1830), at(Fri19, 300), at(Thu18, 1830), at(Mon22, 1430), Mon22, Day, Inside},
          {at(Mon22, 1015), at(Mon22, 1415), at(Thu18, 1830), at(Mon22, 1430), Mon22, Nothing, Last},
          {at(Mon22, 1830), at(Tue23, 300), at(Mon22, 1830), at(Tue23, 1430), Tue23, Day, Inside}}},
        // The night after the holiday's day window belongs to the same day, so
        // that window does not end the session, and the night begins none. Both
        // flags are recorded on TradingView.
        {"a holiday in the week", in_one_entry, 15, {{wednesday17}},
         {{at(Tue16, 1015), at(Tue16, 1415), at(Mon15, 1830), at(Tue16, 1430), Tue16, Day, Last},
          {at(Tue16, 1830), at(Wed17, 300), at(Tue16, 1830), at(Thu18, 1430), Thu18, Day, Inside},
          {at(Wed17, 1015), at(Wed17, 1415), at(Tue16, 1830), at(Thu18, 1430), Thu18, Nothing, Inside},
          {at(Wed17, 1830), at(Thu18, 300), at(Tue16, 1830), at(Thu18, 1430), Thu18, Nothing, Inside},
          {at(Thu18, 1015), at(Thu18, 1415), at(Tue16, 1830), at(Thu18, 1430), Thu18, Nothing, Last},
          {at(Thu18, 1830), at(Fri19, 300), at(Thu18, 1830), at(Fri19, 1430), Fri19, Day, Inside}}},
        {"a holiday Monday, hours by weekday", by_weekday, 15, {{monday15}}, from_friday_evening},
        {"a holiday Monday, hours in one entry", in_one_entry, 15, {{monday15}}, from_friday_evening},
    });
    // The same where the hours name no days. Both holidays belong to Friday, and the
    // nights after them go on with its session, as recorded for two and three holidays.
    ok &= check_all({
        {"two holidays in the week, no named days", joined, 15, {{wednesday17}, {thursday18}},
         {{at(Tue16, 830), at(Tue16, 1315), at(Mon15, 1900), at(Tue16, 1320), Tue16, Day, Last},
          {at(Tue16, 1900), at(Wed17, 730), at(Tue16, 1900), at(Fri19, 1320), Fri19, Day, Inside},
          {at(Wed17, 830), at(Wed17, 1315), at(Tue16, 1900), at(Fri19, 1320), Fri19, Nothing, Inside},
          {at(Wed17, 1900), at(Thu18, 730), at(Tue16, 1900), at(Fri19, 1320), Fri19, Nothing, Inside},
          {at(Thu18, 830), at(Thu18, 1315), at(Tue16, 1900), at(Fri19, 1320), Fri19, Nothing, Inside},
          {at(Thu18, 1900), at(Fri19, 730), at(Tue16, 1900), at(Fri19, 1320), Fri19, Nothing, Inside},
          {at(Fri19, 830), at(Fri19, 1315), at(Tue16, 1900), at(Fri19, 1320), Fri19, Nothing, Last}}},
    });
    return ok;
}

// Hours of a single date can name windows that begin days before it.
bool hours_of_their_own() {
    constexpr char hours[] = "1730-1600:3456|1730F3-0715F2,0930-1600:2";
    const Piece thursday_day{at(Wed10, 1730), at(Thu11, 1545), at(Wed10, 1730), at(Thu11, 1600), Thu11, Day, Last};
    const Piece friday_day{at(Thu11, 1730), at(Fri12, 1545), at(Thu11, 1730), at(Fri12, 1600), Fri12, Day, Last};
    const Piece monday_night{at(Mon15, 1730), at(Tue16, 1545), at(Mon15, 1730), at(Tue16, 1600), Tue16, Day, Last};
    const Piece wednesday_day{at(Tue16, 1730), at(Wed17, 1545), at(Tue16, 1730), at(Wed17, 1600), Wed17, Day, Last};
    const std::vector<Special> long_weekend{{friday12}, {monday15}, {tuesday16, "1730F5-0000F4,0930-1600"}};
    const std::vector<Special> two_nights{{monday15}, {tuesday16, "1730F2-1200F1,1730-1600"}};
    return check_all({
        {"Friday and Monday off, Tuesday begins on Thursday", hours, 15, long_weekend,
         {thursday_day,
          {at(Thu11, 1730), at(Thu11, 2345), at(Thu11, 1730), at(Tue16, 1600), Tue16, Day, NotCompared},
          {at(Tue16, 930), at(Tue16, 1545), at(Thu11, 1730), at(Tue16, 1600), Tue16, Session, Last},
          wednesday_day}},
        {"the same from Tuesday morning on", hours, 15, long_weekend,
         {{at(Tue16, 930), at(Tue16, 1545), at(Thu11, 1730), at(Tue16, 1600), Tue16, Day, Last}, wednesday_day}},
        {"a Monday that is off and has hours", hours, 15, {{monday15}, {monday15, "1730F3-0715F2"}},
         {friday_day,
          {at(Fri12, 1730), at(Sat13, 700), at(Fri12, 1730), at(Sat13, 715), Mon15, Day, Last},
          monday_night, wednesday_day}},
        // The Tuesday's own hours name the piece on the Monday that is off. A
        // comma begins a new session with the next one, U goes on.
        {"a Tuesday of two nights", "1730-1600:23456", 15, two_nights,
         {friday_day,
          {at(Sun14, 1730), at(Mon15, 1145), at(Sun14, 1730), at(Tue16, 1600), Tue16, Day, NotCompared},
          {at(Mon15, 1730), at(Tue16, 1545), at(Sun14, 1730), at(Tue16, 1600), Tue16, Session, Last},
          wednesday_day}},
        {"a Tuesday of two nights, the first without bars", "1730-1600:23456", 15, two_nights,
         {friday_day,
          {at(Mon15, 1730), at(Tue16, 1545), at(Sun14, 1730), at(Tue16, 1600), Tue16, Day, Last},
          wednesday_day}},
        {"a Tuesday of a night and a day", "1730-1600:23456", 15,
         {{monday15}, {tuesday16, "1730F2-0300F1U0930-1600"}},
         {friday_day,
          {at(Sun14, 1730), at(Mon15, 245), at(Sun14, 1730), at(Tue16, 1600), Tue16, Day, NotCompared},
          {at(Tue16, 930), at(Tue16, 1545), at(Sun14, 1730), at(Tue16, 1600), Tue16, Nothing, Last},
          wednesday_day}},
        {"a Monday that is only off", hours, 15, {{monday15}},
         {friday_day,
          {at(Fri12, 1730), at(Sat13, 700), at(Fri12, 1730), at(Tue16, 1600), Tue16, Day, NotCompared},
          {at(Mon15, 1730), at(Tue16, 1545), at(Fri12, 1730), at(Tue16, 1600), Tue16, Session, Last},
          wednesday_day}},
    });
}

// Hours that name no days are open on Friday's evening and on Sunday's. Both
// belong to Monday, and the bars show which one trades. A comma begins a new
// session by day, U does not.
bool weekend_evenings() {
    const auto night_market = [](Begins by_day, Ends at_night) {
        return std::vector<Piece>{
            {at(Thu11, 1900), at(Fri12, 730), at(Thu11, 1900), at(Fri12, 1320), Fri12, Day, at_night},
            {at(Fri12, 830), at(Fri12, 1315), at(Thu11, 1900), at(Fri12, 1320), Fri12, by_day, Last},
            {at(Sun14, 1900), at(Mon15, 730), at(Sun14, 1900), at(Mon15, 1320), Mon15, Day, at_night},
            {at(Mon15, 830), at(Mon15, 1315), at(Sun14, 1900), at(Mon15, 1320), Mon15, by_day, Last},
            {at(Thu18, 1900), at(Fri19, 730), at(Thu18, 1900), at(Fri19, 1320), Fri19, Day, at_night},
            {at(Fri19, 830), at(Fri19, 1315), at(Thu18, 1900), at(Fri19, 1320), Fri19, by_day, Last}};
    };
    return check_all({
        {"bars on Sunday evening, a comma", apart, 15, {}, night_market(Session, Last), at(Sun21, 1900)},
        {"bars on Sunday evening, joined", joined, 15, {}, night_market(Nothing, Inside), at(Sun21, 1900)},
        {"bars on Friday evening, a comma", "1500-0500,0845-1346", 15, {},
         {{at(Thu11, 1500), at(Fri12, 445), at(Thu11, 1500), at(Fri12, 1346), Fri12, Day, Last},
          {at(Fri12, 845), at(Fri12, 1345), at(Thu11, 1500), at(Fri12, 1346), Fri12, Session, Last},
          {at(Fri12, 1500), at(Sat13, 445), at(Fri12, 1500), at(Mon15, 1346), Mon15, Day, Last},
          {at(Mon15, 845), at(Mon15, 1345), at(Fri12, 1500), at(Mon15, 1346), Mon15, Session, Last},
          {at(Thu18, 1500), at(Fri19, 445), at(Thu18, 1500), at(Fri19, 1346), Fri19, Day, Last},
          {at(Fri19, 845), at(Fri19, 1345), at(Thu18, 1500), at(Fri19, 1346), Fri19, Session, Last}},
         at(Fri19, 1500)},
        // The chart begins behind the evening of its first Monday. That one opened on Friday
        // all the same (docs/pages/native-engine.md), or on Sunday if the next one does.
        {"from a Monday morning on", "1500-0500,0845-1346", 15, {},
         {{at(Mon15, 845), at(Mon15, 1345), at(Fri12, 1500), at(Mon15, 1346), Mon15, Day, Last},
          {at(Mon15, 1500), at(Tue16, 445), at(Mon15, 1500), at(Tue16, 1346), Tue16, Day, Last},
          {at(Tue16, 845), at(Tue16, 1345), at(Mon15, 1500), at(Tue16, 1346), Tue16, Session, Last},
          {at(Tue16, 1500), at(Wed17, 445), at(Tue16, 1500), at(Wed17, 1346), Wed17, Day, Last}}},
        {"from a Monday morning on, bars on the next Sunday evening", apart, 15, {},
         {{at(Mon15, 830), at(Mon15, 1315), at(Sun14, 1900), at(Mon15, 1320), Mon15, Day, Last},
          {at(Thu18, 1900), at(Fri19, 730), at(Thu18, 1900), at(Fri19, 1320), Fri19, Day, Last},
          {at(Fri19, 830), at(Fri19, 1315), at(Thu18, 1900), at(Fri19, 1320), Fri19, Session, Last},
          {at(Sun21, 1900), at(Mon22, 730), at(Sun21, 1900), at(Mon22, 1320), Mon22, Day, Last},
          {at(Mon22, 830), at(Mon22, 1315), at(Sun21, 1900), at(Mon22, 1320), Mon22, Session, Last}}},
    });
}

// A window can name the evening before its date. Its bars belong to that date: in
// a run, in a list of days that has only opens and closes, and for a requested
// symbol, which knows only the daily bar at hand.
bool evenings_only() {
    constexpr char hours[] = "1830F-2130F:23456";
    const bool ok = check({"evenings only", hours, 15, {},
        {{at(Thu11, 1830), at(Thu11, 2115), at(Thu11, 1830), at(Thu11, 2130), Fri12, Day, Last},
         {at(Sun14, 1830), at(Sun14, 2115), at(Sun14, 1830), at(Sun14, 2130), Mon15, Day, Last},
         {at(Mon15, 1830), at(Mon15, 2115), at(Mon15, 1830), at(Mon15, 2130), Tue16, Day, Last}}});
    SymInfo symbol;
    symbol.timezone = hong_kong;
    symbol.session = hours;
    const internal::TradingSessions days{{at(Mon15, 1830), at(Mon15, 2130)}};
    const internal::TradingCalendarScope scope(nullptr, &days, &symbol);
    const auto date = scope.held_trading_date(at(Mon15, 1900));
    NativeDayPartition at_hand;
    internal::build_calendar_day_partition(at_hand, hong_kong, hours, days, 0, {});
    const NativeDayPartitionScope request(&at_hand);
    const bool change = pineforge::tf_change(at(Sun14, 2115), at(Mon15, 1830), "D", hong_kong, hours);
    if (date == friday + Tue16 && change) return ok;
    std::cerr << "FAIL evenings only: expected the listed date " << friday + Tue16
              << " and a new day beside the daily bar, got " << date.value_or(0) << " and " << change << '\n';
    return false;
}

// Forty bars of Sunday evening, then Monday by day: the first value of the
// daily request comes on the same bar with a comma and with U.
bool first_daily_value() {
    const auto pieces = [](Begins by_day) {
        return std::vector<Piece>{
            {at(Sun14, 1900), at(Mon15, 445), at(Sun14, 1900), at(Mon15, 1320), Mon15, Day, Inside},
            {at(Mon15, 830), at(Mon15, 1315), at(Sun14, 1900), at(Mon15, 1320), Mon15, by_day, Last},
            {at(Mon15, 1900), at(Mon15, 2345), at(Mon15, 1900), at(Tue16, 1320), Tue16, Day, Inside}};
    };
    std::size_t with_comma = 0, with_u = 0;
    bool ok = check({"40 bars of Sunday evening, a comma", apart, 15, {}, pieces(Session)}, WithRequest, &with_comma);
    ok &= check({"40 bars of Sunday evening, joined", joined, 15, {}, pieces(Nothing)}, WithRequest, &with_u);
    if (with_u && with_comma == with_u) return ok;
    std::cerr << "FAIL the first daily value: expected after the same number of bars, got " << with_comma
              << " with a comma and " << with_u << " with U\n";
    return false;
}

// A week without bars between two weeks that open on Sunday evening opens there
// as well. The evening stays the same, so the list keeps one row.
bool week_without_bars() {
    SymInfo symbol;
    symbol.timezone = hong_kong;
    symbol.session = apart;
    std::vector<Bar> bars;
    for (int monday : {static_cast<int>(Mon15), Mon15 + 14})
        for (Stamp time : {at(monday - 1, 1900), at(monday - 1, 1915), at(monday, 830), at(monday, 845)})
            bars.push_back({100, 100, 100, 100, 1, time});
    internal::EarlyOpenings openings;
    openings.evenings = true;
    internal::TradingCalendarScope::find_early_openings(symbol, bars.data(), bars.size(), openings);
    const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol, &openings);
    const auto opens = session_period_open_ms(at(Mon22, 900), hong_kong, apart, CalendarPeriod::DAY);
    if (opens == at(Sun21, 1900) && openings.weekends.size() == 1) return true;
    std::cerr << "FAIL a week without bars: expected the opening " << at(Sun21, 1900) << " and one row, got "
              << opens << " and " << openings.weekends.size() << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = one_window();
    ok &= night_and_day();
    ok &= hours_of_their_own();
    ok &= weekend_evenings();
    ok &= evenings_only();
    ok &= first_daily_value();
    ok &= week_without_bars();
    return ok ? 0 : 1;
}
