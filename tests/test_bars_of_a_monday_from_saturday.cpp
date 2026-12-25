#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A market trades on Saturday and on Sunday from 10:00 to 18:00 for its Monday, and on Monday itself from 07:00 to
// 21:51. Commas part the three pieces, and "a comma begins a new count" (docs/pages/mtf.md). So on Monday bars of four
// hours open at 07:00, 11:00, 15:00 and 19:00. Neither the weekend's opening at 10:00 nor its close at 18:00 cuts one
// of them, and the last one ends at 21:51. That goes for the bars of a chart and for those of a request, whether the
// run makes them from its rows or reads the exchange's own file, whose bars are cut at the same times. "With lookahead
// off, a chart bar sees the last period that has ended by the chart bar's end" (the same page), in a live run as in a
// finished one, also in its history and where the request is no multiple of the chart. So time_close() tells the end of
// each chart bar by the same count.
//
// In a second market the weekend opens at 08:00, an hour behind Monday's own opening. Counted from there, Monday's bars
// of 45, 90, 120, 180 and 240 minutes would all have other edges. The hours, the dates and the prices are made up: the
// k-th row of five minutes trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int step = 5;  // the minutes of a row

struct Hours {
    const char* text;
    int weekend;  // when Saturday and Sunday open, in minutes
};
constexpr Hours three_hours_later{"0700-2151:3456|1000F2-1800F2,1000F1-1800F1,0700-2151:2", 600};
constexpr Hours an_hour_later{"0700-2151:3456|0800F2-1800F2,0800F1-1800F1,0700-2151:2", 480};

// A date is a day of January 2029, whose first one is a Monday. The place is four hours ahead of UTC, all year.
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);
constexpr Stamp at(int date, int minute) { return ((before_january + date) * 1440 + minute - 240) * 60'000; }
constexpr int weekday(int date) { return (date + 6) % 7; }  // 0 is a Monday
constexpr int first_live = 10, last = 23;                   // a Wednesday and a Tuesday

std::string when(Stamp time) {
    constexpr const char* names[]{"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
    const auto minutes = static_cast<int>((time - at(0, 0)) / 60'000);
    const int date = minutes / 1440;
    return std::string(names[weekday(date)]) + ' ' + std::to_string(date) + ' '
        + std::to_string(100 + minutes / 60 % 24).substr(1) + ':' + std::to_string(100 + minutes % 60).substr(1);
}

struct Data {
    const char* hours;
    std::vector<Bar> rows;
    std::vector<std::size_t> pieces;  // the first row of each piece, and the end
    std::vector<Stamp> closes;        // when each piece is over
    std::size_t known = 0;            // the rows ahead of the live ones

    explicit Data(const Hours& market) : hours(market.text) {
        for (int date = 8; date <= last; ++date) {
            if (weekday(date) > 4) continue;
            if (date == first_live) known = rows.size();
            if (weekday(date) == 0)
                for (const int ahead : {2, 1}) trade(date - ahead, market.weekend, 1080);
            trade(date, 420, 1311);
        }
        pieces.push_back(rows.size());
    }
    void trade(int date, int from, int until) {
        pieces.push_back(rows.size());
        closes.push_back(at(date, until));
        for (int minute = from; minute < until; minute += step) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at(date, minute)});
        }
    }
    // The bars of so many minutes. Each piece begins a new count, and its end cuts the last bar.
    std::vector<Bar> bars(int minutes, std::vector<Stamp>* ends = nullptr) const {
        std::vector<Bar> found;
        const auto many = static_cast<std::size_t>(minutes / step);
        for (std::size_t piece = 0; piece + 1 < pieces.size(); ++piece)
            for (auto row = pieces[piece]; row < pieces[piece + 1]; row += many) {
                const double low = rows[row].open, high = rows[std::min(row + many, pieces[piece + 1]) - 1].close;
                found.push_back({low, high, low, high, high - low + 1, rows[row].timestamp});
                if (ends) ends->push_back(std::min(rows[row].timestamp + minutes * Stamp{60'000}, closes[piece]));
            }
        return found;
    }
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::vector<double>> reads;  // of each chart bar its own close, then the one that each request shows
    std::vector<Stamp> ends;                 // time_close() on each chart bar

    Script(const char* hours, std::vector<int> asked) : asked_(std::move(asked)), shown_(asked_.size() + 1) {
        set_syminfo_type("futures");
        set_syminfo_timezone("Asia/Dubai");
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked_.size(); ++i)
            register_security_eval(static_cast<int>(i), std::to_string(asked_[i]), input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown_[static_cast<std::size_t>(id) + 1] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        shown_[0] = bar.close;
        reads.push_back(shown_);
        ends.push_back(time_close());
    }

    std::vector<int> asked_;
    std::vector<double> shown_;
};

enum Way { finished, beside_files, live };
constexpr const char* ways[]{"a finished run", "a finished run beside the exchange's own bars", "a live run"};

// What stops the run, if anything does.
std::string error_of(Script& script, const Data& data, int chart, Way way) {
    const std::string input = std::to_string(step), own = std::to_string(chart);
    if (way != live) {
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), input, own);
        return script.last_error();
    }
    std::vector<pf_bar_t> rows;
    for (const Bar& row : data.rows)
        rows.push_back({row.open, row.high, row.low, row.close, row.volume, row.timestamp});
    const auto handle = static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(&script));
    const auto known = static_cast<int>(data.known);
    bool goes = strategy_stream_begin(handle, rows.data(), known, input.c_str(), own.c_str()) == 0;
    for (auto row = data.known; goes && row < rows.size(); ++row)
        goes = strategy_stream_push_bar(handle, &rows[row]) == 0;
    if (goes && strategy_stream_end(handle, 0) == 0) return {};
    return std::string("stopped: ") + strategy_get_last_error(handle);
}

bool check(const Data& data, int chart, const std::vector<int>& asked, Way way) {
    const auto name = "a chart of " + std::to_string(chart) + ", " + ways[way] + " on " + data.hours;
    Script script(data.hours, asked);
    std::vector<std::vector<Bar>> requested;
    for (const int minutes : asked) requested.push_back(data.bars(minutes));
    bool taken = true;
    for (std::size_t i = 0; way == beside_files && i < asked.size(); ++i)
        if (asked[i] > chart)
            taken = script.set_native_security_feed(std::to_string(asked[i]), requested[i].data(),
                                                    static_cast<int>(requested[i].size())) && taken;
    std::vector<Stamp> ends;
    const auto bars = data.bars(chart, &ends);
    const auto error = taken ? error_of(script, data, chart, way) : "a file isn't taken";
    // A live run can end ahead of its last chart bar.
    const std::size_t least = bars.size() - (way == live ? 1 : 0);
    if (!error.empty() || script.reads.size() < least || script.reads.size() > bars.size()) {
        std::cerr << "FAIL " << name << ": expected " << bars.size() << " chart bars without an error, got "
                  << script.reads.size() << " and '" << error << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i <= asked.size(); ++i) {
        std::string words;
        std::size_t wrong = 0, to_come = 0, ended = 0;
        double want = 0;
        for (std::size_t bar = 0; bar < script.reads.size(); ++bar) {
            const double now = bars[bar].close, got = script.reads[bar][i];
            if (i == 0) want = now;
            else
                while (ended < requested[i - 1].size() && requested[i - 1][ended].close <= now)
                    want = requested[i - 1][ended++].close;
            if (got == want) continue;
            to_come += got > now;
            if (++wrong <= 4)
                words += "\n    " + when(bars[bar].timestamp) + ": expected the close of row "
                    + std::to_string(static_cast<int>(want)) + ", got that of row "
                    + std::to_string(static_cast<int>(got));
        }
        if (!wrong) continue;
        std::cerr << "FAIL " << name << ", " << (i ? "the request for " + std::to_string(asked[i - 1]) : "its own bars")
                  << ": " << wrong << " of " << bars.size() << " chart bars, " << to_come
                  << " with a price that is still to come" << words << '\n';
        ok = false;
    }
    std::string words;
    std::size_t wrong = 0;
    for (std::size_t bar = 0; bar < script.ends.size(); ++bar) {
        if (script.ends[bar] == ends[bar]) continue;
        if (++wrong <= 4)
            words += "\n    " + when(bars[bar].timestamp) + ": expected " + when(ends[bar]) + ", got "
                + (script.ends[bar] < at(1, 0) ? std::to_string(script.ends[bar]) : when(script.ends[bar]));
    }
    if (!wrong) return ok;
    std::cerr << "FAIL " << name << ", time_close(): " << wrong << " of " << bars.size() << " chart bars" << words
              << '\n';
    return false;
}
}  // namespace

int main() {
    const Data data(three_hours_later), other(an_hour_later);
    bool ok = true;
    for (const Way way : {finished, beside_files, live}) {
        ok = check(data, 15, {15, 45, 90, 120, 180, 240}, way) && ok;
        ok = check(data, 45, {45, 90, 180}, way) && ok;
        // Requests that are no multiple of the chart, too.
        ok = check(other, 45, {45, 60, 90, 120, 180, 240}, way) && ok;
        ok = check(other, 90, {90, 120, 180, 240}, way) && ok;
        ok = check(other, 120, {120, 180, 240}, way) && ok;
        ok = check(other, 180, {180, 240}, way) && ok;
        ok = check(other, 240, {240}, way) && ok;
    }
    return ok ? 0 : 1;
}
