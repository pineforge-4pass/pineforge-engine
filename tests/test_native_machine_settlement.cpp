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

// Two sales cut one lot in the same round. Each receipt publishes the balance
// of its own fill, and each row keeps what the account has booked for that fill.
void successive_cuts() {
    Ledger host;
    auto setup = spec("one round");
    setup.quantity_grid = 1;
    std::vector<double> gains;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        gains.push_back(NativeExecutionConsumer::bound(h).orders_->balances().gain);
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(3));
        if (h.calculations == 2) {
            put(h, tx(-1, "first"));
            put(h, tx(-1, "second"));
            count("lot before both cuts", h.lots().size(), 1);
            host.stale_copy(); // the size alone: a row names the price at which its lot was opened
        }
    };
    run(host, setup, {5, 7});
    completed(host);
    const auto& link = *NativeExecutionConsumer::bound(host).orders_;
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    count("round fills", fills.size(), 3);
    count("same-lot cuts", host.rows().size(), 2);
    count("lot at end of round", link.state().lots.size(), 1);
    REQUIRE(link.units(link.state().lots.front().steps) == 1);
    count("matching point", fills[2].cursor.point.ordinal, fills[1].cursor.point.ordinal);
    CHECK(host.rows()[0].entry_incarnation == host.rows()[1].entry_incarnation);
    for (std::size_t i = 0; i < 2; ++i) {
        // One unit from 5 to 7 wins 2.
        const auto& row = host.rows()[i];
        CHECK(row.qty == 1 && row.entry_price == 5 && row.exit_price == 7);
        CHECK(row.pnl == 2 && row.commission == 0);
    }
    std::vector<double> balances;
    for (const auto& row : host.native_events(0))
        if (row.account) balances.push_back(row.account->signed_units);
    count("balances by fill", balances.size(), 3);
    CHECK(balances[0] == 3 && balances[1] == 2 && balances[2] == 1);
    // One unit from 5 to 7 wins 2 for the account, and each fill is told behind its own.
    CHECK(gains == std::vector<double>({0, 2, 4}));
    CHECK(host.rows()[1].entry_price == 5);
    CHECK(host.physical_position().signed_units == 1);
}

struct Counted {
    order_action::TradeWork work;
    Counted() { order_action::TradeWork::active = &work; }
    ~Counted() { order_action::TradeWork::active = nullptr; }
};

// The engine follows the best and the worst result of a program's lots in its own
// book. The account beside it need not work them out for a cut.
void cuts_without_extremes() {
    Ledger host;
    auto setup = spec("cuts without extremes");
    setup.quantity_grid = 1;
    host.calculation = [&](Host& h) { put(h, tx(h.calculations == 1 ? 3 : -1)); };
    std::uint64_t extremes = 0;
    {
        Counted counted;
        run(host, setup, {5, 7, 4, 6});
        extremes = counted.work.extremes;
    }
    completed(host);
    count("cuts of one lot", host.rows().size(), 3);
    count("cuts whose best and worst the account worked out", extremes, 0);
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
    // docs/pages/native-engine.md: "A close that ends inside a lot goes up to the next whole unit."
    // expectation corrected: 1 -> 1.00000001 closed and 2 -> 1.99999999 left, because the host asks for 1.000000003.
    // expectation corrected: the counts times 1e-8 -> their decimals, because a size "reads as
    // the `double` next to its decimal" (the same page, "How the account reckons").
    constexpr double closed = 1.00000001, left = 1.99999999;
    TermsHost host;
    host.resolver = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1.000000003, no::OpeningShape::Transact};
    };
    host.calculation = [](Host& h) {
        h.seed(3, 5, 900);
        const auto target = put(h, host_close());
        const auto preview = h.inspect_current_execution(command(target));
        REQUIRE(preview.settlement_readiness == execution::Status::Applied);
        CHECK(preview.account.closed_units == closed && preview.account.signed_units_after == left);
        const auto fill = apply(h, target);
        CHECK(fill.closed_units == closed && fill.filled_working == closed);
    };
    run(host, spec("deferred cut"), {5});
    completed(host);
    const auto& link = *NativeExecutionConsumer::bound(host).orders_;
    count("deferred trade", host.closed_trade_count(), 1);
    count("deferred ledger lot", host.lots().size(), 1);
    count("deferred machine lot", link.state().lots.size(), 1);
    CHECK(host.rows()[0].qty == closed);
    CHECK(host.lots().front().qty == left && host.physical_position().signed_units == left);
    CHECK(link.units(link.state().lots.front().steps) == left);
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
    // Selling five closes two and opens three short. They are asked for at
    // the fill, with the long's gain up to there.
    // expectation corrected: capital 180.75 -> 140.25, and the refused open
    // 121 -> 119, because no price from the call holds any more
    // (docs/pages/native-engine.md, "Opening admission", and 1.16.0).
    setup.initial_capital = 140.25;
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
    // Even a refused offer must be measured at the reduced size.
    // expectation corrected: 2 -> 3 for the turn over the cap, because "The run's
    // own limits come after the host" (docs/pages/native-engine.md, "Terms,
    // reversal, precommit, FX curve").
    count("opening, cut and turn previews", host.precommit_views.size(), 3);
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

void deferred_stop_spends_the_later_gain() {
    TermsHost host;
    auto setup = spec("deferred stop money");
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
    // expectation corrected: refused -> filled, because the fill is asked with
    // the gain up to there (docs/pages/native-engine.md, "Opening admission",
    // and 1.16.0): 2 * 230 * .5 = 230 fits 160 + 130.
    run(host, setup, {100, 230});
    completed(host);
    const auto terms = events<no::TermsResolvedEvent>(host);
    REQUIRE(terms.size() == 1);
    CHECK(terms.front().input.terms.units == 1);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().handle() == stop);
    CHECK(fills.back().opened_units == 1 && fills.back().resolved_price == 230);
    // expectation corrected: 1 -> 2, because the hook hears of every fill.
    CHECK(host.precommit_views.size() == 2);
    CHECK(host.physical_position().signed_units == 2);
    CHECK(host.native_working_requests().empty());
}

// The smaller bars end at 104, and the chart's own close is 110. A sale at
// market trades there "in the round after the closing calculation in a run
// that trades there" and would be booked at 110.
void chart_close_above_the_money() {
    TermsHost host;
    auto setup = spec("chart close above the money");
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
        // expectation corrected: a limit of 105 -> an order at market, sent one bar later,
        // because "Behind a bar's closing calculation only market orders trade"
        // (docs/pages/native-engine.md, "Native requests"). Version 1.16.0 did the same.
        if (h.calculations == 2) put(h, tx(-1, "sale"));
    };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const std::vector<Bar> bars{{100, 100, 100, 100, 2, T}, {100, 110, 100, 110, 2, T + 120000}};
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 1);
    CHECK(rejected.front().reason == no::MatchRejectReason::InitialMargin);
    // expectation corrected: ModeledOHLCClose -> AfterCalculationClose, because the
    // chart's own close "is then no price for a program's orders" (native-engine.md,
    // "Sub-bars") before the calculation.
    CHECK(rejected.front().cursor.point.provenance == NativePriceProvenance::AfterCalculationClose);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
    // expectation corrected: 0 -> 1, because the hook is asked before the money
    // (docs/pages/native-engine.md, "Opening admission", and 1.16.0). It could
    // have covered the shortfall.
    CHECK(host.precommit_views.size() == 1);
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
        // "The program hears of each fill in on_native_applied before the next
        // order is taken" (docs/pages/native-engine.md).
        // expectation corrected: 3 -> 1 held and closed here, because the second
        // buy has not had its turn yet, as in version 1.16.0.
        CHECK(h.physical_position().signed_units == 1);
        CHECK(apply(h, put(h, flat())).closed_units == 1);
    };
    run(host, spec("reply after the first fill"), {100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].opened_units == 1);
    // expectation corrected: second, flatten -> flatten, second, because the
    // reply trades at once and the second buy comes after it.
    CHECK(fills[1].closed_units == 1);
    CHECK(fills[2].opened_units == 2);
    // expectation corrected: 2 closed rows, no lot -> 1 row and the second lot,
    // because only the first one was held when the reply closed everything.
    CHECK(host.rows().size() == 1);
    REQUIRE(host.lots().size() == 1);
    CHECK(host.lots().front().entry_id == "second");
    CHECK(host.physical_position().signed_units == 2);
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
    test("a program's cuts have no best and worst in the account", cuts_without_extremes);
    test("a cut spends one short lot and part of the next", across_lots);
    test("a planted lot and two fills share one unit count", mixed_lot_balance);
    test("declaring the book unit keeps the same cash size", [] {
        for (bool declared : {false, true}) {
            Host host;
            auto setup = spec("cash at a step boundary");
            if (declared) setup.quantity_grid = 1e-8;
            host.calculation = [](Host& h) {
                // .30 / .10 in double is 2.9999999999999996.
                // expectation corrected: 2.99999999 -> 3, because a quotient that misses a whole count by
                // its last bits alone is that count (docs/pages/native-engine.md, "Sizing without a host
                // override").
                constexpr double expected = 3;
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
    test("a turn beyond the money leaves the long whole", [] {
        Host host;
        margin_turn(host, 119); // 3 * 119 * .5 = 178.50 > 140.25 + 2 * 19 = 178.25.
        refused_turn(host, 1, 5, 0, no::MatchRejectReason::InitialMargin);
    });
    test("a turn one tick higher books both halves", [] {
        Host host;
        margin_turn(host, 120); // 3 * 120 * .5 = 180 <= 140.25 + 2 * 20 = 180.25.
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
    test("an at-match stop spends a later gain", deferred_stop_spends_the_later_gain);
    test("a sale at the chart's own close stays within the money", chart_close_above_the_money);
    test("precommit reports the oldest lot despite a resting limit", preview_independent_limits);
    test("the first reply closes only the first fill", flatten_from_first_notification);
    test("the machine spends a seed without filling it again", trade_through_seed);
    test("an empty second close cannot spend the next buy", spent_close_cannot_take_new_lot);
    return failures == 0 ? 0 : 1;
}
