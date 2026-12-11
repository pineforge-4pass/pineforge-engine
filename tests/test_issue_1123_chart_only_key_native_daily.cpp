// Not measured on TradingView: invented bars; the expected values follow the rule stated in #1123.
#include <pineforge/na.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t day = 86'400'000;
constexpr std::int64_t monday = 74 * day;
constexpr int days = 3 * 7;

// On a daily chart: request.security(syminfo.tickerid, "W", ta.ema(close, 3)).
struct WeeklyEma final : source::PineStrategyHost {
    ta::EMA ema{3};
    std::vector<double> closes;
    std::vector<double> values;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
    }

    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete) return;
        const double value = ema.compute(bar.close);
        if (bar.timestamp >= monday && bar.timestamp < monday + days * day) {
            closes.push_back(bar.close);
            values.push_back(value);
        }
    }

    void on_source_bar(const Bar&) override {}

    bool routed() const {
        const auto view = native_state();
        return view.spec && !view.spec->subscriptions.empty();
    }
};

bool expect(const char* row, const char* field, double got, double wanted) {
    std::cout << row << ' ' << field << ": got " << got << ", expected " << wanted << '\n';
    if (got == wanted || (std::isnan(got) && std::isnan(wanted))) return true;
    std::cerr << "FAIL " << row << ' ' << field << '\n';
    return false;
}

bool check(const char* row, bool native, bool key) {
    std::vector<Bar> chart, daily;
    // Start the native history one day earlier. The fourth Monday closes the third week.
    for (int i = -1; i <= days; ++i) {
        const auto stamp = monday + i * day;
        const int week = i < 0 ? 0 : i / 7;
        const double a = 6 + 6 * week;
        const double b = 16 + 8 * week;
        if (i >= 0) chart.push_back({a, a, a, a, 1.0, stamp});
        daily.push_back({b, b, b, b, 1.0, stamp});
    }

    WeeklyEma host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    if (key) host.set_syminfo_metadata("security_chart_only_range", 1.0);
    if (native && !expect(row, "feed installed", host.set_native_security_feed(
            "1D", daily.data(), static_cast<int>(daily.size())), true)) return false;
    host.run(chart.data(), static_cast<int>(chart.size()), "D", "D");
    if (!expect(row, "run succeeded", host.last_error().empty(), true)) return false;
    // Derived from the measured rule: a feed with bars before the chart uses the adapter on every chart interval.
    bool ok = expect(row, "native route", host.routed(), false);
    if (!expect(row, "completed weeks", host.values.size(), 3)) {
        std::cerr << "NOT COMPARED " << row << ": completed weeks " << host.values.size()
                  << ", expected 3\n";
        return false;
    }

    // The first two EMAs are absent; the third is the mean of the three closes.
    const double chart_ema[] = {na<double>(), na<double>(), (6 + 12 + 18) / 3.0};
    // expectation corrected: 16,20,26 -> na,na,24, because the native closes also seed at three.
    const double native_ema[] = {na<double>(), na<double>(), (16 + 24 + 32) / 3.0};
    for (std::size_t i = 0; i < 3; ++i) {
        ok &= expect(row, "weekly close", host.closes[i], native ? 16 + 8 * i : 6 + 6 * i);
        ok &= expect(row, "weekly EMA", host.values[i], native ? native_ema[i] : chart_ema[i]);
    }
    return ok;
}

}  // namespace

int main() {
    bool ok = check("native without key", true, false);
    ok &= check("native with key", true, true);
    ok &= check("chart with key", false, true);
    return ok ? 0 : 1;
}
