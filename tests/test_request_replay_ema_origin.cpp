#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60000;

class Host final : public source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        register_security_eval(0, "1", "1", true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool publish) override {
        // A conditional EMA first used on a bar that waited for the script.
        if (!publish || bodies == 0) return;
        closes.push_back(bar.close);
        values.push_back(security_series_slot_is_new(id) ? ema.compute(bar.close)
                                                         : ema.recompute(bar.close));
    }
    void on_source_bar(const Bar&) override { ++bodies; }
    ta::EMA ema{3};
    int bodies = 0;
    std::vector<double> closes, values;
};
} // namespace

int main() {
    Host host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_metadata("series_origin_ms", 3 * minute);
    // Minute 5 is absent, so the next boundary ends the chart bar opening at
    // minute 3. Its script reads minute 3, and minute 4 (close 6) follows the
    // script, once. test_ltf_lookahead_first_bucket.cpp holds the recording.
    const Bar bars[] = {{1,1,1,1,1,3*minute}, {6,6,6,6,1,4*minute},
                        {12,12,12,12,1,6*minute}, {30,30,30,30,1,7*minute},
                        {8,8,8,8,1,8*minute}};
    host.run(bars, 5, "1", "3");
    if (!host.last_error().empty() || host.closes != std::vector<double>{6, 12, 30, 8}) {
        std::fprintf(stderr, "expected each of 6, 12, 30 and 8 once after the first script; got %zu: %s\n",
                     host.closes.size(), host.last_error().c_str());
        return 1;
    }
    // On the third call (6+12+30)/3 = 16; the next step is 16+(8-16)/2 = 12.
    if (!std::isnan(host.values[0]) || !std::isnan(host.values[1]) ||
        host.values[2] != 16 || host.values[3] != 12) {
        std::fprintf(stderr, "requested EMA: got %g,%g,%g,%g; expected na,na,16,12\n",
                     host.values[0], host.values[1], host.values[2], host.values[3]);
        return 1;
    }
    return 0;
}
