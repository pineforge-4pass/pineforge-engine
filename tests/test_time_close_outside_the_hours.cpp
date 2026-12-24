#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

// A chart can have early and late bars although the run was given the regular hours alone, and it
// can have a bar inside a break. time_close is the end of such a bar, too. It lasts as long as its
// timeframe says, but not beyond the next opening of the hours (docs/pages/mtf.md): with 0930-1600
// a bar of an hour from 9:00 ends at 9:30. time_close(<the chart's timeframe>), the step back from
// the next bar and a request of the chart's timeframe say the same, over history and live.
//
// Recorded on TradingView, on the chart of a share with early and late hours: on 68 days bars of 15
// minutes before the open and behind the close end 15 minutes behind their opening. The hour from
// 9:00 ends at 10:00 there, because the hours of that chart begin at 4:00. A run that is given these
// hours says 10:00, too. That chart has no break. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// In minutes from midnight UTC of a day. The first one is Tuesday, 15 July 2031.
constexpr Stamp at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2031, 7, 15) + day) * 1440 + minutes) * minute;
}
constexpr int days = 3;

// A chart bar, from its opening to its end.
struct Span {
    int opens, ends;
};

struct Row {
    const char* name;
    const char* hours;
    int input, chart;  // the timeframes of the rows and of the chart, in minutes
    std::vector<Span> day;
    int live_from = 0;  // the bar of the last day with which a live run begins, if there is one
};

// Bars of one width from 8:00 to 17:00, around the hours from 9:30 to 16:00.
std::vector<Span> around(int width) {
    std::vector<Span> spans;
    for (int opens = 480; opens < 1020; opens += width) spans.push_back({opens, opens + width});
    return spans;
}

const std::vector<Row> rows{
    {"bars of an hour around the hours", "0930-1600", 60, 60,
     {{480, 540}, {540, 570}, {570, 630}, {630, 690}, {690, 750}, {750, 810}, {810, 870}, {870, 930}, {930, 960},
      {960, 1020}, {1140, 1200}}},
    {"bars of an hour with the early hours given", "0400-2000", 60, 60, around(60)},
    {"half hours around the hours", "0930-1600:23456", 30, 30, around(30), 930},
    {"half hours made of quarters", "0930-1600", 15, 30, around(30)},
    // The one from 11:45 on lies in the break from 11:30 to 12:30. time_close(timeframe.period) has its
    // end again, 12:00, as in 1.16.0.
    {"a quarter in a break", "0900-1130,1230-1500", 15, 15, {{675, 690}, {705, 720}, {750, 765}, {885, 900}}},
};

constexpr const char* words[]{"time_close", "time_close(timeframe.period)", "time_close one bar back",
                              "time_close in a request of the chart's timeframe"};

class Reader final : public source::PineStrategyHost {
public:
    std::map<std::pair<std::size_t, Stamp>, Stamp> reads;  // by the word and the opening of the bar

    explicit Reader(const Row& row) : chart_(std::to_string(row.chart)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, chart_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) reads[{3, bar.timestamp}] = time_close();
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        reads[{0, time}] = time_close();
        reads[{1, time}] = pine_time_close(time, chart_, "", "", session_timeframe(), syminfo_.timezone,
                                           syminfo_.session);
        if (before_) reads[{2, before_}] = pine_time_offset(time, 1, "", "", "", 0, true);
        before_ = time;
    }

    const std::string chart_;
    Stamp before_ = 0;
};

std::string text(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto minutes = (ms - at(0, 0)) / minute;
    return "minute " + std::to_string(minutes % 1440) + " of day " + std::to_string(minutes / 1440);
}

bool check(const Row& row, bool live) {
    std::vector<Bar> bars;
    std::size_t known = 0;
    for (int day = 0; day < days; ++day)
        for (const Span& span : row.day) {
            if (day + 1 == days && span.opens == row.live_from) known = bars.size();
            for (int time = span.opens; time < span.ends; time += row.input) {
                const double price = 100 + static_cast<double>(bars.size() % 7);
                bars.push_back({price, price, price, price, 1, at(day, time)});
            }
        }

    Reader host(row);
    const auto input = std::to_string(row.input), chart = std::to_string(row.chart);
    bool ok = true;
    if (live) {
        ok = host.stream_begin(bars.data(), static_cast<int>(known), input, chart);
        for (auto i = known; ok && i < bars.size(); ++i) ok = host.stream_push_bar(bars[i]);
        ok = ok && host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), input, chart);
        ok = !host.last_run_status();
    }
    const auto name = std::string(row.name) + (live ? ", live" : "");
    if (!ok || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run without an error, got '" << host.last_error()
                  << "'\n";
        return false;
    }
    for (std::size_t word = 0; word < std::size(words); ++word)
        for (int day = 0; day < days; ++day)
            for (const Span& span : row.day) {
                const auto want = at(day, span.ends);
                const auto read = host.reads.find({word, at(day, span.opens)});
                // Nothing steps back to the very last bar, and nothing shows that it is over.
                const bool last = day + 1 == days && span.opens == row.day.back().opens;
                if (read == host.reads.end() ? last : read->second == want) continue;
                std::cerr << "FAIL " << name << ", " << words[word] << " of the bar from " << text(at(day, span.opens))
                          << ": expected " << text(want) << ", got "
                          << (read == host.reads.end() ? "nothing" : text(read->second)) << '\n';
                ok = false;
            }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows) {
        ok &= check(row, false);
        // It begins inside the hours. The late bars come one by one.
        if (row.live_from) ok &= check(row, true);
    }
    return ok ? 0 : 1;
}
