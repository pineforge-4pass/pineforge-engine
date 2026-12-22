// Same-instrument request through the real strategy ABI. Publish its five
// values on the chart bar that completes the requested period.
#include <pineforge/checked_settings.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

class FeedRequest final : public source::PineStrategyHost {
public:
    std::string period = "1D";

    FeedRequest() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        declare_outputs(5, 5);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, period, input_tf_, false, false);
    }

    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) {
            requested_ = bar;
            ready_ = true;
        }
    }

    void on_source_bar(const Bar& bar) override {
        if (!outputs_enabled_) return;
        if (bar_index_ == 0) output_run_begin();
        output_bar(bar.timestamp, chart_time_close());
        if (!ready_) return;
        output_value(0, requested_.open);
        output_value(1, requested_.high);
        output_value(2, requested_.low);
        output_value(3, requested_.close);
        output_value(4, requested_.volume);
        ready_ = false;
    }

private:
    Bar requested_{};
    bool ready_ = false;
};

FeedRequest* host(pf_strategy_t state) {
    return static_cast<FeedRequest*>(static_cast<BacktestEngine*>(state));
}

constexpr const char* manifest =
    R"({"outputs":[{"id":"open","index":0},{"id":"high","index":1},{"id":"low","index":2},)"
    R"({"id":"close","index":3},{"id":"volume","index":4}],)"
    R"("schema_version":"pineforge-outputs-manifest/v1",)"
    R"("series":[{"output":"open","slot":0},{"output":"high","slot":1},)"
    R"({"output":"low","slot":2},{"output":"close","slot":3},{"output":"volume","slot":4}]})";
}  // namespace

extern "C" {
pf_strategy_t strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new FeedRequest);
}

void strategy_free(pf_strategy_t state) { delete host(state); }

void strategy_set_input(pf_strategy_t state, const char* key, const char* value) {
    if (std::strcmp(key, "period") == 0) host(state)->period = value;
}

void strategy_set_override(pf_strategy_t, const char*, const char*) {}

void run_backtest_full(pf_strategy_t state, pf_bar_t* bars, int count,
                       const char* input_tf, const char* script_tf, int magnifier,
                       int samples, pf_magnifier_distribution_t distribution, pf_report_t* out) {
    std::vector<pineforge::Bar> chart;
    for (int i = 0; i < count; ++i) {
        const auto& b = bars[i];
        chart.push_back({b.open, b.high, b.low, b.close, b.volume, b.timestamp});
    }
    host(state)->run(chart.data(), count, input_tf, script_tf, magnifier != 0, samples,
                     static_cast<pineforge::MagnifierDistribution>(distribution));
    host(state)->fill_report(reinterpret_cast<pineforge::ReportC*>(out));
}

void report_free(pf_report_t* report) {
    pineforge::BacktestEngine::free_report(reinterpret_cast<pineforge::ReportC*>(report));
}

std::uint32_t strategy_outputs_api_version() { return PF_OUTPUTS_API_VERSION; }

int strategy_outputs_manifest(pf_strategy_t, char* json, size_t capacity, size_t* required,
                              char* error, size_t error_capacity) {
    return pineforge::checked_settings::boundary(error, error_capacity, [&] {
        pineforge::checked_settings::receipt(manifest, json, capacity, required);
    });
}
}  // extern "C"
