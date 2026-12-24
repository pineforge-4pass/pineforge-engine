#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The bars within a day follow one grid, also on the date whose clock goes forward or back:
// elapsed time from the day's opening, straight over the change, and the last bar ends at the
// next opening. Recorded on TradingView for hours from 17:00 to 17:00, where time("240") and
// its time_close, a request of "240" and timeframe.change("240") agree. By the same rule the
// days of a market that trades round the clock, and of one without hours, open at midnight of
// its time zone, and the chart's own bars follow the grid. A live run gives what the run over
// all bars gives. The dates lie ahead and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 15 * minute;  // the bars handed in last 15 minutes

// An instant of 2030 in UTC.
constexpr Stamp utc(int month, int date, int hour, int past = 0) {
    return ((native_calendar::native_civil_days(2030, month, date) * 24 + hour) * 60 + past) * minute;
}

struct Row {
    const char* name;
    const char* zone;
    std::vector<Stamp> midnights;  // of that zone, one after the other
};

const std::vector<Row> rows{
    // New York goes from UTC-5 to UTC-4 on 10 March: that day has 23 hours.
    {"the clock goes forward", "America/New_York", {utc(3, 9, 5), utc(3, 10, 5), utc(3, 11, 4), utc(3, 12, 4)}},
    // It goes back on 3 November: that day has 25 hours.
    {"the clock goes back", "America/New_York", {utc(11, 2, 4), utc(11, 3, 4), utc(11, 4, 5), utc(11, 5, 5)}},
    // Sydney goes from UTC+11 to UTC+10 on 7 April, which is still the 6th in UTC.
    {"the clock goes back on the date before in UTC", "Australia/Sydney",
     {utc(4, 5, 13), utc(4, 6, 13), utc(4, 7, 14), utc(4, 8, 14)}},
    // Kolkata is at UTC+5:30 all year.
    {"midnight on a half hour, no change", "Asia/Kolkata", {utc(1, 14, 18, 30), utc(1, 15, 18, 30), utc(1, 16, 18, 30)}},
    {"UTC", "UTC", {utc(3, 9, 0), utc(3, 10, 0), utc(3, 11, 0)}},
};

struct Piece {
    Stamp open, close;
    int inputs;  // how many of the bars handed in it holds
};
bool operator==(const Piece& a, const Piece& b) {
    return a.open == b.open && a.close == b.close && a.inputs == b.inputs;
}

// The rule itself: elapsed time from each midnight, the last bar cut at the next one.
std::vector<Piece> grid_of(const Row& row, const std::string& timeframe) {
    const auto width = std::stoi(timeframe) * minute;
    std::vector<Piece> bars;
    for (std::size_t day = 1; day < row.midnights.size(); ++day)
        for (auto open = row.midnights[day - 1]; open < row.midnights[day]; open += width) {
            const auto close = std::min(open + width, row.midnights[day]);
            bars.push_back({open, close, static_cast<int>((close - open) / step)});
        }
    return bars;
}

std::string spell(Stamp at) {
    if (is_na(at)) return "na";
    const auto date = native_calendar::native_civil_date(at / minute / 1440);
    const auto two = [](Stamp n) { return std::to_string(100 + n).substr(1); };
    return two(date.month) + '-' + two(date.day) + ' ' + two(at / minute / 60 % 24) + ':' + two(at / minute % 60);
}

std::string spell(const std::vector<Piece>& bars, std::size_t at) {
    if (at >= bars.size()) return "no bar";
    return spell(bars[at].open) + " to " + spell(bars[at].close) + " UTC with " + std::to_string(bars[at].inputs)
        + " inputs";
}

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Piece> chart;    // the chart's own bars, each with its time_close
    std::vector<Piece> request;  // the requested bars, each with its time_close
    std::vector<Piece> words;    // what time(tf) and time_close(tf) give the chart's bars
    std::vector<Piece> changes;  // the chart's bars from one timeframe.change(tf) to the next

    Reader(const char* zone, const char* hours, std::string timeframe) : timeframe_(std::move(timeframe)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) request.push_back({bar.timestamp, time_close(), inputs_of(bar)});
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto before = chart.empty() ? na<Stamp>() : chart.back().open;
        const auto open = pine_time(bar.timestamp, timeframe_, "", "", session_timeframe(), zone, hours);
        const auto close = pine_time_close(bar.timestamp, timeframe_, "", "", session_timeframe(), zone, hours);
        const auto inputs = inputs_of(bar);
        chart.push_back({bar.timestamp, time_close(), inputs});
        if (words.empty() || words.back().open != open || words.back().close != close)
            words.push_back({open, close, 0});
        words.back().inputs += inputs;
        // The first bar of all begins a stretch without a change.
        if (changes.empty() || tf_change(before, bar.timestamp, timeframe_, zone, hours))
            changes.push_back({bar.timestamp, close, 0});
        changes.back().inputs += inputs;
    }
    // Every bar handed in has a volume of one.
    static int inputs_of(const Bar& bar) { return static_cast<int>(bar.volume); }

    const std::string timeframe_;
};

bool check(const Row& row, const char* hours, const std::string& timeframe, const std::string& chart, bool live) {
    std::vector<Bar> bars;
    for (auto open = row.midnights.front(); open < row.midnights.back(); open += step)
        bars.push_back({10, 10, 10, 10, 1, open});
    Reader host(row.zone, hours, timeframe);
    bool ready = false;
    if (live) {
        // The first day is known when the live run begins.
        const auto known = static_cast<std::size_t>((row.midnights[1] - row.midnights[0]) / step);
        ready = host.stream_begin(bars.data(), static_cast<int>(known), "15", chart);
        for (auto i = known; ready && i < bars.size(); ++i) ready = host.stream_push_bar(bars[i]);
        ready = ready && host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), "15", chart);
        ready = !host.last_run_status();
    }

    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << " [" << row.name << "; " << (*hours ? hours : "no hours") << "; a chart of "
                         << chart << " minutes; " << (live ? "live" : "all bars at once") << "] ";
    };
    if (!ready || !host.last_error().empty() || host.chart.empty()) {
        say("NOT COMPARED") << "expected a run without an error, got " << host.chart.size() << " chart bars and '"
                            << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto compare = [&](const std::string& what, const std::vector<Piece>& want, const std::vector<Piece>& got) {
        if (want == got) return;
        const auto n = std::min(want.size(), got.size());
        std::size_t at = 0;
        while (at < n && want[at] == got[at]) ++at;
        say("FAIL") << what << ": expected " << spell(want, at) << ", got " << spell(got, at) << '\n';
        ok = false;
    };
    const auto grid = grid_of(row, timeframe);
    const auto asked = "(\"" + timeframe + "\")";
    compare("the chart's bars and time_close", grid_of(row, chart), host.chart);
    compare("the bars of a request of \"" + timeframe + '"', grid, host.request);
    compare("time" + asked + " and time_close" + asked, grid, host.words);
    compare("timeframe.change" + asked, grid, host.changes);
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const char* hours : {"24x7", ""})
            // 45 minutes divide neither 23 nor 25 hours.
            for (const std::string timeframe : {"240", "60", "45"})
                for (const std::string& chart : {std::string("15"), timeframe})
                    for (const bool live : {false, true}) ok &= check(row, hours, timeframe, chart, live);
    return ok ? 0 : 1;
}
