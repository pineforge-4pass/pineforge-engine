// SPDX-License-Identifier: Apache-2.0
// A run keeps the numbers of two bars of its chart. Where the first input of the next bar shows
// that a bar is over, that bar is calculated before the input gets a number, so its script finds
// its own number and none behind it. A run of twice the length holds as many rows as the shorter
// one.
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

    struct Script final : PineStrategyHost {
        std::size_t bars = 0, bytes = 0; // the most at one time
        int bodies = 0, bound = 0, requests = 0, early = 0;

        void configure_security_evaluators() override {
            security_eval_states_.clear();
            register_security_eval(0, "1D", input_tf_, false);
        }
        void evaluate_security(int, const Bar&, bool) override { ++requests; }
        void on_source_bar(const Bar& bar) override {
            bars = std::max(bars, request_chart_callers_.size());
            bytes = std::max(bytes, request_chart_callers_.capacity() * sizeof(RequestChartCaller)
                                    + request_caller_ids_.rows().capacity() * sizeof(RequestCallerIds::Row));
            const auto* row = find_chart_caller(bar.timestamp);
            if (bar.timestamp == start + bodies * day && row && row->caller != 0
                && row->caller == request_active_chart_caller_ && row->interval_index == bodies)
                ++bound;
            if (const auto* next = find_chart_caller(bar.timestamp + day); next && next->caller != 0) ++early;
            ++bodies;
        }
    };

    static bool measure(int n, std::size_t& bytes) {
        Script host;
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("24x7");
        std::vector<Bar> chart, inputs;
        // One bar of the chart has no minute.
        const int missing = n / 2;
        for (int i = 0; i < n; ++i) {
            chart.push_back({100, 100, 100, 100, 100, start + i * day});
            if (i != missing)
                inputs.push_back({100, 100, 100, 100, 100, chart.back().timestamp + (i % 2) * 60'000});
        }
        if (!host.set_chart_bars(chart.data(), n)) {
            std::cerr << "NOT COMPARED chart bars installed 0/1\n";
            return false;
        }
        host.run(inputs.data(), static_cast<int>(inputs.size()), "1", "1D", true);
        bytes = host.bytes;
        if (host.last_run_status() || !host.last_error().empty() || host.bodies != n
            || host.bound != n || host.early || !host.requests || host.bars != 2) {
            std::cerr << "FAIL status " << host.last_run_status() << "/0 error '"
                      << host.last_error() << "'/'' bodies " << host.bodies << '/' << n
                      << " bound " << host.bound << '/' << n << " bodies with the next bar's number "
                      << host.early << "/0 requests " << host.requests
                      << "/>0 chart bars kept " << host.bars << "/2\n";
            return false;
        }
        std::cout << "bars " << n << " peak bytes " << bytes << '\n';
        return true;
    }

    static int check() {
        constexpr int n = 2'048;
        std::size_t a = 0, b = 0;
        if (!measure(n, a) || !measure(2 * n, b)) return 1;
        if (a != b) {
            std::cerr << "FAIL caller peaks differ at N and 2N: " << a << '/' << b << '\n';
            return 1;
        }
        std::cout << "PASS caller peaks equal at N and 2N\n";
        return 0;
    }
};

} // namespace pineforge::source

int main() {
    return pineforge::source::ReportSinkEquityTestAccess::check();
}
