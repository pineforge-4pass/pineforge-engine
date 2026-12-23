#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {

// Each fill is asked for the whole position it leaves and for its own fee
// (docs/pages/native-engine.md, "Opening admission").
void opening_funds() {
    auto setup = spec("opening funds", 1);
    setup.initial_capital = 1000;
    setup.initial_margin_fraction = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    Host buyer;
    buyer.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
    };
    run(buyer, setup, {999.50, 999.50});
    completed(buyer);
    // expectation corrected: filled -> refused, because the fee comes off the
    // equity at the fill, as in 1.16.0: 999.50 does not fit 1000 - 1.
    CHECK(events<no::ExecutionAppliedEvent>(buyer).empty());
    const auto beyond = events<no::MatchRejectedEvent>(buyer);
    REQUIRE(beyond.size() == 1);
    CHECK(beyond.front().reason == no::MatchRejectReason::InitialMargin);
    CHECK(buyer.native_marked_equity(999.50) == 1000);

    setup.fee_value = 0;
    Host orders;
    orders.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(1, "first"));
        put(h, tx(1, "second"));
        put(h, tx(2, "larger"));
    };
    run(orders, setup, {500, 600});
    completed(orders);
    // expectation corrected: 2 held, 1 refused -> 1 held, 2 refused, because
    // the first fill leaves too little for a second unit at the open, as in
    // 1.16.0: 2 * 600 does not fit 1000.
    CHECK(orders.physical_position().signed_units == 1);
    const auto refused = events<no::MatchRejectedEvent>(orders);
    REQUIRE(refused.size() == 2);
    CHECK(refused.front().request().label == "second");
    CHECK(refused.back().request().label == "larger");
    for (const auto& event : refused) CHECK(event.reason == no::MatchRejectReason::InitialMargin);

    // 3 * 0.10 is 0.30000000000000004. Rounded to ten digits it fits 0.30
    // (docs/pages/native-engine.md, "How the account reckons").
    Host rounded;
    setup.initial_capital = 0.30;
    setup.ten_digit_money = true;
    rounded.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(3));
    };
    run(rounded, setup, {0.10, 0.10});
    completed(rounded);
    CHECK(rounded.physical_position().signed_units == 3);
}

// Rules 1 and 13: the stop ends the downward leg. An offer already
// past its trigger takes that price; a higher offer waits for the return.
void stop_limit_booking() {
    Host host;
    host.beginning = [](Host& h) {
        put(h, {no::Transact{-1}, "reached", "", no::StopLimit{106.75, 106.25}});
        put(h, {no::Transact{-1}, "waiting", "", no::StopLimit{106.75, 107.25}});
    };
    auto setup = spec("stop and limit");
    setup.price_tick = 0.25;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bar{107.25, 108.50, 106.25, 107, 1, T};
    host.run(&bar, 1);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "reached");
    CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Low);
    CHECK(fills[0].cursor.t == 0.5);
    CHECK(fills[0].resolved_price == 106.75);
    CHECK(fills[1].request().label == "waiting");
    CHECK(fills[1].cursor.point.path_phase == NativePathPhase::High);
    CHECK(fills[1].resolved_price == 107.25);
}

// Rule 13: at the exact trigger the limit books its own level,
// even when a stop trades first at the same point.
void limit_receipt() {
    struct QuotingHost : Host {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            if (!facts.is_buy) terms.units = 1;
            return terms;
        }
    } host;
    host.beginning = [](Host& h) {
        put(h, {no::Transact{1}, "stop", "", no::Stop{101}});
        put(h, {no::HostSized{no::HostSizedKind::Open, no::Side::Short},
                "offer", "", no::Limit{100.75}});
    };
    auto setup = spec("shared crossing");
    setup.price_tick = 0.25;
    setup.limit_fill_penetration_ticks = 1;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bar{100, 102, 97, 100, 1, T};
    host.run(&bar, 1);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto receipts = events<no::TermsResolvedEvent>(host);
    REQUIRE(fills.size() == 2);
    REQUIRE(receipts.size() == 1);
    const auto& receipt = receipts.front();
    CHECK(fills[0].resolved_price == 101);
    CHECK(receipt.cursor.point.ordinal == fills[0].cursor.point.ordinal);
    CHECK(receipt.cursor.t == fills[0].cursor.t);
    CHECK(receipt.handle() == fills[1].handle());
    CHECK(receipt.input.price_kind == no::NativeCandidatePriceKind::TriggerLevel);
    CHECK(receipt.input.raw_price == 100.75);
    CHECK(receipt.input.default_resolved_price == 100.75);
    CHECK(receipt.input.terms.resolved_price == 100.75);
    CHECK(fills[1].resolved_price == 100.75);
}

// The first jump after placement books at the arriving price.
void limit_on_a_better_quote() {
    for (double units : {1.0, -1.0}) {
        const double first = 100 + units;
        const double better = 100 - units;
        const auto place = [units](Host& h) {
            put(h, {no::Transact{units}, "limit", "", no::Limit{100}});
        };
        auto setup = spec("better quote");
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        Host history;
        history.calculation = [&](Host& h) {
            if (h.calculations == 1) place(h);
        };
        run(history, setup, {first, better});
        completed(history);
        const auto opening = events<no::ExecutionAppliedEvent>(history);
        REQUIRE(opening.size() == 1);
        CHECK(opening.front().cursor.point.path_phase == NativePathPhase::Open);
        CHECK(opening.front().resolved_price == better);

        Host live;
        setup.calculation = NativeCalculationTrigger::EveryModeledPoint;
        REQUIRE(live.configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar warmup{first, first, first, first, 1, T - 60000};
        REQUIRE(live.stream_begin(&warmup, 1, "1", "1"));
        const int before = live.calculations;
        live.calculation = [&](Host& h) {
            if (h.calculations == before + 1) place(h);
        };
        REQUIRE(live.stream_push_tick({T, 1, first, 1}));
        CHECK(live.calculations == before + 1);
        REQUIRE(live.native_working_requests().size() == 1);
        REQUIRE(live.stream_push_tick({T + 1, 2, better, 1}));
        REQUIRE(live.stream_end(false));
        completed(live);
        const auto fills = events<no::ExecutionAppliedEvent>(live);
        REQUIRE(fills.size() == 1);
        CHECK(fills.front().effective_time_ms() == T + 1);
        CHECK(fills.front().opened_units == units);
        // expectation corrected: 100 -> better, because the limit was just placed.
        CHECK(fills.front().resolved_price == better);
    }
}

void rested_limit_on_a_better_quote() {
    for (double units : {1.0, -1.0}) {
        const double first = 100 + units;
        const double better = 100 - units;
        auto setup = spec("rested limit");
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        setup.calculation = NativeCalculationTrigger::EveryModeledPoint;
        Host live;
        REQUIRE(live.configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar warmup{first, first, first, first, 1, T - 60000};
        REQUIRE(live.stream_begin(&warmup, 1, "1", "1"));
        const int before = live.calculations;
        live.calculation = [&](Host& h) {
            if (h.calculations == before + 1)
                put(h, {no::Transact{units}, "limit", "", no::Limit{100}});
        };
        REQUIRE(live.stream_push_tick({T, 1, first, 1}));
        REQUIRE(live.stream_push_tick({T + 1, 2, first, 1}));
        CHECK(live.calculations == before + 2);
        REQUIRE(live.native_working_requests().size() == 1);
        REQUIRE(live.stream_push_tick({T + 2, 3, better, 1}));
        REQUIRE(live.stream_end(false));
        completed(live);
        const auto fills = events<no::ExecutionAppliedEvent>(live);
        REQUIRE(fills.size() == 1);
        CHECK(fills.front().effective_time_ms() == T + 2);
        CHECK(fills.front().opened_units == units);
        CHECK(fills.front().resolved_price == 100);
    }
}

}

int main() {
    test("opening funds come from the fill", opening_funds);
    test("a stop starts its limit where it arms", stop_limit_booking);
    test("a shared crossing keeps the limit on the receipt", limit_receipt);
    test("a better quote crosses a live limit", limit_on_a_better_quote);
    test("a limit resting through a calculation books its own level", rested_limit_on_a_better_quote);
    return failures == 0 ? 0 : 1;
}
