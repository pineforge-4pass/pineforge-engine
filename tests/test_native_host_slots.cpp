#include <pineforge/native_c_api.h>
#include <pineforge/native_host.hpp>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <iostream>

namespace {

const pf_bar_t bars[] = {
    {10, 11, 9, 10, 5, 0},
    {11, 12, 10, 11, 5, 60000},
    {12, 13, 11, 12, 5, 120000},
    {13, 14, 12, 13, 5, 180000},
};

pf_native_run_spec_v1 run_spec() {
    pf_native_run_spec_v1 spec{};
    spec.struct_size = sizeof(spec);
    spec.session_key = "entry";
    spec.run_number = 1;
    spec.input_tf = spec.script_tf = "1";
    spec.ticker = "ABC";
    spec.tickerid = "XEX:ABC";
    spec.type = "stock";
    spec.currency = "XYZ";
    spec.basecurrency = spec.description = spec.volumetype = spec.chart_timezone = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.point_value = spec.account_fx = spec.price_tick = 1;
    spec.allowed_open_directions = 3;
    return spec;
}

struct Session {
    pf_strategy_t host{};
    std::uint64_t order{};
    int previews{};
    bool saw_entry{};
};

int send_entry(void* user, const pf_bar_t*, const pf_native_decision_v1*) {
    auto& session = *static_cast<Session*>(user);
    if (session.order) return 0;
    pf_native_request_v1 request{};
    request.struct_size = sizeof(request);
    request.version = PF_NATIVE_API_VERSION;
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    request.intent_value = 2;
    return strategy_native_submit_v1(session.host, &request, &session.order, nullptr);
}

int veto(void* user, const pf_native_precommit_view_v1* view, std::uint32_t* verdict) {
    auto& session = *static_cast<Session*>(user);
    ++session.previews;
    session.saw_entry = view->struct_size == sizeof(*view)
        && view->version == PF_NATIVE_API_VERSION && view->incarnation == session.order
        && view->intent == PF_NATIVE_INTENT_TRANSACT && view->plan == PF_NATIVE_PLAN_TRANSACT
        && view->plan_units == 2 && view->inspected_opened_units == 2
        && view->would_open && view->signed_units_after == 2;
    *verdict = 1u; // Published refusal value, also usable with the older header.
    return PF_NATIVE_ANSWER_PROVIDED;
}

int size_close(void*, const pf_native_close_view_v1*, double* units) {
    *units = 1;
    return PF_NATIVE_ANSWER_PROVIDED;
}

bool run_entry(std::uint32_t size, bool expect_veto) {
    Session session;
    pf_native_callbacks_v1 table{};
    table.struct_size = size;
    table.version = PF_NATIVE_API_VERSION;
    table.user = &session;
    table.on_bar = send_entry;
    // A shorter table must not expose any callback past its declared end.
    if (expect_veto || size < PF_NATIVE_CALLBACKS_V1_POLICY_SIZE) table.on_precommit = veto;
    if (size == PF_NATIVE_CALLBACKS_V1_BASE_SIZE) table.on_close_units = size_close;
    session.host = strategy_native_host_create_v1(&table);
    table.on_precommit = nullptr;
    if (!session.host) {
        std::cerr << "Could not create entry host with table size " << size << '\n';
        return false;
    }

    const auto spec = run_spec();
    pf_report_t report{};
    double held = -1;
    const bool ran = strategy_configure_native_v1(session.host, &spec) == PF_NATIVE_OK
        && strategy_native_run_v1(session.host, bars, 3, &report) == PF_NATIVE_OK
        && report.script_bars_processed == 3 && session.order != 0
        && strategy_native_position_v1(session.host, &held, nullptr, nullptr) == PF_NATIVE_OK;
    const bool ok = ran && (expect_veto
        ? session.previews == 1 && session.saw_entry && held == 0
            && report.total_trades == 0 && report.trades_len == 0
        : session.previews == 0 && held == 2);
    if (!ok) {
        std::cerr << "on_precommit: size=" << size << " ran=" << ran
                  << " expected veto=" << expect_veto << " previews=" << session.previews
                  << " saw entry=" << session.saw_entry << " held=" << held
                  << " trades=" << report.total_trades << '\n';
    }
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(session.host);
    return ok;
}

bool reject_reserved(std::uint32_t size, bool close) {
    pf_native_callbacks_v1 table{};
    table.struct_size = size;
    table.version = PF_NATIVE_API_VERSION;
    if (close) table.on_close_units = size_close;
    else table.on_precommit = veto;
    const char* slot = close ? "on_close_units" : "on_precommit";
    errno = 0;
    auto host = strategy_native_host_create_v1(&table);
    const int error = errno;
    if (host) {
        strategy_native_host_free(host);
        std::cerr << "Accepted reserved " << slot << " with table size " << size << '\n';
        return false;
    }
    const char* message = nullptr;
    int status = PF_NATIVE_OK;
#ifdef PINEFORGE_HAS_NATIVE_CALLBACK_VALIDATION_V1
    status = pf_native_validate_callbacks_v1(&table, &message);
#endif
    if (error == ENOTSUP && status == PF_NATIVE_E_UNSUPPORTED && message
        && std::strstr(message, slot)) return true;
    std::cerr << "Missing " << slot << " error: errno=" << error << " status=" << status
              << " message=" << (message ? message : "(null)") << '\n';
    return false;
}

struct Close {
    pf_strategy_t host{};
    bool waiting{};
    int bar{}, calls{};
    std::uint64_t parent{}, roster{}, target{};
    bool saw_scope{};
    double filled{};
};

int send_close(void* user, const pf_bar_t*, const pf_native_decision_v1*) {
    auto& s = *static_cast<Close*>(user);
    ++s.bar;
    pf_native_request_v1 request{};
    request.struct_size = sizeof(request);
    request.version = PF_NATIVE_API_VERSION;
    request.intent = PF_NATIVE_INTENT_TRANSACT;
    if (s.bar == 1) {
        request.intent_value = 2;
        return strategy_native_submit_v1(s.host, &request, nullptr, nullptr);
    }
    if (s.bar == 2) {
        request.intent_value = 3;
        if (strategy_native_submit_v1(s.host, &request, &s.parent, nullptr)) return 1;
        if (!s.waiting) {
            return strategy_native_cohort_open_v1(s.host, &s.roster)
                || strategy_native_cohort_add_v1(s.host, s.roster, s.parent);
        }
    } else if (s.waiting || s.bar != 3) {
        return 0;
    }
    request.intent = 4u; // Published host-sized intent, including on the old header.
    request.intent_value = 0;
    request.trigger = PF_NATIVE_TRIGGER_LIMIT;
    request.p1 = 14;
    if (s.waiting) {
        request.owner = PF_NATIVE_OWNER_WAIT_FOR_APPLIED;
        request.owner_n = 1;
        request.owner_incarnations = &s.parent;
        request.arm_scope = PF_NATIVE_ARM_SCOPE_BOOK;
        return strategy_native_submit_v1(s.host, &request, &s.target, nullptr);
    }
    request.owner = PF_NATIVE_OWNER_BIND_COHORT;
    request.cohort = s.roster;
    request.p1 = 20;
    std::uint64_t original{};
    if (strategy_native_submit_v1(s.host, &request, &original, nullptr)) return 1;
    request.p1 = 14;
    return strategy_native_replace_v1(s.host, original, &request, &s.target);
}

bool run_close(bool waiting) {
    Close state{};
    state.waiting = waiting;
    pf_native_callbacks_v1 table{};
    table.struct_size = sizeof(table);
    table.version = PF_NATIVE_API_VERSION;
    table.user = &state;
    table.on_bar = send_close;
    table.on_close_units = [](void* user, const pf_native_close_view_v1* view, double* units) {
        auto& s = *static_cast<Close*>(user);
        ++s.calls;
        s.saw_scope = view->struct_size == sizeof(*view) && view->version == PF_NATIVE_API_VERSION
            && view->incarnation == s.target && !view->is_buy && view->position_units == 5
            && view->scope_exposure_units == (s.waiting ? 5 : 3);
        *units = view->scope_exposure_units - 1;
        return int(PF_NATIVE_ANSWER_PROVIDED);
    };
    table.on_applied = [](void* user, const pf_native_applied_v1* fill, const pf_native_decision_v1*) {
        auto& s = *static_cast<Close*>(user);
        if (fill->incarnation == s.target) s.filled += fill->closed_units;
        return 0;
    };
    state.host = strategy_native_host_create_v1(&table);
    table.on_close_units = nullptr;
    const auto spec = run_spec();
    double held = -1;
    const double expected = waiting ? 4 : 2;
    const bool ok = state.host && strategy_configure_native_v1(state.host, &spec) == PF_NATIVE_OK
        && strategy_native_run_v1(state.host, bars, 4, nullptr) == PF_NATIVE_OK
        && strategy_native_position_v1(state.host, &held, nullptr, nullptr) == PF_NATIVE_OK
        && state.target && state.calls == 1 && state.saw_scope && state.filled == expected
        && held == 5 - expected;
    if (!ok) std::cerr << "on_close_units: " << (waiting ? "book" : "cohort")
                       << " created=" << bool(state.host) << " target=" << state.target
                       << " calls=" << state.calls << " filled=" << state.filled
                       << " held=" << held << '\n';
    strategy_native_host_free(state.host);
    return ok;
}

struct VetoHost : pineforge::NativeStrategyHost {
    bool sent{};
    mutable int calls{};
    void on_native_bar(const pineforge::Bar&, const pineforge::NativeDecisionContext&) override {
        if (sent) return;
        pineforge::native_order::Request request;
        request.intent = pineforge::native_order::Transact{2};
        sent = submit(request).status == pineforge::native_order::SubmitStatus::Accepted;
    }
    pineforge::NativePrecommitVerdict validate_execution_precommit(
            const pineforge::NativePrecommitView&) const override {
        ++calls;
        return pineforge::NativePrecommitVerdict::Refuse;
    }
};

// Let the earlier header run both C cases and report the missing declaration.
template<class Host>
auto disable_hook(Host* host) -> decltype(host->declare_native_precommit_hook(false), true) {
    host->declare_native_precommit_hook(false);
    return true;
}
bool disable_hook(...) { return false; }

bool run_declaration(bool disable) {
    VetoHost host;
    const bool declared = !disable || disable_hook(&host);
    pineforge::NativeRunSpec spec;
    spec.identity = {"entry", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "XEX:ABC";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.point_value = spec.price_tick = spec.account_fx = 1;
    if (host.configure_native(spec).status != pineforge::NativeSetupStatus::Applied) return false;
    const pineforge::Bar feed[] = {{10, 11, 9, 10, 5, 0}, {11, 12, 10, 11, 5, 60000}};
    host.run(feed, 2);
    const double held = host.physical_position().signed_units;
    const bool ok = host.native_state().kind == pineforge::NativeLifecycleKind::Completed
        && declared && host.sent && host.calls == (disable ? 0 : 1) && held == (disable ? 2 : 0);
    if (!ok) std::cerr << "declare_native_precommit_hook: disabled=" << disable
                       << " declared=" << declared << " calls=" << host.calls
                       << " held=" << held << '\n';
    return ok;
}

} // namespace

int main() {
    constexpr auto old_size = offsetof(pf_native_callbacks_v1, reserved1) + sizeof(std::uint64_t);
    bool ok = run_entry(PF_NATIVE_CALLBACKS_V1_BASE_SIZE, false);
    ok &= run_entry(PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE, false);
    ok &= run_entry(PF_NATIVE_CALLBACKS_V1_POLICY_SIZE, false);
    ok &= run_entry(old_size, false);
    ok &= run_entry(sizeof(pf_native_callbacks_v1), true);
    ok &= reject_reserved(PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE, true);
    ok &= reject_reserved(PF_NATIVE_CALLBACKS_V1_POLICY_SIZE, true);
    ok &= reject_reserved(PF_NATIVE_CALLBACKS_V1_POLICY_SIZE, false);
    ok &= reject_reserved(old_size, true);
    ok &= reject_reserved(old_size, false);
    ok &= run_close(false);
    ok &= run_close(true);
    ok &= run_declaration(false);
    ok &= run_declaration(true);
    return ok ? 0 : 1;
}
