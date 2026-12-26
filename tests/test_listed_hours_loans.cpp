#include <pineforge/compat/pine/intraday_cap.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>
#include "../src/timezone.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

// A thread keeps the calendars of at most 128 session texts and frees the others.
// Here one symbol needs more texts than that: its hours have 183 dated parts, or
// it has special hours on 140 dates in a row. A reader that looks through them
// still needs the symbol's own calendar, so it has to ask for it again on the way.
// One that does not reads freed memory, which the address sanitizer reports.
// The hours, dates and prices are made up. The times follow from the text alone.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute_ms = 60'000, hour_ms = 60 * minute_ms;

constexpr Stamp at(int month, int day, int hour, int minute, int year = 2001) {
    return (native_calendar::native_civil_days(year, month, day) * 1440 + hour * 60 + minute) * minute_ms;
}

// 1 is Sunday, as in a session text. `i` counts the days from a Monday.
constexpr int weekday_digit(int i) { return (i + 1) % 7 + 1; }

// Weekdays 09:00-15:00, but every date from January 1, 2001, a Monday, to June 30
// has a part of its own. Date i opens at 08:00 + i minutes, for eight hours. It
// trades if its part names its weekday: January 31 (i = 30) and the weekdays from
// April 3 (i = 92) on. The parts of all other dates name the weekday after theirs.
std::string hours_by_date() {
    constexpr auto first = native_calendar::native_civil_days(2001, 1, 1);
    std::string text = "0900-1500:23456";
    for (int i = 0; i < 181; ++i) {
        const auto date = native_calendar::native_civil_date(first + i);
        const bool trades = i == 30 || (i >= 92 && i % 7 < 5);
        const int opens = 8 * 60 + i, closes = opens + 8 * 60;
        char part[128];
        std::snprintf(part, sizeof part, "#%04d%02d%02d/%02d%02d-%02d%02d:%d", static_cast<int>(date.year),
                      date.month, date.day, opens / 60, opens % 60, closes / 60, closes % 60,
                      weekday_digit(trades ? i : i + 1));
        text += part;
    }
    return text + "#20010701/0900-1500:23456";
}

// A day, and the openings of its week and month and of the next ones. A week or a
// month opens with its first date that trades, and closes when the next one opens.
struct Date {
    const char* name;
    Stamp opens, closes, week, next_week, month, next_month;
};

constexpr Date dates[] = {
    // After December the next dates that trade are January 31 and then April 3.
    {"Friday, December 29", at(12, 29, 9, 0, 2000), at(12, 29, 15, 0, 2000),
     at(12, 25, 9, 0, 2000), at(1, 31, 8, 30), at(12, 1, 9, 0, 2000), at(1, 31, 8, 30)},
    // 08:00 + 30 minutes. No other date of its week or its month trades.
    {"Wednesday, January 31", at(1, 31, 8, 30), at(1, 31, 16, 30),
     at(1, 31, 8, 30), at(4, 3, 9, 32), at(1, 31, 8, 30), at(4, 3, 9, 32)},
    // i = 92. Monday, April 9 is 98 and May 1 is 120.
    {"Tuesday, April 3", at(4, 3, 9, 32), at(4, 3, 17, 32),
     at(4, 3, 9, 32), at(4, 9, 9, 38), at(4, 3, 9, 32), at(5, 1, 10, 0)},
    // i = 119. Monday, May 7 is 126.
    {"Monday, April 30", at(4, 30, 9, 59), at(4, 30, 17, 59),
     at(4, 30, 9, 59), at(5, 7, 10, 6), at(4, 3, 9, 32), at(5, 1, 10, 0)},
    // i = 120. Friday, June 1 is 151.
    {"Tuesday, May 1", at(5, 1, 10, 0), at(5, 1, 18, 0),
     at(4, 30, 9, 59), at(5, 7, 10, 6), at(5, 1, 10, 0), at(6, 1, 10, 31)},
    // i = 179. Monday, June 25 is 175. July 1 is a Sunday.
    {"Friday, June 29", at(6, 29, 10, 59), at(6, 29, 18, 59),
     at(6, 25, 10, 55), at(7, 2, 9, 0), at(6, 1, 10, 31), at(7, 2, 9, 0)},
    {"Monday, July 2", at(7, 2, 9, 0), at(7, 2, 15, 0),
     at(7, 2, 9, 0), at(7, 9, 9, 0), at(7, 2, 9, 0), at(8, 1, 9, 0)},
};
constexpr int bars_a_day = 4;

class Chart final : public source::PineStrategyHost {
public:
    Chart() {
        source::PineStrategyConfig cfg{};
        cfg.initial_capital = 10000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.commission_value = 0;
        cfg.slippage = 0;
        cfg.process_orders_on_close = false;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours_by_date());
        set_pine_risk_max_cons_loss_days(1);
        // The first three hours of each date and its last one. Bars 0 to 5 trade at
        // 100 and all later ones at 90. January 31 has the bars 4 to 7.
        for (const auto& date : dates)
            for (const Stamp opens : {date.opens, date.opens + hour_ms, date.opens + 2 * hour_ms,
                                      date.closes - hour_ms}) {
                const double price = bars_.size() < 6 ? 100 : 90;
                bars_.push_back({price, price, price, price, 1, opens});
            }
    }

    bool play() {
        run(bars_.data(), static_cast<int>(bars_.size()), "60", "60");
        if (last_run_status() || !last_error().empty() || seen_ != bars_.size()) {
            std::cerr << "NOT COMPARED: expected status 0, no error, " << bars_.size() << " bars; got "
                      << last_run_status() << ", '" << last_error() << "', " << seen_ << " bars\n";
            return false;
        }
        const bool days = daily_bars();
        return trades() && days && times_agree_;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) daily_.push_back(bar);
    }

    // Each call fills at the open of the next bar: a lot from bar 5 to bar 6, and
    // one from bar 7 that the script never sells.
    void on_source_bar(const Bar& bar) override {
        const int index = pine_bar_index();
        ++seen_;
        if (index == 4 || index == 6) strategy_entry("lot", true);
        if (index == 5) strategy_close_all();

        const auto& date = dates[index / bars_a_day];
        const std::array<Stamp, 6> want{date.opens, date.week, date.month,
                                        date.closes, date.next_week, date.next_month};
        // On the symbol's own clock, and with its hours as the session argument.
        for (const char* session : {"", "regular"}) {
            const auto opens = [&](const char* period) {
                return pineforge::pine_time(bar.timestamp, period, session, "", "60", syminfo_.timezone,
                                            syminfo_.session);
            };
            const auto closes = [&](const char* period) {
                return pineforge::pine_time_close(bar.timestamp, period, session, "", "60", syminfo_.timezone,
                                                  syminfo_.session);
            };
            const std::array<Stamp, 6> got{opens("D"), opens("W"), opens("M"),
                                           closes("D"), closes("W"), closes("M")};
            if (got == want) continue;
            std::cerr << "FAIL " << date.name << ", bar " << index << ", session '" << session
                      << "': expected time and time_close of D, W, M";
            for (const Stamp value : want) std::cerr << ' ' << value;
            std::cerr << "; got";
            for (const Stamp value : got) std::cerr << ' ' << value;
            std::cerr << '\n';
            times_agree_ = false;
        }
    }

    // Without a daily feed the request builds its bars from the chart's: four a day,
    // of volume 1 each. January 31 opens at 100 and closes at 90.
    bool daily_bars() const {
        bool ok = true;
        for (std::size_t i = 0; i + 1 < std::size(dates); ++i) {
            const double open = i < 2 ? 100 : 90, close = i < 1 ? 100 : 90;
            const auto got = std::find_if(daily_.begin(), daily_.end(),
                                          [&](const Bar& bar) { return bar.timestamp == dates[i].opens; });
            if (got != daily_.end() && got->open == open && got->close == close && got->volume == bars_a_day)
                continue;
            std::cerr << "FAIL " << dates[i].name << ": expected a daily bar at " << dates[i].opens
                      << " with open/close/volume " << open << '/' << close << '/' << bars_a_day << "; got "
                      << daily_.size() << " daily bars";
            for (const auto& bar : daily_)
                std::cerr << ", " << bar.timestamp << ' ' << bar.open << '/' << bar.close << '/' << bar.volume;
            std::cerr << '\n';
            ok = false;
        }
        return ok;
    }

    // The first lot loses 90 - 100 = -10, so January 31 loses. That day ends when
    // April 3 opens. The limit then sells the second lot on bar 8, 90 - 90 = 0.
    bool trades() const {
        struct RoundTrip {
            int entry, exit;
            double pnl;
            bool by_limit;
        };
        constexpr RoundTrip expected[] = {{5, 6, -10, false}, {7, 8, 0, true}};
        bool ok = closed_trade_count() == std::size(expected) && live_position_size() == 0;
        for (std::size_t i = 0; ok && i < std::size(expected); ++i) {
            const Trade got = closed_trade(i);
            const auto& want = expected[i];
            const bool by_limit = got.close_cause == execution::CloseCause::RiskLimit;
            ok = got.is_long && got.qty == 1 && got.pnl == want.pnl && by_limit == want.by_limit
                && got.entry_time == bars_[want.entry].timestamp && got.exit_time == bars_[want.exit].timestamp;
        }
        if (ok) return true;
        std::cerr << "FAIL losing days: expected bars 5/6, net -10, and bars 7/8, net 0, by the limit, then flat; got";
        for (std::size_t i = 0; i < closed_trade_count(); ++i) {
            const Trade got = closed_trade(i);
            std::cerr << " bars " << got.entry_bar_index << '/' << got.exit_bar_index << ", net " << got.pnl
                      << (got.close_cause == execution::CloseCause::RiskLimit ? ", by the limit;" : ";");
        }
        std::cerr << " position " << live_position_size() << '\n';
        return false;
    }

    std::vector<Bar> bars_, daily_;
    std::size_t seen_ = 0;
    bool times_agree_ = true;
};

// Special hours on 140 dates in a row, each naming the weekday after its own. So none
// of them trades on its date, and a bar on the first belongs to the first date after
// them: Monday, January 7, 2030 + 140 days is Monday, May 27. That date's week closes
// when the night of the next Monday, June 3, opens: on Friday, May 31.
bool special_hours() {
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = "1830F-0315U1015-1430:3456|1830F3-0315F2U1015-1430:2";
    constexpr auto first = native_calendar::native_civil_days(2030, 1, 7);
    for (int i = 0; i < 140; ++i) {
        const auto date = native_calendar::native_civil_date(first + i);
        const int closes = 10 * 60 + i;
        char text[64];
        std::snprintf(text, sizeof text, "0900-%02d%02d:%d", closes / 60, closes % 60, weekday_digit(i + 1));
        symbol.session_corrections.emplace_back(
            static_cast<std::int32_t>(date.year * 10000 + date.month * 100 + date.day), text);
    }
    const tz_util::ZoneRestoreScope as_in_a_run;
    const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol);
    const Stamp bar = at(1, 7, 11, 0, 2030);
    const auto opens = compat::pine::IntradayCap::session_day_key(bar, symbol.session, symbol.timezone);
    const auto week = pineforge::pine_time_close(bar, "W", "", "", "15", symbol.timezone, symbol.session);
    // Expectation corrected: the number of May 27 -> the opening at 10:15 on January 7, because a session is known by
    // its opening. The bar is trading on a day off, which is a session of its own.
    constexpr Stamp want_opens = at(1, 7, 10, 15, 2030), want_week = at(5, 31, 18, 30, 2030);
    if (opens == want_opens && week == want_week) return true;
    std::cerr << "FAIL special hours: expected the opening " << want_opens << ", time_close(\"W\") " << want_week
              << "; got " << opens << ", " << week << '\n';
    return false;
}
}  // namespace

int main() {
    Chart chart;
    const bool ok = chart.play();
    return special_hours() && ok ? 0 : 1;
}
