#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_ta_length.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {

using Bars = std::array<Bar, 38>;

Bars synthetic_bars() {
    Bars bars{};
    double close = 100.0;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double open = close;
        if (i > 0) close += i % 2 ? 2.0 : -1.0;
        bars[i] = Bar{open, std::max(open, close), std::min(open, close), close, 1.0,
                      1'704'067'200'000LL + static_cast<std::int64_t>(i) * 3'600'000};
    }
    return bars;
}

struct Sample {
    std::int64_t time;
    double ema;
    double tsi;
};

class Chart final : public source::PineStrategyHost {
public:
    std::vector<Sample> samples;

    void on_source_bar(const Bar& bar) override {
        samples.push_back({bar.timestamp, ema_.compute(bar.close), tsi_.compute(bar.close)});
    }

private:
    source::PineEma ema_{9};
    source::PineTsi tsi_{13, 25};
};

bool check_first(const std::vector<Sample>& samples, const char* name, double Sample::*field,
                 std::size_t first, double expected, double tolerance) {
    for (std::size_t i = 0; i < first; ++i) {
        const double observed = samples[i].*field;
        if (std::isnan(observed)) continue;
        std::fprintf(stderr, "FAIL %s bar %zu: expected na, got %.17g\n", name, i, observed);
        return false;
    }
    const double observed = samples[first].*field;
    if (std::fabs(observed - expected) <= tolerance) return true;
    std::fprintf(stderr, "FAIL %s bar %zu: expected %.17g, got %.17g\n",
                 name, first, expected, observed);
    return false;
}

// measured on TradingView with owned scripts (2026-12-05)
bool chart_ema_first_value(const Bars& bars, const std::vector<Sample>& samples) {
    double sum = 0.0;
    for (int i = 0; i < 9; ++i) sum += bars[i].close;
    return check_first(samples, "ema", &Sample::ema, 8, sum / 9.0, 0.0);
}

// The first outer mean uses the 13 inner values on bars 25 through 37.
double outer_seed(const Bars& bars, bool magnitude) {
    const auto change = [&](int i) {
        const double delta = bars[i].close - bars[i - 1].close;
        return magnitude ? std::abs(delta) : delta;
    };
    double sum = 0.0;
    for (int i = 1; i <= 25; ++i) sum += change(i);
    double inner = sum / 25.0;
    double outer_sum = inner;
    for (int i = 26; i <= 37; ++i) {
        inner = inner + (2.0 / 26.0) * (change(i) - inner);
        outer_sum += inner;
    }
    return outer_sum / 13.0;
}

// measured on TradingView with owned scripts (2026-12-05)
bool chart_tsi_first_value(const Bars& bars, const std::vector<Sample>& samples) {
    const double expected = outer_seed(bars, false) / outer_seed(bars, true);
    return check_first(samples, "tsi", &Sample::tsi, 37, expected, 1e-12);
}

}  // namespace

int main() {
    const auto bars = synthetic_bars();
    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("24x7");
    chart.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!chart.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED: expected no run error, got %s\n",
                     chart.last_error().c_str());
        return 1;
    }
    if (chart.samples.size() != bars.size()) {
        std::fprintf(stderr, "NOT COMPARED: expected %zu bars, got %zu\n",
                     bars.size(), chart.samples.size());
        return 1;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (chart.samples[i].time == bars[i].timestamp) continue;
        std::fprintf(stderr, "NOT COMPARED: bar %zu expected open %lld, got %lld\n", i,
                     static_cast<long long>(bars[i].timestamp),
                     static_cast<long long>(chart.samples[i].time));
        return 1;
    }
    return chart_ema_first_value(bars, chart.samples) &&
           chart_tsi_first_value(bars, chart.samples) ? 0 : 1;
}
