// SPDX-License-Identifier: Apache-2.0
// One exit for all open lots goes to other prices on every bar. They are written
// where its orders stand: no exit is made anew, the lots are not put in the order
// of their names again, and the prices between which nothing happens stay known.
#include <orders/call.hpp>
#include <pineforge/order_action.hpp>

#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using pineforge::order_action::TradeWork;

struct Script : pine::orders::Desk {
    using Desk::Desk;
};

// No price of the bar reaches the exit.
void bar(Script& script, double away) {
    script.start_calculation(100);
    script.exit({"out", "out", pine::orders::Exit, 1}, {}, QuantityIntent::all(),
                {{Price::Limit, 100 + away, false, 0, 1}, {Price::Stop, 100 - away, false, 0, 2}});
    if (!script.quiet(99, 101)) throw std::runtime_error("NOT COMPARED: something can happen in the bar");
    script.pass_print(100, 4);
}

bool check(int lots) {
    TradeWork work;
    Script script({1, 1});
    script.start_calculation(100);
    for (int i = 0; i < lots; ++i) {
        const auto id = "L" + std::to_string(i);
        script.order({id, id}, Side::Buy, 10);
    }
    if (script.jump(100).size() != static_cast<std::size_t>(lots))
        throw std::runtime_error("NOT COMPARED: the lots did not open");
    // The first call makes the exits. With the second its orders stand one behind the other.
    bar(script, 10);
    bar(script, 11);

    constexpr int bars = 20;
    const auto places = script.state().tail, bands = script.bands_drawn();
    TradeWork::active = &work;
    for (int i = 0; i < bars; ++i) bar(script, 12 + i);
    TradeWork::active = nullptr;
    // A number for the call and one for each of its orders.
    if (script.state().tail - places != static_cast<Ticket>(bars * (1 + 2 * lots)))
        throw std::runtime_error("NOT COMPARED: the orders did not all move");
    const auto drawn = script.bands_drawn() - bands;
    const bool good = !work.exits_made && !work.ranked && !work.rechecked && !drawn;
    std::printf("%s %d lots, %d bars: %llu exits made anew, %llu lots put in order, %llu calls asked every lot, "
                "%llu times the quiet prices worked out, expected none\n",
                good ? "PASS" : "FAIL", lots, bars, static_cast<unsigned long long>(work.exits_made),
                static_cast<unsigned long long>(work.ranked), static_cast<unsigned long long>(work.rechecked),
                static_cast<unsigned long long>(drawn));
    return good;
}
} // namespace

int main() {
    try {
        bool good = true;
        for (int lots : {1, 10, 100}) good &= check(lots);
        return good ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
