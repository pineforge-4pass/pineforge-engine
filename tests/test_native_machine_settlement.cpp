// SPDX-License-Identifier: Apache-2.0
#include "native_terms_fixture.hpp"

#include <iostream>

using namespace r4_terms;

namespace {

void count(const char* name, std::size_t actual, std::size_t expected) {
    if (actual == expected) return;
    std::cerr << "NOT COMPARED " << name << ": actual=" << actual
              << " expected=" << expected << '\n';
    ++failures;
    throw r4_test::Stop{};
}

struct Ledger : Host {
    PyramidEntry& stale_copy(std::size_t index = 0) {
        auto& lot = pyramid_entries_.at(index);
        lot.qty = 4;
        return lot;
    }
};

void partial_balance() {
    Ledger host;
    auto setup = spec("partial balance");
    setup.quantity_grid = 1;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(3, "held"));
        if (h.calculations == 2) {
            put(h, reduce(1));
            count("opening", h.lots().size(), 1);
            host.stale_copy().price = 9;
        }
    };
    run(host, setup, {5, 7});
    completed(host);
    const auto& link = *NativeExecutionConsumer::bound(host).orders_;
    count("partial fill receipts", events<no::ExecutionAppliedEvent>(host).size(), 2);
    count("partial trade", host.closed_trade_count(), 1);
    count("machine remainder", link.state().lots.size(), 1);
    count("ledger remainder", host.lots().size(), 1);
    const auto& booked = link.state().lots.front();
    REQUIRE(link.units(booked.steps) == 2 && booked.opened_at == 5);
    const auto& lot = host.lots().front();
    CHECK(lot.qty == link.units(booked.steps));
    CHECK(lot.price == booked.opened_at && lot.entry_id == "held");
    CHECK(host.physical_position().signed_units == 2);
    CHECK(host.physical_position().average_price == 5);
}

// Hold both deliveries until the visit ends. The book now shows only the
// second balance, while the first receipt still has to publish its own.
void deliver_after_visit(Host& host) {
    auto& consumer = NativeExecutionConsumer::bound(host);
    auto& link = *consumer.orders_;
    REQUIRE(consumer.current_point());
    const auto& frame = *consumer.current_point();
    auto at = frame.decision.coordinate;
    at.source_price_time_ms = at.effective_time_ms;
    at.path_phase = NativePathPhase::Close;
    const auto point = consumer.live_close_point(host, at,
        NativePriceProvenance::AfterCalculationClose, frame.price);
    consumer.open_match_point_epoch();
    std::vector<NativeOrderLink::Delivery> pending;
    link.visit(point, false, [&](auto&, const auto* quote, const auto& take, const auto& first, auto) {
        REQUIRE(quote && take);
        const auto& fill = quote->fill;
        pending.push_back(link.delivery(take(fill.steps, fill.price, first, fill.terms.highest, {}),
                                        quote->at));
    }, {}, {});
    count("booked cuts", pending.size(), 2);
    count("lot at end of visit", link.state().lots.size(), 1);
    REQUIRE(link.units(link.state().lots.front().steps) == 1);
    NativeOrderLink::Activations due(order_machine::storage::make_pool());
    for (const auto& row : pending)
        consumer.deliver_turn(host, point, point.raw_price, false, due, &row, {});
}

void successive_cuts() {
    Ledger host;
    auto setup = spec("one round");
    setup.quantity_grid = 1;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(3));
        if (h.calculations == 2) {
            put(h, tx(-1, "first"));
            put(h, tx(-1, "second"));
            count("lot before both cuts", h.lots().size(), 1);
            host.stale_copy().price = 9;
            deliver_after_visit(h);
        }
    };
    run(host, setup, {5, 7});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    count("round fills", fills.size(), 3);
    count("same-lot cuts", host.rows().size(), 2);
    count("matching point", fills[2].cursor.point.ordinal, fills[1].cursor.point.ordinal);
    CHECK(host.rows()[0].entry_incarnation == host.rows()[1].entry_incarnation);
    std::vector<double> balances;
    for (const auto& row : host.native_events(0))
        if (row.account) balances.push_back(row.account->signed_units);
    count("balances by fill", balances.size(), 3);
    CHECK(balances[0] == 3 && balances[1] == 2 && balances[2] == 1);
    CHECK(host.rows()[1].entry_price == 5);
    CHECK(host.physical_position().signed_units == 1);
}

void across_lots() {
    Ledger host;
    auto setup = spec("booked steps");
    setup.quantity_grid = .1;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(-.1, "oldest"));
        if (h.calculations == 2) put(h, tx(-.2, "middle"));
        if (h.calculations == 3) put(h, tx(-.2, "last"));
        if (h.calculations == 4) {
            count("lots before cut", h.lots().size(), 3);
            const auto handle = put(h, reduce(.2));
            host.stale_copy(1);
            const auto preview = h.inspect_current_execution(command(handle));
            REQUIRE(preview.settlement_readiness == execution::Status::Applied);
            CHECK(preview.account.signed_units_after == -.3);
            apply(h, handle);
        }
    };
    run(host, setup, {4, 8, 6, 5});
    completed(host);
    const auto& link = *NativeExecutionConsumer::bound(host).orders_;
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    count("fills", fills.size(), 4);
    count("account observations", accounts(host), fills.size());
    count("notifications", host.notified.size(), fills.size());
    count("first cut index", fills.back().first_trade_index, 0);
    count("journal cuts", fills.back().closed_trade_count, 2);
    count("closed slices", host.closed_trade_count(), 2);
    count("machine survivors", link.state().lots.size(), 2);
    const auto open = host.native_open_lots(5);
    count("reported survivors", open.size(), 2);
    for (std::size_t i = 0; i < 2; ++i) {
        const auto trade = host.closed_trade(i);
        CHECK(trade.entry_incarnation == fills[i].opened_lot_incarnation);
        CHECK(trade.entry_price == fills[i].resolved_price);
        CHECK(trade.qty == .1 && trade.exit_price == 5);
        const auto& lot = link.state().lots[i];
        CHECK(std::to_string(open[i].entry_incarnation) == lot.id);
        CHECK(open[i].signed_units == link.units(lot.steps));
        CHECK(open[i].entry_price == lot.opened_at);
    }
    CHECK(host.physical_position().signed_units == -.3);
    // One tenth at eight and two tenths at six carry two units of value.
    CHECK(host.position_avg_price() == 2.0 / .3);
}

void mixed_lot_balance() {
    Host host;
    auto setup = spec("mixed lot balance");
    setup.quantity_grid = .1;
    // (12,500,000 + 10,000,000 + 20,000,000) × 1e-8 = .425.
    // Adding the printed sizes (.125 + .1) + .2 gives .42500000000000004.
    constexpr double expected = 42'500'000 * 1e-8;
    host.calculation = [&](Host& h) {
        h.seed(.125, 5, 900);
        apply(h, put(h, tx(.1, "first")));
        const auto next = put(h, tx(.2, "second"));
        const auto preview = h.inspect_current_execution(command(next));
        REQUIRE(preview.settlement_readiness == execution::Status::Applied);
        CHECK(preview.account.signed_units_after == expected);
        apply(h, next);
    };
    run(host, setup, {5});
    completed(host);
    count("mixed lots", host.lots().size(), 3);
    CHECK(host.live_position_size() == expected);
}

struct DirectBook : Host {
    void trade(double quantity, double expected, std::size_t lots_after) {
        const ex::Action action = order_action::Transact{quantity};
        const ex::Fill fill{5, "direct", "", 903, 0};
        const ex::PhysicalExecutionContext point{current_bar_.timestamp, bar_index_, {}};
        const auto result = inspect_native_settlement(action, fill);
        REQUIRE(result.status == ex::Status::Applied);
        count("direct inspection", result.resulting_lot_count, lots_after);
        CHECK(result.resulting_abs_units == expected);
        ex::AccountEffectProjection preview;
        std::vector<double> profits;
        REQUIRE(preview_native_settlement_commit(action, fill, point, ex::Book{}, nullptr,
                                                 preview, profits) == ex::Status::Applied);
        CHECK(preview.signed_units_after == expected);
        CHECK(preview.resulting_abs_units == expected);
        REQUIRE(settle_native_execution_at(action, fill, point).status == ex::Status::Applied);
        count("direct lots", lots().size(), lots_after);
        CHECK(live_position_size() == expected);
        CHECK(physical_position().signed_units == expected);
        const auto held = project_native_settlement_v1(order_action::Transact{0}, fill);
        REQUIRE(held.status == ex::Status::NoEffect);
        CHECK(held.signed_units_after == expected);
    }
};

void direct_mixed_balance() {
    DirectBook host;
    auto setup = spec("direct mixed lots");
    setup.quantity_grid = .1;
    host.calculation = [&](Host& h) {
        h.seed(.125, 5, 900);
        h.seed(.1, 5, 901);
        host.trade(.2, 42'500'000 * 1e-8, 3);
    };
    run(host, setup, {5});
    completed(host);
    count("direct openings", host.lots().size(), 3);
}

void direct_sale_then_fill() {
    DirectBook host;
    auto setup = spec("direct sale then fill");
    setup.quantity_grid = .1;
    host.calculation = [&](Host& h) {
        h.seed(.1, 5, 899);
        h.seed(.125, 5, 900);
        h.seed(.1, 5, 901);
        h.seed(.2, 5, 902);
        host.trade(-.1, 42'500'000 * 1e-8, 3);
        count("direct sale", h.closed_trade_count(), 1);
        CHECK(h.rows()[0].entry_incarnation == 899);
        apply(h, put(h, tx(.3, "next")));
    };
    run(host, setup, {5});
    completed(host);
    count("lots after fill", host.lots().size(), 4);
    constexpr double expected = 72'500'000 * 1e-8;
    CHECK(host.live_position_size() == expected);
    CHECK(host.physical_position().signed_units == expected);
    count("account after fill", accounts(host), 1);
    for (const auto& row : host.native_events(0))
        if (row.account) CHECK(row.account->signed_units == expected);
}

void direct_large_balance() {
    DirectBook host;
    auto setup = spec("direct large balance");
    setup.quantity_grid = .1;
    host.calculation = [&](Host& h) {
        // Selling two lots first makes the turn use the full stage. The
        // purchase spends four on them and opens 1e16 on a fresh book.
        h.seed(-2, 5, 898);
        h.seed(-2, 5, 899);
        h.seed(1e16 + 4, 5, 900);
        count("large opening", h.lots().size(), 1);
        CHECK(h.lots().front().qty == 1e16);
        const auto& link = *NativeExecutionConsumer::bound(h).orders_;
        REQUIRE(link.book_unit() == .1);
        // The two lots hold 100,000,000,000,000,000 and 50 tenths.
        host.trade(5, link.units(100'000'000'000'000'050), 2);
        count("large book", link.state().lots.size(), 2);
        CHECK(link.state().lots[0].steps == 100'000'000'000'000'000);
        CHECK(link.state().lots[1].steps == 50);
    };
    run(host, setup, {5});
    completed(host);
    count("large direct lots", host.lots().size(), 2);
}

void literal_balance() {
    Host host;
    auto setup = spec("literal lot");
    setup.quantity_grid = 1;
    constexpr double held = 3.000000003;
    // expectation corrected: 2.000000003 -> 2, because selling one of three whole units leaves two to sell.
    constexpr double remaining = 2;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            h.seed(held, 5, 900);
            put(h, reduce(1));
        } else {
            const auto& link = *NativeExecutionConsumer::bound(h).orders_;
            count("literal machine lot", link.state().lots.size(), 1);
            count("literal ledger lot", h.lots().size(), 1);
            CHECK(link.units(link.state().lots.front().steps) == remaining);
            CHECK(h.lots().front().qty == remaining);
            CHECK(h.physical_position().signed_units == remaining);
            put(h, flat());
        }
    };
    run(host, setup, {5, 6});
    completed(host);
    count("literal slices", host.closed_trade_count(), 2);
    CHECK(host.rows()[0].qty == 1 && host.rows()[1].qty == remaining);
    CHECK(host.lots().empty());
}

void deferred_cut() {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1.000000003, no::OpeningShape::Transact};
    };
    host.calculation = [](Host& h) {
        h.seed(3, 5, 900);
        const auto target = put(h, host_close());
        const auto preview = h.inspect_current_execution(command(target));
        REQUIRE(preview.settlement_readiness == execution::Status::Applied);
        CHECK(preview.account.closed_units == 1 && preview.account.signed_units_after == 2);
        const auto fill = apply(h, target);
        CHECK(fill.closed_units == 1 && fill.filled_working == 1);
    };
    run(host, spec("deferred cut"), {5});
    completed(host);
    const auto& link = *NativeExecutionConsumer::bound(host).orders_;
    count("deferred trade", host.closed_trade_count(), 1);
    count("deferred ledger lot", host.lots().size(), 1);
    count("deferred machine lot", link.state().lots.size(), 1);
    CHECK(host.rows()[0].qty == 1);
    CHECK(host.lots().front().qty == 2 && host.physical_position().signed_units == 2);
    CHECK(link.units(link.state().lots.front().steps) == 2);
}

void booked_reversal() {
    Ledger host;
    auto setup = spec("booked turn");
    setup.quantity_grid = 1;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(3));
        if (h.calculations == 2) {
            put(h, tx(-5, "turn"));
            count("lot before reversal", h.lots().size(), 1);
            host.stale_copy();
        }
    };
    run(host, setup, {5, 7});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    count("reversal fills", fills.size(), 2);
    count("reversal cuts", host.closed_trade_count(), 1);
    CHECK(fills[1].closed_units == 3 && fills[1].opened_units == -2);
    count("reversal opening", host.lots().size(), 1);
    CHECK(host.lots()[0].entry_incarnation == fills[1].opened_lot_incarnation);
    CHECK(host.lots()[0].price == 7 && host.physical_position().signed_units == -2);
}

void margin_turn(Host& host, double next_open) {
    auto setup = spec(scenario);
    setup.price_tick = 1;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    // Selling five closes two and opens three short. At 100 they need
    // 3 * 100 * .5 = 150. With no shorts held, the call sets the ceiling
    // at 180.75 / .5 / 3 = 120.50. The long's later gain cannot raise it.
    setup.initial_capital = 180.75;
    setup.initial_margin_fraction = .5;
    host.beginning = [](Host& h) { put(h, tx(2, "held")); };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        REQUIRE(h.physical_position().signed_units == 2);
        put(h, tx(-5, "turn"));
    };
    run(host, setup, {100, next_open});
    completed(host);
}

void limited_turn(TermsHost& host, double side, double named) {
    auto setup = spec(scenario);
    setup.quantity_grid = 1;
    setup.max_abs_units = 3;
    // The first limit cuts both the holding and the other limit by one.
    // Against 3 - 1 = 2, an offer of 6 - 1 = 5 opens 3. An offer of
    // 7 - 1 = 6 would open 4: the cap refuses the whole offer, never trims it.
    host.beginning = [=](Host& h) { put(h, tx(3 * side, "held")); };
    host.calculation = [=](Host& h) {
        if (h.calculations != 1) return;
        auto cut = tx(-side, "cut");
        cut.trigger = no::Limit{100 + 10 * side};
        cut.group = no::Member{7, 1, no::GroupEffect::Reduce};
        put(h, cut);
        auto turn = tx(-named * side, "turn");
        turn.trigger = no::Limit{100 + 20 * side};
        turn.group = no::Member{7, 2, no::GroupEffect::Reduce};
        put(h, turn);
    };
    run(host, setup, {100, 100 + 10 * side, 100 + 20 * side});
    completed(host);
    const auto cuts = events<no::ReservationReducedEvent>(host);
    count("limit deductions", cuts.size(), 1);
    CHECK(cuts.front().before.q == named && cuts.front().actual_deduction == 1);
    CHECK(std::get<no::RemainingProjectionUnits>(cuts.front().after).q == named - 1);
    // expectation corrected: 3 -> 2 for the turn over the cap, because the hook
    // is asked "once per execution ready to settle" (docs/pages/native-engine.md,
    // "Terms, reversal, precommit, FX curve"). Its refusal names the reduced size.
    const bool fits = named - 1 - 2 <= 3;
    count("opening, cut and turn previews", host.precommit_views.size(), fits ? 3 : 2);
    if (!fits) return;
    const auto& turn = host.precommit_views.back();
    CHECK(turn.target == cuts.front().recipient);
    CHECK(std::get<no::Transact>(turn.definition->request.intent).signed_units == -named * side);
    CHECK(std::get<no::Transact>(turn.plan).signed_units == -(named - 1) * side);
    CHECK(turn.inspected_closed_units == 2);
    CHECK(turn.inspected_opened_units == -(named - 1 - 2) * side);
}

// A refused turn spends neither half. The original lot keeps its identity
// and price in both books, and the order leaves the queue.
void refused_turn(Host& host, double side, double offered, std::size_t prior_cuts,
                  no::MatchRejectReason reason) {
    const auto rejected = events<no::MatchRejectedEvent>(host);
    count("turn refusals", rejected.size(), 1);
    const auto& refusal = rejected.front();
    CHECK(refusal.request().label == "turn" && refusal.reason == reason);
    CHECK(std::get<no::RemainingProjectionUnits>(refusal.remaining).q == offered);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    count("trades before refusal", host.closed_trade_count(), prior_cuts);
    count("fills before refusal", fills.size(), 1 + prior_cuts);
    count("retained lot", host.lots().size(), 1);
    const auto& held = host.lots().front();
    CHECK(held.entry_incarnation == fills.front().opened_lot_incarnation);
    CHECK(held.qty == 2 && held.price == 100);
    CHECK(host.physical_position().signed_units == 2 * side);
    const auto& link = *NativeExecutionConsumer::bound(host).orders_;
    count("retained machine lot", link.state().lots.size(), 1);
    const auto& lot = link.state().lots.front();
    CHECK(lot.id == std::to_string(held.entry_incarnation));
    CHECK(link.units(lot.steps) == 2 * side && lot.opened_at == 100);
    CHECK(link.state().orders.empty());
    CHECK(host.native_working_requests().empty());
}

// The offer trades once: two units leave the old lot and three open
// on the opposite side. The request still names its original quantity.
void filled_turn(Host& host, double side, double named, std::size_t prior_cuts) {
    count("turn refusals", events<no::MatchRejectedEvent>(host).size(), 0);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    count("fills including turn", fills.size(), 2 + prior_cuts);
    const auto& turn = fills.back();
    CHECK(turn.request().label == "turn" && turn.resolved_price == 100 + 20 * side);
    CHECK(std::get<no::Transact>(turn.request().intent).signed_units == -named * side);
    CHECK(std::get<no::RemainingProjectionUnits>(turn.remaining_before).q == 5);
    CHECK(turn.filled_working == 5 && turn.terminal);
    CHECK(turn.closed_units == 2 && turn.opened_units == -3 * side);
    count("trades including turn", host.closed_trade_count(), 1 + prior_cuts);
    const auto& trade = host.rows()[prior_cuts];
    CHECK(trade.qty == 2 && trade.exit_price == turn.resolved_price);
    count("new lot", host.lots().size(), 1);
    CHECK(host.lots().front().entry_incarnation == turn.opened_lot_incarnation);
    CHECK(host.lots().front().qty == 3 && host.lots().front().price == turn.resolved_price);
    CHECK(host.physical_position().signed_units == -3 * side);
    CHECK(host.native_working_requests().empty());
}

void both_books_keep_the_host_price() {
    auto setup = spec("between ticks");
    setup.initial_capital = 1000;
    setup.price_tick = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    for (double units : {1.0, -1.0}) {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts&) {
            return no::ExecutionTerms{100.25, std::nullopt, no::OpeningShape::Transact};
        };
        host.calculation = [units](Host& h) {
            if (h.calculations == 1) put(h, tx(units));
        };
        host.notification = [units](Host& h, const no::ExecutionAppliedEvent& event) {
            const auto& orders = *NativeExecutionConsumer::bound(h).orders_;
            CHECK(event.resolved_price == 100.25);
            CHECK(h.physical_position().average_price == event.resolved_price);
            REQUIRE(orders.balances().lots.size() == 1);
            CHECK(orders.balances().lots.front().price == event.resolved_price);
            // Mark on the tick, but keep the fill: 1000 + (100 - 100.25) * signed units.
            CHECK(h.native_marked_equity(100) == 1000 - 0.25 * units);
            CHECK(orders.equity(100) == h.native_marked_equity(100));
        };
        run(host, setup, {100, 100});
        completed(host);
        CHECK(host.notified.size() == 1);
        CHECK(host.resolver_calls == 1);
    }
}

void reduce_past_two_lots(double sign, bool current) {
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        no::ExecutionTerms terms;
        terms.resolved_price = facts.default_resolved_price;
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = 1;
        return terms;
    };
    host.calculation = [&](Host& h) {
        apply(h, put(h, tx(sign * .3, "first")));
        apply(h, put(h, tx(sign * .6, "second")));
        REQUIRE(h.lots().size() == 2);
        const auto target = put(h, current ? reduce(1) : host_close());
        if (current) {
            const auto preview = h.inspect_current_execution(command(target));
            CHECK(preview.settlement_readiness == execution::Status::Applied);
            CHECK(preview.account.resulting_lot_count == 0);
            CHECK(preview.account.signed_units_after == 0);
            apply(h, target);
        }
    };
    host.notification = [](Host& h, const no::ExecutionAppliedEvent& event) {
        if (!event.closed_trade_count) return;
        const auto& orders = *NativeExecutionConsumer::bound(h).orders_;
        CHECK(orders.state().lots.empty());
        CHECK(orders.balances().lots.empty());
    };
    run(host, spec("reduce past two lots"), {100});
    completed(host);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    REQUIRE(host.precommit_views.size() == 3);
    const auto& view = host.precommit_views.back();
    CHECK(view.current == current);
    REQUIRE(std::holds_alternative<order_action::Reduce>(view.plan));
    CHECK(std::get<order_action::Reduce>(view.plan).units == 1);
    CHECK(view.account.resulting_lot_count == 0 && view.closed_row_pnl.size() == 2);
    CHECK(fills.back().closed_trade_count == 2 && fills.back().opened_units == 0);
    REQUIRE(host.rows().size() == 2);
    CHECK(host.rows()[0].qty == .3 && host.rows()[1].qty == .6);
    CHECK(host.lots().empty());
    CHECK(host.physical_position().signed_units == 0);
    CHECK(host.native_working_requests().empty());
}

void deferred_stop_keeps_call_money() {
    TermsHost host;
    auto setup = spec("deferred stop call money");
    setup.initial_capital = 160;
    setup.initial_margin_fraction = .5;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    host.beginning = [](Host& h) { put(h, tx(1, "held")); };
    no::RequestHandle stop;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        REQUIRE(h.physical_position().signed_units == 1);
        no::Request order{no::Sized{no::Side::Long, no::CashValue{230},
                                    no::SizeTime::AtMatch}, "deferred", ""};
        order.trigger = no::Stop{200};
        stop = put(h, order);
    };
    // rules :212,213,216. At 100 the held unit costs 50, leaving 110
    // for one unit at 50% margin. The gain at 230 cannot raise the 220 ceiling.
    run(host, setup, {100, 230});
    completed(host);
    const auto terms = events<no::TermsResolvedEvent>(host);
    REQUIRE(terms.size() == 1);
    CHECK(terms.front().input.terms.units == 1);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 1);
    CHECK(rejected.front().handle() == stop);
    CHECK(rejected.front().reason == no::MatchRejectReason::InitialMargin);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 1);
    // The fill hook hears of the held unit, never of the stop that can't fill.
    CHECK(host.precommit_views.size() == 1);
    CHECK(host.physical_position().signed_units == 1);
    CHECK(host.native_working_requests().empty());
}

// The smaller bars end at 104, and the chart's own close is 110. A sale
// limited to 105 is reached by that jump and would be booked at 110.
void chart_close_above_call_money() {
    TermsHost host;
    auto setup = spec("chart close above call money");
    setup.input_tf = setup.script_tf = "2";
    setup.quantity_grid = 1;
    // 53.5 / .5 = 107: the price up to which the money pays for one unit.
    setup.initial_capital = 53.5;
    setup.initial_margin_fraction = .5;
    IntrabarPath::lower_tf path;
    path.tf = "1";
    path.bars = {{100, 100, 100, 100, 1, T}, {100, 100, 100, 100, 1, T + 60000},
                 {100, 100, 100, 100, 1, T + 120000}, {100, 104, 100, 104, 1, T + 180000}};
    setup.intrabar.value = path;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto sale = tx(-1, "sale");
        sale.trigger = no::Limit{105};
        put(h, sale);
    };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const std::vector<Bar> bars{{100, 100, 100, 100, 2, T}, {100, 110, 100, 110, 2, T + 120000}};
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 1);
    CHECK(rejected.front().reason == no::MatchRejectReason::InitialMargin);
    CHECK(rejected.front().cursor.point.provenance == NativePriceProvenance::ModeledOHLCClose);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
    // A fill that can't happen is no question for the hook.
    CHECK(host.precommit_views.empty());
}

void preview_independent_limits() {
    TermsHost host;
    no::RequestHandle first, close;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& event) {
        if (event.handle() != close) return;
        const auto& balance = NativeExecutionConsumer::bound(h).orders_->balances();
        // expectation corrected: one lot at 100 -> one at 110, gain 8 -> 18,
        // because a close of one unit takes it from the oldest lot.
        REQUIRE(balance.lots.size() == 1);
        CHECK(balance.lots.front().price == 110);
        CHECK(balance.gain == 18);
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) first = put(h, tx(1, "first"));
        if (h.calculations == 2) put(h, tx(1, "second"));
        if (h.calculations != 3) return;
        REQUIRE(h.lots().size() == 2);
        auto reserved = reduce(1, "reserved");
        reserved.owner = no::BindOpening{first, h.cycle()};
        reserved.trigger = no::Limit{150};
        put(h, reserved);
        auto available = reduce(1, "available");
        available.trigger = no::Limit{120};
        close = put(h, available);
    };
    auto setup = spec("reserved lot preview", 1);
    setup.quantity_grid = 1;
    run(host, setup, {100, 110, 110, 120});
    completed(host);
    REQUIRE(host.precommit_views.size() == 3);
    const auto& view = host.precommit_views.back();
    REQUIRE(view.target == close);
    // expectation corrected: entry 110 -> 100, because the resting limit at
    // 150 holds nothing back from the sale at 120.
    REQUIRE(host.rows().size() == 1);
    REQUIRE(view.closed_row_pnl.size() == 1);
    CHECK(host.rows()[0].entry_price == 100);
    // expectation corrected: 8 -> 18, because the older lot cost 10 less.
    CHECK(view.closed_row_pnl[0] == 18);
    for (std::size_t i = 0; i < host.rows().size(); ++i)
        CHECK(view.closed_row_pnl[i] == host.rows()[i].pnl);
    // expectation corrected: 10008 -> 10018, because the older lot traded.
    CHECK(view.account.realized_balance == 10018);
    CHECK(view.account.remaining_entry_cost == 1);
    CHECK(view.account.marked_equity == 10027);
}

void flatten_from_first_notification() {
    Host host;
    host.calculation = [](Host& h) {
        put(h, tx(1, "first"));
        put(h, tx(2, "second"));
    };
    host.notification = [](Host& h, const no::ExecutionAppliedEvent& event) {
        if (event.request().label != "first") return;
        // renewed: rules 2 and 3, both buys traded before the first reply.
        CHECK(h.physical_position().signed_units == 3);
        // renewed: rules 2 and 3, the reply closes the whole book.
        CHECK(apply(h, put(h, flat())).closed_units == 3);
    };
    run(host, spec("reply after both fills"), {100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].opened_units == 1);
    // renewed: rules 2 and 3, the second buy keeps its turn.
    CHECK(fills[1].opened_units == 2);
    // renewed: rules 2 and 3, the flatten trades last.
    CHECK(fills[2].closed_units == 3);
    // renewed: rules 2 and 3, each opening has its own closed row.
    CHECK(host.rows().size() == 2);
    // renewed: rules 2 and 3, neither lot survives the flatten.
    CHECK(host.lots().empty());
    REQUIRE(host.notified.size() == fills.size());
    for (std::size_t i = 0; i < fills.size(); ++i) CHECK(host.notified[i] == fills[i].ordinal);
}

void trade_through_seed() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            // The two remaining units retain four of the original six in fees.
            h.seed(3, 90, 900, 6);
            h.seed(-1, 90, 901);
            put(h, tx(-3, "turn"));
        } else {
            put(h, flat());
        }
    };
    auto setup = spec("seeded turn");
    setup.quantity_grid = 1;
    run(host, setup, {100, 95});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].closed_units == 2 && fills[0].opened_units == -1);
    CHECK(fills[1].closed_units == 1 && fills[1].opened_units == 0);
    REQUIRE(host.rows().size() == 3);
    CHECK(host.rows()[0].pnl == -2);
    CHECK(host.rows()[1].pnl == 16);
    CHECK(host.rows()[2].pnl == 5);
    CHECK(host.lots().empty());
    CHECK(accounts(host) == 2);
}

void spent_close_cannot_take_new_lot() {
    Host host;
    no::RequestHandle spent;
    host.calculation = [&](Host& h) {
        h.seed(1, 90, 901);
        put(h, flat("first cut"));
        spent = put(h, flat("nothing left"));
        put(h, tx(1, "later buy"));
    };
    run(host, spec("a spent close"), {100});
    completed(host);
    // expectation corrected: later buy first -> first cut first, because equal market ranks keep queue order.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "first cut");
    CHECK(fills[1].request().label == "later buy");
    const auto empty = events<no::NoEffectEvent>(host);
    REQUIRE(empty.size() == 1);
    CHECK(empty[0].definition->handle == spent);
    REQUIRE(host.lots().size() == 1);
    CHECK(host.lots().front().entry_id == "later buy");
    CHECK(host.rows().size() == 1);
}

} // namespace

int main() {
    test("a partial cut publishes the booked size and price", partial_balance);
    test("each cut in a round publishes its own balance", successive_cuts);
    test("a cut spends one short lot and part of the next", across_lots);
    test("a planted lot and two fills share one unit count", mixed_lot_balance);
    test("direct openings count mixed lots together", direct_mixed_balance);
    test("a fill continues the count after a direct sale", direct_sale_then_fill);
    test("a small opening shares the large lot's book unit", direct_large_balance);
    test("a starting lot exceeds the declared step count", [] {
        DirectBook host{}; // The direct fill reads the timestamp before the first bar.
        auto setup = spec("large starting lot");
        setup.quantity_grid = 1e-7;
        // 1e12 takes 1e20 book units or 1e19 declared steps, both above
        // 2^63 - 1. At 1e-6, 1e18 steps hold the whole lot exactly.
        host.beginning = [&](Host&) { host.trade(1e12, 1e12, 1); };
        run(host, setup, {5});
        completed(host);
        count("starting lots", host.lots().size(), 1);
        CHECK(host.lots().front().qty == 1e12);
        CHECK(host.physical_position().signed_units == 1e12);
        const auto& link = *NativeExecutionConsumer::bound(host).orders_;
        count("starting book", link.state().lots.size(), 1);
        count("starting account", link.balances().lots.size(), 1);
        CHECK(link.units(link.state().lots.front().steps) == 1e12);
        CHECK(link.units(link.balances().lots.front().steps) == 1e12);
    });
    test("declaring the book unit keeps the same cash size", [] {
        for (bool declared : {false, true}) {
            Host host;
            auto setup = spec("cash at a step boundary");
            if (declared) setup.quantity_grid = 1e-8;
            host.calculation = [](Host& h) {
                // Rule 18: r(.30) / .10 in double is 2.9999999999999996.
                // Cut to eight decimal places: 299,999,999 whole units.
                constexpr double expected = 299'999'999 * 1e-8;
                const no::Sized size{no::Side::Long, no::CashValue{.30}};
                CHECK(h.native_sized_units(size, .10, 10000, 1) == expected);
                CHECK(apply(h, put(h, {size, "cash", ""})).opened_units == expected);
            };
            run(host, setup, {.10});
            completed(host);
        }
    });
    test("a partial sale leaves the booked count for the last sale", literal_balance);
    test("a deferred sale spends the booked count in preview and at settlement", deferred_cut);
    test("a reversal keeps only the new opening", booked_reversal);
    test("a sale above the call ceiling leaves the long whole", [] {
        Host host;
        margin_turn(host, 121); // 3 * 121 * .5 = 181.50 > 180.75.
        refused_turn(host, 1, 5, 0, no::MatchRejectReason::InitialMargin);
    });
    test("a sale one tick lower books both halves", [] {
        Host host;
        margin_turn(host, 120); // 3 * 120 * .5 = 180 <= 180.75.
        filled_turn(host, 1, 5, 0);
    });
    test("a reduced sale turns long to short at the cap", [] {
        TermsHost host;
        limited_turn(host, 1, 6);
        filled_turn(host, 1, 6, 1);
    });
    test("a reduced buy turns short to long at the cap", [] {
        TermsHost host;
        limited_turn(host, -1, 6);
        filled_turn(host, -1, 6, 1);
    });
    test("a reduced sale still over the cap leaves the long", [] {
        TermsHost host;
        limited_turn(host, 1, 7);
        refused_turn(host, 1, 6, 1, no::MatchRejectReason::MaxAbsUnits);
    });
    test("a reduced buy still over the cap leaves the short", [] {
        TermsHost host;
        limited_turn(host, -1, 7);
        refused_turn(host, -1, 6, 1, no::MatchRejectReason::MaxAbsUnits);
    });
    test("both books keep the host price", both_books_keep_the_host_price);
    test("current reduction covers both long lots", [] { reduce_past_two_lots(1, true); });
    test("current reduction covers both short lots", [] { reduce_past_two_lots(-1, true); });
    test("at-match reduction covers both long lots", [] { reduce_past_two_lots(1, false); });
    test("at-match reduction covers both short lots", [] { reduce_past_two_lots(-1, false); });
    test("an at-match stop cannot spend a later gain", deferred_stop_keeps_call_money);
    test("a sale at the chart's own close stays within the call money", chart_close_above_call_money);
    test("precommit reports the oldest lot despite a resting limit", preview_independent_limits);
    test("the first reply closes only the first fill", flatten_from_first_notification);
    test("the machine spends a seed without filling it again", trade_through_seed);
    test("an empty second close cannot spend the next buy", spent_close_cannot_take_new_lot);
    return failures == 0 ? 0 : 1;
}
