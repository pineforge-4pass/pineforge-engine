#include <pineforge/native_host.hpp>
#include "../src/native_execution_consumer.hpp"

#include <limits>

namespace pineforge {
inline namespace engine_script_run_v23 {

struct NativeExecutionConsumerProbe {
    static void one_slot_left(NativeStrategyHost& host) {
        auto& consumer = NativeExecutionConsumer::bound(host);
        consumer.next_interval_index_ = consumer.next_script_index_
            = std::numeric_limits<int>::max() - 1;
    }
};

} // inline namespace engine_script_run_v23
} // namespace pineforge

namespace {
using namespace pineforge;

struct Host : NativeStrategyHost {
    int calls = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override { ++calls; }
};

bool start(Host& host) {
    NativeRunSpec spec;
    spec.identity = {"stream-bar-limit", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:LIMIT";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 100000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.25;
    const Bar first{100, 100, 100, 100, 1, 0};
    if (host.configure_native(spec).status != NativeSetupStatus::Applied
        || !host.stream_begin(&first, 1, "1", "1")) return false;
    NativeExecutionConsumerProbe::one_slot_left(host);
    return true;
}

} // namespace

int main() {
    Host bars;
    if (!start(bars) || !bars.stream_push_bar({100, 100, 100, 100, 1, 60000})) return 1;
    if (bars.stream_push_bar({100, 100, 100, 100, 1, 120000})
        || bars.last_error() != "native stream bar count exhausted" || bars.calls != 2) return 2;

    Host ticks;
    if (!start(ticks) || !ticks.stream_push_tick({60001, 1, 100, 1})
        || !ticks.stream_push_tick({120001, 2, 100, 1})) return 3;
    // A print can remain pending. Only a completed slot advances the count.
    if (ticks.stream_advance_time(180000)
        || ticks.last_error() != "native stream bar count exhausted" || ticks.calls != 2) return 4;
    return 0;
}
