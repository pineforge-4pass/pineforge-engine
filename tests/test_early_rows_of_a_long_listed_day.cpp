#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// The list of all trading days joins a day off that trades with the date behind it, as one long day.
// The early bars of that date lie in the pause between the two, and no requested day ends there: it is
// over with the last chart bar of the second date. Until then the day before the day off shows. So on
// a chart that the run joins from shorter bars, for a request known before the run and for one that
// the script makes while it runs. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int early = 480, opens = 570, noon = 780, last = 810, closes = 960;  // 08:00, 09:30, 13:00, 13:30, 16:00
constexpr int step = 5;                                                        // rows of five minutes
constexpr double none = std::numeric_limits<double>::quiet_NaN();

// A time of New York in the week of Monday, 7 January 2030. UTC is five hours ahead.
constexpr Stamp at(int date, int time) {
    return ((native_calendar::native_civil_days(2030, 1, 7) + date) * 1440 + 300 + time) * minute;
}

struct Row {
    int date, time;
    double price;
};

// Every price counts the rows. Thursday is off and trades until 13:00. The rows end at 13:30 on the next
// Monday, where a bar of each chart is over: a last one that isn't is not calculated.
std::vector<Row> rows_of_the_run() {
    std::vector<Row> rows;
    for (const int date : {0, 1, 2, 3, 4, 7})
        for (int time = early; time < (date == 3 ? noon : date == 7 ? last : closes); time += step)
            rows.push_back({date, time, static_cast<double>(rows.size() + 1)});
    return rows;
}

// By chart bar the close of the last day that is over by its end. Thursday's is over with Friday's.
std::vector<double> days_shown(const std::vector<Row>& rows, int width) {
    const auto cell = [&](const Row& row) { return (row.time - opens + 1440) / width; };
    std::vector<double> shown;
    double over = none;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Row& row = rows[i];
        if (i + 1 < rows.size() && rows[i + 1].date == row.date && cell(rows[i + 1]) == cell(row)) continue;
        if (opens - 1440 + (cell(row) + 1) * width >= closes) over = row.price;
        shown.push_back(over);
    }
    return shown;
}

struct Read {
    double known = none, made = none;
};

class Host final : public source::PineStrategyHost {
public:
    std::vector<Read> reads;  // by chart bar

    Host() {
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("0930-1600:23456");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_.known = bar.close;
    }
    void on_source_bar(const Bar&) override {
        if (!made_) made_.emplace(make_runtime_security_cursor("D", false, false, false));
        const auto take = [&](const Bar& bar, bool complete) { if (complete) now_.made = bar.close; };
        const auto begin = [] {};
        // It takes the rows that the run gives this chart bar, and then hears that they are all.
        const auto given = runtime_security_frontier();
        for (auto row = fed_; row < given; ++row)
            made_->feed({runtime_contexts().row(row).value(), row, row + 1}, take, begin);
        made_->feed({{}, given, given, false}, take, begin);
        fed_ = given;
        reads.push_back(now_);
    }

    std::optional<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    Read now_;
};

bool same(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }

bool check(int width) {
    const auto rows = rows_of_the_run();
    const auto expected = days_shown(rows, width);
    std::vector<Bar> bars;
    for (const Row& row : rows)
        bars.push_back({row.price, row.price, row.price, row.price, 1, at(row.date, row.time)});
    const auto chart = std::to_string(width);
    Host host;
    const bool listed = host.set_symbol_calendar({{at(0, opens), at(0, closes)}, {at(1, opens), at(1, closes)},
                                                  {at(2, opens), at(2, closes)}, {at(3, opens), at(4, closes)},
                                                  {at(7, opens), at(7, closes)}});
    if (listed) host.run(bars.data(), static_cast<int>(bars.size()), "5", chart.c_str());
    if (!listed || !host.last_error().empty() || host.reads.size() != expected.size()) {
        std::cerr << "NOT COMPARED, chart of " << width << ": expected " << expected.size()
                  << " chart bars without an error, got " << host.reads.size() << " and '" << host.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    const auto compare = [&](const char* name, double Read::* value) {
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const double got = host.reads[i].*value;
            if (same(got, expected[i])) continue;
            std::cerr << "FAIL, chart of " << width << ", a request " << name << ", chart bar " << i
                      << ": expected the close of the day " << expected[i] << ", got " << got << '\n';
            ok = false;
            return;  // the first one says it
        }
    };
    compare("known before the run", &Read::known);
    compare("made during the run", &Read::made);
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int width : {15, 60, 240}) ok = check(width) && ok;
    if (ok) std::cout << "early rows of a long listed day: the requested day goes on\n";
    return ok ? 0 : 1;
}
