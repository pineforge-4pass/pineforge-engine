// A regular session describes the symbol, but the chart supplies all five
// hours. Each requested hour must include its fourth child, even outside it.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

using pineforge::Bar;
constexpr std::int64_t kQuarter = 15 * 60'000;
constexpr double kOpens[] = {1, 3, 5, 7, 9};

struct HourlyHost : pineforge::source::PineStrategyHost {
    struct Completion {
        Bar bar;
        int child;
    };
    std::vector<Completion> completed;
    int chart_bars = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        // Publication precedes the current chart body. The last two children
        // have identical prices, so the price alone cannot identify the last.
        if (id == 0 && complete) completed.push_back({bar, chart_bars});
    }
    void on_source_bar(const Bar&) override { ++chart_bars; }
};

bool check(const char* session, const std::vector<Bar>& chart) {
    HourlyHost host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(session);
    host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    if (!host.last_error().empty() || host.chart_bars != 20 || host.completed.size() != 5) {
        std::fprintf(stderr, "%s FAIL NOT COMPARED: expected 20 children, 5 hours, no error; "
                     "got %d children, %zu hours, error '%s'\n", session, host.chart_bars,
                     host.completed.size(), host.last_error().c_str());
        return false;
    }
    // Derived from the requested-bar rule (an hour closes at its fourth child); synthetic feed, no TradingView reading.
    constexpr double expected[] = {3, 6, 9, 12, 15};
    bool ok = true;
    for (int hour = 0; hour < 5; ++hour) {
        const auto& [bar, child] = host.completed[hour];
        const auto stamp = hour * 4 * kQuarter;
        if (bar.timestamp != stamp || bar.open != kOpens[hour]) {
            std::fprintf(stderr, "%s FAIL NOT COMPARED: hour %d expected stamp/open %lld/%g, "
                         "got %lld/%g\n", session, hour, static_cast<long long>(stamp),
                         kOpens[hour], static_cast<long long>(bar.timestamp), bar.open);
            return false;
        }
        const int last = hour * 4 + 3;
        if (bar.close != expected[hour] || child != last) {
            std::fprintf(stderr, "%s FAIL hour %d expected close %g on child %d, got %g on child %d\n",
                         session, hour, expected[hour], last, bar.close, child);
            ok = false;
        }
    }
    return ok;
}

}  // namespace

int main() {
    constexpr double closes[][4] = {
        {1, 2, 3, 3}, {4, 5, 6, 6}, {7, 8, 9, 9}, {10, 11, 12, 12}, {13, 14, 15, 15},
    };
    std::vector<Bar> chart;
    std::int64_t stamp = 0;
    for (int hour = 0; hour < 5; ++hour) {
        double open = kOpens[hour];
        for (double close : closes[hour]) {
            chart.push_back({open, std::max(open, close), std::min(open, close), close, 1.0, stamp});
            open = close;
            stamp += kQuarter;
        }
    }
    const bool extended = check("0100-0300", chart);
    const bool regular = check("0000-0500", chart);
    return extended && regular ? 0 : 1;
}
