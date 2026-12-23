#include <pineforge/native_c_api.h>

#include <cstdint>
#include <iomanip>
#include <iostream>
#include <vector>

namespace {

pf_native_request_v1 order(std::uint32_t intent, double amount) {
    pf_native_request_v1 request{};
    request.struct_size = sizeof(request);
    request.version = PF_NATIVE_API_VERSION;
    request.intent = intent;
    request.intent_value = amount;
    return request;
}

struct Session {
    pf_native_run_spec_v1 spec{};
    pf_native_callbacks_v1 table{};
    pf_strategy_t host{};
    std::vector<pf_native_request_v1> orders[2];
    int bars{}, fills{}, waivers{}, submit_status{};
    std::uint32_t rejection{};
    double closed{}, opposite{};

    Session() {
        spec.struct_size = sizeof(spec);
        spec.session_key = "native";
        spec.run_number = 1;
        spec.input_tf = spec.script_tf = "1";
        spec.ticker = "ABC";
        spec.tickerid = "XEX:ABC";
        spec.currency = "XYZ";
        spec.type = "stock";
        spec.description = spec.basecurrency = spec.volumetype = spec.chart_timezone = "";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 1000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.1;
        spec.allowed_open_directions = 3;
        table.struct_size = sizeof(table);
        table.version = PF_NATIVE_API_VERSION;
        table.user = this;
        table.on_bar = [](void* user, const pf_bar_t*, const pf_native_decision_v1*) {
            auto& s = *static_cast<Session*>(user);
            const int bar = s.bars++;
            if (bar < 2) {
                for (const auto& request : s.orders[bar]) {
                    s.submit_status = strategy_native_submit_v1(s.host, &request, nullptr, &s.rejection);
                    if (s.submit_status != PF_NATIVE_OK) return 1;
                }
            }
            return 0;
        };
        table.on_applied = [](void* user, const pf_native_applied_v1* fill,
                              const pf_native_decision_v1*) {
            auto& s = *static_cast<Session*>(user);
            ++s.fills;
            s.closed = fill->closed_units;
            return 0;
        };
    }

    bool run(const char* name, double price, int expected_fills, double expected_units) {
        const pf_bar_t feed[] = {
            {price, price, price, price, 1, 0},
            {price, price, price, price, 1, 60000},
            {price, price, price, price, 1, 120000},
        };
        host = strategy_native_host_create_v1(&table);
        double position = -1;
        const bool ok = host && strategy_configure_native_v1(host, &spec) == PF_NATIVE_OK
            && strategy_native_run_v1(host, feed, 3, nullptr) == PF_NATIVE_OK
            && strategy_native_position_v1(host, &position, nullptr, nullptr) == PF_NATIVE_OK
            && bars == 3 && fills == expected_fills && position == expected_units;
        if (!ok) std::cerr << name << ": submit=" << submit_status << " reason=" << rejection
                           << " fills=" << fills << " position=" << position << '\n';
        strategy_native_host_free(host);
        return ok;
    }
};

bool expect(const char* name, const char* field, double expected, double actual) {
    if (actual == expected) return true;
    std::cerr << name << ": " << field << " expected " << std::setprecision(17) << expected
              << ", actual " << actual << '\n';
    return false;
}

bool waived_margin(const char* name, double fraction) {
    Session s;
    s.spec.initial_capital = 1;
    s.spec.optional_mask = PF_NATIVE_SPEC_OPTIONAL_INITIAL_MARGIN_FRACTION;
    s.spec.initial_margin_fraction = fraction;
    s.orders[0].push_back(order(PF_NATIVE_INTENT_TRANSACT, 1));
    s.table.on_precommit = [](void* user, const pf_native_precommit_view_v1* view,
                              std::uint32_t* verdict) {
        if (!view->would_open || view->resulting_abs_notional != 2
            || view->inspected_current_ticket != 0) return int(PF_NATIVE_ANSWER_DEFAULT);
        ++static_cast<Session*>(user)->waivers;
        *verdict = PF_NATIVE_PRECOMMIT_ADMIT_WITH_HOST_MARGIN;
        return int(PF_NATIVE_ANSWER_PROVIDED);
    };
    // expectation corrected: asked at the call and at the fill -> asked once,
    // because the host is asked at the fill only (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0).
    return s.run(name, 2, 1, 1) && expect(name, "waivers", 1, s.waivers);
}

// 20,000 is 200 units at 100, fixed at the call. The account has 10,000. The
// call refuses the order itself, and the host, which would cover the shortfall,
// is not asked.
bool beyond_the_money_at_the_call(std::uint32_t side) {
    Session s;
    s.spec.initial_capital = 10000;
    s.spec.optional_mask = PF_NATIVE_SPEC_OPTIONAL_INITIAL_MARGIN_FRACTION;
    s.spec.initial_margin_fraction = 1;
    auto request = order(PF_NATIVE_INTENT_SIZED, 20000);
    request.side = side;
    request.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
    request.size_time = PF_NATIVE_SIZE_AT_ACCEPTANCE;
    s.orders[0].push_back(request);
    s.table.on_bar = [](void* user, const pf_bar_t*, const pf_native_decision_v1*) {
        auto& run = *static_cast<Session*>(user);
        if (run.bars++ == 0)
            run.submit_status = strategy_native_submit_v1(run.host, &run.orders[0][0], nullptr,
                                                          &run.rejection);
        return 0;
    };
    s.table.on_precommit = [](void* user, const pf_native_precommit_view_v1*, std::uint32_t* verdict) {
        ++static_cast<Session*>(user)->waivers;
        *verdict = PF_NATIVE_PRECOMMIT_ADMIT_WITH_HOST_MARGIN;
        return int(PF_NATIVE_ANSWER_PROVIDED);
    };
    const char* name = side == PF_NATIVE_SIDE_LONG ? "a purchase beyond the money at the call"
                                                   : "a sale beyond the money at the call";
    return s.run(name, 100, 0, 0) && expect(name, "status", PF_NATIVE_E_REJECTED, s.submit_status)
        && expect(name, "reason", PF_NATIVE_REJECT_PLACEMENT_ADMISSION, s.rejection)
        && expect(name, "asked", 0, s.waivers);
}

bool quote_margin(bool at_placement) {
    Session s;
    // derived from rules 18c and 19c: two ticks cost exactly the cash available.
    s.spec.price_tick = 0.25;
    s.spec.initial_capital = 0.5;
    s.spec.optional_mask = PF_NATIVE_SPEC_OPTIONAL_INITIAL_MARGIN_FRACTION;
    s.spec.initial_margin_fraction = 1;
    auto request = order(PF_NATIVE_INTENT_TRANSACT, 1);
    if (at_placement) {
        request = order(PF_NATIVE_INTENT_SIZED, 0.5);
        request.side = PF_NATIVE_SIDE_LONG;
        request.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
        request.size_time = PF_NATIVE_SIZE_AT_ACCEPTANCE;
    }
    s.orders[0].push_back(request);
    return s.run(at_placement ? "placement quote" : "match quote", 0.5, 1, 1);
}

bool reversal_at_cap() {
    Session s;
    s.spec.optional_mask = PF_NATIVE_SPEC_OPTIONAL_QUANTITY_GRID | PF_NATIVE_SPEC_OPTIONAL_MAX_ABS_UNITS;
    s.spec.quantity_grid = 0.1;
    s.spec.max_abs_units = 0.19999999999999998;
    s.orders[0].push_back(order(PF_NATIVE_INTENT_TRANSACT, -0.1));
    s.orders[1].push_back(order(PF_NATIVE_INTENT_TRANSACT, 0.3));
    const char* name = "reversal at cap";
    // expectation corrected: 0.19999999999999998 -> 0.2, because three steps
    // buy back one short step and leave two whole steps at the cap.
    return s.run(name, 1, 2, 0.2) && expect(name, "closed", 0.1, s.closed);
}

bool net_fraction(double share, int expected_fills, double closed, double left) {
    Session s;
    s.spec.optional_mask = PF_NATIVE_SPEC_OPTIONAL_QUANTITY_GRID;
    s.spec.quantity_grid = 0.1;
    s.orders[0].push_back(order(PF_NATIVE_INTENT_TRANSACT, 10.200000000000001));
    auto sibling = order(PF_NATIVE_INTENT_REDUCE, 10.1);
    sibling.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
    sibling.trigger = PF_NATIVE_TRIGGER_LIMIT;
    sibling.p1 = 2;
    auto fraction = order(PF_NATIVE_INTENT_REDUCE, share);
    fraction.reduce_size = PF_NATIVE_REDUCE_SCOPE_FRACTION;
    fraction.reduce_claim = PF_NATIVE_SCOPE_NET_OF_SIBLINGS;
    s.orders[1] = {sibling, fraction};
    const char* name = "net fraction";
    return s.run(name, 1, expected_fills, left) && expect(name, "closed", closed, s.closed);
}

bool opposite_close() {
    Session s;
    s.spec.optional_mask = PF_NATIVE_SPEC_OPTIONAL_QUANTITY_GRID;
    s.spec.quantity_grid = 0.1;
    s.orders[0].assign(300, order(PF_NATIVE_INTENT_TRANSACT, 0.1));
    auto request = order(PF_NATIVE_INTENT_SIZED, 30.000000000000004);
    request.side = PF_NATIVE_SIDE_SHORT;
    request.size_basis = PF_NATIVE_SIZE_BASIS_CASH;
    request.size_time = PF_NATIVE_SIZE_AT_MATCH;
    s.orders[1].push_back(request);
    s.table.on_execution_terms = [](void* user, const pf_native_terms_view_v1* view,
                                    pf_native_terms_v1* terms) {
        if (view->intent != PF_NATIVE_INTENT_SIZED) return int(PF_NATIVE_ANSWER_DEFAULT);
        static_cast<Session*>(user)->opposite = view->opposite_book_units;
        terms->shape = PF_NATIVE_OPENING_SHAPE_CLOSE_OPPOSITE;
        return int(PF_NATIVE_ANSWER_PROVIDED);
    };
    const char* name = "opposite close";
    bool ok = s.run(name, 1, 301, 0);
    // expectation corrected: 30.000000000000156 -> 30.0, because
    // 300 lots of 0.1 are 3,000,000,000 whole book units.
    ok &= expect(name, "opposite", 30.0, s.opposite);
    // expectation corrected: 30.000000000000004 -> 30.0, because the money buys
    // 300 whole steps at 1, and the book publishes their size.
    ok &= expect(name, "closed", 30.0, s.closed);
    return ok;
}

} // namespace

int main() {
    bool ok = waived_margin("waived shortfall", 1);
    ok &= waived_margin("waived overflow", 1e308);
    ok &= beyond_the_money_at_the_call(PF_NATIVE_SIDE_LONG);
    ok &= beyond_the_money_at_the_call(PF_NATIVE_SIDE_SHORT);
    ok &= quote_margin(false);
    ok &= quote_margin(true);
    ok &= reversal_at_cap();
    // The sibling leaves one step of 0.1, and all of it is that step.
    ok &= net_fraction(1, 2, 0.1, 10.1);
    // expectation corrected: 0.1 closed and 10.1 held -> nothing closed and 10.2
    // held, because this share is less than the one step left, and "a fraction
    // that does not buy one whole step is TermsUnresolved"
    // (docs/pages/native-engine.md).
    // expectation corrected: 10.200000000000001 -> 10.2, because each count of a
    // native run "reads as the `double` next to its decimal" (the same page,
    // "How the account reckons").
    ok &= net_fraction(0.99999999999999, 1, 0, 10.2);
    ok &= opposite_close();
    return ok ? 0 : 1;
}
