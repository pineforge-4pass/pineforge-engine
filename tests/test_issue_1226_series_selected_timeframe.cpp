#include <pineforge/source/pine_strategy_host.hpp>
#include <cstdio>

#ifdef PINEFORGE_HAS_SERIES_SELECTED_TIMEFRAME_V1
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

using namespace pineforge;

namespace {
using Millis = decltype(Bar{}.timestamp);
constexpr Millis hour = 3'600'000;
constexpr Millis start = 1'743'465'600'000;  // 00:00 UTC
constexpr Millis first = start - 8 * hour;
constexpr Millis end = start + 12 * hour;
constexpr const char* r1 = "marked first open";
constexpr const char* r2 = "marked EMA seed";
constexpr const char* r3 = "fixed request history";
constexpr const char* r4 = "marked cursor history";
constexpr const char* r5 = "default cursor history";
constexpr const char* r6 = "repeated and unknown request numbers";
constexpr const char* r7 = "first intrabar array";
int failures = 0;

std::vector<Bar> feed(Millis from, Millis step) {
    constexpr double closes[] = {8, 16, 32, 40, 48};
    std::vector<Bar> bars;
    for (Millis t = from; t < end; t += step) {
        const double price = closes[(t - first) / (4 * hour)];
        bars.push_back({price, price, price, price, 1.0, t});
    }
    return bars;
}

struct Sample {
    Millis open;
    double value;
};

struct History {
    ta::EMA ema{3};
    std::vector<Sample> bars;
    void append(const Bar& bar) {
        bars.push_back({bar.timestamp, ema.compute(bar.close)});
    }
};

class Chart : public source::PineStrategyHost {
public:
    Chart() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_metadata("security_range_start_na_warmup", start);
    }
    void on_source_bar(const Bar& bar) override {
        if (first_chart < 0) first_chart = bar.timestamp;
    }
    Millis first_chart = -1;
};

class RegisteredRequests final : public Chart {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "240", input_tf_, false);
        mark_security_series_selected(0);
        register_security_eval(1, "240", input_tf_, false);
        register_security_eval(2, "240", input_tf_, false);
        mark_security_series_selected(2);
        mark_security_series_selected(2);
        register_security_lower_tf_eval(3, "15", input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (id == 3) {
            if (first_intrabar < 0) first_intrabar = bar.timestamp;
            if (security_lower_tf_sub_bar_index(id) == 0) intrabars.clear();
            intrabars.push_back(bar.timestamp);
        } else {
            requests.at(id).append(bar);
        }
    }
    void on_source_bar(const Bar& bar) override {
        if (first_chart < 0) first_array = intrabars;
        Chart::on_source_bar(bar);
    }
    std::array<History, 3> requests;
    Millis first_intrabar = -1;
    std::vector<Millis> first_array;
private:
    std::vector<Millis> intrabars;
};

class RuntimeRequests final : public Chart {
public:
    void on_source_bar(const Bar& bar) override {
        Chart::on_source_bar(bar);
        if (!marked) {
            marked.emplace(make_runtime_security_cursor("240", false, false, false));
            marked->series_selected_timeframe = true;
            fixed.emplace(make_runtime_security_cursor("240", false, false, false));
        }
        RuntimeContextEvent event{};
        event.bar = bar;
        const auto deliver = [&](source::PineRuntimeSecurityCursor& cursor, History& history) {
            cursor.feed(event, [&](const Bar& requested, bool complete) {
                if (complete) history.append(requested);
            }, [] {});
        };
        deliver(*marked, marked_history);
        deliver(*fixed, fixed_history);
    }
    History marked_history, fixed_history;
private:
    std::optional<source::PineRuntimeSecurityCursor> marked, fixed;
};

class UnknownRequest final : public Chart {
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "240", input_tf_, false);
        mark_security_series_selected(99);
    }
};

void expect(const char* row, const char* reading, double actual, double wanted) {
    if (actual == wanted || (is_na(actual) && is_na(wanted))) return;
    std::fprintf(stderr, "FAIL: %s: %s = %.17g, expected %.17g\n", row, reading, actual, wanted);
    ++failures;
}

bool count_for(const char* row, std::size_t actual, std::size_t wanted) {
    if (actual == wanted) return true;
    std::fprintf(stderr, "NOT COMPARED: %s: got %zu bars, expected %zu\n", row, actual, wanted);
    ++failures;
    return false;
}

bool ready(const char* row, const Chart& chart, Millis open) {
    if (chart.last_error().empty() && chart.first_chart == open) return true;
    std::fprintf(stderr, "NOT COMPARED: %s: first chart open %.0f, expected %.0f; "
                 "error '%s', expected none\n", row, double(chart.first_chart), double(open),
                 chart.last_error().c_str());
    ++failures;
    return false;
}

void first_open(const char* row, const History& history, Millis open) {
    if (history.bars.empty()) {
        std::fprintf(stderr, "NOT COMPARED: %s: got 0 requested bars, expected at least 1\n", row);
        ++failures;
        return;
    }
    expect(row, "first requested open", history.bars.front().open, open);
}

void value_at(const char* row, const Sample& sample, Millis open, double wanted) {
    if (sample.open != open) {
        std::fprintf(stderr, "NOT COMPARED: %s: EMA at %.0f, expected open %.0f\n",
                     row, double(sample.open), double(open));
        ++failures;
        return;
    }
    expect(row, "EMA", sample.value, wanted);
}

void values(const char* row, const History& history, Millis open,
            std::initializer_list<double> wanted) {
    if (!count_for(row, history.bars.size(), wanted.size())) return;
    std::size_t i = 0;
    for (double value : wanted) {
        value_at(row, history.bars[i++], open, value);
        open += 4 * hour;
    }
}

void registered_rows() {
    RegisteredRequests chart;
    const auto aux = feed(first, hour / 4);
    const auto bars = feed(start, hour);
    if (chart.set_aux_security_feed(aux.data(), static_cast<int>(aux.size()), "15"))
        chart.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    const History& marked = chart.requests[0];
    const History& fixed = chart.requests[1];
    const History& twice = chart.requests[2];
    // expectation corrected: start-8h -> start; 8,12,22,31,39.5 -> 32,36,42,
    // because selected requests cannot consume the two pre-chart closes (#1380).
    // No TradingView side: values no one measured. No dated capture covers where the
    // series of a request whose timeframe is chosen per bar starts, or the EMA it then
    // seeds from its first value.
    if (ready(r1, chart, start)) first_open(r1, marked, start);
    if (ready(r2, chart, start)) values(r2, marked, start, {32, 36, 42});
    // No TradingView side: values no one measured. The chart is 60-minute, outside the
    // 15-minute and 5-minute charts the request chart-start rules were measured on, and
    // no dated capture covers this fixed request's history.
    if (ready(r3, chart, start)) {
        first_open(r3, fixed, start);
        values(r3, fixed, start, {na<double>(), na<double>(), 40});
    }
    if (ready(r6, chart, start)) {
        // expectation corrected: start-8h -> start, because marking twice still uses the chart start (#1380).
        // No TradingView side: an engine control. Marking a request twice is an engine
        // registration call; the row checks that it reads as the request marked once.
        first_open(r6, twice, start);
        if (count_for(r6, twice.bars.size(), marked.bars.size())) {
            for (std::size_t i = 0; i < marked.bars.size(); ++i)
                value_at(r6, twice.bars[i], marked.bars[i].open, marked.bars[i].value);
        }
    }
    // No TradingView side: values no one measured. No dated capture covers the first
    // intrabar array of a request on a 60-minute chart.
    if (ready(r7, chart, start) && count_for(r7, chart.first_array.size(), 4)) {
        expect(r7, "first requested intrabar", chart.first_intrabar, start);
        for (std::size_t i = 0; i < chart.first_array.size(); ++i)
            expect(r7, "intrabar open", chart.first_array[i], start + Millis(i) * hour / 4);
    }
}

void runtime_rows() {
    RuntimeRequests chart;
    const auto bars = feed(first, hour);
    chart.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    // No TradingView side: values no one measured. No dated capture covers the history
    // of a request whose timeframe is chosen at run time, marked or by default, on a
    // 60-minute chart.
    if (ready(r4, chart, first)) {
        first_open(r4, chart.marked_history, first);
        values(r4, chart.marked_history, first, {8, 12, 22, 31, 39.5});
    }
    if (ready(r5, chart, first)) {
        first_open(r5, chart.fixed_history, start);
        values(r5, chart.fixed_history, start, {na<double>(), na<double>(), 40});
    }
}

void unknown_number() {
    UnknownRequest chart;
    const auto bars = feed(start, hour);
    chart.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    // No TradingView side: an engine error path. An unknown request number is an engine
    // registration failure; the rows check the run stops with that error.
    expect(r6, "first chart open after error", chart.first_chart, -1);
    expect(r6, "error code", static_cast<int>(run_failure_value_of(chart).code),
           static_cast<int>(RunFailureCode::request_unsupported));
    const char* wanted = "request.security: unknown evaluator id 99";
    if (chart.last_error().find(wanted) == std::string::npos) {
        std::fprintf(stderr, "FAIL: %s: error '%s', expected '%s'\n",
                     r6, chart.last_error().c_str(), wanted);
        ++failures;
    }
}
}  // namespace

int main() {
    registered_rows();
    runtime_rows();
    unknown_number();
    return failures == 0 ? 0 : 1;
}
#else
int main() {
    const char* rows[] = {"marked first open", "marked EMA seed", "fixed request history",
                          "marked cursor history", "default cursor history",
                          "repeated and unknown request numbers", "first intrabar array"};
    for (const char* row : rows)
        std::fprintf(stderr, "FAIL: %s: the engine has no series-selected mark\n", row);
    return 1;
}
#endif
