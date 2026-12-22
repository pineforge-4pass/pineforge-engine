// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

namespace pineforge::source {

struct ReportSinkEquityTestAccess {
    static constexpr int days = 65;
    static constexpr std::int64_t day = 86'400'000;
    static constexpr std::int64_t start = 1'704'067'200'000;
    static constexpr std::size_t small = 4, wide = 512;

    struct Read {
        int bodies;
        std::size_t recorded;
        std::uint64_t digest;
    };

    struct Script final : PineStrategyHost {
        int bodies = 0, requests = 0;
        mutable std::vector<Read> reads;

        void configure_security_evaluators() override {
            security_eval_states_.clear();
            register_security_eval(0, "1D", input_tf_, false);
        }
        void evaluate_security(int, const Bar&, bool) override { ++requests; }
        void on_source_bar(const Bar& bar) override {
            if (bar.timestamp == start + bodies * day) ++bodies;
        }
        // A refresh overwrites the just-recorded row. Observe the original
        // read as well, without causing any extra reads inside the run.
        std::uint64_t broker_state_hash_projection() const override {
            const auto digest = PineStrategyHost::broker_state_hash_projection();
            reads.push_back({bodies, broker_state_hashes_.size(), digest});
            return digest;
        }
        const auto& recorded() const { return broker_state_hashes_; }
    };

    // Before prefix retirement, the same small window must actually spill.
    template<class Bars>
    static auto retired(const Bars& bars, int) -> decltype(bars.retired_charts()) {
        return bars.retired_charts();
    }
    template<class Bars>
    static std::optional<std::size_t> retired(const Bars&, long) { return std::nullopt; }

    static bool storage(const Script& host, std::size_t window) {
        const auto& bars = host.request_caller_ids_.bars();
        if (!bars) {
            std::cerr << "NOT COMPARED window=" << window << " caller history absent/present\n";
            return false;
        }
        const std::optional<std::size_t> past = retired(*bars, 0);
        const auto live = host.request_chart_prefix_.count + host.request_chart_callers_.size();
        const bool spilled = bars->runs.size() && !bars->runs.resident_bytes();
        const bool exercised = window == wide
            ? live == days && bars->used > small && !spilled
            : past ? *past > 0 && live > 0 : bars->used > small && spilled;
        if (live + past.value_or(0) == days && exercised) return true;
        std::cerr << "NOT COMPARED window=" << window << " charts=" << live << '+'
                  << past.value_or(0) << '/' << days << " stretches=" << bars->used
                  << " spilled=" << spilled << " expected "
                  << (window == wide ? "all resident" : past ? "retired prefix" : "spilled stretches")
                  << '\n';
        return false;
    }

    static bool run(Script& host, int minutes, std::size_t window) {
        CacheDefaults::NativeWindows windows;
        windows.caller_window_runs = window;
        CacheDefaults{}.apply_native(host, windows);
        host.set_broker_state_hash_recording(true);
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("24x7");
        std::vector<std::int64_t> opens;
        std::vector<double> values(days, 100);
        std::vector<Bar> inputs;
        // Alternate the input offset to break every stretch. Each chart
        // has an input, so a large window never needs to split the tail.
        for (int i = 0; i < days; ++i) {
            opens.push_back(start + i * day);
            for (int j = 0; j < minutes; ++j)
                inputs.push_back({100, 100, 100, 100, 100, opens.back() + (i % 2 + j) * 60'000});
        }
        for (const auto* key : {"chart.open", "chart.high", "chart.low", "chart.close", "chart.volume"}) {
            if (!host.set_recorded_series(key, opens.data(), values.data(), days)) {
                std::cerr << "NOT COMPARED " << key << " installed 0/1\n";
                return false;
            }
        }
        host.run(inputs.data(), static_cast<int>(inputs.size()), "1", "1D", true);
        if (host.last_run_status() || !host.last_error().empty() || host.bodies != days
            || !host.requests || host.recorded().size() != days || host.reads.size() != 2 * days) {
            std::cerr << "NOT COMPARED minutes=" << minutes << " window=" << window
                      << " status=" << host.last_run_status() << "/0 error='" << host.last_error()
                      << "'/'' bodies=" << host.bodies << '/' << days << " requests=" << host.requests
                      << "/>0 rows=" << host.recorded().size() << '/' << days
                      << " reads=" << host.reads.size() << '/' << 2 * days << '\n';
            return false;
        }
        if (!storage(host, window)) return false;
        (void)host.broker_state_hash();
        if (host.reads.size() != 2 * days + 1) {
            std::cerr << "NOT COMPARED final reads=" << host.reads.size() << '/' << 2 * days + 1 << '\n';
            return false;
        }
        for (std::size_t i = 0; i < host.reads.size(); ++i) {
            const auto& read = host.reads[i];
            const int body = i == 2 * days ? days : static_cast<int>(i / 2) + 1;
            if (read.bodies != body || read.recorded != (i + 1) / 2) {
                std::cerr << "NOT COMPARED read=" << i << " body=" << read.bodies << '/' << body
                          << " recorded=" << read.recorded << '/' << (i + 1) / 2 << '\n';
                return false;
            }
            if (i % 2 && host.recorded()[i / 2] != read.digest) {
                std::cerr << "FAIL window=" << window << " body=" << body << " recorded/refresh="
                          << host.recorded()[i / 2] << '/' << read.digest << '\n';
                return false;
            }
        }
        return true;
    }

    static bool compare(int minutes) {
        Script compact, control;
        if (!run(compact, minutes, small) || !run(control, minutes, wide)) return false;
        if (compact.requests != control.requests) {
            std::cerr << "NOT COMPARED requests=" << compact.requests << '/' << control.requests << '\n';
            return false;
        }
        for (std::size_t i = 0; i < compact.reads.size(); ++i) {
            const auto& a = compact.reads[i];
            const auto& b = control.reads[i];
            if (a.digest != b.digest) {
                std::cerr << "FAIL minutes=" << minutes << " read=" << i << " body=" << a.bodies
                          << " digest=" << a.digest << '/' << b.digest << '\n';
                return false;
            }
        }
        std::cout << "PASS minutes=" << minutes << " matching digest reads=" << compact.reads.size() << '\n';
        return true;
    }
};

} // namespace pineforge::source

int main() {
    using Access = pineforge::source::ReportSinkEquityTestAccess;
    return Access::compare(1) && Access::compare(2) ? 0 : 1;
}
