#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Hours can go on for a moment behind their close: 0845-1345E0845-1346. time_close of the
// day's last bar shows the end of that moment, 13:46. It does so on a date with hours of its
// own, too, when these have the extra minute. Recorded on TradingView: 74 minutes from there to
// an evening that opens at 15:00, on ordinary days and on the day behind a holiday, for bars of
// 15, 60, 240 and 1440 minutes. An early close without that minute ends the bar. The dates and
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// July 2031 in UTC. The 18th is a Friday.
constexpr Stamp at(int day, int hhmm) {
    return (native_calendar::native_civil_days(2031, 7, day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Span {
    int day, from, to;
};

struct Row {
    const char* name;
    const char* hours;
    const char* own;  // of the 18th; empty where no list names it
    int off;          // a day off in front of it, or 0
    int width;        // of the chart's bars, in minutes
    const char* longer;  // a request whose last bar of the 18th ends with the chart's
    std::vector<Span> traded;
    int opens, ends;  // the chart's last bar of the 18th
};

constexpr char by_day[] = "0845-1345E0845-1346";
constexpr char with_night[] = "1500-0500,0845-1345E0845-1346";
const std::vector<Span> whole{{16, 845, 1345}, {17, 845, 1345}, {18, 845, 1345}, {21, 845, 1345}};
const std::vector<Span> early{{16, 845, 1345}, {17, 845, 1345}, {18, 845, 1200}, {21, 845, 1345}};
// The 17th is off, so the evening of the 16th belongs to the 18th.
const std::vector<Span> nights{{14, 1500, 2400}, {15, 0, 500}, {15, 845, 1345}, {15, 1500, 2400},
                               {16, 0, 500}, {16, 845, 1345}, {16, 1500, 2400}, {17, 0, 500},
                               {18, 845, 1345}, {18, 1500, 1600}};

const std::vector<Row> rows{
    {"no list names the date", by_day, "", 0, 15, "60", whole, 1330, 1346},
    {"the usual hours, written for the date", by_day, by_day, 0, 15, "60", whole, 1330, 1346},
    {"the same on hourly bars", by_day, by_day, 0, 60, "240", whole, 1245, 1346},
    {"an early close with a minute of its own", by_day, "0845-1200E0845-1201", 0, 15, "60", early, 1145, 1201},
    {"an early close", by_day, "0845-1200", 0, 15, "60", early, 1145, 1200},
    {"behind a day off, with a night", with_night, "1500F2-0500F,0845-1345E0845-1346", 17, 15, "60",
     nights, 1330, 1346},
    {"a day in minutes", by_day, "", 0, 15, "1440", whole, 1330, 1346},
    {"a day in minutes with an early close", by_day, "0845-1200", 0, 15, "1440", early, 1145, 1200},
};

class Reader final : public source::PineStrategyHost {
public:
    Stamp shown = 0, back = 0, requested = 0;

    explicit Reader(const Row& row) : row_(row) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, row_.longer, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete && bar.timestamp >= at(18, 0) && bar.timestamp < at(18, 1400)) requested = time_close();
    }
    void on_source_bar(const Bar& bar) override {
        const auto last = at(18, row_.opens);
        if (bar.timestamp == last) shown = time_close();
        if (before_ == last) back = pine_time_offset(bar.timestamp, 1, "", "", "", 0, true);
        before_ = bar.timestamp;
    }

    const Row& row_;
    Stamp before_ = 0;
};

bool check(const Row& row, bool live) {
    std::vector<Bar> bars;
    for (const auto& span : row.traded)
        for (auto time = at(span.day, span.from); time < at(span.day, span.to); time += row.width * minute) {
            const double price = 100 + static_cast<double>(bars.size() % 7);
            bars.push_back({price, price, price, price, 1, time});
        }
    const auto timeframe = std::to_string(row.width);
    Reader host(row);
    bool ok = (!*row.own || host.add_session_correction(20310718, row.own))
        && (!row.off || host.add_session_holiday(20310700 + row.off));
    if (live) {
        std::size_t next = 0;
        while (bars[next].timestamp < at(18, row.opens)) ++next;
        ok = ok && host.stream_begin(bars.data(), static_cast<int>(next), timeframe, timeframe);
        for (; ok && next < bars.size(); ++next) ok = host.stream_push_bar(bars[next]);
        ok = ok && host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), timeframe, timeframe);
        ok = ok && !host.last_run_status();
    }
    const auto* way = live ? "live" : "all bars at once";
    if (!ok || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED " << row.name << " [" << way << "]: expected a run without an error, got '"
                  << host.last_error() << "'\n";
        return false;
    }
    const auto want = at(18, row.ends);
    const auto same = [&](const char* word, Stamp got) {
        if (got == want) return true;
        std::cerr << "FAIL " << row.name << " [" << way << "] " << word << ": expected " << want << ", got "
                  << got << '\n';
        return false;
    };
    ok = same("time_close", host.shown);
    ok &= same("time_close one bar back", host.back);
    ok &= same("time_close in the request", host.requested);
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        ok &= check(row, false);
        if (!row.off) ok &= check(row, true);
    }
    return ok ? 0 : 1;
}
