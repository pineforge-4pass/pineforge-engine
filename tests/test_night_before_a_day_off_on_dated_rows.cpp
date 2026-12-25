#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// On hours such as 1500-0500,0845-1345 a night opens on the evening before its date, and so a run asks which
// evening opens the day behind a day off. A row that is stamped on the evening in front of the day off shows that
// this night trades, and then it opens there. A row that is stamped at midnight carries only its date and can't
// show the night, and one of a week can't show a night inside it. There the day opens on the evening right before
// its own date, though nobody trades on the day off, as recorded on TradingView on charts of days and of weeks.
// So time("D") shows it, and time() of a week, a month or several days, weeks or months does so where that day
// is their first one. A chart of weeks that the run joins from such rows begins there as well. The run lists its
// days off by their dates. The days off and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(Stamp year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int hour, int minutes) {
    return ((date * 24 + hour - 8) * 60 + minutes) * minute;
}

// The first date of a week, one inside it and one at its end, the first one of a year, two in a row.
constexpr Stamp days_off[]{on(2031, 12, 15), on(2031, 12, 25), on(2032, 1, 1), on(2032, 1, 9),
                           on(2032, 1, 19), on(2032, 1, 20)};
constexpr Stamp first_date = on(2031, 12, 1), last_date = on(2032, 1, 30);  // a Monday, a Friday

constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }  // 0 is a Monday
bool trades(Stamp date) {
    return weekday(date) < 5 && std::find(std::begin(days_off), std::end(days_off), date) == std::end(days_off);
}
// 15:00 on the trading date before, in front of the days off that lie between.
Stamp night_ahead(Stamp date) {
    do --date;
    while (!trades(date));
    return local(date, 15, 0);
}
// 15:00 right before the date, for a Monday on Friday.
Stamp usual_opening(Stamp date) { return local(date - (weekday(date) ? 1 : 3), 15, 0); }

constexpr const char* timeframes[]{"D", "2D", "W", "2W", "M", "3M"};

// Which period holds a trading date. Each year counts its trading dates and its weeks anew, the weeks
// from the first Monday on.
std::pair<Stamp, Stamp> period(const std::string& timeframe, Stamp date) {
    const auto monday_of = [](Stamp year) {
        const Stamp first = on(year, 1, 1);
        return first + (7 - weekday(first)) % 7;
    };
    const Stamp year = native_calendar::native_civil_date(date).year;
    const Stamp month = native_calendar::native_civil_date(date).month, monday = date - weekday(date);
    if (timeframe == "D") return {date, 0};
    if (timeframe == "W") return {monday, 0};
    if (timeframe == "M") return {year, month};
    if (timeframe == "3M") return {year, (month - 1) / 3};
    if (timeframe == "2W") {
        const Stamp counted = date < monday_of(year) ? year - 1 : year;
        return {counted, (monday - monday_of(counted)) / 14};
    }
    Stamp before = 0;
    for (Stamp earlier = on(year, 1, 1); earlier < date; ++earlier) before += trades(earlier);
    return {year, before / 2};
}

// The first trading date of the period that holds `date`.
Stamp first_of(const std::string& timeframe, Stamp date) {
    const auto held = period(timeframe, date);
    Stamp first = date;
    for (Stamp before = date - 1; !trades(before) || period(timeframe, before) == held; --before)
        if (trades(before)) first = before;
    return first;
}

int number(Stamp of) {
    const auto date = native_calendar::native_civil_date(of);
    return static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
}

enum class Stamped { at_the_opening, at_midnight, at_midnight_utc };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC"};

struct Reader final : source::PineStrategyHost {
    struct Read {
        Stamp time;
        std::vector<Stamp> opens;  // by timeframe
    };
    std::vector<Read> reads;

    void on_source_bar(const Bar& bar) override {
        Read read{bar.timestamp, {}};
        for (const char* timeframe : timeframes)
            read.opens.push_back(pine_time(bar.timestamp, timeframe, "", "", session_timeframe(),
                                           syminfo_.timezone, syminfo_.session));
        reads.push_back(read);
    }
};

bool check(const char* hours, Stamped stamped, const char* input, const char* chart, bool live) {
    // Of each bar of the chart: its first trading date and its time.
    struct Expected {
        Stamp date, time;
    };
    const bool weeks = std::string(chart) == "1W", weekly_rows = std::string(input) == "1W";
    std::vector<Bar> rows;
    std::vector<Expected> wanted;
    // Only a row's own stamp shows a night ahead of days off.
    const auto opening = [&](Stamp date) {
        const bool shown = stamped == Stamped::at_the_opening && (!weekly_rows || first_of("W", date) == date);
        return shown ? night_ahead(date) : usual_opening(date);
    };
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!trades(date) || (weekly_rows && first_of("W", date) != date)) continue;
        const Stamp stamp = stamped == Stamped::at_the_opening ? opening(date)
            : stamped == Stamped::at_midnight ? local(date, 0, 0) : date * 1440 * minute;
        const double price = 100 + static_cast<double>(rows.size());
        rows.push_back({price, price, price, price, 1, stamp});
        if (!weeks) wanted.push_back({date, stamp});
        else if (first_of("W", date) == date) wanted.push_back({date, opening(date)});
    }

    Reader reader;
    reader.set_syminfo_timezone("Etc/GMT-8");
    reader.set_syminfo_session(hours);
    bool ok = true;
    for (const Stamp date : days_off) ok = ok && reader.add_session_holiday(number(date));
    if (ok && live) {
        constexpr std::size_t known = 5;
        ok = reader.stream_begin(rows.data(), static_cast<int>(known), input, chart);
        for (auto row = known; ok && row < rows.size(); ++row) ok = reader.stream_push_bar(rows[row]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(rows.data(), static_cast<int>(rows.size()), input, chart);
        ok = !reader.last_run_status();
    }
    const auto name = std::string(hours) + ", a chart of " + chart + " from rows of " + input + ' '
        + stamp_names[static_cast<int>(stamped)] + (live ? ", live" : ", over history");
    if (!ok || !reader.last_error().empty() || reader.reads.size() != wanted.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << wanted.size() << " bars without an error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }
    const auto same = [&](const Expected& bar, const char* what, Stamp want, Stamp got) {
        if (got == want) return;
        ok = false;
        std::cerr << "FAIL [" << name << "] " << what << " on the bar of " << number(bar.date) << ": expected "
                  << want << ", got " << got << '\n';
    };
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        same(wanted[i], "its own time", wanted[i].time, reader.reads[i].time);
        for (std::size_t frame = 0; frame < std::size(timeframes); ++frame)
            same(wanted[i], timeframes[frame], opening(first_of(timeframes[frame], wanted[i].date)),
                 reader.reads[i].opens[frame]);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* hours : {"1500-0500,0845-1345:23456", "1500-0500,0845-1345"}) {
        for (const Stamped stamped : {Stamped::at_the_opening, Stamped::at_midnight, Stamped::at_midnight_utc}) {
            for (const char* chart : {"1D", "1W"}) ok &= check(hours, stamped, "1D", chart, false);
            // At midnight of the exchange Friday's night still trades, and a stream would ask for a bar there.
            if (stamped != Stamped::at_midnight) ok &= check(hours, stamped, "1D", "1D", true);
        }
        for (const bool live : {false, true}) ok &= check(hours, Stamped::at_the_opening, "1W", "1W", live);
    }
    return ok ? 0 : 1;
}
