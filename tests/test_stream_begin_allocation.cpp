#include "global_allocation_replacement.hpp"
#include <pineforge/native_host.hpp>
#include "../src/native_execution_consumer.hpp"

#include <limits>

namespace {
using namespace pineforge;

struct Host : NativeStrategyHost {
    int bars = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override { ++bars; }
};

struct DeferredHost final : Host {
    explicit DeferredHost(const NativeRunSpec& spec) : spec_(spec) {}
    void prepare_native_begin(const NativeBeginArgs&) override { configure_native(spec_); }
    const NativeRunSpec& spec_;
};

template<class Call>
bool allocation_failure(Host& host, NativeFailureOperation operation, Call call) {
    const auto before = global_allocation::refused;
    global_allocation::fail_after = 0;
    const bool accepted = call();
    global_allocation::fail_after = std::numeric_limits<std::size_t>::max();
    const auto state = host.native_state();
    return !accepted && global_allocation::refused == before + 1 && host.bars == 0
        && host.last_run_status() == 1 && !host.last_error().empty()
        && NativeExecutionConsumer::failure_value_of(host).code == RunFailureCode::out_of_memory
        && state.failure.code == NativeFailureCode::Allocation
        && state.failure.operation == operation && state.consumed_high_water == 0;
}

template<class Call>
bool cold_call(NativeFailureOperation operation, Call call) {
    Host host;
    return allocation_failure(host, operation, [&] { return call(host); });
}
} // namespace

int main() {
    using namespace pineforge;
    const Bar bar{100, 100, 100, 100, 1, 0};
    NativeRunSpec spec;
    spec.identity = {"stream-start", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:STREAM";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 100000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.25;
    Host batch, live;
    if (batch.configure_native(spec).status != NativeSetupStatus::Applied
        || live.configure_native(spec).status != NativeSetupStatus::Applied) return 1;
    if (!allocation_failure(batch, NativeFailureOperation::Begin, [&] {
            batch.run(&bar, 1);
            return batch.last_run_status() == 0;
        })) return 2;
    const auto start = [&] { return live.stream_begin(&bar, 1, spec.input_tf, spec.script_tf); };
    if (!allocation_failure(live, NativeFailureOperation::Begin, start)
        || live.last_error() != batch.last_error()) return 3;

    // On a cold host the first request for memory is the text of the call's refusal.
    const TradeTick tick{60001, 1, 100, 1};
    const auto input = NativeFailureOperation::Input;
    const auto stream = NativeFailureOperation::Stream;
    if (!cold_call(input, [&](Host& h) { return h.stream_push_bar(bar); })) return 4;
    if (!cold_call(input, [&](Host& h) { return h.stream_push_tick(tick); })) return 5;
    if (!cold_call(input, [](Host& h) { return h.stream_push_calculation(100, 60001); })) return 6;
    if (!cold_call(input, [&](Host& h) { return h.stream_push_ticks(&tick, 1); })) return 7;
    if (!cold_call(input, [](Host& h) { return h.stream_push_c_ticks(nullptr, 0); })) return 8;
    if (!cold_call(stream, [](Host& h) { return h.stream_advance_time(60001); })) return 9;
    if (!cold_call(stream, [](Host& h) { return h.stream_end(false); })) return 10;

    if (!start() || live.bars != 1 || live.last_run_status() != 0 || !live.last_error().empty()
        || NativeExecutionConsumer::failure_value_of(live).code != RunFailureCode::none) return 11;
    if (!live.stream_end(false)) return 12;

    DeferredHost deferred(spec);
    const auto prepare = [&] { return deferred.stream_begin(&bar, 1, spec.input_tf, spec.script_tf); };
    if (!allocation_failure(deferred, NativeFailureOperation::Begin, prepare)
        || deferred.last_error() != batch.last_error()) return 13;
    if (!prepare() || deferred.bars != 1 || !deferred.last_error().empty()) return 14;
    return deferred.stream_end(false) ? 0 : 15;
}
