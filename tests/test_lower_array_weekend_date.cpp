#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A market can trade on a weekend date that its hours leave out. The date is "a day like the
// others" then, and "its week and month hold its bars" (docs/pages/mtf.md). So an array on a chart
// of weeks or months has that day, or the week that it ends, in the chart bar that holds its bars,
// also as the last element. It says the same whether the array is written in the script or made
// while the script runs, and whether the run joins the chart from the rows or gets them beside it.
// As recorded on TradingView, the week of Sunday, 1 February 2026, ends with that
// Sunday (test_calendar_bucket_closes_once.cpp). The hours, the prices and the Saturday are made up.

namespace {
using namespace pineforge;
using Array = std::vector<double>;

constexpr std::int64_t hour = 3'600'000;
constexpr std::int64_t new_year = 1'767'225'600'000;  // 2026-01-01 00:00 UTC, a Thursday

// Three rows of an hour on each trading date from Monday, 19 January, to Monday, 9 February. The
// last one closes at the date's number in the year, so an element reads as its last date.
std::vector<Bar> rows_with(int weekend) {
    std::vector<Bar> rows;
    for (int date = 19; date <= 40; ++date) {
        const int weekday = (date + 2) % 7;  // Monday is 0
        if ((weekday >= 5 && date != weekend) || date == 26) continue;  // Monday the 26th is a holiday
        for (int at = 9; at < 12; ++at) {
            const double price = at == 11 ? date : 1;
            rows.push_back({price, price, price, price, 1, new_year + ((date - 1) * 24 + at) * hour});
        }
    }
    return rows;
}

// The chart's own bars of weeks or months over these rows, each stamped with its first one.
std::vector<Bar> chart_over(const std::vector<Bar>& rows, bool weeks) {
    std::vector<Bar> bars;
    std::int64_t before = 0;
    for (const Bar& row : rows) {
        const auto date = (row.timestamp - new_year) / (24 * hour) + 1;
        const std::int64_t period = weeks ? (date + 2) / 7 : date > 31 ? 2 : 1;
        if (period != before) {
            bars.push_back(row);
        } else {
            Bar& bar = bars.back();
            bar.high = std::max(bar.high, row.high);
            bar.low = std::min(bar.low, row.low);
            bar.close = row.close;
            bar.volume += row.volume;
        }
        before = period;
    }
    return bars;
}

constexpr const char* forms[]{"written in the script", "made while it runs"};

class Host final : public source::PineStrategyHost {
public:
    Host(const char* element, const char* hours) : element_(element) {
        set_syminfo_type("index");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }
    std::array<std::vector<Array>, 2> reads;  // by form and chart bar

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, element_, input_tf_);
    }
    void clear_security(int) override { now_[0].clear(); }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (security_lower_tf_sub_bar_index(id) == 0) now_[0].clear();
        now_[0].push_back(bar.close);
    }
    void on_source_bar(const Bar&) override {
        if (!made_) made_.emplace(make_runtime_security_cursor(element_, false, false, true));
        // As in a compiled script, the array takes the rows up to the chart bar's end.
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_)
            made_->feed({runtime_contexts().row(fed_).value(), fed_, fed_ + 1},
                        [&](const Bar& bar, bool complete) { if (complete) now_[1].push_back(bar.close); },
                        [&] { now_[1].clear(); });
        for (std::size_t i = 0; i < reads.size(); ++i) reads[i].push_back(now_[i]);
    }

    const char* const element_;
    std::optional<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    std::array<Array, 2> now_;
};

struct Case {
    const char* name;
    const char* chart;
    const char* element;
    int weekend;                  // the date's number in the year
    std::vector<Array> expected;  // of the chart bars that are over before the rows end
};

void print(const std::vector<Array>& bars) {
    for (const auto& array : bars) {
        std::cerr << " {";
        for (const double date : array) std::cerr << ' ' << date;
        std::cerr << " }";
    }
}

bool holds(const Case& c, const char* hours, bool joined) {
    const auto rows = rows_with(c.weekend);
    const int count = static_cast<int>(rows.size());
    Host host(c.element, hours);
    bool taken = true;
    if (joined) {
        host.run(rows.data(), count, "60", c.chart);
    } else {
        const auto bars = chart_over(rows, c.chart[1] == 'W');
        taken = host.set_aux_security_feed(rows.data(), count, "60");
        if (taken) host.run(bars.data(), static_cast<int>(bars.size()), c.chart, c.chart);
    }
    const auto name = std::string(c.name) + ", chart " + c.chart + (joined ? " joined from" : " beside")
        + " the rows, hours " + hours;
    if (!taken || host.last_run_status() || !host.last_error().empty()
        || host.reads[0].size() < c.expected.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected status 0 and at least " << c.expected.size()
                  << " chart bars, got " << host.last_run_status() << " and " << host.reads[0].size()
                  << ", error='" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < host.reads.size(); ++i) {
        host.reads[i].resize(c.expected.size());
        if (host.reads[i] == c.expected) continue;
        ok = false;
        std::cerr << "FAIL [" << name << ", an array " << forms[i] << "]: expected the dates";
        print(c.expected);
        std::cerr << ", got";
        print(host.reads[i]);
        std::cerr << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    const std::vector<Case> cases = {
        {"days, a Sunday ends its week", "1W", "1D", 32,
         {{19, 20, 21, 22, 23}, {27, 28, 29, 30, 32}, {33, 34, 35, 36, 37}}},
        {"days, a Saturday ends its month", "1M", "1D", 31, {{19, 20, 21, 22, 23, 27, 28, 29, 30, 31}}},
        {"weeks, a Saturday ends its month", "1M", "1W", 31, {{23, 31}}},
    };
    bool ok = true;
    for (const auto& c : cases)
        for (const char* hours : {"0900-1200", "0900-1200:23456"})
            for (const bool joined : {true, false}) ok = holds(c, hours, joined) && ok;
    return ok ? 0 : 1;
}
