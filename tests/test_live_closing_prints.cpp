#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// A feed can send closing prints: trades that are stamped at a close, where trading is over. A finished run has them
// among its rows. A live run is told that they come, and it shows its script the same: at every chart bar the bar
// itself and the last whole bar of each request, named at once or during the run, and in the end the same trades. The
// last chart bar of a day comes with the last row of that day, its print if it has one.
//
// test_live_run_is_its_backtest holds the usual feeds. These are the others, on charts within the day and with a print
// at the last close of each trading day alone:
// - The chart's length doesn't divide the request's, as with 45 minutes on 30. The requested bar that holds the print
//   is over with the print, also among the rows with which the live run begins.
// - In two markets the rows are of an hour and the chart's own bars, each of them whole when it comes. A day closes on
//   their grid, or a quarter of an hour behind it.
// - Without prints such a row is longer than what trades in front of a break, and by its length alone it reaches the
//   day's close. The requested day, two days or week that holds it goes on behind the break.
// - The hours have two parts, joined by a comma or by a U.
// - The feed sends a print in front of each break as well. Monday's night trades on Sunday, and the hours have it on
//   Friday's evening. The requested day is over with the print at its close.
// - The print is the first thing that the live run gets, or the feed sends single trades. Or the run begins with a
//   single row.
// - Days that are other than most: Monday's night on a Friday; the night in front of a day off, and a day off that
//   trades; a date with a night alone or with a day part alone; an early close, a late one, and an evening alone; a
//   holiday that halts at noon and goes on in the evening; hours with the day part first in the text; the list of all
//   trading days with a short one in it, or with one that goes on behind the usual close, also in the middle of a bar
//   that hours with a comma or in several entries end there.
// - On such a holiday requests of 300 minutes, which don't divide a day: each evening begins its own count.
// - Beside that list the chart's last bar holds the print, as one of 45 minutes does. A request in the chart's own
//   timeframe has this very bar, also if nothing trades right in front of the print.
// - Beside that list a chart of several days or of weeks, from rows of an hour and without prints: the list has a day
//   outside the hours, a Saturday or the evening of a day off, and the chart's bar goes on with it. So does the month
//   that such a Saturday opens, also with hours that change at a later date.
// - The rows are shorter than the chart's bars. The print opens a chart bar then, and no later row fills it.
// - One print doesn't come. A request can be late at that close then, up to the next row, and nowhere else.
// - No print ever comes. Where the chart's last bar would hold it, the requests end with that bar.
// Last, a finished run whose rows end at a close waits for no print.
//
// NOT ASKED YET:
// - A print in front of a break inside the day, for which nothing waits.
// - A print on a day that the list of all trading days opens off the usual grid. A finished run counts it from the
//   usual opening there, and the day's rows from its own.
// - The time of a fill in a chart's bar that opens ahead of its day's first trade. Live it is that trade's, and in a
//   finished run the bar's. So the evening of that list opens with a bar of each chart, and by single trades a chart of
//   days makes no request there.
//
// The rows are of 15 minutes, of 5 or of one, and the dates are made up. The prices jump, so that a wrong bar shows in
// the trades.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp monday = 1'736'121'600'000;  // 6 January 2025, 0:00 UTC, day 0
constexpr int last_day = 15, live_day = 4, noon = 720, no_day = -1, every_day = -2;
constexpr int written(int day) { return 20250106 + day; }  // all of them lie in January
constexpr Stamp at(int day, int minutes) { return monday + day * whole_day + minutes * minute; }

struct Part {
    int opens, closes;  // in minutes of the day, below 0 on the evening before, from 1440 on in the night behind
    bool last = true;   // the trading day ends with it, and there the feed sends its print
};
struct Market {
    const char* hours;
    std::vector<Part> parts;  // of each weekday
    int step = 15;            // the length of a row in minutes
};
const Market share{"0930-1600", {{570, 960}}};
const Market day_alone{"0845-1345", {{525, 825}}, 60};
const Market moving{"0915-1530#20250116/0915-1515", {{555, 915}}, 60};  // from day 10 on it closes at 15:15
const Market two_parts{"0930-1200,1300-1600", {{570, noon, false}, {780, 960}}};
const Market joined{"0930-1200U1300-1600", {{570, noon, false}, {780, 960}}};
const Market by_entries{"0930-1600:3456|0930-1600:2", {{570, 960}}};  // the same as `share`, Monday by itself
const Market night{"1700-1600", {{-420, 960}}};
const Market night_by_days{"1700-1600:23456", {{-420, 960}}};
// The evening is the next day's, and Friday's is Monday's.
const Market evening_first{"1500-0500,0845-1345", {{525, 825}, {900, 1740, false}}};
const Market evening_by_days{"1500-0500,0845-1345:23456", {{525, 825}, {900, 1740, false}}};
const Market long_evening{"1900-0745,0830-1320:23456", {{510, 800}, {1140, 1905, false}}, 5};
// The same with the day part first in the text. expectation corrected: a trading day ends with the evening behind its
// day part -> with the day part, because "a part over midnight ends on its trading date, wherever it stands in the
// text" (docs/pages/native-engine.md, "Session strings").
const Market day_first{"0845-1345,1500-0500:23456", {{525, 825}, {900, 1740, false}}};
const Market corn{"1900-0745,0830-1320", {{-300, 465, false}, {510, 800}}, 1};
// Here the night in front of each day trades on the evening before. The hours have Monday's on Friday, not on Sunday.
const Market sunday_evening{"1900-0745,0830-1320:23456", {{-300, 465, false}, {510, 800}}, 5};
const Market joined_sunday{"1900-0745U0830-1320:23456", {{-300, 465, false}, {510, 800}}, 5};

struct OddDay {
    int day;
    std::vector<Part> parts;  // these trade on it, or none
};
struct ToldDate {
    int date;           // the day on which the last part of the trading day ends
    const char* hours;  // "off", or the hours of that date alone
};
struct Odd {
    const char* what = "usual days";
    std::vector<OddDay> days = {};
    std::vector<ToldDate> told = {};
    bool listed = false;  // the run gets the list of all trading days
    int silent = no_day;  // the day whose print doesn't come
    int quiet = no_day;   // the one on which nothing trades right in front of the print
    int untold = no_day;  // the one whose close the run can't know, so its last bar waits for the next day
};
struct Play {
    const Market& market;
    const char* chart;
    std::vector<std::string> requests;
    bool prints = true;
    Stamp from = at(live_day, 630);  // the live run gets the rows from here on, one by one
    bool trades = false;             // as four trades each
    Odd odd = {};
    int until = last_day;
    bool spread = false;  // these come over the whole row, and not all at its beginning
    bool breaks = false;  // a print comes in front of each break inside the day, too, and the run is told of it
};
std::vector<std::string> requests_on(const std::string& chart) {
    static const std::vector<std::string> all{"15", "30", "45", "60", "90", "120", "180", "240", "300", "1D"};
    return {std::find(all.begin(), all.end(), chart), all.end()};
}

const std::vector<Part>& parts_on(const Play& play, int day) {
    static const std::vector<Part> none;
    for (const OddDay& odd : play.odd.days)
        if (odd.day == day) return odd.parts;
    return day % 7 > 4 ? none : play.market.parts;
}

std::vector<Bar> rows_of(const Play& play) {
    std::vector<Bar> rows;
    int k = 0;
    const auto trade = [&](Stamp time, bool print) {
        ++k;
        const double price = 1000.0 + (k * 7919LL + k / 7 * 131) % 997;
        if (print) rows.push_back({price, price, price, price, 1, time});
        else rows.push_back({price, price + 1, price - 1, price + 0.5, 4.0 * (1 + k % 7), time});
    };
    const int step = play.market.step, silent = play.odd.silent;
    for (int day = 0; day <= play.until; ++day)
        for (const Part& part : parts_on(play, day)) {
            const int until = part.closes - (part.last && day == play.odd.quiet ? step : 0);
            for (int time = part.opens; time < until; time += step) trade(at(day, time), false);
            if (play.prints && (part.last || play.breaks) && silent != day && silent != every_day)
                trade(at(day, part.closes), true);
        }
    return rows;
}

SessionDates trading_days(const Play& play) {
    SessionDates days;
    for (int day = 0; day <= play.until; ++day) {
        const auto& parts = parts_on(play, day);
        if (!parts.empty()) days.emplace_back(at(day, parts.front().opens), at(day, parts.back().closes));
    }
    return days;
}

struct Script final : source::PineStrategyHost {
    // At each chart bar: its own, then the last whole one of each request, first those named at once.
    std::vector<std::vector<Bar>> reads;
    std::vector<std::pair<Stamp, std::size_t>> at_closes;  // live, the last row of each day and the reads with it
    bool taken = true;  // what the run is told of the days

    Script(const Play& play, bool announced) : requests_(play.requests), now_(2 * play.requests.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(play.market.hours);
        if (announced) set_syminfo_metadata("closing_prints", play.breaks ? 2 : 1);
        for (const ToldDate& one : play.odd.told)
            taken &= one.hours == std::string("off") ? add_session_holiday(written(one.date))
                                                     : add_session_correction(written(one.date), one.hours);
        if (play.odd.listed) taken &= set_symbol_calendar(trading_days(play));
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests_.size(); ++i)
            register_security_eval(static_cast<int>(i), requests_[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) now_[static_cast<std::size_t>(id)] = bar;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        request_during_the_run();
        std::vector<Bar> read{bar};
        read.insert(read.end(), now_.begin(), now_.end());
        reads.push_back(std::move(read));
        long long key = std::llround(bar.volume);
        for (std::size_t i = 0; i < now_.size(); ++i)
            key += static_cast<long long>(i + 1) * std::llround(now_[i].close);
        const bool up = key % 2 == 0;
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        strategy_entry(up ? "L" : "S", up, none, none, static_cast<double>(1 + key % 5));
    }
    // Those that have ended before this time. The last bar of a finished run can close one more.
    std::vector<std::tuple<Stamp, Stamp, bool, double, double, double>> own_trades(Stamp before) const {
        std::vector<std::tuple<Stamp, Stamp, bool, double, double, double>> all;
        for (int i = 0; i < trade_count(); ++i) {
            const auto one = closed_trade(static_cast<std::size_t>(i));
            if (one.open_at_end || one.exit_time >= before) continue;
            all.emplace_back(one.entry_time, one.exit_time, one.is_long, one.entry_price, one.exit_price, one.qty);
        }
        return all;
    }

private:
    // A script that works its timeframes out asks for each of them here.
    void request_during_the_run() {
        if (made_.empty()) {
            made_.reserve(requests_.size());
            for (const auto& timeframe : requests_)
                made_.push_back(make_runtime_security_cursor(timeframe, false, false, false));
        }
        const std::uint64_t given = runtime_security_frontier();
        for (std::size_t i = 0; i < made_.size(); ++i) {
            const auto take = [&](const Bar& bar, bool whole) {
                if (whole) now_[requests_.size() + i] = bar;
            };
            const auto begin = [] {};
            for (std::uint64_t row = next_row_; row < given; ++row)
                made_[i].feed({runtime_contexts().row(row).value(), row, row + 1}, take, begin);
            made_[i].feed({{}, given, given, false}, take, begin);
        }
        next_row_ = given;
    }

    std::vector<std::string> requests_;
    std::vector<Bar> now_;
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t next_row_ = 0;
};

bool alike(const Bar& one, const Bar& other) {
    return one.timestamp == other.timestamp && one.open == other.open && one.high == other.high
        && one.low == other.low && one.close == other.close && one.volume == other.volume;
}
std::string when(Stamp time) {
    if (time == 0) return "no bar";
    const auto minutes = (time - monday) / minute + 1440, clock = minutes % 1440;
    return "day " + std::to_string(minutes / 1440 - 1) + ", " + std::to_string(clock / 60)
        + (clock % 60 < 10 ? ":0" : ":") + std::to_string(clock % 60);
}
std::string words(const Bar& bar) {
    return when(bar.timestamp) + ", close " + std::to_string(bar.close) + ", volume " + std::to_string(bar.volume);
}
std::string name_of(const Play& play, std::size_t place) {
    const auto count = play.requests.size();
    if (place == 0) return "the chart's own bar";
    return '"' + play.requests[(place - 1) % count] + (place > count ? "\", requested during the run," : "\"");
}

// When the row that opens at `row` is over: a close or a break can cut it short.
Stamp end_of(const Play& play, Stamp row) {
    Stamp ends = row + play.market.step * minute;
    for (int day = 0; day <= play.until; ++day)
        for (const Part& part : parts_on(play, day))
            if (at(day, part.opens) <= row && row < at(day, part.closes)) ends = std::min(ends, at(day, part.closes));
    return ends;
}
// Whether a trading day ends with the row that opens at `row`: with its print, or without one where none comes.
bool ends_day(const Play& play, Stamp row) {
    const Stamp ends = play.prints ? row : end_of(play, row);
    for (int day = 0; day <= play.until; ++day)
        for (const Part& part : parts_on(play, day))
            if (part.last && at(day, part.closes) == ends) return true;
    return false;
}

bool taken_live(Script& live, const std::vector<Bar>& rows, const Play& play, bool ends = true) {
    const int step = play.market.step;
    auto row = rows.begin();
    while (row != rows.end() && row->timestamp < play.from) ++row;
    bool taken = live.stream_begin(rows.data(), static_cast<int>(row - rows.begin()), std::to_string(step), play.chart);
    std::uint64_t number = 0;
    const auto note = [&] {
        const bool told = (row->timestamp - monday) / whole_day != play.odd.untold;
        if (told && ends_day(play, row->timestamp)) live.at_closes.emplace_back(row->timestamp, live.reads.size());
    };
    for (; taken && row != rows.end(); ++row) {
        if (!play.trades) {
            taken = live.stream_push_bar(*row);
            note();
            continue;
        }
        const bool print = row->high == row->low;
        Stamp time = row->timestamp;
        const Stamp over = print ? time : end_of(play, time), apart = play.spread ? (over - time) / 4 : minute;
        for (const double price : {row->open, row->high, row->low, row->close}) {
            taken = taken && live.stream_push_tick({time, ++number, price, row->volume / 4});
            if (!print) time += apart;
        }
        taken = taken && live.stream_advance_time(over);
        // More trades can come with a print, up to "a time behind the close" (docs/pages/streaming.md). Every second
        // day the run is told one.
        if (print && row->timestamp / whole_day % 2) continue;
        taken = taken && (!print || live.stream_advance_time(over + minute));
        note();
    }
    return taken && (!ends || live.stream_end(false));
}

bool check(const Play& play) {
    const auto say = [&](const std::string& what) {
        std::cerr << "FAIL [" << play.market.hours << ", " << play.odd.what << ", chart \"" << play.chart << "\", "
                  << (play.prints ? "closing prints" : "no prints") << (play.trades ? ", single trades" : "")
                  << ", live from " << when(play.from) << "]: " << what << '\n';
        return false;
    };
    const auto rows = rows_of(play);
    Script finished(play, play.prints), live(play, play.prints);
    if (!finished.taken || !live.taken) return say("the run doesn't take what it is told of the days");
    finished.run(rows.data(), static_cast<int>(rows.size()), std::to_string(play.market.step), play.chart);
    if (!finished.last_error().empty()) return say("the finished run stops: " + finished.last_error());
    if (!taken_live(live, rows, play)) return say("the live run stops: " + live.last_error());

    // The rows can end inside the last chart bar. Only the finished run shows it.
    const auto all = finished.reads.size(), got = live.reads.size();
    if (got == 0 || (all != got && all != got + 1))
        return say(std::to_string(all) + " finished bars and " + std::to_string(got) + " live ones");
    const int silent = play.odd.silent;
    const auto on_silent_day = [&](std::size_t bar) {
        return silent >= 0 && bar < all && (finished.reads[bar][0].timestamp - monday) / whole_day == silent;
    };
    for (std::size_t i = 0; i < got; ++i) {
        // The last chart bar in front of the print that doesn't come. The next row shows that it won't.
        const bool waits = on_silent_day(i) && !on_silent_day(i + 1);
        for (std::size_t j = 0; j < finished.reads[i].size(); ++j) {
            const Bar &want = finished.reads[i][j], &is = live.reads[i][j];
            if (!alike(want, is) && !(waits && is.timestamp < want.timestamp))
                return say(name_of(play, j) + " on " + when(finished.reads[i][0].timestamp)
                           + ": the finished run has that of " + words(want) + "; the live run that of " + words(is));
        }
    }
    // A bar of several days, a week or a month can go on behind the day.
    const std::string chart = play.chart;
    if (chart == "1D" || chart.find_first_of("DWM") == std::string::npos)
        for (const auto& close : live.at_closes) {
            // By single trades a bar that opens with the print lasts its own length. It isn't due yet.
            const auto newest = close.first - (play.prints && play.trades ? 1 : 0);
            const auto due = std::count_if(finished.reads.begin(), finished.reads.end(),
                                           [&](const auto& read) { return read[0].timestamp <= newest; });
            if (close.second < static_cast<std::size_t>(due))
                return say("the day whose last row is that of " + when(close.first) + " shows its last chart bar late");
        }
    const auto before = live.reads.back()[0].timestamp;
    const auto wants = finished.own_trades(before), has = live.own_trades(before);
    if (silent >= 0 || wants == has) return true;
    std::size_t same = 0;
    while (same < wants.size() && same < has.size() && wants[same] == has[same]) ++same;
    const auto entry = [&](const auto& trades) {
        return same < trades.size() ? "enters on " + when(std::get<0>(trades[same])) : std::string("has no more");
    };
    return say("other trades. Behind the first " + std::to_string(same) + " the finished run " + entry(wants)
               + "; the live run " + entry(has));
}

// The list alone lets day 10 trade, in its evening from 18:00 on. The chart's last bar there, which opens at `opens`,
// is calculated with the close at 19:00 and doesn't wait for the next day's first trade. Of rows of an hour the
// evening has one, which opens beside those that the hours count from 9:30 on.
bool over_with_its_evening(const Market& market, bool trades, const char* chart, int opens) {
    const Play play{market, chart, {}, false, at(live_day, 570), trades, {"", {{10, {{1080, 1140}}}}, {}, true}};
    auto rows = rows_of(play);
    while (rows.back().timestamp >= at(11, 0)) rows.pop_back();
    Script live(play, false);
    const bool taken = taken_live(live, rows, play, false);
    if (taken && live.reads.back()[0].timestamp == at(10, opens)) return true;
    const auto last = live.reads.empty() ? "none" : words(live.reads.back()[0]);
    std::cerr << "FAIL [an evening alone by the list, chart \"" << chart << "\" of " << market.step << " minutes"
              << (trades ? ", single trades" : "") << "]: the last chart bar at its close is " << last << ". "
              << live.last_error() << '\n';
    return false;
}

// The rows end in front of a close, and the list of all trading days tells when the market opens next. A print that is
// only announced changes nothing.
bool finished_at(const char* chart, Stamp close) {
    const Play play{two_parts, chart, requests_on(chart), false};
    auto rows = rows_of(play);
    rows.erase(std::find_if(rows.begin(), rows.end(), [&](const Bar& row) { return row.timestamp >= close; }),
               rows.end());
    Script usual(play, false), announced(play, true);
    bool ok = true;
    for (Script* const script : {&usual, &announced}) {
        ok &= script->set_symbol_calendar(trading_days(play));
        script->run(rows.data(), static_cast<int>(rows.size()), std::to_string(two_parts.step), chart);
        ok &= script->last_error().empty() && !script->reads.empty();
    }
    ok &= usual.reads.size() == announced.reads.size();
    for (std::size_t i = 0; ok && i < usual.reads.size(); ++i)
        ok = std::equal(usual.reads[i].begin(), usual.reads[i].end(), announced.reads[i].begin(), alike);
    if (!ok)
        std::cerr << "FAIL [" << two_parts.hours << ", chart \"" << chart << "\", finished at " << when(close)
                  << "]: the run waits for a print. " << usual.last_error() << announced.last_error() << '\n';
    return ok;
}

// A Monday's own hours can begin with Friday's day. Here that Friday has hours of its own, too, so two dates have its
// rows, and they needn't say which one comes next. The live run takes all of them, with requests in it. Its bars aren't
// compared: a finished run counts them otherwise there.
bool goes_on(const char* chart) {
    const Market grain{"1900-0745U0830-1320", {{-300, 465, false}, {510, 800}}, 30};
    const std::vector<Part> whole_day{{-300, 1140}};
    const Play play{grain, chart, {"240", "1D", "1W"}, false, at(live_day, 510), false,
                    {"", {{11, whole_day}, {14, whole_day}}, {{11, "0800-1800"}, {14, "0700F3-1900F3,0700-1900"}}}};
    Script live(play, false);
    if (live.taken && taken_live(live, rows_of(play), play)) return true;
    std::cerr << "FAIL [" << grain.hours << ", a Monday that begins with Friday's day, chart \"" << chart
              << "\"]: the live run stops: " << live.last_error() << '\n';
    return false;
}
}  // namespace

int main() {
    int plays = 0, unlike = 0;
    const auto count = [&](const Play& play) {
        ++plays;
        unlike += !check(play);
    };
    for (const Market* const market : {&share, &two_parts, &joined})
        for (const char* const chart : {"30", "45", "60", "90", "180"})
            for (const bool prints : {false, true}) count({*market, chart, requests_on(chart), prints});
    for (const char* const chart : {"15", "30", "60"}) {
        for (const bool trades : {false, true})
            count({two_parts, chart, requests_on(chart), true, at(live_day, 960), trades});
        count({two_parts, chart, requests_on(chart), true, at(0, 585)});
    }

    // Day 7 is a Monday. The live run begins on Friday, day 4, inside the day part.
    const auto odd = [&](const Market& market, const std::vector<const char*>& charts, const Odd& days,
                         bool trades = false) {
        for (const char* const chart : charts)
            count({market, chart, requests_on(chart), true, at(live_day, 630), trades, days});
    };
    const Odd weekend{"over the weekend"};
    // Monday's night trades on Friday's evening. The day goes on behind it, and no print comes on Saturday.
    odd(evening_first, {"15", "60"}, weekend);
    odd(evening_by_days, {"15", "60"}, weekend);
    odd(evening_by_days, {"15"}, weekend, true);
    odd(long_evening, {"15"}, weekend);
    for (const Market* const market : {&sunday_evening, &joined_sunday})
        for (const char* const chart : {"30", "60", "240"})
            count({*market, chart, {"1D"}, true, at(live_day, 510), false, weekend, last_day, false, true});
    // Here Friday's day has its print, and Monday's opens on Sunday.
    odd(night_by_days, {"15", "30", "60"}, weekend);
    // What trades on the evening before a day off, or on that day, counts for the day behind it. So no day ends there.
    odd(evening_by_days, {"15", "60"}, {"the night before a day off trades", {{9, {}}}, {{9, "off"}}});
    odd(evening_by_days, {"15", "60"},
        {"the night on a day off trades", {{8, {{525, 825}}}, {9, {{900, 1740, false}}}}, {{9, "off"}}});
    odd(night, {"15", "30"}, {"a day off trades up to its close", {{10, {{-420, 960, false}}}}, {{10, "off"}}});
    // A date has one part of the usual two.
    odd(evening_by_days, {"15", "60"},
        {"a night alone", {{8, {{525, 825}, {900, 1740}}}, {9, {{900, 1740, false}}}}, {{9, "1500-0500"}}});
    odd(evening_by_days, {"15", "60"}, {"a day part alone", {{8, {{525, 825}}}}, {{9, "0845-1345"}}});
    odd(two_parts, {"15", "30", "60"}, {"an early close", {{10, {{570, noon}}}}, {{10, "0930-1200"}}});
    const std::vector<OddDay> late{{10, {{570, 1140}}}}, evening_alone{{10, {{1080, 1140}}}};
    odd(share, {"15", "30", "60"}, {"a late close", late, {{10, "0930-1900"}}});
    odd(share, {"15", "30", "60"}, {"an evening alone", evening_alone, {{10, "1800-1900"}}});
    // Or only the list of all trading days has it. The hours trade nothing there, and the chart's bars go on.
    const Odd listed_late{"a list of all trading days with a late close", late, {}, true};
    const Odd listed_evening{"a list of all trading days with an evening alone", {{10, {{1050, 1140}}}}, {}, true};
    const Odd listed_later{"a list with a day that opens and closes an hour later", {{10, {{630, 1020}}}}, {}, true};
    for (const bool trades : {false, true})
        for (const char* const chart : {"15", "30", "60", "240", "1D"}) {
            for (const bool prints : {false, true})
                count({share, chart, requests_on(chart), prints, at(live_day, 570), trades, listed_late});
            auto requests = requests_on(chart);
            if (trades && chart == std::string("1D")) requests.clear();  // see NOT ASKED YET
            for (const Odd& days : {listed_evening, listed_later})
                count({share, chart, requests, false, at(live_day, 570), trades, days});
        }
    // Hours with a comma or in several entries end the chart's last bar at their close, and it goes on all the same. So
    // does a row of single trades, as that of an hour from 15:30 on.
    const Odd late_afternoon{"such a late close behind a break", {{10, {{570, noon, false}, {780, 1140}}}}, {}, true};
    const Market hourly_entries{by_entries.hours, by_entries.parts, 60};
    for (const bool trades : {false, true}) {
        for (const char* const chart : {"30", "45", "60", "240", "1D"}) {
            count({two_parts, chart, requests_on(chart), false, at(live_day, 570), trades, late_afternoon});
            count({by_entries, chart, requests_on(chart), false, at(live_day, 570), trades, listed_late});
        }
        for (const char* const chart : {"60", "240", "1D"})
            count({hourly_entries, chart, {"240", "1D"}, false, at(live_day, 570), trades, listed_late,
                   last_day, true});
    }
    // The holiday's trading belongs to the next day. Where the run knows no close at noon, a row there is like any
    // other.
    odd(night, {"15", "30", "60"}, {"a holiday that is off halts at noon", {{10, {{-420, noon}}}}, {{10, "off"}}, false,
                                    no_day, no_day, 10});
    odd(night, {"15", "30"}, {"the next date names what a holiday trades", {{10, {{-420, noon, false}}}},
                              {{10, "off"}, {11, "1700F2-1200F1,1700-1600"}}});
    for (const bool trades : {false, true})
        odd(night, {"30", "60"}, {"the same holiday, and nobody says that it is off", {{10, {{-420, noon, false}}}},
                                  {{11, "1700F2-1200F1,1700-1600"}}}, trades);
    odd(night, {"15", "30", "60"}, {"a holiday ends at noon", {{10, {{-420, noon}}}}, {{10, "1700-1200"}}});
    // The hours leave a Saturday out, day 12. The list has it, and says when it closes: early, late, or in the evening
    // alone, which opens on the grid of the usual hours or inside an hour of it. Where such an evening ends with a
    // print, no bar within the day is requested, and by single trades it opens with a bar of the chart (see NOT ASKED
    // YET).
    for (const bool prints : {false, true})
        for (const bool trades : {false, true})
            for (const char* const chart : {"15", "60", "240", "1D", "1W"})
                for (const Part& hours : {Part{570, 765}, Part{570, 1020}, Part{1050, 1140}, Part{1080, 1140}}) {
                    if (trades && hours.opens == 1080 && (chart == std::string("60") || chart == std::string("240")))
                        continue;
                    auto requests = requests_on(chart);
                    if (requests.empty() || (prints && hours.opens > 960)) requests = {"1D"};
                    if (trades && chart == std::string("1D")) requests.clear();  // see NOT ASKED YET
                    requests.push_back("1W");
                    count({share, chart, requests, prints, at(live_day, 570), trades,
                           {"that list with a Saturday, day 12", {{12, {hours}}}, {}, true}});
                }
    // With the day part first in the text a date is that of the day part, too. expectation corrected: Wednesday, day 9,
    // is told as day 10 -> as day 9, because its night is the one in front of it (see day_first).
    odd(day_first, {"15", "60"}, weekend);
    odd(day_first, {"15"}, {"the night before a day off trades", {{9, {}}}, {{9, "off"}}});
    // Here Wednesday has hours of its own, without the night. It has its print at 13:45, and the last bar of these
    // charts holds it.
    odd(day_first, {"45", "240"}, {"a day part alone", {{8, {{525, 825}}}}, {{9, "0845-1345"}}});
    const std::vector<OddDay> short_day{{10, {{570, 780}}}};
    const Odd listed{"a list of all trading days with a short one", short_day, {}, true};
    for (const char* const chart : {"15", "30"})
        count({share, chart, {"30", "45", "90", "1D"}, true, at(live_day, 630), false, listed});
    // Here each row is a chart bar itself. The first market has closed a quarter of an hour later up to day 9. The last
    // bar of these days is a short one then, and the print behind it a bar by itself, though off the grid of the hours.
    const std::vector<std::string> hours{"60", "90", "120", "1D"};
    std::vector<OddDay> later;
    for (const int day : {0, 1, 2, 3, 4, 7, 8, 9}) later.push_back({day, {{555, 930}}});
    for (const bool by_list : {false, true}) {
        for (const bool trades : {false, true})
            count({moving, "60", hours, true, at(10, 555), trades, {"a close that moves", later, {}, by_list}});
        count({day_alone, "60", hours, true, at(live_day, 630), false, {"rows of an hour", {}, {}, by_list}});
    }
    // Here it is longer than the morning. On day 10 the afternoon is short, by hours of its own or by the list. The
    // night is a part in front of a break, too.
    const Market eight_hours{two_parts.hours, two_parts.parts, 480}, five_hours{two_parts.hours, two_parts.parts, 300};
    const Market by_night{evening_by_days.hours, evening_by_days.parts, 480};
    const std::vector<OddDay> afternoon{{10, {{570, noon, false}, {780, 870}}}};
    const std::vector<std::string> longer{"1D", "2D", "1W"};
    for (const bool trades : {false, true}) {
        count({eight_hours, "480", longer, false, at(live_day, 570), trades});
        count({by_night, "480", longer, false, at(live_day, 525), trades});
        for (const Odd& days : {Odd{"a short afternoon", afternoon, {{10, "0930-1200,1300-1430"}}},
                                Odd{"a list of all trading days with a short afternoon", afternoon, {}, true}})
            count({five_hours, "300", longer, false, at(live_day, 570), trades, days});
    }
    // Each of these days is the last one in a bar of the chart. Day 10 is a Thursday.
    const Market hourly{"0930-1600", {{570, 960}}, 60};
    const Odd thursday{"that list, and Thursday's evening alone", {{10, {{1080, 1140}}}}, {}, true};
    const Odd friday{"that list, and Friday's evening alone", {{11, {{1080, 1140}}}}, {}, true};
    const Odd saturday{"that list, a Saturday, and no Monday behind it", {{12, {{570, 960}}}, {14, {}}}, {}, true};
    for (const bool trades : {false, true}) {
        for (const char* const chart : {"2D", "3D"})
            count({hourly, chart, {}, false, at(live_day, 570), trades, thursday});
        // The requested week is over with that evening, too, though trades make a row there that opens ahead of it.
        count({hourly, "1W", {"1W"}, false, at(live_day, 570), trades, friday});
        count({hourly, "2D", {}, false, at(live_day, 570), trades, saturday});
    }
    // Day 26 is a Saturday, 1 February. The month that it opens isn't over with it, nor is the week with the Friday.
    const Market by_date{"0930-1600#20260803/0930-1545#20261207/0930-1600", {{570, 960}}, 60};
    const Odd first{"that list, and a Saturday that opens a month", {{26, {{570, 960}}}}, {}, true};
    for (const char* const chart : {"60", "2D", "1W"})
        count({by_date, chart, {"1W", "1M"}, false, at(23, 570), false, first, 30});
    // The live run begins inside that Saturday. A request in the chart's own length has the chart's bar there, too.
    for (const bool trades : {false, true})
        for (const char* const chart : {"1D", "1M"})
            count({by_date, chart, {chart}, false, at(26, 750), trades, first, 30});
    // The last bar of these charts holds the print. By trades a run has to begin where a chart bar opens.
    const std::vector<const char*> wide{"45", "60", "240"};
    odd(share, wide, listed);
    odd(share, wide, {"that list, and nothing trades right in front of day 2's print", short_day, {}, true, no_day, 2});
    odd(share, wide, {"that list, and no print ever comes", short_day, {}, true, every_day});
    count({share, "45", requests_on("45"), true, at(live_day, 660), true, listed});
    count({share, "45", {"45"}, true, at(live_day, 660), true,
           {"that list, and nothing trades right in front of day 8's print", short_day, {}, true, no_day, 8}});
    odd(share, {"15", "30"}, {"no print on day 8", {}, {}, false, 8});
    // Thursday, day 10, closes at 12:05, inside a requested bar of 15 minutes.
    const std::vector<OddDay> short_thursday{{10, {{-300, 465, false}, {510, 725}}}};
    for (const Odd& days : {weekend, Odd{"a short Thursday", short_thursday, {{10, "1900-0745,0830-1205"}}},
                            Odd{"a list of all trading days with a short Thursday", short_thursday, {}, true}})
        count({corn, "5", {"15", "30", "60", "1D"}, true, at(live_day, 630), false, days});
    std::cout << plays << " live runs beside their finished runs, " << unlike << " unlike\n";

    bool ok = unlike == 0;
    ok &= goes_on("1D") & goes_on("1W");
    for (const char* const chart : {"15", "30"})
        for (const int close : {noon, 960}) ok &= finished_at(chart, at(live_day, close));
    ok &= over_with_its_evening(share, true, "60", 1110) & over_with_its_evening(share, true, "240", 1050)
        & over_with_its_evening(share, true, "1D", 570);
    for (const bool trades : {false, true})
        ok &= over_with_its_evening(hourly, trades, "240", 1050) & over_with_its_evening(hourly, trades, "1D", 570);
    return ok ? 0 : 1;
}
