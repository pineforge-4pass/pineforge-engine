// What a week and a month show where the exchange's daily or weekly file ends.
//
//   w = request.security(syminfo.tickerid, "W", close)
//   m = request.security(syminfo.tickerid, "M", close)
//
// The file's last day belongs to its own week and month, however its bar is stamped: at the day's
// opening, on the evening before, at midnight of its date at the exchange or in UTC. So a week
// before it ends on its own last chart bar, with the close of its own last day.
// Where the chart goes on behind the file, its own bars tell the days: also for which date a night
// counts that stands apart from its day, and in which week a Saturday lies. In the week or
// month of the file's last day the days on file don't make that one whole, and the chart's bars do.
// Where the file's last day is its last trading day, it stays the exchange's.
//
// The same with lookahead, which shows a whole week or month from its first chart bar on, and a
// running one as far as the chart goes. With gaps only one chart bar has the value: with lookahead
// the first one, else the one that ends the week or month.
// A C++ program's own series keeps the days on file as its last week, also where the chart goes on.
// The market is invented: every bar of an hour closes one higher than the bar before. So are the rows by
// day of a Saturday behind a night: within the day TradingView has no bar there, and Monday's date is the
// only one that fits those on both sides.
#include "native_htf_subscriptions_fixture.hpp"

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
using Time = std::int64_t;
constexpr Time minute = 60'000, hour = 60 * minute;

constexpr Time date(int year, int month, int number) {
    return native_calendar::native_civil_days(year, month, number);
}

struct Hours {
    const char *zone, *text;
    int offset;          // minutes from the exchange's winter clock to UTC
    int evening, night;  // the evening before: its first minute and how many bars it has
    bool apart;          // that evening follows the last trading day: Friday's is Monday's
    int from, to;        // the minutes on the date itself
    bool mondays = true;
};
constexpr char new_york[] = "America/New_York";
constexpr Hours any_days{new_york, "0400-2000", 300, 0, 0, false, 240, 1200};
constexpr Hours weekdays{new_york, "0400-2000:23456", 300, 0, 0, false, 240, 1200};
constexpr Hours no_mondays{new_york, "0400-2000:3456", 300, 0, 0, false, 240, 1200, false};
constexpr Hours regular{new_york, "0930-1600", 300, 0, 0, false, 570, 960};
constexpr Hours overnight{new_york, "1800-1700", 300, 1080, 6, false, 0, 1020};
constexpr Hours night{"UTC", "1700-0100,0900-1500", 0, 1020, 8, true, 540, 900};
constexpr Hours night_weekdays{"UTC", "1700-0100,0900-1500:23456", 0, 1020, 8, true, 540, 900};
constexpr Hours sunday_night{"UTC", "1700-0100U0900-1500:23456", 0, 1020, 8, false, 540, 900};
constexpr Hours tokyo{"Asia/Tokyo", "0900-1500", -540, 0, 0, false, 540, 900};

// Midnight of the date, twice, the day's opening and an hour before that.
enum class Stamp { Utc, Exchange, Opening, HourBefore };
enum class Told { Nobody, Holiday, List, EarlyClose };
// Which chart bars of a request are compared: none, those before the file's last day, or all.
enum class Compared { None, Before, All };

struct Row {
    std::string name;
    const Hours* hours;
    Stamp stamp;
    Time first, file, chart;    // the first date, the last one of the file and the chart's last
    Compared week = Compared::All, month = Compared::All;
    Time off = 0;               // a date without trading
    Told told = Told::Nobody;   // who says so, or that the chart's last date closes at 13:00
    std::size_t last_bars = 0;  // how many bars the chart's last date has, if not all
    bool joined = false;        // the run joins each chart bar from two of 30 minutes
    double over = 0;            // how far official closes lie above the chart's
    Time hole = 0;              // a trading date without a chart bar
    Time saturday = 0;          // one that trades
    bool weeks = false;         // the file has weeks, not days
    bool days = false;          // the chart has days, as bars that come in like this
};

// Monday 25 January to Monday 1 March 2027, the first trading day of a week and of a month.
constexpr Time start = date(2027, 1, 25), friday = date(2027, 2, 26), monday = date(2027, 3, 1);
constexpr Time tuesday = date(2027, 3, 2), week_later = date(2027, 3, 8), two_weeks = date(2027, 3, 12);
// From Monday 24 January 2033 on. February and March begin on a Tuesday.
constexpr Time start_2033 = date(2033, 1, 24), first_of_march = date(2033, 3, 1);

std::vector<Row> rows() {
    const auto all = Compared::All, before = Compared::Before, none = Compared::None;
    std::vector<Row> table{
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
        // The week goes on here, and the month before ends on Monday. The stamp lies in the last hour of that
        // Monday, as the one of the 1st of February lies in the last hour of January.
        // expectation corrected: a month up to the bar of 18:00 -> up to the one of 19:00, because with such hours
        // "the day, the week and the month begin with the first early bar" (docs/pages/mtf.md). Before, the bar of
        // 18:00 showed a close that the next one makes.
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
    // The file ends within the week or with it, and the chart with this week or with the next. The
    // official closes lie half a point above the chart's, so a value tells who made it.
    const std::pair<const char*, Time> ends[] = {{"Monday", monday}, {"Tuesday", tuesday},
                                                 {"Thursday", date(2027, 3, 4)}, {"Friday", date(2027, 3, 5)}};
    const auto add = [&](const Hours& hours, const std::string& what, Time file, Time chart) -> Row& {
        Row row{std::string(hours.text) + ", " + what, &hours, Stamp::Opening, start, file, chart};
        row.over = 0.5;
        return table.emplace_back(std::move(row));
    };
    for (const Hours* hours : {&regular, &night}) {
        for (const auto& [name, file] : ends)
            for (const bool longer : {false, true})
                add(*hours, "the file ends on " + std::string(name) + " and the chart on Friday"
                    + (longer ? " a week later" : ""), file, longer ? two_weeks : date(2027, 3, 5));
        add(*hours, "the file ends on a Tuesday without a chart bar", tuesday, two_weeks).hole = tuesday;
        // expectation corrected: a week of Monday's and Tuesday's official bars beside a night apart -> the whole
        // one, from Friday evening on, because the chart's bars "alone make the week and the month in which the
        // exchange's daily bars end" (docs/pages/mtf.md), and they tell for which date that night counts.
        add(*hours, "the file ends on Tuesday, stamped at midnight UTC", tuesday, two_weeks).stamp = Stamp::Utc;
        add(*hours, "the file ends on Tuesday, all trading days listed", tuesday, two_weeks).told = Told::List;
        add(*hours, "weeks up to Friday", date(2027, 3, 5), two_weeks).weeks = true;
        // The Saturday belongs to the week before it, and nothing told of it but its bars. With a night apart from
        // the day it is one day with Monday, in Monday's week.
        // expectation corrected: files whose last day and last week end with that Saturday -> a last day that ends
        // with Monday, and a last week that ends with Friday, because it is recorded on TradingView that one daily
        // bar runs from Friday's evening over the Saturday to Monday's close and opens the new week.
        for (const bool weeks : {false, true}) {
            const Time file = !hours->apart ? date(2027, 3, 6) : weeks ? date(2027, 3, 5) : week_later;
            Row& row = add(*hours, std::string(weeks ? "weeks" : "days") + " up to a Saturday", file, two_weeks);
            row.saturday = date(2027, 3, 6);
            row.weeks = weeks;
        }
    }
    add(regular, "a chart of days, the file ends on Tuesday", tuesday, two_weeks).days = true;
    // Friday's official bar has the stamp of Thursday's close, and it is the chart's last day all the same.
    Row& closes = add(overnight, "a chart of days, the file stamped at the closes before", friday, friday);
    closes.days = true;
    closes.stamp = Stamp::HourBefore;
    // Behind the file a Saturday that only its bars show is a day of its own if the run lists the Monday behind it
    // as off: "The Saturday's week and its month stay its own", and the evening behind it "is Tuesday's"
    // (docs/pages/mtf.md).
    Row& off = add(night_weekdays, "the file ends on Tuesday, a Saturday before a listed day off", tuesday, two_weeks);
    off.saturday = date(2027, 3, 6);
    off.off = week_later;
    off.told = Told::Holiday;
    // The file goes on behind the chart, and Friday is off there, which nobody told. The night of such hours "opens on
    // the trading date before its own" (docs/pages/timeframes.md), so Monday's bar has the stamp of Thursday's evening.
    // The next one opens on Monday's evening: so Monday trades, and its bar is in no week that ends on Thursday.
    for (const Hours* hours : {&night, &night_weekdays})
        add(*hours, "the chart ends on Thursday and the file on Tuesday, Friday is off", date(2027, 3, 9),
            date(2027, 3, 4)).off = date(2027, 3, 5);
    // Named days put the night of a Monday on Friday's evening, and this market trades it on Sunday's. Behind the
    // chart no bar shows that. The file's stamps at midnight carry their dates, and Monday's bar is in the next week.
    for (const Stamp stamp : {Stamp::Utc, Stamp::Opening})
        add(sunday_night, std::string("the chart ends on Friday and the file on Tuesday, stamped at ")
            + (stamp == Stamp::Utc ? "midnight" : "the opening"), date(2027, 3, 9), date(2027, 3, 5)).stamp = stamp;
    return table;
}

struct Day {
    Time date, stamp, open, close;
    double price;  // of its last bar
};

struct Market {
    std::vector<Day> days;  // ten dates more than the chart and the file have
    std::vector<Bar> chart;
};

Market invent(const Row& row) {
    const Hours& hours = *row.hours;
    const auto at = [&](Time on, int minutes) { return (on * 1440 + minutes + hours.offset) * minute; };
    Market market;
    double price = 100;
    Time before = row.first - 3;  // the Friday before
    for (Time on = row.first; on <= std::max(row.file, row.chart) + 10; ++on) {
        const auto weekday = (on + 3) % 7;  // Monday is 0
        if ((weekday > 4 && on != row.saturday) || on == row.off || (weekday == 0 && !hours.mondays)) continue;
        std::vector<Time> opens;
        for (int n = 0; n < hours.night; ++n)
            opens.push_back(at(hours.apart ? before : on - 1, hours.evening + 60 * n));
        for (int m = hours.from; m < hours.to; m += 60) opens.push_back(at(on, m));
        for (std::size_t n = 0; n < opens.size(); ++n) {
            ++price;
            if (on > row.chart || on == row.hole || (row.days && n + 1 < opens.size())) continue;
            if (on == row.chart && row.last_bars && n >= row.last_bars) continue;
            market.chart.push_back({price, price, price, price, 1, opens[row.days ? 0 : n]});
        }
        const Time stamp = row.stamp == Stamp::Opening ? opens.front()
            : row.stamp == Stamp::HourBefore ? opens.front() - hour
            : row.stamp == Stamp::Utc ? on * 24 * hour : at(on, 0);
        // Behind a night apart a Saturday that nobody told of and the Monday behind it are one day.
        if (hours.apart && row.saturday && on == row.saturday + 2) {
            Day& joined = market.days.back();
            joined.date = on;
            joined.close = at(on, hours.to);
            joined.price = price;
        } else {
            market.days.push_back({on, stamp, opens.front(), at(on, hours.to), price});
        }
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

// Four requests, and the same ones with gaps behind them.
constexpr const char* names[] = {"week", "week with lookahead", "month", "month with lookahead"};
constexpr std::size_t sites = 2 * std::size(names);
constexpr bool of_weeks(std::size_t site) { return site % 4 < 2; }
constexpr bool looks_ahead(std::size_t site) { return site % 2 != 0; }
constexpr bool has_gaps(std::size_t site) { return site >= std::size(names); }

// The opening and the close of a requested bar, 0 for no value.
struct Shown {
    double open = 0, close = 0;
};
bool operator!=(const Shown& one, const Shown& other) { return one.open != other.open || one.close != other.close; }
std::ostream& operator<<(std::ostream& out, const Shown& bar) { return out << bar.open << '/' << bar.close; }

// What the request shows by chart bar, and nothing where it is not compared. The first period began
// before the chart. A day holds the chart bars from its opening on.
std::vector<std::optional<Shown>> expected(const Row& row, const Market& market, std::size_t site) {
    const auto& days = market.days;
    const auto& chart = market.chart;
    const bool week = of_weeks(site), gaps = has_gaps(site);
    std::vector<std::optional<Shown>> result(chart.size());
    const auto compared = week ? row.week : row.month;
    if (compared == Compared::None) return result;
    const auto held = [&](std::size_t day) { return period(week, days[day].date); };
    const auto day_from = [&](std::size_t day, Time at) {
        while (day + 1 < days.size() && days[day + 1].open <= at) ++day;
        return day;
    };
    int ended = 0;
    std::size_t begun = 0;  // the first chart bar of the week or month
    Shown value;
    for (std::size_t i = 0, day = 0; i < chart.size(); ++i) {
        const auto before = day;
        day = day_from(day, chart[i].timestamp);
        if (held(before) != held(day)) begun = i;
        if (compared == Compared::Before && days[day].date >= row.file) break;
        auto first = day, last = day;  // the trading days of that week or month
        while (first > 0 && held(first - 1) == held(day)) --first;
        while (last + 1 < days.size() && held(last + 1) == held(day)) ++last;
        // A file of weeks says nothing of a month.
        const bool official = days[last].date <= row.file && (week || !row.weeks);
        const Shown whole{official ? days[first].price + row.over : chart[begun].open,
                          days[last].price + (official ? row.over : 0)};
        if (looks_ahead(site)) {
            if (held(day) == held(0)) continue;
            // The file's last day can stand for a week or month that nobody has whole.
            if (days[last].date > row.chart && row.file >= row.chart) break;
            value = whole;
            if (days[last].date > row.chart) value.close = chart.back().close;
            result[i] = gaps && held(before) == held(day) ? Shown{} : value;
            continue;
        }
        const bool ends = day == last
            && (i + 1 == chart.size() || day_from(day, chart[i + 1].timestamp) != day);
        if (ends) {
            ++ended;
            value = whole;
        }
        if (ended > 1) result[i] = gaps && !ends ? Shown{} : value;
    }
    return result;
}

struct Requests final : source::PineStrategyHost {
    const bool few;  // without lookahead and gaps the kernel can serve the requests itself
    std::array<Shown, sites> latest{};
    std::vector<std::array<Shown, sites>> shown;  // by chart bar

    explicit Requests(bool alone) : few(alone) {}
    std::size_t site_of(int id) const { return static_cast<std::size_t>(few ? 2 * id : id); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < (few ? 2 : static_cast<int>(sites)); ++id) {
            const auto site = site_of(id);
            register_security_eval(id, of_weeks(site) ? "W" : "M", input_tf_, looks_ahead(site), has_gaps(site));
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || looks_ahead(site_of(id))) latest[site_of(id)] = {bar.open, bar.close};
    }
    void clear_security(int id) override { latest[site_of(id)] = {}; }
    void on_source_bar(const Bar&) override { shown.push_back(latest); }
};

int number(Time on) {
    const auto civil = native_calendar::native_civil_date(on);
    return static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
}

bool tell(Requests& host, const Row& row, const Market& market) {
    if (row.told == Told::Holiday) return host.add_session_holiday(number(row.off));
    if (row.told == Told::EarlyClose) return host.add_session_correction(number(row.chart), "0400-1300");
    if (row.told == Told::Nobody) return true;
    std::vector<std::pair<Time, Time>> list;
    for (const auto& day : market.days) list.emplace_back(day.open, day.close);
    return host.set_symbol_calendar(std::move(list));
}

std::vector<Bar> file_of(const Row& row, const Market& market) {
    std::vector<Bar> official;
    Time held = 0;
    for (const auto& day : market.days) {
        if (day.date > row.file) break;
        const double price = day.price + row.over;
        if (row.weeks && std::exchange(held, period(true, day.date)) == period(true, day.date))
            official.back().high = official.back().close = price;
        else official.push_back({price, price, price, price, 1, day.stamp});
    }
    return official;
}

bool matches(const Row& row, bool few) {
    const auto market = invent(row);
    const auto official = file_of(row, market);
    std::vector<Bar> input;
    for (Bar bar : market.chart) {
        input.push_back(bar);
        if (!row.joined) continue;
        bar.timestamp += hour / 2;
        input.push_back(bar);
    }
    Requests host(few);
    host.set_syminfo_timezone(row.hours->zone);
    host.set_syminfo_session(row.hours->text);
    host.set_syminfo_type(row.hours->night ? "futures" : "stock");
    const bool taken = tell(host, row, market) && host.set_native_security_feed(
        row.weeks ? "1W" : "1D", official.data(), static_cast<int>(official.size()));
    host.run(input.data(), static_cast<int>(input.size()), row.days ? "1D" : row.joined ? "30" : "60",
             row.days ? "1D" : "60");
    const std::string name = row.name + (few ? ", two requests alone" : "");
    if (!taken || !host.last_error().empty() || host.shown.size() != market.chart.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected the file taken, " << market.chart.size()
                  << " chart bars and no error, got " << taken << ", " << host.shown.size() << " and '"
                  << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t site = 0; site < sites; ++site) {
        if (few && (looks_ahead(site) || has_gaps(site))) continue;
        const auto want = expected(row, market, site);
        std::size_t compared = 0, wrong = 0, first = 0;
        for (std::size_t i = 0; i < want.size(); ++i) {
            if (!want[i]) continue;
            ++compared;
            if (host.shown[i][site] != *want[i] && !wrong++) first = i;
        }
        const bool asked = (of_weeks(site) ? row.week : row.month) != Compared::None;
        if (!wrong && (compared || !asked)) continue;
        ok = false;
        const std::string request = std::string(names[site % 4]) + (has_gaps(site) ? " and gaps" : "");
        if (!wrong) {
            std::cerr << "NOT COMPARED " << name << ", " << request << ": no chart bar\n";
            continue;
        }
        std::cerr << "FAIL " << name << ", " << request << ": " << wrong << " of " << compared
                  << " chart bars, first bar " << first << " at " << market.chart[first].timestamp
                  << ": expected " << *want[first] << ", got " << host.shown[first][site] << '\n';
    }
    return ok;
}

// The file ends on Tuesday and the chart on Friday a week later. A program's own series is made of
// the days that it was given, as docs/pages/native-engine.md says: "A period the supplied bars only
// partly cover yields a partial bucket". So its week ends with Tuesday's official close.
bool program_keeps_its_days() {
    Row row{"a program's own series", &regular, Stamp::Opening, start, tuesday, two_weeks};
    row.over = 0.5;
    const auto market = invent(row);
    auto spec = l6_fixture::base_spec("60", "60", "last-official-day");
    spec.type = "stock";
    spec.timezone = row.hours->zone;
    spec.session = row.hours->text;
    spec.subscriptions.resize(2);
    spec.subscriptions[0].tf = "D";
    spec.subscriptions[0].authoritative_bars = file_of(row, market);
    spec.subscriptions[1].tf = "W";
    l6_fixture::SeriesHost host;
    const bool applied = host.configure_native(spec).status == NativeSetupStatus::Applied;
    host.run(market.chart.data(), static_cast<int>(market.chart.size()), "60", "60", false, 4,
             MagnifierDistribution::ENDPOINTS);
    Time opens = 0;
    double want = 0, got = 0;
    for (const auto& day : market.days) {
        if (day.date == monday) opens = day.open;
        if (day.date == row.file) want = day.price + row.over;
    }
    for (const auto& delivery : host.deliveries)
        if (delivery.subscription == 1 && delivery.bar.timestamp == opens) got = delivery.bar.close;
    if (applied && host.last_error().empty() && got == want) return true;
    std::cerr << "FAIL " << row.name << ", the week of the file's last day: expected " << want << ", got "
              << got << " and '" << host.last_error() << "'\n";
    return false;
}

}  // namespace

int main() {
    bool ok = program_keeps_its_days();
    for (const auto& row : rows())
        for (const bool few : {false, true}) ok = matches(row, few) && ok;
    return ok ? 0 : 1;
}
