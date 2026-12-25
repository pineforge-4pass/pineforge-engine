#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The chart's bars don't fill the trading day evenly, so the last one is short, and
// the run has a list of its trading days. A request ends a day with that short bar. On
// the bar before it no next bar is known in a live run, nor at the end of the bars. That
// doesn't mean that none comes. A known next bar of a later day doesn't end the day
// there either: where the short one is missing, the day comes with that next bar
// (test_missing_last_chart_bar.cpp). It is the same on a chart whose bars are made of
// finer ones: the day goes on to the last of them. Bars that open on the full hours cut
// across the hours' grid. Each of them ends at its own end all the same, and the last one
// with the day. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp opens = 570 * minute, closes = 960 * minute;  // 09:30 and 16:00, in UTC
constexpr Stamp monday = native_calendar::native_civil_days(2001, 6, 4);
constexpr int friday_2 = 11;  // the Friday of the second week, in days from that Monday

struct Form {
    const char *input, *chart;
    Stamp step, width;    // the length of an input bar and of a chart bar
    Stamp first = opens;  // the day's first input bar opens here

    bool finer() const { return step < width; }
    // The day's last input bar opens here.
    Stamp last() const { return first + (closes - first - 1) / step * step; }
};
constexpr Form forms[]{{"60", "60", 60 * minute, 60 * minute},
                       {"60", "60", 60 * minute, 60 * minute, 600 * minute},  // on the full hours
                       {"240", "240", 240 * minute, 240 * minute},
                       {"15", "60", 15 * minute, 60 * minute},
                       {"15", "240", 15 * minute, 240 * minute}};

// The last two requests are made by the script while it runs, the second one with
// gaps. The others are made before the run.
constexpr const char* requests[]{"D", "W", "240", "D", "D"};
constexpr std::size_t request_count = std::size(requests), before_the_run = 3;

// What a request has at the end of a chart bar: its complete bars and the last one.
struct Held {
    int count = 0;
    Bar bar{};

    void take(const Bar& complete) {
        ++count;
        bar = complete;
    }
    bool operator==(const Held& other) const {
        const auto &a = bar, &b = other.bar;
        return count == other.count && a.timestamp == b.timestamp && a.open == b.open && a.high == b.high
            && a.low == b.low && a.close == b.close && a.volume == b.volume;
    }
};
using Row = std::array<Held, request_count>;

class Chart final : public source::PineStrategyHost {
public:
    explicit Chart(const std::vector<Bar>& bars) : bars_(bars) {}

    std::vector<Row> rows;
    std::vector<Stamp> times;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < before_the_run; ++i)
            register_security_eval(static_cast<int>(i), requests[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) held_[static_cast<std::size_t>(id)].take(bar);
    }
    void on_source_bar(const Bar& bar) override {
        // The script's own requests take the input bars of this chart bar.
        for (const auto end = chart_time_close(); fed_ < bars_.size() && bars_[fed_].timestamp < end; ++fed_) {
            for (auto i = before_the_run; i < request_count; ++i) {
                auto& cursor = cursors_[i - before_the_run];
                const bool gaps = i > before_the_run;
                if (!cursor) cursor.emplace(make_runtime_security_cursor(requests[i], false, gaps, false));
                cursor->feed({bars_[fed_], fed_, fed_ + 1}, [&](const Bar& asked, bool complete) {
                    if (complete) held_[i].take(asked);
                }, [] {});
            }
        }
        rows.push_back(held_);
        times.push_back(bar.timestamp);
    }

    const std::vector<Bar>& bars_;
    std::uint64_t fed_ = 0;
    std::array<std::optional<source::PineRuntimeSecurityCursor>, request_count - before_the_run> cursors_;
    Row held_{};
};

// Two weeks from Monday to Friday. One day has no last bar.
std::vector<Bar> bars_of(const Form& form, int without) {
    const auto price = [](std::size_t i) { return 100 + static_cast<double>(i * 37 % 101) / 4; };
    std::vector<Bar> bars;
    const auto add = [&](Stamp time) {
        const auto i = bars.size();
        const double open = price(i), close = price(i + 1);
        bars.push_back({open, std::max(open, close) + 0.5, std::min(open, close) - 0.5, close,
                        static_cast<double>(1 + i % 7), time});
    };
    for (int date = 0; date <= friday_2; ++date) {
        if (date % 7 > 4) continue;
        for (auto time = form.first; time < closes; time += form.step)
            if (date != without || time != form.last()) add((monday + date) * day + time);
    }
    // One bar behind the last day. The chart bar that it opens stays open.
    if (form.finer()) add((monday + friday_2 + 3) * day + opens);
    return bars;
}

// A requested bar opens with the hours. Its first chart bar can open later.
Stamp opening(const std::string& request, Stamp time) {
    const auto day_opens = time / day * day + opens;
    return request == "240" ? day_opens + (time - day_opens) / (240 * minute) * 240 * minute : day_opens;
}

// Whether a chart bar reaches the end of the requested bar.
bool ends(const std::string& request, const Bar& bar, const Form& form) {
    const auto date = bar.timestamp / day, time = bar.timestamp % day;
    constexpr auto second = opens + 240 * minute;  // the day's second bar of 240 minutes opens here
    if (request == "240" && time < second && time + form.step >= second) return true;
    return time == form.last() && (request != "W" || (date - monday) % 7 == 4);
}

std::vector<Row> expected_rows(const std::vector<Bar>& bars, const Form& form) {
    std::vector<Row> rows(bars.size());
    for (std::size_t k = 0; k < request_count; ++k) {
        Held held;
        std::optional<Bar> open;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto& bar = bars[i];
            // expectation corrected: a day without its short last bar, and its last bar of 240
            // minutes, ended with the bar before -> they end with the next day's first bar,
            // because a missing bar ends no day, as recorded. docs/pages/timeframes.md: "Where the
            // chart's bars stop before that, the value comes with the first bar of the next
            // trading day." The week goes on to its Friday.
            const bool new_day = i > 0 && bar.timestamp / day != bars[i - 1].timestamp / day;
            if (open && new_day && std::string(requests[k]) != "W") {
                held.take(*open);
                open.reset();
            }
            if (open) {
                open->high = std::max(open->high, bar.high);
                open->low = std::min(open->low, bar.low);
                open->close = bar.close;
                open->volume += bar.volume;
            } else {
                open = bar;
                open->timestamp = opening(requests[k], bar.timestamp);
            }
            if (ends(requests[k], bar, form)) {
                held.take(*open);
                open.reset();
            }
            rows[i][k] = held;
        }
    }
    if (!form.finer()) return rows;
    // A chart bar has what its last input bar left. The one that the bars end in stays open.
    std::vector<Row> charts;
    const auto chart = [&](std::size_t i) { return (bars[i].timestamp - opens) / form.width; };
    for (std::size_t i = 0; i + 1 < bars.size(); ++i)
        if (chart(i) != chart(i + 1)) charts.push_back(rows[i]);
    return charts;
}

// The first `known` bars at once and the others live.
bool check(const Form& form, const std::string& run, const std::vector<Bar>& bars, std::size_t known) {
    const auto name = std::string(form.chart) + " minutes from " + form.input
        + ", the day's first bar at minute " + std::to_string(form.first / minute) + ", " + run;
    Chart chart(bars);
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("0930-1600");
    // The list goes on for a week after the bars.
    std::vector<std::pair<Stamp, Stamp>> list;
    for (int date = 0; date <= friday_2 + 7; ++date)
        if (date % 7 < 5) list.emplace_back((monday + date) * day + opens, (monday + date) * day + closes);
    bool ok = chart.set_symbol_calendar(list);
    if (known == bars.size()) {
        chart.run(bars.data(), static_cast<int>(known), form.input, form.chart);
        ok = ok && !chart.last_run_status();
    } else {
        ok = ok && chart.stream_begin(bars.data(), static_cast<int>(known), form.input, form.chart);
        for (auto i = known; ok && i < bars.size(); ++i) ok = chart.stream_push_bar(bars[i]);
        ok = ok && chart.stream_end(false);
    }
    const auto expected = expected_rows(bars, form);
    if (!ok || !chart.last_error().empty() || chart.rows.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << expected.size()
                  << " chart bars without an error, got " << chart.rows.size() << ", '"
                  << chart.last_error() << "'\n";
        return false;
    }
    for (std::size_t k = 0; k < request_count; ++k) {
        std::size_t i = 0;
        while (i < expected.size() && chart.rows[i][k] == expected[i][k]) ++i;
        if (i == expected.size()) continue;
        const auto &want = expected[i][k], &got = chart.rows[i][k];
        std::cerr << "FAIL " << name << ", request " << k << " of " << requests[k]
                  << ": first on the chart bar of " << chart.times[i] << ": expected "
                  << want.count << " complete, the last of " << want.bar.timestamp << " with close " << want.bar.close
                  << ", got " << got.count << ", " << got.bar.timestamp << " and " << got.bar.close << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& form : forms) {
        const auto a_day = static_cast<std::size_t>((form.last() - form.first) / form.step + 1);
        // The bars go on to the end of the last day or, on a chart of its input bars, stop
        // before its last one.
        for (const int without : {-1, friday_2}) {
            if (form.finer() && without == friday_2) continue;
            const std::string stop = without == friday_2 ? ", without the last day's last one" : "";
            const auto bars = bars_of(form, without);
            ok &= check(form, "all bars at once" + stop, bars, bars.size());
            ok &= check(form, "live from the second day" + stop, bars, a_day);
            ok &= check(form, "live from a day's last bar" + stop, bars, 3 * a_day - 1);
        }
        // Without a finer one the chart bar that reaches the close is still there.
        if (form.finer()) continue;
        const auto hole = bars_of(form, 2);
        ok &= check(form, "all bars at once without the first Wednesday's last one", hole, hole.size());
    }
    return ok ? 0 : 1;
}
