// Row X of test_issue_1192_requested_ema_default_seeding: the request of
// issue #1192 as a strategy module. A "60" ta.ema(close, 3) requested from a
// 15-minute chart, with nothing declared about its seeding, created and run
// through the module's exported C functions (the form of
// entry_quantity_strategy.cpp). The row loads this module, runs it on the
// test's own feed and reads the requested EMA back through the issue_1192_*
// exports below.
#include <pineforge/engine.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {

class RequestedEmaModule final : public pineforge::source::PineStrategyHost {
public:
    pineforge::ta::EMA sec_ema_{3};
    std::vector<std::int64_t> htf_opens;
    std::vector<double> htf_emas;
    // Did native_series_bar(0) ever answer during a chart bar? Only the
    // kernel's pump fills that accessor.
    bool series_seen = false;
    // The text issue_1192_last_error answers, kept until the next call.
    std::string error_text;

    RequestedEmaModule() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        htf_opens.clear();
        htf_emas.clear();
        series_seen = false;
        sec_ema_ = pineforge::ta::EMA(3);
        register_security_eval(0, "60", input_tf_, /*lookahead_on=*/false,
                               /*gaps_on=*/false);
    }

    void evaluate_security(int sec_id, const pineforge::Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        if (!htf_opens.empty() && htf_opens.back() == bar.timestamp) return;
        htf_opens.push_back(bar.timestamp);
        htf_emas.push_back(sec_ema_.compute(bar.close));
    }

    void on_source_bar(const pineforge::Bar&) override {
        if (native_series_bar(0).has_value()) series_seen = true;
    }

    // The series the running (or completed) spec names: the kernel stepped them.
    int kernel_series() const {
        const auto view = native_state();
        return view.spec != nullptr ? static_cast<int>(view.spec->subscriptions.size()) : 0;
    }
};

RequestedEmaModule& host(pf_strategy_t state) {
    return *static_cast<RequestedEmaModule*>(
        static_cast<pineforge::BacktestEngine*>(state));
}

}  // namespace

extern "C" {

PF_API pf_strategy_t strategy_create(const char*) {
    try {
        return static_cast<pineforge::BacktestEngine*>(new RequestedEmaModule);
    } catch (...) {
        return nullptr;
    }
}

PF_API void strategy_free(pf_strategy_t state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}

// The run is entered on the kernel type, as a caller that names no source
// class enters it. A null report is not filled.
PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                             const char* input_tf, const char* script_tf,
                             int magnifier, int samples, int distribution,
                             pineforge::ReportC* out) {
    pineforge::BacktestEngine& engine = *static_cast<pineforge::BacktestEngine*>(state);
    engine.run(bars, count, input_tf, script_tf, magnifier != 0, samples,
               static_cast<pineforge::MagnifierDistribution>(distribution));
    if (out != nullptr) host(state).fill_report(out);
}

PF_API void report_free(pineforge::ReportC* out) {
    pineforge::BacktestEngine::free_report(out);
}

// The requested EMA at each completed hourly bar of the last run: copies the
// first min(capacity, n) values into out and answers n.
PF_API int issue_1192_requested_emas(pf_strategy_t state, double* out, int capacity) {
    const RequestedEmaModule& module = host(state);
    const int count = static_cast<int>(module.htf_emas.size());
    for (int i = 0; i < count && i < capacity; ++i)
        out[i] = module.htf_emas[static_cast<std::size_t>(i)];
    return count;
}

// How many series the last run's spec names: 1 when the kernel stepped the
// request, 0 when this host's own drive did.
PF_API int issue_1192_kernel_series(pf_strategy_t state) {
    return host(state).kernel_series();
}

// 1 when the kernel's series answered in a chart bar of the last run.
PF_API int issue_1192_series_seen(pf_strategy_t state) {
    return host(state).series_seen ? 1 : 0;
}

// The last run's error text, empty when it completed. The pointer holds until
// the next call on this handle.
PF_API const char* issue_1192_last_error(pf_strategy_t state) {
    RequestedEmaModule& module = host(state);
    module.error_text = module.last_error();
    return module.error_text.c_str();
}

}  // extern "C"
