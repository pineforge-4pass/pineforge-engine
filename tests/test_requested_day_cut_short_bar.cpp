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

// A requested day ends on the last chart bar that opens in it, however short that bar is.
// The next day can open before the bar's usual length is over: on a chart of four hours
// when a day ends at 13:45 and the next one begins at 15:00, and round the clock on every
// chart whose bars don't divide the day evenly. A closing price belongs to the day, inside
// that bar and as a chart bar of its own at the close. All bars are given at once. The dates
// and prices are made up.
// expectation corrected: out of the day -> in it, for the chart bar at the close, because "a
// bar that opens exactly at the usual close is the print there if no other bar follows it
// before the next session. It belongs to the day that ends" (docs/pages/mtf.md). Version
// 1.16.0 had it so.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp first = native_calendar::native_civil_days(2001, 5, 30), last = first + 6;  // Wednesday to Tuesday
constexpr Stamp june = native_calendar::native_civil_days(2001, 6, 1);                      // a Friday

const std::string always = "24x7", night = "1500-0500,0845-1345", by_day = "0930-1600";

struct Form {
    std::string hours;
    const char *input, *chart;
    int step, width;     // the minutes of an input bar and of a chart bar
    bool closing_price;  // one more input at the close of every day

    bool finer() const { return step < width; }
};
const Form forms[]{
    {night, "240", "240", 240, 240, false},  {night, "15", "240", 15, 240, false},
    {always, "7", "7", 7, 7, false},         {always, "1", "7", 1, 7, false},
    {always, "300", "300", 300, 300, false}, {always, "60", "300", 60, 300, false},
    {night, "15", "240", 15, 240, true},     {by_day, "60", "60", 60, 60, true}};

// The last request is made by the script while it runs, on a chart of the input bars.
constexpr const char* requests[]{"D", "W", "M", "D"};
constexpr std::size_t request_count = std::size(requests), by_the_script = 3;

// A closing price isn't in every week and month, so those are compared without one.
bool compared(const Form& form, std::size_t k) {
    return k == by_the_script ? !form.finer() : k == 0 || !form.closing_price;
}

// What a request has at the end of a chart bar: its complete bars and the last one. Their
// times are left out, because a list of trading days also names the days before the first bar.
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
using Row = std::array<Held, request_count>;

class Chart final : public source::PineStrategyHost {
public:
    explicit Chart(const std::vector<Bar>& bars) : bars_(bars) {}

    std::vector<Row> rows;
    std::vector<Stamp> times;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < by_the_script; ++i)
            register_security_eval(static_cast<int>(i), requests[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) held_[static_cast<std::size_t>(id)].take(bar);
    }
    void on_source_bar(const Bar& bar) override {
        if (input_tf_ == script_tf_) {
            const auto i = rows.size();
            if (!cursor_) cursor_.emplace(make_runtime_security_cursor("D", false, false, false));
            cursor_->feed({bars_[i], i, i + 1}, [&](const Bar& asked, bool complete) {
                if (complete) held_[by_the_script].take(asked);
            }, [] {});
        }
        rows.push_back(held_);
        times.push_back(bar.timestamp);
    }

    const std::vector<Bar>& bars_;
    std::optional<source::PineRuntimeSecurityCursor> cursor_;
    Row held_{};
};

// The trading time of a date: each piece's opening and its length in minutes. An evening
// belongs to the next date with trading.
std::vector<std::pair<Stamp, int>> pieces(const std::string& hours, Stamp date) {
    if (hours == always) return {{date * day, 1440}};
    const auto weekday = (date + 3) % 7;  // Monday is 0
    if (weekday > 4) return {};
    if (hours == by_day) return {{date * day + 570 * minute, 390}};
    const auto before = date - (weekday == 0 ? 3 : 1);
    return {{before * day + 900 * minute, 840}, {date * day + 525 * minute, 300}};
}

struct Input {
    Bar bar;
    Stamp date, chart;  // its trading date and the opening of its chart bar
};

std::vector<Input> inputs_of(const Form& form) {
    const auto price = [](std::size_t i) { return 100 + static_cast<double>(i * 37 % 101) / 4; };
    std::vector<Input> inputs;
    const auto add = [&](Stamp date, Stamp chart, Stamp time) {
        const auto i = inputs.size();
        const double open = price(i), close = price(i + 1);
        inputs.push_back({{open, std::max(open, close) + 0.5, std::min(open, close) - 0.5, close,
                           static_cast<double>(1 + i % 7), time}, date, chart});
    };
    for (auto date = first; date <= last; ++date) {
        Stamp close = 0;
        for (const auto& [opens, length] : pieces(form.hours, date)) {
            for (int at = 0; at < length; at += form.step)
                add(date, opens + at / form.width * form.width * minute, opens + at * minute);
            close = opens + length * minute;
        }
        if (form.closing_price && close) add(date, form.finer() ? inputs.back().chart : close, close);
    }
    // A short chart bar made of finer ones is calculated with the bar after it.
    if (form.finer()) {
        const auto next = pieces(form.hours, last + 1).front().first;
        add(last + 1, next, next);
    }
    return inputs;
}

// The day, week or month of a trading date.
Stamp period(const std::string& request, Stamp date) {
    return request == "W" ? (date + 3) / 7 : request == "M" ? Stamp{date >= june} : date;
}

std::vector<Row> expected_rows(const std::vector<Input>& inputs, const Form& form) {
    std::vector<Row> rows;
    Row held{};
    std::array<std::optional<Bar>, request_count> open;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto& [bar, date, chart] = inputs[i];
        const auto next = i + 1;
        for (std::size_t k = 0; k < request_count; ++k) {
            auto& merged = open[k];
            if (merged) {
                merged->high = std::max(merged->high, bar.high);
                merged->low = std::min(merged->low, bar.low);
                merged->close = bar.close;
                merged->volume += bar.volume;
            } else {
                merged = bar;
            }
            // Behind the last bar only the day is over.
            const std::string request = requests[k];
            if (next < inputs.size() ? period(request, inputs[next].date) == period(request, date) : request != "D")
                continue;
            held[k].take(*merged);
            merged.reset();
        }
        // A chart bar has what its last input left. One made of finer bars stays open at the end.
        if (i + 1 < inputs.size() ? inputs[i + 1].chart != chart : !form.finer()) rows.push_back(held);
    }
    return rows;
}

bool check(const Form& form, bool listed) {
    const auto inputs = inputs_of(form);
    std::vector<Bar> bars;
    for (const auto& input : inputs) bars.push_back(input.bar);
    Chart chart(bars);
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(form.hours);
    // The data begin before the bars, so the first week and month count.
    chart.set_syminfo_metadata("security_range_start_ms", static_cast<double>((first - 40) * day));
    bool ok = true;
    if (listed) {
        std::vector<std::pair<Stamp, Stamp>> list;
        for (auto date = first - 31; date <= last + 31; ++date) {
            const auto trading = pieces(form.hours, date);
            if (!trading.empty())
                list.emplace_back(trading.front().first, trading.back().first + trading.back().second * minute);
        }
        ok = chart.set_symbol_calendar(list);
    }
    chart.run(bars.data(), static_cast<int>(bars.size()), form.input, form.chart);
    const auto expected = expected_rows(inputs, form);
    const char* days = listed ? "days by a list" : "days by the hours";
    if (!ok || chart.last_run_status() || !chart.last_error().empty() || chart.rows.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << form.hours << ", " << form.chart << " minutes from " << form.input << ", "
                  << days << ": expected " << expected.size() << " chart bars without an error, got "
                  << chart.rows.size() << ", '" << chart.last_error() << "'\n";
        return false;
    }
    for (std::size_t k = 0; k < request_count; ++k) {
        std::size_t i = 0;
        while (i < expected.size() && chart.rows[i][k] == expected[i][k]) ++i;
        if (i == expected.size() || !compared(form, k)) continue;
        const auto &want = expected[i][k], &got = chart.rows[i][k];
        std::cerr << "FAIL " << form.hours << ", " << form.chart << " minutes from " << form.input << ", " << days
                  << (form.closing_price ? ", with a closing price" : "") << ", request " << k << " of " << requests[k]
                  << ": first on the chart bar of " << chart.times[i] << ": expected " << want.count
                  << " complete, the last with close " << want.bar.close << " and volume " << want.bar.volume
                  << ", got " << got.count << ", " << got.bar.close << " and " << got.bar.volume << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& form : forms)
        for (const bool listed : {false, true}) ok &= check(form, listed);
    return ok ? 0 : 1;
}
