// SPDX-License-Identifier: Apache-2.0
#include "native_terms_fixture.hpp"
#include "queued_units.hpp"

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
    CHECK(!consumer.orders_->holds(peer.incarnation));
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

// expectation corrected: B ended with A -> B works on and trades, because a
// cancel or a replace names one order (docs/pages/native-engine.md, and 1.16.0).
void command_with_peer(double side, Command command, bool keep) {
    Host host;
    auto& consumer = NativeExecutionConsumer::bound(host);
    no::RequestHandle b;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto first = member(side, "A", 100 - side * 10, 1);
        const auto a = put(h, first);
        b = put(h, member(side, "B", 100 - side * 11, 2));
        if (command == Command::Cancel) {
            REQUIRE(h.cancel(a).status == no::CancelStatus::Cancelled);
            const auto cancelled = events<no::CancelledEvent>(h);
            REQUIRE(cancelled.size() == 1);
            CHECK(cancelled.front().handle() == a && cancelled.front().reason == no::CancelReason::User);
        } else {
            first.trigger = no::Limit{100 - side * 12};
            if (command == Command::Replace) first.group = no::NoGroup{};
            no::ReplaceOptions options;
            options.keep_handle = keep;
            const auto result = h.replace(a, first, options);
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            CHECK(h.native_working_request(*result.successor));
            CHECK(events<no::CancelledEvent>(h).empty());
        }
        CHECK(h.native_working_request(b));
        CHECK(queued_units(*consumer.orders_, b) == 1);
        CHECK(consumer.request_core().group_effect_receipt_count() == 0);
    };
    // The last bar stands at B's price and one point short of the new A's.
    run(host, spec("group-command"), {100, 100 - side * 11});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().handle() == b && fills.front().resolved_price == 100 - side * 11);
}

void replace_roster_close(double side) {
    Host host;
    auto& consumer = NativeExecutionConsumer::bound(host);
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
            // The roster has no lot yet. Its close waits in the queue beside the entry.
            REQUIRE(h.native_working_request(close));
            // expectation corrected: 1 -> 2, because a close at a price is one
            // order in the queue from its call on, whatever its scope holds.
            REQUIRE(consumer.orders_->state().orders.size() == 2);
            REQUIRE(queued_units(*consumer.orders_, entry) == 1);
            const auto result = h.replace(close, flat());
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            // expectation corrected: the entry ended with the close -> it works
            // on, because a replace names one order (docs/pages/native-engine.md).
            CHECK(h.native_working_request(entry));
            CHECK(queued_units(*consumer.orders_, entry) == 1);
        }
    };
    run(host, spec("replace-roster"), {100, 100, stop, limit});
    completed(host);
    REQUIRE(host.calculations == 4);
    CHECK(events<no::CancelledEvent>(host).empty());
    // expectation corrected: 0 -> 1 fill. The third bar reaches the entry's
    // stop and the last one its limit.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().handle() == entry && fills.front().resolved_price == limit);
    CHECK(fills.front().opened_units == side);
}

void replace_waiting_member(double side, bool reprice, bool keep) {
    Host host;
    auto& consumer = NativeExecutionConsumer::bound(host);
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
        options.keep_handle = keep;
        const auto result = h.replace(target, child, options);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        CHECK(h.native_working_request(*result.successor));
        // expectation corrected: a change of kind ended the peer and the other
        // waiting member -> both work on, as after a reprice, because a replace
        // names one order (docs/pages/native-engine.md).
        CHECK(events<no::CancelledEvent>(h).empty());
        CHECK(h.native_working_request(peer) && h.native_working_request(waiting));
        CHECK(queued_units(*consumer.orders_, peer) == 1);
    };
    run(host, spec("replace-waiting"), {100, 100});
    completed(host);
    REQUIRE(host.calculations == 2);
}

// "Only a fill ends the other orders of a cancel group"
// (docs/pages/native-engine.md, and 1.16.0). C is refused at the call for 200
// in cash, a size of two frozen at 100, and at its fill for two units. Each
// time A works on. It trades one unit at 90, which the account of 100 can pay.
// expectation corrected: two units were refused at the call, 200 in cash at
// the fill -> the other way round, because the call asks for the money of a
// size frozen there and of no other (docs/pages/native-engine.md).
void funds_at_call_and_fill(double side) {
    Host host;
    auto& consumer = NativeExecutionConsumer::bound(host);
    auto setup = spec("group-funds");
    setup.initial_capital = 100;
    setup.initial_margin_fraction = 1;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    no::RequestHandle a, c;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto resting = member(side, "A", 90, 1);
            // A sale reaches 90 by a stop.
            if (side < 0) resting.trigger = no::Stop{90};
            a = put(h, resting);
            auto next = member(2 * side, "C", 100, 2);
            next.trigger = no::Stop{100};
            next.intent = no::Sized{side > 0 ? no::Side::Long : no::Side::Short,
                                    no::CashValue{200}, no::SizeTime::AtAcceptance};
            expect_placement_refusal(h, next);
            CHECK(h.native_working_request(a));
            CHECK(events<no::CancelledEvent>(h).empty());
            next.intent = no::Transact{2 * side};
            c = put(h, next);
        } else if (h.calculations == 2) {
            const auto rejected = events<no::MatchRejectedEvent>(h);
            REQUIRE(rejected.size() == 1);
            CHECK(rejected.front().handle() == c);
            CHECK(rejected.front().reason == no::MatchRejectReason::InitialMargin);
            // expectation corrected: the refusal ended A -> A works on.
            const auto working = h.native_working_requests();
            REQUIRE(working.size() == 1);
            CHECK(working.front().definition->handle == a);
            CHECK(queued_units(*consumer.orders_, a) == 1);
            CHECK(consumer.request_core().group_effect_receipt_count() == 0);
        }
    };
    run(host, setup, {100, 100, 90});
    completed(host);
    CHECK(host.calculations == 3);
    CHECK(events<no::CancelledEvent>(host).empty());
    // expectation corrected: 0 -> 1 fill, because A still works at the third bar.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().handle() == a && fills.front().resolved_price == 90);
    CHECK(fills.front().opened_units == side);
}

// The hook would refuse, and so would the money. The hook is asked first: "The
// kernel asks for the money after the host" (docs/pages/native-engine.md, and
// 1.16.0). The peer works on, and at its own price the hook is asked again.
void the_hook_answers_before_the_money(double side) {
    r4_terms::TermsHost host;
    auto& consumer = NativeExecutionConsumer::bound(host);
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
            // expectation corrected: InitialMargin, the hook unasked -> the
            // hook's own refusal, because it is asked before the money.
            CHECK(rejected.front().reason == no::MatchRejectReason::HostPrecommit);
            REQUIRE(host.precommit_views.size() == 1);
            CHECK(host.precommit_views.front().target == order);
            // expectation corrected: the refusal ended the peer -> it works on
            // (docs/pages/native-engine.md, and 1.16.0).
            CHECK(h.native_working_request(peer));
            CHECK(queued_units(*consumer.orders_, peer) == 1);
            CHECK(consumer.request_core().group_effect_receipt_count() == 0);
        }
    };
    run(host, setup, {100, 100, 90});
    completed(host);
    CHECK(host.calculations == 3);
    // expectation corrected: 0 -> 2 questions, about the order at 100 and
    // about the peer at 90.
    REQUIRE(host.precommit_views.size() == 2);
    CHECK(host.precommit_views.back().target == peer);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 2);
    CHECK(rejected.back().handle() == peer);
    CHECK(rejected.back().reason == no::MatchRejectReason::HostPrecommit);
}

// A roster's close gets its size from the host, at the fill.
auto close_names(double units) {
    return [units](const NativeExecutionTermsFacts& facts) {
        no::ExecutionTerms terms{facts.default_resolved_price, std::nullopt, no::OpeningShape::Transact};
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) terms.units = units;
        return terms;
    };
}

// "Only a fill that ends its order ends the others of a cancel group"
// (docs/pages/native-engine.md, and 1.16.0). The roster holds four units and its
// close names ten. It trades the four and has units left, so the stop in its
// group still opens ten. In a reduce group the four are off it: it opens six.
void close_with_units_left(double side, no::GroupEffect effect, const no::Trigger& trigger, double price) {
    r4_terms::TermsHost host;
    host.resolver = close_names(10);
    no::CohortHandle roster{};
    no::RequestHandle close, stop;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            h.cohort_add(roster, put(h, tx(4 * side)));
        } else if (h.calculations == 2) {
            auto exit = r4_terms::host_close();
            exit.owner = no::BindCohort{roster};
            exit.trigger = trigger;
            exit.group = no::Member{1, 1, effect};
            close = put(h, exit);
            auto entry = tx(10 * side);
            entry.trigger = no::Stop{100 + side * 20};
            entry.group = no::Member{1, 2, effect};
            stop = put(h, entry);
        }
    };
    run(host, spec("group-units-left"), {100, 100, 100 + side * 10, 100 + side * 5, 100 + side * 20});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].handle() == close && fills[1].resolved_price == price);
    CHECK(fills[1].closed_units == 4 && fills[1].opened_units == 0);
    CHECK(fills[2].handle() == stop && fills[2].resolved_price == 100 + side * 20);
    CHECK(fills[2].opened_units == side * (effect == no::GroupEffect::Cancel ? 10 : 10 - 4));
}

// An order is over "when no more than that would stay of the order, by the counts
// or by the sizes as asked for" (docs/pages/native-engine.md). Three thirds make
// one, so a close of one has nothing left and ends the stop, as in 1.16.0.
void close_of_three_thirds(double side) {
    r4_terms::TermsHost host;
    host.resolver = close_names(1);
    no::CohortHandle roster{};
    no::RequestHandle stop;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            for (int i = 0; i < 3; ++i) h.cohort_add(roster, put(h, tx(side / 3)));
        } else if (h.calculations == 2) {
            auto exit = r4_terms::host_close();
            exit.owner = no::BindCohort{roster};
            exit.trigger = no::Limit{100 + side * 10};
            exit.group = no::Member{1, 1, no::GroupEffect::Cancel};
            put(h, exit);
            auto entry = tx(side);
            entry.trigger = no::Stop{100 + side * 20};
            entry.group = no::Member{1, 2, no::GroupEffect::Cancel};
            stop = put(h, entry);
        }
    };
    run(host, spec("group-three-thirds"), {100, 100, 100 + side * 10, 100 + side * 20});
    completed(host);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 3 + 1); // the openings and the close
    CHECK(host.physical_position().signed_units == 0);
    const auto ended = events<no::CancelledEvent>(host);
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].handle() == stop && ended[0].reason == no::CancelReason::Group);
}

void explicit_targets_and_dependants() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto a = put(h, member(1, "A", 90, 1));
        const auto b = put(h, member(1, "B", 89, 2));
        auto child = reduce(1);
        child.owner = no::WaitForApplied{b};
        const auto waiting = put(h, child);
        REQUIRE(h.cancel(a).status == no::CancelStatus::Cancelled);
        // expectation corrected: 3 -> 1 ended, because a cancel names one
        // order (docs/pages/native-engine.md). B ends at its own cancel, and
        // only there does its waiting close lose its owner.
        CHECK(events<no::CancelledEvent>(h).size() == 1);
        CHECK(h.native_working_request(b) && h.native_working_request(waiting));
        REQUIRE(h.cancel(b).status == no::CancelStatus::Cancelled);
        const auto ended = events<no::CancelledEvent>(h);
        REQUIRE(ended.size() == 3);
        CHECK(ended[0].handle() == a && ended[0].reason == no::CancelReason::User);
        CHECK(ended[1].handle() == b && ended[1].reason == no::CancelReason::User);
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

// The entry's loss calls 16 units at the close of the second bar. The calculation
// at that close then cancels everything that waits: the program's three orders.
void cancel_all_behind_a_call() {
    struct MarginHost final : Host {
        std::vector<no::MarginCallEvent> notices;
        void on_native_margin_call(const no::MarginCallEvent& call) override { notices.push_back(call); }
    } host;
    auto& consumer = NativeExecutionConsumer::bound(host);
    auto setup = spec("group-cancel-all");
    setup.initial_capital = 2200;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    auto& margin = setup.margin.emplace();
    margin.initial_long = margin.initial_short = 0;
    margin.maintenance_long = margin.maintenance_short = .5;
    margin.margin_call_multiple = 4;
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
            REQUIRE(host.notices.size() == 1 && h.physical_position().signed_units == 24);
            REQUIRE(queued_units(orders, a) == 1 && queued_units(orders, b) == 1);
            CHECK(h.cancel_all() == 3);
            CHECK(h.native_working_requests().empty());
            CHECK(orders.state().orders.empty() && orders.state().margin_calls == 1);
            const auto ended = events<no::CancelledEvent>(h);
            REQUIRE(ended.size() == 3);
            // expectation corrected: B and then its child as OwnerGone -> the child and then
            // B, both as User, because `cancel_all` "walks the live book once"
            // (docs/pages/native-engine.md) and the child stands before B there. 1.16.0
            // did the same.
            CHECK(ended[0].handle() == a && ended[0].reason == no::CancelReason::User);
            CHECK(ended[1].handle() == child && ended[1].reason == no::CancelReason::User);
            CHECK(ended[2].handle() == b && ended[2].reason == no::CancelReason::User);
            CHECK(consumer.request_core().group_effect_receipt_count() == 0);
        }
    };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 111, 99, 100, 1, T + 60000},
                  {100, 100, 100, 100, 1, T + 120000}};
    host.run(bars, 3);
    completed(host);
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the price at
    // which the account's look finds the shortage: ... a close".
    // expectation corrected: call 1 in the third bar -> call 0 at the second bar's close,
    // because no call waits for the calculation's cancel.
    REQUIRE(host.notices.size() == 1);
    const auto& call = host.notices.front();
    CHECK(call.id == "Margin call 0" && call.bar_time_ms == T + 60000);
    // expectation corrected: required 2000 -> 1200, because the event tells what the sale leaves
    // (native_order.hpp, MarginCallEvent): half of 24 * 100.
    CHECK(call.units == 16 && call.fill_price == 100 && call.equity == 1800 && call.required == 1200);
    CHECK(host.physical_position().signed_units == 24);
}

// A stop and a limit close everything, and the fill of one ends the other.
// Moving one of them ends neither, as in 1.16.0.
// The pair is sent for two lots already held, sent and moved before their
// entries fill, or bound to one entry of two units.
enum class Pair { Held, Early, Bound };

void move_full_close(double side, bool keep, bool stop_moves, int moves, Pair pair) {
    Host host;
    // expectation corrected: the early pair's entries wait for 102 and it is moved
    // one bar later -> they trade at the next opening and it is moved at once,
    // because a close at a price meets its lots at its first turn and "With nothing
    // held at that turn it ends with `NoEffectEvent`, whatever opens behind it"
    // (docs/pages/native-engine.md, "Native requests"). 1.16.0 did the same.
    const double entry = pair == Pair::Bound ? 100 + side * 2 : 100;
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
    const auto move = [&](Host& h, int step) {
        close.trigger = level(step);
        no::ReplaceOptions options;
        options.keep_handle = keep;
        const auto result = h.replace(moved, close, options);
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        CHECK((*result.successor == moved) == keep);
        moved = *result.successor;
        CHECK(h.native_working_request(moved) && h.native_working_request(peer));
        CHECK(events<no::CancelledEvent>(h).empty());
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto open = tx(pair == Pair::Bound ? 2 * side : side);
            if (pair == Pair::Bound) open.trigger = no::Stop{entry};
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
            if (pair == Pair::Early) move(h, moves);
        } else if (pair != Pair::Early && h.calculations > sent && h.calculations <= sent + moves) {
            move(h, h.calculations - sent);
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

// docs/pages/native-engine.md: a cancel or a replace names one order, and the
// other members of its group keep working. 1.16.0 did the same. Two units are
// held from 100. A limit waits 4 ahead and a stop 4 behind, each for one unit
// or for everything. A command names one of them. The last bar stands at the
// other one's price.
// expectation corrected: the other close ended with the command -> it trades,
// so the position no longer stays open without its stop.
enum class Change { Cancel, Comment, NoGroup, OtherGroup, Trigger, Size };

void other_close_trades(double side, bool stop_named, bool one, Change change, bool keep) {
    Host host;
    auto& consumer = NativeExecutionConsumer::bound(host);
    const double limit = 100 + side * 4, stop = 100 - side * 4;
    const double end = stop_named ? limit : stop;
    const double units = one ? 1 : 2;
    const bool cancels = change == Change::Cancel || change == Change::Comment;
    // The new order never trades: its price lies off the last bar's.
    const bool stays = change == Change::Trigger || change == Change::Size;
    const auto close = [&](const char* label, bool at_stop, std::int64_t cohort) {
        auto request = one ? reduce(1, label) : flat(label);
        request.comment = label;
        if (at_stop) request.trigger = no::Stop{stop};
        else request.trigger = no::Limit{limit};
        request.group = no::Member{1, cohort, no::GroupEffect::Cancel};
        return request;
    };
    auto next = close("named", stop_named, 1);
    no::RequestHandle named, other;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(2 * side));
        } else if (h.calculations == 2) {
            auto first = next;
            if (change == Change::Size) first.intent = no::Reduce{no::ExplicitUnits{2}};
            named = put(h, first);
            other = put(h, close("other", !stop_named, 2));
        } else if (h.calculations == 3) {
            if (change == Change::Cancel) {
                REQUIRE(h.cancel(named).status == no::CancelStatus::Cancelled);
            } else if (change == Change::Comment) {
                REQUIRE(h.cancel_where("named") == 1);
            } else {
                if (change == Change::NoGroup) next.group = no::NoGroup{};
                if (change == Change::OtherGroup)
                    next.group = no::Member{2, 1, no::GroupEffect::Cancel};
                // A stop becomes a limit two points beyond the other one, and
                // a limit becomes a stop two points beyond the other one.
                if (change == Change::Trigger && stop_named) next.trigger = no::Limit{limit + side * 2};
                if (change == Change::Trigger && !stop_named) next.trigger = no::Stop{stop - side * 2};
                no::ReplaceOptions options;
                options.keep_handle = keep;
                const auto result = h.replace(named, next, options);
                REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
                named = *result.successor;
                CHECK(h.native_working_request(named));
            }
            CHECK(h.native_working_request(other));
            const auto ended = events<no::CancelledEvent>(h);
            CHECK(ended.size() == (cancels ? 1u : 0u));
            for (const auto& event : ended)
                CHECK(event.handle() == named && event.reason == no::CancelReason::User);
            CHECK(consumer.request_core().group_effect_receipt_count() == 0);
        } else if (h.calculations == 4) {
            const auto fills = events<no::ExecutionAppliedEvent>(h);
            REQUIRE(fills.size() == 2);
            CHECK(fills.back().handle() == other && fills.back().resolved_price == end);
            CHECK(fills.back().closed_units == units && fills.back().opened_units == 0);
            // A fill still ends the others of its group, the new order too.
            if (stays) check_peer(h, named, fills.back().ordinal);
        }
    };
    auto setup = spec("group-other-close");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100, end});
    completed(host);
    REQUIRE(host.calculations == 4);
    CHECK(host.physical_position().signed_units == side * (2 - units));
    // Each unit gains 4 at the limit and loses 4 at the stop.
    near(host.balance(), 10000 + (stop_named ? 4 : -4) * units);
}

} // namespace

int main() {
    test("group dependency and explicit targets", [] { explicit_targets_and_dependants(); });
    test("cancel all behind a margin call", [] { cancel_all_behind_a_call(); });
    for (double side : {1.0, -1.0}) {
        const std::string label = side > 0 ? "long " : "short ";
        test((label + "cancel keeps the peer").c_str(),
             [&] { command_with_peer(side, Command::Cancel, false); });
        test((label + "replace roster close").c_str(), [&] { replace_roster_close(side); });
        test((label + "a refusal for the money keeps the peer").c_str(),
             [&] { funds_at_call_and_fill(side); });
        test((label + "the hook answers before the money").c_str(),
             [&] { the_hook_answers_before_the_money(side); });
        for (const auto effect : {no::GroupEffect::Cancel, no::GroupEffect::Reduce}) {
            const auto row = [&](const char* name, const no::Trigger& trigger, double price) {
                test((label + (effect == no::GroupEffect::Cancel ? "cancel group: " : "reduce group: ") + name).c_str(),
                     [&] { close_with_units_left(side, effect, trigger, price); });
            };
            // The trail starts at the third bar and stands five behind it.
            row("a limit has units left", no::Limit{100 + side * 10}, 100 + side * 10);
            row("a trail has units left", no::Trail{5, 100 + side * 10}, 100 + side * 5);
            row("a market close has units left", no::Market{}, 100);
        }
        test((label + "a close of three thirds has nothing left").c_str(),
             [&] { close_of_three_thirds(side); });
        for (bool keep : {false, true}) {
            const std::string handle = label + (keep ? "kept handle " : "new handle ");
            test((handle + "leaving the group keeps the peer").c_str(),
                 [&] { command_with_peer(side, Command::Replace, keep); });
            test((handle + "repricing keeps the peer").c_str(),
                 [&] { command_with_peer(side, Command::Reprice, keep); });
            test((handle + "replace waiting member").c_str(),
                 [&] { replace_waiting_member(side, false, keep); });
            test((handle + "reprice waiting member").c_str(),
                 [&] { replace_waiting_member(side, true, keep); });
            const auto row = [&](const char* name, bool stop_moves, int moves, Pair pair) {
                test((handle + name).c_str(),
                     [&] { move_full_close(side, keep, stop_moves, moves, pair); });
            };
            row("full stop moves", true, 1, Pair::Held);
            row("full limit moves", false, 1, Pair::Held);
            row("full stop moves twice", true, 2, Pair::Held);
            row("full stop moves before the entries fill", true, 1, Pair::Early);
            row("full stop bound to its entry moves", true, 1, Pair::Bound);
        }
        for (bool stop_named : {true, false}) {
            const auto row = [&](const char* name, bool one, Change change, bool keep) {
                test((label + (stop_named ? "stop: " : "limit: ") + (keep ? "kept handle: " : "") + name).c_str(),
                     [&] { other_close_trades(side, stop_named, one, change, keep); });
            };
            row("full close is cancelled", false, Change::Cancel, false);
            row("full close is cancelled by comment", false, Change::Comment, false);
            row("close of one is cancelled", true, Change::Cancel, false);
            row("close of one is cancelled by comment", true, Change::Comment, false);
            for (bool keep : {false, true}) {
                row("full close leaves its group", false, Change::NoGroup, keep);
                row("full close joins another group", false, Change::OtherGroup, keep);
                row("full close changes its trigger", false, Change::Trigger, keep);
                row("sized close becomes full", false, Change::Size, keep);
                row("close of one leaves its group", true, Change::NoGroup, keep);
                row("close of one joins another group", true, Change::OtherGroup, keep);
                row("close of one changes its trigger", true, Change::Trigger, keep);
            }
        }
    }
    return failures == 0 ? 0 : 1;
}
