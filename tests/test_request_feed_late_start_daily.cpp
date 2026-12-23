// A finished week, month, group of eight days or day is visible on its last chart bar,
// also where the run holds no finer bars: before they begin, in a hole between them and
// when all of them lie after the chart's end. Nor does it matter that the bars which date
// the days go on after the last daily bar.
//
//   w = request.security(syminfo.tickerid, "W", close)
//   m = request.security(syminfo.tickerid, "M", close)
//   e = request.security(syminfo.tickerid, "8D", close)
//
// Recorded on TradingView on a daily chart from 2 January 1968 with New York hours: the
// week's value changes on chart bars 8, 13, 18, 23, 28, 32 and 36, the month's on bars 40
// and 61, the eight days' on bars 14 and 22. Before the first whole period all three are na.
// The prices here are invented: chart bar n closes at 100 + n.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1440 * minute;
constexpr std::int64_t opening = (14 * 60 + 30) * minute;  // 09:30 in New York in winter

std::int64_t date(int month, int number) { return native_calendar::native_civil_days(1968, month, number); }

struct Requests final : source::PineStrategyHost {
    explicit Requests(std::vector<std::string> wanted)
        : timeframes(std::move(wanted)), latest(timeframes.size()), seen(timeframes.size()) {}

    std::vector<std::string> timeframes;
    std::vector<double> latest;             // 0 stands for na: every price is above it
    std::vector<std::vector<double>> seen;  // by request, then by chart bar

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < timeframes.size(); ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) latest[static_cast<std::size_t>(site)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t i = 0; i < latest.size(); ++i) seen[i].push_back(latest[i]);
    }
};

struct Request {
    const char* timeframe;
    std::vector<std::size_t> last_bars;  // the last chart bar of every whole period
    std::size_t compared;                // how many chart bars are compared
};

// The chart's bars, each with its finer bars at the same price where `held` says so.
template <class Held>
std::vector<Bar> finer_bars(const std::vector<Bar>& chart, int count, int step, Held held) {
    std::vector<Bar> finer;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (!held(i)) continue;
        for (int k = 0; k < count; ++k) {
            Bar bar = chart[i];
            bar.volume = 1;
            bar.timestamp += k * step * minute;
            finer.push_back(bar);
        }
    }
    return finer;
}

bool matches(const char* row, const std::vector<Bar>& chart, const char* chart_timeframe,
             const std::vector<Bar>& finer, const char* finer_timeframe,
             const std::vector<Request>& requests, const std::vector<Bar>& official_days = {}) {
    std::vector<std::string> timeframes;
    for (const auto& request : requests) timeframes.push_back(request.timeframe);
    Requests host(std::move(timeframes));
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session("0930-1600");
    host.set_syminfo_type("stock");
    // The first week, month and eight days began before the data.
    host.set_syminfo_metadata("security_range_start_ms", static_cast<double>(chart.front().timestamp));
    if (!finer.empty()
        && !host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), finer_timeframe)) {
        std::fprintf(stderr, "NOT COMPARED %s: the finer bars were refused: '%s'\n",
                     row, host.last_error().c_str());
        return false;
    }
    if (!official_days.empty()
        && !host.set_native_security_feed("1D", official_days.data(), static_cast<int>(official_days.size()))) {
        std::fprintf(stderr, "NOT COMPARED %s: the daily bars were refused: '%s'\n",
                     row, host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), chart_timeframe, chart_timeframe);
    if (!host.last_error().empty() || host.seen.front().size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu chart bars and no error, got %zu and '%s'\n",
                     row, chart.size(), host.seen.front().size(), host.last_error().c_str());
        return false;
    }
    bool ok = true;
    for (std::size_t r = 0; r < requests.size(); ++r) {
        double want = 0;
        std::size_t next = 0;
        for (std::size_t i = 0; i < std::min(requests[r].compared, chart.size()); ++i) {
            const auto& last_bars = requests[r].last_bars;
            if (next < last_bars.size() && last_bars[next] == i) {
                want = chart[i].close;
                ++next;
            }
            if (host.seen[r][i] == want) continue;
            std::fprintf(stderr, "FAIL %s, %s on chart bar %zu: expected %g, got %g\n",
                         row, requests[r].timeframe, i, want, host.seen[r][i]);
            ok = false;
        }
    }
    return ok;
}

std::vector<Bar> daily_chart() {
    std::vector<Bar> chart;
    for (auto d = date(1, 2); d <= date(3, 29); ++d) {
        const auto weekday = (d % 7 + 11) % 7;  // Sunday is 0
        // The exchange was closed on 12 and 22 February.
        if (weekday == 0 || weekday == 6 || d == date(2, 12) || d == date(2, 22)) continue;
        const double price = 100.0 + static_cast<double>(chart.size());
        chart.push_back({price, price, price, price, 13, d * day + opening});
    }
    return chart;
}

bool daily_rows() {
    const auto chart = daily_chart();
    if (chart.size() != 62) {
        std::fprintf(stderr, "NOT COMPARED: expected 62 trading days, got %zu\n", chart.size());
        return false;
    }
    // The eight days are compared up to the first closed weekday.
    const std::vector<Request> requests{
        {"W", {8, 13, 18, 23, 28, 32, 36, 41, 46, 51, 56, 61}, 62},
        {"M", {40, 61}, 62},
        {"8D", {14, 22}, 29}};
    const auto row = [&](const char* name, const std::vector<Bar>& days, const std::vector<Bar>& finer) {
        return matches(name, days, "1D", finer, "30", requests);
    };
    const auto with = [&](auto held) { return finer_bars(chart, 13, 30, held); };
    const std::vector<Bar> without_last_day(chart.begin(), chart.end() - 1);

    bool ok = row("no finer bars", chart, {});
    ok &= row("finer bars from chart bar 45 on", chart, with([](std::size_t i) { return i >= 45; }));
    ok &= row("finer bars after the chart's end", without_last_day, with([](std::size_t i) { return i == 61; }));
    // From February on. The holes are the last two days of a week, the last day of a month
    // with the day after it, and the chart's last day.
    ok &= row("finer bars with three holes", chart, with([](std::size_t i) {
        return i >= 22 && i != 31 && i != 32 && i != 40 && i != 41 && i != 61;
    }));

    // The chart ends with the last day of a week and a month, the finer bars go on with
    // the day after it. Friday's bar still belongs to its own week and month.
    auto longer = chart;
    longer.push_back({200, 200, 200, 200, 13, date(4, 1) * day + opening});
    const auto from = [&](std::size_t first) {
        return finer_bars(longer, 13, 30, [first](std::size_t i) { return i >= first; });
    };
    ok &= row("finer bars of the next Monday only", chart, from(62));
    ok &= row("finer bars from February to the next Monday", chart, from(22));
    return ok;
}

// The same on a chart of 30 minutes: 13 bars a day, Monday 8 to Tuesday 16 January.
// Finer bars begin with the last day; the exchange's daily bars end with the first week.
bool intraday_rows() {
    std::vector<Bar> chart;
    for (auto d = date(1, 8); d <= date(1, 16); ++d) {
        const auto weekday = (d % 7 + 11) % 7;
        if (weekday == 0 || weekday == 6) continue;
        for (int k = 0; k < 13; ++k) {
            const double price = 100.0 + static_cast<double>(chart.size());
            chart.push_back({price, price, price, price, 6, d * day + opening + k * 30 * minute});
        }
    }
    const auto finer = finer_bars(chart, 6, 5, [](std::size_t i) { return i >= 78; });
    bool ok = matches("chart of 30 minutes", chart, "30", finer, "5",
                      {{"D", {12, 25, 38, 51, 64, 77, 90}, 91}, {"W", {64}, 91}});

    std::vector<Bar> days;
    for (std::size_t i = 0; i < 65; i += 13) {
        const double open = chart[i].open, close = chart[i + 12].close;
        days.push_back({open, close, open, close, 78, chart[i].timestamp});
    }
    ok &= matches("daily bars to Friday", chart, "30", {}, "", {{"W", {64}, 91}}, days);
    return ok;
}

}  // namespace

int main() {
    bool ok = daily_rows();
    ok &= intraday_rows();
    return ok ? 0 : 1;
}
