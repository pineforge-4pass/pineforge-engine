#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A chart bar shows the latest requested bar whose end isn't later than the chart
// bar's own end. The end is the one that time_close gives for the requested bar.
// Where a break counts in the grid, a requested bar can open in the break and trade
// only behind it. With an extended close before the break, its label ends it at that
// close, together with the bar before it. The last chart bar before the break then
// shows it, and no chart bar shows the one before it. Recorded on TradingView, 414 of
// 414 chart bars. The hours and the prices here are made up.

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t midnight = 4 * 1440 * minute;  // of a Monday, in UTC
constexpr double none = 0;                            // no requested bar yet, or a gap

// Both count the break from 12:00 to 12:45. The first closes at 12:05 before it.
constexpr char extended[] = "1000-1200E1000-1205U1245-1500";
constexpr char plain[] = "1000-1200U1245-1500";

// Rows of five minutes: 1 to 24 from 10:00, 25 to 51 from 12:45. Row k has the price k
// and the volume 1, so a longer bar follows from its first and its last row.
Bar bar_of(int open, int first, int last) {
    const double from = first, to = last;
    return {from, to, from, to, to - from + 1, midnight + open * minute};
}
int open_of(int row) { return row <= 24 ? 595 + 5 * row : 640 + 5 * row; }

// The last close times 100 plus the number of rows: the rows 25 to 27 read 2703.
double reading(const Bar& bar) { return bar.close * 100 + bar.volume; }

// A requested bar: its open and its time_close in minutes of the day, and its rows.
struct Cell {
    int open, end, first, last;
};

struct Row {
    const char* name;
    const char* hours;
    const char* chart;
    const char* target;
    std::vector<Cell> cells;
    std::vector<std::pair<int, double>> reads;  // so many chart bars in a row, and what they read
    bool gaps = false, ahead = false, nested = false;
};

// Reads the timeframe twice: registered before the run, and known only during it. Nested,
// the second one runs inside a registered request of 30 minutes instead.
struct Host final : source::PineStrategyHost {
    struct Series {
        double now = none;
        std::vector<double> reads;                 // by chart bar
        std::vector<std::pair<double, int>> bars;  // every requested bar, with its time_close
    };
    const Row& row;
    const std::vector<Bar>& input;
    Series registered, runtime;
    std::size_t next = 0;
    std::optional<source::PineRuntimeSecurityCursor> cursor;

    Host(const Row& asked, const std::vector<Bar>& run_input) : row(asked), input(run_input) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, row.nested ? "30" : row.target, input_tf_, row.ahead, row.gaps);
    }
    void clear_security(int) override { registered.now = none; }
    void evaluate_security(int, const Bar& bar, bool) override {
        if (row.nested) feed_until(bar.timestamp + 30 * minute);
        else deliver(registered, bar);
    }
    void on_source_bar(const Bar&) override {
        if (row.gaps) runtime.now = none;
        if (!row.nested) feed_until(chart_time_close());
        registered.reads.push_back(registered.now);
        runtime.reads.push_back(runtime.now);
    }
    void feed_until(std::int64_t end) {
        if (!cursor) cursor.emplace(make_runtime_security_cursor(row.target, row.ahead, row.gaps, false));
        for (; next < input.size() && input[next].timestamp < end; ++next) {
            const auto i = static_cast<std::uint64_t>(next);
            cursor->feed({input[next], i, i + 1},
                         [&](const Bar& bar, bool) { deliver(runtime, bar); }, [] {});
        }
    }
    void deliver(Series& series, const Bar& bar) {
        series.now = reading(bar);
        series.bars.emplace_back(series.now, static_cast<int>((time_close() - midnight) / minute));
    }
};

// The run gets chart bars of 15 minutes alone, finer rows as its input or beside the
// chart, or the finished bars of the requested timeframe.
enum class Source { Chart, Input, Feed, Periods };

bool check(const Row& row) {
    std::vector<Bar> fine, quarters, periods;
    for (int k = 1; k <= 51; ++k) fine.push_back(bar_of(open_of(k), k, k));
    for (int k = 1; k <= 51; k += 3) quarters.push_back(bar_of(open_of(k), k, k + 2));
    std::vector<std::pair<double, int>> order;
    for (const Cell& cell : row.cells) {
        periods.push_back(bar_of(cell.open, cell.first, cell.last));
        order.emplace_back(reading(periods.back()), cell.end);
    }
    std::vector<double> want;
    for (const auto& read : row.reads)
        want.insert(want.end(), static_cast<std::size_t>(read.first), read.second);
    const std::string chart = row.chart;

    bool ok = true;
    for (const Source source : {Source::Chart, Source::Input, Source::Feed, Source::Periods}) {
        if ((row.ahead && source != Source::Chart) || (row.nested && source != Source::Feed)
            || (chart != "15" && source != Source::Input)) continue;
        const std::string label = std::string(row.name)
            + (source == Source::Chart ? ", chart bars alone" : source == Source::Input ? ", finer input"
               : source == Source::Feed ? ", finer feed" : ", feed of the requested timeframe");
        const std::vector<Bar>& input = source == Source::Input ? fine : quarters;
        Host host(row, input);
        bool ready = true;
        if (source == Source::Feed)
            ready = host.set_aux_security_feed(fine.data(), static_cast<int>(fine.size()), "5");
        if (source == Source::Periods)
            ready = host.set_native_security_feed(row.target, periods.data(), static_cast<int>(periods.size()));
        if (ready)
            host.run(input.data(), static_cast<int>(input.size()), source == Source::Input ? "5" : chart, chart);
        if (!ready || !host.last_error().empty() || host.runtime.reads.size() != want.size()) {
            std::cerr << "NOT COMPARED " << label << ": expected " << want.size()
                      << " chart bars without error, got " << host.runtime.reads.size() << ", error='"
                      << host.last_error() << "'\n";
            ok = false;
            continue;
        }
        const auto compare = [&](const char* kind, const Host::Series& got) {
            for (std::size_t i = 0; i < want.size(); ++i) {
                if (got.reads[i] == want[i]) continue;
                std::cerr << "FAIL " << label << kind << ", chart bar " << i + 1 << ": expected "
                          << want[i] << ", got " << got.reads[i] << '\n';
                ok = false;
            }
            // Every requested bar still arrives once and in order, and with its own end.
            if (got.bars == order) return;
            std::cerr << "FAIL " << label << kind << ": expected";
            for (const auto& bar : order) std::cerr << ' ' << bar.first << " to " << bar.second;
            std::cerr << ", got";
            for (const auto& bar : got.bars) std::cerr << ' ' << bar.first << " to " << bar.second;
            std::cerr << '\n';
            ok = false;
        };
        if (!row.nested) compare(", registered", host.registered);
        compare(", known during the run", host.runtime);
    }
    return ok;
}

// What each bar of a 15-minute chart reads from
//   request.security(syminfo.tickerid, target, time, lookahead = barmerge.lookahead_on)
// It is the opening of the requested bar that holds the chart bar, the same as
// time(target), also where the first chart bar in it comes later.
struct Openings {
    const char* name;
    const char* zone;
    const char* hours;
    const char* target;
    std::int64_t date;                      // midnight in UTC; the minutes below count from it
    std::vector<std::array<int, 3>> reads;  // a first and a last chart bar, and what both read
};

struct Clock final : source::PineStrategyHost {
    const char* target;
    std::int64_t registered = 0, runtime = 0;
    std::vector<std::pair<std::int64_t, std::int64_t>> reads;
    std::optional<source::PineRuntimeSecurityCursor> cursor;

    explicit Clock(const Openings& asked) : target(asked.target) {
        set_syminfo_timezone(asked.zone);
        set_syminfo_session(asked.hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, target, input_tf_, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { registered = bar.timestamp; }
    void on_source_bar(const Bar& bar) override {
        if (!cursor) cursor.emplace(make_runtime_security_cursor(target, true, false, false));
        const auto i = static_cast<std::uint64_t>(reads.size());
        cursor->feed({bar, i, i + 1}, [&](const Bar& value, bool) { runtime = value.timestamp; }, [] {});
        reads.emplace_back(registered, runtime);
    }
};

bool opens(const Openings& row) {
    std::vector<Bar> chart;
    std::vector<int> want;
    for (const auto& read : row.reads) {
        for (int at = read[0]; at <= read[1]; at += 15) {
            chart.push_back({1, 1, 1, 1, 1, row.date + at * minute});
            want.push_back(read[2]);
        }
    }
    Clock host(row);
    host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    if (!host.last_error().empty() || host.reads.size() != chart.size()) {
        std::cerr << "NOT COMPARED " << row.target << ' ' << row.name << ": expected " << chart.size()
                  << " chart bars without error, got " << host.reads.size() << ", error='"
                  << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto compare = [&](const char* kind, std::int64_t got) {
            if (got == row.date + want[i] * minute) return;
            std::cerr << "FAIL " << row.target << ' ' << row.name << kind << ", chart bar "
                      << (chart[i].timestamp - row.date) / minute << ": expected " << want[i]
                      << ", got " << (got - row.date) / minute << '\n';
            ok = false;
        };
        compare(", registered", host.reads[i].first);
        compare(", known during the run", host.reads[i].second);
    }
    return ok;
}

std::int64_t date(int year, int month, int day) {
    return native_calendar::native_civil_days(year, month, day) * 1440 * minute;
}
}  // namespace

int main() {
    // A chart of 15 minutes has eight bars from 10:00 to 11:45 and nine from 12:45 to 14:45.
    // Rows 1 to 12 trade before 11:00, 13 to 24 before 12:00, 25 to 27 before 13:00, 28 to
    // 39 before 14:00 and 40 to 51 before 15:00.
    const std::vector<Cell> hours{
        {600, 660, 1, 12}, {660, 725, 13, 24}, {720, 725, 25, 27}, {780, 840, 28, 39}, {840, 900, 40, 51}};
    bool ok = true;
    // The bars of 11:00 and of 12:00 both end at 12:05. The chart bar of 11:45, the eighth,
    // shows the later one: rows 25 to 27.
    ok &= check({"60 on 15", extended, "15", "60", hours,
                 {{3, none}, {4, 1212}, {5, 2703}, {4, 3912}, {1, 5112}}});
    // With gaps a bar shows only where it ends, so the chart bar of 12:45 reads nothing.
    ok &= check({"60 on 15 with gaps", extended, "15", "60", hours,
                 {{3, none}, {1, 1212}, {3, none}, {1, 2703}, {4, none}, {1, 3912}, {3, none}, {1, 5112}},
                 true});
    // The bar of 12:00 trades until 14:00, and the chart bar of 11:45 shows all of it.
    ok &= check({"120 on 15", extended, "15", "120",
                 {{600, 725, 1, 24}, {720, 725, 25, 39}, {840, 900, 40, 51}},
                 {{7, none}, {9, 3915}, {1, 5112}}});
    // Chart bars open at 10:00, 10:45, 11:30, 12:15, 13:00, 13:45 and 14:30. The third
    // runs into the break until 12:15, so both bars that end at 12:05 are over by its end.
    ok &= check({"60 on 45", extended, "45", "60", hours,
                 {{1, none}, {1, 1212}, {3, 2703}, {1, 3912}, {1, 5112}}});
    // The bar of 12:30 opens in the break as well, but ends at 13:00.
    ok &= check({"30 on 15", extended, "15", "30",
                 {{600, 630, 1, 6}, {630, 660, 7, 12}, {660, 690, 13, 18}, {690, 725, 19, 24},
                  {750, 780, 25, 27}, {780, 810, 28, 33}, {810, 840, 34, 39}, {840, 870, 40, 45},
                  {870, 900, 46, 51}},
                 {{1, none}, {2, 606}, {2, 1206}, {2, 1806}, {1, 2406}, {2, 2703}, {2, 3306},
                  {2, 3906}, {2, 4506}, {1, 5106}}});
    // Without the extended close the bar of 12:00 ends at 13:00.
    ok &= check({"60 on 15 without an extended close", plain, "15", "60",
                 {{600, 660, 1, 12}, {660, 720, 13, 24}, {720, 780, 25, 27}, {780, 840, 28, 39},
                  {840, 900, 40, 51}},
                 {{3, none}, {4, 1212}, {1, 2412}, {4, 2703}, {4, 3912}, {1, 5112}}});
    // As before: with lookahead a chart bar reads the period that holds its start.
    ok &= check({"60 on 15 with lookahead", extended, "15", "60", hours,
                 {{4, 1212}, {4, 2412}, {1, 2703}, {4, 3912}, {4, 5112}}, false, true});
    // As before: a request inside another one reads the chart's own bars, one by one.
    ok &= check({"60 inside 30 on 15", extended, "15", "60", hours,
                 {{3, none}, {4, 1212}, {1, 2412}, {4, 2703}, {4, 3912}, {1, 5112}}, false, false, true});

    // Recorded on TradingView. The day counts from 17:00 in New York and trades from 18:00,
    // which is 22:00 in UTC. The bar that opens at 21:00 or at 21:45 has no chart bar there.
    constexpr char nightly[] = "1800-1700";
    ok &= opens({"over the closed hour", "America/New_York", nightly, "240", date(2025, 6, 1),
                 {{1320, 1485, 1260}, {1500, 1725, 1500}, {1740, 1965, 1740}, {1980, 2205, 1980},
                  {2220, 2445, 2220}, {2460, 2685, 2460}, {2760, 2925, 2700}}});
    ok &= opens({"over the closed hour", "America/New_York", nightly, "45", date(2025, 6, 1),
                 {{1320, 1335, 1305}, {1350, 1380, 1350}, {1395, 1425, 1395}, {1440, 1470, 1440}}});
    // Recorded on TradingView. The chart begins at 13:00, behind the pause, which is 05:00
    // in UTC. Its first bar lies in a bar of 11:00, or in the one of 09:30.
    constexpr char paused[] = "0930-1130E0925-1131S1300-1500E1300-1501";
    const auto behind_the_pause = [&](const char* target, std::vector<std::array<int, 3>> reads) {
        return opens({"from behind the pause", "Asia/Shanghai", paused, target, date(2025, 12, 12),
                      std::move(reads)});
    };
    ok &= behind_the_pause("45", {{300, 300, 180}, {315, 345, 315}, {360, 390, 360}, {405, 405, 405}});
    ok &= behind_the_pause("90", {{300, 345, 180}, {360, 405, 360}});
    ok &= behind_the_pause("180", {{300, 345, 90}, {360, 405, 360}});
    ok &= behind_the_pause("240", {{300, 405, 90}});
    // The night after the clocks change. time("240") gives these openings on TradingView; the
    // request follows from the rows above. The chart begins an hour into the first of them.
    constexpr char all_night[] = "1700-1700";
    ok &= opens({"after the clocks go forward", "America/New_York", all_night, "240", date(2025, 3, 9),
                 {{1320, 1485, 1260}, {1500, 1725, 1500}}});
    ok &= opens({"after the clocks go back", "America/New_York", all_night, "240", date(2025, 11, 2),
                 {{1380, 1545, 1320}, {1560, 1785, 1560}}});
    return ok ? 0 : 1;
}
