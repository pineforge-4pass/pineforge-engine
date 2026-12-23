// A chart of several weeks or months has the same bars whether they are supplied or
// joined from shorter ones: each year counts its weeks from its first Monday and its
// months from January, so a year's last bar can be shorter than the others. A bar's
// time is time() of the chart's own timeframe, and timeframe.change() is true on every
// bar but the first. All bars are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// Dates are day numbers. All times are in UTC.
Stamp date(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }

struct Joined {
    Stamp date;  // on which the chart's bar opens
    int inputs;  // the bars of the input that it holds
};
struct Chart {
    const char* timeframe;
    const char* input;  // "D" round the clock, "30" from 9:30 to 16:00 from Monday to Friday
    std::vector<Joined> bars;
    Stamp until;  // the date behind the last bar

    bool from_days() const { return input[0] == 'D'; }
    Stamp opening(Stamp date) const { return (date * 1440 + (from_days() ? 0 : 570)) * minute; }
};

enum Way { AtOnce, Magnified, HistoryTicks, Live };
constexpr const char* way_names[]{"all bars at once", "with the bar magnifier", "on history ticks", "live"};

struct Reading {
    Stamp time, asked;
    double open, close;
    bool changed;
};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Reading> readings;

    Reader(const Chart& chart, Way way) : timeframe_(chart.timeframe) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(chart.from_days() ? "24x7" : "0930-1600");
        if (way != HistoryTicks) return;
        source::PineStrategyConfig config;
        config.calc_on_every_history_tick = true;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        configure_pine_strategy(config);
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        // A bar that is calculated several times keeps its last reading.
        if (!readings.empty() && readings.back().time == bar.timestamp) readings.pop_back();
        readings.push_back({bar.timestamp, pine_time(bar.timestamp, timeframe_, "", "", timeframe_, zone, hours),
                            bar.open, bar.close,
                            tf_change(prev_bar_timestamp_, bar.timestamp, timeframe_, zone, hours)});
    }

    const std::string timeframe_;
};

// Bar n opens at 1000 + n and closes half a point higher, so the open and the close of
// a bar of the chart tell which ones it holds.
std::vector<Bar> inputs_of(const Chart& chart) {
    std::vector<Bar> bars;
    for (auto day = chart.bars.front().date; day < chart.until; ++day) {
        if (!chart.from_days() && (day + 3) % 7 > 4) continue;
        for (int n = 0; n < (chart.from_days() ? 1 : 13); ++n) {
            const double price = 1000 + static_cast<double>(bars.size());
            bars.push_back({price, price + 0.5, price, price + 0.5, 1, chart.opening(day) + n * 30 * minute});
        }
    }
    return bars;
}

std::string written(Stamp at) {
    const auto day = native_calendar::native_civil_date(at / kMsPerDay);
    const auto clock = at % kMsPerDay / minute;
    return std::to_string(day.year) + '-' + std::to_string(day.month) + '-' + std::to_string(day.day) + ' '
        + std::to_string(clock / 60) + ':' + (clock % 60 < 10 ? "0" : "") + std::to_string(clock % 60);
}

bool check(const Chart& chart, Way way) {
    const auto inputs = inputs_of(chart);
    Reader host(chart, way);
    bool ok = true;
    if (way == Live) {
        // The run begins inside the chart's second bar.
        auto next = static_cast<std::size_t>(chart.bars.front().inputs) + 1;
        ok = host.stream_begin(inputs.data(), static_cast<int>(next), chart.input, chart.timeframe);
        for (; ok && next < inputs.size(); ++next) ok = host.stream_push_bar(inputs[next]);
        ok = ok && host.stream_end(false);
    } else {
        // On history ticks such a chart takes daily bars with the magnifier and half hours without it.
        host.run(inputs.data(), static_cast<int>(inputs.size()), chart.input, chart.timeframe,
                 way == Magnified || (way == HistoryTicks && chart.from_days()));
        ok = !host.last_run_status();
    }

    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << " [" << chart.timeframe << " from " << chart.input << "; " << way_names[way] << "]: ";
    };
    const auto& got = host.readings;
    if (!ok || !host.last_error().empty() || got.empty()) {
        say("NOT COMPARED") << "expected a run without an error, got " << got.size() << " bars and '"
                            << host.last_error() << "'\n";
        return false;
    }
    double open = 1000;
    for (std::size_t i = 0; i < chart.bars.size(); ++i) {
        const auto opens = chart.opening(chart.bars[i].date);
        const double close = open + chart.bars[i].inputs - 0.5;
        if (i == got.size()) {
            say("FAIL") << "expected a bar of " << written(opens) << ", got " << i << " bars\n";
            return false;
        }
        const auto& bar = got[i];
        if (bar.time != opens || bar.asked != opens || bar.open != open || bar.close != close || bar.changed != (i > 0)) {
            say("FAIL") << "expected the bar of " << written(opens) << " with the prices " << open << " to " << close
                        << (i ? ", a change" : ", no change") << "; got the bar of " << written(bar.time)
                        << " with the prices " << bar.open << " to " << bar.close
                        << (bar.changed ? ", a change" : ", no change") << ", and time() gives " << written(bar.asked) << '\n';
            return false;
        }
        open += chart.bars[i].inputs;
    }
    if (got.size() == chart.bars.size()) return true;
    say("FAIL") << "expected " << chart.bars.size() << " bars, got " << got.size() << '\n';
    return false;
}
}  // namespace

int main() {
    const std::vector<Chart> charts{
        // The first Monday of 2025 is 6 January, so one week is left for the bar of 30 December.
        {"2W", "D", {{date(2024, 12, 2), 14}, {date(2024, 12, 16), 14}, {date(2024, 12, 30), 7},
                     {date(2025, 1, 6), 14}, {date(2025, 1, 20), 14}}, date(2025, 2, 3)},
        {"2W", "30", {{date(2024, 12, 16), 130}, {date(2024, 12, 30), 65}, {date(2025, 1, 6), 130}}, date(2025, 1, 20)},
        // And that of 2020 is 6 January, too.
        {"3W", "D", {{date(2019, 12, 9), 21}, {date(2019, 12, 30), 7}, {date(2020, 1, 6), 21},
                     {date(2020, 1, 27), 21}}, date(2020, 2, 17)},
        // November and December are left behind twice five months.
        {"5M", "D", {{date(2024, 6, 1), 153}, {date(2024, 11, 1), 61}, {date(2025, 1, 1), 151}}, date(2025, 6, 1)},
    };
    bool ok = true;
    for (const auto& chart : charts)
        for (const auto way : {AtOnce, Magnified, HistoryTicks, Live}) ok &= check(chart, way);
    return ok ? 0 : 1;
}
