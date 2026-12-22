#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// time() of a timeframe in minutes is the opening of the bar that time_close() ends. On a
// day that the run lists, with hours of its own or as one of the trading days, the bars
// count from that day's own opening. The days beside it keep the usual count. 1440
// minutes are one bar a day. The dates, hours and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// In January 2030, in UTC. The 8th is a Tuesday.
constexpr Stamp at(int day, int hhmm) {
    return (native_calendar::native_civil_days(2030, 1, day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Span {
    Stamp open, close;
};
bool operator==(const Span& a, const Span& b) { return a.open == b.open && a.close == b.close; }
using Spans = std::vector<Span>;

// Monday, Tuesday with hours of its own, and Wednesday.
struct Row {
    const char* name;
    const char* hours;
    const char* tuesday;  // its own hours
    const char* timeframe;
    Spans trading;        // without the breaks
    Spans days;
    Spans bars;           // of the timeframe
};

const Spans day_alone{{at(6, 1900), at(7, 1320)}, {at(8, 830), at(8, 1320)}, {at(8, 1900), at(9, 1320)}};
const Spans late{{at(7, 930), at(7, 1600)}, {at(8, 1100), at(8, 1600)}, {at(9, 930), at(9, 1600)}};
const Spans early{{at(7, 930), at(7, 1600)}, {at(8, 800), at(8, 1600)}, {at(9, 930), at(9, 1600)}};

const std::vector<Row> rows{
    {"the night before Tuesday is off", "1900-0745U0830-1320", "0830-1320", "1440",
     {{at(6, 1900), at(7, 745)}, {at(7, 830), at(7, 1320)}, {at(8, 830), at(8, 1320)},
      {at(8, 1900), at(9, 745)}, {at(9, 830), at(9, 1320)}},
     day_alone, day_alone},
    // 11:00 + 4:00 = 15:00, on the usual days 9:30 + 4:00 = 13:30.
    {"Tuesday opens late", "0930-1600", "1100-1600", "240", late, late,
     {{at(7, 930), at(7, 1330)}, {at(7, 1330), at(7, 1600)},
      {at(8, 1100), at(8, 1500)}, {at(8, 1500), at(8, 1600)},
      {at(9, 930), at(9, 1330)}, {at(9, 1330), at(9, 1600)}}},
    {"Tuesday opens early", "0930-1600", "0800-1600", "240", early, early,
     {{at(7, 930), at(7, 1330)}, {at(7, 1330), at(7, 1600)},
      {at(8, 800), at(8, 1200)}, {at(8, 1200), at(8, 1600)},
      {at(9, 930), at(9, 1330)}, {at(9, 1330), at(9, 1600)}}},
};

struct Reading {
    Stamp at;
    Span now, next;  // the bar that holds it, and the one behind that
};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Reading> readings;

    explicit Reader(const Row& row) : timeframe_(row.timeframe) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        readings.push_back({time,
                            {pine_time(time, timeframe_, "", "", session_timeframe(), zone, hours),
                             pine_time_close(time, timeframe_, "", "", session_timeframe(), zone, hours)},
                            {pine_time_offset(time, 0, timeframe_, "", "", -1, false),
                             pine_time_offset(time, 0, timeframe_, "", "", -1, true)}});
    }

    const std::string timeframe_;
};

// On a chart of half hours, or of the timeframe itself.
bool check(const Row& row, bool all_days, const std::string& chart) {
    std::vector<Bar> bars;
    const auto add = [&bars](Stamp time) {
        const double price = 100 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, time});
    };
    if (chart == row.timeframe) {
        for (const auto& bar : row.bars) add(bar.open);
    } else {
        for (const auto& span : row.trading)
            for (auto time = span.open; time < span.close; time += 30 * minute) add(time);
    }

    Reader host(row);
    std::vector<std::pair<Stamp, Stamp>> days;
    for (const auto& day : row.days) days.emplace_back(day.open, day.close);
    const bool listed = all_days ? host.set_symbol_calendar(days) : host.add_session_correction(20300108, row.tuesday);
    host.run(bars.data(), static_cast<int>(bars.size()), chart, chart);

    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << ' ' << row.name << " [" << row.timeframe << " on a chart of " << chart << "; "
                         << (all_days ? "all trading days" : "hours of a single date") << "]: ";
    };
    if (!listed || host.last_run_status() || !host.last_error().empty() || host.readings.size() != bars.size()) {
        say("NOT COMPARED") << "expected " << bars.size() << " bars without an error, got " << host.readings.size()
                            << " and '" << host.last_error() << "'\n";
        return false;
    }
    auto now = row.bars.begin();
    for (const auto& got : host.readings) {
        while (got.at >= now->close) ++now;
        const auto next = now + 1;
        if (got.now == *now && (next == row.bars.end() || got.next == *next)) continue;
        say("FAIL") << "at " << got.at << " expected the bar " << now->open << " to " << now->close;
        if (next != row.bars.end()) std::cerr << " and behind it " << next->open << " to " << next->close;
        std::cerr << ", got " << got.now.open << " to " << got.now.close << " and " << got.next.open << " to "
                  << got.next.close << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const bool all_days : {false, true})
            for (const std::string chart : {"30", row.timeframe}) ok &= check(row, all_days, chart);
    return ok ? 0 : 1;
}
