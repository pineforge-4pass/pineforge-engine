#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// "Where a market opens on Sunday evening, a file with days from midnight to midnight has a short day for that Sunday:
// the first hours of Monday's session. In a week or a month it counts with that session, whichever place's midnight
// cuts the days" (docs/pages/mtf.md). So April opens with a Sunday's day where its first weekday is a Monday, and the
// second quarter opens with that day as well. That is so with the exchange's weeks and months beside its days, on a
// chart of hours. These are made of the days on file, and each has the stamp of its first one.
//
// The dates and the prices are made up: the rows count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
// The market trades from 22:00 on the evening before a weekday up to 21:00, by UTC. The 1st of January, of April and of
// July 2024 are Mondays.
constexpr Stamp first = native_calendar::native_civil_days(2024, 1, 1);
constexpr Stamp last = native_calendar::native_civil_days(2024, 10, 31);
constexpr bool weekday(Stamp date) { return (date - first) % 7 < 5; }
constexpr int cuts[]{0, 5};  // the hours at which a file cuts its days

struct Request {
    const char* timeframe;
    int months;
    bool ahead;  // with lookahead
};
constexpr Request asked[]{{"1M", 1, true}, {"2M", 2, true},  {"3M", 3, true},
                          {"1M", 1, false}, {"2M", 2, false}, {"3M", 3, false}};

struct Row {
    Bar bar;
    Stamp date;  // the trading date
};
std::vector<Row> rows_of() {
    std::vector<Row> rows;
    for (Stamp date = first; date <= last; ++date)
        for (Stamp at = date * whole_day - 2 * hour; weekday(date) && at < date * whole_day + 21 * hour; at += hour) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({{price, price, price, price, 1, at}, date});
        }
    return rows;
}

// Bars that hold so many rows, one behind the other.
struct Held {
    std::size_t from, to;  // the first row, and the one behind the last
    Stamp stamp, date;     // the date is that of the first row
};
std::vector<Held> days_on_file(const std::vector<Row>& rows, int cut) {
    std::vector<Held> days;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Stamp stamp = (rows[i].bar.timestamp - cut * hour) / whole_day * whole_day + cut * hour;
        if (days.empty() || days.back().stamp != stamp) days.push_back({i, i, stamp, rows[i].date});
        days.back().to = i + 1;
    }
    return days;
}
template<class Key>
std::vector<Held> joined(const std::vector<Held>& days, const Key& key) {
    std::vector<Held> bars;
    for (const Held& day : days) {
        if (bars.empty() || key(bars.back().date) != key(day.date)) bars.push_back(day);
        bars.back().to = day.to;
    }
    return bars;
}
Stamp week_of(Stamp date) { return (date - first) / 7; }
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month - 1; }

using Shown = std::pair<double, double>;  // the opening and the close; zeros for nothing

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<Shown>> reads;

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("2200-2100");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (complete || asked[i].ahead) now_[i] = {bar.open, bar.close};
    }
    void on_source_bar(const Bar&) override { reads.push_back(now_); }

    std::vector<Shown> now_ = std::vector<Shown>(std::size(asked));
};

bool check(int cut) {
    const auto rows = rows_of();
    const auto days = days_on_file(rows, cut);
    std::vector<Bar> chart;
    for (const Row& row : rows) chart.push_back(row.bar);
    Script script;
    const auto take = [&](const char* timeframe, const std::vector<Held>& bars) {
        std::vector<Bar> filed;
        for (const Held& bar : bars) {
            const double open = rows[bar.from].bar.open, close = rows[bar.to - 1].bar.close;
            filed.push_back({open, close, open, close, static_cast<double>(bar.to - bar.from), bar.stamp});
        }
        return script.set_native_security_feed(timeframe, filed.data(), static_cast<int>(filed.size()));
    };
    if (take("1D", days) && take("1W", joined(days, week_of)) && take("1M", joined(days, month_of)))
        script.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    const auto name = "days, weeks and months cut at " + std::to_string(cut) + ":00 UTC";
    if (!script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < std::size(asked); ++i) {
        const auto [timeframe, months, ahead] = asked[i];
        auto bars = joined(days, [length = months](Stamp date) { return month_of(date) / length; });
        // The data end inside the last one, or with it. Nothing tells which.
        const auto compared = bars.back().from;
        bars.pop_back();
        std::size_t wrong = 0;
        for (std::size_t row = 0; row < compared; ++row) {
            Shown want{};
            for (const Held& bar : bars)
                if (ahead ? bar.from <= row : bar.to <= row + 1)
                    want = {rows[bar.from].bar.open, rows[bar.to - 1].bar.close};
            const auto got = script.reads[row][i];
            if (got == want || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << timeframe << "\" " << (ahead ? "with" : "without")
                      << " lookahead, chart bar " << row + 1 << ": expected the rows " << want.first << " to "
                      << want.second << ", got " << got.first << " to " << got.second;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << compared << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int cut : cuts) ok &= check(cut);
    return ok ? 0 : 1;
}
