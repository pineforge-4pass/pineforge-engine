// SPDX-License-Identifier: Apache-2.0
#include "native_terms_fixture.hpp"

using namespace r4_test;

namespace {

no::Request member(double units, const char* label, double price, std::int64_t cohort) {
    auto request = tx(units, label);
    request.trigger = no::Limit{price};
    request.group = no::Member{1, cohort, no::GroupEffect::Cancel};
    return request;
}

void check_peer(Host& host, const no::RequestHandle& peer, std::uint64_t cause) {
    const auto& consumer = NativeExecutionConsumer::bound(host);
    CHECK(consumer.orders_->working_units(peer.incarnation) == 0);
    CHECK(!host.native_working_request(peer));
    const auto& core = consumer.request_core();
    REQUIRE(core.group_effect_receipt_count() == 1);
    const auto receipt = core.group_effect_receipt(0);
    CHECK(receipt.effect == no::GroupEffect::Cancel);
    CHECK(receipt.recipient == peer && receipt.cause.ordinal == cause);
    const auto cancelled = events<no::CancelledEvent>(host);
    REQUIRE(!cancelled.empty());
    const auto& row = cancelled.back();
    CHECK(row.handle() == peer && row.reason == no::CancelReason::Group);
    CHECK(row.cause == receipt.cause && row.ordinal == receipt.outcome_ordinal);
}

enum class Command { Cancel, Replace, Reprice };

void command_with_peer(bool direct, double side, Command command) {
    Host host;
    NativeExecutionConsumer::bound(host).set_direct_mutation(direct);
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto first = member(side, "A", 100 - side * 10, 1);
        const auto a = put(h, first);
        const auto b = put(h, member(side, "B", 100 - side * 11, 2));
        if (command == Command::Cancel) {
            const auto result = h.cancel(a);
            REQUIRE(result.status == no::CancelStatus::Cancelled);
            CHECK(h.native_working_requests().empty());
            const auto cancelled = events<no::CancelledEvent>(h);
            REQUIRE(!cancelled.empty());
            CHECK(cancelled.front().handle() == a && cancelled.front().reason == no::CancelReason::User);
            check_peer(h, b, result.event_ordinal);
            CHECK(h.cancel(b).status == no::CancelStatus::NotWorking);
            return;
        }
        first.trigger = no::Limit{100 - side * 12};
        if (command == Command::Replace) first.group = no::NoGroup{};
        no::ReplaceOptions options;
        options.keep_handle = direct;
        const auto result = h.replace(a, first, options);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        CHECK(h.native_working_request(*result.successor));
        if (command == Command::Replace) {
            check_peer(h, b, result.event_ordinal);
        } else {
            CHECK(h.native_working_request(b));
            CHECK(events<no::CancelledEvent>(h).empty());
        }
    };
    run(host, spec("group-command"), {100, 100 - side * 11});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (command == Command::Reprice) {
        REQUIRE(fills.size() == 1);
        CHECK(fills.front().request().label == "B");
    } else CHECK(fills.empty());
}

void funds_at_call_and_fill(bool direct, double side) {
    Host host;
    NativeExecutionConsumer::bound(host).set_direct_mutation(direct);
    auto setup = spec("group-funds");
    setup.initial_capital = 100;
    setup.initial_margin_fraction = 1;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    no::RequestHandle a, c;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto resting = member(side, "A", 90, 1);
            // A sell limit above 100 would itself exceed the call budget.
            if (side < 0) resting.trigger = no::Stop{90};
            a = put(h, resting);
            auto next = member(2 * side, "C", 100, 2);
            next.trigger = no::Stop{100};
            expect_placement_refusal(h, next);
            CHECK(h.native_working_request(a));
            CHECK(events<no::CancelledEvent>(h).empty());
            next.intent = no::Sized{side > 0 ? no::Side::Long : no::Side::Short,
                                    no::CashValue{200}, no::SizeTime::AtMatch};
            c = put(h, next);
        } else if (h.calculations == 2) {
            const auto rejected = events<no::MatchRejectedEvent>(h);
            REQUIRE(rejected.size() == 1);
            CHECK(rejected.front().handle() == c);
            CHECK(rejected.front().reason == no::MatchRejectReason::InitialMargin);
            CHECK(h.native_working_requests().empty());
            check_peer(h, a, rejected.front().ordinal);
        }
    };
    run(host, setup, {100, 100, 90});
    completed(host);
    CHECK(host.calculations == 3);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
}

void explicit_targets_and_dependants(bool direct) {
    Host host;
    NativeExecutionConsumer::bound(host).set_direct_mutation(direct);
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto a = put(h, member(1, "A", 90, 1));
        const auto b = put(h, member(1, "B", 89, 2));
        auto child = reduce(1);
        child.owner = no::WaitForApplied{b};
        const auto waiting = put(h, child);
        REQUIRE(h.cancel(a).status == no::CancelStatus::Cancelled);
        const auto ended = events<no::CancelledEvent>(h);
        REQUIRE(ended.size() == 3);
        CHECK(ended[1].handle() == b && ended[1].reason == no::CancelReason::Group);
        CHECK(ended[2].handle() == waiting && ended[2].reason == no::CancelReason::OwnerGone);
        CHECK(ended[2].cause && ended[2].cause->ordinal == ended[1].ordinal);

        // Both new handles are explicit targets of cancel-all.
        put(h, member(1, "A", 90, 1));
        put(h, member(1, "B", 89, 2));
        CHECK(h.cancel_all() == 2);
        CHECK(h.native_working_requests().empty());
        const auto all = events<no::CancelledEvent>(h);
        REQUIRE(all.size() == 5);
        CHECK(all[3].reason == no::CancelReason::User && all[4].reason == no::CancelReason::User);
    };
    run(host, spec("group-targets"), {100, 89});
    completed(host);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
}

void cancel_all_with_waiting_call(bool direct) {
    struct MarginHost final : Host {
        std::vector<no::MarginCallEvent> notices;
        void on_margin_call(const no::MarginCallEvent& call) override { notices.push_back(call); }
    } host;
    auto& consumer = NativeExecutionConsumer::bound(host);
    consumer.set_direct_mutation(direct);
    auto setup = spec("group-cancel-all");
    setup.initial_capital = 2200;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    auto& margin = setup.margin.emplace();
    margin.initial_long = margin.initial_short = 0;
    margin.maintenance_long = margin.maintenance_short = .5;
    margin.shortfall_multiple = 4;
    no::RequestHandle a, b, child;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto entry = tx(40, "entry");
            entry.trigger = no::Stop{110};
            put(h, entry);
            a = put(h, member(1, "A", 90, 1));
            b = put(h, member(1, "B", 89, 2));
            auto exit = reduce(1);
            exit.owner = no::WaitForApplied{b};
            child = put(h, exit);
            // A reprice moves the parent behind its child in the working book.
            no::ReplaceOptions options;
            options.keep_handle = true;
            const auto result = h.replace(b, member(1, "B", 88, 2), options);
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor == b);
        } else if (h.calculations == 2) {
            const auto& orders = *consumer.orders_;
            REQUIRE(orders.waiting() && orders.decision().id == "Margin call 0");
            REQUIRE(orders.working_units(a.incarnation) == 1 && orders.working_units(b.incarnation) == 1);
            CHECK(h.cancel_all() == 3);
            CHECK(h.native_working_requests().empty());
            CHECK(orders.state().orders.empty() && orders.state().margin_calls == 1);
            CHECK(orders.decision().id.empty());
            const auto ended = events<no::CancelledEvent>(h);
            REQUIRE(ended.size() == 3);
            CHECK(ended[0].handle() == a && ended[0].reason == no::CancelReason::User);
            CHECK(ended[1].handle() == b && ended[1].reason == no::CancelReason::User);
            CHECK(ended[2].handle() == child && ended[2].reason == no::CancelReason::OwnerGone);
            CHECK(ended[2].cause && ended[2].cause->ordinal == ended[1].ordinal);
            CHECK(consumer.request_core().group_effect_receipt_count() == 0);
        }
    };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 111, 99, 100, 1, T + 60000},
                  {100, 100, 100, 100, 1, T + 120000}};
    host.run(bars, 3);
    completed(host);
    // The next look still needs 2000 against 1800. Only the new call trades.
    REQUIRE(host.notices.size() == 1);
    const auto& call = host.notices.front();
    CHECK(call.id == "Margin call 1" && call.bar_time_ms == T + 120000);
    CHECK(call.units == 16 && call.fill_price == 100 && call.equity == 1800 && call.required == 2000);
    CHECK(host.physical_position().signed_units == 24);
}

} // namespace

int main() {
    for (bool direct : {false, true}) {
        test("group dependency and explicit targets", [&] { explicit_targets_and_dependants(direct); });
        test("cancel all with a waiting call", [&] { cancel_all_with_waiting_call(direct); });
        for (double side : {1.0, -1.0}) {
            test("cancel ends the peer", [&] { command_with_peer(direct, side, Command::Cancel); });
            test("leaving the group ends the peer", [&] { command_with_peer(direct, side, Command::Replace); });
            test("repricing keeps the peer", [&] { command_with_peer(direct, side, Command::Reprice); });
            test("only a refusal at the fill ends the peer", [&] { funds_at_call_and_fill(direct, side); });
        }
    }
    return failures == 0 ? 0 : 1;
}
