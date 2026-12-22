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

void replace_roster_close(bool direct, double side) {
    Host host;
    auto& consumer = NativeExecutionConsumer::bound(host);
    consumer.set_direct_mutation(direct);
    no::RequestHandle entry, close;
    const double stop = 100 + side * 5, limit = 100 + side * 4;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto request = member(side, "entry", limit, 1);
            request.trigger = no::StopLimit{stop, limit};
            entry = put(h, request);
            const auto roster = h.cohort_open();
            h.cohort_add(roster, entry);
            auto exit = r4_terms::host_close();
            exit.owner = no::BindCohort{roster};
            exit.trigger = no::Limit{100 + side * 10};
            exit.group = no::Member{1, 2, no::GroupEffect::Cancel};
            close = put(h, exit);
        } else if (h.calculations == 2) {
            // The roster has no lot yet. Only the entry has a price in the queue.
            REQUIRE(h.native_working_request(close));
            REQUIRE(consumer.orders_->state().orders.size() == 1);
            REQUIRE(consumer.orders_->working_units(entry.incarnation) == 1);
            const auto result = h.replace(close, flat());
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            CHECK(!h.native_working_request(entry));
            const auto ended = events<no::CancelledEvent>(h);
            CHECK(ended.size() == 1 && ended[0].handle() == entry
                  && ended[0].reason == no::CancelReason::Group
                  && ended[0].cause && ended[0].cause->ordinal == result.event_ordinal);
        }
    };
    run(host, spec("replace-roster"), {100, 100, stop, limit});
    completed(host);
    REQUIRE(host.calculations == 4);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
}

void replace_waiting_member(bool direct, double side, bool reprice) {
    Host host;
    auto& consumer = NativeExecutionConsumer::bound(host);
    consumer.set_direct_mutation(direct);
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto parent = tx(side, "parent");
        parent.trigger = no::Stop{100 + side * 20};
        auto child = reduce(1);
        child.owner = no::WaitForApplied{put(h, parent)};
        child.trigger = no::Limit{100 + side * 10};
        child.group = no::Member{1, 1, no::GroupEffect::Cancel};
        const auto target = put(h, child);
        const auto peer = put(h, member(side, "peer", 100 - side * 10, 2));
        auto other = child;
        other.group = no::Member{1, 3, no::GroupEffect::Cancel};
        const auto waiting = put(h, other);
        REQUIRE(consumer.orders_->state().orders.size() == 2);
        const auto* row = consumer.request_core().find_live(target);
        REQUIRE(row && std::holds_alternative<no::Wait>(row->authority));

        child.trigger = no::Limit{100 + side * 11};
        if (!reprice) {
            child.intent = no::Flatten{};
            child.trigger = no::Stop{100 - side * 5};
        }
        no::ReplaceOptions options;
        options.keep_handle = direct;
        const auto result = h.replace(target, child, options);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        CHECK(h.native_working_request(*result.successor));
        const auto ended = events<no::CancelledEvent>(h);
        if (reprice) {
            CHECK(ended.empty());
            CHECK(h.native_working_request(peer) && h.native_working_request(waiting));
            CHECK(consumer.orders_->working_units(peer.incarnation) == 1);
            return;
        }
        CHECK(!h.native_working_request(peer) && !h.native_working_request(waiting));
        CHECK(consumer.orders_->working_units(peer.incarnation) == 0);
        CHECK(ended.size() == 2 && ended[0].handle() == peer && ended[1].handle() == waiting);
        for (const auto& event : ended) {
            CHECK(event.reason == no::CancelReason::Group);
            CHECK(event.cause && event.cause->ordinal == result.event_ordinal);
        }
    };
    run(host, spec("replace-waiting"), {100, 100});
    completed(host);
    REQUIRE(host.calculations == 2);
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

// The hook would refuse, and so would the money. The fill can't happen, so
// the hook isn't asked, and the refusal for money ends the peer as always.
void funds_answer_before_the_hook(bool direct, double side) {
    r4_terms::TermsHost host;
    NativeExecutionConsumer::bound(host).set_direct_mutation(direct);
    host.validator = [](const NativePrecommitView&) { return NativePrecommitVerdict::Refuse; };
    auto setup = spec("group-funds-hook");
    setup.initial_capital = 100;
    setup.initial_margin_fraction = 1;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    no::RequestHandle peer, order;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto resting = member(side, "peer", 90, 1);
            if (side < 0) resting.trigger = no::Stop{90};
            peer = put(h, resting);
            // 200 in cash is two units at 100. The account pays for one.
            auto next = member(side, "order", 100, 2);
            next.trigger = no::Stop{100};
            next.intent = no::Sized{side > 0 ? no::Side::Long : no::Side::Short,
                                    no::CashValue{200}, no::SizeTime::AtMatch};
            order = put(h, next);
        } else if (h.calculations == 2) {
            const auto rejected = events<no::MatchRejectedEvent>(h);
            REQUIRE(rejected.size() == 1);
            CHECK(rejected.front().handle() == order);
            CHECK(rejected.front().reason == no::MatchRejectReason::InitialMargin);
            check_peer(h, peer, rejected.front().ordinal);
        }
    };
    run(host, setup, {100, 100, 90});
    completed(host);
    CHECK(host.calculations == 3);
    CHECK(host.precommit_views.empty());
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

// A stop and a limit close everything, and each ends the other. Moving one of
// them ends neither: docs/order-machine.md keeps the group while the new order
// has units and the same function, kind and group, and 1.16.0 kept it too.
// The pair is sent for two lots already held, before their entries fill, or
// bound to one entry of two units.
enum class Pair { Held, Early, Bound };

void move_full_close(bool direct, double side, bool keep, bool stop_moves, int moves, Pair pair) {
    Host host;
    NativeExecutionConsumer::bound(host).set_direct_mutation(direct);
    const double entry = pair == Pair::Held ? 100 : 100 + side * 2;
    // The stop waits 5 behind 100 and the limit 5 ahead. Each move is one
    // point towards the gain. The last bar stands at the peer's price.
    const double end = 100 + (stop_moves ? side : -side) * 5;
    const auto level = [&](int move) -> no::Trigger {
        if (stop_moves) return no::Stop{100 - side * (5 - move)};
        return no::Limit{100 + side * (5 + move)};
    };
    const int sent = pair == Pair::Held ? 2 : 1;
    auto close = flat("moved");
    close.group = no::Member{1, 1, no::GroupEffect::Cancel};
    no::RequestHandle moved, peer;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto open = tx(pair == Pair::Bound ? 2 * side : side);
            if (pair != Pair::Held) open.trigger = no::Stop{entry};
            const auto first = put(h, open);
            if (pair == Pair::Bound) close.owner = no::WaitForApplied{first};
            else put(h, open);
        }
        if (h.calculations == sent) {
            close.trigger = level(0);
            moved = put(h, close);
            auto other = close;
            other.label = "peer";
            other.trigger = stop_moves ? no::Trigger{no::Limit{end}} : no::Trigger{no::Stop{end}};
            other.group = no::Member{1, 2, no::GroupEffect::Cancel};
            peer = put(h, other);
        } else if (h.calculations > sent && h.calculations <= sent + moves) {
            close.trigger = level(h.calculations - sent);
            no::ReplaceOptions options;
            options.keep_handle = keep;
            const auto result = h.replace(moved, close, options);
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            CHECK((*result.successor == moved) == keep);
            moved = *result.successor;
            CHECK(h.native_working_request(moved) && h.native_working_request(peer));
            CHECK(events<no::CancelledEvent>(h).empty());
        } else if (h.calculations == 5) {
            const auto fills = events<no::ExecutionAppliedEvent>(h);
            REQUIRE(fills.size() == (pair == Pair::Bound ? 2u : 3u)); // the entries and one close
            const auto& last = fills.back();
            CHECK(last.handle() == peer && last.resolved_price == end);
            CHECK(last.closed_units == 2 && last.opened_units == 0);
            CHECK(h.physical_position().signed_units == 0);
            CHECK(events<no::CancelledEvent>(h).size() == 1);
            check_peer(h, moved, last.ordinal);
        }
    };
    auto setup = spec("group-full-close");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100, entry, end});
    completed(host);
    CHECK(host.calculations == 5);
}

// The same page ends the peer when the group or the kind of trigger changes, or
// when a number of units becomes everything.
enum class Leave { Group, Trigger, Size };

void full_close_leaves(bool direct, double side, Leave leave) {
    Host host;
    NativeExecutionConsumer::bound(host).set_direct_mutation(direct);
    no::RequestHandle moved, peer;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(2 * side));
        } else if (h.calculations == 2) {
            auto close = leave == Leave::Size ? reduce(2) : flat();
            close.trigger = no::Stop{100 - side * 5};
            close.group = no::Member{1, 1, no::GroupEffect::Cancel};
            moved = put(h, close);
            auto other = flat("peer");
            other.trigger = no::Limit{100 + side * 5};
            other.group = no::Member{1, 2, no::GroupEffect::Cancel};
            peer = put(h, other);
        } else if (h.calculations == 3) {
            auto next = flat();
            next.trigger = no::Stop{100 - side * 4};
            if (leave == Leave::Trigger) next.trigger = no::Limit{100 + side * 6};
            if (leave != Leave::Group) next.group = no::Member{1, 1, no::GroupEffect::Cancel};
            no::ReplaceOptions options;
            options.keep_handle = direct;
            const auto result = h.replace(moved, next, options);
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            CHECK(h.native_working_request(*result.successor));
            check_peer(h, peer, result.event_ordinal);
        }
    };
    auto setup = spec("group-full-close-leaves");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100});
    completed(host);
    CHECK(host.calculations == 3);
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
            const std::string label = std::string(direct ? "direct " : "prepared ")
                + (side > 0 ? "long " : "short ");
            test((label + "replace roster close").c_str(), [&] { replace_roster_close(direct, side); });
            test((label + "replace waiting member").c_str(), [&] { replace_waiting_member(direct, side, false); });
            test((label + "reprice waiting member").c_str(), [&] { replace_waiting_member(direct, side, true); });
            test("only a refusal at the fill ends the peer", [&] { funds_at_call_and_fill(direct, side); });
            test("the money answers before the hook", [&] { funds_answer_before_the_hook(direct, side); });
            for (bool keep : {false, true}) {
                const auto row = [&](const char* name, bool stop_moves, int moves, Pair pair) {
                    test((label + (keep ? "kept handle " : "new handle ") + name).c_str(),
                         [&] { move_full_close(direct, side, keep, stop_moves, moves, pair); });
                };
                row("full stop moves", true, 1, Pair::Held);
                row("full limit moves", false, 1, Pair::Held);
                row("full stop moves twice", true, 2, Pair::Held);
                row("full stop moves before the entries fill", true, 1, Pair::Early);
                row("full stop bound to its entry moves", true, 1, Pair::Bound);
            }
            const auto leaves = [&](const char* name, Leave leave) {
                test((label + name).c_str(), [&] { full_close_leaves(direct, side, leave); });
            };
            leaves("full close leaves its group", Leave::Group);
            leaves("full close changes its trigger", Leave::Trigger);
            leaves("sized close becomes full", Leave::Size);
        }
    }
    return failures == 0 ? 0 : 1;
}
