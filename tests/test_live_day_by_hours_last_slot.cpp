#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

// Trading days that begin with the evening before, by the market's hours and without a
// list. The chart's bars don't fill the day evenly, so its last bar is short, and a
// requested day ends with that bar. On the bar before it no next bar is known in a live
// run, nor at the end of the bars. That doesn't mean that none comes. Only a known next
// bar shows that the short one is missing, also when that next bar opens after the close
// and belongs to no day. One bar alone at the close is the print there and ends the day.
// The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp evening = 900 * minute, night_end = 1740 * minute, morning = 525 * minute;
constexpr Stamp tuesday = native_calendar::native_civil_days(2001, 6, 5);
constexpr int trading_days = 9;  // to the Friday of the next week

struct Form {
    const char *hours, *chart;
    Stamp step, closes;  // the length of a bar and the day's end

    // The day's last bar opens here, less than its own length before the end.
    Stamp last() const { return morning + (closes - morning - 1) / step * step; }
};
constexpr Form forms[]{{"1500-0500,0845-1320", "15", 15 * minute, 800 * minute},
                       {"1500-0500,0845-1345", "45", 45 * minute, 825 * minute},
                       {"1500-0500,0845-1345", "120", 120 * minute, 825 * minute},
                       {"1500-0500,0845-1345", "240", 240 * minute, 825 * minute},
                       {"1500-0500,0845-1345:23456", "120", 120 * minute, 825 * minute}};

// The day is requested before the run, by the script, and by the script with gaps.
constexpr std::size_t request_count = 3, with_gaps = 2;

// What a request has at the end of a chart bar: its complete days and the last one.
struct Held {
    int count = 0;
    Bar bar{};

    void take(const Bar& complete) {
        ++count;
        bar = complete;
    }
    bool operator==(const Held& other) const {
        const auto &a = bar, &b = other.bar;
        return count == other.count && a.open == b.open && a.high == b.high && a.low == b.low
            && a.close == b.close && a.volume == b.volume;
    }
};

class Chart final : public source::PineStrategyHost {
public:
    explicit Chart(const std::vector<Bar>& bars) : bars_(bars) {}

    std::vector<std::array<Held, request_count>> rows;
    std::vector<Stamp> times;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) held_[0].take(bar);
    }
    void on_source_bar(const Bar& bar) override {
        const auto i = rows.size();
        for (std::size_t k = 1; k < request_count; ++k) {
            auto& cursor = cursors_[k - 1];
            if (!cursor) cursor.emplace(make_runtime_security_cursor("D", false, k == with_gaps, false));
            cursor->feed({bars_[i], i, i + 1}, [&](const Bar& asked, bool complete) {
                if (complete) held_[k].take(asked);
            }, [] {});
        }
        rows.push_back(held_);
        times.push_back(bar.timestamp);
    }

    const std::vector<Bar>& bars_;
    std::array<std::optional<source::PineRuntimeSecurityCursor>, request_count - 1> cursors_;
    std::array<Held, request_count> held_{};
};

struct Input {
    Bar bar;
    int date;           // the number of its trading day
    bool last, counts;  // the day's last bar; false for a bar after the close
};

// What the days before the last one also have: the print, one bar that opens at the close, or
// late trading, that bar and another one five minutes later.
enum class Behind { nothing, print, late };

// The last trading day has no last bar. Neither has `without`.
std::vector<Input> inputs_of(const Form& form, int without, Behind behind) {
    const auto price = [](std::size_t i) { return 100 + static_cast<double>(i * 37 % 101) / 4; };
    std::vector<Input> inputs;
    const auto add = [&](Stamp time, int date, bool last, bool counts) {
        const auto i = inputs.size();
        const double open = price(i), close = price(i + 1);
        inputs.push_back({{open, std::max(open, close) + 0.5, std::min(open, close) - 0.5, close,
                           static_cast<double>(1 + i % 7), time}, date, last, counts});
    };
    // Nothing trades on the weekend: Monday begins on Friday evening.
    const auto midnight = [](int date) { return (tuesday + date + (date > 3 ? 2 : 0)) * day; };
    for (int date = 0; date < trading_days; ++date) {
        for (auto time = evening; time < night_end; time += form.step)
            add(midnight(date - 1) + time, date, false, true);
        const bool ends = date + 1 != trading_days, print = ends && behind == Behind::print;
        for (auto time = morning; time < form.closes; time += form.step)
            if (time != form.last() || (date != without && ends))
                add(midnight(date) + time, date, time == form.last() && !print, true);
        if (ends && behind != Behind::nothing) add(midnight(date) + form.closes, date, print, print);
        if (ends && behind == Behind::late) add(midnight(date) + form.closes + 5 * minute, date, false, false);
    }
    return inputs;
}

std::vector<Held> expected_rows(const std::vector<Input>& inputs) {
    std::vector<Held> rows;
    Held held;
    std::optional<Bar> open;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto& [bar, date, last, counts] = inputs[i];
        if (counts) {
            if (open) {
                open->high = std::max(open->high, bar.high);
                open->low = std::min(open->low, bar.low);
                open->close = bar.close;
                open->volume += bar.volume;
            } else {
                open = bar;
            }
            auto next = i + 1;
            while (next < inputs.size() && !inputs[next].counts) ++next;
            if (last || (next < inputs.size() && inputs[next].date != date)) {
                held.take(*open);
                open.reset();
            }
        }
        rows.push_back(held);
    }
    return rows;
}

// The first `known` bars at once and the others live.
bool check(const Form& form, const char* run, const std::vector<Input>& inputs, std::size_t known) {
    std::vector<Bar> bars;
    for (const auto& input : inputs) bars.push_back(input.bar);
    Chart chart(bars);
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(form.hours);
    bool ok = true;
    if (known == bars.size()) {
        chart.run(bars.data(), static_cast<int>(known), form.chart, form.chart);
        ok = !chart.last_run_status();
    } else {
        ok = chart.stream_begin(bars.data(), static_cast<int>(known), form.chart, form.chart);
        for (auto i = known; ok && i < bars.size(); ++i) ok = chart.stream_push_bar(bars[i]);
        ok = ok && chart.stream_end(false);
    }
    const auto expected = expected_rows(inputs);
    if (!ok || !chart.last_error().empty() || chart.rows.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << form.hours << ", " << form.chart << " minutes, " << run << ": expected "
                  << expected.size() << " chart bars without an error, got " << chart.rows.size() << ", '"
                  << chart.last_error() << "'\n";
        return false;
    }
    for (std::size_t k = 0; k < request_count; ++k) {
        std::size_t i = 0;
        while (i < expected.size() && chart.rows[i][k] == expected[i]) ++i;
        if (i == expected.size()) continue;
        const auto &want = expected[i], &got = chart.rows[i][k];
        std::cerr << "FAIL " << form.hours << ", " << form.chart << " minutes, " << run << ", request " << k
                  << ": first on the chart bar of " << chart.times[i] << ": expected " << want.count
                  << " complete days, the last with close " << want.bar.close << " and volume " << want.bar.volume
                  << ", got " << got.count << ", " << got.bar.close << " and " << got.bar.volume << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& form : forms) {
        const auto bars = inputs_of(form, -1, Behind::nothing);
        const auto a_day = static_cast<std::size_t>(
            std::count_if(bars.begin(), bars.end(), [](const Input& input) { return input.date == 0; }));
        ok &= check(form, "all bars at once", bars, bars.size());
        ok &= check(form, "live from the second day", bars, a_day);
        ok &= check(form, "live from a day's last bar", bars, 3 * a_day - 1);
        const auto hole = inputs_of(form, 2, Behind::nothing);
        ok &= check(form, "all bars at once, one day without its last bar", hole, hole.size());
        const auto late = inputs_of(form, 2, Behind::late);
        ok &= check(form, "all bars at once, the same with two bars after every close", late, late.size());
        const auto print = inputs_of(form, 2, Behind::print);
        ok &= check(form, "all bars at once, the same with a print at every close", print, print.size());
    }
    return ok ? 0 : 1;
}
