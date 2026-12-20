#include <pineforge/native_c_api.h>

#include <cstdio>
#include <cstring>

namespace {
struct State {
    pf_strategy_t host = nullptr;
    int bars = 0;
    bool close_accepted = false;
    int failures = 0;
};

int on_bar(void* user, const pf_bar_t*, const pf_native_decision_v1*) {
    auto& state = *static_cast<State*>(user);
    pf_native_request_v1 order{};
    order.struct_size = sizeof(order);
    order.version = PF_NATIVE_API_VERSION;
    order.intent = PF_NATIVE_INTENT_TRANSACT;
    order.intent_value = 1;
    order.label = "entry";
    if (++state.bars == 1) {
        return strategy_native_submit_v1(state.host, &order, nullptr, nullptr);
    }
    if (state.bars != 2) return 0;

    order.trigger = PF_NATIVE_TRIGGER_TRAIL;
    order.p1 = 1;
    order.p2 = 104;
    order.trail_has_arm_price = 1;
    order.side = PF_NATIVE_SIDE_LONG;
    order.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
    order.size_time = PF_NATIVE_SIZE_AT_MATCH;
    const uint32_t openings[] = {PF_NATIVE_INTENT_TRANSACT, PF_NATIVE_INTENT_REVERSE_TO,
                                 PF_NATIVE_INTENT_SIZED, PF_NATIVE_INTENT_HOST_SIZED};
    for (auto intent : openings) {
        order.intent = intent;
        uint32_t reason = 0;
        uint64_t ticket = 0;
        const int rc = strategy_native_submit_v1(state.host, &order, &ticket, &reason);
        const char* message = strategy_get_last_error(state.host);
        if (rc != PF_NATIVE_E_REJECTED || reason != PF_NATIVE_REJECT_INVALID_TRIGGER
            || ticket != 0 || !message || !std::strstr(message, "Only a close")) {
            std::fprintf(stderr, "opening %u: expected a trailing stop refusal; got %d/%u: %s\n",
                         intent, rc, reason, message ? message : "");
            ++state.failures;
        }
    }
    order.intent = PF_NATIVE_INTENT_REDUCE;
    order.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
    order.label = "close";
    // A present zero is an invalid absolute arm, not an absent arm.
    order.p2 = 0;
    uint32_t reason = 0;
    uint64_t rejected = 0;
    const int zero = strategy_native_submit_v1(state.host, &order, &rejected, &reason);
    if (zero != PF_NATIVE_E_REJECTED || reason != PF_NATIVE_REJECT_INVALID_TRIGGER || rejected) {
        std::fprintf(stderr, "zero arm: expected invalid trigger and no ticket, got %d/%u/%llu\n",
                     zero, reason, static_cast<unsigned long long>(rejected));
        ++state.failures;
    }
    order.p2 = 104;
    uint64_t ticket = 0;
    const int rc = strategy_native_submit_v1(state.host, &order, &ticket, nullptr);
    state.close_accepted = rc == PF_NATIVE_OK && ticket != 0;
    if (!state.close_accepted) std::fprintf(stderr, "trailing close refused: %d\n", rc);
    return 0;
}
} // namespace

int main() {
    State state;
    pf_native_callbacks_v1 callbacks{};
    callbacks.struct_size = sizeof(callbacks);
    callbacks.version = PF_NATIVE_API_VERSION;
    callbacks.user = &state;
    callbacks.on_bar = on_bar;
    state.host = strategy_native_host_create_v1(&callbacks);
    pf_native_run_spec_v1 spec{};
    spec.struct_size = sizeof(spec);
    spec.session_key = "trail-opening";
    spec.run_number = 1;
    spec.input_tf = spec.script_tf = "1";
    spec.ticker = spec.tickerid = "TEST";
    spec.type = spec.currency = spec.basecurrency = "";
    spec.description = spec.volumetype = spec.chart_timezone = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 10000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.allowed_open_directions = PF_NATIVE_OPEN_DIRECTIONS_BOTH;
    if (!state.host || strategy_configure_native_v1(state.host, &spec) != 0) {
        std::fprintf(stderr, "could not configure the C host\n");
        if (state.host) strategy_native_host_free(state.host);
        return 1;
    }
    const pf_bar_t bars[] = {{100, 101, 99, 100, 1, 0}, {100, 101, 99, 100, 1, 60000},
                             {100, 105, 99, 103, 1, 120000}};
    pf_report_t report{};
    const int rc = strategy_native_run_v1(state.host, bars, 3, &report);
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(state.host);
    if (rc != PF_NATIVE_OK || state.bars < 2)
        std::fprintf(stderr, "C run: status %d, bars %d\n", rc, state.bars);
    return rc == PF_NATIVE_OK && state.close_accepted && state.failures == 0 ? 0 : 1;
}
