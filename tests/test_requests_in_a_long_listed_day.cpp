#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// A day off can trade all the same, and what it trades counts for the next date. The list of all
// trading days joins the two then, as one long day. Within the day each of them keeps its usual
// hours: "The hours end at 16:00, on Wednesday as on any other day"
// (test_bar_close_on_listed_days.cpp). So a chart bar shows the last requested bar of minutes that is
// over by its own end, and no bar of the day off waits for the next date. With gaps on it shows it
// there alone. That holds where the day off has one late row, where rows are missing around it, for a
// request that the script makes while it runs, beside a second feed, beside the chart's own bars, and
// in a live run, where the caller names the quiet time. A run can also be told the day off by its date,
// without the list or beside it, and reads the same. The next date can be a Saturday, which the list alone
// names: it keeps the usual hours, too, also where the list opens the day off with its late row. The dates
// and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int opens = 570, closes = 960, step = 5;  // 09:30 and 16:00, and rows of five minutes
constexpr double none = std::numeric_limits<double>::quiet_NaN();

// A time of New York in the week of Monday, 7 January 2030. UTC is five hours ahead.
constexpr Stamp at(int date, int time) {
    return ((native_calendar::native_civil_days(2030, 1, 7) + date) * 1440 + 300 + time) * minute;
}

// The rows of the day off, how many the day before it lacks at its end, which date is off, Thursday or Friday,
// and from when on it trades by the list.
struct Case {
    const char* name;
    std::vector<int> traded;
    int lacks = 0;
    int off = 3;
    int from = opens;
};
const std::vector<Case> cases{
    {"one late row", {955}},
    {"two late rows", {950, 955}},
    {"a row at the opening, one at noon and a late one", {570, 765, 955}},
    {"a last hour without its last rows", {940}},
    {"one late row behind a day without its last row", {955}, 1},
    {"one late row behind a day without its last half hour", {955}, 6},
    {"one late row on a Friday, ahead of a Saturday", {955}, 0, 4, 955},
};

// Every price counts the rows from Monday on. The date behind the day off is a usual day.
std::vector<Bar> rows_of(const Case& test) {
    std::vector<Bar> rows;
    for (int date = 0; date <= test.off + 1; ++date) {
        std::vector<int> times;
        for (int time = opens; time < closes - (date == test.off - 1 ? test.lacks * step : 0); time += step)
            times.push_back(time);
        for (const int time : date == test.off ? test.traded : times) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at(date, time)});
        }
    }
    return rows;
}

// The bars of so many minutes that these rows make: of the chart, or requested ones.
struct Made {
    Bar bar;
    Stamp end;
};
std::vector<Made> bars_of(const std::vector<Bar>& rows, int width) {
    std::vector<Made> bars;
    for (const Bar& row : rows) {
        const int date = static_cast<int>((row.timestamp - at(0, 0)) / (1440 * minute));
        const int time = static_cast<int>((row.timestamp - at(date, 0)) / minute);
        const int open = opens + (time - opens) / width * width;
        if (bars.empty() || bars.back().bar.timestamp != at(date, open)) {
            bars.push_back({row, at(date, std::min(open + width, closes))});
            bars.back().bar.timestamp = at(date, open);
            continue;
        }
        Bar& bar = bars.back().bar;
        bar.high = std::max(bar.high, row.high);
        bar.low = std::min(bar.low, row.low);
        bar.close = row.close;
        bar.volume += row.volume;
    }
    return bars;
}

// Each request comes without gaps and with them, known before the run and then made during it.
constexpr const char* timeframes[]{"60", "120", "240", "480", "1440"};
constexpr std::size_t known = 2 * std::size(timeframes);
using Read = std::array<double, 2 * known>;
constexpr bool with_gaps(std::size_t request) { return request % 2 == 1; }
constexpr const char* timeframe_of(std::size_t request) { return timeframes[request % known / 2]; }

class Host final : public source::PineStrategyHost {
public:
    std::vector<Read> reads;  // by chart bar

    Host() {
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("0930-1600:23456");
        runtime_contexts().enable_history();
        now_.fill(none);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < known; ++i)
            register_security_eval(static_cast<int>(i), timeframe_of(i), input_tf_, false, with_gaps(i));
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)] = none; }
    void on_source_bar(const Bar&) override {
        if (made_.empty()) {
            made_.reserve(known);
            for (std::size_t i = 0; i < known; ++i)
                made_.push_back(make_runtime_security_cursor(timeframe_of(i), false, with_gaps(i), false));
        }
        // Each one takes the rows that the run gives this chart bar, and then hears that they are all.
        const auto given = runtime_security_frontier();
        for (std::size_t i = 0; i < known; ++i) {
            double& value = now_[known + i];
            const auto take = [&](const Bar& bar, bool complete) { if (complete) value = bar.close; };
            const auto begin = [&] { if (with_gaps(i)) value = none; };
            for (auto row = fed_; row < given; ++row)
                made_[i].feed({runtime_contexts().row(row).value(), row, row + 1}, take, begin);
            made_[i].feed({{}, given, given, false}, take, begin);
        }
        fed_ = given;
        reads.push_back(now_);
    }

    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    Read now_{};
};

enum Way { Joined, SecondFeed, OwnBars, Live, ways };
constexpr const char* way_names[]{"joined from the rows", "beside a second feed", "beside the chart's own bars",
                                  "in a live run"};

bool play(Host& host, Way way, const std::vector<Bar>& rows, const std::vector<Bar>& chart, const char* timeframe) {
    const int count = static_cast<int>(rows.size()), bars = static_cast<int>(chart.size());
    if (way == Joined) {
        host.run(rows.data(), count, "5", timeframe);
        return true;
    }
    if (way == SecondFeed) {
        if (!host.set_aux_security_feed(rows.data(), count, "5")) return false;
        host.run(chart.data(), bars, timeframe, timeframe);
        return true;
    }
    if (way == OwnBars) {
        if (!host.set_chart_bars(chart.data(), bars)) return false;
        host.run(rows.data(), count, "5", timeframe, 1);
        return true;
    }
    // Wednesday, Thursday and Friday come live. By the usual hours one row is due behind another.
    std::size_t next = 0;
    while (rows[next].timestamp < at(2, opens)) ++next;
    bool taken = host.stream_begin(rows.data(), static_cast<int>(next), "5", timeframe);
    for (; taken && next < rows.size(); ++next) {
        auto due = rows[next - 1].timestamp + step * minute;
        if ((due - at(0, closes)) % (1440 * minute) == 0) due += (1440 - closes + opens) * minute;
        if (rows[next].timestamp != due) taken = host.stream_advance_time(rows[next].timestamp);
        taken = taken && host.stream_push_bar(rows[next]);
    }
    return taken && host.stream_end(false);
}

enum Told { ByTheList, ByItsDate, ByBoth, tellings };
constexpr const char* told_names[]{"", ", the day off listed by its date alone",
                                   ", the day off listed by its date, too"};

bool check(const Case& test, int width, Way way, Told told) {
    const auto rows = rows_of(test);
    const auto chart = bars_of(rows, width);
    std::vector<Bar> own;
    for (const auto& made : chart) own.push_back(made.bar);
    const std::string timeframe = std::to_string(width);
    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << ' ' << test.name << ", chart of " << width << ' ' << way_names[way]
                         << told_names[told] << ": ";
    };
    Host host;
    SessionDates days;
    for (int date = 0; date < test.off; ++date) days.emplace_back(at(date, opens), at(date, closes));
    days.emplace_back(at(test.off, test.from), at(test.off + 1, closes));
    days.emplace_back(at(7, opens), at(7, closes));
    const bool listed = told == ByItsDate || host.set_symbol_calendar(days);
    const bool played = listed && (told == ByTheList || host.add_session_holiday(20300107 + test.off))
        && play(host, way, rows, own, timeframe.c_str());
    if (!played || !host.last_error().empty() || host.reads.size() != chart.size()) {
        say("NOT COMPARED") << "expected " << chart.size() << " chart bars without an error, got "
                            << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < 2 * known; ++i) {
        const auto requested = bars_of(rows, std::stoi(timeframe_of(i)));
        std::size_t over = 0, before = 0;  // so many of them
        for (std::size_t k = 0; k < chart.size(); ++k, before = over) {
            while (over < requested.size() && requested[over].end <= chart[k].end) ++over;
            const bool shown = over > (with_gaps(i) ? before : 0);
            const double want = shown ? requested[over - 1].bar.close : none, got = host.reads[k][i];
            if (got == want || (std::isnan(got) && std::isnan(want))) continue;
            const auto stamp = (chart[k].bar.timestamp - at(0, 0)) / minute;
            say("FAIL") << '"' << timeframe_of(i) << '"' << (with_gaps(i) ? ", gaps" : "")
                        << (i < known ? "" : ", made during the run") << ", chart bar of day " << stamp / 1440 << ", "
                        << stamp % 1440 / 60 << ':' << stamp % 60 << ": expected the last row " << want << ", got "
                        << got << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& test : cases)
        for (const int width : {60, 240})
            for (int way = Joined; way < ways; ++way)
                for (int told = ByTheList; told < tellings; ++told) {
                    // The date alone doesn't tell of the Saturday, and that one is played over history.
                    if (test.off == 4 && (told == ByItsDate || way == Live)) continue;
                    ok &= check(test, width, static_cast<Way>(way), static_cast<Told>(told));
                }
    return ok ? 0 : 1;
}
