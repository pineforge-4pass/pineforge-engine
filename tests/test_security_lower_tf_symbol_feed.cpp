#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr char chart_symbol[] = "paper:loom";
constexpr char other_symbol[] = "paper:spindle";
constexpr std::int64_t minute = 60'000;

Bar flat(int at, double close) {
    return {close, close, close, close, 1.0, at * minute};
}

using Row = std::vector<std::pair<int, double>>;

struct Intrabars final : source::PineStrategyHost {
    Row current;
    std::vector<Row> rows;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, other_symbol, "1", input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        const int index = security_lower_tf_sub_bar_index(id);
        if (index == 0) current.clear();
        current.emplace_back(index, bar.close);
    }
    void clear_security(int) override { current.clear(); }
    void on_source_bar(const Bar&) override { rows.push_back(current); }
};

struct Scalar final : source::PineStrategyHost {
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, other_symbol, "1", input_tf_, false);
    }
    void on_source_bar(const Bar&) override {}
};

void run_chart(source::PineStrategyHost& host) {
    const std::vector<Bar> chart = {
        flat(10, 101), flat(15, 102), flat(25, 103), flat(30, 104)};
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_string("tickerid", chart_symbol);
    host.run(chart.data(), static_cast<int>(chart.size()), "5", "5");
}

void bars_inside_each_chart_interval() {
    Intrabars host;
    const std::vector<Bar> feed = {
        flat(9, 99), flat(10, 31), flat(12, 17), flat(14, 29),
        flat(20, 88), flat(25, 7), flat(29, 5), flat(30, 11), flat(35, 77)};
    std::vector<std::int64_t> ends;
    for (const auto& bar : feed) ends.push_back(bar.timestamp + minute);
    const bool installed = host.set_symbol_feed(other_symbol, "1", feed.data(), ends.data(),
                                                static_cast<int>(feed.size()));
    if (!installed)
        std::fprintf(stderr, "NOT COMPARED: feed installed %d/1: %s\n",
                     installed, host.last_error().c_str());
    assert(installed);
    run_chart(host);
    const std::vector<Row> expected = {
        {{0, 31}, {1, 17}, {2, 29}}, {}, {{0, 7}, {1, 5}}, {{0, 11}}};
    if (!host.last_error().empty() || host.rows.size() != expected.size())
        std::fprintf(stderr, "NOT COMPARED: error '%s'/empty, chart bars %zu/%zu\n",
                     host.last_error().c_str(), host.rows.size(), expected.size());
    assert(host.last_error().empty() && host.rows.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i)
        assert(host.rows[i] == expected[i]);
}

void missing_feed_matches_scalar() {
    Intrabars array;
    Scalar scalar;
    run_chart(scalar);
    run_chart(array);
    assert(scalar.last_error() ==
           "request.security: no feed is installed for symbol 'paper:spindle' at timeframe '1'");
    assert(std::string(run_failure_code_of(scalar)) == "other_symbol_feed_missing");
    assert(array.last_error() == scalar.last_error());
    assert(std::string(run_failure_code_of(array)) == run_failure_code_of(scalar));
    assert(std::string(run_failure_args_of(array)) == run_failure_args_of(scalar));
}

void chart_lower_tf_feed() {
    struct HourlyRequest final : source::PineStrategyHost {
        int days = 0;
        int hours = 0;
        void configure_security_evaluators() override {
            register_security_lower_tf_eval(0, "60", input_tf_);
        }
        void evaluate_security(int, const Bar&, bool complete) override {
            if (complete) ++hours;
        }
        void on_source_bar(const Bar&) override { ++days; }
    } missing, supplied;

    constexpr int day = 24 * 60;
    const Bar daily[] = {flat(4 * day, 100), flat(5 * day, 110)};
    const auto run = [&](HourlyRequest& host) {
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("24x7");
        host.set_syminfo_string("tickerid", chart_symbol);
        host.run(daily, 2, "1D", "1D");
    };

    run(missing);
    const auto code = run_failure_value_of(missing).code;
    if (code != RunFailureCode::other_symbol_feed_missing)
        std::fprintf(stderr, "FAIL: daily bars only: expected other_symbol_feed_missing, got %s: %s\n",
                     run_failure_code_of(missing), missing.last_error().c_str());
    assert(code == RunFailureCode::other_symbol_feed_missing);
    assert(run_failure_code_class(code) == RunFailureClass::no_data);
    assert(missing.last_error() ==
           "request.security: no feed is installed for symbol 'paper:loom' at timeframe '60'");
    assert(missing.days == 0);

    std::vector<Bar> hourly;
    for (int i = 0; i < 48; ++i)
        hourly.push_back(flat(4 * day + i * 60, i < 24 ? 100 : 110));
    const bool installed = supplied.set_aux_security_feed(
        hourly.data(), static_cast<int>(hourly.size()), "60");
    if (!installed)
        std::fprintf(stderr, "NOT COMPARED: hourly feed installed %d/1: %s\n",
                     installed, supplied.last_error().c_str());
    assert(installed);
    run(supplied);
    assert(supplied.last_error().empty());
    assert(supplied.days == 2 && supplied.hours == 48);
}

void coarser_request_matches_chart_error() {
    struct ChartRequest final : source::PineStrategyHost {
        void configure_security_evaluators() override {
            register_security_lower_tf_eval(0, "10", input_tf_);
        }
        void on_source_bar(const Bar&) override {}
    } chart;
    struct NamedRequest final : source::PineStrategyHost {
        void configure_security_evaluators() override {
            register_security_lower_tf_eval(0, other_symbol, "10", input_tf_);
        }
        void on_source_bar(const Bar&) override {}
    } named;

    const Bar bar = flat(10, 31);
    const std::int64_t end = bar.timestamp + 10 * minute;
    const bool installed = named.set_symbol_feed(other_symbol, "10", &bar, &end, 1);
    if (!installed)
        std::fprintf(stderr, "NOT COMPARED: feed installed %d/1: %s\n",
                     installed, named.last_error().c_str());
    assert(installed);
    run_chart(chart);
    run_chart(named);
    assert(chart.last_error() ==
           "request.security_lower_tf: requested timeframe '10' must be finer than script "
           "timeframe '5'. Lower-TF API requires a strictly finer timeframe.");
    assert(std::string(run_failure_code_of(chart)) == "request_timeframe_unsupported");
    assert(named.last_error() == chart.last_error());
    assert(std::string(run_failure_code_of(named)) == run_failure_code_of(chart));
}

void history_in_a_chart_gap() {
    struct Differences final : source::PineStrategyHost {
        double previous = 0;
        Row current;
        std::vector<Row> rows;

        void configure_security_evaluators() override {
            register_security_lower_tf_eval(0, other_symbol, "1", input_tf_);
        }
        void evaluate_security(int id, const Bar& bar, bool publish) override {
            const double change = bar.close - previous;
            if (current_request_delivery(id).actual_complete) previous = bar.close;
            if (!publish) return;
            const int index = security_lower_tf_sub_bar_index(id);
            if (index == 0) current.clear();
            current.emplace_back(index, change);
        }
        void clear_security(int) override { current.clear(); }
        void on_source_bar(const Bar&) override { rows.push_back(current); }
    } host;

    const std::vector<Bar> feed = {
        flat(9, 99), flat(10, 31), flat(12, 17), flat(14, 29),
        flat(20, 88), flat(25, 7), flat(29, 5), flat(30, 11), flat(35, 77)};
    std::vector<std::int64_t> ends;
    for (const auto& bar : feed) ends.push_back(bar.timestamp + minute);
    const bool installed = host.set_symbol_feed(other_symbol, "1", feed.data(), ends.data(),
                                                static_cast<int>(feed.size()));
    if (!installed)
        std::fprintf(stderr, "NOT COMPARED: feed installed %d/1: %s\n",
                     installed, host.last_error().c_str());
    assert(installed);
    run_chart(host);
    if (!host.last_error().empty() || host.rows.size() != 4)
        std::fprintf(stderr, "NOT COMPARED: error '%s'/empty, chart bars %zu/4\n",
                     host.last_error().c_str(), host.rows.size());
    assert(host.last_error().empty() && host.rows.size() == 4);
    const Row after_gap = {{0, -81}, {1, -2}};
    assert(host.rows[2] == after_gap);
    const std::vector<Row> expected = {{{0, -68}, {1, -14}, {2, 12}}, {}, after_gap, {{0, 6}}};
    assert(host.rows == expected);
}

void arrays_on_an_aggregated_chart() {
    const std::vector<Bar> feed = {flat(10, 31), flat(14, 17), flat(16, 29)};
    const std::int64_t ends[] = {11 * minute, 16 * minute, 17 * minute};
    std::vector<Bar> minutes;
    std::vector<Bar> chart;
    for (int start : {10, 15}) {
        Bar parent = flat(start, 100 + start);
        parent.volume = 0;
        for (int i = 0; i < 5; ++i) {
            minutes.push_back(flat(start + i, parent.close));
            parent.volume += minutes.back().volume;
        }
        chart.push_back(parent);
    }
    Intrabars direct, aggregated;
    for (auto* host : {&direct, &aggregated}) {
        host->set_syminfo_timezone("UTC");
        host->set_syminfo_session("24x7");
        host->set_syminfo_string("tickerid", chart_symbol);
        const bool installed = host->set_symbol_feed(other_symbol, "1", feed.data(), ends,
                                                     static_cast<int>(feed.size()));
        if (!installed)
            std::fprintf(stderr, "NOT COMPARED: feed installed %d/1: %s\n",
                         installed, host->last_error().c_str());
        assert(installed);
    }
    direct.run(chart.data(), static_cast<int>(chart.size()), "5", "5");
    aggregated.run(minutes.data(), static_cast<int>(minutes.size()), "1", "5");
    for (auto* host : {&direct, &aggregated}) {
        if (!host->last_error().empty() || host->rows.size() != chart.size())
            std::fprintf(stderr, "NOT COMPARED: error '%s'/empty, chart bars %zu/%zu\n",
                         host->last_error().c_str(), host->rows.size(), chart.size());
        assert(host->last_error().empty() && host->rows.size() == chart.size());
    }
    const std::vector<Row> expected = {{{0, 31}, {1, 17}}, {{0, 29}}};
    assert(direct.rows == expected);
    assert(aggregated.rows == direct.rows);
}

void request_kind_changes_the_state_hash() {
    struct Host final : source::PineStrategyHost {
        using PineStrategyHost::register_security_eval;
        using PineStrategyHost::register_security_lower_tf_eval;
        void on_source_bar(const Bar&) override {}
    };

    Host scalar, array;
    const std::string input_tf = "5";
    scalar.register_security_eval(0, other_symbol, "1", input_tf, false);
    array.register_security_lower_tf_eval(0, other_symbol, "1", input_tf);
    assert(scalar.broker_state_hash() != array.broker_state_hash());
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "chart_feed") {
        chart_lower_tf_feed();
        return 0;
    }
    bars_inside_each_chart_interval();
    missing_feed_matches_scalar();
    coarser_request_matches_chart_error();
    history_in_a_chart_gap();
    arrays_on_an_aggregated_chart();
    request_kind_changes_the_state_hash();
}
