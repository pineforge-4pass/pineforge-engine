#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A week holds the bars of a weekend date on which the market trades (docs/pages/mtf.md) and ends
// with them, also where the Friday before has hours of its own. It doesn't end with the close of
// that short day, neither for a request that is written in the script nor for one that the script
// makes while it runs. As recorded on TradingView, the week of Sunday, 1 February 2026,
// ends with that Sunday (test_calendar_bucket_closes_once.cpp). The hours and the short Friday
// before it are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t hour = 3'600'000;
constexpr std::int64_t new_year = 1'767'225'600'000;  // 2026-01-01 00:00 UTC, a Thursday

// Rows of an hour on each trading date from Monday, 19 January, to Monday, 9 February, by the
// date's number in the year: three a day, and one on Friday the 30th.
std::vector<Bar> all_rows() {
    std::vector<Bar> rows;
    for (int date = 19; date <= 40; ++date) {
        const int weekday = (date + 2) % 7;  // Monday is 0
        if ((weekday >= 5 && date != 32) || date == 26) continue;  // Monday the 26th is a holiday
        for (int at = 9; at < (date == 30 ? 10 : 12); ++at)
            rows.push_back({100, 100, 100, 100, 1, new_year + ((date - 1) * 24 + at) * hour});
    }
    return rows;
}

// A week shows from this chart bar on.
struct Shown {
    std::int64_t date, at;  // the date's number in the year, and the hour at which the bar opens
    double rows;            // in the week
};
bool operator==(const Shown& a, const Shown& b) {
    return a.date == b.date && a.at == b.at && a.rows == b.rows;
}

constexpr const char* forms[]{"written in the script", "made while it runs"};

class Host final : public source::PineStrategyHost {
public:
    Host(const std::vector<Bar>& input, const char* hours) : rows_(input) {
        set_syminfo_type("index");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }
    std::array<std::vector<Shown>, 2> weeks;  // by form

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& week, bool complete) override {
        if (complete) latest_[0] = week.volume;
    }
    void on_source_bar(const Bar& bar) override {
        if (!made_) made_.emplace(make_runtime_security_cursor("1W", false, false, false));
        // As in a compiled script, the request takes the rows up to the chart bar's end.
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_)
            made_->feed({rows_[fed_], fed_, fed_ + 1},
                        [&](const Bar& week, bool complete) { if (complete) latest_[1] = week.volume; }, [] {});
        const auto hours = (bar.timestamp - new_year) / hour;
        for (std::size_t i = 0; i < weeks.size(); ++i)
            if (latest_[i] != (weeks[i].empty() ? 0 : weeks[i].back().rows))
                weeks[i].push_back({hours / 24 + 1, hours % 24, latest_[i]});
    }

    const std::vector<Bar>& rows_;
    std::optional<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    std::array<double, 2> latest_{};
};

void print(const std::vector<Shown>& weeks) {
    for (const auto& week : weeks)
        std::cerr << " | " << week.rows << " rows on day " << week.date << " of the year at " << week.at << ":00";
}

bool holds(const char* chart, const char* hours) {
    const auto rows = all_rows();
    Host host(rows, hours);
    const bool taken = host.add_session_correction(20260130, "0900-1000");
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    if (!taken || host.last_run_status() || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED [chart " << chart << ", hours " << hours << "]: expected a run without an "
                  << "error, got '" << host.last_error() << "'\n";
        return false;
    }
    // The last chart bar of Friday the 23rd, of Sunday, 1 February, and of Friday the 6th.
    const int last = std::string(chart) == "1D" ? 9 : 11;
    const std::vector<Shown> expected{{23, last, 15}, {32, last, 13}, {37, last, 15}};
    bool ok = true;
    for (std::size_t i = 0; i < host.weeks.size(); ++i) {
        if (host.weeks[i] == expected) continue;
        ok = false;
        std::cerr << "FAIL [a week " << forms[i] << ", chart " << chart << ", hours " << hours << "]: expected";
        print(expected);
        std::cerr << ", got";
        print(host.weeks[i]);
        std::cerr << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* chart : {"60", "120", "1D"})
        for (const char* hours : {"0900-1200", "0900-1200:23456"}) ok = holds(chart, hours) && ok;
    return ok ? 0 : 1;
}
