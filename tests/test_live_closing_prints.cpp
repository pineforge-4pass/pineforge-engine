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
// itself and the last whole bar of each request, named at once or during the run, and in the end the same trades.
//
// test_live_run_is_its_backtest holds the usual feeds. These are the others, on charts within the day and with a print
// at the day's close alone:
// - The chart's length doesn't divide the request's, as with 45 minutes on 30. The requested bar that holds the print
//   is over with the print, also among the rows with which the live run begins.
// - The hours have two parts, joined by a comma or by a U.
// - The print is the first thing that the live run gets, or the feed sends single trades. Or the run begins with a
//   single row.
// - Trading halts at noon on a holiday and goes on in the evening of the same date.
// Last, a finished run whose rows end at a close waits for no print.
//
// NOT ASKED YET: a print in front of a break inside the day, for which nothing waits. And on charts of 15 and 30
// minutes the holiday with hours of its own: there a live run gives the requested bar that such a print opens one chart
// bar late.
//
// The rows are of 15 minutes and the dates are made up. The prices jump, so that a wrong bar shows in the trades.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp monday = 1'736'121'600'000;  // 6 January 2025, 0:00 UTC, day 0
constexpr int last_day = 15, live_day = 4, holiday = 10, step = 15, noon = 720;
constexpr int written(int day) { return 20250106 + day; }  // all of them lie in January
constexpr Stamp at(int day, int minutes) { return monday + day * whole_day + minutes * minute; }

struct Part {
    int opens, closes;  // in minutes of the day, below 0 on the evening before
};
struct Market {
    const char* hours;
    std::vector<Part> parts;
};
const Market share{"0930-1600", {{570, 960}}};
const Market two_parts{"0930-1200,1300-1600", {{570, noon}, {780, 960}}};
const Market joined{"0930-1200U1300-1600", {{570, noon}, {780, 960}}};
const Market night{"1700-1600", {{-420, 960}}};

struct Play {
    const Market& market;
    const char* chart;
    std::vector<std::string> requests;
    bool prints = true;
    Stamp from = at(live_day, 630);  // the live run gets the rows from here on, one by one
    bool trades = false;             // as four trades each
    const char* halts = nullptr;     // what the run is told of the holiday: "off", or the hours of that date
};
std::vector<std::string> requests_on(const std::string& chart) {
    static const std::vector<std::string> all{"15", "30", "45", "60", "90", "120", "180", "240", "1D"};
    return {std::find(all.begin(), all.end(), chart), all.end()};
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
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        int closes = 0;
        for (const Part& part : play.market.parts) {
            closes = play.halts && day == holiday ? noon : part.closes;
            for (int time = part.opens; time < closes; time += step) trade(at(day, time), false);
        }
        if (play.prints) trade(at(day, closes), true);
    }
    return rows;
}

struct Script final : source::PineStrategyHost {
    // At each chart bar: its own, then the last whole one of each request, first those named at once.
    std::vector<std::vector<Bar>> reads;
    bool taken = true;  // the holiday

    Script(const Play& play, bool announced) : requests_(play.requests), now_(2 * play.requests.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(play.market.hours);
        if (announced) set_syminfo_metadata("closing_prints", 1);
        if (play.halts)
            taken = play.halts == std::string("off") ? add_session_holiday(written(holiday))
                                                     : add_session_correction(written(holiday), play.halts);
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

bool taken_live(Script& live, const std::vector<Bar>& rows, const Play& play) {
    auto row = rows.begin();
    while (row != rows.end() && row->timestamp < play.from) ++row;
    bool taken = live.stream_begin(rows.data(), static_cast<int>(row - rows.begin()), std::to_string(step), play.chart);
    std::uint64_t number = 0;
    for (; taken && row != rows.end(); ++row) {
        if (!play.trades) {
            taken = live.stream_push_bar(*row);
            continue;
        }
        const bool print = row->high == row->low;
        Stamp time = row->timestamp;
        for (const double price : {row->open, row->high, row->low, row->close}) {
            taken = taken && live.stream_push_tick({time, ++number, price, row->volume / 4});
            if (!print) time += minute;
        }
        taken = taken && live.stream_advance_time(row->timestamp + (print ? 0 : step * minute));
    }
    return taken && live.stream_end(false);
}

bool check(const Play& play) {
    const auto say = [&](const std::string& what) {
        std::cerr << "FAIL [" << play.market.hours << ", chart \"" << play.chart << "\", "
                  << (play.prints ? "closing prints" : "no prints") << (play.trades ? ", single trades" : "")
                  << ", live from " << when(play.from)
                  << (play.halts ? std::string(", day 10 ") + play.halts : "") << "]: " << what << '\n';
        return false;
    };
    const auto rows = rows_of(play);
    Script finished(play, play.prints), live(play, play.prints);
    if (!finished.taken || !live.taken) return say("the run doesn't take the holiday");
    finished.run(rows.data(), static_cast<int>(rows.size()), std::to_string(step), play.chart);
    if (!finished.last_error().empty()) return say("the finished run stops: " + finished.last_error());
    if (!taken_live(live, rows, play)) return say("the live run stops: " + live.last_error());

    // The rows can end inside the last chart bar. Only the finished run shows it.
    const auto all = finished.reads.size(), got = live.reads.size();
    if (got == 0 || (all != got && all != got + 1))
        return say(std::to_string(all) + " finished bars and " + std::to_string(got) + " live ones");
    for (std::size_t i = 0; i < got; ++i)
        for (std::size_t j = 0; j < finished.reads[i].size(); ++j) {
            const Bar &want = finished.reads[i][j], &is = live.reads[i][j];
            if (!alike(want, is))
                return say(name_of(play, j) + " on " + when(finished.reads[i][0].timestamp)
                           + ": the finished run has that of " + words(want) + "; the live run that of " + words(is));
        }
    const auto before = live.reads.back()[0].timestamp;
    return finished.own_trades(before) == live.own_trades(before) || say("other trades");
}

// The rows end in front of a close, and the list of all trading days tells when the market opens next. A print that is
// only announced changes nothing.
bool finished_at(const char* chart, Stamp close) {
    const Play play{two_parts, chart, requests_on(chart), false};
    auto rows = rows_of(play);
    rows.erase(std::find_if(rows.begin(), rows.end(), [&](const Bar& row) { return row.timestamp >= close; }),
               rows.end());
    SessionDates days;
    for (int day = 0; day <= last_day; ++day)
        if (day % 7 < 5) days.emplace_back(at(day, 570), at(day, 960));
    Script usual(play, false), announced(play, true);
    bool ok = true;
    for (Script* const script : {&usual, &announced}) {
        ok &= script->set_symbol_calendar(days);
        script->run(rows.data(), static_cast<int>(rows.size()), std::to_string(step), chart);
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
        // Its trading belongs to the next day.
        count({night, chart, requests_on(chart), true, at(live_day, 630), false, "off"});
    }
    count({night, "60", requests_on("60"), true, at(live_day, 630), false, "1700-1200"});
    std::cout << plays << " live runs beside their finished runs, " << unlike << " unlike\n";

    bool ok = unlike == 0;
    for (const char* const chart : {"15", "30"})
        for (const int close : {noon, 960}) ok &= finished_at(chart, at(live_day, close));
    return ok ? 0 : 1;
}
