#include <pineforge/native_c_api.h>
#include <pineforge/report_sink.h>

#include <cstdio>
#include <cstring>

#include <unistd.h>

namespace {
struct State {
    pf_strategy_t host = nullptr;
    int bars = 0;
    int asked = 0;
    bool close_accepted = false;
    uint64_t units_trail = 0;
    bool units_closed = false;
    int failures = 0;
};

// What a caller asks after a run to tell whether it failed.
bool looks_failed(pf_strategy_t host) {
    const char* message = strategy_get_last_error(host);
    const char* code = strategy_get_last_error_code(host);
    return !message || *message || !code || *code || strategy_last_run_status(host) != 0;
}

int submit_trailing_opening(pf_strategy_t host) {
    pf_native_request_v1 order{};
    order.struct_size = sizeof(order);
    order.version = PF_NATIVE_API_VERSION;
    order.intent = PF_NATIVE_INTENT_REVERSE_TO;
    order.intent_value = 1;
    order.trigger = PF_NATIVE_TRIGGER_TRAIL;
    order.p1 = 1;
    return strategy_native_submit_v1(host, &order, nullptr, nullptr);
}

// The last bar starts the trail at 104 and goes on to 105. On the way down to 103
// it sells the one held at 105 - 1 = 104. It was sent first and has the first turn.
int on_applied(void* user, const pf_native_applied_v1* applied, const pf_native_decision_v1*) {
    auto& state = *static_cast<State*>(user);
    if (state.units_trail && applied->incarnation == state.units_trail)
        state.units_closed = applied->closed_units == 1 && applied->opened_units == 0
            && applied->resolved_price == 104;
    return 0;
}

// Asked before each fill, also for one that another callback executes itself.
int on_terms(void* user, const pf_native_terms_view_v1*, pf_native_terms_v1*) {
    ++static_cast<State*>(user)->asked;
    return PF_NATIVE_ANSWER_DEFAULT;
}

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
    if (state.bars == 3) {
        // The words of a refusal stay until its callback returns, also behind a
        // callback that runs inside it. Those of the bar before are gone.
        const bool gone = !looks_failed(state.host);
        uint64_t now = 0;
        const int sent = strategy_native_submit_v1(state.host, &order, &now, nullptr);
        const int refused = submit_trailing_opening(state.host);
        const int asked = state.asked;
        const int done = strategy_native_execute_current_v1(state.host, now,
                                                            PF_NATIVE_PRICE_AS_PRESENTED, nullptr);
        const char* message = strategy_get_last_error(state.host);
        if (!gone || sent != PF_NATIVE_OK || refused != PF_NATIVE_E_REJECTED
            || done != PF_NATIVE_EXECUTED_APPLIED || state.asked == asked
            || !message || !std::strstr(message, "Only a close")) {
            std::fprintf(stderr, "words of a refusal: gone %d, sent %d, refused %d, done %d, "
                                 "asked %d, still there: %s\n",
                         gone, sent, refused, done, state.asked - asked, message ? message : "");
            ++state.failures;
        }
    }
    if (state.bars != 2) return 0;

    order.trigger = PF_NATIVE_TRIGGER_TRAIL;
    order.p1 = 1;
    order.p2 = 104;
    order.trail_has_arm_price = 1;
    order.side = PF_NATIVE_SIDE_LONG;
    order.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
    order.size_time = PF_NATIVE_SIZE_AT_MATCH;
    const uint32_t openings[] = {PF_NATIVE_INTENT_REVERSE_TO, PF_NATIVE_INTENT_SIZED,
                                 PF_NATIVE_INTENT_HOST_SIZED};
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
    // expectation corrected: refused -> accepted, because a trail on an order that
    // names units closes and never opens (PF_NATIVE_TRIGGER_TRAIL in
    // native_c_api.h). Version 1.16.0 accepts it too.
    order.intent = PF_NATIVE_INTENT_TRANSACT;
    order.intent_value = -1;
    const int units = strategy_native_submit_v1(state.host, &order, &state.units_trail, nullptr);
    if (units != PF_NATIVE_OK || !state.units_trail) {
        std::fprintf(stderr, "trail that names units refused: %d\n", units);
        ++state.failures;
    }
    order.intent_value = 1;
    order.intent = PF_NATIVE_INTENT_REDUCE;
    order.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
    order.label = "close";
    // expectation corrected: a start of 0 is refused -> accepted, because
    // docs/pages/native-engine.md says "a price is any finite number, below zero too".
    // The next print would start it, so it is taken back at once.
    order.p2 = 0;
    uint64_t at_zero = 0;
    const int zero = strategy_native_submit_v1(state.host, &order, &at_zero, nullptr);
    const int back = strategy_native_cancel_v1(state.host, at_zero);
    if (zero != PF_NATIVE_OK || !at_zero || back != PF_NATIVE_OK) {
        std::fprintf(stderr, "start at zero: sent %d/%llu, taken back %d\n", zero,
                     static_cast<unsigned long long>(at_zero), back);
        ++state.failures;
    }
    order.p2 = 104;
    uint64_t ticket = 0;
    const int rc = strategy_native_submit_v1(state.host, &order, &ticket, nullptr);
    state.close_accepted = rc == PF_NATIVE_OK && ticket != 0;
    if (!state.close_accepted) std::fprintf(stderr, "trailing close refused: %d\n", rc);

    // A trail needs a distance of 0 or more: a submit and a replace refuse any other in
    // both spellings and say so.
    order.p2 = 200;  // a start this run never reaches
    const double distances[] = {0, -1, 1};
    for (const double distance : distances) {
        for (uint8_t ticks = 0; ticks < 2; ++ticks) {
            order.p1 = distance;
            order.trail_offset_in_ticks = ticks;
            for (int replace = 0; replace < 2; ++replace) {
                uint32_t why = PF_NATIVE_REJECT_INVALID_QUANTITY;
                uint64_t got = 0;
                const int sent = replace
                    ? strategy_native_replace_ext_v1(state.host, ticket, &order, &got, &why)
                    : strategy_native_submit_v1(state.host, &order, &got, &why);
                const char* message = strategy_get_last_error(state.host);
                const bool told = message && std::strstr(message, "A trail needs a distance of 0 or more");
                // expectation corrected: a distance of 0 is refused -> accepted, because
                // docs/pages/native-engine.md says "A trail with a distance of zero is legal".
                const bool right = distance >= 0
                    ? sent == PF_NATIVE_OK && got != 0
                    : sent == PF_NATIVE_E_REJECTED && why == PF_NATIVE_REJECT_INVALID_TRIGGER
                        && got == 0 && told;
                if (!right) {
                    std::fprintf(stderr, "distance %g%s, %s: got %d/%u/%llu: %s\n", distance,
                                 ticks ? " ticks" : "", replace ? "replace" : "submit", sent, why,
                                 static_cast<unsigned long long>(got), message ? message : "");
                    ++state.failures;
                }
                if (replace && got) ticket = got;
            }
        }
    }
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
    callbacks.on_applied = on_applied;
    callbacks.on_execution_terms = on_terms;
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
    pf_native_run_spec_ext_v1 ext{};
    ext.struct_size = sizeof(ext);
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_REPORT;
    ext.report_policy = PF_NATIVE_REPORT_KERNEL_RECORDED;
    int ends[2] = {-1, -1};
    const bool piped = ::pipe(ends) == 0;
    const pf_report_sink_fd_v1 sink{sizeof(sink), 1, ends[1], "trail-opening"};
    if (!state.host || !piped
        || strategy_configure_native_ext_v1(state.host, &spec, &ext) != PF_NATIVE_OK
        || strategy_set_report_sink_fd_v1(state.host, &sink) != 0) {
        std::fprintf(stderr, "could not configure the C host\n");
        if (state.host) strategy_native_host_free(state.host);
        return 1;
    }
    const pf_bar_t bars[] = {{100, 101, 99, 100, 1, 0}, {100, 101, 99, 100, 1, 60000},
                             {100, 105, 99, 103, 1, 120000}};
    pf_report_t report{};
    const int rc = strategy_native_run_v1(state.host, bars, 3, &report);
    // A refusal is an answer: the run is complete, and so is the report it wrote.
    pf_report_sink_receipt_v1 receipt{};
    receipt.struct_size = sizeof(receipt);
    receipt.version = 1;
    if (looks_failed(state.host) || strategy_report_sink_receipt_v1(state.host, &receipt) != 0
        || receipt.complete != 1) {
        std::fprintf(stderr, "a refused order left a failed run: report complete %u: %s\n",
                     receipt.complete, strategy_get_last_error(state.host));
        ++state.failures;
    }
    // With no run on, no order is taken, and none makes the finished run look failed.
    const int late = submit_trailing_opening(state.host);
    if (late != PF_NATIVE_E_STATE || looks_failed(state.host)) {
        std::fprintf(stderr, "an order after the run: got %d: %s\n", late,
                     strategy_get_last_error(state.host));
        ++state.failures;
    }
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(state.host);
    ::close(ends[0]);
    ::close(ends[1]);
    if (rc != PF_NATIVE_OK || state.bars < 3)
        std::fprintf(stderr, "C run: status %d, bars %d\n", rc, state.bars);
    if (!state.units_closed)
        std::fprintf(stderr, "the trail that names units did not close the one held at 104\n");
    return rc == PF_NATIVE_OK && state.close_accepted && state.units_closed && state.failures == 0 ? 0 : 1;
}
