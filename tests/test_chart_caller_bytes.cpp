// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace pineforge::source {

struct ReportSinkEquityTestAccess {
    static constexpr std::int64_t day = 86'400'000;
    static constexpr std::int64_t start = 1'704'067'200'000;
    static constexpr int window = CacheDefaults::NativeWindows{}.caller_window_runs;

    struct Bytes {
        std::size_t stretches = 0, edits = 0, flat = 0, tail = 0, extra = 0;

        // Include the other chart keys and the three prefix folds when present.
        template<class Catalog>
        static auto extra_bytes(const Catalog& ids, int) -> decltype(ids.chart_bytes_for_test()) {
            return ids.chart_bytes_for_test();
        }
        template<class Catalog>
        static std::size_t extra_bytes(const Catalog&, long) { return 0; }

        // Count mapped slots too. Conversion to a flat prefix releases the
        // edits, so take each peak while the corresponding table is live.
        void observe(const PineStrategyHost& host) {
            const auto& bars = host.request_caller_ids_.bars();
            const auto& prefix = host.request_chart_prefix_;
            if (bars)
                stretches = std::max(stretches, bars->runs.size() * sizeof(bars->runs[0]));
            edits = std::max(edits, prefix.edits.size() * sizeof(prefix.edits[0]));
            flat = std::max(flat, prefix.rows.size() * sizeof(prefix.rows[0]));
            tail = std::max(tail, host.request_chart_callers_.capacity()
                                 * sizeof(PineStrategyHost::RequestChartCaller));
            extra = std::max(extra, extra_bytes(host.request_caller_ids_, 0));
        }
    };

    struct Script final : PineStrategyHost {
        Bytes peak;
        int bodies = 0, bound = 0, requests = 0, delayed = 0;
        std::uint64_t pending = 0;

        void configure_security_evaluators() override {
            security_eval_states_.clear();
            register_security_eval(0, "1D", input_tf_, false);
        }
        void evaluate_security(int, const Bar&, bool) override { ++requests; }
        void on_source_bar(const Bar& bar) override {
            peak.observe(*this);
            const auto* row = find_chart_caller(bar.timestamp);
            if (bar.timestamp == start + bodies * day && row && row->caller != 0
                && (!pending || pending == row->caller)
                && row->caller == request_active_chart_caller_ && row->interval_index == bodies)
                ++bound;
            // The next input already has a caller when it seals this bar.
            // Check that identity again when the delayed body runs.
            const auto* next = find_chart_caller(bar.timestamp + day);
            pending = next ? next->caller : 0;
            if (pending) ++delayed;
            ++bodies;
        }
    };

    static bool measure(int n, Bytes& bytes) {
        Script host;
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("24x7");
        std::vector<std::int64_t> opens;
        std::vector<double> values(n, 100);
        std::vector<Bar> inputs;
        // Alternate the minute offset to break stretches. A chart without
        // a minute starts a separate tail. End both lengths on full windows.
        const int missing = n / 2 - window + 1;
        for (int i = 0; i < n; ++i) {
            opens.push_back(start + i * day);
            if (i != missing)
                inputs.push_back({100, 100, 100, 100, 100, opens.back() + (i % 2) * 60'000});
        }
        for (const auto* key : {"chart.open", "chart.high", "chart.low", "chart.close", "chart.volume"}) {
            if (!host.set_recorded_series(key, opens.data(), values.data(), n)) {
                std::cerr << "NOT COMPARED " << key << " installed 0/1\n";
                return false;
            }
        }
        host.run(inputs.data(), static_cast<int>(inputs.size()), "1", "1D", true);
        bytes = host.peak;
        // Of n-1 boundaries, two touch the day with no minute input.
        if (host.last_run_status() || !host.last_error().empty() || host.bodies != n
            || host.bound != n || host.delayed != n - 3 || !host.requests
            || !bytes.stretches || !bytes.edits || !bytes.flat) {
            std::cerr << "NOT COMPARED status " << host.last_run_status() << "/0 error '"
                      << host.last_error() << "'/'' bodies " << host.bodies << '/' << n
                      << " bound " << host.bound << '/' << n << " delayed " << host.delayed
                      << '/' << n - 3 << " requests " << host.requests
                      << "/>0 stretches " << bytes.stretches << "/>0 edits " << bytes.edits
                      << "/>0 flat " << bytes.flat << "/>0\n";
            return false;
        }
        std::cout << "bars " << n << " peak bytes: stretches " << bytes.stretches
                  << " edits " << bytes.edits << " flat " << bytes.flat << " tail " << bytes.tail
                  << " extra " << bytes.extra << " shared owner " << sizeof(PineStrategyHost::BarCallers)
                  << '\n';
        std::cout << "hash " << n << ' ' << host.broker_state_hash() << '\n';
        return true;
    }

    static int check() {
        constexpr int n = 32'768;
        Bytes a, b;
        if (!measure(n, a) || !measure(2 * n, b)) return 2;
        if (b.stretches == 2 * a.stretches && b.edits == 2 * a.edits && b.flat == 2 * a.flat) {
            std::cerr << "FAIL chart caller bytes doubled: stretches, edits and flat prefix\n";
            return 1;
        }
        if (b.stretches != a.stretches || b.edits != a.edits || b.flat != a.flat
            || b.tail != a.tail || b.extra != a.extra) {
            std::cerr << "FAIL chart caller peaks differ at N and 2N\n";
            return 1;
        }
        std::cout << "PASS chart caller peaks equal at N and 2N\n";
        return 0;
    }
};

} // namespace pineforge::source

int main() {
    return pineforge::source::ReportSinkEquityTestAccess::check();
}
