// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

no::Request buy(no::Trigger trigger = no::Market{}) {
    return {no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "buy", "", trigger};
}

const no::ExecutionAppliedEvent& fill_for(const std::vector<no::ExecutionAppliedEvent>& fills,
                                         const no::RequestHandle& handle) {
    const auto found = std::find_if(fills.begin(), fills.end(),
        [&](const auto& fill) { return fill.handle() == handle; });
    REQUIRE(found != fills.end());
    return *found;
}

struct Book : Host {
    std::function<void()> next_tick;
    std::int64_t last_tick_calculation = 0;

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        const bool stop = std::holds_alternative<no::Stop>(facts.definition->request.trigger);
        return {facts.default_resolved_price, stop ? 2.0 : 1.0};
    }

    void on_native_recalculate(const Bar&, const NativeDecisionContext& context,
                               NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent*) override {
        // expectation corrected: no calculation behind a fill -> one behind each,
        // because native_run_spec.hpp has EveryModeledPoint calculate there as well.
        // These rows answer at the print's own, which comes after all its fills.
        if (reason != NativeCalculationReason::Tick) return;
        last_tick_calculation = context.coordinate.effective_time_ms;
        if (next_tick) std::exchange(next_tick, {})();
    }

    void start() {
        NativeRunSpec s;
        s.identity = {scenario, 1};
        s.input_tf = s.script_tf = "1";
        s.tickerid = "TEST:BOOK";
        s.timezone = "UTC";
        s.session = "24x7";
        s.initial_capital = 1000;
        s.point_value = s.account_fx = 1;
        s.price_tick = 1;
        s.quantity_grid = 1;
        s.calculation = NativeCalculationTrigger::EveryModeledPoint;
        s.event_retention = NativeEventRetention::Full;
        REQUIRE(configure_native(s).status == NativeSetupStatus::Applied);
        const Bar warmup{10, 10, 10, 10, 1, T - 60000};
        REQUIRE(stream_begin(&warmup, 1, "1", "1"));
        REQUIRE(stream_push_tick({T, 1, 10, 1}));
    }

    void finish() {
        REQUIRE(stream_end(false));
        completed(*this);
    }
};

void cancel_reached_stop_limit() {
    Book host;
    host.start();
    const auto first = put(host, buy());
    const auto pair = put(host, buy(no::StopLimit{11, 9}));
    std::optional<no::CancelStatus> result;
    host.next_tick = [&] {
        CHECK(!host.native_working_request(first));
        result = host.cancel(pair).status;
    };
    REQUIRE(host.stream_push_tick({T + 1, 2, 12, 1}));
    CHECK(result == no::CancelStatus::Cancelled);
    // The return would fill the bid if the cancellation missed it.
    REQUIRE(host.stream_push_tick({T + 2, 3, 9, 1}));
    host.finish();
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills.size() == 1);
    CHECK(fill_for(fills, first).resolved_price == 12);
}

void replace_collected_orders() {
    Book host;
    host.start();
    const auto first = put(host, buy());
    const auto stop = put(host, buy(no::Stop{11}));
    const auto market = put(host, buy());
    std::optional<no::ReplaceStatus> stop_result, market_result;
    host.next_tick = [&] {
        CHECK(!host.native_working_request(first));
        stop_result = host.replace(stop, tx(4)).status;
        market_result = host.replace(market, {no::Transact{5}, "buy", "", no::Stop{15}}).status;
    };
    REQUIRE(host.stream_push_tick({T + 1, 2, 12, 1}));
    host.finish();
    CHECK(stop_result == no::ReplaceStatus::NotWorking);
    CHECK(market_result == no::ReplaceStatus::NotWorking);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills.front().handle() == first);
    const auto& stopped = fill_for(fills, stop);
    const auto& ready = fill_for(fills, market);
    const auto* trigger = std::get_if<no::Stop>(&stopped.request().trigger);
    CHECK(trigger && trigger->price == 11);
    CHECK(std::holds_alternative<no::Market>(ready.request().trigger));
    CHECK(stopped.cursor.point.ordinal == fills.front().cursor.point.ordinal);
    CHECK(ready.cursor.point.ordinal == fills.front().cursor.point.ordinal);
    CHECK(stopped.opened_units == 2 && stopped.resolved_price == 12);
    CHECK(ready.opened_units == 1 && ready.resolved_price == 12);
}

void trail_and_bid_before_calculations() {
    Book host;
    host.start();
    put(host, buy());
    REQUIRE(host.stream_push_tick({T + 1, 2, 10, 1}));
    const auto bid = buy(no::Limit{9});
    const auto limit = put(host, bid);
    const auto trail = put(host, {no::HostSized{no::HostSizedKind::Close, std::nullopt},
                                  "exit", "", no::Trail{1, std::nullopt}});
    REQUIRE(host.stream_push_tick({T + 2, 3, 10, 1}));
    REQUIRE(host.last_tick_calculation == T + 2);
    const auto tracking = host.native_working_request(trail);
    REQUIRE(tracking && std::holds_alternative<no::TrailTrack>(tracking->trigger_state));

    // The sale and the bid have both traded by the time the host replies.
    host.next_tick = [&] {
        CHECK(host.physical_position().signed_units == 1);
        CHECK(!host.native_working_request(trail));
        CHECK(!host.native_working_request(limit));
        no::ReplaceOptions options;
        options.keep_handle = true;
        CHECK(host.replace(limit, bid, options).status == no::ReplaceStatus::NotWorking);
        CHECK(host.cancel(limit).status == no::CancelStatus::NotWorking);
    };
    REQUIRE(host.stream_push_tick({T + 3, 4, 8, 1}));
    CHECK(!host.next_tick);
    REQUIRE(host.stream_push_tick({T + 4, 5, 8, 1}));
    host.finish();
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    // expectation corrected: sale, bid -> bid, sale, because the bid was sent
    // first ("the one that was sent first, whatever its kind, its side and the
    // distance of its price", docs/pages/native-engine.md), as in version 1.16.0.
    const auto& purchase = fills[1];
    const auto& sale = fills[2];
    CHECK(sale.handle() == trail && sale.closed_units == 1 && sale.resolved_price == 8);
    CHECK(purchase.handle() == limit && purchase.opened_units == 1 && purchase.resolved_price == 9);
    CHECK(sale.effective_time_ms() == T + 3 && purchase.effective_time_ms() == T + 3);
    CHECK(sale.cursor.point.ordinal == purchase.cursor.point.ordinal && sale.cursor.t == purchase.cursor.t);
}
} // namespace

int main() {
    r4_test::test("a tick can cancel a reached stop-limit after a fill", cancel_reached_stop_limit);
    r4_test::test("a tick cannot replace collected orders", replace_collected_orders);
    r4_test::test("the resting bid fills before the trail sent behind it on the same tick", trail_and_bid_before_calculations);
    return r4_test::failures == 0 ? 0 : 1;
}
