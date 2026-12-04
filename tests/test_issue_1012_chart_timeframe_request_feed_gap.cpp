#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <vector>

using namespace pineforge;

namespace {

constexpr int kLength = 48;
constexpr std::int64_t kMinute = 60'000;

struct Reading {
    double chart;
    double requested;
};

class LowEmaStrategy : public source::PineStrategyHost {
public:
    explicit LowEmaStrategy(int length = kLength) : chart_ema_(length), request_ema_(length) {}

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "15", input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (site == 0 && complete) carried_ = request_ema_.compute(bar.low);
    }
    void on_source_bar(const Bar& bar) override {
        readings.push_back({chart_ema_.compute(bar.low), carried_});
    }
    std::vector<Reading> readings;

private:
    ta::EMA chart_ema_;
    ta::EMA request_ema_;
    double carried_ = na<double>();
};

bool check_intervals(const char* row, int length, int count, std::initializer_list<int> empty) {
    constexpr auto first = 20'000 * (1440 * kMinute);
    std::vector<Bar> chart;
    std::vector<Bar> finer{{8, 8, 8, 8, 1, first - 5 * kMinute}};
    for (int i = 0; i < count; ++i) {
        const double low = 10 + 2 * i;
        const auto time = first + i * 15 * kMinute;
        chart.push_back({low + 3, low + 5, low, low + 4, 3, time});
        if (std::find(empty.begin(), empty.end(), i) != empty.end()) continue;
        for (int j = 0; j < 3; ++j)
            finer.push_back({low + 3, low + 5, low, low + 4, 1, time + j * 5 * kMinute});
    }

    LowEmaStrategy strategy(length);
    strategy.set_syminfo_timezone("UTC");
    strategy.set_syminfo_session("24x7");
    strategy.set_syminfo_type("crypto");
    if (!strategy.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "5")) {
        std::fprintf(stderr, "NOT COMPARED %s: expected an accepted finer feed, got: %s\n",
                     row, strategy.last_error().c_str());
        return false;
    }
    strategy.run(chart.data(), count, "15", "15");
    if (!strategy.last_error().empty() || strategy.readings.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: %zu chart readings, expected %d; error: %s\n",
                     row, strategy.readings.size(), count, strategy.last_error().c_str());
        return false;
    }

    // Lows rise by two. Their first mean is length - 1 below the last low;
    // each later EMA step adds 2/(length + 1) times (length + 1), or two.
    for (int i = 0; i < count; ++i) {
        const auto [direct, requested] = strategy.readings[i];
        const double want = i + 1 < length ? na<double>() : 10 + 2 * i - (length - 1);
        if (is_na(want) ? is_na(direct) && is_na(requested)
                        : std::abs(direct - want) <= 1e-12 && requested == direct) continue;
        std::fprintf(stderr, "FAIL %s bar %d: requested %.17g, chart %.17g, expected %.17g\n",
                     row, i, requested, direct, want);
        return false;
    }
    return true;
}

}  // namespace

int main() {
    constexpr auto first = 20'000 * (1440 * kMinute);
    std::vector<Bar> chart;
    // One earlier finer bar gives the request the chart's default SMA seed.
    std::vector<Bar> finer{{100, 100, 100, 100, 1, first - 5 * kMinute}};
    for (int i = 0; i < kLength + 3; ++i) {
        const auto open = first + i * 15 * kMinute;
        chart.push_back({100, 100, i == kLength ? 99.0 : 100.0, 100, 3, open});
        if (i == kLength) continue;
        for (int j = 0; j < 3; ++j)
            finer.push_back({100, 100, 100, 100, 1, open + j * 5 * kMinute});
    }

    LowEmaStrategy strategy;
    const auto s = static_cast<pf_strategy_t>(&strategy);
    strategy_set_syminfo_timezone(s, "UTC");
    strategy_set_syminfo_session(s, "24x7");
    strategy_set_syminfo_type(s, "crypto");
    if (!strategy.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "5")) {
        std::fprintf(stderr, "NOT COMPARED: expected the 5-minute feed, got: %s\n",
                     strategy.last_error().c_str());
        return 1;
    }
    strategy.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4,
                 MagnifierDistribution::ENDPOINTS);
    if (!strategy.last_error().empty() || strategy.readings.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED: %zu chart readings, expected %zu; error: %s\n",
                     strategy.readings.size(), chart.size(), strategy.last_error().c_str());
        return 1;
    }

    bool ok = true;
    double expected = 100.0;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (i >= kLength) expected += (2.0 / (kLength + 1)) * (chart[i].low - expected);
        const auto [direct, requested] = strategy.readings[i];
        const bool seeded = i >= kLength - 1;
        if (!(seeded ? std::abs(direct - expected) <= 1e-12 && requested == direct
                     : is_na(direct) && is_na(requested))) {
            std::fprintf(stderr, "FAIL: chart bar %zu: requested %.17g, chart %.17g, expected %.17g\n",
                         i + 1, requested, direct, seeded ? expected : na<double>());
            ok = false;
        }
    }
    // measured on TradingView with owned scripts (2026-12-05)
    if (!check_intervals("three empty intervals", 3, 8, {3, 4, 5})) return 1;
    // measured on TradingView with owned scripts (2026-12-05)
    if (!check_intervals("two and five empty intervals", 5, 16, {5, 6, 9, 10, 11, 12, 13})) return 1;
    // measured on TradingView with owned scripts (2026-12-05); engine behaviour kept
    if (!check_intervals("complete finer feed", 3, 8, {})) return 1;
    return ok ? 0 : 1;
}
