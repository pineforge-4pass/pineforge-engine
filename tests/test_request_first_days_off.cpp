// The first requested period when the days that open it were off. A week, month, quarter
// or year is whole if the data begin no later than its first trading time. The hours, the
// list of days or the bars themselves show that a session was off.
// The market is invented: every chart bar closes one higher than the bar before.
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
namespace nc = pineforge::native_calendar;
using Time = std::int64_t;
using Bars = std::vector<Bar>;
constexpr Time minute = 60'000, hour = 60 * minute, day = 24 * hour;
const double absent = na<double>();
int failures = 0;

// Dates are counted from 1970, instants are UTC.
constexpr Time date(int year, int month, int number) {
    return nc::native_civil_days(year, month, number);
}
constexpr Time jan(int number) { return date(2024, 1, number); }
constexpr Time at(Time on, int hours, int minutes = 0) {
    return on * day + hours * hour + minutes * minute;
}
// 1 January 1970 was a Thursday.
bool weekend(Time on) { return (on + 3) % 7 >= 5; }

struct Hours {
    const char *zone, *text;
    int first, close;  // The first trade and the close, in minutes of the exchange's day.
    bool evening;      // The session opens on the evening before its date.
};
constexpr char new_york[] = "America/New_York";
// UTC in winter: 22:00 to 22:00, 23:00 to 22:00, 14:30 to 21:00, 09:00 to 01:00 of the
// next date, and in Sydney 23:00 of the date before to 05:00.
constexpr Hours overnight{new_york, "1700-1700", 17 * 60, 17 * 60, true};
constexpr Hours hour_late{new_york, "1700-1700", 18 * 60, 17 * 60, true};
constexpr Hours daytime{new_york, "0930-1600", 9 * 60 + 30, 16 * 60, false};
constexpr Hours extended{new_york, "0400-2000", 4 * 60, 20 * 60, false};
constexpr Hours sydney{"Australia/Sydney", "1000-1600", 10 * 60, 16 * 60, false};

struct Row {
    const char* name;
    Hours hours;
    const char* chart;
    std::vector<const char*> requests;
    Time first;                        // The opening of the first chart bar.
    std::vector<Time> closed, listed;  // Dates without a bar, and dates on the list.
    bool whole;                        // Whether the first period is shown.
    bool finer;                        // The same with finer bars from a week before the chart.
    Time lone = 0;                     // One more chart bar, before the first.
    const char* own = nullptr;         // The hours of the listed dates, if they are not off.
};

// The first trade and the close of the session of a date.
std::pair<Time, Time> session(const Hours& hours, Time on) {
    const auto instant = [&](Time local, int minutes) {
        const auto civil = nc::native_civil_date(local);
        return nc::resolve_civil(hours.zone, static_cast<int>(civil.year), civil.month, civil.day,
                                 minutes / 60, minutes % 60).value().epoch_ms;
    };
    return {instant(on - hours.evening, hours.first), instant(on, hours.close)};
}

// The number of the requested period that holds a date. Weeks begin on Monday.
Time period(const std::string& tf, Time on) {
    const auto civil = nc::native_civil_date(on);
    const Time month = civil.year * 12 + civil.month - 1;
    if (tf == "W") return (on + 3) / 7;
    if (tf == "2W") return (on + 3) / 14;
    return tf == "M" ? month : tf == "3M" ? month / 3 : month / 12;
}

struct Chart {
    Bars bars;
    std::vector<Time> ends, periods;
};

// Bars of an hour or of a session, up to the first bar of the third period.
Chart chart_of(const Row& row, const std::string& tf) {
    Chart chart;
    for (Time on = row.first / day - 1;; ++on) {
        if (weekend(on)) continue;
        const auto [open, close] = session(row.hours, on);
        const Time width = row.chart == std::string("D") ? close - open : hour;
        for (Time t = open; t < close; t += width) {
            if (t < row.first && t != row.lone) continue;
            const double price = 100 + static_cast<double>(chart.bars.size());
            chart.bars.push_back({price, price, price, price, 1, t});
            chart.ends.push_back(std::min(t + width, close));
            chart.periods.push_back(period(tf, on));
            if (chart.periods.back() == chart.periods.front() + 2) return chart;
        }
    }
}

enum Feed { ChartOnly, Finer, Daily, DailyFromData, AtMidnight };

// Bars of 15 minutes or of a day, from a week before the chart on, or those of a day from
// its first date on. With `traded` the market did trade on the closed dates, and only the
// chart lacks those bars.
Bars other_bars(const Row& row, const Chart& chart, Feed feed, bool traded) {
    Bars bars;
    const auto add = [&](Time from, Time to, Time width, double price) {
        for (Time t = from; t < to; t += width) bars.push_back({price, price, price, price, 1, t});
    };
    const Time first = chart.bars.front().timestamp, last = chart.bars.back().timestamp;
    for (Time on = first / day - (feed == DailyFromData ? 0 : 7);; ++on) {
        const auto [open, close] = session(row.hours, on);
        if (open > last || (feed == Finer && open >= first)) break;
        if (weekend(on)) continue;
        if (!traded && std::count(row.closed.begin(), row.closed.end(), on) != 0) continue;
        if (feed == Finer) {
            add(open, std::min(close, first), 15 * minute, 1);
            continue;
        }
        // Months are built from the daily bars, so each of them closes where the chart does.
        double price = 1;
        for (const auto& bar : chart.bars)
            if (bar.timestamp >= open && bar.timestamp < close) price = bar.close;
        add(open, close, close - open, price);
    }
    if (feed == Finer)
        for (std::size_t i = 0; i < chart.bars.size(); ++i)
            add(chart.bars[i].timestamp, chart.ends[i], 15 * minute, chart.bars[i].close);
    return bars;
}

// The exchange's days and its bars of the requested timeframe, from the midnight in UTC on with
// which the data begin. The days are cut there and last from one stamp to the next. The longer
// bars hold their own dates, and each has the first of them for a stamp.
std::array<Bars, 2> files_at_midnight(const Row& row, const Chart& chart, const std::string& tf,
                                      bool traded) {
    std::array<Bars, 2> files;
    const Time from = chart.bars.front().timestamp / day * day, last = chart.bars.back().timestamp;
    std::optional<Time> held;
    auto bar = chart.bars.begin();
    for (Time on = from / day;; ++on) {
        const auto [open, close] = session(row.hours, on);
        if (open > last) return files;
        if (weekend(on)) continue;
        if (!traded && std::count(row.closed.begin(), row.closed.end(), on) != 0) continue;
        for (Time t = std::max(open, from); t < std::min(close, last + 1); t += hour) {
            const double price = bar->timestamp == t ? (bar++)->close : 1;
            const auto add = [&](Bars& bars, bool opens, Time stamp) {
                if (opens) bars.push_back({price, price, price, price, 0, stamp});
                bars.back().high = std::max(bars.back().high, price);
                bars.back().low = std::min(bars.back().low, price);
                bars.back().close = price;
                bars.back().volume += 1;
            };
            const Time midnight = t / day * day;
            add(files[0], files[0].empty() || files[0].back().timestamp != midnight, midnight);
            add(files[1], held != period(tf, on), on * day);
            held = period(tf, on);
        }
    }
}

struct Shown {
    double off = absent, gaps = absent, on = absent;
};

// A period that is shown gives its last close: with lookahead from its first bar on, else
// from its last bar on, and with gaps on that bar alone.
std::vector<Shown> expected(const Chart& chart, bool whole) {
    std::vector<Shown> want(chart.bars.size());
    double held = absent;
    for (std::size_t begin = 0, end = 0; begin < want.size(); begin = end) {
        while (end < want.size() && chart.periods[end] == chart.periods[begin]) ++end;
        const bool shown = whole || begin > 0;
        const double close = chart.bars[end - 1].close;
        for (auto i = begin; i < end; ++i) {
            want[i].off = held;
            if (shown) want[i].on = close;
        }
        // The third period has one bar and does not close.
        if (shown && end < want.size()) held = want[end - 1].off = want[end - 1].gaps = close;
    }
    return want;
}

// Three registered requests, and two whose timeframe the script chooses on each bar.
enum Site { Off, Gaps, On, ChosenOff, ChosenOn, Sites };

class Requests final : public source::PineStrategyHost {
public:
    Requests(std::string tf, bool all) : tf_(std::move(tf)), all_(all) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(Off, tf_, input_tf_, false, false);
        register_security_eval(Gaps, tf_, input_tf_, false, true);
        if (all_) register_security_eval(On, tf_, input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == On) shown_.at(static_cast<std::size_t>(id)) = bar.close;
    }
    void clear_security(int id) override { shown_.at(static_cast<std::size_t>(id)) = absent; }
    void on_source_bar(const Bar& bar) override {
        if (all_) {
            choose(ChosenOff, bar);
            choose(ChosenOn, bar);
        }
        reads.push_back({bar.timestamp, shown_});
    }
    struct Read {
        Time time;
        std::array<double, Sites> shown;
    };
    std::vector<Read> reads;

private:
    void choose(Site site, const Bar& bar) {
        auto& cursor = cursors_[static_cast<std::size_t>(site - ChosenOff)];
        if (!cursor)
            cursor.emplace(make_runtime_security_cursor(tf_, site == ChosenOn, false, false, false));
        const auto index = static_cast<std::uint64_t>(reads.size());
        cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool complete) {
            if (complete || site == ChosenOn) shown_[site] = requested.close;
        }, [] {});
    }
    std::string tf_;
    bool all_;
    std::array<double, Sites> shown_{absent, absent, absent, absent, absent};
    std::array<std::optional<source::PineRuntimeSecurityCursor>, 2> cursors_;
};

void check(const Row& row, const std::string& tf, bool whole, bool all, Feed feed = ChartOnly,
           bool traded = false, bool all_days = false) {
    const auto label = std::string(row.name) + ", " + tf
        + (feed == Finer ? ", finer bars" : feed == Daily ? ", daily bars"
           : feed == DailyFromData ? ", daily bars from the data on"
           : feed == AtMidnight ? std::string(", ") + row.hours.text + ", files cut at midnight"
           : all ? "" : ", alone")
        + (traded ? " of the closed date" : "") + (all_days ? ", all days listed" : "");
    const auto chart = chart_of(row, tf);
    const auto want = expected(chart, whole);
    const auto count = static_cast<int>(chart.bars.size());
    Requests host(tf, all);
    host.set_syminfo_string("tickerid", "FABLE:PEBBLE");
    host.set_syminfo_type("cfd");
    host.set_syminfo_timezone(row.hours.zone);
    host.set_syminfo_session(row.hours.text);
    bool ready = true;
    for (const Time on : row.listed) {
        const auto civil = nc::native_civil_date(on);
        const auto number = static_cast<std::int32_t>(
            civil.year * 10'000 + civil.month * 100 + civil.day);
        ready = (row.own ? host.add_session_correction(number, row.own)
                         : host.add_session_holiday(number)) && ready;
    }
    if (all_days) {
        std::vector<std::pair<Time, Time>> list;
        for (Time on = chart.bars.front().timestamp / day;
             list.empty() || list.back().first <= chart.bars.back().timestamp; ++on) {
            const bool closed = std::count(row.closed.begin(), row.closed.end(), on) != 0;
            if (!weekend(on) && (traded || !closed)) list.push_back(session(row.hours, on));
        }
        ready = host.set_symbol_calendar(list) && ready;
    }
    const bool by_day = feed == Daily || feed == DailyFromData;
    const auto more = feed == Finer || by_day ? other_bars(row, chart, feed, traded) : Bars{};
    const auto extra = static_cast<int>(more.size());
    if (feed == Finer) ready = host.set_aux_security_feed(more.data(), extra, "15") && ready;
    if (by_day) ready = host.set_native_security_feed("D", more.data(), extra) && ready;
    if (feed == AtMidnight) {
        const auto files = files_at_midnight(row, chart, tf, traded);
        for (const bool days : {true, false}) {
            const Bars& file = files[days ? 0 : 1];
            ready = host.set_native_security_feed(days ? "D" : tf, file.data(),
                                                  static_cast<int>(file.size())) && ready;
        }
    }
    if (ready) host.run(chart.bars.data(), count, row.chart, row.chart);
    if (!ready || host.last_run_status() != 0 || !host.last_error().empty()
        || host.reads.size() != chart.bars.size()) {
        std::cerr << "NOT COMPARED " << label << ": expected " << count
                  << " chart bars, status 0 and no error, got " << host.reads.size()
                  << ", status " << host.last_run_status() << ", '" << host.last_error() << "'\n";
        ++failures;
        return;
    }
    constexpr const char* names[] = {"lookahead off", "gaps on", "lookahead on",
                                     "chosen, lookahead off", "chosen, lookahead on"};
    for (int site = Off; site < (all ? Sites : On); ++site) {
        for (std::size_t i = 0; i < want.size(); ++i) {
            const auto& read = host.reads[i];
            const double got = read.shown[static_cast<std::size_t>(site)];
            const double value = site == Gaps ? want[i].gaps
                : site == On || site == ChosenOn ? want[i].on : want[i].off;
            if (read.time == chart.bars[i].timestamp
                && (got == value || (is_na(got) && is_na(value)))) continue;
            std::cerr << "FAIL " << label << ", " << names[site] << ": bar " << i << " of "
                      << count << " at " << read.time << " shows " << got << ", expected "
                      << value << " at " << chart.bars[i].timestamp << '\n';
            ++failures;
            break;
        }
    }
}

// Nothing is listed. 1 January 2024 is a Monday and opens a week, a pair of weeks, a month,
// a quarter and a year. By the hours its session runs from 31 December, 22:00 UTC, to
// 1 January, 22:00. The data start at midnight, so 22 of its hours lie in them without a bar.
// Measured on TradingView: the month is shown.
const Row closed_first{"closed 1st, from the evening", hour_late, "60",
                       {"M", "W", "2W", "3M", "12M"}, at(jan(1), 23), {jan(1)}, {}, true, true};

const std::vector<Row> rows{
    closed_first,
    // Measured on TradingView: these four are left out. Monday's session ended on Monday at
    // 22:00 and lies wholly before the data. So does the one of the 1st, which ended at 21:00.
    // On the 10th the month and the week had traded before. The session of 1 February
    // opened on 31 January at 22:00 and has bars, but not its first five hours.
    {"Tuesday from midnight", overnight, "60", {"W"}, at(jan(16), 0), {}, {}, false, false},
    // Finer bars from before the chart show what the chart cannot: the 1st had none.
    {"closed 1st, from the 2nd", daytime, "60", {"M"}, at(jan(2), 14, 30), {jan(1)}, {}, false, true},
    {"from the 10th", overnight, "60", {"M", "W"}, at(jan(10), 12), {jan(1)}, {}, false, false},
    {"from 03:00 on the 1st", overnight, "60", {"M"}, at(date(2024, 2, 1), 3), {}, {}, false, false},

    // One bar at 10:00 on the 1st: its session was not off.
    {"one bar on the 1st", hour_late, "60", {"M", "W"}, at(jan(1), 23), {jan(1)}, {}, false, false,
     at(jan(1), 10)},
    // The daily bar of the 1st would open before the start and be missing anyway.
    {"closed 1st, daily chart", overnight, "D", {"M"}, at(jan(1), 22), {jan(1)}, {}, false, true},
    // Data from Tuesday morning. Monday's session closed on Monday, on the exchange's clock,
    // but at 05:00 and at 01:00 UTC behind the start. Monday did trade.
    {"Sydney from Tuesday", sydney, "60", {"W"}, at(jan(15), 23), {}, {}, false, false},
    {"long day from Tuesday", extended, "60", {"W"}, at(jan(16), 9), {}, {}, false, false},

    // By the hours alone: 1 February 2025 is a Saturday. The month opens with the session of
    // Monday the 3rd, on Sunday at 22:00 or on Monday at 14:30.
    {"1st on a Saturday, from Sunday", overnight, "60", {"M"}, at(date(2025, 2, 2), 22), {}, {},
     true, true},
    {"1st on a Saturday, from Monday", daytime, "60", {"M"}, at(date(2025, 2, 3), 14, 30), {}, {},
     true, true},

    // The list names the 1st. The month opens with the session of the 2nd, on the 1st at
    // 22:00 or on the 2nd at 14:30.
    {"listed 1st, from the evening", overnight, "60", {"M"}, at(jan(1), 22), {jan(1)}, {jan(1)},
     true, true},
    {"listed 1st, from the 2nd", daytime, "60", {"M", "3M", "12M"}, at(jan(2), 14, 30), {jan(1)},
     {jan(1)}, true, true},
    {"listed 1st, daily chart", overnight, "D", {"M", "3M", "12M"}, at(jan(1), 22), {jan(1)},
     {jan(1)}, true, true},
    // Without the session of the 2nd, or without its first hours.
    {"listed 1st, from the 3rd", daytime, "60", {"M"}, at(jan(3), 14, 30), {jan(1)}, {jan(1)},
     false, false},
    {"listed 1st, daily chart from the 3rd", overnight, "D", {"M"}, at(jan(2), 22), {jan(1)},
     {jan(1)}, false, false},
    {"listed 1st, from midnight on the 3rd", overnight, "60", {"M"}, at(jan(3), 0), {jan(1)},
     {jan(1)}, false, false},
    {"listed 1st, from noon on the 2nd", overnight, "60", {"M"}, at(jan(2), 12), {jan(1)},
     {jan(1)}, false, false},
    {"listed 1st, from the 10th", overnight, "60", {"M"}, at(jan(10), 12), {jan(1)}, {jan(1)},
     false, false},
    {"listed 1st, day hours from the 10th", daytime, "60", {"M"}, at(jan(10), 16, 30), {jan(1)},
     {jan(1)}, false, false},
    // The market traded on the listed date. The list still answers for the time before the
    // data, unless finer bars show that trading began there.
    {"listed 1st with bars", overnight, "60", {"M"}, at(jan(1), 10), {}, {jan(1)}, true, false},
    // The list gives the 1st hours of its own: that day the market opens at 02:00 in New York,
    // 07:00 UTC, and not on the evening before.
    {"1st with later hours", overnight, "60", {"M"}, at(jan(1), 7), {jan(1)}, {jan(1)}, true, true, 0,
     "0200-1700"},

    // Monday 15 January is listed. The week opens with Tuesday's session, on Monday at 22:00
    // or on Tuesday at 14:30.
    {"listed Monday, from the evening", overnight, "60", {"W"}, at(jan(15), 22), {jan(15)},
     {jan(15)}, true, true},
    {"listed Monday, from Tuesday", daytime, "60", {"W"}, at(jan(16), 14, 30), {jan(15)},
     {jan(15)}, true, true},
    {"listed Monday, from midnight on Wednesday", overnight, "60", {"W"}, at(jan(17), 0),
     {jan(15)}, {jan(15)}, false, false},
    {"listed Monday, from Wednesday", daytime, "60", {"W"}, at(jan(17), 14, 30), {jan(15)},
     {jan(15)}, false, false},

    // 1 March 2024 is a Friday and listed. A weekend follows, and Monday's session opens the
    // month, on Sunday the 3rd at 22:00 or on Monday at 14:30.
    {"listed Friday, from Sunday", overnight, "60", {"M"}, at(date(2024, 3, 3), 22),
     {date(2024, 3, 1)}, {date(2024, 3, 1)}, true, true},
    {"listed Friday, from Monday", daytime, "60", {"M"}, at(date(2024, 3, 4), 14, 30),
     {date(2024, 3, 1)}, {date(2024, 3, 1)}, true, true},
    // 1 December 2024 is a Sunday: the list takes nothing from the month.
    {"listed Sunday", overnight, "60", {"M"}, at(date(2024, 12, 1), 22), {date(2024, 12, 1)},
     {date(2024, 12, 1)}, true, true},
};
}  // namespace

int main() {
    for (const auto& row : rows) {
        for (const auto* tf : row.requests) {
            check(row, tf, row.whole, false);
            check(row, tf, row.whole, true);
        }
        check(row, row.requests.front(), row.finer, true, Finer);
    }
    // The chart begins as if the 1st had been off. A bar of that date in another feed shows
    // that it was not. Daily bars without one change nothing.
    check(closed_first, "M", false, true, Finer, true);
    check(closed_first, "M", false, true, Daily, true);
    check(closed_first, "M", true, true, Daily);
    // The daily bars can begin with the data, and a list of all trading days with them. Neither
    // knows the time before, but the chart still shows that the 1st was off. Main shows no first
    // week and month if it has both, up to the end of the second one, and is right without the list.
    for (const char* const tf : {"W", "M"})
        for (const bool traded : {false, true})
            for (const bool all_days : {false, true})
                check(closed_first, tf, !traded, true, DailyFromData, traded, all_days);
    // A file that cuts its days at midnight in UTC has one for the evening of the 1st, too. It
    // shows nothing of the 1st itself unless it holds trades from before the chart.
    Row gap = closed_first;
    gap.hours.text = "1800-1700";
    for (const Row& row : {closed_first, gap})
        for (const char* const tf : {"W", "M"})
            for (const bool traded : {false, true}) check(row, tf, !traded, true, AtMidnight, traded);
    return failures == 0 ? 0 : 1;
}
