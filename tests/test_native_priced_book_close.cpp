// SPDX-License-Identifier: Apache-2.0
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

template<no::CloseOrder Order>
struct BookHost final : Host {
    void prepare_native_begin(const NativeBeginArgs&) override {
        as_native_consumer(execution_consumer()).request_core().stage_close_order(Order);
    }
};

template<no::CloseOrder Order>
void priced_book_close() {
    BookHost<Order> host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(2, "older"));
            put(h, tx(3, "younger"));
        } else if (h.calculations == 2) {
            auto sale = reduce(1, "sale");
            sale.trigger = no::Limit{105};
            put(h, sale);
        }
    };
    auto setup = spec("priced-book-close", 1);
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 105, 105});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (fills.size() != 3 || host.lots().size() != 2) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 3 executions, 2 remaining lots; got %zu, %zu (%s)\n",
                     scenario, fills.size(), host.lots().size(), host.last_error().c_str());
        ++failures;
        return;
    }
    constexpr std::size_t cuts = Order == no::CloseOrder::OldestFirst ? 1 : 2;
    CHECK(fills.back().request().label == "sale" && fills.back().terminal);
    CHECK(fills.back().closed_units == cuts && fills.back().opened_units == 0);
    CHECK(fills.back().closed_trade_count == cuts && fills.back().current_ticket == cuts);
    CHECK(host.physical_position().signed_units == 5 - cuts);
    CHECK(host.lots()[0].qty == 1 && host.lots()[1].qty == 4 - cuts);
    REQUIRE(host.rows().size() == cuts);
    for (std::size_t i = 0; i < cuts; ++i) {
        CHECK(host.rows()[i].entry_incarnation == fills[i].handle().incarnation);
        CHECK(host.rows()[i].qty == 1 && host.rows()[i].exit_price == 105);
    }
}

void market_sale_sleeps_only_its_lot() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(1, "first"));
            put(h, tx(1, "second"));
        } else if (h.calculations == 2) {
            auto sale = flat("limit");
            sale.trigger = no::Limit{105};
            put(h, sale);
            put(h, tx(-1, "market"));
            // Rules 6 and 7: projecting -1 spends the oldest unit. Its
            // claim sleeps until the market fill removes that whole lot.
            const auto* book = NativeExecutionConsumer::settlement_book(h);
            REQUIRE(book && book->state().lots.size() == 2);
            const auto& first = book->state().lots.front().exits;
            CHECK(first.size() == 1 && first.front().asleep);
        }
    };
    auto setup = spec("market-sale-one-lot");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 105});
    completed(host);
    // The two buys open one unit each at 100. At the next open the market
    // sells the first, then the second lot's own limit sells its unit at
    // 105 on that very print (rules 10 and 13): 2 buys + 2 sales = 4.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 4);
    CHECK(fills[2].request().label == "market" && fills[2].closed_units == 1);
    CHECK(fills[3].request().label == "limit" && fills[3].closed_units == 1);
    CHECK(fills[3].cursor.point.ordinal == fills[2].cursor.point.ordinal);
    CHECK(fills[3].cursor.point.path_phase == NativePathPhase::Open && fills[3].resolved_price == 105);
    REQUIRE(host.rows().size() == 2);
    CHECK(host.rows()[0].entry_incarnation == fills[0].handle().incarnation);
    CHECK(host.rows()[1].entry_incarnation == fills[1].handle().incarnation);
    CHECK(host.lots().empty()); // 1 + 1 - 1 - 1 = 0.
}

void priced_close_before_waiting_market(double side, bool cancel) {
    Host host;
    // Mirror the long path about 100: 103, 105, 106 become 97, 95, 94.
    const double cut = 100 + side * 3, limit = 100 + side * 5, next = 100 + side * 6;
    no::RequestHandle a, b, first, close, market;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            a = put(h, tx(side * 3, "A"));
            b = put(h, tx(side, "B"));
        } else if (h.calculations == 2) {
            auto book = flat("close");
            book.trigger = no::Limit{limit};
            close = put(h, book);
            auto one = tx(-side, "first");
            one.trigger = no::Limit{cut};
            first = put(h, one);
        }
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != first) return;
        market = put(h, tx(-side, "market"));
        if (cancel) REQUIRE(h.cancel(market).status == no::CancelStatus::Cancelled);
    };
    auto setup = spec("priced-before-market");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {
        {100, 100, 100, 100, 1, T},
        {100, 100, 100, 100, 1, T + 60000},
        {100, std::max(100., next), std::min(100., next), next, 1, T + 120000},
        {next, next, next, next, 1, T + 180000},
    };
    host.run(bars, 4);
    completed(host);

    // Two openings at 100. The nearer limit takes 1 from A, leaving
    // A = 3 - 1 = 2 and B = 1. Reserve 1 of A until the next open,
    // or 0 after cancellation. The farther limit gets (2 - reserve) + 1.
    const int reserve = cancel ? 0 : 1;
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 4u + reserve); // two opens, two limits, any waiting market
    const auto fill = [&](std::size_t i, no::RequestHandle id, double price, double opened,
                          double closed, std::size_t rows) {
        CHECK(fills[i].handle() == id && fills[i].resolved_price == price);
        CHECK(fills[i].opened_units == opened && fills[i].closed_units == closed);
        CHECK(fills[i].closed_trade_count == rows);
    };
    fill(0, a, 100, side * 3, 0, 0);
    fill(1, b, 100, side, 0, 0);
    fill(2, first, cut, 0, 1, 1);
    fill(3, close, limit, 0, 3 - reserve, 2);
    if (!cancel) fill(4, market, next, 0, 1, 1);

    // One report row per lot cut. With no fees and point value 1,
    // each unit gains 3, 5 or 6 on the corresponding exit on either side.
    REQUIRE(host.rows().size() == 3u + reserve);
    const auto row = [&](std::size_t i, no::RequestHandle lot, const char* exit, double qty, double price) {
        const auto trade = host.rows()[i];
        CHECK(trade.entry_incarnation == lot.incarnation && trade.exit_id == exit);
        CHECK(trade.qty == qty && trade.entry_price == 100 && trade.exit_price == price);
        CHECK(trade.pnl == side * (price - 100) * qty);
    };
    row(0, a, "first", 1, cut);
    row(1, a, "close", 2 - reserve, limit);
    row(2, b, "close", 1, limit);
    if (!cancel) row(3, a, "market", 1, next);
    // 4 - 1 - (3 - reserve) - reserve = 0.
    CHECK(host.lots().empty() && host.physical_position().signed_units == 0);
}

void fully_claimed_turn(double side, bool cancel, bool stops = false) {
    struct Book : Host {
        no::RequestHandle waiting;
        void on_native_print_end(const NativeDecisionContext&) override {
            if (!waiting.incarnation) return;
            REQUIRE(this->cancel(waiting).status == no::CancelStatus::Cancelled);
            waiting = {};
        }
    } host;
    // Long limits sell at 105, short limits buy at 95. Two sell stops at
    // 95 also exercise a pair collected together before the first fill.
    const double price = 100 + (stops ? -5 : side * 5);
    no::RequestHandle lot, first, close, market;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) lot = put(h, tx(2 * side, "lot"));
        if (h.calculations != 2) return;
        auto one = tx(-side, "first");
        auto all = flat("close");
        one.trigger = all.trigger = stops ? no::Trigger{no::Stop{price}} : no::Trigger{no::Limit{price}};
        first = put(h, one);
        close = put(h, all);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& e) {
        if (e.handle() != first) return;
        market = put(h, tx(-side, "market"));
        if (cancel) host.waiting = market;
    };
    auto setup = spec("fully-claimed-turn");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, price, price});
    completed(host);
    // 2 - 1 = 1. All of it waits for market: close has no turn yet.
    // At the next equal price exactly one of the two takes the last unit.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].handle() == lot && fills[0].opened_units == 2 * side && fills[0].resolved_price == 100);
    CHECK(fills[1].handle() == first && fills[1].closed_units == 1 && fills[1].resolved_price == price);
    CHECK(fills[2].handle() == (cancel ? close : market) && fills[2].closed_units == 1);
    CHECK(fills[2].resolved_price == price && fills[2].ordinal > fills[1].ordinal);
    REQUIRE(host.rows().size() == 2);
    for (std::size_t i = 0; i < 2; ++i) {
        const auto row = host.rows()[i];
        CHECK(row.entry_incarnation == lot.incarnation && row.qty == 1);
        CHECK(row.exit_id == fills[i + 1].request().label && row.exit_price == price);
    }
    CHECK(host.lots().empty() && host.native_working_requests().empty());
}

enum class Next { Market, BelowLimit, CancelMarket, CancelClose };

void refused_turn_then_sale(double side, Next next = Next::Market) {
    struct Book : Host {
        NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& v) const override {
            return v.definition->request.label == "veto" ? NativePrecommitVerdict::Refuse
                                                          : NativePrecommitVerdict::Admit;
        }
    } host;
    const double limit = 100 + side * 5;
    no::RequestHandle close_id, market;
    bool cancelled = false;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(2 * side, "A"));
            put(h, tx(side, "B"));
        } else if (h.calculations == 2) {
            auto close = flat("close");
            close.trigger = no::Limit{limit};
            close_id = put(h, close);
            put(h, tx(-side, "veto"));
            auto first = tx(side, "add");
            first.trigger = no::Stop{100 + side * 3};
            put(h, first);
        } else if (h.calculations == 3) {
            // B and add have traded at 105. A sale sent in this calculation
            // waits for the next open (rule 2 f).
            if (next != Next::Market) market = put(h, tx(-side, "market"));
            if (next == Next::CancelMarket) cancelled = h.cancel(market).status == no::CancelStatus::Cancelled;
            if (next == Next::CancelClose) cancelled = h.cancel(close_id).status == no::CancelStatus::Cancelled;
        }
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& e) {
        // Rule 2 f: an order sent when the host is told of a fill on the way
        // trades in the second round at the end of that move, the high; one
        // sent in the calculation at the bar's close waits for the next open.
        if (next == Next::Market && e.request().label == "add") market = put(h, tx(-side, "market"));
    };
    auto setup = spec("refused-turn-then-sale");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const double end = 100 + side * 6;
    const double open = next == Next::BelowLimit ? 104 : end;
    const Bar bars[] = {{100,100,100,100,1,T}, {100,100,100,100,1,T+60000},
                        {100,std::max(end,100.),std::min(end,100.),end,1,T+120000},
                        {open,open,open,open,1,T+180000},
                        {limit,limit,limit,limit,1,T+240000}};
    host.run(bars, next == Next::BelowLimit ? 5 : 4);
    completed(host);
    // Rule 20: veto at 100 spends nothing, but A's old claim sleeps.
    // The add at 103/97 opens a third lot, not a look at A. At 105/95
    // only B and add sell (1 + 1). Market takes 1 of A at 106/94: in the
    // second round at the high when sent on the add's fill, else at the next
    // open. That fill wakes the close on A (rule 10), behind market: it takes
    // the last 2 - 1.
    REQUIRE(events<no::MatchRejectedEvent>(host).size() == 1);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (next == Next::CancelMarket || next == Next::CancelClose) {
        REQUIRE(cancelled);
        // Three openings, one close of B + add and one surviving order.
        REQUIRE(fills.size() == 5);
        CHECK(fills[3].handle() == close_id && !fills[3].terminal);
        CHECK(fills[3].closed_units == 2 && fills[3].resolved_price == limit);
        CHECK(fills[4].resolved_price == end && fills[4].terminal);
        if (next == Next::CancelMarket) {
            // Rules 8 and 10: cancel looks at every lot. A wakes with both
            // units (veto spent none), and the next open 106 beats 105.
            CHECK(fills[4].handle() == close_id && fills[4].closed_units == 2);
            CHECK(host.lots().empty());
        } else {
            // Rule 8 removes A's claim with close. Only market takes 1 of 2.
            CHECK(fills[4].handle() == market && fills[4].closed_units == 1);
            REQUIRE(host.lots().size() == 1);
            CHECK(host.lots()[0].entry_incarnation == fills[0].handle().incarnation && host.lots()[0].qty == 1);
        }
        CHECK(host.native_working_requests().empty());
        return;
    }
    REQUIRE(fills.size() == 6);
    CHECK(fills[3].request().label == "close" && fills[3].closed_units == 2 && fills[3].resolved_price == limit);
    CHECK(fills[3].handle() == close_id && !fills[3].terminal && !fills[3].terminal_reason);
    CHECK(fills[5].handle() == close_id && fills[5].terminal);
    if (next == Next::BelowLimit) {
        // Market wakes the last 2 - 1 at 104. Rule 13: 104 < 105, so the
        // old touch cannot sell it. The next bar opens right at the limit.
        CHECK(fills[4].handle() == market && fills[4].closed_units == 1 && fills[4].resolved_price == 104);
        CHECK(fills[5].closed_units == 1 && fills[5].resolved_price == 105);
        CHECK(fills[5].cursor.point.interval_index == fills[4].cursor.point.interval_index + 1);
    } else {
        CHECK(fills[4].request().label == "market" && fills[4].closed_units == 1 && fills[4].resolved_price == end);
        CHECK(fills[5].request().label == "close" && fills[5].closed_units == 1 && fills[5].resolved_price == end);
        CHECK(fills[5].cursor.point.ordinal == fills[4].cursor.point.ordinal);
    }
    REQUIRE(host.rows().size() == 4);
    CHECK(host.rows()[0].entry_id == "B" && host.rows()[1].entry_id == "add");
    CHECK(host.rows()[2].entry_id == "A" && host.rows()[3].entry_id == "A");
    CHECK(host.lots().empty());
    CHECK(host.native_working_requests().empty());
}

// A fixed size is one balance for the book, or each lot's own size.
template<no::CloseOrder Order>
void refused_turn_then_fixed_close() {
    struct Book : Host {
        void prepare_native_begin(const NativeBeginArgs&) override {
            as_native_consumer(execution_consumer()).request_core().stage_close_order(Order);
        }
        NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& v) const override {
            return v.definition->request.label == "veto" ? NativePrecommitVerdict::Refuse
                                                         : NativePrecommitVerdict::Admit;
        }
    } host;
    constexpr double size = Order == no::CloseOrder::OldestFirst ? 2 : 1;
    no::RequestHandle close_id;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(3, "A"));
            put(h, tx(1, "B"));
        } else if (h.calculations == 2) {
            auto close = reduce(size, "close");
            close.trigger = no::Limit{105};
            close_id = put(h, close);
            put(h, tx(-1, "veto"));
        }
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& e) {
        if (e.handle() == close_id && !e.terminal) put(h, tx(-1, "market"));
    };
    auto setup = spec("refused-turn-then-fixed-close", 1);
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100,100,100,100,1,T}, {100,100,100,100,1,T+60000},
                        {100,105,100,105,1,T+120000}, {106,106,106,106,1,T+180000}};
    host.run(bars, 4);
    completed(host);
    // Rule 20: the refused sale leaves A asleep with 3. At 105 the close
    // sells B's 1. Market, sent on that fill, takes 1 of A in the second round
    // at the high, 105, which wakes the close there.
    // One balance has 2 - 1 = 1 left; a size for each lot still gives A its
    // own 1. Both ways A ends with 3 - 1 - 1 = 1 and the close is spent.
    REQUIRE(events<no::MatchRejectedEvent>(host).size() == 1);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 5);
    CHECK(fills[2].handle() == close_id && !fills[2].terminal);
    CHECK(fills[2].closed_units == 1 && fills[2].resolved_price == 105);
    CHECK(fills[3].request().label == "market" && fills[3].closed_units == 1 && fills[3].resolved_price == 105);
    CHECK(fills[4].handle() == close_id && fills[4].terminal);
    CHECK(fills[4].closed_units == 1 && fills[4].resolved_price == 105);
    REQUIRE(host.rows().size() == 3);
    CHECK(host.rows()[0].entry_id == "B" && host.rows()[1].entry_id == "A" && host.rows()[2].entry_id == "A");
    REQUIRE(host.lots().size() == 1);
    CHECK(host.lots()[0].qty == 1 && host.native_working_requests().empty());
}

void priced_share_on_whole_lots() {
    BookHost<no::CloseOrder::OwnFirst> host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(3, "first"));
            put(h, tx(3, "second"));
        } else if (h.calculations == 2) {
            put(h, {no::Reduce{no::ScopeFraction{0.5}}, "half", "", no::Limit{105}});
        }
    };
    auto setup = spec("priced-share");
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 105, 105});
    completed(host);
    // Each original opening grants floor(3 * .5) = 1. The combined
    // exposure would grant 3, as would two cuts on the storage grid.
    REQUIRE(host.rows().size() == 2);
    CHECK(host.rows()[0].qty == 1 && host.rows()[1].qty == 1);
    CHECK(host.physical_position().signed_units == 4);
}

// Rule 10: a share cuts each lot by its own part. What is left of a lot
// stays open at its own price, also when the sale takes an older lot whole.
void a_share_keeps_the_rest_of_each_lot() {
    struct Lot { double held, price, sold; };
    for (const auto& book : {std::vector<Lot>{{4, 100, 2}, {6, 102, 3}},
                             std::vector<Lot>{{1, 100, 1}, {6, 102, 3}}}) {
        BookHost<no::CloseOrder::OwnFirst> host;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(book[0].held, "first"));
            if (h.calculations == 2) put(h, tx(book[1].held, "second"));
            if (h.calculations == 3)
                put(h, {no::Reduce{no::ScopeFraction{0.5}}, "half", "", no::Limit{105}});
        };
        auto setup = spec("priced-share-rest");
        setup.quantity_grid = 1;
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        run(host, setup, {100, 100, 102, 105, 105});
        completed(host);
        REQUIRE(host.rows().size() == book.size());
        std::size_t open = 0;
        double units = 0;
        for (std::size_t i = 0; i < book.size(); ++i) {
            CHECK(host.rows()[i].qty == book[i].sold && host.rows()[i].entry_price == book[i].price);
            const double left = book[i].held - book[i].sold;
            if (left == 0) continue;
            REQUIRE(open < host.lots().size());
            CHECK(host.lots()[open].qty == left && host.lots()[open].price == book[i].price);
            units += left;
            ++open;
        }
        CHECK(host.lots().size() == open && host.physical_position().signed_units == units);
    }
}
} // namespace

int main() {
    test("FIFO priced book", priced_book_close<no::CloseOrder::OldestFirst>);
    test("ANY priced book", priced_book_close<no::CloseOrder::OwnFirst>);
    test("a market sale leaves the other lot's limit working", market_sale_sleeps_only_its_lot);
    test("a limit sells the units left by a waiting sale", [] { priced_close_before_waiting_market(1, false); });
    test("a limit covers the units left by a waiting buy", [] { priced_close_before_waiting_market(-1, false); });
    test("a cancelled sale leaves every unit for the limit", [] { priced_close_before_waiting_market(1, true); });
    test("the next offer after a cancelled sale", [] { fully_claimed_turn(1, true); });
    test("the next bid after a cancelled buy", [] { fully_claimed_turn(-1, true); });
    test("the waiting sale gets the last unit", [] { fully_claimed_turn(1, false); });
    test("a collected stop waits through a reservation", [] { fully_claimed_turn(1, true, true); });
    test("a new sale does not wake a refused play", [] { refused_turn_then_sale(1); });
    test("a new buy does not wake a refused play", [] { refused_turn_then_sale(-1); });
    test("the woken close needs its price again", [] { refused_turn_then_sale(1, Next::BelowLimit); });
    test("cancelling market wakes the full claim", [] { refused_turn_then_sale(1, Next::CancelMarket); });
    test("cancelling close drops its sleeping claim", [] { refused_turn_then_sale(1, Next::CancelClose); });
    test("a shared size keeps its balance for the woken lot", refused_turn_then_fixed_close<no::CloseOrder::OldestFirst>);
    test("each lot keeps its own size through a refused turn", refused_turn_then_fixed_close<no::CloseOrder::OwnFirst>);
    test("each priced share uses the declared step", priced_share_on_whole_lots);
    test("a share keeps the rest of each lot", a_share_keeps_the_rest_of_each_lot);
    return failures == 0 ? 0 : 1;
}
