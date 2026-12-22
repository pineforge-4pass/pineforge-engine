// The strategy that test_run_json_process_memory.py runs under a memory limit.
// Its inputs choose what the run holds:
//   symbols  the closes of this many other symbols, TEST:S0 up, on one-minute bars
//   trades   this many closed trades, one for each bar from the second bar on
//   list     this many numbers added to the script's own list on every bar
#include <pineforge/engine.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdlib>
#include <exception>
#include <limits>
#include <string>
#include <vector>

namespace {

class MemoryStrategy final : public pineforge::source::PineStrategyHost {
public:
    int symbols = 0;
    int trades = 0;
    int list = 0;

    MemoryStrategy() {
        configure_pine_strategy({});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        closes_.assign(static_cast<std::size_t>(symbols), 0.0);
        own_list_.clear();
        for (int i = 0; i < symbols; ++i)
            register_security_eval(i, "TEST:S" + std::to_string(i), "1", input_tf_,
                                   false, false, false);
    }

    void evaluate_security(int request, const pineforge::Bar& bar, bool) override {
        closes_[static_cast<std::size_t>(request)] = bar.close;
    }

    void on_source_bar(const pineforge::Bar&) override {
        own_list_.insert(own_list_.end(), static_cast<std::size_t>(list), 1.0);
        if (bar_index_ < trades) {
            // Every entry reverses the one before it and closes its trade. The
            // quantity comes from the requested closes, so the report shows them.
            double quantity = 1.0;
            for (const double close : closes_) quantity += close;
            constexpr double unset = std::numeric_limits<double>::quiet_NaN();
            const bool is_long = bar_index_ % 2 == 0;
            strategy_entry(is_long ? "L" : "S", is_long, unset, unset, quantity);
        } else if (trades > 0 && bar_index_ == trades) {
            strategy_close(trades % 2 != 0 ? "L" : "S");
        }
    }

private:
    std::vector<double> closes_;
    std::vector<double> own_list_;
};

MemoryStrategy& host(pf_strategy_t state) {
    return *static_cast<MemoryStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
}

}  // namespace

extern "C" {

PF_API pf_strategy_t strategy_create(const char*) {
    try {
        return static_cast<pineforge::BacktestEngine*>(new MemoryStrategy);
    } catch (...) {
        return nullptr;
    }
}

PF_API void strategy_free(pf_strategy_t state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}

PF_API void strategy_set_input(pf_strategy_t state, const char* key, const char* value) {
    const std::string name = key;
    if (name == "symbols") host(state).symbols = std::atoi(value);
    if (name == "trades") host(state).trades = std::atoi(value);
    if (name == "list") host(state).list = std::atoi(value);
}

PF_API void strategy_set_override(pf_strategy_t, const char*, const char*) {}

PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                              const char* input_tf, const char* script_tf,
                              int magnifier, int samples, int distribution,
                              pineforge::ReportC* out) {
    auto& strategy = host(state);
    try {
        strategy.run(bars, count, input_tf, script_tf, magnifier != 0, samples,
                     static_cast<pineforge::MagnifierDistribution>(distribution));
        strategy.fill_report(out);
    } catch (const std::exception& error) {
        pineforge::note_run_failure(strategy, "run_backtest_full", error);
    } catch (...) {
        pineforge::note_run_failure_unknown(strategy, "run_backtest_full");
    }
}

PF_API void report_free(pineforge::ReportC* out) {
    pineforge::BacktestEngine::free_report(out);
}

}  // extern "C"
