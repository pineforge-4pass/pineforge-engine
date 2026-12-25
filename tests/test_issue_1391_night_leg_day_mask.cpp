#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/native_calendar_memo.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t step = 15 * minute;
constexpr std::int64_t day = 1440 * minute;
constexpr auto friday_utc = native_calendar::native_civil_days(2024, 2, 2) * day;

struct Facts {
    std::int64_t time;
    bool market, first, last;
};

struct Host final : NativeStrategyHost {
    std::vector<Facts> observed;
    void on_native_bar(const Bar&, const NativeDecisionContext& c) override {
        observed.push_back({c.script_bar_open_ms, c.in_session, c.opens_session_day,
                            c.closes_session_day});
    }
};

struct Tape {
    std::vector<Bar> bars;
    std::vector<Facts> expected;

    void span(std::int64_t from, std::int64_t until, bool market, bool first, bool last) {
        for (auto t = from; t < until; t += step) {
            bars.push_back({100, 100, 100, 100, 1, t});
            expected.push_back({t, market, first && t == from, last && t + step >= until});
        }
    }
};

bool check(const char* session, const char* zone, const Tape& tape) {
    NativeRunSpec spec;
    spec.identity = {"day-mask", 1};
    spec.tickerid = spec.identity.session_key;
    spec.input_tf = spec.script_tf = "15";
    spec.timezone = zone;
    spec.session = session;
    spec.initial_capital = 1000;
    spec.point_value = spec.account_fx = 1;
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;

    Host host;
    const auto setup = host.configure_native(spec).status;
    if (setup != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "%s NOT COMPARED: expected setup %d, got %d: %s\n", session,
                     int(NativeSetupStatus::Applied), int(setup), host.last_error().c_str());
        return false;
    }
    host.run(tape.bars.data(), static_cast<int>(tape.bars.size()));
    const auto state = host.native_state().kind;
    if (state != NativeLifecycleKind::Completed || host.observed.size() != tape.expected.size()) {
        std::fprintf(stderr, "%s NOT COMPARED: expected state %d, %zu bars; got %d, %zu: %s\n",
                     session, int(NativeLifecycleKind::Completed), tape.expected.size(),
                     int(state), host.observed.size(), host.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < tape.expected.size(); ++i) {
        const auto& want = tape.expected[i];
        const auto& got = host.observed[i];
        if (got.time != want.time) {
            std::fprintf(stderr, "%s NOT COMPARED: bar %zu expected %lld, got %lld\n",
                         session, i, static_cast<long long>(want.time), static_cast<long long>(got.time));
            return false;
        }
        if (got.market != want.market || got.first != want.first || got.last != want.last) {
            std::fprintf(stderr, "%s FAIL bar %zu at %lld: market/first/last expected %d/%d/%d, got %d/%d/%d\n",
                         session, i, static_cast<long long>(got.time), want.market, want.first,
                         want.last, got.market, got.first, got.last);
            return false;
        }
    }
    std::printf("%s PASS: market/first/last matched on %zu bars\n", session, tape.expected.size());
    return true;
}

bool two_windows(const char* session, int night_minute, bool sunday_evening) {
    constexpr auto fri = friday_utc - 8 * 60 * minute;  // Local midnight at UTC+8.
    constexpr auto morning = (8 * 60 + 45) * minute;
    constexpr auto afternoon = (13 * 60 + 45) * minute;
    const auto evening = night_minute * minute;
    Tape tape;
    // Thursday night and Friday morning share a cycle. The Friday night window
    // starts on a listed day and stays open past midnight until 05:00.
    tape.span(fri - day + evening, fri + 5 * 60 * minute, true, true, false);
    tape.span(fri + morning, fri + afternoon, true, false, true);
    // With or without a mask, the next held bar after that night is Monday's
    // day open: the last night bar closes its cycle and Monday opens another.
    tape.span(fri + evening, fri + day + 5 * 60 * minute, true, true, true);
    tape.span(fri + 3 * day + morning, fri + 3 * day + afternoon, true, true, true);
    // On the following weekend, sample Saturday's day open and Sunday's night
    // open. The mask excludes both. Hours that name no days leave out Saturday
    // alone: Sunday's evening opens Monday, and its only held bar here is both
    // first and last.
    const auto sat_open = fri + 8 * day + morning;
    const auto sun_open = fri + 9 * day + evening;
    tape.span(sat_open, sat_open + step, false, false, false);
    tape.span(sun_open, sun_open + step, sunday_evening, sunday_evening, sunday_evening);
    return check(session, "Asia/Taipei", tape);
}

bool single_overnight() {
    constexpr auto fri = friday_utc + 6 * 60 * minute;  // Local midnight at UTC-6 in February.
    Tape tape;
    // A single window still tests its closing date. The tail of Friday's day
    // ends at 16:00. Every quarter-hour until Sunday 17:00 is closed; the
    // Sunday opening belongs to Monday and runs through Monday 15:45.
    tape.span(fri + 15 * 60 * minute, fri + 16 * 60 * minute, true, true, true);
    tape.span(fri + 16 * 60 * minute, fri + 2 * day + 17 * 60 * minute, false, false, false);
    tape.span(fri + 2 * day + 17 * 60 * minute, fri + 3 * day + 16 * 60 * minute, true, true, true);
    constexpr char session[] = "1700-1600:23456", zone[] = "America/Chicago";
    bool ok = check(session, zone, tape);
    const auto calendar = native_calendar::parse_session(session, zone);
    const auto daily = native_calendar::parse_timeframe("D");
    const auto weekly = native_calendar::parse_timeframe("W");
    if (!calendar || !daily || !weekly) {
        std::fprintf(stderr, "%s NOT COMPARED: expected calendar/D/W present, got %d/%d/%d\n",
                     session, bool(calendar), bool(daily), bool(weekly));
        return false;
    }
    // The closed Friday night still has a nominal Saturday key and a Friday
    // opening stamp. Monday morning belongs to the Sunday opening instead.
    const auto fri_ord = friday_utc / day;
    for (int days_later : {0, 1, 3}) {
        const auto at = fri + days_later * day + (days_later == 0 ? 17 * 60 : 8 * 60) * minute;
        const auto ordinal = fri_ord + (days_later == 3 ? 3 : 1);
        const auto open = fri + (days_later == 3 ? 2 : 0) * day + 17 * 60 * minute;
        const auto interval = native_calendar::interval_containing(*calendar, *daily, at);
        // Friday 17:00 and Saturday 08:00 are closed. Their nominal Saturday
        // isn't a listed day: TradingView names the next listed one, Monday.
        const auto trading_day = friday_utc + 3 * day;
        if (native_calendar::session_day_ordinal(*calendar, at) != ordinal ||
            native_calendar::period_key(*calendar, *weekly, at) != (ordinal + 3) / 7 ||
            pine_time_tradingday(at, session, zone) != trading_day ||
            !interval || interval->open_ms != open) {
            std::fprintf(stderr, "%s FAIL single-window day/week at %lld (want ordinal %lld, open %lld)\n",
                         session, static_cast<long long>(at), static_cast<long long>(ordinal),
                         static_cast<long long>(open));
            ok = false;
        }
    }
    // TradingView names Monday on every bar of the weekend, from Friday's
    // evening up to the opening on Sunday, and gives 00:00 UTC of that date.
    for (int hours : {17, 29, 32, 41, 49, 56}) {
        const auto at = fri + hours * 60 * minute;
        const auto got = pine_time_tradingday(at, session, zone);
        if (got == friday_utc + 3 * day) continue;
        std::fprintf(stderr, "%s FAIL trading day %d hours into Friday: got %lld, want %lld\n",
                     session, hours, static_cast<long long>(got),
                     static_cast<long long>(friday_utc + 3 * day));
        ok = false;
    }
    return ok;
}

bool trading_periods(const char* session, int night_minute, int last_night_minute, bool masked) {
    namespace nc = native_calendar;
    constexpr char zone[] = "Asia/Taipei";
    constexpr auto fri = friday_utc - 8 * 60 * minute;
    constexpr auto mon = fri + 3 * day;
    constexpr auto morning = (8 * 60 + 45) * minute;
    constexpr auto close = (13 * 60 + 45) * minute;
    constexpr auto fri_ord = friday_utc / day;
    const auto evening = night_minute * minute;
    const auto calendar = nc::parse_session(session, zone);
    const auto daily = nc::parse_timeframe("D"), weekly = nc::parse_timeframe("W");
    if (!calendar || !daily || !weekly) {
        std::fprintf(stderr, "%s NOT COMPARED: expected calendar/D/W present, got %d/%d/%d\n",
                     session, bool(calendar), bool(daily), bool(weekly));
        return false;
    }
    // Friday morning finishes Thursday's opening. A weekday mask joins
    // Friday night and Monday morning: the D bar starts Friday evening and
    // ends Monday afternoon.
    // Derived, not measured: the Friday night piece shares Monday's week on both sides of midnight.
    const auto night_ord = fri_ord + (masked ? 3 : 1);
    const auto monday_open = (masked ? fri : mon - day) + evening;
    const auto night_close = (masked ? mon : fri + day) + close;
    const auto night_next = (masked ? mon : fri + day) + evening;
    struct Row { std::int64_t at, ordinal, stamp, open, end, next; };
    const auto night = [&](std::int64_t at) -> Row {
        return {at, night_ord, masked ? night_ord * day : fri + evening,
                fri + evening, night_close, night_next};
    };
    const Row rows[] = {
        {fri + morning, fri_ord, masked ? friday_utc : fri - day + evening,
         fri - day + evening, fri + close, fri + evening},
        night(fri + evening), night(fri + evening + step),
        night(fri + day + last_night_minute * minute),
        {mon + morning, fri_ord + 3, masked ? friday_utc + 3 * day : monday_open,
         monday_open, mon + close, mon + evening}
    };
    bool ok = true;
    nc::SessionDayMemo memo;
    for (const Row& r : rows) {
        const auto ordinal = nc::session_day_ordinal(*calendar, r.at);
        const auto stamp = pine_time_tradingday(r.at, session, zone);
        const auto day_key = nc::period_key(*calendar, *daily, r.at);
        const auto week_key = nc::period_key(*calendar, *weekly, r.at);
        // Week zero starts on 1969-12-29 (civil ordinal -3).
        const auto want_week = (r.ordinal + 3) / 7;
        if (!masked) {
            const auto iv = nc::interval_containing(*calendar, *daily, r.at);
            std::printf("%s at %lld: day/stamp/D/W %lld/%lld/%lld/%lld, D %lld to %lld, printed, "
                        "not compared\n", session, static_cast<long long>(r.at),
                        static_cast<long long>(ordinal.value_or(-1)), static_cast<long long>(stamp),
                        static_cast<long long>(day_key.value_or(-1)),
                        static_cast<long long>(week_key.value_or(-1)),
                        iv ? static_cast<long long>(iv->open_ms) : -1LL,
                        iv ? static_cast<long long>(iv->last_traded_close_ms) : -1LL);
            continue;
        }
        if (ordinal != r.ordinal || stamp != r.stamp || day_key != r.ordinal || week_key != want_week) {
            std::fprintf(stderr, "%s FAIL at %lld: day/stamp/D/W %lld/%lld/%lld/%lld, want %lld/%lld/%lld/%lld\n",
                         session, static_cast<long long>(r.at), static_cast<long long>(ordinal.value_or(-1)),
                         static_cast<long long>(stamp), static_cast<long long>(day_key.value_or(-1)),
                         static_cast<long long>(week_key.value_or(-1)), static_cast<long long>(r.ordinal),
                         static_cast<long long>(r.stamp), static_cast<long long>(r.ordinal),
                         static_cast<long long>(want_week));
            ok = false;
        }
        for (bool cached : {false, true}) {
            const auto iv = cached ? nc::interval_containing(*calendar, *daily, r.at, memo)
                                   : nc::interval_containing(*calendar, *daily, r.at);
            if (!iv || iv->open_ms != r.open || iv->eligible_open_ms != r.open ||
                iv->last_traded_close_ms != r.end || iv->next_period_open_ms != r.next) {
                std::fprintf(stderr, "%s FAIL D at %lld (memo %d): got %lld/%lld/%lld/%lld, want %lld/%lld/%lld/%lld\n",
                             session, static_cast<long long>(r.at), cached, iv ? (long long)iv->open_ms : -1LL,
                             iv ? (long long)iv->eligible_open_ms : -1LL, iv ? (long long)iv->last_traded_close_ms : -1LL,
                             iv ? (long long)iv->next_period_open_ms : -1LL, (long long)r.open, (long long)r.open,
                             (long long)r.end, (long long)r.next);
                ok = false;
            }
        }
    }
    if (ok && masked) std::printf("%s PASS: trading date, stamp and calendar periods\n", session);
    return ok;
}

struct DailyOpen {
    std::int64_t at;
    double price;
    std::int64_t period_open;
    double open_price;
};

// Rows from index `compared` on are fed and printed, not compared.
bool check_daily_opens(const char* session, const char* zone, const std::vector<DailyOpen>& rows,
                       std::size_t compared = static_cast<std::size_t>(-1)) {
    TimeframeAggregator series("D", "15", zone, session);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const DailyOpen& row = rows[i];
        const Bar bar{row.price, row.price, row.price, row.price, 1, row.at};
        std::optional<std::int64_t> next;
        if (i + 1 < rows.size()) next = rows[i + 1].at;
        const auto value = series.feed(bar, next, std::nullopt, "15", "D").bar;
        if (i >= compared) {
            std::printf("%s daily open at %lld: %lld @ %g, printed, not compared\n", session,
                        static_cast<long long>(row.at), static_cast<long long>(value.timestamp),
                        value.open);
            continue;
        }
        if (value.timestamp != row.period_open || value.open != row.open_price) {
            std::fprintf(stderr, "%s FAIL daily open at %lld: %lld @ %g, want %lld @ %g\n",
                         session, static_cast<long long>(row.at), static_cast<long long>(value.timestamp),
                         value.open, static_cast<long long>(row.period_open), row.open_price);
            return false;
        }
    }
    return true;
}

bool daily_open_across_weekend() {
    constexpr auto fri = friday_utc - 8 * 60 * minute;
    constexpr auto night = fri + 15 * 60 * minute;
    constexpr auto tail = fri + day + (4 * 60 + 45) * minute;
    constexpr auto morning = fri + 3 * day + (8 * 60 + 45) * minute;
    constexpr char masked[] = "1500-0500,0845-1345:23456";
    // No daily stamps are installed. All four bars contribute to Monday:
    // the label is Friday 15:00, and only the first print sets the open.
    // Derived, not measured: the Friday night piece opens Monday's day.
    bool ok = check_daily_opens(masked, "Asia/Taipei",
        {{night, 100, night, 100}, {night + step, 110, night, 100},
         {tail, 120, night, 100}, {morning, 130, night, 100}});
    // If the feed starts on Monday, the price comes from that first print,
    // but the calendar still dates the period from Friday evening.
    ok &= check_daily_opens(masked, "Asia/Taipei", {{morning, 130, night, 130}});
    // Historical daily projection compares day indices, then stamps the
    // merged value with the daily label. It must make the same partition.
    TimeframeAggregator projected("D", "15", "Asia/Taipei", masked);
    const auto first = session_day_index(night, "Asia/Taipei", masked);
    for (const auto at : {night, night + step, tail, morning}) {
        if (session_day_index(at, "Asia/Taipei", masked) != first || projected.bar_label_ms(at) != night ||
            projected.period_changes(night, at)) {
            std::fprintf(stderr, "FAIL daily projection at %lld: expected one period starting %lld\n",
                         static_cast<long long>(at), static_cast<long long>(night));
            ok = false;
        }
    }
    // Without a mask the four prints are fed and printed, not compared.
    ok &= check_daily_opens("1500-0500,0845-1345", "Asia/Taipei",
        {{night, 100, night, 100}, {night + step, 110, night, 100},
         {tail, 120, night, 100}, {morning, 130, night + 2 * day, 130}}, 0);
    // A single overnight window keeps Friday's afternoon with Thursday's
    // open. The Sunday 17:00 print opens the next D, which includes Monday.
    constexpr auto chicago_fri = friday_utc + 6 * 60 * minute;
    constexpr auto thu_open = chicago_fri - day + 17 * 60 * minute;
    constexpr auto sun_open = thu_open + 3 * day;
    ok &= check_daily_opens("1700-1600:23456", "America/Chicago",
        {{chicago_fri + 15 * 60 * minute, 70, thu_open, 70},
         {chicago_fri + (15 * 60 + 45) * minute, 80, thu_open, 70},
         {sun_open, 90, sun_open, 90}, {chicago_fri + 3 * day + 9 * 60 * minute, 100, sun_open, 90}});
    return ok;
}

// With the mask, Friday's D completes on Friday's 13:30 bar, and the D that
// holds the Friday night leg completes on Monday's 13:30 bar. No bar between
// completes a D: every Saturday bar and Monday 08:45 still read Friday's.
// Derived, not measured: the Friday night piece does not complete a day by itself.
bool daily_delivery_across_weekend() {
    constexpr auto fri = friday_utc - 8 * 60 * minute;  // Local midnight at UTC+8.
    constexpr auto mon = fri + 3 * day;
    constexpr auto thu_night = fri - day + 15 * 60 * minute, fri_night = fri + 15 * 60 * minute;
    constexpr auto last_bar = (13 * 60 + 30) * minute;  // The 13:30 bar ends the day window.
    constexpr auto fri_last = fri + last_bar, mon_last = mon + last_bar;
    constexpr char masked[] = "1500-0500,0845-1345:23456";
    std::vector<std::int64_t> times;
    const auto span = [&times](std::int64_t from, std::int64_t until) {
        for (auto t = from; t < until; t += step) times.push_back(t);
    };
    span(thu_night, fri + 5 * 60 * minute);
    span(fri + (8 * 60 + 45) * minute, fri_last + step);
    span(fri_night, fri + day + 5 * 60 * minute);
    span(mon + (8 * 60 + 45) * minute, mon_last + step);
    times.push_back(mon + 15 * 60 * minute);  // Only the next input of Monday's 13:30 bar.
    TimeframeAggregator series("D", "15", "Asia/Taipei", masked);
    bool ok = true;
    for (std::size_t i = 0; i + 1 < times.size(); ++i) {
        const auto at = times[i];
        const auto got = series.feed(Bar{100, 100, 100, 100, 1, at}, times[i + 1], std::nullopt, "15", "D");
        const bool want = at == fri_last || at == mon_last;
        const auto label = at == fri_last ? thu_night : fri_night;
        if (got.is_complete != want || (want && got.bar.timestamp != label)) {
            std::fprintf(stderr, "%s FAIL D at %lld: complete %d at %lld, want %d at %lld\n",
                         masked, static_cast<long long>(at), int(got.is_complete),
                         static_cast<long long>(got.bar.timestamp), int(want),
                         static_cast<long long>(want ? label : got.bar.timestamp));
            ok = false;
        }
    }
    if (ok) std::printf("%s PASS: D completes on Friday and Monday 13:30 only, %zu bars\n", masked,
                        times.size() - 1);
    return ok;
}

bool daytime_lunch_break() {
    namespace nc = native_calendar;
    constexpr char session[] = "0930-1200,1300-1600:23456", zone[] = "Asia/Taipei";
    constexpr auto fri = friday_utc - 8 * 60 * minute, mon = fri + 3 * day;
    constexpr auto open = (9 * 60 + 30) * minute, close = 16 * 60 * minute;
    const auto cal = nc::parse_session(session, zone);
    const auto quarter = nc::parse_timeframe("15"), daily = nc::parse_timeframe("D");
    const auto weekly = nc::parse_timeframe("W"), monthly = nc::parse_timeframe("M");
    if (!cal || !quarter || !daily || !weekly || !monthly) {
        std::fprintf(stderr, "NOT COMPARED: expected calendar/15/D/W/M present, got %d/%d/%d/%d/%d\n",
                     bool(cal), bool(quarter), bool(daily), bool(weekly), bool(monthly));
        return false;
    }
    // Both windows start and finish on the same date. Lunch is not a new
    // day: first is 09:30, last is 15:45. The D interval's next nominal
    // origin is tomorrow 09:30; only its next traded input skips the weekend.
    Tape tape;
    std::vector<DailyOpen> opens;
    nc::SessionDayMemo memo;
    bool ok = true;
    for (const auto date : {fri, mon}) {
        const auto ordinal = friday_utc / day + (date == fri ? 0 : 3);
        const auto week = (ordinal + 3) / 7;
        constexpr auto month = 2024 * 12 + 1;  // February
        const auto start = date + open, end = date + close;
        const auto next = date + day + open;
        const auto next_traded = date == fri ? mon + open : next;
        const double price = date == fri ? 70 : 90;
        tape.span(start, date + 12 * 60 * minute, true, true, false);
        tape.span(date + 13 * 60 * minute, end, true, false, true);
        if (nc::in_session(*cal, date + 12 * 60 * minute)) {
            std::fprintf(stderr, "FAIL lunch at %lld: in session, want closed\n",
                         static_cast<long long>(date + 12 * 60 * minute));
            ok = false;
        }
        for (const auto at : {start, date + 13 * 60 * minute, end - step}) {
            const auto direct = nc::interval_containing(*cal, *daily, *quarter, at);
            const auto cached = nc::interval_containing(*cal, *daily, *quarter, at, memo);
            for (const auto* iv : {&direct, &cached}) {
                if (!*iv || (*iv)->open_ms != start || (*iv)->eligible_open_ms != start ||
                    (*iv)->last_traded_close_ms != end || (*iv)->next_period_open_ms != next ||
                    (*iv)->next_input_open_ms != next_traded) {
                    std::fprintf(stderr, "FAIL lunch D at %lld: expected open/close/next/next input %lld/%lld/%lld/%lld\n",
                                 static_cast<long long>(at), static_cast<long long>(start), static_cast<long long>(end),
                                 static_cast<long long>(next), static_cast<long long>(next_traded));
                    ok = false;
                }
            }
            const auto session_day = nc::session_day_at(*cal, at);
            const auto cached_day = nc::session_day_at(*cal, at, memo);
            if (!session_day || !cached_day || session_day->ordinal != ordinal || cached_day->ordinal != ordinal ||
                !nc::in_session(*cal, at) || nc::session_day_ordinal(*cal, at) != ordinal ||
                nc::period_key(*cal, *daily, at) != ordinal || nc::period_key(*cal, *weekly, at) != week ||
                nc::period_key(*cal, *monthly, at) != month || pine_time_tradingday(at, session, zone) != ordinal * day ||
                detail::symbol_session_time_close(at, "15", session, zone, "15") != at + step ||
                pine_time_close(at, "15", session, zone, "15") != at + step) {
                std::fprintf(stderr, "FAIL lunch clocks at %lld: want in session, day %lld, week %lld, month %d, "
                             "stamp %lld and both closes %lld\n", static_cast<long long>(at),
                             static_cast<long long>(ordinal), static_cast<long long>(week), month,
                             static_cast<long long>(start), static_cast<long long>(at + step));
                ok = false;
            }
            opens.push_back({at, at == start ? price : price + 10, start, price});
        }
    }
    ok &= check(session, zone, tape);
    ok &= check_daily_opens(session, zone, opens);
    return ok;
}

bool unmasked_nominal_equals_trading() {
    namespace nc = native_calendar;
    constexpr char row[] = "unmasked_nominal_equals_trading";
    const auto daily = nc::parse_timeframe("D");
    struct Case { const char* session; const char* zone; int hours_west; int open_minute; };
    // Relative to local midnight on the trading date, the overnight window
    // opens seven hours earlier; the daytime window opens at 09:30.
    const Case cases[] = {{"1700-1600", "America/Chicago", 6, -7 * 60},
                          {"0930-1600", "America/New_York", 5, 9 * 60 + 30}};
    for (const auto& c : cases) {
        const auto cal = nc::parse_session(c.session, c.zone);
        if (!cal || !daily) {
            std::fprintf(stderr, "NOT COMPARED %s %s: calendar/D present %d/%d, want 1/1\n",
                         row, c.session, bool(cal), bool(daily));
            return false;
        }
        nc::SessionDayMemo memo;
        // Fourteen February dates include two full weekends with no offset change.
        for (int i = 0; i < 14; ++i) {
            const auto ordinal = friday_utc / day + i;
            const auto midnight = ordinal * day + c.hours_west * 60 * minute;
            const auto open = midnight + c.open_minute * minute;
            const auto cycle = nc::session_day_at(*cal, open);
            const auto period = nc::interval_containing(*cal, *daily, midnight + 12 * 60 * minute, memo);
            if (!cycle || !period) {
                std::fprintf(stderr, "NOT COMPARED %s %s day %lld: cycle/D present %d/%d, want 1/1\n",
                             row, c.session, static_cast<long long>(ordinal), bool(cycle), bool(period));
                return false;
            }
            if (cycle->ordinal != ordinal || cycle->origin_ms != open || period->open_ms != cycle->origin_ms) {
                std::fprintf(stderr, "FAIL %s %s: ordinal/cycle open/D open %lld/%lld/%lld, want %lld/%lld/%lld\n",
                             row, c.session, static_cast<long long>(cycle->ordinal),
                             static_cast<long long>(cycle->origin_ms), static_cast<long long>(period->open_ms),
                             static_cast<long long>(ordinal), static_cast<long long>(open), static_cast<long long>(open));
                return false;
            }
        }
    }
    std::printf("PASS %s: ordinal and opening time for 14 dates on each calendar\n", row);
    return true;
}
}  // namespace

int main() {
    bool ok = two_windows("1500-0500,0845-1345:23456", 15 * 60, false);
    ok &= two_windows("1725-0500,0845-1345:23456", 17 * 60 + 25, false);
    // expectation corrected: false -> true for Sunday's evening, because "An evening
    // in front of a day part opens on Friday and on Sunday alike, and both belong to
    // Monday". Saturday stays closed: "Hours that name no days mean Monday to Friday"
    // (both docs/pages/native-engine.md).
    ok &= two_windows("1500-0500,0845-1345", 15 * 60, true);
    ok &= single_overnight();
    ok &= trading_periods("1500-0500,0845-1345:23456", 15 * 60, 4 * 60 + 45, true);
    ok &= trading_periods("1725-0500,0845-1345:23456", 17 * 60 + 25, 4 * 60 + 55, true);
    ok &= trading_periods("1500-0500,0845-1345", 15 * 60, 4 * 60 + 45, false);
    ok &= daily_open_across_weekend();
    ok &= daily_delivery_across_weekend();
    ok &= daytime_lunch_break();
    ok &= unmasked_nominal_equals_trading();
    return ok ? 0 : 1;
}
