// The exchange's daily file ends with the first trading day of a new week or month. That day
// belongs to the new one, however its bar is stamped: at the day's opening, on the evening
// before, at midnight of its date at the exchange or in UTC. The old week ends on its own last
// chart bar, with the close of its own last day.
//
//   w = request.security(syminfo.tickerid, "W", close)
//   m = request.security(syminfo.tickerid, "M", close)
//
// The same with lookahead, where the whole week or month shows from its first chart bar on.
// The market is invented: every hour closes one higher than the hour before.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Time = std::int64_t;
constexpr Time hour = 3'600'000;

constexpr Time date(int year, int month, int number) {
    return native_calendar::native_civil_days(year, month, number);
}

struct Hours {
    const char *zone, *text;
    int offset;          // hours from the exchange's winter clock to UTC
    int evening, night;  // the first hour on the evening before and how many there are
    bool apart;          // that evening follows the last trading day: Friday's is Monday's
    int from, to;        // the hours on the date itself
    bool mondays = true;
};
constexpr char new_york[] = "America/New_York";
constexpr Hours any_days{new_york, "0400-2000", 5, 0, 0, false, 4, 20};
constexpr Hours weekdays{new_york, "0400-2000:23456", 5, 0, 0, false, 4, 20};
constexpr Hours no_mondays{new_york, "0400-2000:3456", 5, 0, 0, false, 4, 20, false};
constexpr Hours overnight{new_york, "1800-1700", 5, 18, 6, false, 0, 17};
constexpr Hours night{"UTC", "1700-0100,0900-1500", 0, 17, 8, true, 9, 15};
constexpr Hours night_weekdays{"UTC", "1700-0100,0900-1500:23456", 0, 17, 8, true, 9, 15};
constexpr Hours tokyo{"Asia/Tokyo", "0900-1500", -9, 0, 0, false, 9, 15};

enum class Stamp { Utc, Exchange, Opening };  // midnight of the date, twice, and the day's opening
enum class Told { Nobody, Holiday, List, EarlyClose };
// Which chart bars of a request are compared: none, those before the file's last stamp, or
// those behind it, too, until the first period ends that the file doesn't hold whole.
enum class Compared { None, Before, All };

struct Row {
    const char* name;
    const Hours* hours;
    Stamp stamp;
    Time first, file, chart;    // the first date, the last one of the file and the chart's last
    Compared week = Compared::All, month = Compared::All;
    Time off = 0;               // a date without trading
    Told told = Told::Nobody;   // who says so, or that the chart's last date closes at 13:00
    std::size_t last_bars = 0;  // how many bars the chart's last date has, if not all
    bool joined = false;        // the run joins each chart bar from two of 30 minutes
};

// Monday 25 January to Monday 1 March 2027, the first trading day of a week and of a month.
constexpr Time start = date(2027, 1, 25), friday = date(2027, 2, 26), monday = date(2027, 3, 1);
constexpr Time tuesday = date(2027, 3, 2), week_later = date(2027, 3, 8);
// From Monday 24 January 2033 on. February and March begin on a Tuesday.
constexpr Time start_2033 = date(2033, 1, 24), first_of_march = date(2033, 3, 1);

std::vector<Row> rows() {
    const auto all = Compared::All, before = Compared::Before, none = Compared::None;
    return {
        {"Monday, midnight UTC, hours without days", &any_days, Stamp::Utc, start, monday, monday},
        {"Monday, midnight UTC", &weekdays, Stamp::Utc, start, monday, monday},
        {"Monday, midnight at the exchange", &weekdays, Stamp::Exchange, start, monday, monday},
        {"Monday, its opening", &weekdays, Stamp::Opening, start, monday, monday},
        {"Monday, midnight UTC, joined chart bars", &weekdays, Stamp::Utc, start, monday, monday,
         all, all, 0, Told::Nobody, 0, true},
        // Here midnight UTC is the day's opening, 09:00 in Tokyo.
        {"Monday, midnight UTC in Tokyo", &tokyo, Stamp::Utc, start, monday, monday},
        {"Monday from Sunday evening", &overnight, Stamp::Opening, start, monday, monday},
        // Where a night stands apart, Friday's counts for Monday.
        {"Monday from Friday evening", &night, Stamp::Opening, start, monday, monday, all, before},
        {"Monday from Friday evening, hours with days", &night_weekdays, Stamp::Opening, start, monday,
         monday, before, before},
        // No bar shows yet for which day this night counts. The hours say it.
        {"Friday evening alone", &night, Stamp::Opening, start, monday, monday, before, before, 0,
         Told::Nobody, 8},
        // Such a chart ends within the day, and Monday's own close is not on it.
        {"three hours of Monday", &weekdays, Stamp::Utc, start, monday, monday, all, all, 0,
         Told::Nobody, 3},
        {"Monday closes early", &weekdays, Stamp::Utc, start, monday, monday, all, all, 0,
         Told::EarlyClose, 9},
        {"Tuesday, no Mondays in the hours", &no_mondays, Stamp::Utc, start, tuesday, tuesday},
        {"Tuesday, nobody told that Monday is off", &weekdays, Stamp::Utc, start, tuesday, tuesday, all,
         all, monday},
        {"Tuesday, Monday is a holiday", &weekdays, Stamp::Utc, start, tuesday, tuesday, all, all, monday,
         Told::Holiday},
        {"Tuesday, Monday is not on the list", &weekdays, Stamp::Utc, start, tuesday, tuesday, all, all,
         monday, Told::List},
        // The week goes on here, and the month before ends on Monday.
        {"Tuesday opens the month, midnight UTC", &weekdays, Stamp::Utc, start_2033, first_of_march,
         first_of_march, none, before},
        {"Tuesday opens the month, its opening", &weekdays, Stamp::Opening, start_2033, first_of_march,
         first_of_march, none, all},
        // The daily file ends with a week and a month, and the chart goes on without it.
        {"the file ends on Friday, the chart a day later", &weekdays, Stamp::Opening, start, friday, monday},
        {"the file ends on Friday, the chart a week later", &weekdays, Stamp::Opening, start, friday,
         week_later},
        // The daily file ends with Monday, stamped at midnight UTC, and the chart goes on. Monday's
        // official bar belongs to Monday's own week and month: Friday's last chart bar shows
        // Friday's close, not Monday's.
        {"the file ends on Monday, the chart a day later", &weekdays, Stamp::Utc, start, monday, tuesday},
        {"the file ends on Monday, the chart a week later", &weekdays, Stamp::Utc, start, monday,
         week_later},
    };
}

struct Day {
    Time date, stamp, open, close;
    double price;  // of its last hour
};

struct Market {
    std::vector<Day> days;
    std::vector<Bar> chart;
};

Market invent(const Row& row) {
    const Hours& hours = *row.hours;
    const auto at = [&](Time on, int number) { return (on * 24 + number + hours.offset) * hour; };
    Market market;
    double price = 100;
    Time before = row.first - 3;  // the Friday before
    for (Time on = row.first; on <= row.chart; ++on) {
        const auto weekday = (on + 3) % 7;  // Monday is 0
        if (weekday > 4 || on == row.off || (weekday == 0 && !hours.mondays)) continue;
        std::vector<Time> opens;
        for (int n = 0; n < hours.night; ++n)
            opens.push_back(at(hours.apart ? before : on - 1, hours.evening + n));
        for (int n = hours.from; n < hours.to; ++n) opens.push_back(at(on, n));
        for (std::size_t n = 0; n < opens.size(); ++n) {
            ++price;
            if (on == row.chart && row.last_bars && n >= row.last_bars) continue;
            market.chart.push_back({price, price, price, price, 1, opens[n]});
        }
        const Time stamp = on > row.file || row.stamp == Stamp::Opening ? opens.front()
            : row.stamp == Stamp::Utc ? on * 24 * hour : at(on, 0);
        market.days.push_back({on, stamp, opens.front(), opens.back() + hour, price});
        before = on;
    }
    return market;
}

// The number of the week or month that holds a date.
Time period(bool week, Time on) {
    if (week) return (on + 3) / 7;
    const auto civil = native_calendar::native_civil_date(on);
    return civil.year * 12 + civil.month;
}

// What the request shows by chart bar, and nothing where it is not compared. The first period
// began before the chart. A day holds the chart bars from its stamp on.
std::vector<std::optional<double>> expected(const Row& row, const Market& market, bool week, bool ahead) {
    const auto& days = market.days;
    const auto& chart = market.chart;
    std::vector<std::optional<double>> result(chart.size());
    const auto compared = week ? row.week : row.month;
    if (compared == Compared::None) return result;
    const auto held = [&](std::size_t day) { return period(week, days[day].date); };
    const auto day_from = [&](std::size_t day, Time at) {
        while (day + 1 < days.size() && days[day + 1].stamp <= at) ++day;
        return day;
    };
    int ended = 0;
    double value = 0;
    for (std::size_t i = 0, day = 0; i < chart.size(); ++i) {
        day = day_from(day, chart[i].timestamp);
        if (compared == Compared::Before && days[day].date >= row.file) break;
        if (ahead) {
            auto last = day;
            while (last + 1 < days.size() && held(last + 1) == held(day)) ++last;
            if (last + 1 == days.size() || days[last].date > row.file) break;
            if (held(day) != held(0)) result[i] = days[last].price;
            continue;
        }
        const auto next = i + 1 < chart.size() ? day_from(day, chart[i + 1].timestamp) : day;
        if (held(next) != held(day)) {
            if (days[day].date > row.file) break;
            ++ended;
            value = days[day].price;
        }
        if (ended > 1) result[i] = value;
    }
    return result;
}

struct Requests final : source::PineStrategyHost {
    std::array<double, 4> latest{};
    std::vector<std::array<double, 4>> shown;  // by chart bar

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int site = 0; site < 4; ++site)
            register_security_eval(site, site < 2 ? "W" : "M", input_tf_, site % 2 != 0, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete || site % 2 != 0) latest[static_cast<std::size_t>(site)] = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(latest); }
};
constexpr const char* names[] = {"week", "week with lookahead", "month", "month with lookahead"};

int number(Time on) {
    const auto civil = native_calendar::native_civil_date(on);
    return static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
}

bool tell(Requests& host, const Row& row) {
    if (row.told == Told::Holiday) return host.add_session_holiday(number(row.off));
    if (row.told == Told::EarlyClose) return host.add_session_correction(number(row.chart), "0400-1300");
    if (row.told == Told::Nobody) return true;
    // The list goes on behind the chart's end.
    Row later = row;
    later.chart += 10;
    std::vector<std::pair<Time, Time>> list;
    for (const auto& day : invent(later).days) list.emplace_back(day.open, day.close);
    return host.set_symbol_calendar(std::move(list));
}

bool matches(const Row& row) {
    const auto market = invent(row);
    std::vector<Bar> official, input;
    for (const auto& day : market.days)
        if (day.date <= row.file)
            official.push_back({day.price, day.price, day.price, day.price, 1, day.stamp});
    for (Bar bar : market.chart) {
        input.push_back(bar);
        if (!row.joined) continue;
        bar.timestamp += hour / 2;
        input.push_back(bar);
    }
    Requests host;
    host.set_syminfo_timezone(row.hours->zone);
    host.set_syminfo_session(row.hours->text);
    host.set_syminfo_type(row.hours->night ? "futures" : "stock");
    const bool taken = tell(host, row)
        && host.set_native_security_feed("1D", official.data(), static_cast<int>(official.size()));
    host.run(input.data(), static_cast<int>(input.size()), row.joined ? "30" : "60", "60");
    if (!taken || !host.last_error().empty() || host.shown.size() != market.chart.size()) {
        std::cerr << "NOT COMPARED " << row.name << ": expected the days taken, " << market.chart.size()
                  << " chart bars and no error, got " << taken << ", " << host.shown.size() << " and '"
                  << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (int site = 0; site < 4; ++site) {
        const auto want = expected(row, market, site < 2, site % 2 != 0);
        std::size_t compared = 0, wrong = 0, first = 0;
        for (std::size_t i = 0; i < want.size(); ++i) {
            if (!want[i]) continue;
            ++compared;
            if (host.shown[i][static_cast<std::size_t>(site)] != *want[i] && !wrong++) first = i;
        }
        const bool asked = (site < 2 ? row.week : row.month) != Compared::None;
        if (!wrong && (compared || !asked)) continue;
        ok = false;
        if (!wrong) {
            std::cerr << "NOT COMPARED " << row.name << ", " << names[site] << ": no chart bar\n";
            continue;
        }
        std::cerr << "FAIL " << row.name << ", " << names[site] << ": " << wrong << " of " << compared
                  << " chart bars, first bar " << first << " at " << market.chart[first].timestamp
                  << ": expected " << *want[first] << ", got "
                  << host.shown[first][static_cast<std::size_t>(site)] << '\n';
    }
    return ok;
}

}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows()) ok = matches(row) && ok;
    return ok ? 0 : 1;
}
