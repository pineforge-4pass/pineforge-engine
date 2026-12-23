// "1D" and "D" name one timeframe, and so do "1W" and "W", "1M" and "M", "1S" and "S". Whichever
// text the bars and the chart are handed in with, a script reads the same bars, the same times
// and the same values from a request with lookahead. The first bar of a week or a month stands
// for the whole of it, whatever day it carries. The prices are made up.
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp day = 86'400'000;

Stamp on(int month, int date) { return native_calendar::native_civil_days(2024, month, date) * day; }

bool same(double a, double b) { return (is_na(a) && is_na(b)) || a == b; }

struct Reader final : source::PineStrategyHost {
    struct Row {
        Stamp opens, closes;    // time and time_close of the chart bar.
        double stated, chosen;  // The longer period's close, by a fixed request and by one made during the run.
        bool operator==(const Row& row) const {
            return opens == row.opens && closes == row.closes && same(stated, row.stated)
                && same(chosen, row.chosen);
        }
    };
    std::vector<Row> rows;

    explicit Reader(std::string longer) : longer_(std::move(longer)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, longer_, input_tf_, /*lookahead_on=*/true, /*gaps_on=*/false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { stated_ = bar.close; }
    void on_source_bar(const Bar& bar) override {
        if (!cursor_) cursor_.emplace(make_runtime_security_cursor(longer_, true, false, false));
        const auto index = static_cast<std::uint64_t>(rows.size());
        cursor_->feed({bar, index, index + 1}, [&](const Bar& requested, bool) {
            chosen_ = requested.close;
        }, [] {});
        rows.push_back({bar.timestamp, time_close(), stated_, chosen_});
    }

private:
    std::string longer_;
    double stated_ = na<double>(), chosen_ = na<double>();
    std::optional<source::PineRuntimeSecurityCursor> cursor_;
};

struct Unit {
    const char* bare;
    const char* counted;
    const char* longer;
    std::vector<Stamp> opens;
};

bool failed = false;

void check(bool holds, const std::string& what) {
    if (holds) return;
    std::cerr << "FAIL " << what << '\n';
    failed = true;
}

// The bars of a unit close at 100, 101, 102 and so on.
std::vector<Reader::Row> read(const Unit& unit, const char* bars_text, const char* chart_text) {
    std::vector<Bar> bars;
    for (const Stamp open : unit.opens) {
        const double close = 100 + static_cast<double>(bars.size());
        bars.push_back({close - 1, close + 1, close - 2, close, 10, open});
    }
    Reader reader(unit.longer);
    reader.run(bars.data(), static_cast<int>(bars.size()), bars_text, chart_text);
    check(reader.last_error().empty() && reader.rows.size() == bars.size(),
          std::string("bars of ") + bars_text + " on a chart of " + chart_text + ": "
              + std::to_string(reader.rows.size()) + " bars were read; " + reader.last_error());
    return reader.rows;
}

void check_unit(const Unit& unit) {
    const auto expected = read(unit, unit.bare, unit.bare);
    const std::pair<const char*, const char*> texts[]{
        {unit.counted, unit.bare}, {unit.bare, unit.counted}, {unit.counted, unit.counted}};
    for (const auto& [bars_text, chart_text] : texts) {
        const auto rows = read(unit, bars_text, chart_text);
        for (std::size_t i = 0; i < rows.size() && i < expected.size(); ++i) {
            const auto &got = rows[i], &want = expected[i];
            if (got == want) continue;
            std::cerr << "  bar " << i << ": time " << got.opens << ", closes " << got.closes << ", requests "
                      << got.stated << ' ' << got.chosen << "; expected " << want.opens << ", " << want.closes
                      << ", " << want.stated << ' ' << want.chosen << '\n';
            check(false, std::string("bars of ") + bars_text + " on a chart of " + chart_text
                             + " are not read as those of " + unit.bare + " on " + unit.bare);
            break;
        }
    }
}

// How many chart bars in turn lie in the same longer period, and the close that all of them read.
void check_closes(const Unit& unit, const std::vector<std::pair<int, double>>& periods) {
    const auto rows = read(unit, unit.bare, unit.bare);
    std::size_t bar = 0;
    for (const auto& [count, close] : periods) {
        for (int i = 0; i < count && bar < rows.size(); ++i, ++bar) {
            check(same(rows[bar].stated, close) && same(rows[bar].chosen, close),
                  std::string(unit.bare) + " bar " + std::to_string(bar) + " reads "
                      + std::to_string(rows[bar].stated) + " and " + std::to_string(rows[bar].chosen) + ", its "
                      + unit.longer + " closes at " + std::to_string(close));
        }
    }
    check(bar == rows.size(), std::string(unit.bare) + ": the longer periods hold " + std::to_string(bar) + " bars");
}

} // namespace

int main() {
    // Four weeks from Monday, 1 January.
    Unit days{"D", "1D", "W", {}};
    for (int i = 0; i < 28; ++i) days.opens.push_back(on(1, 1) + i * day);
    // A week and a month carry the first day that trades: New Year's Day is a Monday, and 1 June is a Saturday.
    Unit weeks{"W", "1W", "M", {on(1, 2)}};
    for (Stamp monday = on(1, 8); monday <= on(3, 25); monday += 7 * day) weeks.opens.push_back(monday);
    Unit months{"M", "1M", "3M", {on(1, 2), on(2, 1), on(3, 1), on(4, 1), on(5, 1), on(6, 3)}};
    Unit seconds{"S", "1S", "5S", {}};
    for (int i = 0; i < 20; ++i) seconds.opens.push_back(on(1, 2) + i * 1000);

    // Each day reads the last close of its week from the week's first day on.
    const auto rows = read(days, "D", "D");
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const double close = 106 + static_cast<double>(i / 7 * 7);
        check(rows[i] == Reader::Row{days.opens[i], days.opens[i] + day, close, close},
              "day " + std::to_string(i) + " reads " + std::to_string(rows[i].stated) + " and "
                  + std::to_string(rows[i].chosen) + ", its week closes at " + std::to_string(close));
    }
    // So does each month with its quarter, although months differ in length.
    const auto by_month = read(months, "M", "M");
    for (std::size_t i = 0; i < by_month.size(); ++i) {
        const double close = 102 + static_cast<double>(i / 3 * 3);
        check(by_month[i].stated == close && by_month[i].chosen == close,
              "month " + std::to_string(i) + " reads " + std::to_string(by_month[i].stated) + " and "
                  + std::to_string(by_month[i].chosen) + ", its quarter closes at " + std::to_string(close));
    }
    // The first week is that of the 1st, whatever day it carries, so January is whole. A week lies in
    // the month in which it opens: five in January, four in February and four in March.
    check_closes(weeks, {{5, 104}, {4, 108}, {4, 112}});
    // Weeks from 8 January lack the first one of that month, and days from the 15th lack its first
    // half. Requests begin with the next whole month.
    Unit later_weeks{"W", "1W", "M", {weeks.opens.begin() + 1, weeks.opens.end()}};
    check_closes(later_weeks, {{4, na<double>()}, {4, 107}, {4, 111}});
    Unit later_days{"D", "1D", "M", {}};
    for (Stamp open = on(1, 15); open <= on(2, 29); open += day) later_days.opens.push_back(open);
    check_closes(later_days, {{17, na<double>()}, {29, 145}});
    for (const Unit* unit : {&days, &weeks, &months, &seconds}) check_unit(*unit);

    if (!failed) std::cout << "test_timeframe_two_texts: ok\n";
    return failed ? 1 : 0;
}
