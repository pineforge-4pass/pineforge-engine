#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A live run doesn't know the row to come. Told a day off, it asks the hours and the list for the next one that is due,
// and so whether a requested bar is over. The text of the hours can have the night behind the day part, as in
// 0845-1345,1500-0500. A day off is told by the date of its day part all the same, and its night is the one in front of
// that: "A part over midnight ends on its trading date, wherever it stands in the text" (docs/pages/native-engine.md,
// "Session strings"). On each chart bar a live run reads what the run over history reads there, which has all of the
// rows. The text with the night first is the control. The hours, the dates and the prices are made up.
//
// expectation corrected: a day off is told by the date on which the night behind it closes, and has no rows of that
// night -> by the date of its day part, and none of the night in front of it, because of that sentence. With it goes
// the question for a day off that was told by the other one of these two dates: there is only one now.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

constexpr Stamp first = on(8, 5), live_from = on(8, 21), last = on(9, 20);  // a Monday, a Wednesday and a Friday

struct Off {
    const char* name;
    Stamp date;
};
constexpr Off days_off[]{{"Monday", on(9, 2)}, {"Wednesday", on(9, 4)}, {"Friday", on(9, 6)}};

struct Hours {
    const char* text;
    std::vector<std::pair<int, int>> day, night;  // in minutes of the date on which they open
};
const std::vector<Hours> ways{
    {"0845-1345,1500-0500", {{525, 825}}, {{900, 1740}}},
    {"0845-1345,1500-0500:23456", {{525, 825}}, {{900, 1740}}},
    {"0845-1345U1500-0500:23456", {{525, 825}}, {{900, 1740}}},
    {"0915-1200,1300-1630,1715-0300", {{555, 720}, {780, 990}}, {{1035, 1620}}},
    {"0900-1015,1030-1130,1330-1500,2100-0230", {{540, 615}, {630, 690}, {810, 900}}, {{1260, 1590}}},
    {"1500-0500,0845-1345:23456", {{525, 825}}, {{900, 1740}}},  // the control
};

constexpr std::array<const char*, 5> requests{"1D", "2D", "3D", "1W", "2W"};

struct Read {
    Stamp bar;
    std::array<double, requests.size()> closes;  // of the last whole requested bars
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Read> reads;  // by chart bar

    explicit Script(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t site = 0; site < requests.size(); ++site)
            register_security_eval(static_cast<int>(site), requests[site], input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) shown_[static_cast<std::size_t>(site)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.timestamp, shown_}); }

    std::array<double, requests.size()> shown_{};
};

std::int32_t number(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

// A time as the month, the date and the clock, such as 9-5/0445.
std::string when(Stamp time) {
    const auto date = native_calendar::native_civil_date(time / (1440 * minute));
    const auto of_day = time / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + '/'
        + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}

bool check(const Hours& hours, const Off& off, const char* chart) {
    std::vector<Bar> rows;  // of 15 minutes, each with its number for a price
    std::size_t known = 0;
    Stamp before = first - 3;
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 5) continue;
        if (date == live_from) known = rows.size();
        const auto trade = [&](Stamp opens_on, const std::vector<std::pair<int, int>>& parts) {
            for (const auto& part : parts)
                for (int at = part.first; at < part.second && date != off.date; at += 15) {
                    const auto price = static_cast<double>(rows.size() + 1);
                    rows.push_back({price, price, price, price, 1, (opens_on * 1440 + at) * minute});
                }
        };
        trade(before, hours.night);  // Monday's lies on Friday's evening
        trade(date, hours.day);
        before = date;
    }

    const auto name = std::string(hours.text) + ", a " + off.name + " off, a chart of " + chart;
    Script history(hours.text), live(hours.text);
    bool taken = history.add_session_holiday(number(off.date)) && live.add_session_holiday(number(off.date));
    history.run(rows.data(), static_cast<int>(rows.size()), "15", chart);
    taken = taken && !history.last_run_status()
        && live.stream_begin(rows.data(), static_cast<int>(known), "15", chart);
    for (auto row = known; taken && row < rows.size(); ++row) taken = live.stream_push_bar(rows[row]);
    taken = taken && live.stream_end(false);
    // The run over history can show the last bar, in which the data end.
    const auto bars = live.reads.size();
    if (!taken || bars < 30 || (history.reads.size() != bars && history.reads.size() != bars + 1)) {
        std::cerr << "NOT COMPARED " << name << ": " << history.reads.size() << " chart bars over history, '"
                  << history.last_error() << "', and " << bars << " live, '" << live.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t site = 0; site < requests.size(); ++site) {
        std::size_t wrong = 0, bar = 0;
        for (std::size_t i = 0; i < bars; ++i)
            if (history.reads[i].bar != live.reads[i].bar
                || history.reads[i].closes[site] != live.reads[i].closes[site])
                if (!wrong++) bar = i;
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", a request for " << requests[site] << ": " << wrong
                  << " chart bars, the first is that of " << when(history.reads[bar].bar) << ": over history the close "
                  << history.reads[bar].closes[site] << ", live " << live.reads[bar].closes[site] << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& hours : ways)
        for (const auto& off : days_off)
            for (const char* chart : {"15", "1D"}) ok &= check(hours, off, chart);
    return ok ? 0 : 1;
}
