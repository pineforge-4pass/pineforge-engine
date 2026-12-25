#include "native_current_fixture.hpp"
#include <pineforge/native_c_api.h>

using namespace r4_test;

namespace {

// Rules 14 and 19: an order refused at the call never joins the group.
// A refusal at the fill leaves the other member alone too: only a fill ends it.
void refused_opening_leaves_the_other_order() {
    auto setup = spec("funds at the call");
    setup.initial_capital = 1000;
    setup.initial_margin_fraction = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        // Three units at 500, frozen here. The account pays for two.
        // expectation corrected: a stated size of two -> a frozen size of
        // three, because the call asks for the money of a size frozen there
        // and of no other (docs/pages/native-engine.md, "Opening admission").
        auto first = tx(3, "first");
        first.intent = no::Sized{no::Side::Long, no::CashValue{1500}, no::SizeTime::AtAcceptance};
        first.trigger = no::Limit{500};
        first.group = no::Member{1, 1, no::GroupEffect::Cancel};
        const auto result = h.submit(first);
        CHECK(result.status == no::SubmitStatus::Rejected);
        CHECK(result.reason == no::RequestRejectReason::PlacementAdmission);
        CHECK(!result.handle);
        CHECK(h.native_working_requests().empty());

        auto second = tx(1, "second");
        second.trigger = no::Limit{500};
        second.group = no::Member{1, 2, no::GroupEffect::Cancel};
        put(h, second);
        CHECK(h.native_working_requests().size() == 1);
    };
    run(host, setup, {600, 500});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().request().label == "second");
    CHECK(fills.front().cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills.front().resolved_price == 500);
    CHECK(fills.front().opened_units == 1);
}

// The order is asked about once, at its fill on the second bar.
// expectation corrected: asked at the call, on the first bar -> asked at the
// fill, because a stated size is asked for its money there
// (docs/pages/native-engine.md, "Opening admission").
struct MarginHost : Host {
    NativePrecommitVerdict answer = NativePrecommitVerdict::Refuse;
    double units = 1, price = 101, notional = 101;
    mutable int asked = 0;

    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        ++asked;
        CHECK(view.cursor.point.interval_index == 1);
        CHECK(view.raw_price == price && view.resolved_price == price);
        CHECK(view.inspected_opened_units == units && view.account.would_open);
        CHECK(view.inspected_current_ticket == 0 && view.closed_row_pnl.empty());
        CHECK(view.account.resulting_abs_units == units && view.account.resulting_lot_count == 1);
        CHECK(view.account.resulting_abs_notional == notional);
        CHECK(view.account.signed_units_after == units);
        return answer;
    }
};

void begin_stream(Host& host, double funds) {
    auto setup = spec("between callbacks");
    setup.initial_capital = funds;
    setup.initial_margin_fraction = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    // A call behind the warmup bar then has that bar's rate, not the next one's.
    setup.account_fx_at_bar_open = true;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    REQUIRE(host.configure_native_fx_curve(NativeFxCurve{{T, T + 30000}, {1, 0.5}}).status
            == NativeSetupStatus::Applied);
    const Bar warmup{100, 100, 100, 100, 1, T};
    REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));
}

// The rate is 1 where the stop is sent and a half on the bar that reaches it.
void explicit_stop_shortfall() {
    for (const double units : {1., 2.}) {
        Host host;
        begin_stream(host, 100);
        // expectation corrected: one unit refused at the call -> it stands and
        // trades, because a stated size is asked at its fill
        // (docs/pages/native-engine.md, and 1.16.0): 101 / 2 fits 100. Two
        // units need 2 * 101 / 2 = 101 there and are refused.
        const auto buy = put(host, {no::Transact{units}, "buy", "", no::Stop{101}});
        CHECK(host.native_working_request(buy));
        REQUIRE(host.stream_push_bar({101, 101, 101, 101, 1, T + 60000}));
        CHECK(!host.native_working_request(buy));
        REQUIRE(host.stream_end(false));
        completed(host);
        CHECK(host.physical_position().signed_units == (units == 1 ? 1 : 0));
        const auto denied = events<no::MatchRejectedEvent>(host);
        REQUIRE(denied.size() == (units == 1 ? 0u : 1u));
        if (!denied.empty()) CHECK(denied.front().reason == no::MatchRejectReason::InitialMargin);
    }
}

void host_covers_explicit_stop() {
    MarginHost host;
    host.declare_native_precommit_hook(true);
    host.answer = NativePrecommitVerdict::AdmitWithHostMargin;
    host.units = 2;
    begin_stream(host, 100);
    // Two units need 2 * 101 / 2 = 101 at the fill, one more than there is.
    const auto result = host.submit({no::Transact{2}, "buy", "", no::Stop{101}});
    CHECK(host.asked == 0);
    REQUIRE(result.status == no::SubmitStatus::Accepted && result.handle);
    CHECK(host.native_working_request(*result.handle));
    REQUIRE(host.stream_push_bar({101, 101, 101, 101, 1, T + 60000}));
    CHECK(host.asked == 1);
    REQUIRE(host.stream_end(false));
    completed(host);
    CHECK(host.physical_position().signed_units == 2);
}

void stop_gap_uses_the_fills_rate() {
    Host host;
    begin_stream(host, 101);
    const auto buy = put(host, {no::Transact{1}, "buy", "", no::Stop{101}});
    // expectation corrected: the replacement was refused at the call, and the
    // old stop at its fill -> the new stop stands and trades, because a stated
    // size is asked at its fill, at the rate there (docs/pages/native-engine.md,
    // and 1.16.0). 102 / 2 = 51 fits 101. At the call's rate 102 would not.
    const auto change = host.replace(buy, {no::Transact{1}, "buy", "", no::Stop{102}});
    REQUIRE(change.status == no::ReplaceStatus::Replaced && change.successor);
    REQUIRE(host.stream_push_bar({102, 102, 102, 102, 1, T + 60000}));
    CHECK(!host.native_working_request(*change.successor));
    REQUIRE(host.stream_end(false));
    completed(host);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().handle() == *change.successor && fills.front().resolved_price == 102);
}

void deferred_stop_needs_the_money_of_both() {
    Host host;
    auto setup = spec("deferred stop");
    setup.initial_capital = 204;
    setup.initial_margin_fraction = 1;
    setup.price_tick = 1;
    setup.slippage_ticks = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar warmup{100, 100, 100, 100, 1, T};
    REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));
    const auto first = put(host, {no::Transact{1}, "first", "", no::Stop{102}});
    // Openings are independent. Defer conversion, not ownership: the stop
    // books at 102 + 1, so 206 buys two. With the first unit that is
    // 3 * 103 = 309, and the account has 204.
    const no::Sized buy{no::Side::Long, no::CashValue{206}, no::SizeTime::AtMatch};
    const auto second = put(host, {buy, "second", "", no::Stop{102}});
    REQUIRE(host.stream_push_bar({100, 104, 94, 100, 1, T + 60000}));
    CHECK(!host.native_working_request(second));
    REQUIRE(host.stream_end(false));
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills.size() == 1 && fills.front().handle() == first);
    const auto denied = events<no::MatchRejectedEvent>(host);
    REQUIRE(denied.size() == 1);
    CHECK(denied.front().handle() == second);
    CHECK(denied.front().cursor.point.path_phase == NativePathPhase::High);
    CHECK(denied.front().reason == no::MatchRejectReason::InitialMargin);
}

void match_size_uses_the_fills_funds() {
    Host host;
    begin_stream(host, 100);
    const no::Sized all{no::Side::Long, no::CashValue{100}, no::SizeTime::AtMatch};
    const auto funded = put(host, {all, "all", ""});
    // The match rate halves. A budget of 100 converts to two units, and
    // 2 * 100 / 2 = 100 is all there is. Fifty more buy a third unit.
    const no::Sized more{no::Side::Long, no::CashValue{50}, no::SizeTime::AtMatch};
    const auto unfunded = put(host, {more, "more", ""});
    REQUIRE(host.stream_push_bar({100, 100, 100, 100, 1, T + 60000}));
    REQUIRE(host.stream_end(false));
    completed(host);
    // expectation corrected: the first refused and the second filled -> the
    // first fills and the second is refused, because the money is asked at the
    // fill's rate and not at the call's (docs/pages/native-engine.md, and
    // 1.16.0): 3 * 100 / 2 = 150 against 100.
    const auto denied = events<no::MatchRejectedEvent>(host);
    REQUIRE(denied.size() == 1);
    CHECK(denied.front().handle() == unfunded);
    CHECK(denied.front().reason == no::MatchRejectReason::InitialMargin);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().handle() == funded);
    // expectation corrected: 1 -> 2, because 100 / (100 * 0.5) = 2.
    CHECK(fills.front().opened_units == 2);
}

void stop_at_the_next_open(bool registered, NativePrecommitVerdict answer, double next_open = 101) {
    MarginHost host;
    host.declare_native_precommit_hook(registered);
    host.answer = answer;
    host.price = host.notional = next_open;
    const bool filled = registered && answer == NativePrecommitVerdict::AdmitWithHostMargin;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto buy = tx(1);
        buy.trigger = no::Stop{101};
        // expectation corrected: refused without a cover, the host asked ->
        // accepted, the host not asked, because a stated size is asked for its
        // money at its fill (docs/pages/native-engine.md, and 1.16.0).
        expect_acceptance(h, buy);
        CHECK(host.asked == 0);
        CHECK(h.native_working_requests().size() == 1);
    };
    auto setup = spec("opening at a stop");
    setup.initial_capital = 100;
    setup.initial_margin_fraction = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, next_open});
    completed(host);
    CHECK(host.asked == (registered ? 1 : 0));
    // expectation corrected: a cover at the call left a gap to 102 unfunded ->
    // the cover at the fill covers it as well.
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == (filled ? 1u : 0u));
    CHECK(host.physical_position().signed_units == (filled ? 1 : 0));
    const auto denied = events<no::MatchRejectedEvent>(host);
    REQUIRE(denied.size() == (filled ? 0u : 1u));
    if (!filled)
        CHECK(denied.front().reason == (registered ? no::MatchRejectReason::HostPrecommit
                                                   : no::MatchRejectReason::InitialMargin));
}

void market_at_the_next_open(bool registered, std::uint32_t answer) {
    struct Orders {
        pf_strategy_t host{};
        std::uint32_t answer{};
        int asked = 0;
        int status = -1;
        std::uint32_t reason{};
        int pending = -1;
    } orders;
    orders.answer = answer;
    pf_native_callbacks_v1 table{};
    table.struct_size = sizeof(table);
    table.version = PF_NATIVE_API_VERSION;
    table.user = &orders;
    table.on_bar = [](void* user, const pf_bar_t*, const pf_native_decision_v1* at) {
        if (at->interval_index != 0) return 0;
        auto& state = *static_cast<Orders*>(user);
        pf_native_request_v1 buy{};
        buy.struct_size = sizeof(buy);
        buy.version = PF_NATIVE_API_VERSION;
        buy.intent = PF_NATIVE_INTENT_TRANSACT;
        buy.intent_value = 1;
        state.status = strategy_native_submit_v1(state.host, &buy, nullptr, &state.reason);
        state.pending = strategy_native_working_len_v1(state.host);
        return 0;
    };
    if (registered) {
        table.on_precommit = [](void* user, const pf_native_precommit_view_v1* view,
                                std::uint32_t* verdict) {
            auto& state = *static_cast<Orders*>(user);
            ++state.asked;
            // expectation corrected: asked at the call, before the order has a
            // number -> asked at the fill on the second bar, because a stated
            // size is asked for its money there (docs/pages/native-engine.md).
            CHECK(view->cursor_interval_index == 1 && view->incarnation != 0);
            CHECK(view->raw_price == 2 && view->resolved_price == 2);
            CHECK(view->would_open == 1 && view->inspected_opened_units == 1);
            CHECK(view->resulting_abs_notional == 2 && view->signed_units_after == 1);
            CHECK(view->inspected_current_ticket == 0 && view->closed_row_count == 0);
            *verdict = state.answer;
            return int(PF_NATIVE_ANSWER_PROVIDED);
        };
    }
    const auto defaults = spec("opening at market");
    pf_native_run_spec_v1 setup{};
    setup.struct_size = sizeof(setup);
    setup.session_key = defaults.identity.session_key.c_str();
    setup.run_number = 1;
    setup.input_tf = setup.script_tf = "1";
    setup.tickerid = defaults.tickerid.c_str();
    setup.ticker = setup.currency = setup.type = setup.basecurrency = "";
    setup.description = setup.volumetype = setup.chart_timezone = "";
    setup.timezone = defaults.timezone.c_str();
    setup.session = defaults.session.c_str();
    setup.initial_capital = setup.point_value = setup.account_fx = 1;
    setup.price_tick = defaults.price_tick;
    setup.allowed_open_directions = 3;
    setup.optional_mask = PF_NATIVE_SPEC_OPTIONAL_INITIAL_MARGIN_FRACTION;
    setup.initial_margin_fraction = 1;
    const pf_bar_t feed[] = {{2, 2, 2, 2, 1, T}, {2, 2, 2, 2, 1, T + 60000}};
    orders.host = strategy_native_host_create_v1(&table);
    REQUIRE(orders.host);
    CHECK(strategy_configure_native_v1(orders.host, &setup) == PF_NATIVE_OK);
    CHECK(strategy_native_run_v1(orders.host, feed, 2, nullptr) == PF_NATIVE_OK);
    double position = -1;
    CHECK(strategy_native_position_v1(orders.host, &position, nullptr, nullptr) == PF_NATIVE_OK);
    strategy_native_host_free(orders.host);
    const bool admitted = registered && answer == PF_NATIVE_PRECOMMIT_ADMIT_WITH_HOST_MARGIN;
    CHECK(orders.asked == (registered ? 1 : 0));
    // expectation corrected: refused at the call without a cover -> accepted,
    // and without a cover no position comes of it.
    CHECK(orders.status == PF_NATIVE_OK);
    CHECK(orders.pending == 1);
    CHECK(position == (admitted ? 1 : 0));
}

}

int main() {
    test("an explicit stop between callbacks is asked at its fill", explicit_stop_shortfall);
    test("the host can cover an explicit stop between callbacks", host_covers_explicit_stop);
    test("a stop gap needs the money at the rate of the fill", stop_gap_uses_the_fills_rate);
    test("a deferred stop needs the money of both intrabar", deferred_stop_needs_the_money_of_both);
    test("a match-sized opening spends the money of the fill", match_size_uses_the_fills_funds);
    test("a refused opening leaves the other order free to fill", refused_opening_leaves_the_other_order);
    test("the host covers the shortfall at the fill", [] {
        stop_at_the_next_open(true, NativePrecommitVerdict::AdmitWithHostMargin);
        stop_at_the_next_open(true, NativePrecommitVerdict::AdmitWithHostMargin, 102);
        market_at_the_next_open(true, PF_NATIVE_PRECOMMIT_ADMIT_WITH_HOST_MARGIN);
    });
    test("the host's refusal leaves no position", [] {
        stop_at_the_next_open(true, NativePrecommitVerdict::Refuse);
        market_at_the_next_open(true, PF_NATIVE_PRECOMMIT_REFUSE);
    });
    test("without a hook the shortfall ends the order at its fill", [] {
        stop_at_the_next_open(false, NativePrecommitVerdict::AdmitWithHostMargin);
        market_at_the_next_open(false, PF_NATIVE_PRECOMMIT_ADMIT_WITH_HOST_MARGIN);
    });
    return failures == 0 ? 0 : 1;
}
