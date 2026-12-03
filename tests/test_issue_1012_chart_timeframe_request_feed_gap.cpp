#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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
    ta::EMA chart_ema_{kLength};
    ta::EMA request_ema_{kLength};
    double carried_ = na<double>();
};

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
    return ok ? 0 : 1;
}
