// request.security_lower_tf gives the bars that were handed in, as they are or
// joined to the requested timeframe. Without bars that fine the array is empty.
#include <algorithm>
#include <cassert>
#include <cmath>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;

namespace {

struct InputPassthroughHarness : public pineforge::source::PineStrategyHost {
    std::vector<double> _ltf_close{};
    std::vector<std::vector<double>> per_bar_arrays;
    std::vector<int> per_dispatch_indices;

    explicit InputPassthroughHarness(const char* requested_tf) {
        register_security_lower_tf_eval(0, requested_tf, "");
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        per_dispatch_indices.push_back(security_lower_tf_sub_bar_index(0));
        if (security_lower_tf_sub_bar_index(0) == 0) {
            _ltf_close.clear();
        }
        _ltf_close.push_back(bar.close);
    }

    void on_source_bar(const Bar& bar) override {
        (void)bar;
        per_bar_arrays.push_back(_ltf_close);
    }
};

std::vector<Bar> make_minute_bars(int n) {
    std::vector<Bar> out;
    out.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        double v = static_cast<double>(i + 1);
        out.push_back({v, v, v, v, 10.0, static_cast<int64_t>(i) * 60000});
    }
    return out;
}

void test_req_equals_input_raw_passthrough() {
    InputPassthroughHarness strat("1");
    auto bars = make_minute_bars(30);
    strat.run(bars.data(), static_cast<int>(bars.size()),
              "1", "15", false, 4, MagnifierDistribution::ENDPOINTS);
    assert(strat.last_error().empty());
    assert(strat.per_bar_arrays.size() == 2);
    for (const auto& arr : strat.per_bar_arrays) assert(arr.size() == 15);
    for (int i = 0; i < 15; ++i)
        assert(std::abs(strat.per_bar_arrays[0][static_cast<std::size_t>(i)]
                        - static_cast<double>(i + 1)) < 1e-9);
    for (int i = 0; i < 15; ++i)
        assert(std::abs(strat.per_bar_arrays[1][static_cast<std::size_t>(i)]
                        - static_cast<double>(i + 16)) < 1e-9);
    std::cout << "test_req_equals_input_raw_passthrough passed.\n";
}

void test_req_between_input_and_script_aggregated() {
    InputPassthroughHarness strat("5");
    auto bars = make_minute_bars(30);
    strat.run(bars.data(), static_cast<int>(bars.size()),
              "1", "15", false, 4, MagnifierDistribution::ENDPOINTS);
    assert(strat.last_error().empty());
    assert(strat.per_bar_arrays.size() == 2);
    for (const auto& arr : strat.per_bar_arrays) assert(arr.size() == 3);
    assert(std::abs(strat.per_bar_arrays[0][0] - 5.0) < 1e-9);
    assert(std::abs(strat.per_bar_arrays[0][1] - 10.0) < 1e-9);
    assert(std::abs(strat.per_bar_arrays[0][2] - 15.0) < 1e-9);
    assert(std::abs(strat.per_bar_arrays[1][0] - 20.0) < 1e-9);
    assert(std::abs(strat.per_bar_arrays[1][1] - 25.0) < 1e-9);
    assert(std::abs(strat.per_bar_arrays[1][2] - 30.0) < 1e-9);
    assert(strat.per_dispatch_indices.size() == 6);
    for (int b = 0; b < 2; ++b)
        for (int s = 0; s < 3; ++s)
            assert(strat.per_dispatch_indices[
                static_cast<std::size_t>(b * 3 + s)] == s);
    std::cout << "test_req_between_input_and_script_aggregated passed.\n";
}

// expectation corrected: refused -> one element per bar, because the
// chart itself closes on minutes 15 and 30 of this one-minute feed.
void test_req_equals_script_has_one_close() {
    InputPassthroughHarness strat("15");
    auto bars = make_minute_bars(30);
    strat.run(bars.data(), static_cast<int>(bars.size()),
              "1", "15", false, 4, MagnifierDistribution::ENDPOINTS);
    assert(strat.last_error().empty());
    assert((strat.per_bar_arrays == std::vector<std::vector<double>>{{15}, {30}}));
    assert((strat.per_dispatch_indices == std::vector<int>{0, 0}));
}

// The session's last minute is a bar of its own behind the complete hour.
// expectation corrected: {60} -> {60, 61}, because hours written 0845-1346 have "a bar
// of its own for it at 13:45" (docs/pages/mtf.md), and as recorded on TradingView the
// last element of a day can be a single minute (test_adapter_magnifier_intrabar_tapes.cpp).
void test_complete_hour_before_short_remainder() {
    InputPassthroughHarness strat("60");
    strat.set_syminfo_timezone("UTC");
    strat.set_syminfo_session("1725-0500,0845-1346:23456");
    constexpr int64_t start = 1704153600000LL + (12 * 60 + 45) * 60000LL;
    auto minutes = make_minute_bars(61);
    for (auto& bar : minutes) bar.timestamp += start;
    const Bar chart{1, 61, 1, 61, 610, start};
    const bool installed = strat.set_aux_security_feed(minutes.data(), 61, "1");
    if (!installed)
        std::cerr << "NOT COMPARED: minute feed installed " << installed
                  << "/1: " << strat.last_error() << '\n';
    assert(installed);
    strat.run(&chart, 1, "120", "120");
    if (!strat.last_error().empty() || strat.per_bar_arrays.size() != 1)
        std::cerr << "NOT COMPARED: error '" << strat.last_error()
                  << "'/empty, chart bars " << strat.per_bar_arrays.size() << "/1\n";
    assert(strat.last_error().empty() && strat.per_bar_arrays.size() == 1);
    assert((strat.per_bar_arrays.front() == std::vector<double>{60, 61}));
}

// expectation corrected: 15 made-up elements -> none, because nobody handed in
// one-minute bars. Recorded on TradingView: where it has no finer bars the array
// of request.security_lower_tf is there and has size 0.
void test_req_below_input_is_empty() {
    InputPassthroughHarness strat("1");
    std::vector<Bar> bars;
    for (int i = 0; i < 2; ++i) {
        double v = 100.0 + i;
        bars.push_back({v, v + 5, v - 5, v + 2, 100.0,
                        static_cast<int64_t>(i) * 900000});
    }
    strat.run(bars.data(), static_cast<int>(bars.size()),
              "15", "15", false, 4, MagnifierDistribution::ENDPOINTS);
    assert(strat.last_error().empty());
    assert(strat.per_bar_arrays.size() == 2);
    for (const auto& arr : strat.per_bar_arrays) assert(arr.empty());
    std::cout << "test_req_below_input_is_empty passed.\n";
}

void test_lower_arrays_by_end() {
    // The rows of the prices from `missing.first` to `missing.second` never came. With
    // `stock` the market is open from 9:30 to 16:00, Monday to Friday.
    const auto check = [](const char* input, const char* chart, const char* requested,
                          int minutes, int n, const std::vector<std::vector<double>>& expected,
                          const std::vector<std::pair<int, int>>& missing = {}, bool stock = false) {
        InputPassthroughHarness strat(requested);
        strat.set_syminfo_timezone("UTC");
        strat.set_syminfo_session(stock ? "0930-1600:23456" : "24x7");
        std::vector<Bar> bars;
        for (auto bar : make_minute_bars(n)) {
            const auto at = bar.timestamp / 60000 * minutes, minute = at % 1440;
            if (stock && (minute < 570 || minute >= 960)) continue;
            if (std::any_of(missing.begin(), missing.end(), [&](const auto& prices) {
                    return bar.close >= prices.first && bar.close <= prices.second; })) continue;
            bar.timestamp = 1704067200000LL + at * 60000;
            bars.push_back(bar);
        }
        strat.run(bars.data(), static_cast<int>(bars.size()), input, chart);
        const auto& actual = strat.per_bar_arrays;
        if (!strat.last_error().empty() || actual.size() != expected.size())
            std::cerr << "NOT COMPARED: " << requested << " error '" << strat.last_error()
                      << "'/empty, chart bars " << actual.size() << '/' << expected.size() << '\n';
        assert(strat.last_error().empty() && actual.size() == expected.size());
        for (std::size_t i = 0; i < actual.size(); ++i) {
            if (actual[i].size() != expected[i].size())
                std::cerr << "NOT COMPARED: " << requested << " chart bar " << i << " elements "
                          << actual[i].size() << '/' << expected[i].size() << '\n';
            assert(actual[i] == expected[i]);
        }
    };
    // Monday 2024-01-01 starts the week and the year. Price n closes day n;
    // 1440 minutes ends once a day, including the seventh day of each week.
    check("1D", "1W", "1440", 1440, 28, {
        {1, 2, 3, 4, 5, 6, 7}, {8, 9, 10, 11, 12, 13, 14},
        {15, 16, 17, 18, 19, 20, 21}, {22, 23, 24, 25, 26, 27, 28}});
    // Pairs end on even days. Split at 7, 14, 21 and 28: 8 and 22 finish
    // pairs begun the week before; 14 and 28 close exactly with the week.
    check("1D", "1W", "2D", 1440, 28, {{2, 4, 6}, {8, 10, 12, 14},
                                        {16, 18, 20}, {22, 24, 26, 28}});
    // Ends 45 | 90 | 135, 180 by rule 24: divide by 15 for the closing prices.
    check("15", "60", "45", 15, 12, {{3}, {6}, {9, 12}});
    // Minute n closes at n. Multiples of seven through 60 end at 56;
    // the group starting then closes at 63, and the last full one at 119.
    check("1", "60", "7", 1, 120, {{7, 14, 21, 28, 35, 42, 49, 56},
                                   {63, 70, 77, 84, 91, 98, 105, 112, 119}});
    // A requested bar counts however many rows it has. Nothing was traded in the minute that
    // closes at 8, inside the bar that ends at 10, nor in the chart bar's last one.
    check("1", "15", "5", 1, 30, {{5, 10, 14}, {20, 25, 30}}, {{8, 8}, {15, 15}});
    // A stock's days. Price n closes half hour n: Monday has 20 to 32 and Tuesday 68 to 80.
    // Recorded on TradingView: seven elements of an hour, the last one of half an hour, and
    // two of four hours.
    check("30", "1D", "60", 30, 96, {{21, 23, 25, 27, 29, 31, 32}, {69, 71, 73, 75, 77, 79, 80}}, {}, true);
    check("30", "1D", "240", 30, 96, {{27, 32}, {75, 80}}, {}, true);
    // Price n closes quarter n, from 39 to 64. The ninth element has two of three quarters.
    check("15", "1D", "45", 15, 96, {{41, 44, 47, 50, 53, 56, 59, 62, 64}}, {}, true);
    // Tuesday closes at 13:00, behind its seventh half hour. Recorded on TradingView: four
    // elements of an hour. Wednesday has 116 to 128.
    check("30", "1D", "60", 30, 144, {{21, 23, 25, 27, 29, 31, 32}, {69, 71, 73, 74},
                                      {117, 119, 121, 123, 125, 127, 128}}, {{75, 80}}, true);
}

}  // namespace

int main() {
    test_req_equals_input_raw_passthrough();
    test_req_between_input_and_script_aggregated();
    test_req_equals_script_has_one_close();
    test_complete_hour_before_short_remainder();
    test_req_below_input_is_empty();
    test_lower_arrays_by_end();
    std::cout << "All test_security_lower_tf_input_passthrough tests passed.\n";
    return 0;
}
