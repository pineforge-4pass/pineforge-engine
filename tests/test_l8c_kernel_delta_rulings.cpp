// A39 P1-21/P1-22: pin the accepted generic diagnostics and the legacy
// mutation-refusal order.
#include <pineforge/native_host.hpp>

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;

#define CHECK(expr) do {                                                        \
    ++checks;                                                                   \
    if (!(expr)) {                                                              \
        ++failures;                                                             \
        std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #expr);           \
    }                                                                           \
} while (false)

NativeRunSpec spec_for(const std::string& key) {
    NativeRunSpec spec;
    spec.identity = {key, 1};
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.ticker = "X";
    spec.tickerid = "TEST:X";
    spec.type = "crypto";
    spec.currency = "USD";
    spec.basecurrency = "USD";
    spec.description = key;
    spec.volumetype = "base";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.chart_timezone = "UTC";
    spec.initial_capital = 10'000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    return spec;
}

class NativeProbe final : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

void accepted_generic_diagnostic_counters() {
    NativeProbe host;
    CHECK(host.configure_native(spec_for("diag-counters")).status
          == NativeSetupStatus::Applied);
    const Bar bars[] = {
        {100.0, 100.0, 100.0, 100.0, 1.0, 60'000},
        {101.0, 101.0, 101.0, 101.0, 1.0, 120'000},
        {102.0, 102.0, 102.0, 102.0, 1.0, 180'000},
    };
    host.run(bars, 3, "1", "1");
    ReportC report{};
    host.fill_report(&report);
    CHECK(report.input_bars_processed == 3);
    CHECK(report.script_bars_processed == 3);
    BacktestEngine::free_report(&report);
}

void realtime_fx_mutation_latches_before_the_api_refusal() {
    NativeProbe host;
    CHECK(host.configure_native(spec_for("fx-refusal-order")).status
          == NativeSetupStatus::Applied);
    const Bar warmup[] = {{100.0, 100.0, 100.0, 100.0, 1.0, 60'000}};
    CHECK(host.stream_begin(warmup, 1, "1", "1"));
    const std::int64_t times[] = {60'000};
    const double rates[] = {1.25};
    bool threw = false;
    try {
        (void)host.set_account_currency_fx_series(times, rates, 1);
    } catch (const std::runtime_error& error) {
        threw = std::string(error.what())
            == "native host refuses source mutation: set_account_currency_fx_series";
    }
    CHECK(threw);
    CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(host.native_state().failure.code == NativeFailureCode::UnsupportedSource);
}

} // namespace

int main(int argc, char** argv) {
    const std::string selected = argc > 1 ? argv[1] : "all";
    if (selected == "all" || selected == "p1-21")
        accepted_generic_diagnostic_counters();
    if (selected == "all" || selected == "p1-22")
        realtime_fx_mutation_latches_before_the_api_refusal();
    std::printf("L8c kernel delta rulings: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
