// SPDX-License-Identifier: Apache-2.0
// What a bar costs beside many waiting orders and open lots, counted in steps instead of
// seconds.
//
// The program holds 100 or 400 lots and has as many orders far from the market, buys below
// it and stops above it. On every bar it also sells and buys one unit at market. Whoever
// looks for the orders that trade at the next price has to find these two. None of the
// others can trade there: their levels lie beyond it.
//
// Orders gone over: those that such a look came to. The levels alone stand in a list beside
// the queue. To go through that one isn't counted.
// Orders put on a tick: those whose level went into the bounds of the queue. That is due
// once for an order, when it is sent, and once more when it is taken back.
// Lots gone over: for the bounds of a quiet way. No lot has an exit, so there is none to ask.
//
// Each count is the same beside 400 as beside 100. Three programs show it: the two orders
// are a batch each, both are one batch, and every bar also takes the oldest waiting order
// back and sends another one. They trade at the next open or right behind the calculation.
//
// A fourth one sends one limit a bar instead, a buy just below the market and a sell just
// above it in turn. Each trades on the way of the next bar. It is the nearest of all orders:
// with it goes a bound of the queue.
#include "native_current_fixture.hpp"

#include <pineforge/order_action.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <vector>

using namespace r4_test;
using order_action::TradeWork;

namespace {

enum class Program { Apart, Together, Renewed, Nearest };

constexpr int length = 30, first = 5, last = 25; // bars, and those that are counted

// A bar opens and closes here, and goes one unit up and one down on its way.
double price_of(int bar) { return 100 + bar % 3; }

// Each stands one tick nearer to the market than the one before it on its side.
no::Request far_order(int number) {
    auto request = tx(1, "waiting");
    if (number % 2) request.trigger = no::Stop{900 - .01 * number};
    else request.trigger = no::Limit{10 + .01 * number};
    return request;
}

TradeWork work_of(Program program, NativeCloseExecution when, int others) {
    TradeWork work;
    struct Counting {
        ~Counting() { TradeWork::active = nullptr; }
    } counting;
    std::deque<no::RequestHandle> waiting;
    int sent = 0;
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1)
            for (; sent < others; ++sent) {
                put(h, tx(1, "held"));
                waiting.push_back(put(h, far_order(sent)));
            }
        if (h.calculations == first) TradeWork::active = &work;
        if (h.calculations == last) TradeWork::active = nullptr;
        if (h.calculations == 1) return;
        if (program == Program::Renewed) {
            REQUIRE(h.cancel(waiting.front()).status == no::CancelStatus::Cancelled);
            waiting.pop_front();
            waiting.push_back(put(h, far_order(sent++)));
        }
        if (program == Program::Nearest) {
            const int side = h.calculations % 2 ? -1 : 1;
            auto limit = tx(side);
            limit.trigger = no::Limit{price_of(h.calculations) - .5 * side}; // for the next bar
            put(h, limit);
        } else {
            const auto sell = h.submit(tx(-1));
            REQUIRE(sell.status == no::SubmitStatus::Accepted);
            auto buy = tx(1);
            // An order joins a batch by naming the number of the submit that began it.
            if (program == Program::Together) buy.batch = sell.event_ordinal;
            put(h, buy);
        }
        if (h.calculations < length) return;
        CHECK(waiting.size() == std::size_t(others));
        for (const auto& order : waiting) CHECK(h.cancel(order).status == no::CancelStatus::Cancelled);
    };
    std::vector<Bar> bars;
    for (int i = 0; i < length; ++i) {
        const double price = price_of(i);
        bars.push_back({price, price + 1, price - 1, price, 1, T + std::int64_t(i) * 60000});
    }
    auto s = spec("turn-work");
    s.initial_capital = 1e6;
    s.close_execution = when;
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
    // Two fills for each bar behind the first, or one limit. The last bar's orders find no open.
    const int turns = when == NativeCloseExecution::AfterCalculation ? length - 1 : length - 2;
    CHECK(host.notified.size() == std::size_t(others + (program == Program::Nearest ? 1 : 2) * turns));
    CHECK(host.lots().size() == std::size_t(others));
    return work;
}

void costs_the_same(const char* what, Program program, NativeCloseExecution when) {
    const auto few = work_of(program, when, 100), many = work_of(program, when, 400);
    const auto count = [](std::uint64_t n) { return static_cast<unsigned long long>(n); };
    std::printf("%s: orders gone over %llu and %llu, put on a tick %llu and %llu, lots gone over %llu and %llu\n",
                what, count(few.queue_rows), count(many.queue_rows), count(few.indexed), count(many.indexed),
                count(few.asked), count(many.asked));
    CHECK(few.queue_rows && few.queue_rows == many.queue_rows);
    CHECK(few.indexed && few.indexed == many.indexed);
    CHECK(few.asked == many.asked);
}

} // namespace

int main() {
    for (const auto when : {NativeCloseExecution::NextEligiblePoint, NativeCloseExecution::AfterCalculation}) {
        const bool now = when == NativeCloseExecution::AfterCalculation;
        test(now ? "a batch each, at the close" : "a batch each, at the open",
             [&] { costs_the_same(scenario, Program::Apart, when); });
        test(now ? "one batch, at the close" : "one batch, at the open",
             [&] { costs_the_same(scenario, Program::Together, when); });
        test(now ? "a waiting order renewed, at the close" : "a waiting order renewed, at the open",
             [&] { costs_the_same(scenario, Program::Renewed, when); });
    }
    test("the nearest order trades on every bar",
         [&] { costs_the_same(scenario, Program::Nearest, NativeCloseExecution::NextEligiblePoint); });
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
