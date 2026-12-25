// SPDX-License-Identifier: Apache-2.0
#include <orders/entries.hpp>
#include <orders/plain.hpp>
#include <pineforge/order_money.hpp>
#include "order_words.hpp"

namespace {
using namespace pine::orders;
using om::Outcome;
using om::Price;
using om::Side;
using pineforge::QuantityIntent;
using Why = Outcome::Why;
constexpr double huge = 100'000'000'000.;
constexpr double unit = pineforge::order_action::quantity_unit;
constexpr Moment here{1, huge};

#define CHECK(test) do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

// Does its size stop the script at this call?
template<class Call>
bool stops(const Call& call) {
    try {
        call();
    } catch (const std::runtime_error& error) {
        return std::string(error.what()).find("RE10024") != std::string::npos;
    }
    return false;
}

void calls() {
    Settings settings{unit, 0.5, 1};
    Desk desk({unit, 0.5});
    desk.jump(1);
    desk.start();
    desk.set_max_unfilled_orders(1);
    const auto tail = desk.state().tail;
    // These 10^19 steps come back as -8,446,744,073,709,551,616. docs/order-machine.md:
    // "A count that comes back below zero stops the script too."
    // expectation corrected: refused as UnrepresentableQuantity -> stopped with RE10024 for
    // the four calls of a script, because the count that comes back is their size now.
    CHECK(stops([&] { entry(desk, settings, here, {"big", Side::Buy, huge}); }));
    settings.declare_size(SizeKind::Cash, huge);
    CHECK(stops([&] { order(desk, settings, here, {"cash", Side::Sell}); }));
    settings.declare_size(SizeKind::PercentOfEquity, 100);
    CHECK(stops([&] { entry(desk, settings, here, {"share", Side::Buy}); }));
    CHECK(desk.orders().empty() && desk.projected() == 0 && desk.state().tail == tail);
    CHECK(order(desk, settings, here, {"good", Side::Buy, 1, 1}) == Why::None);
    const auto place = desk.orders().front().place;
    CHECK(stops([&] { order(desk, settings, here, {"good", Side::Sell, huge}); }));
    CHECK(desk.orders().size() == 1 && desk.orders().front().place == place);
    const auto fills = desk.jump(1);
    CHECK(fills.size() == 1 && fills.front().terms.key == "good" && fills.front().opened == 100'000'000);
}

// One unit is held behind a stop, and each call names more than the book can count.
// expectation corrected: refused -> closes the one unit, because a close closes at most
// what is held and is never refused for its size (docs/pages/native-engine.md, "What a
// host gets from a quantity").
void closes() {
    for (const auto wish : {QuantityIntent::units(huge), QuantityIntent::fraction(huge, 1)}) {
        for (const int call : {0, 1, 2}) {
            Desk desk({unit, 0.5});
            desk.jump(1);
            desk.start();
            desk.order({"good", "good"}, Side::Buy, 1);
            CHECK(desk.jump(1).size() == 1 && desk.held() == 100'000'000);
            desk.start();
            desk.exit({"stop", "stop"}, {"good"}, QuantityIntent::all(), {{Price::Stop, 0.5}});
            const auto made = call == 2 ? desk.exit({"stop", "stop"}, {"good"}, wish, {{Price::Limit, 2}})
                                        : desk.close({"flat", "flat"}, {}, wish, call == 1);
            CHECK(made.front().what != Outcome::What::Refused && made.front().why == Why::None);
            const auto fills = desk.jump(2);
            CHECK(fills.size() == 1 && fills.front().side == Side::Sell);
            CHECK(fills.front().steps == 100'000'000 && fills.front().opened == 0);
            CHECK(desk.held() == 0 && desk.orders().empty());
        }
    }
}

void boundary() {
    // The adjacent decimal inputs give 9,223,372,036,854,774,000 and
    // 9,223,372,036,854,776,000 steps, on opposite sides of 2^63.
    const double last = 92'233'720'368.54774;
    CHECK(om::whole_step_size(last, unit).steps == 9'223'372'036'854'774'000LL);
    CHECK(!om::whole_step_size(std::nextafter(last, infinity), unit).steps);
    Desk desk({unit, 1});
    desk.jump(1);
    desk.start();
    desk.order({"held", "held"}, Side::Sell, 50'000'000'000.);
    CHECK(desk.jump(1).size() == 1);
    desk.start();
    auto result = desk.entry({"turn", "turn"}, Side::Buy, 50'000'000'000., 1);
    CHECK(result.front().why == Why::UnrepresentableQuantity && desk.orders().empty());
    CHECK(desk.projected() == -5'000'000'000'000'000'000LL);

    Desk coarse({1, 1});
    coarse.jump(1);
    coarse.start();
    CHECK(entry(coarse, {1, 1, 1}, here, {"big", Side::Buy, huge}) == Why::None);
    CHECK(coarse.jump(1).front().opened == 100'000'000'000LL);
}

void on_top() {
    // 5e10 units are 5e18 steps. Twice that is past 2^63 - 1, about 9.22e18.
    constexpr double half = 50'000'000'000.;
    for (const Side side : {Side::Buy, Side::Sell}) {
        const om::Steps held = (side == Side::Buy ? 1 : -1) * 5'000'000'000'000'000'000LL;
        const Price stop{Price::Stop, side == Side::Buy ? 1.5 : 0.5};
        const auto open = [&](Desk& desk) {
            desk.jump(1);
            desk.start();
            desk.order({"held", "held"}, side, half);
            CHECK(desk.jump(1).size() == 1 && desk.held() == held);
            desk.start();
        };
        Desk desk({unit, 0.5});
        open(desk);
        const auto market = desk.order({"market", "market"}, side, half);
        CHECK(market.front().what == Outcome::What::Refused);
        CHECK(market.front().why == Why::UnrepresentableQuantity);
        CHECK(desk.orders().empty() && desk.projected() == held);
        // What a stop will meet is known at its fill.
        CHECK(desk.order({"stop", "stop"}, side, half, stop).front().why == Why::None);
        const auto fills = desk.jump(stop.level);
        CHECK(fills.size() == 1 && fills.front().refused && !fills.front().opened);
        CHECK(desk.orders().empty() && desk.held() == held && desk.lots().size() == 1);

        // An account that asks for no margin refuses it at the call.
        om::Account account({unit, 0.5}, {1, 1, 0, 0});
        Desk paid({unit, 0.5}, &account);
        open(paid);
        CHECK(paid.order({"stop", "stop"}, side, half, stop).front().what == Outcome::What::Refused);
        CHECK(paid.orders().empty() && paid.held() == held);
    }
}

// Half of a lot of one step is no whole step. A close and an exit for it trade
// nothing, unless their size says at least one step.
void least_share() {
    for (const Side side : {Side::Buy, Side::Sell})
        for (const om::Steps units : {0, 1}) {
            Desk desk({1, 1});
            desk.jump(10);
            desk.start();
            desk.order({"lot", "lot"}, side, 1);
            CHECK(desk.jump(10).size() == 1);
            desk.start();
            auto half = QuantityIntent::fraction(1, 2);
            if (units) half = half.at_least_one_step();
            CHECK(desk.closing({"half", "half"}, {}, half).order.steps == units);
            const double stop = side == Side::Buy ? 8 : 12;
            desk.exit({"stop", "stop"}, {"lot"}, half, {{Price::Stop, stop}});
            CHECK(static_cast<om::Steps>(desk.jump(stop).size()) == units);
            CHECK(std::abs(desk.held()) == 1 - units);
        }
}
} // namespace

int main() {
    calls();
    closes();
    boundary();
    on_top();
    least_share();
}
