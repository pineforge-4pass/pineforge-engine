#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A daily bar stamped at midnight carries only a date. That can be midnight at the exchange or
// in UTC, which is still the evening before in New York. The bar belongs to the trading day of
// that date, whatever the clock says. So weeks and months requested on such rows hold the same
// rows, open at the same time and show on the same bars as on rows stamped at the opening of
// their day: made before the run or during it, without lookahead or with it, over history or
// live, with the hours of the market told or not. A stamp a while behind the opening of its day
// changes nothing either, also on a listed day off that trades and opens the week or the month.
// Nor does a stamp where the day before closes change the weeks: Sunday doesn't trade, so none
// closes there, and that bar is Monday's, also where the hours name no days.
// As recorded on TradingView, a finished week shows on its last daily bar, its time is the
// opening of its first day, and lookahead shows its last price from its first bar on. A week or
// a month that began before the file is left out. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2028, month, day); }

// The 3rd of July is a Monday. Two weeks count from the year's first Monday, the 3rd of
// January, so one such period begins on the 19th of June and one on that 3rd of July.
constexpr Stamp june19 = on(6, 19), last_date = on(9, 30);
constexpr const char* timeframes[]{"W", "2W", "M", "3M"};

// The first date of the period that holds `date`, and that of the next one.
std::array<Stamp, 2> period(std::size_t timeframe, Stamp date) {
    if (timeframe < 2) {
        const Stamp length = timeframe == 0 ? 7 : 14, first = date - (date - june19) % length;
        return {first, first + length};
    }
    const int month = static_cast<int>(native_calendar::native_civil_date(date).month);
    if (timeframe == 2) return {on(month, 1), on(month + 1, 1)};
    return {on(7, 1), on(10, 1)};
}

// The daily bars of a market in New York, from one date to another.
struct File {
    const char* name;
    const char* hours;         // none where nobody has told them: such a market never closes
    int opens;                 // in minutes from midnight of the trading date
    bool weekends;             // whether Saturdays and Sundays have bars
    Stamp from;
    std::array<Stamp, 2> off;  // the days off that the run lists
    bool off_trades = false;   // whether these have bars all the same
    Stamp until = last_date;
};
constexpr File files[]{
    {"a day market", "0930-1600", 570, false, on(7, 3), {}},
    {"a day market with a Friday and a Monday off", "0930-1600", 570, false, on(7, 3), {on(8, 25), on(9, 4)}},
    // A Tuesday begins August, and a Monday a week and two weeks.
    {"a day market that trades on two days off", "0930-1600", 570, false, on(7, 3), {on(8, 1), on(8, 14)}, true},
    {"a market that opens on the evening before", "1800-1700:23456", -360, false, on(7, 3), {}},
    {"hours not told, no bars on weekends", nullptr, 0, false, on(7, 3), {}},
    {"hours not told, bars on every day", nullptr, 0, true, on(7, 1), {}},
};
constexpr File no_days_named{"a market that opens on the evening before and names no days", "1800-1700", -360, false,
                             on(7, 3), {}, false, on(7, 28)};

constexpr bool weekday(Stamp date) { return (date - june19) % 7 < 5; }

// Whether the market can trade on that date, as far as the run knows.
bool trades(const File& file, Stamp date) {
    return !file.hours || (weekday(date) && (file.off_trades || (date != file.off[0] && date != file.off[1])));
}

enum Stamped { AtTheOpening, AtMidnight, AtMidnightUtc, HalfAnHourLate, AtTheCloseBefore };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC",
                                    "stamped half an hour behind the opening", "stamped where the day before closes"};

// New York is four hours behind UTC in these months.
constexpr Stamp local(Stamp date, int minutes) { return (date * 1440 + 240 + minutes) * minute; }

Stamp stamp(const File& file, Stamped stamped, Stamp date) {
    if (stamped == AtMidnightUtc) return date * 1440 * minute;
    if (stamped == HalfAnHourLate) return local(date, file.opens + 30);
    if (stamped == AtTheCloseBefore) return local(date, file.opens - 60);
    return local(date, stamped == AtMidnight ? 0 : file.opens);
}

// Each timeframe without lookahead and with it.
constexpr std::size_t requests = 8;
constexpr bool ahead(std::size_t request) { return request % 2 != 0; }

// What a request shows: the time of its bar, and the numbers of its first and last row from 1
// on, which are their prices. Zeros stand for nothing.
struct Shown {
    Stamp time = 0;
    double open = 0, close = 0;
};

// On the row `bar`, in a run that begins with `known` rows.
Shown expected(const File& file, const std::vector<Stamp>& dates, std::size_t request, std::size_t bar,
               std::size_t known) {
    const auto bounds = [&](std::size_t row) { return period(request / 2, dates[row]); };
    auto last = bar;
    if (ahead(request)) {
        // The period of the row itself, as far as its rows are known.
        const auto rows = std::max(known, bar + 1);
        while (last + 1 < rows && dates[last + 1] < bounds(bar)[1]) ++last;
    } else {
        // The last period that is over. It ends with its last row if no later date in it can
        // trade. Else the next row tells.
        const auto over = [&](std::size_t row) {
            const auto next = bounds(row)[1];
            auto date = dates[row] + 1;
            while (!trades(file, date)) ++date;
            return date >= next || (row < bar && dates[row + 1] >= next);
        };
        while (last > 0 && !over(last)) --last;
        if (!over(last)) return {};
    }
    auto opens = bounds(last)[0];
    while (!trades(file, opens)) ++opens;
    if (opens < file.from) return {};
    auto first = last;
    while (first > 0 && dates[first - 1] >= opens) --first;
    return {local(opens, file.opens), static_cast<double>(first + 1), static_cast<double>(last + 1)};
}

class Reader final : public source::PineStrategyHost {
public:
    // On each bar: the requests made before the run, then the same ones made during it.
    std::vector<std::array<Shown, 2 * requests>> reads;

    explicit Reader(const File& file) {
        set_syminfo_timezone("America/New_York");
        if (file.hours) set_syminfo_session(file.hours);
        for (const Stamp off : file.off) {
            if (!off) continue;
            const auto date = native_calendar::native_civil_date(off);
            add_session_holiday(static_cast<int>(date.year * 10000 + date.month * 100 + date.day));
        }
        runtime_contexts().enable_history();  // for the requests made during the run
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i / 2], input_tf_, ahead(i), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        show(static_cast<std::size_t>(id), bar, complete);
    }
    void on_source_bar(const Bar& bar) override {
        if (during_.empty()) {
            during_.reserve(requests);
            for (std::size_t i = 0; i < requests; ++i)
                during_.push_back(make_runtime_security_cursor(timeframes[i / 2], ahead(i), false, false));
        }
        const auto row = static_cast<std::uint64_t>(reads.size());
        for (std::size_t i = 0; i < requests; ++i)
            during_[i].feed({bar, row, row + 1},
                            [&](const Bar& value, bool complete) { show(requests + i, value, complete); }, [] {});
        reads.push_back(now_);
    }
    void show(std::size_t at, const Bar& bar, bool complete) {
        if (complete || ahead(at % requests)) now_[at] = {bar.timestamp, bar.open, bar.close};
    }

    std::vector<source::PineRuntimeSecurityCursor> during_;
    std::array<Shown, 2 * requests> now_{};
};

enum Way { History, Live, BesideDailyBars };
constexpr const char* way_names[]{"over history", "live", "beside the symbol's own daily bars"};

bool check(const File& file, Stamped stamped, Way way) {
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
    for (auto date = file.from; date <= file.until; ++date) {
        if ((!file.weekends && !weekday(date)) || !trades(file, date)) continue;
        dates.push_back(date);
        const double price = static_cast<double>(dates.size());
        rows.push_back({price, price, price, price, 1, stamp(file, stamped, date)});
    }
    // The live run begins inside a week, two weeks, a month and a quarter.
    const auto known = way != Live ? rows.size()
        : static_cast<std::size_t>(std::lower_bound(dates.begin(), dates.end(), on(8, 9)) - dates.begin());

    Reader reader(file);
    bool ok = way != BesideDailyBars
        || reader.set_native_security_feed("1D", rows.data(), static_cast<int>(rows.size()));
    if (way == Live) {
        ok = reader.stream_begin(rows.data(), static_cast<int>(known), "1D", "1D");
        for (auto row = known; ok && row < rows.size(); ++row) ok = reader.stream_push_bar(rows[row]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    }
    const auto name = std::string(file.name) + ", " + stamp_names[stamped] + ", " + way_names[way];
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < 2 * requests; ++i) {
        std::size_t wrong = 0, first = 0;
        for (std::size_t bar = 0; bar < rows.size(); ++bar) {
            const auto want = expected(file, dates, i % requests, bar, known);
            const auto& got = reader.reads[bar][i];
            // Beside the symbol's own bars a request can have the stamp of its first one.
            const bool same = got.open == want.open && got.close == want.close
                && (way == BesideDailyBars || got.time == want.time);
            if (!same && !wrong++) first = bar;
        }
        if (!wrong) continue;
        ok = false;
        const auto want = expected(file, dates, i % requests, first, known);
        const auto& got = reader.reads[first][i];
        std::cerr << "FAIL " << name << ", \"" << timeframes[i % requests / 2] << '"'
                  << (ahead(i % requests) ? ", lookahead" : "") << (i < requests ? "" : ", made during the run") << ": "
                  << wrong << " of " << rows.size() << " bars, first row " << first + 1 << ": expected the rows "
                  << want.open << " to " << want.close << " and the time " << want.time << ", got " << got.open
                  << " to " << got.close << " and " << got.time << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const File& file : files) {
        for (const Stamped stamped : {AtTheOpening, AtMidnight, AtMidnightUtc}) {
            if (stamped == AtMidnight && file.opens == 0) continue;  // it is the opening
            ok &= check(file, stamped, History);
            // A live run wants a bar of every day on which its market can trade.
            if (file.hours || file.weekends) ok &= check(file, stamped, Live);
        }
        // A live run takes no such stamp.
        if (file.hours) ok &= check(file, HalfAnHourLate, History);
    }
    ok &= check(no_days_named, AtTheCloseBefore, History);  // nor this one
    for (const Stamped stamped : {AtTheOpening, AtMidnight, AtMidnightUtc})
        ok &= check(files[0], stamped, BesideDailyBars);
    return ok ? 0 : 1;
}
