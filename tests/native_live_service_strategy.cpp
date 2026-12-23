#include <pineforge/engine.hpp>
#include <pineforge/map.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>

class ServiceExample final : public pineforge::source::PineStrategyHost {
    // Makes a list of the kind and size that the driver names. Generated code asks for the
    // room of an array like this.
    void fill(const std::string& kind, int size) const {
        if (kind == "matrix_elements") {
            (void)pineforge::NumericMatrix::new_(1, size);
        } else if (kind == "map_pairs") {
            auto pairs = pineforge::PineMap<int, int>::new_();
            for (int i = 0; i < size; ++i) (void)pairs.put(i, i);
        } else if (const auto most = array_elements_limit(); static_cast<std::size_t>(size) > most) {
            const auto text = "Array is too large. Maximum size is " + std::to_string(most) + ".";
            pineforge::pine_limit_stop("array_elements", static_cast<std::int64_t>(most), text.c_str());
        }
    }

    // How far a price has to go past a limit. No receipt of this module names it.
    static const char* limit_ticks() { return std::getenv("PINEFORGE_TEST_LIMIT_TICKS"); }

public:
    ServiceExample() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_value = 1;
        if (limit_ticks()) config.backtest_fill_limits_assumption = std::atoi(limit_ticks());
        configure_pine_strategy(config);
    }
    void on_source_bar(const pineforge::Bar&) override {
        if (limit_ticks()) {
            if (bar_index_ == 0) strategy_entry("Long", true, 100);
            return;
        }
        if (bar_index_ % 4 == 1) strategy_entry("Long", true);
        if (bar_index_ % 4 == 3) strategy_close_all();
        if (const auto* kind = std::getenv("PINEFORGE_TEST_LIST"); kind && bar_index_ == 1)
            fill(kind, std::atoi(std::getenv("PINEFORGE_TEST_LIST_SIZE")));
        const auto* gate = std::getenv("PINEFORGE_TEST_MESSAGE_GATE");
        if (!gate || bar_index_ != 1) return;
        std::ofstream(gate).put('1');
        while (!std::filesystem::exists(std::string(gate) + ".resume")) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
};

extern "C" {
PF_API void* strategy_create(const char*) { return new ServiceExample; }
PF_API void strategy_free(void* state) { delete static_cast<ServiceExample*>(state); }
PF_API void strategy_set_input(void* state, const char* key, const char* value) {
    static_cast<ServiceExample*>(state)->set_input(key, value);
}
PF_API void strategy_set_override(void*, const char*, const char*) {}
PF_API void run_backtest(void* state, pineforge::Bar* bars, int count, pineforge::ReportC* report) {
    auto* strategy = static_cast<ServiceExample*>(state);
    strategy->run(bars, count);
    strategy->fill_report(report);
}
PF_API void run_backtest_full(void* state, pineforge::Bar* bars, int count, const char* input_tf,
    const char* script_tf, int magnifier, int samples, int distribution, pineforge::ReportC* report) {
    auto* strategy = static_cast<ServiceExample*>(state);
    strategy->run(bars, count, input_tf ? input_tf : "", script_tf ? script_tf : "", magnifier != 0,
        samples, static_cast<pineforge::MagnifierDistribution>(distribution));
    strategy->fill_report(report);
}
PF_API void report_free(pineforge::ReportC* report) { pineforge::BacktestEngine::free_report(report); }
PF_API int native_example_abi_version() { return pf_abi_version(); }
}
