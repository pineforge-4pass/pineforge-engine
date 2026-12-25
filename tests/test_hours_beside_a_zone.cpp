#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// time() and time_close() with a timezone and no hours, as in time("D", "", "America/New_York"), read the symbol's
// usual hours in that zone, as if the call had written them. As recorded on TradingView, a coin's two weeks and two
// months end at midnight in New York then, and a share's day has its usual hours in the named zone also on the day
// after Thanksgiving, which closes early. The rest follows from the same rule and isn't recorded: hours that name no
// days mean Monday to Friday here, a bar outside the hours in the zone has no day, and a chart of days with stamps at
// midnight reads the session of each bar. Without a zone nothing changes, and nothing does for the words "regular"
// and "extended", nor for hours with a night apart in front of the day, where Friday's evening counts for Monday. The
// dates are those of the public calendar, and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, day = 24 * hour;
const Stamp none = na<Stamp>();
constexpr Stamp at(int year, int month, int date, int hours = 0, int minutes = 0) {
    return native_calendar::native_civil_days(year, month, date) * day + hours * hour + minutes * minute;
}
const std::string new_york = "America/New_York", kolkata = "Asia/Kolkata", utc = "UTC";
const std::string usual = "0930-1600", written = "0930-1600:23456";

// One call, and what it has to give on the bar at `ms`. The two steps go back over the chart's bars and over those of
// the timeframe. It is asked from the bar with the number `from_bar` on.
struct Row {
    std::string timeframe, hours, zone;
    bool close;
    std::function<Stamp(Stamp)> wanted;
    int bars_back = 0, timeframe_bars_back = 0;
    std::size_t from_bar = 1;
};

std::string when(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto date = native_calendar::native_civil_date(ms / day);
    const auto minutes = ms % day / minute;
    const auto two = [](Stamp n) { return (n < 10 ? "0" : "") + std::to_string(n); };
    return std::to_string(date.year) + '-' + two(date.month) + '-' + two(date.day) + ' ' + two(minutes / 60) + ':'
        + two(minutes % 60);
}

class Reader final : public source::PineStrategyHost {
public:
    explicit Reader(const std::vector<Row>& asked) : rows(asked), failed(asked.size()) {}
    const std::vector<Row>& rows;
    std::vector<std::size_t> failed;
    std::vector<std::string> first;  // the first wrong answer of each row that has one
    std::size_t bars = 0;

private:
    void on_source_bar(const Bar& bar) override {
        ++bars;
        const auto ms = bar.timestamp;
        const auto &zone = syminfo_.timezone, &session = syminfo_.session;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            if (bars < row.from_bar) continue;
            const auto got = row.bars_back || row.timeframe_bars_back
                ? pine_time_offset(ms, row.bars_back, row.timeframe, row.hours, row.zone, row.timeframe_bars_back,
                                   row.close)
                : row.close ? pine_time_close(ms, row.timeframe, row.hours, row.zone, script_tf_, zone, session)
                            : pine_time(ms, row.timeframe, row.hours, row.zone, script_tf_, zone, session);
            const auto wanted = row.wanted(ms);
            if (got == wanted || failed[i]++) continue;
            first.push_back(std::string(row.close ? "time_close(\"" : "time(\"") + row.timeframe + "\", \"" + row.hours
                + "\", \"" + row.zone + "\", " + std::to_string(row.bars_back) + ", "
                + std::to_string(row.timeframe_bars_back) + ") on the bar of " + when(ms) + ": expected " + when(wanted)
                + ", got " + when(got));
        }
    }
};

struct Symbol {
    const char* kind;
    std::string zone, hours;
    std::vector<int> days_off;
    std::vector<std::pair<int, const char*>> short_days;
};
const Symbol coin{"crypto", "Etc/UTC", "24x7", {}, {}};
const Symbol share{"stock", new_york, usual, {20251127}, {{20251128, "0930-1300"}}};
const Symbol currency{"forex", new_york, "1700-1700", {}, {}};
const Symbol night_apart{"futures", "Asia/Taipei", "1500-0500,0845-1345", {}, {}};

bool check(const char* name, const Symbol& symbol, const std::vector<Stamp>& stamps, const std::string& chart,
           const std::vector<Row>& rows) {
    std::vector<Bar> bars;
    for (const auto ms : stamps) bars.push_back({10, 10, 10, 10, 1, ms});
    Reader script(rows);
    script.set_syminfo_type(symbol.kind);
    script.set_syminfo_timezone(symbol.zone);
    script.set_syminfo_session(symbol.hours);
    bool ready = true;
    for (const auto date : symbol.days_off) ready = ready && script.add_session_holiday(date);
    for (const auto& one : symbol.short_days) ready = ready && script.add_session_correction(one.first, one.second);
    if (ready) script.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.bars != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars and no error, got "
                  << script.bars << ", '" << script.last_error() << "'\n";
        return false;
    }
    for (const auto& line : script.first) std::cerr << "FAIL " << name << ": " << line << '\n';
    return script.first.empty();
}

// The bars of `length` from `first` up to `end`.
std::vector<Stamp> every(Stamp length, Stamp first, Stamp end) {
    std::vector<Stamp> stamps;
    for (auto ms = first; ms < end; ms += length) stamps.push_back(ms);
    return stamps;
}
// What holds up to `turn`, and what does from there on.
std::function<Stamp(Stamp)> turning(Stamp turn, Stamp before, Stamp behind) {
    return [=](Stamp ms) { return ms < turn ? before : behind; };
}
std::function<Stamp(Stamp)> always(Stamp value) {
    return [=](Stamp) { return value; };
}
// The bar of `length` that holds an instant, where these bars are counted from `from`, and `shift` later.
std::function<Stamp(Stamp)> counted(Stamp length, Stamp from, Stamp shift = 0) {
    return [=](Stamp ms) { return from + (ms - from) / length * length + shift; };
}

bool check_a_coin() {
    // Summer time in New York began on 9 March. The year's two weeks are counted from its first Monday, 6 January.
    const auto march = at(2025, 3, 17), local_march = at(2025, 3, 17, 4);
    const auto local_day = at(2025, 3, 13, 4);
    bool ok = check("a coin over the turn of two weeks", coin, every(hour, at(2025, 3, 14), at(2025, 3, 19)), "60", {
        {"2W", "", new_york, true, turning(local_march, local_march, at(2025, 3, 31, 4))},
        {"2W", "", new_york, false, turning(local_march, at(2025, 3, 3, 5), local_march)},
        {"D", "", new_york, false, counted(day, local_day)},
        {"D", "", new_york, true, counted(day, local_day, day)},
        {"W", "", new_york, false, turning(local_march, at(2025, 3, 10, 4), local_march)},
        {"240", "", kolkata, false, counted(4 * hour, at(2025, 3, 13, 18, 30))},
        {"60", "", new_york, false, counted(hour, march)},
        {"D", "", new_york, false, [=](Stamp ms) {
            return ms < at(2025, 3, 15) ? none : counted(day, local_day)(ms - day);
        }, 24, 0},
        {"D", "", new_york, false, counted(day, local_day, -day), 0, 1},
        // No zone, or a word.
        {"2W", "", "", true, turning(march, march, at(2025, 3, 31))},
        {"2W", "", "", false, turning(march, at(2025, 3, 3), march)},
        {"D", "", "", false, counted(day, at(2025, 3, 13))},
        {"60", "", "", false, counted(hour, march)},
        {"D", "regular", new_york, false, counted(day, local_day)},
        {"D", "regular", "", false, counted(day, at(2025, 3, 13))},
        {"D", "extended", new_york, false, counted(day, at(2025, 3, 13))},
        {"D", "extended", "", false, counted(day, at(2025, 3, 13))},
    });
    const auto may = at(2025, 5, 1), local_may = at(2025, 5, 1, 4);
    ok &= check("a coin over the turn of two months", coin, every(hour, at(2025, 4, 30), at(2025, 5, 3)), "60", {
        {"2M", "", new_york, true, turning(local_may, local_may, at(2025, 7, 1, 4))},
        {"2M", "", new_york, false, turning(local_may, at(2025, 3, 1, 5), local_may)},
        {"2M", "", "", true, turning(may, may, at(2025, 7, 1))},
        {"2M", "", "", false, turning(may, at(2025, 3, 1), may)},
    });
    return ok;
}

// Wednesday, 26 November 2025, and the Friday behind the day off, which closes at 13:00 in New York, 18:00 UTC.
bool check_a_short_day() {
    auto stamps = every(5 * minute, at(2025, 11, 26, 14, 30), at(2025, 11, 26, 21));
    for (const auto ms : every(5 * minute, at(2025, 11, 28, 14, 30), at(2025, 11, 28, 18))) stamps.push_back(ms);
    // This time of the bar's own date. The hours in UTC end at 16:00, and the bars behind that have none.
    const auto daily = [](Stamp time) { return [=](Stamp ms) { return ms / day * day + time; }; };
    const auto in_utc = [](Stamp time) {
        return [=](Stamp ms) { return ms % day < 16 * hour ? ms / day * day + time : none; };
    };
    const auto opens = 14 * hour + 30 * minute, closes = 21 * hour;
    return check("a share on a short day", share, stamps, "5", {
        {"1D", "", "", false, daily(opens)},
        {"1D", "", "", true, turning(at(2025, 11, 28), at(2025, 11, 26, 21), at(2025, 11, 28, 18))},
        {"1D", "", new_york, false, daily(opens)},
        {"1D", "", new_york, true, daily(closes)},
        {"1D", "", utc, false, in_utc(9 * hour + 30 * minute)},
        {"1D", "", utc, true, in_utc(16 * hour)},
        {"1D", written, new_york, true, daily(closes)},
        {"1D", written, utc, true, in_utc(16 * hour)},
        {"", "", new_york, false, [](Stamp ms) { return ms; }},
        {"", "", new_york, true, [](Stamp ms) { return ms + 5 * minute; }},
        // The first of November is a Saturday, and the next week begins on 1 December.
        {"W", "", new_york, false, always(at(2025, 11, 24, 14, 30))},
        {"W", "", new_york, true, always(at(2025, 12, 1, 14, 30))},
        {"M", "", new_york, false, always(at(2025, 11, 3, 14, 30))},
        {"D", "regular", new_york, true, daily(closes)},
    });
}

// The weekdays from 3 November to 5 December 2025 without the one that is `off`.
std::vector<Stamp> weekdays(Stamp off = none) {
    std::vector<Stamp> dates;
    for (auto date = at(2025, 11, 3); date < at(2025, 12, 6); date += day)
        if ((date / day + 3) % 7 < 5 && date != off) dates.push_back(date);
    return dates;
}
// What `answer` says of the last such day before the bar's date.
std::function<Stamp(Stamp)> the_day_before(const std::function<Stamp(Stamp)>& answer, Stamp off = none) {
    return [=](Stamp ms) {
        auto date = ms / day * day - day;
        while ((date / day + 3) % 7 > 4 || date == off) date -= day;
        return answer(date);
    };
}

// Days that carry their date alone. By the list the 27th is off and the 28th closes early.
bool check_a_chart_of_days() {
    const auto off = at(2025, 11, 27), early = at(2025, 11, 28);
    const auto stamps = weekdays(off);
    const auto own_close = [=](Stamp date) { return date + (date == early ? 18 : 21) * hour; };
    const auto opens = [](Stamp ms) { return ms + 14 * hour + 30 * minute; };
    const auto closes = [](Stamp ms) { return ms + 21 * hour; };
    const auto monday = [](Stamp ms) { return ms - (ms / day + 3) % 7 * day; };
    // The bar before is Friday's on a Monday, and Wednesday's behind the day off. In front of the first one the hours
    // go on alone, and on 31 October New York still had its summer time.
    const auto before = [=](Stamp first) {
        return [=](Stamp ms) {
            const int dates = ms == at(2025, 11, 28) ? 2 : (ms / day + 3) % 7 == 0 ? 3 : 1;
            return ms == at(2025, 11, 3) ? first : opens(ms - dates * day);
        };
    };
    const auto december = at(2025, 12, 1);
    return check("a share's days at midnight", share, stamps, "1D", {
        {"D", "", new_york, false, opens},
        {"D", "", new_york, true, closes},
        {"", "", new_york, false, opens},
        {"D", "", utc, false, [](Stamp ms) { return ms + 9 * hour + 30 * minute; }},
        {"W", "", new_york, false, [=](Stamp ms) { return opens(monday(ms)); }},
        {"W", "", new_york, true, [=](Stamp ms) { return closes(monday(ms) + 4 * day); }},
        {"M", "", new_york, false, turning(december, opens(at(2025, 11, 3)), opens(december))},
        {"M", "", new_york, true, turning(december, closes(at(2025, 11, 28)), closes(at(2025, 12, 31)))},
        {"D", "", new_york, false, before(none), 1, 0},
        {"D", "", new_york, false, before(at(2025, 10, 31, 13, 30)), 0, 1},
        {"D", "", "", true, own_close},
        // A step in a shorter timeframe comes to a bar of the chart, by its own time: to this one or to the one before.
        {"60", "", new_york, false, the_day_before([](Stamp date) { return date; }, off), 0, 1, 2},
        {"60", "", new_york, true, the_day_before(own_close, off), 0, 1, 2},
        {"60", "", new_york, true, own_close, 0, -1},
    });
}

// The same days, and a currency's, whose sessions meet, with the stamps of their closes. A bar's date is that of its
// stamp in UTC here. Which bar lies in front of the data such a file doesn't say, so the steps begin with the second.
bool check_days_at_their_closes() {
    const auto off = at(2025, 11, 27), early = at(2025, 11, 28);
    const auto its_date = [](const std::function<Stamp(Stamp)>& answer) {
        return [=](Stamp ms) { return answer(ms / day * day); };
    };
    const auto itself = [](Stamp ms) { return ms; };
    const auto rows_of = [&](const std::string& zone, const std::function<Stamp(Stamp)>& opens,
                             const std::function<Stamp(Stamp)>& closes, const std::function<Stamp(Stamp)>& stamp,
                             Stamp left_out) {
        return std::vector<Row>{
            {"D", "", zone, false, its_date(opens)},
            {"D", "", zone, true, its_date(closes)},
            {"D", "", zone, false, the_day_before(opens, left_out), 0, 1, 2},
            {"D", "", zone, true, the_day_before(closes, left_out), 0, 1, 2},
            {"60", "", zone, false, the_day_before(stamp, left_out), 0, 1, 2},
            {"60", "", zone, true, the_day_before(stamp, left_out), 0, 1, 2},
            {"60", "", zone, true, itself, 0, -1},
        };
    };
    const auto shares = [=](Stamp date) { return date + (date == early ? 18 : 21) * hour; };
    const auto currencies = [](Stamp date) { return date + 22 * hour; };
    std::vector<Stamp> share_stamps, currency_stamps;
    for (const auto date : weekdays(off)) share_stamps.push_back(shares(date));
    for (const auto date : weekdays()) currency_stamps.push_back(currencies(date));
    bool ok = check("a share's days at their closes", share, share_stamps, "1D",
        rows_of(new_york, [](Stamp date) { return date + 14 * hour + 30 * minute; },
                [](Stamp date) { return date + 21 * hour; }, shares, off));
    // A session from 17:00 to 17:00 in New York ends at 22:00 in UTC. The same hours read in UTC end at 17:00 there.
    ok &= check("a currency's days at their closes", currency, currency_stamps, "1D",
        rows_of(utc, [](Stamp date) { return date - 7 * hour; }, [](Stamp date) { return date + 17 * hour; },
                currencies, none));
    return ok;
}

// The night of Friday, 14 March 2025, and the Monday for which it counts: from 15:00 to 13:45 there, eight hours ahead
// of UTC. A zone in the call changes nothing.
bool check_a_night_apart() {
    auto stamps = every(hour, at(2025, 3, 14, 7), at(2025, 3, 14, 21));
    for (const auto ms : every(hour, at(2025, 3, 17, 0, 45), at(2025, 3, 17, 5, 45))) stamps.push_back(ms);
    const auto opens = always(at(2025, 3, 14, 7)), closes = always(at(2025, 3, 17, 5, 45));
    return check("a night apart in front of a Monday", night_apart, stamps, "60", {
        {"D", "", "", false, opens},
        {"D", "", "", true, closes},
        {"D", "", night_apart.zone, false, opens},
        {"D", "", night_apart.zone, true, closes},
        {"D", "", new_york, false, opens},
        {"D", "", new_york, true, closes},
    });
}

// Outside a run the same rule holds, also for hours that change from a date on.
bool check_without_a_run() {
    const std::string dated = "0930-1600#20251128/0930-1300#20251129/0930-1600";
    const auto opens = at(2025, 11, 28, 14, 30);
    const std::vector<std::pair<Stamp, Stamp>> rows{
        {timeframe_time(opens, "1D", "", utc, "5", new_york, usual), at(2025, 11, 28, 9, 30)},
        {timeframe_time_close(opens, "1D", "", utc, "5", new_york, usual), at(2025, 11, 28, 16)},
        {timeframe_time_close(at(2025, 3, 10, 17), "2W", "", new_york, "60", utc, "24x7"), at(2025, 3, 17, 4)},
        {timeframe_time_close(at(2025, 3, 10, 17), "2W", "", "", "60", utc, "24x7"), at(2025, 3, 17)},
        {timeframe_time(opens, "M", "", new_york, "5", new_york, dated), at(2025, 11, 3, 14, 30)},
        {timeframe_time_close(opens, "1D", "", new_york, "5", new_york, dated), at(2025, 11, 28, 18)},
    };
    bool ok = true;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].first == rows[i].second) continue;
        std::cerr << "FAIL without a run, row " << i << ": expected " << when(rows[i].second) << ", got "
                  << when(rows[i].first) << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = check_a_coin();
    ok &= check_a_short_day();
    ok &= check_a_chart_of_days();
    ok &= check_days_at_their_closes();
    ok &= check_a_night_apart();
    ok &= check_without_a_run();
    return ok ? 0 : 1;
}
