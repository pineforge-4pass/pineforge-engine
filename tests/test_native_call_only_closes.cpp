// A margin call of a native program only closes: it takes at most what is held
// at its price, and the orders sent before it get what it leaves.
//
// Source: docs/pages/native-engine.md: "A margin call sells the shortage times
// `margin_call_multiple`, cut to whole steps and at most what is held." and "A
// margin call trades at once, at the price at which the account's look finds the
// shortage".
//
// The first rows hold two units at 100, and the look at the close calls both.
// Half the value is required and every fill costs 155:
//   three opened:     310 - 155 = 155 against 3 * 100 / 2 = 150, no call
//   one of them sold: 155 - 155 =   0 against 2 * 100 / 2 = 100, and
//                     100 / 50 = 2 units are called.
//
// Red before the change: the call waited for the next open and kept its two
// units, whatever the orders before it had left. Behind a close of everything it
// opened two units on the other side, behind a close of one unit it opened one.
#include "native_current_fixture.hpp"

#include <string>
#include <vector>

using namespace r4_test;

namespace {

// The side is 1 for a long and -1 for a short. The orders are sent by the
// calculation behind which the account looks. The call takes everything there,
// so none of them has anything left to close at the next open.
// expectation corrected: what is sent goes first at the open and the call takes
// the rest there -> the call takes both units at the close before it, because it
// no longer waits.
void nothing_left(double side, const std::vector<no::Request>& sent, double open) {
    Host h;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(3 * side, "entry"));
        if (host.calculations != 2) return;
        apply(host, put(host, reduce(1, "trim")));
        for (const auto& request : sent) put(host, request);
    };
    auto setup = spec("call-only-closes", 155);
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.initial_capital = 310;
    setup.quantity_grid = 1;
    setup.margin = NativeMarginModel{.5, .5, .5, .5, 1};
    run(h, setup, {100, 100, open, open});
    completed(h);
    CHECK(h.lots().empty());

    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].opened_units == 3 * side && fills[1].closed_units == 1);
    CHECK(fills[2].request().label == "Margin call 0");
    CHECK(fills[2].interval_index() == 1 && fills[2].resolved_price == 100);
    CHECK(fills[2].closed_units == 2 && fills[2].opened_units == 0);
    CHECK(events<no::MarginCallEvent>(h).size() == 1);
}

no::Request stopped(no::Request request, double level) {
    request.trigger = no::Stop{level};
    return request;
}

void beside_a_close(double side) {
    nothing_left(side, {flat("exit")}, 100);
    nothing_left(side, {reduce(1, "half")}, 100);
}

// The stop is due at the open, one unit of price against the position or ten.
void beside_a_stop(double side) {
    for (const double open : {100 - side, 100 - 10 * side}) {
        nothing_left(side, {stopped(flat("stop"), 100 - side)}, open);
        nothing_left(side, {stopped(reduce(1, "stop"), 100 - side)}, open);
    }
}

void alone(double side) {
    for (const double open : {100., 100 - 10 * side}) nothing_left(side, {}, open);
}

// One unit is bought at a stop inside the third bar, after its low, so the
// close is the first price that calls. Half the value is required, no fee:
//   long:  53 - (102 - 80) = 31 against  80 / 2 = 40, and  9 / 40 = .225
//   short: 59 - (120 - 98) = 37 against 120 / 2 = 60, and 23 / 60 = .383333333...
// A step is .00000001. What the long keeps needs .775 * 40 = 31, all it has. The
// short is left a third of a step short. So the call is the only one, by the
// same page: "If that leaves none, there is no call."
// A program that closes everything at once in the calculation at that close
// takes what the call has left.
// expectation corrected: .38333334 -> .38333333, because the call is cut to whole
// steps and no longer covers the last part of one.
// expectation corrected: with the close at once, one sale of 1 and no call ->
// the call, then a sale of what it left, because the account has looked at the
// close before the calculation. 1.16.0 calls before it as well.
void found_at_the_close(double side, bool at_once) {
    const auto at = [side](double price) { return side > 0 ? price : 200 - price; };
    Host h;
    h.calculation = [&](Host& host) {
        if (host.calculations == 2) put(host, stopped(tx(side, "entry"), at(102)));
        if (host.calculations == 3 && at_once) apply(host, put(host, flat("once")));
    };
    auto setup = spec("call-only-closes");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.initial_capital = side > 0 ? 53 : 59;
    setup.margin = NativeMarginModel{.5, .5, .5, .5, 1};
    std::vector<Bar> bars;
    for (const double price : {100., 100., 80., 82., 82.})
        bars.push_back({at(price), at(price), at(price), at(price), 1, T + int64_t(bars.size()) * 60000});
    bars[2].open = 100;
    bars[2].high = side > 0 ? 121 : 120;
    bars[2].low = side > 0 ? 80 : 79;
    REQUIRE(h.configure_native(setup).status == NativeSetupStatus::Applied);
    h.run(bars.data(), int(bars.size()));
    completed(h);

    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == (at_once ? 3u : 2u));
    CHECK(fills[0].opened_units == side && fills[0].resolved_price == at(102));
    for (std::size_t i = 1; i < fills.size(); ++i) {
        CHECK(fills[i].interval_index() == 2 && fills[i].resolved_price == at(80));
        CHECK(fills[i].opened_units == 0);
    }
    CHECK(fills[1].request().label == "Margin call 0");
    near(fills[1].closed_units, side > 0 ? .225 : .38333333);
    if (at_once) {
        CHECK(fills[2].request().label == "once");
        near(fills[2].closed_units, side > 0 ? .775 : .61666667);
    }
    CHECK(h.lots().empty() == at_once);
    CHECK(events<no::MarginCallEvent>(h).size() == 1);
}

}  // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string held = side > 0 ? "long: " : "short: ";
        test((held + "the call beside a close").c_str(), [side] { beside_a_close(side); });
        test((held + "the call beside a stop").c_str(), [side] { beside_a_stop(side); });
        test((held + "the call alone").c_str(), [side] { alone(side); });
        test((held + "found at the close, alone").c_str(), [side] { found_at_the_close(side, false); });
        test((held + "found at the close, before a close at once").c_str(),
             [side] { found_at_the_close(side, true); });
    }
    std::printf("test_native_call_only_closes: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
