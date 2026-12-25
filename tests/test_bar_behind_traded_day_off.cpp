#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A market has days of 24 hours and rests at weekends. The run lists a Friday as a day off, and
// until noon it trades all the same. That trading counts for Monday, whose day has begun on
// Thursday evening then, and so it opens the bar of the next week. Where the file has a daily bar
// for the day off, Monday's own still opens with the hours, on Sunday evening. No session ends at
// this stamp, since Sunday has none. So such a bar closes with its own day, not with the one
// before the weekend, and the array of days on the weekly chart has every day of its week.
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

// Four weeks from a Monday to a Friday. The second one ends with the day off.
constexpr Stamp first_monday = on(10, 6), day_off = on(10, 17), last_friday = on(10, 31);

// From Monday, 0, to Sunday.
constexpr Stamp weekday(Stamp date) { return (date - first_monday) % 7; }

// The day of a date ends at 17:00 in New York, which is four hours behind UTC in these weeks.
// There the next one begins.
constexpr Stamp end_of(Stamp date) { return (date * 1440 + 21 * 60) * minute; }
constexpr Stamp begin_of(Stamp date) { return end_of(date - 1); }

// The last trading date of the week that holds `date`.
constexpr Stamp last_of_week(Stamp date) {
    const auto friday = date - weekday(date) + 4;
    return friday == day_off ? friday - 1 : friday;
}

// Where the bar of the week from `monday` on opens.
// expectation corrected: behind the day off Sunday evening -> Thursday evening, because "Trading on
// any other date that is off belongs to the next trading date" (docs/pages/timeframes.md), and "with
// "1W" it opens the next week" (tests/test_request_day_of_two_bars.cpp, recorded on TradingView).
constexpr Stamp week_open(Stamp monday) { return begin_of(monday == day_off + 3 ? day_off : monday); }

constexpr double price_of(Stamp date) { return static_cast<double>(date - first_monday + 1); }

struct Row {
    Stamp open = 0, close = 0, day_close = 0, week_close = 0;
    std::vector<double> days;  // the closes in the array of days
    bool operator==(const Row& row) const {
        return open == row.open && close == row.close && day_close == row.day_close
            && week_close == row.week_close && days == row.days;
    }
};
std::ostream& operator<<(std::ostream& out, const Row& row) {
    out << "time " << row.open << ", time_close " << row.close << ", of \"D\" " << row.day_close << ", of \"W\" "
        << row.week_close << ", days";
    for (const double close : row.days) out << ' ' << close;
    return out;
}

struct Reader final : source::PineStrategyHost {
    const bool with_days;  // whether the script asks for the array
    std::vector<Row> rows;

    explicit Reader(bool array) : with_days(array) {
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("1700-1700:23456");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (with_days) register_security_lower_tf_eval(0, "D", input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool shown) override {
        if (!shown) return;
        if (security_lower_tf_sub_bar_index(id) == 0) days_.clear();
        days_.push_back(bar.close);
    }
    void clear_security(int) override { days_.clear(); }
    void on_source_bar(const Bar& bar) override {
        const auto close_of = [&](const char* period) {
            return pine_time_close(bar.timestamp, period, "", "", script_tf_, syminfo_.timezone, syminfo_.session);
        };
        rows.push_back({bar.timestamp, time_close(), close_of("D"), close_of("W"), days_});
    }

private:
    std::vector<double> days_;
};

struct Way {
    const char* name;
    bool hourly;  // a row for each hour, else for each date, the day off among them
    bool weekly;  // the chart, else a daily one
    bool live = false;
};
constexpr Way ways[]{{"weeks from hours, over history", true, true},
                     {"weeks from hours, live", true, true, true},
                     {"weeks from days", false, true},
                     {"daily bars", false, false}};

bool check(const Way& way) {
    std::vector<Bar> bars;
    std::vector<Row> wanted;
    std::size_t known = 0;  // a live run begins with the first week
    for (auto date = first_monday; date <= last_friday; ++date) {
        if (weekday(date) > 4) continue;
        const double price = price_of(date);
        const auto add = [&](Stamp stamp) { bars.push_back({price, price, price, price, 1, stamp}); };
        const auto day_close = end_of(date), week_close = end_of(last_of_week(date));
        const auto until = date == day_off ? day_close - 5 * 60 * minute : day_close;
        for (auto stamp = begin_of(date); stamp < until; stamp += 60 * minute) {
            add(stamp);
            if (!way.hourly) break;
        }
        if (!way.weekly) wanted.push_back({begin_of(date), day_close, day_close, week_close, {}});
        else if (weekday(date) == 0) wanted.push_back({week_open(date), week_close, day_close, week_close, {}});
        if (way.hourly && date != day_off) wanted.back().days.push_back(price);
        if (date == first_monday + 4) known = bars.size();
    }

    Reader reader(way.hourly);
    const auto date = native_calendar::native_civil_date(day_off);
    bool ok = reader.add_session_holiday(static_cast<int>(date.year * 10000 + date.month * 100 + date.day));
    const std::string input = way.hourly ? "60" : "D", chart = way.weekly ? "W" : "D";
    if (ok && way.live) {
        ok = reader.stream_begin(bars.data(), static_cast<int>(known), input, chart);
        for (auto i = known; ok && i < bars.size(); ++i) ok = reader.stream_push_bar(bars[i]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(bars.data(), static_cast<int>(bars.size()), input, chart);
    }
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.rows.size() != wanted.size()) {
        std::cerr << "NOT COMPARED " << way.name << ": expected " << wanted.size()
                  << " bars without an error, got " << reader.rows.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        // To which day the bar of the day off itself belongs is not this test's question.
        if (!way.weekly && wanted[i].open == begin_of(day_off)) continue;
        if (reader.rows[i] == wanted[i]) continue;
        std::cerr << "FAIL " << way.name << ", bar " << i + 1 << ": expected " << wanted[i] << "; got "
                  << reader.rows[i] << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Way& way : ways) ok &= check(way);
    return ok ? 0 : 1;
}
