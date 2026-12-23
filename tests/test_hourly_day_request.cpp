#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

namespace {
using namespace pineforge;

struct HourlyChart final : source::PineStrategyHost {
    explicit HourlyChart(const char* timeframe) : period(timeframe) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0800-2130");
    }

    const char* period;
    std::optional<Bar> latest;
    std::vector<std::optional<Bar>> visible;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, period, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) latest = bar;
    }
    void on_source_bar(const Bar&) override { visible.push_back(latest); }

    bool subscribed() const {
        const auto view = native_state();
        return view.spec && view.spec->subscriptions.size() == 1;
    }
};

bool same_bar(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high
        && a.low == b.low && a.close == b.close && a.volume == b.volume;
}
}  // namespace

int main() {
    // Each day has thirteen full hours and a final half hour. Stop partway
    // through day three so its opening cannot stand in for the second close.
    constexpr std::int64_t hour = 3'600'000;
    constexpr int per_day = 14;
    std::vector<Bar> chart;
    for (int i = 0; i < 40; ++i) {
        const auto open = ((4 + i / per_day) * 24 + 8 + i % per_day) * hour;
        const double price = 100 + i;
        chart.push_back({price, price + 2, price - 1, price + 1, 1, open});
    }

    // A run chooses one route for all its requests. Ask separately to see
    // whether either spelling alone keeps the chart off the usual route.
    HourlyChart minutes("1440"), day("1D");
    for (auto* host : {&minutes, &day}) {
        host->run(chart.data(), static_cast<int>(chart.size()), "60", "60");
        if (!host->last_error().empty() || host->visible.size() != chart.size()) {
            std::cerr << "NOT COMPARED " << host->period << ": expected " << chart.size()
                      << " hourly reads without error, got " << host->visible.size()
                      << " and '" << host->last_error() << "'\n";
            return 1;
        }
    }
    bool ok = minutes.subscribed() && day.subscribed();
    if (!ok)
        std::cerr << "FAIL expected both requests to use a subscription, got 1440="
                  << minutes.subscribed() << " and 1D=" << day.subscribed() << '\n';
    const Bar* last = nullptr;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        // With lookahead off the last hour supplies the new close, which
        // stays visible until the next day's last hour.
        if ((i + 1) % per_day == 0) last = &chart[i];
        const auto& a = minutes.visible[i];
        const auto& b = day.visible[i];
        if (last ? a && b && same_bar(*a, *b) && a->close == last->close : !a && !b) continue;
        std::cerr << "FAIL hourly bar " << i << ": expected matching daily bars, close "
                  << (last ? last->close : na<double>()) << ", got 1440="
                  << (a ? a->close : na<double>()) << " and 1D=" << (b ? b->close : na<double>()) << '\n';
        ok = false;
    }
    return ok ? 0 : 1;
}
