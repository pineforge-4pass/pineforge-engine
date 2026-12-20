#include "native_htf_subscriptions_fixture.hpp"
#include <pineforge/ta.hpp>

namespace {
using namespace pineforge;

struct Host final : NativeStrategyHost {
    ta::SMA average{2};
    double value = na<double>();
    std::vector<double> arguments, pulls, chart;

    void evaluate_security(int, const Bar& bar, bool) override {
        const auto current = native_series_bar(0);
        arguments.push_back(bar.close);
        pulls.push_back(current ? current->close : na<double>());
        value = average.compute(pulls.back());
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        chart.push_back(value);
    }
};

bool check(bool ahead) {
    auto spec = l6_fixture::base_spec("15", "15", "expression-price");
    const auto bars = l6_fixture::quarter_hour_bars(4);
    NativeTimeframeSubscription request;
    request.tf = "20";
    request.lookahead = ahead;
    const std::vector<double> prices{81, 89, 95};
    auto open = bars.front().timestamp;
    for (double c : prices) {
        request.authoritative_bars.push_back({c, c, c, c, 1, open});
        open += 20 * l6_fixture::kMinute;
    }
    spec.subscriptions.push_back(request);
    Host host;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "NOT COMPARED ahead=%d: expected setup Applied, got %d\n",
                     ahead, int(setup.status));
        return false;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty() || host.arguments != prices || host.chart.size() != bars.size()) {
        std::fprintf(stderr, "NOT COMPARED ahead=%d: expected 4 bars, prices 81,89,95 and no error; "
                     "got %zu bars, %zu prices, '%s'\n", ahead, host.chart.size(),
                     host.arguments.size(), host.last_error().c_str());
        for (double c : host.arguments) std::fprintf(stderr, "  argument %g\n", c);
        return false;
    }
    // Each expression reads its own price. The last chart bar sees (89 + 95) / 2.
    if (host.pulls == prices && host.chart.back() == 92) return true;
    std::fprintf(stderr, "FAIL ahead=%d: expected pulls 81,89,95 and mean 92; got %g,%g,%g and %g\n",
                 ahead, host.pulls[0], host.pulls[1], host.pulls[2], host.chart.back());
    return false;
}
}  // namespace

int main() {
    return check(false) && check(true) ? 0 : 1;
}
