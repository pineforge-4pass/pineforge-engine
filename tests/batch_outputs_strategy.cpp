// SPDX-License-Identifier: Apache-2.0
// Records outputs in the shape that the test names: how many rows and series,
// and how often an event comes. It keeps no bar and no value itself. When the
// test asks for it, the report has its equity at every bar, its list of outputs
// is wrong, somebody stops the program on a bar, a command runs between the run
// and the report, or no memory is left for the report.
#include <pineforge/checked_settings.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <array>
#include <climits>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <list>
#include <new>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;

std::string given(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}
int number(const char* name, int otherwise) {
    const auto value = given(name);
    return value.empty() ? otherwise : std::stoi(value);
}

class OutputsStrategy final : public NativeStrategyHost {
    static constexpr int colour = 1, gaps = 2; // two slots with values of their own kind
    const int series_ = number("TEST_SERIES", 10), every_ = number("TEST_EVENT_EVERY", 10);
    const int stop_ = number("TEST_STOP_AT", -1);
    int bar_ = 0;

    double value(int slot, int bar, double close) const {
        if (slot == colour && bar % 1000 == 999) return 1.5; // a report shows its whole part
        if (slot == colour) return bar % 2 ? 4294901760. : 16777215.;
        if (slot == gaps && bar % 3 == 0) return std::numeric_limits<double>::quiet_NaN();
        return close + slot / 7.;
    }

public:
    std::string manifest;
    std::uint64_t runs = 0;
    int last = 0; // the last bar that is recorded
    std::list<std::array<char, 4000>> taken; // small blocks, so that nothing is left at the end

    OutputsStrategy() {
        declare_outputs(series_, 3, 2);
        const auto wrong = given("TEST_WRONG");
        manifest = R"({"constants":[{"index":0,"output":"h"},{"encoding":"rgba-u32","index":1,"output":"h"}],)"
                   R"("message_format":"pineforge/v1","outputs":[{"id":"p","index":0,"kind":"plot"},)"
                   R"({"freq":"once_per_bar","id":"a","index":)" + std::string(wrong == "event" ? "7" : "1") +
                   R"(,"kind":"alert"},{"id":"h","index":2,"kind":"hline","price":{"constant":0}}],)"
                   R"("schema_version":"pineforge-outputs-manifest/v1","series":[)";
        // The last slot comes first.
        for (int slot = series_ - 1; slot >= 0; --slot) {
            manifest += R"({"output":"p","slot":)" + std::to_string(slot || wrong != "slot" ? slot : series_);
            if (slot == colour) manifest += R"(,"encoding":"rgba-u32")";
            manifest += slot ? "}," : "}";
        }
        manifest += "]}";
    }

    void on_native_run_begin() override {
        output_run_begin();
        bar_ = 0;
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        const int index = bar_++;
        if (index == stop_) std::raise(SIGTERM);
        if (!outputs_enabled_ || index > last) return;
        output_bar(context.script_bar_open_ms, context.script_interval.next_period_open_ms);
        for (int slot = 0; slot < series_; ++slot) output_value(slot, value(slot, index, bar.close));
        output_constant(0, 50.5);
        output_constant(1, 4278190335.);
        if (index % every_ == 0 || index == last)
            output_event(1, bar.close, "bar " + std::to_string(index) +
                                           " \"up\"\r\n\t\\ \xC3\xA9 \xF0\x9F\x93\x88");
    }
};

OutputsStrategy& host_of(pf_strategy_t state) {
    return *static_cast<OutputsStrategy*>(static_cast<BacktestEngine*>(state));
}
} // namespace

extern "C" {
pf_strategy_t strategy_create(const char*) {
    try { return static_cast<BacktestEngine*>(new OutputsStrategy()); }
    catch (...) { return nullptr; }
}
void strategy_free(pf_strategy_t state) { delete &host_of(state); }
void strategy_set_input(pf_strategy_t, const char*, const char*) {}
void strategy_set_override(pf_strategy_t, const char*, const char*) {}

void run_backtest_full(pf_strategy_t state, pf_bar_t* bars, int count, const char* input_tf,
                       const char* script_tf, int, int, pf_magnifier_distribution_t,
                       pf_report_t* report) {
    auto& host = host_of(state);
    try {
        host.last = std::min(count, number("TEST_ROWS", INT_MAX)) - 1;
        NativeRunSpec spec;
        spec.identity.session_key = "batch-outputs";
        spec.identity.run_number = ++host.runs;
        spec.input_tf = input_tf;
        spec.script_tf = script_tf;
        spec.ticker = "MOCK";
        spec.tickerid = "TEST:MOCK";
        spec.type = "crypto";
        spec.currency = "USD";
        spec.basecurrency = "ABC";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 10000.;
        spec.point_value = spec.account_fx = 1.;
        spec.price_tick = .01;
        // By itself such a run leaves the curve to its host, and this one writes none.
        if (!given("TEST_CURVE").empty()) spec.report_policy = NativeReportPolicy::KernelRecorded;
        if (host.configure_native(spec).status != NativeSetupStatus::Applied)
            throw std::runtime_error("the settings of the run were refused");
        host.run(reinterpret_cast<const Bar*>(bars), count);
        host.fill_report(reinterpret_cast<ReportC*>(report));
        const auto command = given("TEST_AFTER_RUN");
        if (!command.empty() && std::system(command.c_str()) != 0)
            throw std::runtime_error("the command after the run failed");
        if (!given("TEST_TAKE_MEMORY").empty()) {
            try {
                for (;;) host.taken.emplace_back();
            } catch (const std::bad_alloc&) {}
        }
    } catch (const std::exception& error) {
        note_run_failure(host, "run_backtest_full", error);
    }
}
void report_free(pf_report_t* report) {
    BacktestEngine::free_report(reinterpret_cast<ReportC*>(report));
}
uint32_t strategy_outputs_api_version() { return PF_OUTPUTS_API_VERSION; }
int strategy_outputs_manifest(pf_strategy_t state, char* json, size_t capacity,
                              size_t* required, char* error, size_t error_capacity) {
    return checked_settings::boundary(error, error_capacity, [&] {
        checked_settings::require(state != nullptr, "null strategy");
        checked_settings::receipt(host_of(state).manifest, json, capacity, required);
    });
}
} // extern "C"
