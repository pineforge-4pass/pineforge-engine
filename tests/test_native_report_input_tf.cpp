#include "replay_fixture.hpp"

#include <pineforge/selected_window.h>

#include <cstdint>
#include <iostream>

int main() {
    replay_fixture::Scenario scenario;
    const auto callbacks = replay_fixture::callbacks_for(scenario);
    scenario.handle = strategy_native_host_create_v1(&callbacks);
    if (!scenario.handle) {
        std::cerr << "NOT COMPARED: null host, expected a valid handle\n";
        return 1;
    }

    const auto bars = replay_fixture::bars_for({100, 100, 107, 109, 120, 116, 130, 140});
    const auto ext = replay_fixture::report_policy();
    const auto run = [&](const char* row) {
        const auto spec = replay_fixture::spec_for(scenario, "1", "1");
        std::uint32_t error = 0;
        const int configured = strategy_configure_native_ext_result_v1(
            scenario.handle, &spec, &ext, &error, nullptr);
        if (configured != PF_NATIVE_OK) {
            std::cerr << row << " NOT COMPARED: configure " << configured << ", expected 0\n";
            return false;
        }
        pf_report_t report{};
        const int status = strategy_native_run_v1(
            scenario.handle, bars.data(), static_cast<int>(bars.size()), &report);
        const int seconds = report.input_tf_seconds;
        strategy_native_report_free_v1(&report);
        if (status != PF_NATIVE_OK) {
            std::cerr << row << " NOT COMPARED: run " << status << ", expected 0\n";
            return false;
        }
        if (seconds != 60)
            std::cerr << row << " FAIL: input_tf_seconds " << seconds << ", expected 60\n";
        return seconds == 60;
    };

    const bool full = run("FULL");
    const pf_selected_window_config_v1 window{
        sizeof(window), 1, bars.front().timestamp, bars.back().timestamp + replay_fixture::kStep};
    const int setup = strategy_set_selected_window_v1(scenario.handle, &window);
    if (setup != 0) {
        std::cerr << "SELECTED NOT COMPARED: window setup " << setup << ", expected 0\n";
        return 1;
    }
    const bool selected = run("SELECTED");
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof(counts);
    counts.version = 1;
    const int status = strategy_selected_window_counts_v1(scenario.handle, &counts);
    if (status != 0 || counts.window_input_bars != bars.size()) {
        std::cerr << "SELECTED NOT COMPARED: counts status " << status << ", expected 0; bars "
                  << counts.window_input_bars << ", expected " << bars.size() << '\n';
        return 1;
    }
    return full && selected ? 0 : 1;
}
