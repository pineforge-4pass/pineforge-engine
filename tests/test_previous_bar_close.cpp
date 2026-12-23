// The close one bar back, as an indicator reads it while the engine runs: the
// chart's round the script's bar, a request's own round each of its bars. The
// true range of a call that skips bars reads it.
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace pineforge;

int failures = 0;

void check(const std::string& what, long long bar, double got, double want) {
    if (is_na(want) ? is_na(got) : got == want) return;
    ++failures;
    std::printf("FAIL %s, bar %lld: got %.17g, want %.17g\n", what.c_str(), bar, got, want);
}

// A chart of one-minute bars with a request for three minutes. One bar in
// three reaches the tr of its context.
class Host final : public source::PineStrategyHost {
public:
    Host(const std::vector<Bar>& bars, bool lookahead) : bars_(bars), lookahead_(lookahead) {}
    int chart_ranges = 0, requested_ranges = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "3", input_tf_, lookahead_, false);
    }
    void on_source_bar(const Bar& bar) override {
        const long long number = ta::bar_context().bar_index;
        read("the chart", bar, number ? bars_[number - 1].close : na<double>(),
             history_advances_new_bar(), chart_, chart_ranges);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool) override {
        const long long number = ta::bar_context().bar_index;
        read("the request", bar, number ? bars_[3 * number - 1].close : na<double>(),
             security_series_slot_is_new(sec_id), requested_, requested_ranges);
    }

private:
    void read(const std::string& where, const Bar& bar, double before, bool opens, ta::TR& tr, int& ranges) {
        const long long number = ta::bar_context().bar_index;
        check(where, number, ta::previous_bar_close(), before);
        if (number % 3 != 1) return;
        ++ranges;
        const double got = opens ? tr.compute(bar.high, bar.low, bar.close)
                                 : tr.recompute(bar.high, bar.low, bar.close);
        check("tr on " + where, number, got,
              std::max({bar.high - bar.low, std::abs(bar.high - before), std::abs(bar.low - before)}));
    }

    const std::vector<Bar>& bars_;
    bool lookahead_;
    ta::TR chart_{true}, requested_{true};
};

}  // namespace

int main() {
    // Ten bars of the request, from midnight on.
    std::vector<Bar> bars;
    for (std::int64_t i = 0; i < 30; ++i) {
        const double close = 100.0 + (i * i * 11 + i * 17) % 101;
        bars.push_back({close, close + 1.0 + i % 3, close - 1.0 - i % 2, close, 1.0,
                        1700006400000 + i * 60000});
    }
    for (const bool lookahead : {false, true}) {
        Host host(bars, lookahead);
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("24x7");
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        if (!host.last_error().empty() || host.chart_ranges != 10 || host.requested_ranges < 3) {
            ++failures;
            std::printf("FAIL lookahead %d: \"%s\", %d and %d ranges\n", lookahead,
                        host.last_error().c_str(), host.chart_ranges, host.requested_ranges);
        }
        // The thread is as it was: no bar, and no close before it.
        check("after the run", -1, ta::previous_bar_close(), na<double>());
    }
    std::printf("%s: %d failing rows\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
