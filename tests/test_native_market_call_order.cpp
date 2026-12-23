#include "native_seeded_fixture.hpp"
#include "../src/native_execution_consumer.hpp"


#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

using namespace r4_test;

namespace {

enum class First { Reduce, Entry };

// These callbacks delegate all opening decisions to the kernel.
struct KernelHost : Host {
    KernelHost() { declare_native_precommit_hook(false); }
};

void lot_refusal(const no::MatchRejectedEvent& event, const char* label) {
    CHECK(event.request().label == label);
    CHECK(event.reason == no::MatchRejectReason::MaxOpenLots);
}

void only_lot_refusal(const Host& host, const char* label) {
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 1);
    lot_refusal(rejected.front(), label);
}

void only_fill(const Host& host, const char* label, double price) {
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills.size() == 1 && fills[0].request().label == label
          && fills[0].opened_units == 1 && fills[0].resolved_price == price);
}

struct Expected {
    std::size_t trades;
    std::optional<int> x3_open;
    const char* fills_at_open;
};

// The buy can reach a full book before the sale that would free a place.
constexpr Expected full_book{2, std::nullopt, "X1"};
constexpr Expected short_after_cut{3, 4, "X1X3"};

// These calls share a price. The host supplies their side rank independently
// of the order in which it asks for room. It counts among market orders only.
no::Request ranked(no::Request request, bool buy) {
    const std::uint64_t rank = buy ? 1 : 3;
    request.fill_priority = {rank, rank};
    return request;
}

// The orders go "one at a time: of those that can trade there, the one that was
// sent first, whatever its kind" (docs/pages/native-engine.md, "Native requests").
void ranked_sale_before_a_younger_stop() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, ranked(tx(-1, "sale"), false));
        auto buy = tx(2, "purchase");
        buy.trigger = no::Stop{101};
        put(h, ranked(buy, true));
    };
    auto setup = spec("sale-before-stop");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 102});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills[0].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    // expectation corrected: the purchase opens 2 and the sale closes 1 -> the sale opens 1 short,
    // and the purchase closes it and opens 2 - 1 = 1, because the sale was sent first, as in 1.16.0.
    CHECK(fills[0].request().label == "sale" && fills[0].opened_units == -1);
    CHECK(fills[1].request().label == "purchase" && fills[1].closed_units == 1 && fills[1].opened_units == 1);
}

// The entry fee leaves 900 against 1000 required. The call takes
// 4 * (100 / 50) = 8 at that same close, before the host trades 20 at the
// next open: 12 close and 8 open.
void older_margin_order(double entry, no::Request peer) {
    struct Book : Host {
        no::Request order;
        std::vector<std::string> calls;
        void on_native_bar_open(const Bar&, const NativeDecisionContext& ctx) override {
            if (ctx.coordinate.interval_index == 1) put(*this, order);
        }
        void on_native_margin_call(const no::MarginCallEvent& event) override {
            calls.push_back(event.id);
        }
    } host;
    host.order = peer;
    host.calculation = [entry](Host& h) {
        if (h.calculations == 1) put(h, tx(entry, "entry"));
    };
    auto setup = spec("older-call", 100);
    setup.initial_capital = 1000;
    setup.quantity_grid = 1;
    auto& margin = setup.margin.emplace();
    margin.initial_long = margin.initial_short = 0;
    margin.maintenance_long = margin.maintenance_short = .5;
    margin.margin_call_multiple = 4;
    margin.margin_call_covers_cost = false; // 4 * 100 / 50 = 8 units, the fee left out
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].opened_units == entry);
    // expectation corrected: the next bar's open -> the entry's own close, because
    // "a margin call trades at once" (docs/pages/native-engine.md).
    CHECK(fills[1].cursor.point.path_phase == NativePathPhase::Close && fills[1].interval_index() == 0);
    CHECK(fills[1].request().label == "Margin call 0" && fills[1].closed_units == 8);
    CHECK(fills[2].request().label == peer.label && fills[2].closed_units == 12);
    CHECK(fills[2].opened_units == -entry / 20 * 8);
    CHECK(host.physical_position().signed_units == fills[2].opened_units);
    CHECK(host.calls == std::vector<std::string>{"Margin call 0"});
}

void market_rank_then_age() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto order = tx(-1, "later rank");
        order.fill_priority = {7, 1};
        put(h, order);
        order.fill_priority = {3, 5};
        order.label = "older";
        put(h, order);
        order.label = "younger";
        put(h, order);
    };
    auto setup = spec("rank-then-age");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].request().label == "older" && fills[1].request().label == "younger");
    CHECK(fills[2].request().label == "later rank");
}

void market_rank_across_sides() {
    const auto first_open = [](std::uint64_t sell, std::uint64_t buy) {
        Host host;
        host.calculation = [=](Host& h) {
            if (h.calculations != 1) return;
            auto sale = tx(-1, "sale");
            auto purchase = tx(1, "purchase");
            sale.fill_priority.open = sell;
            purchase.fill_priority.open = buy;
            put(h, sale);
            put(h, purchase);
        };
        auto setup = spec("market-rank-across-sides");
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        run(host, setup, {100, 100});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 2); // Both one-unit transactions trade at the next open.
        CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Open);
        CHECK(fills[0].cursor.point.ordinal == fills[1].cursor.point.ordinal);
        CHECK(fills[1].closed_units == 1); // The opposite unit closes the whole opening.
        return fills[0].opened_units;
    };
    CHECK(first_open(0, 1) == -1); // 0 < 1, so the sale opens a one-unit short.
    CHECK(first_open(3, 3) == -1); // A tie goes to the older sale: short one.
    CHECK(first_open(1, 3) == -1); // 1 < 3: the sale opens short one.
    CHECK(first_open(3, 1) == 1);  // 1 < 3: the younger purchase opens long one.
}

struct PricedBook : order_machine::Machine {
    using Machine::Machine;
    using Machine::place_price;
};

// The machine alone, a sale sent before a purchase. Each order brings its own
// numbers, or none.
void ranks_on_the_orders(order_machine::MarketRank sale, order_machine::MarketRank purchase, bool opens,
                         order_machine::Side first) {
    using namespace order_machine;
    PricedBook book({1, 1});
    const auto send = [&](const char* name, Side side, MarketRank rank) {
        Instruction terms{name, name};
        terms.rank = rank;
        // A market has no trigger threshold. Its spare level cannot decide priority.
        book.place_price(std::move(terms), side, {Price::Market, 100}, 1);
    };
    send("sale", Side::Sell, sale);
    send("purchase", Side::Buy, purchase);
    const auto fills = book.jump(100, Machine::as_placed, {}, {}, opens);
    REQUIRE(fills.size() == 2); // One fill per order.
    CHECK(fills[0].side == first && fills[1].side != first);
}

// The notice of the first purchase sends another one at 100. It takes its place
// in the middle of the round, and says itself whether it trades there.
void sent_in_the_middle_of_a_round(order_machine::From from, std::size_t here) {
    using namespace order_machine;
    PricedBook book({1, 1});
    book.place_price({"first", "first"}, Side::Buy, {Price::Market}, 1);
    const auto notice = [&](const Order& order, double raw, double price,
                            const Machine::Preferred& lots, const Machine::Take& take,
                            std::size_t pending) {
        Machine::as_placed(order, raw, price, lots, take, pending);
        if (order.terms.key == "first")
            book.place_price({"second", "second", from}, Side::Buy, {Price::Market}, 1);
    };
    CHECK(book.jump(100, notice).size() == here);
    CHECK(book.jump(101).size() == 2 - here);
}

void market_age_across_sides() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(-1, "sale"));
        put(h, tx(2, "purchase"));
    };
    run(host, spec("age-across-sides"), {100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].opened_units == -1 && fills[0].request().label == "sale");
    CHECK(fills[1].closed_units == 1 && fills[1].opened_units == 1);
}

void check_order(double units, First first, const Expected& expected) {
    Host host;
    no::RequestHandle older;
    host.calculation = [=, &older](Host& h) {
        switch (h.calculations - 1) {
        case 0: older = put(h, tx(units, "X1")); break;
        case 1: put(h, tx(units, "X2")); break;
        case 3: {
            REQUIRE(h.lots().size() == 2);
            auto cut = ranked(reduce(1, "X1"), units < 0);
            cut.owner = no::BindOpening{older, h.cycle()};
            const auto entry = ranked(tx(units, "X3"), units > 0);
            if (first == First::Reduce) {
                put(h, cut);
                put(h, entry);
            } else {
                expect_acceptance(h, entry);
                put(h, cut);
            }
            break;
        }
        case 4:
            REQUIRE(h.lots().size() == expected.trades - 1);
            CHECK(h.lots().front().entry_id == "X2");
            if (expected.x3_open) CHECK(h.lots().back().entry_id == "X3");
            break;
        case 6: put(h, flat()); break;
        }
    };
    auto setup = spec("entry-call-order");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.max_open_lots = 2;
    run(host, setup, {100, 100, 100, 100, 100, 100, 100, 100});
    if (!host.last_error().empty() || host.native_state().kind != NativeLifecycleKind::Completed
        || host.calculations != 8) {
        std::cerr << scenario << " NOT COMPARED: expected 8 calculations and a completed run"
                  << " without error, got " << host.calculations << ", state "
                  << static_cast<int>(host.native_state().kind) << " expected "
                  << static_cast<int>(NativeLifecycleKind::Completed) << ", error '"
                  << host.last_error() << "'\n";
        ++failures;
        return;
    }

    std::optional<int> x3_open;
    for (const auto& trade : host.rows()) {
        if (trade.entry_id == "X3") x3_open = trade.entry_bar_index;
    }
    CHECK(events<no::RejectedEvent>(host).empty());
    if (!expected.x3_open) only_lot_refusal(host, "X3");
    else CHECK(events<no::MatchRejectedEvent>(host).empty());
    std::string fills_at_open;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host)) {
        if (fill.interval_index() == 4 && fill.cursor.point.path_phase == NativePathPhase::Open)
            fills_at_open += fill.request().label;
    }
    if (host.rows().size() != expected.trades || x3_open != expected.x3_open
        || fills_at_open != expected.fills_at_open) {
        const auto bar = [](std::optional<int> i) { return i ? std::to_string(*i) : "absent"; };
        std::cerr << scenario << " FAIL: closed trades " << host.rows().size()
                  << " expected " << expected.trades << ", X3 open bar " << bar(x3_open)
                  << " expected " << bar(expected.x3_open)
                  << ", fills at open " << fills_at_open << " expected " << expected.fills_at_open << '\n';
        ++failures;
    }
}

no::Request cash_buy(double amount, no::SizeTime time = no::SizeTime::AtAcceptance) {
    no::Sized size{no::Side::Long, no::CashValue{amount}, time};
    if (time == no::SizeTime::AtAcceptance) size.price = no::SizePrice::Signal;
    return {size, "cash", ""};
}

no::Request resting_buy() {
    return {no::Transact{1}, "rest", "", no::Limit{90}};
}

// Cancel a waiting limit while keeping a market handle from this
// callback available for immediate execution.
no::RequestHandle working_across_cancel(Host& h, const no::Request& order) {
    const auto resting = put(h, resting_buy());
    const auto handle = put(h, order);
    REQUIRE(h.cancel(resting).status == no::CancelStatus::Cancelled);
    REQUIRE(h.native_working_request(handle));
    return handle;
}

template<class H>
void reached_in_reverse_order() {
    H host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, {no::Transact{1}, "far", "", no::Limit{80}});
        put(h, {no::Transact{1}, "near", "", no::Limit{90}});
    };
    auto setup = spec("resting-places");
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 90, 80});
    completed(host);
    // The first limit reached takes the place, regardless of submission order.
    only_fill(host, "near", 90);
    only_lot_refusal(host, "far");
}

void two_market_entries(bool cancel_first) {
    KernelHost host;
    host.calculation = [cancel_first](Host& h) {
        if (h.calculations != 1) return;
        const auto a = put(h, tx(1, "A"));
        if (cancel_first) REQUIRE(h.cancel(a).status == no::CancelStatus::Cancelled);
        expect_acceptance(h, tx(1, "B"));
        CHECK(h.lots().empty());
    };
    auto setup = spec("market-entries");
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    REQUIRE(host.lots().size() == 1);
    CHECK(host.lots().front().entry_id == (cancel_first ? "B" : "A"));
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 1);
    if (cancel_first) CHECK(events<no::MatchRejectedEvent>(host).empty());
    else only_lot_refusal(host, "B");
}

void two_pending_sales() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(1, "first"));
            put(h, tx(1, "second"));
        }
        if (h.calculations != 2) return;
        REQUIRE(h.lots().size() == 2);
        put(h, ranked(reduce(2), false));
        put(h, ranked(tx(1, "X"), true));
        put(h, ranked(tx(1, "Y"), true));
    };
    auto setup = spec("two-places");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // Both buys reach the full book before the close.
    REQUIRE(fills.size() == 3);
    CHECK(fills[2].closed_units == 2 && host.physical_position().signed_units == 0);
    CHECK(events<no::RejectedEvent>(host).empty());
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 2);
    lot_refusal(rejected[0], "X");
    lot_refusal(rejected[1], "Y");
}

// Submit and execute at the current calculation without a later open.
template<class Calls>
void at_close(Calls calls, std::uint64_t limit = 1, std::uint32_t slip = 0,
              const NativeFxCurve& curve = {}) {
    KernelHost host;
    auto setup = spec("lots-at-close");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.max_open_lots = limit;
    setup.quantity_grid = 1;
    setup.price_tick = 1;
    setup.slippage_ticks = slip;
    host.calculation = calls;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    if (!curve.effective_from_ms.empty())
        REQUIRE(host.configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
    const Bar bar{100, 100, 100, 100, 1, T};
    host.run(&bar, 1);
    completed(host);
    REQUIRE(host.calculations == 1);
}

void replaced_cash_buy() {
    at_close([](Host& h) {
        const auto first = put(h, cash_buy(100));
        const auto changed = h.replace(first, cash_buy(200));
        REQUIRE(changed.successor && *changed.successor != first);
        CHECK(!h.native_working_request(first));
        const auto b = expect_acceptance(h, tx(1, "B"));
        CHECK(apply(h, *changed.successor).opened_units == 2);
        CHECK(apply(h, b).opened_units == 1);
    }, 2);
}

void market_correction_at_capacity() {
    at_close([](Host& h) {
        auto first = tx(1, "A");
        first.group = no::Member{7, 1, no::GroupEffect::Cancel};
        const auto handle = put(h, first);
        auto other = cash_buy(100);
        other.label = first.label;
        other.group = first.group;
        // Changing how the same entry is sized is a correction.
        const auto cash = h.replace(handle, other);
        REQUIRE(cash.successor && !cash.reason);
        auto next = first;
        next.group = no::Member{8, 1, no::GroupEffect::Cancel};
        const auto regrouped = h.replace(*cash.successor, next);
        REQUIRE(regrouped.successor && !regrouped.reason);
        next.group = no::Member{7, 1, no::GroupEffect::Reduce};
        const auto changed = h.replace(*regrouped.successor, next);
        REQUIRE(changed.successor);
        CHECK(apply(h, *changed.successor).opened_units == 1);
    });
}

void a_replaced_close_leaves_both_lots_held() {
    at_close([](Host& h) {
        const auto a = put(h, tx(1, "A"));
        apply(h, a);
        const auto b = put(h, tx(2, "B"));
        apply(h, b);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{a, h.cycle()};
        const auto first = put(h, cut);
        cut.owner = no::BindOpening{b, h.cycle()};
        const auto changed = h.replace(first, cut);
        REQUIRE(changed.successor && *changed.successor != first);
        CHECK(!h.native_working_request(first));
        // Neither close has filled, so the two original lots are still held.
        CHECK(h.native_working_request(put(h, tx(1, "C"))));
        CHECK(h.lots().size() == 2);
    }, 2);
}

void third_entry_while_flat() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(1, "A"));
        put(h, tx(1, "B"));
        REQUIRE(h.lots().empty());
        expect_acceptance(h, tx(1, "C"));
    };
    auto setup = spec("third-entry");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    REQUIRE(host.lots().size() == 2);
    CHECK(host.lots()[0].entry_id == "A" && host.lots()[1].entry_id == "B");
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 2);
    only_lot_refusal(host, "C");
}

void change_to_limit() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto first = put(h, tx(1));
        auto next = tx(1);
        next.trigger = no::Limit{90};
        const auto replacement = h.replace(first, next);
        REQUIRE(replacement.successor && !replacement.reason);
        CHECK(!h.native_working_request(first) && h.native_working_request(*replacement.successor));
    };
    auto setup = spec("change-to-limit");
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 90});
    completed(host);
    only_fill(host, "open", 90);
}

void replace_at_limit() {
    at_close([](Host& h) {
        const auto first = put(h, resting_buy());
        const auto buy = put(h, tx(1));
        const auto replacement = h.replace(first, cash_buy(100, no::SizeTime::AtAcceptance));
        REQUIRE(replacement.successor && !replacement.reason);
        CHECK(h.native_working_requests().size() == 2 && h.native_working_request(buy)
              && !h.native_working_request(first) && h.native_working_request(*replacement.successor));
        apply(h, buy);
        const auto result = h.execute_current(command(*replacement.successor));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        lot_refusal(std::get<no::MatchRejectedEvent>(result), "cash");
    });
}

void cancel_resets_book() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto resting = put(h, resting_buy());
        put(h, tx(1, "A"));
        REQUIRE(h.cancel(resting).status == no::CancelStatus::Cancelled);
        const auto next = put(h, tx(1, "B"));
        // Cancelling the limit leaves both market orders working.
        CHECK(h.native_working_request(next));
    };
    auto setup = spec("cancel-and-fill");
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    // Both calls were admitted, but A takes the only place.
    only_fill(host, "A", 100);
    only_lot_refusal(host, "B");
}

void replacement_changes_the_book() {
    at_close([](Host& h) {
        const auto first = h.submit(tx(1));
        REQUIRE(first.handle);
        const auto next = h.replace(*first.handle, tx(2));
        // The larger successor opens a single lot.
        REQUIRE(next.successor && h.native_working_request(*next.successor));
        const auto b = expect_acceptance(h, tx(1, "B"));
        CHECK(apply(h, *next.successor).opened_units == 2);
        CHECK(apply(h, b).opened_units == 1);
    }, 2);
    at_close([](Host& h) {
        const auto first = h.submit(tx(1, "cash"));
        REQUIRE(first.handle);
        const auto next = h.replace(*first.handle, cash_buy(200, no::SizeTime::AtAcceptance));
        // A correction can change the size of its own market order at the cap.
        CHECK(next.successor && h.native_working_request(*next.successor));
    });
}

void sizing_at_call() {
    // A deferred order leaves its peers free to submit.
    at_close([](Host& h) {
        put(h, tx(1, "A"));
        const auto b = put(h, {no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "B", ""});
        put(h, reduce(1));
        const auto next = put(h, tx(1, "C"));
        CHECK(h.native_working_request(next));
        CHECK(h.native_working_request(put(h, tx(1, "D"))));
        const auto result = h.execute_current(command(b));
        const auto* rejected = std::get_if<no::MatchRejectedEvent>(&result);
        CHECK(rejected && rejected->reason == no::MatchRejectReason::TermsUnresolved);
    }, 2);
    at_close([](Host& h) {
        put(h, cash_buy(200));
        put(h, tx(-1));
        const auto next = put(h, tx(1));
        // The earlier orders have not filled yet.
        CHECK(h.native_working_request(next));
    }, 1, 1);
    at_close([](Host& h) {
        const auto cash = put(h, cash_buy(200));
        const auto sale = put(h, tx(-1));
        const auto buy = expect_acceptance(h, tx(1));
        // 200 / (100 * 2) = 1. Selling it frees the sole lot.
        // expectation corrected: 2 opened -> 1 and MaxOpenLots -> 1 opened, because "the close
        // and the closing calculation have the time of the next open" (docs/pages/native-engine.md),
        // and the step to 2 is before it.
        CHECK(apply(h, cash).opened_units == 1);
        CHECK(apply(h, sale).closed_units == 1);
        CHECK(apply(h, buy).opened_units == 1);
    }, 1, 0, NativeFxCurve{{T, T + 30000}, {1, 2}});
}

void unresolved_size_leaves_room() {
    // 50 / 100 buys no whole unit. The order is taken all the same, and ends at its fill.
    // expectation corrected: refused at the call -> taken there for a size fixed at the call too
    // (docs/pages/native-engine.md, "Sizing without a host override", and 1.16.0).
    for (const auto time : {no::SizeTime::AtMatch, no::SizeTime::AtAcceptance}) at_close([time](Host& h) {
        const auto cash = put(h, cash_buy(50, time));
        const auto a = put(h, tx(1, "A"));
        CHECK(h.native_working_request(cash));
        const auto b = expect_acceptance(h, tx(1, "B"));
        CHECK(h.native_working_request(a));
        const auto dust = h.execute_current(command(cash));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(dust));
        CHECK(std::get<no::MatchRejectedEvent>(dust).reason == no::MatchRejectReason::TermsUnresolved);
        apply(h, a);
        const auto result = h.execute_current(command(b));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        lot_refusal(std::get<no::MatchRejectedEvent>(result), "B");
    });
}

void input_orders_compete_at_the_match() {
    struct InputHost final : KernelHost {
        bool called = false;
        void on_native_input(const Bar&, const NativeInputContext&) override {
            if (called) return;
            called = true;
            const auto a = put(*this, tx(1, "A"));
            expect_acceptance(*this, tx(1, "B"));
            CHECK(!current_execution_point());
            CHECK(native_working_request(a));
        }
    } host;
    auto setup = spec("input-call-book");
    setup.max_open_lots = 1;
    run(host, setup, {100, 100, 100});
    completed(host);
    REQUIRE(host.called);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().request().label == "A");
    only_lot_refusal(host, "B");
}

void host_quantity_takes_its_place() {
    struct SizedHost final : KernelHost {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
                return {facts.default_resolved_price, 1.0, no::OpeningShape::Transact};
            return Host::resolve_execution_terms(facts);
        }
    } host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, {no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "A", ""});
        const auto b = put(h, tx(1, "B"));
        CHECK(h.native_working_request(b));
    };
    auto setup = spec("host-call-book");
    setup.max_open_lots = 1;
    run(host, setup, {100, 100});
    completed(host);
    CHECK(host.physical_position().lot_count == 1);
    only_fill(host, "A", 100);
    only_lot_refusal(host, "B");
}

void replace_turn_with_sale() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        const auto a = h.submit({no::ReverseTo{-1}, "A", ""});
        REQUIRE(a.handle);
        const auto changed = h.replace(*a.handle, tx(-1, "A"));
        REQUIRE(changed.successor);
        const auto b = put(h, tx(-1, "B"));
        CHECK(h.native_working_request(b));
    }, 2);
}

void replace_turn_with_larger_turn() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        const auto first = h.submit({no::ReverseTo{-1}, "A", ""});
        REQUIRE(first.handle);
        const auto next = h.replace(*first.handle, {no::ReverseTo{-3}, "A", ""});
        REQUIRE(next.successor);
        // The pending reversal does not reserve a lot for its new target.
        CHECK(h.native_working_request(put(h, tx(-1, "B"))));
    });
}

void pending_replacement_keeps_both_lots() {
    at_close([](Host& h) {
        apply(h, put(h, tx(-1, "A")));
        const auto younger = put(h, tx(-3, "B"));
        apply(h, younger);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{younger, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        const auto c = expect_acceptance(h, tx(-1, "C"));
        CHECK(apply(h, *next.successor).closed_units == 2);
        const auto result = h.execute_current(command(c));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        lot_refusal(std::get<no::MatchRejectedEvent>(result), "C");
    }, 2);
}

void replacement_closes_after_add() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto original = put(h, tx(2, "A"));
        apply(h, original);
        auto cut = ranked(reduce(1), false);
        cut.owner = no::BindOpening{original, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        // The earlier close does not prevent an add.
        CHECK(h.native_working_request(put(h, ranked(tx(1, "B"), true))));
    };
    auto setup = spec("clipped-close");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The bound reduction cannot take the later add.
    CHECK(fills.size() == 3 && fills[1].request().label == "B" && fills[2].closed_units == 2);
}

void replacement_closes_new_owner() {
    at_close([](Host& h) {
        const auto older = put(h, tx(-1, "A"));
        apply(h, older);
        const auto younger = put(h, tx(-3, "B"));
        apply(h, younger);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{younger, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.owner = no::BindOpening{older, h.cycle()};
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        const auto fill = apply(h, *next.successor);
        // The new owner limits the close.
        REQUIRE(fill.closed_units == 1 && h.lots().size() == 1);
        CHECK(h.lots()[0].entry_incarnation == younger.incarnation && h.lots()[0].qty == 3);
    }, 2);
}

void replacement_measures_open_scope() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1, "A")));
        const auto younger = put(h, tx(2, "B"));
        apply(h, younger);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{younger, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        const auto fill = apply(h, *next.successor);
        // The replacement takes the younger lot only.
        CHECK(fill.closed_units == 2 && h.lots().size() == 1 && h.lots()[0].qty == 1);
    }, 2);
}

void replacement_is_capped_by_the_filled_lot() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        const auto first = h.submit(reduce(1));
        REQUIRE(first.handle);
        const auto result = h.replace(*first.handle, reduce(2));
        CHECK(result.event_ordinal > first.event_ordinal);
        REQUIRE(result.successor && h.native_working_request(*result.successor));
        // Only the units in the bound scope can close.
        CHECK(apply(h, *result.successor).closed_units == 1);
    });
}

void replacement_sees_both_lots() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        apply(h, put(h, tx(3)));
        const auto cut = h.submit(reduce(1));
        REQUIRE(cut.handle);
        const auto next = h.replace(*cut.handle, reduce(2));
        // Replacing the close records a new event before any lot trades.
        CHECK(next.event_ordinal > cut.event_ordinal);
        REQUIRE(next.successor && h.native_working_request(*next.successor));
        CHECK(apply(h, *next.successor).closed_units == 2);
    }, 2);
}

void replacement_counts_the_new_share() {
    at_close([](Host& h) {
        const auto a = put(h, tx(2));
        apply(h, a);
        const auto b = put(h, tx(4));
        apply(h, b);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{b, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.owner = no::BindOpening{a, h.cycle()};
        cut.intent = no::Reduce{no::ScopeFraction{0.5, no::ScopeClaim::Gross,
                                                 no::ScopeBasis::AtAcceptance}};
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        // Half the new owner's two units is one unit.
        CHECK(apply(h, *next.successor).closed_units == 1);
        REQUIRE(h.lots().size() == 2);
        CHECK(h.lots()[0].qty == 1 && h.lots()[1].qty == 4);
    }, 2);
}

void validate_close_replacement() {
    at_close([](Host& h) {
        const auto lot = put(h, tx(4));
        apply(h, lot);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{lot, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.owner = no::BindOpening{lot, h.cycle() + 1};
        // Refusal leaves the original order working.
        const auto stale = h.replace(*first.handle, cut);
        CHECK(stale.reason == no::RequestRejectReason::InvalidOwner);
        cut.owner = no::BindOpening{lot, h.cycle()};
        cut.intent = no::Reduce{no::ScopeFraction{0, no::ScopeClaim::Gross,
                                                 no::ScopeBasis::AtAcceptance}};
        const auto invalid = h.replace(*first.handle, cut);
        CHECK(invalid.reason == no::RequestRejectReason::InvalidQuantityBasis);
        REQUIRE(h.native_working_request(*first.handle));
        CHECK(apply(h, *first.handle).closed_units == 1);
    });
}

void share_after_sibling() {
    at_close([](Host& h) {
        apply(h, put(h, tx(6)));
        auto sibling = reduce(2);
        sibling.trigger = no::Limit{120};
        put(h, sibling);
        const auto first = h.submit(reduce(1));
        REQUIRE(first.handle);
        auto cut = reduce(1);
        cut.intent = no::Reduce{no::ScopeFraction{0.5, no::ScopeClaim::NetOfSiblings,
                                                 no::ScopeBasis::AtAcceptance}};
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        // The sibling claims two units before the share is measured.
        CHECK(apply(h, *next.successor).closed_units == 2);
    });
}

void fractional_claim_below_step() {
    const no::Reduce share{no::ScopeFraction{0.01, no::ScopeClaim::Gross,
                                             no::ScopeBasis::AtAcceptance}};
    at_close([&](Host& h) {
        apply(h, put(h, tx(3)));
        no::Request cut{share, "close", ""};
        // A share below one step buys nothing, also on replacement.
        const auto first = put(h, cut);
        const auto amended = h.replace(first, cut);
        REQUIRE(amended.successor);
        const auto result = h.execute_current(command(*amended.successor));
        const auto* refused = std::get_if<no::MatchRejectedEvent>(&result);
        // expectation corrected: 1 sold -> refused, because "a fraction that does
        // not buy one whole step is TermsUnresolved" (docs/pages/native-engine.md).
        CHECK(refused && refused->reason == no::MatchRejectReason::TermsUnresolved);
        auto sibling = cut;
        sibling.trigger = no::Limit{120};
        put(h, sibling);
        // expectation corrected: 1 -> 3 sold and 1 -> 0 held, because all three are
        // left and a share that waits names no units (the same page, "NetOfSiblings").
        cut.intent = no::Reduce{no::ScopeFraction{1, no::ScopeClaim::NetOfSiblings,
                                                 no::ScopeBasis::AtMatch}};
        CHECK(apply(h, put(h, cut)).closed_units == 3);
        CHECK(h.physical_position().signed_units == 0);
    });

    // Move just the stop from 95 to 96. At 96 its 3 * 1% = 0.03 units round
    // down to zero. The other member still has all three to close at 104.
    for (const bool keep : {false, true}) {
        KernelHost host;
        auto setup = spec("fractional-stop");
        setup.quantity_grid = 1;
        no::RequestHandle stop, peer;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) {
                apply(h, put(h, tx(3)));
                no::Request cut{share, "stop", "", no::Stop{95}};
                cut.group = no::Member{7, 1, no::GroupEffect::Cancel};
                const auto first = put(h, cut);
                auto target = flat("target");
                target.trigger = no::Limit{104};
                target.group = no::Member{7, 2, no::GroupEffect::Cancel};
                peer = put(h, target);
                cut.trigger = no::Stop{96};
                no::ReplaceOptions options;
                options.keep_handle = keep;
                const auto moved = h.replace(first, cut, options);
                REQUIRE(moved.status == no::ReplaceStatus::Replaced && moved.successor);
                stop = *moved.successor;
                CHECK((stop == first) == keep);
                CHECK(h.native_working_request(stop) && h.native_working_request(peer));
            } else if (h.calculations == 2) {
                const auto refused = events<no::MatchRejectedEvent>(h);
                REQUIRE(refused.size() == 1);
                CHECK(refused.front().handle() == stop);
                CHECK(refused.front().reason == no::MatchRejectReason::TermsUnresolved);
                CHECK(!h.native_working_request(stop));
                const auto live = h.native_working_request(peer);
                REQUIRE(live && h.native_working_requests().size() == 1);
                const auto* member = live->definition->request.group_member();
                CHECK(member && member->group == 7 && member->cohort == 2);
                CHECK(h.physical_position().signed_units == 3);
            }
        };
        run(host, setup, {100, 96, 104});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 2);
        CHECK(fills.back().handle() == peer && fills.back().resolved_price == 104);
        CHECK(fills.back().closed_units == 3 && fills.back().opened_units == 0);
        CHECK(events<no::CancelledEvent>(host).empty());
        CHECK(host.native_working_requests().empty());
        CHECK(host.physical_position().signed_units == 0);
    }
}

void replaced_close_does_not_spill() {
    at_close([](Host& h) {
        const auto a = put(h, tx(3));
        apply(h, a);
        const auto b = put(h, tx(1));
        apply(h, b);
        auto cut = reduce(1);
        cut.owner = no::BindOpening{b, h.cycle()};
        const auto first = h.submit(cut);
        REQUIRE(first.handle);
        cut.owner = no::BindOpening{a, h.cycle()};
        cut.intent = reduce(2).intent;
        const auto next = h.replace(*first.handle, cut);
        REQUIRE(next.successor);
        // Only the replacement's owner pays the close.
        CHECK(apply(h, *next.successor).closed_units == 2);
        REQUIRE(h.lots().size() == 2);
        CHECK(h.lots()[0].entry_incarnation == a.incarnation && h.lots()[0].qty == 1);
        CHECK(h.lots()[1].entry_incarnation == b.incarnation && h.lots()[1].qty == 1);
    }, 2);
}

void equal_replacement_ranks_last() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto a = ranked(tx(1, "A"), true);
        const auto first = h.submit(a);
        REQUIRE(first.handle);
        auto b = ranked(tx(1, "B"), true);
        put(h, b);
        a.comment = "amended";
        const auto next = h.replace(*first.handle, a);
        REQUIRE(next.successor);
        CHECK(*next.successor != *first.handle);
    };
    auto setup = spec("equal-replacement");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The successor takes its own place in the fill queue.
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "B");
    CHECK(fills[1].request().label == "A" && fills[1].request().comment == "amended");
}

void different_close_operations() {
    at_close([](Host& h) {
        apply(h, put(h, tx(2)));
        const auto cut = put(h, reduce(1));
        const auto changed = h.replace(cut, flat());
        REQUIRE(changed.successor);
        CHECK(h.native_working_request(put(h, tx(1))));
    });
}

void replacement_asks_again() {
    at_close([](Host& h) {
        const auto a = working_across_cancel(h, tx(1, "A"));
        apply(h, put(h, tx(1, "B")));
        REQUIRE(h.native_working_request(a));
        const auto replacement = h.replace(a, tx(1, "A"));
        // B filled the only place. The successor faces that book at execution.
        REQUIRE(replacement.status == no::ReplaceStatus::Replaced && replacement.successor);
        CHECK(!replacement.reason && !h.native_working_request(a));
        REQUIRE(h.native_working_request(*replacement.successor));
        const auto replaced = events<no::ReplacedEvent>(h);
        REQUIRE(replaced.size() == 1);
        CHECK(replaced.front().predecessor() == a && replaced.front().ordinal == replacement.event_ordinal);
        CHECK(replaced.front().successor() == *replacement.successor);
        const auto result = h.execute_current(command(*replacement.successor));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        lot_refusal(std::get<no::MatchRejectedEvent>(result), "A");
    });
}

struct BucketHost final : KernelHost {
    std::optional<bool> next;
    void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext&) override {
        if (next) return;
        put(*this, cash_buy(150));
        next = native_working_request(put(*this, tx(1))).has_value();
    }
};

bool bucket_admission(double second, const NativeFxCurve& curve) {
    BucketHost host;
    auto setup = spec("bucket-admission");
    setup.script_tf = "5";
    setup.max_open_lots = 1;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    NativeTimeframeSubscription subscription;
    subscription.tf = "2";
    setup.subscriptions.push_back(subscription);
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    REQUIRE(host.configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {second, second, second, second, 1, T + 60000}};
    host.run(bars, 2, "1", "5", false, 4, MagnifierDistribution::ENDPOINTS);
    REQUIRE(host.last_error().empty() && host.native_state().kind == NativeLifecycleKind::Completed);
    REQUIRE(host.next);
    return *host.next;
}

void bucket_quote() {
    // The subscription supplies no price for the cash order.
    CHECK(bucket_admission(200, {}));
}

void bucket_opening_rate() {
    // The rate alone cannot size the cash order.
    CHECK(bucket_admission(100, NativeFxCurve{{T, T + 30000}, {1, 2}}));
}

struct TermsBook final : KernelHost {
    std::function<no::ExecutionTerms(const NativeExecutionTermsFacts&)> answer;
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            return answer(facts);
        return Host::resolve_execution_terms(facts);
    }
};

void one_close(TermsBook& host, NativeRunSpec setup) {
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100});
    completed(host);
    REQUIRE(host.calculations == 1);
}

no::Request host_buy() {
    return {no::HostSized{no::HostSizedKind::Open, no::Side::Long}, "add", ""};
}

void equal_host_correction() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1};
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto entry = host_buy();
        entry.group = no::Member{7, 1, no::GroupEffect::Cancel};
        const auto first = put(h, entry);
        const auto changed = h.replace(first, entry);
        REQUIRE(changed.successor && *changed.successor != first);
        const auto b = put(h, tx(1, "B"));
        CHECK(h.native_working_request(*changed.successor) && h.native_working_request(b));
    };
    auto setup = spec("equal-host-correction");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    REQUIRE(host.lots().size() == 2);
    CHECK(host.lots()[0].entry_id == "add" && host.lots()[1].entry_id == "B");
    CHECK(host.lots()[0].qty == 1 && host.lots()[1].qty == 1);
}

void same_side_scope() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, facts.scope_exposure_units};
    };
    host.calculation = [](Host& h) {
        apply(h, put(h, tx(1)));
        const auto sized = put(h, host_buy());
        CHECK(h.native_working_request(put(h, tx(1))));
        const auto actual = apply(h, sized);
        CHECK(actual.opened_units == 1 && h.physical_position().lot_count == 2);
    };
    auto setup = spec("same-side-scope");
    setup.max_open_lots = 2;
    one_close(host, setup);
}

void settled_fills_use_the_run_trigger() {
    struct SettlingHost final : Host {
        int fill_calculations = 0;

        void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                                   NativeCalculationReason reason,
                                   const no::ExecutionAppliedEvent* cause) override {
            if (reason == NativeCalculationReason::BarClose) {
                on_native_bar(bar, context);
                return;
            }
            CHECK(reason == NativeCalculationReason::OrderFill);
            CHECK(cause && !notified.empty() && cause->ordinal == notified.back());
            const int index = fill_calculations++;
            CHECK(context.coordinate.interval_index == index);
            CHECK(bar.timestamp == T + index * 60'000);
            CHECK(context.coordinate.effective_time_ms == T + (index + 1) * 60'000);
            CHECK(physical_position().signed_units == index + 1);
        }
    };

    for (const auto trigger : {NativeCalculationTrigger::BarCloseAndFills,
                               NativeCalculationTrigger::BarClose}) {
        SettlingHost host;
        const bool on_fills = trigger == NativeCalculationTrigger::BarCloseAndFills;
        host.calculation = [&](Host& h) {
            auto& consumer = NativeExecutionConsumer::bound(h);
            auto definition = std::make_shared<no::RequestDefinition>();
            const auto id = static_cast<std::uint64_t>(h.calculations);
            definition->handle = {consumer.request_core().identity(), id};
            definition->request = tx(1, "literal");
            no::ExecutionAppliedEvent event;
            event.definition = definition;
            event.cursor.point = h.current_execution_point()->decision.coordinate;
            event.cycle_before = h.cycle();
            h.seed(1, 100, id);
            event.cycle_after = h.cycle();
            event.opened_lot_incarnation = id;
            event.raw_price = event.resolved_price = 100;
            event.opened_units = event.filled_working = 1;
            consumer.publish_settled_execution(h, event, 1);
            // When enabled, the fill calculation precedes the return to the host.
            CHECK(host.fill_calculations == (on_fills ? h.calculations : 0));
        };
        auto setup = spec("settled-fills");
        setup.calculation = trigger;
        setup.max_open_lots = 2;
        run(host, setup, {100, 100});
        if (!host.last_error().empty() || host.native_state().kind != NativeLifecycleKind::Completed
            || host.calculations != 2 || host.notified.size() != 2) {
            std::cerr << scenario << " NOT COMPARED: expected a completed run without error, "
                      << "2 closes and 2 notifications; got state "
                      << static_cast<int>(host.native_state().kind) << ", error '" << host.last_error()
                      << "', " << host.calculations << " closes and " << host.notified.size()
                      << " notifications\n";
            ++failures;
            return;
        }
        CHECK(host.fill_calculations == (on_fills ? 2 : 0));
    }
}

// The notice of a fill that the host settles inside its calculation is about
// another point. The calculation still reads its own, during the notice too.
void a_settled_fill_leaves_the_calculation_its_context() {
    struct SettlingHost final : Host {
        const NativeDecisionContext* context = nullptr;

        void on_native_bar(const Bar& bar, const NativeDecisionContext& presented) override {
            context = &presented;
            Host::on_native_bar(bar, presented);
        }
    } host;
    // Every field, and the padding between them.
    std::array<unsigned char, sizeof(NativeDecisionContext)> before{};
    const auto unmoved = [&] {
        return std::memcmp(host.context, before.data(), before.size()) == 0;
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        CHECK(h.current_execution_point()->decision.coordinate.path_phase == NativePathPhase::Low);
        CHECK(unmoved());
    };
    host.calculation = [&](Host& h) {
        std::memcpy(before.data(), host.context, before.size());
        CHECK(host.context->coordinate.path_phase == NativePathPhase::None);
        auto& consumer = NativeExecutionConsumer::bound(h);
        auto definition = std::make_shared<no::RequestDefinition>();
        definition->handle = {consumer.request_core().identity(), 1};
        definition->request = tx(1, "literal");
        no::ExecutionAppliedEvent event;
        event.definition = definition;
        event.cursor.point = host.context->coordinate;
        event.cursor.point.path_phase = NativePathPhase::Low;
        event.cycle_before = h.cycle();
        h.seed(1, 100, 1);
        event.cycle_after = h.cycle();
        event.opened_lot_incarnation = 1;
        event.raw_price = event.resolved_price = 100;
        event.opened_units = event.filled_working = 1;
        consumer.publish_settled_execution(h, event, 1);
        CHECK(unmoved());
    };
    run(host, spec("settled-fill-context"), {100});
    REQUIRE(host.last_error().empty() && host.native_state().kind == NativeLifecycleKind::Completed);
    REQUIRE(host.calculations == 1 && host.notified.size() == 1);
}

void nested_flatten() {
    Host host;
    host.notification = [](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label == "published") apply(h, put(h, flat()));
    };
    host.calculation = [](Host& h) {
        // Keep the cash request deferred until its own turn.
        put(h, cash_buy(50, no::SizeTime::AtMatch));
        auto& consumer = NativeExecutionConsumer::bound(h);
        auto definition = std::make_shared<no::RequestDefinition>();
        definition->handle = {consumer.request_core().identity(), 100};
        definition->request = tx(1, "published");
        h.seed(1, 100, definition->handle.incarnation);
        no::ExecutionAppliedEvent event;
        event.definition = definition;
        event.cursor.point = h.current_execution_point()->decision.coordinate;
        event.opened_lot_incarnation = definition->handle.incarnation;
        event.cycle_after = h.cycle();
        event.raw_price = event.resolved_price = 100;
        event.opened_units = event.filled_working = 1;
        consumer.publish_settled_execution(h, event, 1);
        // The callback flattened the published lot.
        REQUIRE(h.physical_position().lot_count == 0);
        CHECK(h.native_working_request(put(h, tx(1))));
    };
    auto setup = spec("nested-flatten");
    setup.quantity_grid = 1;
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100});
    REQUIRE(host.last_error().empty() && host.native_state().kind == NativeLifecycleKind::Completed);
    REQUIRE(host.calculations == 1);
}

void cohort_owns_younger_lot() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 1};
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(2)));
        const auto younger = put(h, tx(1));
        const auto cohort = h.cohort_open();
        h.cohort_add(cohort, younger);
        apply(h, younger);
        no::Request cut{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "cut", ""};
        cut.owner = no::BindCohort{cohort};
        put(h, cut);
        expect_acceptance(h, tx(1));
    };
    auto setup = spec("younger-lot");
    setup.max_open_lots = 2;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 4);
    CHECK(fills[2].request().label == "cut" && fills[2].closed_units == 1);
    CHECK(fills[3].opened_units == 1 && host.lots().size() == 2);
}

void queued_terms() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        no::ExecutionTerms terms;
        terms.resolved_price = facts.default_resolved_price;
        if (facts.driver_class == no::DriverEligibilityClass::ConfirmedOpen
            && facts.cursor.point.path_phase == NativePathPhase::Open) terms.units = 1;
        return terms;
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, host_buy());
        put(h, tx(1, "B"));
    };
    auto setup = spec("queued-terms");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.max_open_lots = 1;
    run(host, setup, {100, 100});
    completed(host);
    CHECK(host.physical_position().lot_count == 1);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().request().label == "add" && fills.front().opened_units == 1);
    CHECK(fills.back().cursor.point.path_phase == NativePathPhase::Open);
    only_lot_refusal(host, "B");
}

NativeRunSpec one_slot() {
    auto setup = spec("one-slot");
    setup.max_open_lots = 1;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

void a_cheaper_open_gives_cash_the_only_place() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, cash_buy(50, no::SizeTime::AtMatch));
        put(h, tx(1, "B"));
    };
    run(host, one_slot(), {100, 50});
    completed(host);
    // The cash buys one whole unit at the open, before B can take the place.
    only_fill(host, "cash", 50);
    only_lot_refusal(host, "B");
}

void a_dearer_open_leaves_the_cash_below_one_step() {
    for (double cash : {50.0, 100.0}) {
        Host host;
        host.calculation = [cash](Host& h) {
            if (h.calculations != 1) return;
            put(h, cash_buy(cash, no::SizeTime::AtMatch));
            expect_acceptance(h, tx(1, "B"));
        };
        run(host, one_slot(), {cash, 2 * cash});
        completed(host);
        // Half a unit at the open leaves the place for B.
        only_fill(host, "B", 2 * cash);
        const auto rejected = events<no::MatchRejectedEvent>(host);
        REQUIRE(rejected.size() == 1);
        CHECK(rejected.front().request().label == "cash");
        CHECK(rejected.front().reason == no::MatchRejectReason::TermsUnresolved);
    }
}

void the_lot_limit_follows_match_order_after_replacement() {
    struct Row {
        std::uint64_t limit;
        std::vector<std::string> fills;
        std::vector<std::string> refusals;
    };
    const Row rows[] = {
        {1, {"peer"}, {"submitted", "successor"}},
        {2, {"peer", "submitted"}, {"successor"}},
        {3, {"peer", "submitted", "successor"}, {}},
    };
    for (auto request : {tx(1), cash_buy(100), host_buy()}) {
        // Only a quantity frozen at acceptance faces the full book now.
        const bool frozen = std::holds_alternative<no::Sized>(request.intent);
        TermsBook seeded;
        seeded.answer = [](const NativeExecutionTermsFacts& facts) {
            return no::ExecutionTerms{facts.default_resolved_price, 1.0, no::OpeningShape::Transact};
        };
        no::RequestHandle original, child;
        seeded.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            original = working_across_cancel(h, tx(1, "original"));
            working_across_cancel(h, tx(1, "peer"));
            auto exit = reduce(1);
            exit.owner = no::WaitForApplied{original};
            exit.trigger = no::Limit{120};
            child = put(h, exit);
            const auto seed = apply(h, put(h, tx(1, "seed")));
            REQUIRE(h.physical_position().lot_count == 1);
            request.label = "submitted";
            const auto placed = h.submit(request);
            request.label = "successor";
            const auto changed = h.replace(original, request);
            const auto history = h.native_events(seed.ordinal);
            REQUIRE(history.size() == (frozen ? 2u : 3u) && history[0].command && history[1].command);
            CHECK(history[0].ordinal == placed.event_ordinal && history[1].ordinal == changed.event_ordinal);
            if (!frozen) {
                REQUIRE(placed.status == no::SubmitStatus::Accepted && placed.handle && !placed.reason);
                REQUIRE(changed.status == no::ReplaceStatus::Replaced && changed.successor && !changed.reason);
                CHECK(std::holds_alternative<no::AcceptedEvent>(*history[0].command));
                CHECK(std::holds_alternative<no::ReplacedEvent>(*history[1].command));
                REQUIRE(history[2].command);
                const auto* ended = std::get_if<no::CancelledEvent>(&*history[2].command);
                CHECK(ended && ended->handle() == child && ended->reason == no::CancelReason::OwnerGone);
                CHECK(!h.native_working_request(original) && !h.native_working_request(child));
                return;
            }
            constexpr auto reason = no::RequestRejectReason::PlacementAdmission;
            CHECK(placed.status == no::SubmitStatus::Rejected && !placed.handle && placed.reason == reason);
            CHECK(changed.status == no::ReplaceStatus::ReplaceRejected && !changed.successor
                  && changed.reason == reason);
            const auto* first = std::get_if<no::RejectedEvent>(&*history[0].command);
            const auto* second = std::get_if<no::ReplaceRejectedEvent>(&*history[1].command);
            CHECK(first && first->reason == reason && first->request.label == "submitted");
            CHECK(second && second->reason == reason && second->target() == original
                  && second->attempted.label == "successor");
            CHECK(h.native_working_request(original) && h.native_working_request(child));
        };
        run(seeded, one_slot(), {100, 100});
        completed(seeded);
        const auto fills = events<no::ExecutionAppliedEvent>(seeded);
        REQUIRE(fills.size() == 1);
        CHECK(fills[0].request().label == "seed" && fills[0].opened_units == 1);
        const auto rejected = events<no::MatchRejectedEvent>(seeded);
        REQUIRE(rejected.size() == (frozen ? 2u : 3u));
        if (frozen) {
            CHECK(rejected[0].handle() == original);
            lot_refusal(rejected[0], "original");
            lot_refusal(rejected[1], "peer");
        } else {
            lot_refusal(rejected[0], "peer");
            lot_refusal(rejected[1], "submitted");
            lot_refusal(rejected[2], "successor");
        }
        CHECK(accounts(seeded) == 1);
        CHECK(events<no::ArmedEvent>(seeded).empty());

        for (const auto& row : rows) {
            TermsBook host;
            host.answer = seeded.answer;
            no::RequestHandle original, child;
            host.calculation = [&](Host& h) {
                if (h.calculations != 1) return;
                request.label = "original";
                original = put(h, request);
                expect_acceptance(h, tx(1, "peer"));
                auto exit = reduce(1);
                exit.owner = no::WaitForApplied{original};
                exit.trigger = no::Limit{120};
                child = put(h, exit);
                REQUIRE(h.physical_position().lot_count == 0);
                const auto before = events<no::AcceptedEvent>(h).back().ordinal;

                request.label = "submitted";
                const auto placed = h.submit(request);
                request.label = "successor";
                const auto changed = h.replace(original, request);
                CHECK(placed.status == no::SubmitStatus::Accepted && changed.status == no::ReplaceStatus::Replaced);
                // Compare every event of both calls before the next driver point.
                const auto history = h.native_events(before);
                REQUIRE(history.size() == 3);
                REQUIRE(history[0].command && history[1].command);
                CHECK(history[0].ordinal == placed.event_ordinal);
                CHECK(history[1].ordinal == changed.event_ordinal);
                REQUIRE(placed.handle && !placed.reason);
                const auto* first = std::get_if<no::AcceptedEvent>(&*history[0].command);
                CHECK(first && first->handle() == *placed.handle && first->request().label == "submitted");
                REQUIRE(changed.successor && !changed.reason);
                const auto* second = std::get_if<no::ReplacedEvent>(&*history[1].command);
                CHECK(second && second->predecessor() == original && second->successor() == *changed.successor
                      && second->successor_request().label == "successor");
                REQUIRE(history[2].command);
                const auto* ended = std::get_if<no::CancelledEvent>(&*history[2].command);
                CHECK(ended && ended->handle() == child && ended->reason == no::CancelReason::OwnerGone);
                CHECK(!h.native_working_request(original) && !h.native_working_request(child));
            };
            auto setup = one_slot();
            setup.max_open_lots = row.limit;
            run(host, setup, {100, 100});
            completed(host);
            const auto fills = events<no::ExecutionAppliedEvent>(host);
            REQUIRE(fills.size() == row.fills.size());
            for (std::size_t i = 0; i < fills.size(); ++i)
                CHECK(fills[i].request().label == row.fills[i] && fills[i].opened_units == 1);
            CHECK(accounts(host) == row.fills.size());
            const auto refused = events<no::MatchRejectedEvent>(host);
            REQUIRE(refused.size() == row.refusals.size());
            for (std::size_t i = 0; i < refused.size(); ++i)
                lot_refusal(refused[i], row.refusals[i].c_str());
            CHECK(events<no::ArmedEvent>(host).empty());
        }
    }
}

void sizing_clock_with_and_without_limit() {
    for (const auto cap : {0, 10}) {
        KernelHost host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) put(h, cash_buy(200));
        };
        auto setup = one_slot();
        if (cap) setup.max_open_lots = cap;
        else setup.max_open_lots.reset();
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        REQUIRE(host.configure_native_fx_curve({{T, T + 30000}, {1, 2}}).status
                == NativeSetupStatus::Applied);
        const Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 110, 100, 110, 1, T + 60000}};
        host.run(bars, 2);
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        // Freeze 200 / (100 * 2) = 1 at acceptance with either lot limit.
        // The next bar adds (110 - 100) * 1 * 2 = 20.
        // expectation corrected: 2 and 10040 -> 1 and 10020, because "the close and the closing
        // calculation have the time of the next open" (docs/pages/native-engine.md), and the
        // step to 2 is before it.
        CHECK(fills.size() == 1 && fills.front().opened_units == 1
              && host.native_marked_equity(110) == 10020);
    }
}

void input_is_not_a_sizing_point() {
    struct Input final : KernelHost {
        void on_native_input(const Bar&, const NativeInputContext& input) override {
            if (!input.input_index) put(*this, cash_buy(150));
        }
    } host;
    run(host, one_slot(), {100, 100, 100});
    completed(host);
    // Outside a decision point the signal has no price to freeze.
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
}

void match_owns_answer() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        const double units = facts.cursor.point.path_phase == NativePathPhase::Open ? 2 : 1;
        return no::ExecutionTerms{facts.default_resolved_price, units};
    };
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, host_buy());
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The host answers at the matching point.
    CHECK(fills.size() == 1 && fills[0].opened_units == 2 && host.native_marked_equity(110) == 10020);
}

void changed_opening_funds() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto first = put(h, tx(101, "A"));
        CHECK(h.native_working_request(first));
        put(h, tx(1, "B"));
    };
    auto setup = one_slot();
    setup.initial_margin_fraction = 1;
    // expectation corrected: 99 -> 100 at the call, because a stated size is
    // asked for its money at the fill only (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0). At the open 101 * 50 = 5050 fits.
    run(host, setup, {100, 50});
    completed(host);
    // Both are affordable, but the first takes the only place.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].request().label == "A" && fills[0].opened_units == 101);
    CHECK(fills[0].resolved_price == 50);
    only_lot_refusal(host, "B");
}

void crossing_sale_at_gap() {
    for (const auto cap : {0, 1}) {
        KernelHost host;
        host.calculation = [](Host& h) {
            if (h.calculations != 1) return;
            apply(h, put(h, tx(1)));
            put(h, tx(-3));
        };
        auto setup = one_slot();
        if (!cap) setup.max_open_lots.reset();
        // expectation corrected: 200 -> 150, because the sale is asked for its
        // money at the gap only (docs/pages/native-engine.md, "Opening
        // admission", and 1.16.0): two short units need 2 * 50 = 100.
        setup.initial_capital = 150;
        setup.initial_margin_fraction = 1;
        run(host, setup, {100, 50});
        completed(host);
        // expectation corrected: 150 -> 100, because the long loses 50 from 150.
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 2);
        CHECK(fills.back().closed_units == 1 && fills.back().opened_units == -2);
        CHECK(host.balance() == 100 && host.physical_position().signed_units == -2);
    }
}

void filled_units_set_the_cost() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(1, "A"));
        const auto second = put(h, tx(1, "B"));
        CHECK(h.native_working_request(second));
    };
    auto setup = one_slot();
    setup.max_open_lots = 2;
    setup.initial_capital = 100;
    setup.initial_margin_fraction = 1;
    run(host, setup, {100, 50});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The second is asked for both units at the open: 2 * 50 fits 100.
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].resolved_price == 50 && fills[1].resolved_price == 50);
    CHECK(host.physical_position().signed_units == 2);
}

void retain_funded_order() {
    KernelHost host;
    host.calculation = [](Host& h) {
        const auto first = h.submit(tx(1));
        REQUIRE(first.handle);
        const auto changed = h.replace(*first.handle, cash_buy(10100));
        // A rejected replacement leaves the funded order working.
        CHECK(changed.status == no::ReplaceStatus::ReplaceRejected);
        REQUIRE(h.native_working_request(*first.handle));
        CHECK(apply(h, *first.handle).opened_units == 1);
    };
    auto setup = one_slot();
    setup.initial_margin_fraction = 1;
    run(host, setup, {100});
    completed(host);
}

void size_from_the_signal() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1)));
        no::Sized amount{no::Side::Long, no::EquityFraction{1}, no::SizeTime::AtAcceptance};
        amount.price = no::SizePrice::Signal;
        put(h, {amount, "add", "", no::Limit{50}});
    };
    auto setup = one_slot();
    setup.initial_capital = 1000;
    setup.max_open_lots = 2;
    run(host, setup, {100, 50});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // Mark equity at the call, then divide by the price of the call: 1000 / 100.
    // expectation corrected: 20 -> 10, because the limit plays no part in the size
    // (docs/pages/native-engine.md, "The sizing price", and 1.16.0).
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().opened_units == 10 && fills.back().resolved_price == 50);
}

void zero_then_one() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price,
                                  facts.cursor.point.path_phase == NativePathPhase::Open ? 1.0 : 0.0};
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, host_buy());
        put(h, tx(1, "B"));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    only_fill(host, "add", 100);
    only_lot_refusal(host, "B");
}

struct DeclineFirst : Host {
    mutable std::vector<std::string> attempts;
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        attempts.push_back(view.definition->request.label);
        return attempts.size() == 1
            ? NativePrecommitVerdict::Refuse : NativePrecommitVerdict::Admit;
    }
};

void a_veto_leaves_room_for_the_peer() {
    DeclineFirst host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(1, "A"));
        expect_acceptance(h, tx(1, "B"));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    CHECK((host.attempts == std::vector<std::string>{"A", "B"}));
    CHECK(rejected.size() == 1 && rejected[0].reason == no::MatchRejectReason::HostPrecommit
          && rejected[0].request().label == "A");
    only_fill(host, "B", 100);
}

void a_sale_frees_the_place_for_a_cash_limit() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1, "seed")));
        put(h, {no::Transact{-1}, "sale", "", no::Limit{110}});
        auto buy = cash_buy(90, no::SizeTime::AtMatch);
        buy.trigger = no::Limit{90};
        put(h, buy);
    };
    run(host, one_slot(), {100, 110, 90});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].request().label == "sale" && fills[1].resolved_price == 110
          && fills[1].closed_units == 1);
    CHECK(fills[2].request().label == "cash" && fills[2].resolved_price == 90
          && fills[2].opened_units == 1);
    CHECK(host.physical_position().lot_count == 1);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
}

void the_peer_survives_an_immediate_veto() {
    DeclineFirst host;
    host.calculation = [&host](Host& h) {
        if (h.calculations != 1) return;
        const auto a = put(h, tx(1, "A"));
        const auto b = expect_acceptance(h, tx(1, "B"));
        // A preview does not ask the host to commit.
        REQUIRE(h.native_working_request(a));
        CHECK(h.inspect_current_execution(command(a)).settlement_readiness == ex::Status::Applied);
        CHECK(host.attempts.empty());
        const auto result = h.execute_current(command(a));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        CHECK(host.attempts.size() == 1 && host.attempts.front() == "A");
        CHECK(h.native_working_requests().size() == 1 && h.native_working_request(b));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    CHECK((host.attempts == std::vector<std::string>{"A", "B"}));
    CHECK(rejected.size() == 1 && rejected[0].reason == no::MatchRejectReason::HostPrecommit
          && rejected[0].request().label == "A");
    only_fill(host, "B", 100);
    CHECK(host.physical_position().signed_units == 1);
}

struct DeclineCut : Host {
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        return view.inspected_closed_units > 0 ? NativePrecommitVerdict::Refuse
                                               : NativePrecommitVerdict::Admit;
    }
};

no::RequestHandle queue_cut_then_entry(Host& h) {
    apply(h, put(h, tx(1, "seed")));
    put(h, ranked(reduce(1), false));
    return put(h, ranked(tx(1, "B"), true));
}

void pending_cut_keeps_the_seed() {
    DeclineCut host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) queue_cut_then_entry(h);
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // B reaches the full book before the host vetoes the close.
    CHECK(events<no::RejectedEvent>(host).empty());
    REQUIRE(rejected.size() == 2);
    lot_refusal(rejected[0], "B");
    CHECK(rejected[1].reason == no::MatchRejectReason::HostPrecommit
          && rejected[1].request().label == "close");
    REQUIRE(fills.size() == 1 && fills.front().request().label == "seed");
    CHECK(host.physical_position().signed_units == 1 && host.rows().empty());
}

void immediate_entry_after_a_pending_cut() {
    DeclineCut host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto b = queue_cut_then_entry(h);
        const auto result = h.execute_current(command(b));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        lot_refusal(std::get<no::MatchRejectedEvent>(result), "B");
        CHECK(h.native_working_requests().size() == 1);
        CHECK(accounts(h) == 1);
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    // The close is still subject to the host's veto.
    REQUIRE(rejected.size() == 2);
    CHECK(rejected[1].reason == no::MatchRejectReason::HostPrecommit
          && rejected[1].request().label == "close"
          && host.physical_position().signed_units == 1 && host.rows().empty());
}

void flatten_inspects_only_the_seed() {
    struct LimitClose final : Host {
        NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
            return view.inspected_closed_units > 1 ? NativePrecommitVerdict::Refuse
                                                   : NativePrecommitVerdict::Admit;
        }
    } host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1, "seed")));
        put(h, ranked(flat(), false));
        put(h, ranked(tx(1, "B"), true));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The refused buy leaves one lot for the host to close.
    CHECK(events<no::RejectedEvent>(host).empty());
    only_lot_refusal(host, "B");
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].request().label == "close" && fills[1].closed_units == 1);
    CHECK(host.rows().size() == 1 && host.physical_position().signed_units == 0);
}

void priced_size(no::SizeTime time, double expected) {
    KernelHost host;
    host.calculation = [time](Host& h) {
        if (h.calculations != 1) return;
        put(h, resting_buy());
        auto cash = cash_buy(180, time);
        cash.trigger = no::Limit{90};
        put(h, cash);
    };
    run(host, one_slot(), {100, 60});
    completed(host);
    // The call gives a signal price of 100, the match a price of 60.
    // expectation corrected: 2 -> 1 for the size fixed at the call, because the limit of 90 plays no
    // part in it (docs/pages/native-engine.md, "The sizing price", and 1.16.0).
    only_fill(host, "rest", 60);
    // expectation corrected: 0 -> 1 for a frozen size, because the host has the last word on its
    // units at the fill (docs/pages/native-engine.md, "Sizing without a host override", and 1.16.0).
    const auto terms = events<no::TermsResolvedEvent>(host);
    REQUIRE(terms.size() == 1);
    CHECK(terms[0].request().label == "cash" && terms[0].input.terms.units == expected);
    CHECK(terms[0].input.default_resolved_price == 60);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    REQUIRE(rejected.size() == 1);
    lot_refusal(rejected.front(), "cash");
    const auto* units = std::get_if<no::RemainingProjectionUnits>(&rejected.front().remaining);
    CHECK(units && units->q == expected);
    CHECK(rejected.front().cursor.point.ordinal == fills.front().cursor.point.ordinal);
}

void match_measures_scope() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(4)));
        put(h, ranked(tx(2, "B"), true));
        put(h, ranked({no::Reduce{no::ScopeFraction{0.5, no::ScopeClaim::Gross, no::ScopeBasis::AtMatch}},
                       "half", ""}, false));
        put(h, ranked(tx(2, "C"), true));
    };
    auto setup = one_slot();
    setup.max_open_lots = 3;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // At the match both adds are already in the scope.
    CHECK(fills.size() == 4 && fills.back().closed_units == 4 && host.physical_position().signed_units == 4);
}

void input_accepts_zero_price() {
    struct Input final : KernelHost {
        void on_native_input(const Bar&, const NativeInputContext& input) override {
            if (input.input_index) return;
            put(*this, tx(1, "A"));
            expect_acceptance(*this, tx(1, "B"));
        }
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto answer = Host::resolve_execution_terms(facts);
            if (facts.definition->request.label == "A") answer.resolved_price = 0;
            return answer;
        }
    } host;
    run(host, one_slot(), {100, 100, 100});
    completed(host);
    // The request states the size, so the host may supply zero as its price.
    only_fill(host, "A", 0);
    CHECK(events<no::MatchRejectedEvent>(host).size() == 1);
}

void deferred_does_not_disable_limits() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, cash_buy(50, no::SizeTime::AtMatch));
        put(h, resting_buy());
        put(h, {no::Transact{1}, "second", "", no::Limit{90}});
    };
    run(host, one_slot(), {100, 90});
    completed(host);
    only_fill(host, "rest", 90);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 2);
    CHECK(rejected[0].request().label == "cash"
          && rejected[0].reason == no::MatchRejectReason::TermsUnresolved);
    lot_refusal(rejected[1], "second");
}

void resting_after_flatten() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            put(h, cash_buy(100, no::SizeTime::AtMatch));
            expect_acceptance(h, {no::Transact{1}, "B", "", no::Limit{40}});
        }
        if (h.calculations == 2) put(h, flat());
    };
    run(host, one_slot(), {100, 50, 50, 40});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The flatten releases the place before the limit is reached.
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].request().label == "cash" && fills[0].opened_units == 2);
    CHECK(fills[1].closed_units == 2);
    CHECK(fills[2].request().label == "B" && fills[2].resolved_price == 40);
    CHECK(host.lots().size() == 1);
}

void queued_cut_at_zero() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1, "A")));
        put(h, ranked(reduce(1), false));
        put(h, ranked(tx(1, "B"), true));
    };
    auto setup = one_slot();
    setup.slippage_ticks = 1;
    setup.price_tick = 1;
    run(host, setup, {1, 1});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // The stated reduction can fill at zero.
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].request().label == "A" && fills[0].resolved_price == 2);
    CHECK(fills[1].closed_units == 1 && fills[1].resolved_price == 0);
    CHECK(host.lots().empty());
    CHECK(events<no::RejectedEvent>(host).empty());
    only_lot_refusal(host, "B");
}

void explicit_sale_at_the_open() {
    for (const auto price : {1.0, 3.0}) {
        KernelHost host;
        host.calculation = [](Host& h) {
            if (h.calculations != 1) return;
            const auto order = put(h, tx(-1));
            CHECK(h.native_working_request(order));
        };
        auto setup = one_slot();
        setup.slippage_ticks = 1;
        setup.price_tick = 1;
        run(host, setup, {1, price});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        // The stated sale can fill even when slippage takes the price to zero.
        REQUIRE(fills.size() == 1);
        CHECK(fills.front().opened_units == -1 && fills.front().resolved_price == price - 1);
    }
}

void calculation_is_not_the_open() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        no::ExecutionTerms terms;
        terms.resolved_price = facts.default_resolved_price;
        const auto& point = facts.cursor.point;
        if (point.provenance == NativePriceProvenance::Calculation
            && point.path_phase == NativePathPhase::None && point.effective_time_ms == T)
            terms.units = 1;
        return terms;
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, host_buy());
        put(h, tx(1, "B"));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    // The open did not supply a size for the first order.
    only_fill(host, "B", 100);
}

void partial_amounts_share_a_budget() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        const double answer = facts.cursor.point.path_phase == NativePathPhase::Open ? 0 : 2;
        return no::ExecutionTerms{facts.default_resolved_price, answer};
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto buy = host_buy();
        put(h, buy);
        const auto b = put(h, tx(1, "B"));
        CHECK(h.native_working_request(b));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    only_fill(host, "B", 100);
    struct Slices final : Host {
        mutable std::vector<std::string> attempts;
        NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
            attempts.push_back(view.definition->request.label);
            return NativePrecommitVerdict::Admit;
        }
    } explicit_host;
    explicit_host.calculation = [](Host& h) {
        if (h.calculations <= 2) put(h, tx(1, "A"));
        if (h.calculations == 1) expect_acceptance(h, tx(1, "B"));
    };
    run(explicit_host, one_slot(), {100, 100, 100});
    completed(explicit_host);
    const auto actual = events<no::ExecutionAppliedEvent>(explicit_host);
    // B and the next A both face the lot opened by the first A.
    REQUIRE(actual.size() == 1);
    CHECK(actual[0].request().label == "A" && actual[0].opened_units == 1);
    // expectation corrected: A -> A, B, A, because "The run's own limits come after
    // the host" (docs/pages/native-engine.md, "Terms, reversal, precommit, FX curve").
    CHECK((explicit_host.attempts == std::vector<std::string>{"A", "B", "A"}));
    const auto refused = events<no::MatchRejectedEvent>(explicit_host);
    REQUIRE(refused.size() == 2);
    lot_refusal(refused[0], "B");
    lot_refusal(refused[1], "A");
    CHECK(refused[1].cursor.point.ordinal > actual[0].cursor.point.ordinal);
}

void full_budget_close() {
    at_close([](Host& h) {
        apply(h, put(h, tx(1)));
        auto cut = reduce(1);
        put(h, cut);
        CHECK(h.native_working_request(put(h, tx(1))));
    });
}

void preview_leaves_admission_to_execution() {
    Host host;
    host.calculation = [](Host& h) {
        const auto a = working_across_cancel(h, tx(1, "A"));
        const auto b = put(h, tx(1, "B"));
        apply(h, a);
        REQUIRE(h.lots().size() == 1 && h.native_working_request(b));
        const auto preview = h.inspect_current_execution(command(b));
        CHECK(!preview.refusal && !preview.terms_rejection && preview.settlement_readiness == ex::Status::Applied);
    };
    run(host, one_slot(), {100});
    completed(host);
}

void immediate_before_deferred() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        no::ExecutionTerms terms;
        terms.resolved_price = facts.default_resolved_price;
        if (facts.driver_class == no::DriverEligibilityClass::ConfirmedOpen
            && facts.cursor.point.path_phase == NativePathPhase::Open) terms.units = 1;
        return terms;
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, host_buy());
        apply(h, put(h, tx(1, "B")));
    };
    run(host, one_slot(), {100, 100});
    completed(host);
    only_fill(host, "B", 100);
    only_lot_refusal(host, "add");
}

void refused_opening_leaves_room() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto a = put(h, tx(101, "A"));
        CHECK(h.native_working_request(a));
        put(h, tx(1, "B"));
    };
    auto setup = spec("opening-funds");
    setup.initial_margin_fraction = 1;
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    // expectation corrected: 99 -> 100 at the call, because a stated size is
    // asked for its money at the fill only (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0). The larger order needs 10100 there.
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 1);
    CHECK(rejected[0].request().label == "A");
    CHECK(rejected[0].reason == no::MatchRejectReason::InitialMargin);
    CHECK(fills.size() == 1 && fills.front().request().label == "B");
}

void affordable_entry_reaches_liquidation() {
    struct Liquidations final : Host {
        int calls = 0;
        void on_native_margin_call(const no::MarginCallEvent&) override { ++calls; }
    } host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        // expectation corrected: refused at the call -> working, and refused at
        // its fill, because a stated size is asked for its money there
        // (docs/pages/native-engine.md, "Opening admission", and 1.16.0):
        // 21 * 100 / 2 exceeds 1000.
        put(h, tx(21, "A"));
        put(h, tx(20, "B"));
    };
    auto setup = spec("opening-liquidation");
    setup.initial_capital = 1000;
    setup.max_open_lots = 1;
    NativeMarginModel margin;
    margin.initial_long = margin.initial_short = 0.5;
    margin.maintenance_long = margin.maintenance_short = 0.375;
    margin.margin_call_multiple = 1.0e9;  // far above the book: the call flattens it
    setup.margin = margin;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 101, 75, 78, 1, T + 60000}};
    host.run(bars, 2);
    completed(host);
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().request().label == "A"
          && refused.front().reason == no::MatchRejectReason::InitialMargin);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2 && fills.front().request().label == "B");
    // expectation corrected: 80 / -400 / 600 -> 75 / -500 / 500, because 2.0.0 finds the
    // shortage at the bar's low and the call closes all 20 there: 20 * (75 - 100) = -500.
    CHECK(host.calls == 1 && fills.front().opened_units == 20 && fills.front().resolved_price == 100
          && fills.back().closed_units == 20 && fills.back().resolved_price == 75
          && host.net() == -500 && host.balance() == 500);
}

void untradeable_units() {
    at_close([](Host& h) {
        auto cash = cash_buy(50);
        std::get<no::Sized>(cash.intent).grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
        put(h, cash);
        // The off-grid amount cannot open a lot.
        CHECK(h.native_working_request(put(h, tx(1))));
    });
}

void rejected_shape(no::OpeningShape shape, no::Capacity capacity) {
    TermsBook host;
    host.answer = [shape](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, 2, shape};
    };
    host.calculation = [capacity](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1)));
        no::Request sell{no::HostSized{no::HostSizedKind::Open, no::Side::Short}, "sell", ""};
        sell.capacity = capacity;
        put(h, sell);
        expect_acceptance(h, tx(1));
    };
    auto setup = spec("refused-shape");
    setup.max_open_lots = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100});
    completed(host);
    REQUIRE(host.calculations == 2);
    const auto rejected = events<no::MatchRejectedEvent>(host);
    REQUIRE(rejected.size() == 2);
    CHECK(rejected[0].request().label == "sell" && rejected[0].reason == no::MatchRejectReason::InvalidTerms);
    lot_refusal(rejected[1], "open");
}

void equal_step_replacement() {
    TermsBook host;
    host.calculation = [](Host& h) {
        apply(h, put(h, tx(0.1)));
        const auto a = h.submit({no::ReverseTo{-0.2}, "A", ""});
        REQUIRE(a.handle);
        const auto changed = h.replace(*a.handle, tx(-0.3, "A"));
        REQUIRE(changed.successor && h.native_working_request(*changed.successor));
        // An equal correction adds no place.
        CHECK(h.native_working_request(put(h, tx(-0.1, "B"))));
    };
    auto setup = spec("same-steps");
    setup.max_open_lots = 2;
    setup.quantity_grid = 0.1;
    one_close(host, setup);
}

void continuous_boundary() {
    TermsBook host;
    host.calculation = [](Host& h) {
        apply(h, put(h, tx(1)));
        const auto cut = put(h, reduce(0.995));
        const auto buy = expect_acceptance(h, tx(1));
        const auto actual = apply(h, cut);
        // expectation corrected: 1 -> 0.995, because the close is charged
        // its request (derived from rule 7). The native tolerance absorbs
        // the residual in the trade, so the whole lot leaves (rule 15).
        CHECK(actual.closed_units == 0.995);
        CHECK(h.physical_position().lot_count == 0);
        CHECK(h.rows().size() == 1 && h.rows()[0].qty == 1);
        CHECK(apply(h, buy).opened_units == 1);
    };
    auto setup = spec("continuous-boundary");
    setup.quantity_tolerance = 0.01;
    setup.max_open_lots = 1;
    one_close(host, setup);
}

void pending_host_close() {
    TermsBook host;
    host.answer = [](const NativeExecutionTermsFacts& facts) {
        return no::ExecutionTerms{facts.default_resolved_price, facts.scope_exposure_units};
    };
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(1)));
        no::Request close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "cut", ""};
        put(h, ranked(close, false));
        expect_acceptance(h, ranked(tx(1), true));
    };
    run(host, one_slot(), {10, 10});
    completed(host);
    // The host supplies the close amount at the match.
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().closed_units == 1 && host.lots().empty());
    only_lot_refusal(host, "open");
}

void frozen_replacement_at_capacity() {
    at_close([](Host& h) {
        const auto first = working_across_cancel(h, tx(1));
        apply(h, put(h, tx(1)));
        // The original remains working but also faces the full book.
        const auto result = h.replace(first, cash_buy(100));
        CHECK(result.status == no::ReplaceStatus::ReplaceRejected && !result.successor);
        CHECK(result.reason == no::RequestRejectReason::PlacementAdmission);
        REQUIRE(h.native_working_request(first));
        const auto outcome = h.execute_current(command(first));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(outcome));
        lot_refusal(std::get<no::MatchRejectedEvent>(outcome), "open");
    });
}

void frozen_stop_size() {
    KernelHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto buy = cash_buy(22);
        buy.trigger = no::Stop{12};
        put(h, buy);
    };
    run(host, one_slot(), {10, 12});
    completed(host);
    // The price of the call sizes the order, not the stop it waits for: 22 / 10.
    // expectation corrected: 1 -> 2 (docs/pages/native-engine.md, "The sizing price", and 1.16.0).
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().opened_units == 2 && fills.front().resolved_price == 12);
}

}  // namespace

int main() {
    test("a ranked market sale precedes a purchase stop sent behind it", ranked_sale_before_a_younger_stop);
    test("an older margin sale precedes an unranked sale", [] { older_margin_order(20, tx(-20, "sell")); });
    test("same side markets take rank then age", market_rank_then_age);
    test("market ranks precede queue age across sides", market_rank_across_sides);
    {
        using order_machine::MarketRank;
        using order_machine::Side;
        test("orders bring their ranks: 0 before 1 at an opening",
             [] { ranks_on_the_orders(MarketRank{0, 1}, MarketRank{1, 0}, true, Side::Sell); });
        test("orders bring their ranks: 0 before 1 at any other price",
             [] { ranks_on_the_orders(MarketRank{0, 1}, MarketRank{1, 0}, false, Side::Buy); });
        test("without ranks the purchase precedes the older sale",
             [] { ranks_on_the_orders({}, {}, true, Side::Buy); });
        test("sent in a round for this point",
             [] { sent_in_the_middle_of_a_round(order_machine::From::ThisPoint, 2); });
        test("sent in a round for the next point",
             [] { sent_in_the_middle_of_a_round(order_machine::From::NextPoint, 1); });
    }
    test("an unranked sale precedes a younger purchase", market_age_across_sides);
    test("an older margin purchase precedes a ranked purchase", [] {
        older_margin_order(-20, ranked(tx(20, "buy"), true));
    });
    test("an older margin purchase precedes an unranked purchase", [] {
        older_margin_order(-20, tx(20, "buy"));
    });
    test("a larger cash replacement opens one lot", replaced_cash_buy);
    test("a market entry may change its sizing and group", market_correction_at_capacity);
    test("an equal host correction leaves room for a literal buy", equal_host_correction);
    test("a replaced close leaves both lots held", a_replaced_close_leaves_both_lots_held);
    test("the third market entry reaches a full book", third_entry_while_flat);
    test("the lot limit follows match order after replacement", the_lot_limit_follows_match_order_after_replacement);
    test("a close validates its new owner and share", validate_close_replacement);
    test("an amended share allows for its sibling", share_after_sibling);
    test("a share below one step buys nothing", fractional_claim_below_step);
    test("each buy uses the units held at its call", filled_units_set_the_cost);
    test("a refused increase keeps the funded order", retain_funded_order);
    test("the signal price sets the equity basis", size_from_the_signal);
    test("explicit sales use the actual opening quote", explicit_sale_at_the_open);
    test("the first market entry takes the only place", [] { two_market_entries(false); });
    test("cancelling the first market entry restores its place", [] { two_market_entries(true); });
    test("two buys reach the full book before the close", two_pending_sales);
    test("the first limit reached takes the place", [] {
        reached_in_reverse_order<Host>();
        reached_in_reverse_order<KernelHost>();
    });
    test("a replacement can close across two lots", replacement_sees_both_lots);
    test("a replacement measures the new share", replacement_counts_the_new_share);
    test("a replacement spends only its own lot", replaced_close_does_not_spill);
    test("long reduce before entry", [] { check_order(1, First::Reduce, full_book); });
    test("long entry before reduce", [] { check_order(1, First::Entry, full_book); });
    test("short reduce before entry", [] { check_order(-1, First::Reduce, short_after_cut); });
    test("a limit can replace a pending market entry", change_to_limit);
    test("a pending buy fills ahead of a replacement", replace_at_limit);
    test("a cancellation leaves the other buys in order", cancel_resets_book);
    test("a market replacement opens only its own lot", replacement_changes_the_book);
    test("only filled orders occupy places", sizing_at_call);
    test("an unresolved cash amount leaves room for one entry", unresolved_size_leaves_room);
    test("input orders compete at the match", input_orders_compete_at_the_match);
    test("a host quantity waits for its answer", host_quantity_takes_its_place);
    test("a turn replaced by a sale stays pending", replace_turn_with_sale);
    test("a larger reversal does not reserve a lot", replace_turn_with_larger_turn);
    test("a pending replacement leaves both lots occupied", pending_replacement_keeps_both_lots);
    test("a replaced close follows the ranked add", replacement_closes_after_add);
    test("a replaced close settles against its new owner", replacement_closes_new_owner);
    test("a replaced close uses the live scope", replacement_measures_open_scope);
    test("a replacement is capped by the filled lot", replacement_is_capped_by_the_filled_lot);
    test("an equal replacement goes behind its peer", equal_replacement_ranks_last);
    test("replacing a partial close with a flatten frees a place", different_close_operations);
    test("a replacement asks again after a peer fills", replacement_asks_again);
    test("a changed subscription price supplies no sizing point", bucket_quote);
    test("a changed conversion rate supplies no subscription sizing point", bucket_opening_rate);
    test("same-side scope", same_side_scope);
    test("settled fills use the run trigger", settled_fills_use_the_run_trigger);
    test("a settled fill leaves the calculation its context",
         a_settled_fill_leaves_the_calculation_its_context);
    test("nested flatten", nested_flatten);
    test("a cohort close frees the younger lot before an add", cohort_owns_younger_lot);
    test("queued terms", queued_terms);
    test("a cheaper open gives cash the only place", a_cheaper_open_gives_cash_the_only_place);
    test("a dearer open leaves the cash below one step", a_dearer_open_leaves_the_cash_below_one_step);
    test("sizing rate is independent of the limit", sizing_clock_with_and_without_limit);
    test("input alone cannot freeze an amount", input_is_not_a_sizing_point);
    test("the actual answer determines quantity", match_owns_answer);
    test("two affordable buys compete for one place", changed_opening_funds);
    test("a lot limit does not clip a crossing sale", crossing_sale_at_gap);
    test("an amount supplied at the open takes the only place", zero_then_one);
    test("a veto leaves room for the peer", a_veto_leaves_room_for_the_peer);
    test("a sale frees the place for a cash limit", a_sale_frees_the_place_for_a_cash_limit);
    test("the peer survives an immediate veto", the_peer_survives_an_immediate_veto);
    test("a pending cut keeps the seed", pending_cut_keeps_the_seed);
    test("a pending cut leaves no place for an immediate entry", immediate_entry_after_a_pending_cut);
    test("flatten inspects only the seed after a refused add", flatten_inspects_only_the_seed);
    test("a signal uses the price of the call", [] { priced_size(no::SizeTime::AtAcceptance, 1); });
    test("a resolved order sizes at the better open", [] { priced_size(no::SizeTime::AtMatch, 3); });
    test("a deferred fraction measures all actual lots", match_measures_scope);
    test("a stated buy can open at a host quote of zero", input_accepts_zero_price);
    test("a deferred quantity does not disable priced calls", deferred_does_not_disable_limits);
    test("a flatten frees the place before the limit is reached", resting_after_flatten);
    test("an explicit queued cut can close at zero", queued_cut_at_zero);
    test("a calculation keeps its own time", calculation_is_not_the_open);
    test("a point budget measures the resolved amount", partial_amounts_share_a_budget);
    test("an entire close fits its point budget", full_budget_close);
    test("preview reports readiness for an accepted request", preview_leaves_admission_to_execution);
    test("an immediate entry precedes a deferred answer", immediate_before_deferred);
    test("a refused opening leaves room", refused_opening_leaves_room);
    test("an affordable entry reaches liquidation", affordable_entry_reaches_liquidation);
    test("off-grid quantity", untradeable_units);
    test("oversized opposite close", [] {
        rejected_shape(no::OpeningShape::CloseOpposite, no::ImmediateRemaining{});
    });
    test("equal step replacement", equal_step_replacement);
    test("continuous boundary", continuous_boundary);
    test("a pending host close does not free a place", pending_host_close);
    test("a frozen replacement reports admission at the call", frozen_replacement_at_capacity);
    test("a stop farther away does not size the order", frozen_stop_size);
    return failures == 0 ? 0 : 1;
}
