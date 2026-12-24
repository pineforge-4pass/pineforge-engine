#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// The rows of a run can be the bars of a request themselves, as months are on a chart of quarters that the run joins
// from them. As recorded on TradingView for shorter requests, a chart bar shows the first of its requested bars with
// lookahead and the last one without it. That holds for a request that the script knows before the run and for one
// that it makes during it, over history and in a live run. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp day_length = 86'400'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }

struct Form {
    const char *rows, *chart;
};
constexpr Form forms[]{{"1M", "3M"}, {"1M", "12M"}, {"3M", "12M"}, {"1W", "2W"}, {"1D", "1W"}, {"1D", "2D"}};

// The date on which each row opens, over two years, and the number of its chart bar. The first Monday of either year
// begins a pair of weeks, and the first day of a year a pair of days.
struct Rows {
    std::vector<Stamp> dates;
    std::vector<int> bars;
};
Rows rows_of(const Form& form) {
    const std::string tf = form.rows, chart = form.chart;
    const int step = std::stoi(tf), count = std::stoi(chart);
    Rows rows;
    if (tf.back() == 'M') {
        for (int month = 0; month < 24; month += step) {
            rows.dates.push_back(on(2022 + month / 12, month % 12 + 1, 1));
            rows.bars.push_back(month / count);
        }
        return rows;
    }
    const Stamp first = tf.back() == 'W' ? on(2022, 1, 3) : on(2022, 1, chart.back() == 'W' ? 3 : 1);
    const Stamp second = tf.back() == 'W' || chart.back() == 'W' ? on(2023, 1, 2) : on(2023, 1, 1);
    const int length = tf.back() == 'W' ? 7 : 1;               // of a row, in days
    const int whole = chart.back() == 'W' ? 7 * count : count;  // of a chart bar
    int before = 0;                                             // the chart bars of the first year
    for (const Stamp year : {first, second}) {
        const Stamp end = year == first ? second : second + 26 * 14;
        for (Stamp date = year; date < end; date += length) {
            rows.dates.push_back(date);
            rows.bars.push_back(before + static_cast<int>((date - year) / whole));
        }
        before = rows.bars.back() + 1;
    }
    return rows;
}

struct Shown {
    double close = std::numeric_limits<double>::quiet_NaN(), before = close;
    Stamp time = std::numeric_limits<Stamp>::min();
    void take(const Bar& bar) {
        if (bar.timestamp != time) before = close;
        time = bar.timestamp;
        close = bar.close;
    }
};
bool same(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::vector<Shown>> read;  // by the chart bar: known ahead and not, made ahead and not

    Script(std::string timeframe, const std::vector<Bar>& rows) : timeframe_(std::move(timeframe)), rows_(rows) {
        set_syminfo_type("crypto");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        runtime_contexts().enable_history();
    }

private:
    struct InRun {
        source::PineRuntimeSecurityCursor cursor;
        std::uint64_t next = 0;
        Shown shown{};
    };
    const std::string timeframe_;
    const std::vector<Bar>& rows_;
    std::vector<Shown> current_{2}, selected_{2};
    std::vector<InRun> in_run_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int id : {0, 1}) register_security_eval(id, timeframe_, input_tf_, id == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto at = static_cast<std::size_t>(id);
        current_[at].take(bar);
        if (current_request_delivery(id).eligible) selected_[at] = current_[at];
    }
    void clear_security(int id) override { current_[static_cast<std::size_t>(id)] = {}; }
    void on_source_bar(const Bar&) override {
        auto said = current_;
        for (std::size_t i = 0; i < said.size(); ++i)
            if (current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected)
                said[i] = selected_[i];
        if (in_run_.empty()) {
            in_run_.reserve(2);
            for (const bool ahead : {true, false})
                in_run_.push_back({make_runtime_security_cursor(timeframe_, ahead, false, false)});
        }
        const auto given = runtime_security_frontier();
        for (auto& request : in_run_) {
            const auto take = [&](const Bar& bar, bool) { request.shown.take(bar); };
            for (; request.next < std::min<std::uint64_t>(given, rows_.size()); ++request.next)
                request.cursor.feed({rows_[request.next], request.next, request.next + 1}, take, [] {});
            request.cursor.feed({{}, given, given, false}, take, [] {});
            said.push_back(request.shown);
        }
        read.push_back(std::move(said));
    }
};

bool check(const Form& form, bool live) {
    const auto rows = rows_of(form);
    std::vector<Bar> bars;
    std::vector<std::pair<std::size_t, std::size_t>> spans;  // the first and the last row of each chart bar
    for (std::size_t i = 0; i < rows.dates.size(); ++i) {
        const double paid = 100 + static_cast<double>(i);
        bars.push_back({paid - 0.25, paid + 1, paid - 1, paid, 1, rows.dates[i] * day_length});
        if (i == 0 || rows.bars[i] != rows.bars[i - 1]) spans.emplace_back(i, i);
        spans.back().second = i;
    }
    const std::string name = std::string("[a chart of ") + form.chart + " from rows of " + form.rows
        + (live ? ", live] " : "] ");
    Script script(form.rows, bars);
    if (live) {
        const auto known = spans[spans.size() / 2].first;
        bool taken = script.stream_begin(bars.data(), static_cast<int>(known), form.rows, form.chart);
        for (auto i = known; taken && i < bars.size(); ++i)
            taken = script.stream_advance_time(bars[i].timestamp) && script.stream_push_bar(bars[i]);
        if (taken) (void)script.stream_end(false);
    } else {
        script.run(bars.data(), static_cast<int>(bars.size()), form.rows, form.chart);
    }
    // A live run can still wait for the end of its last chart bar.
    if (!script.last_error().empty() || script.read.size() > spans.size()
        || script.read.size() + (live ? 1 : 0) < spans.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << spans.size() << " chart bars without an error, got "
                  << script.read.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    constexpr const char* requests[]{"with lookahead", "without lookahead", "with lookahead, made during the run",
                                     "without lookahead, made during the run"};
    bool ok = true;
    for (std::size_t i = 0; i < 4; ++i) {
        int wrong = 0;
        std::string first;
        for (std::size_t bar = 0; bar < script.read.size(); ++bar) {
            const auto shown = i % 2 == 0 ? spans[bar].first : spans[bar].second;
            const double want = bars[shown].close;
            const double before = shown > 0 ? bars[shown - 1].close : std::numeric_limits<double>::quiet_NaN();
            const auto& got = script.read[bar][i];
            if (same(got.close, want) && same(got.before, before)) continue;
            if (!wrong++)
                first = "chart bar " + std::to_string(bar) + ": expected " + std::to_string(want) + " behind "
                    + std::to_string(before) + ", got " + std::to_string(got.close) + " behind "
                    + std::to_string(got.before);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << requests[i] << ": " << wrong << " of " << script.read.size() << ", first "
                  << first << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool live : {false, true})
        for (const auto& form : forms) ok = check(form, live) && ok;
    return ok ? 0 : 1;
}
