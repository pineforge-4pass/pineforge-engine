// An order sent from the bar-open hook trades at that open if the open has reached
// its price, whatever its kind. "A market order sent from it takes part in that
// pass. An order at a price has its first turn behind it, where the bar's way
// begins, at the same price." In a run fed by prints both take part in the pass of
// the print that opens the bar (docs/pages/native-engine.md).
#include "native_current_fixture.hpp"

#include <pineforge/order_machine.hpp>

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <vector>

using namespace r4_test;

namespace {

constexpr std::int64_t minute = 60'000;

struct OpenHost : Host {
    int at = 1; // the bar whose hook sends the orders
    std::optional<no::Request> order, behind;
    void on_native_bar_open(const Bar&, const NativeDecisionContext& ctx) override {
        if (ctx.coordinate.interval_index != at) return;
        if (order) put(*this, *order);
        if (behind) put(*this, *behind);
    }
};

no::Request priced(no::Request request, no::Trigger trigger) {
    request.trigger = trigger;
    return request;
}

// 99 <= 100 and 99 >= 98: an open at 99 has reached all three buys.
// The stop-limit starts at 98 and its limit at 100 is reached at once.
std::vector<no::Trigger> reached_at_99() {
    return {no::Limit{100}, no::Stop{98}, no::StopLimit{98, 100}};
}

// One flat minute at 100, then the second minute trade by trade.
void trades(Host& host, const NativeRunSpec& setup, std::initializer_list<double> prices) {
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar first{100, 100, 100, 100, 1, T};
    REQUIRE(host.stream_begin(&first, 1, "1", "1"));
    std::uint64_t count = 0;
    for (const double price : prices) {
        const auto time = T + minute + 1000 * static_cast<std::int64_t>(count);
        REQUIRE(host.stream_push_tick(TradeTick{time, ++count, price, 1.0}));
    }
    REQUIRE(host.stream_advance_time(T + 2 * minute));
    REQUIRE(host.stream_end(false));
    completed(host);
}

void the_machine_alone_trades_it_at_the_open() {
    using namespace order_machine;
    struct PricedBook : Machine {
        using Machine::Machine;
        using Machine::place_price;
    };
    PricedBook book({1, 1});
    book.place_price({"buy", "buy"}, Side::Buy, {Price::Limit, 100}, 1);
    const auto fills = book.jump(99);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].side == Side::Buy && fills[0].opened == 1);
    CHECK(fills[0].price == 99); // the open is better than the limit
}

void every_kind_trades_at_the_open() {
    for (const auto& trigger : reached_at_99()) {
        OpenHost host;
        host.order = priced(tx(1, "buy"), trigger);
        auto setup = spec("before-open");
        setup.path_order = NativePathOrder::LowFirst;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar bars[]{{100, 100, 100, 100, 1, T}, {99, 103, 96, 100, 1, T + minute}};
        host.run(bars, 2);
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        near(fills[0].resolved_price, 99);
        near(fills[0].opened_units, 1);
        CHECK(fills[0].interval_index() == 1);
        // expectation corrected: Open -> the start of the way to the low, because the order "has
        // its first turn behind it, where the bar's way begins, at the same price"
        // (docs/pages/native-engine.md), as in version 1.16.0.
        CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Low);
        CHECK(fills[0].cursor.t == 0);
    }
}

// One unit is held from 100, and the open at 100 has reached the price of the
// hook's first order. Its second one, at market, goes first, as in version 1.16.0:
// the close takes the unit held before, and the priced purchase behind it stays.
void its_market_orders_go_first() {
    for (const double side : {1.0, -1.0}) for (const bool closes : {true, false}) {
        OpenHost host;
        host.at = 2;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(side, "held"));
        };
        if (closes) host.order = priced(tx(side, "priced"), no::Limit{100 + side});
        else host.order = priced(tx(side, "priced"), no::Stop{100 - side});
        host.behind = closes ? flat("market") : tx(side, "market");
        auto setup = spec("market-orders-of-the-hook");
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        run(host, setup, {100, 100, 100});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 3);
        CHECK(fills[1].request().label == "market" && fills[1].interval_index() == 2);
        CHECK(fills[2].request().label == "priced" && fills[2].interval_index() == 2);
        near(fills[2].resolved_price, 100);
        near(host.physical_position().signed_units, closes ? side : 3 * side);
    }
}

// The next trade at 101 is above both limits, and a stop would pay 101 there.
void every_kind_trades_at_the_first_print() {
    for (const auto& trigger : reached_at_99()) {
        OpenHost host;
        host.order = priced(tx(1, "buy"), trigger);
        trades(host, spec("before-first-print"), {99, 101});
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        near(fills[0].resolved_price, 99);
        near(fills[0].opened_units, 1);
        CHECK(fills[0].effective_time_ms() == T + minute);
    }
}

// One unit is held from 100. The first trade at 99 has reached the sale at 98,
// the next one at 97 has not.
void a_close_trades_at_the_first_print() {
    OpenHost host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(1, "held"));
    };
    host.order = priced(reduce(1, "sale"), no::Limit{98});
    trades(host, spec("close-before-first-print"), {99, 97});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].request().label == "sale");
    near(fills[1].resolved_price, 99);
    near(fills[1].closed_units, 1);
    CHECK(fills[1].effective_time_ms() == T + minute);
}

// Reached limits take their turns one at a time: "the one that was sent first,
// whatever its kind, its side and the distance of its price"
// (docs/pages/native-engine.md). The older sale frees the only place, and the
// buy from the hook takes it at the same open.
void an_older_sale_makes_room_for_the_buy() {
    OpenHost host;
    host.at = 2;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(1, "held"));
        if (h.calculations == 2) put(h, priced(reduce(1, "sale"), no::Limit{98}));
    };
    host.order = priced(tx(1, "buy"), no::Limit{100});
    auto setup = spec("turns-at-the-open");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.max_open_lots = 1;
    run(host, setup, {100, 100, 99});
    completed(host);
    // expectation corrected: the buy refused, two fills, nothing held -> no
    // refusal, three fills, one unit held, because the sale was sent first, as
    // in version 1.16.0.
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].request().label == "sale" && fills[1].interval_index() == 2);
    near(fills[1].resolved_price, 99);
    CHECK(fills[2].request().label == "buy" && fills[2].interval_index() == 2);
    near(fills[2].resolved_price, 99);
    near(host.physical_position().signed_units, 1);
}

} // namespace

int main() {
    test("the machine alone trades it at the open", the_machine_alone_trades_it_at_the_open);
    test("every kind trades at the open", every_kind_trades_at_the_open);
    test("the hook's market orders go first", its_market_orders_go_first);
    test("every kind trades at the first print", every_kind_trades_at_the_first_print);
    test("a close trades at the first print", a_close_trades_at_the_first_print);
    test("an older sale makes room for the buy", an_older_sale_makes_room_for_the_buy);
    return failures == 0 ? 0 : 1;
}
