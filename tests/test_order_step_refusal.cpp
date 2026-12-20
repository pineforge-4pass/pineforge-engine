// SPDX-License-Identifier: Apache-2.0
#include <orders/entries.hpp>
#include <orders/plain.hpp>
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
constexpr Moment here{1, huge, 1, true};

#define CHECK(test) do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + ": " #test); } while (false)

void calls() {
    Settings settings{unit, 0.5, 1};
    Desk desk({unit, 0.5}, order_words::lot_rank);
    desk.jump(1);
    desk.start();
    desk.set_max_unfilled_orders(1);
    const auto tail = desk.state().tail;
    CHECK(entry(desk, settings, here, {"big", Side::Buy, huge}) == Why::UnrepresentableQuantity);
    settings.declare_size(SizeKind::Cash, huge);
    CHECK(order(desk, settings, here, {"cash", Side::Sell}) == Why::UnrepresentableQuantity);
    settings.declare_size(SizeKind::PercentOfEquity, 100);
    CHECK(entry(desk, settings, here, {"share", Side::Buy}) == Why::UnrepresentableQuantity);
    CHECK(desk.orders().empty() && desk.projected() == 0 && desk.state().tail == tail);
    CHECK(order(desk, settings, here, {"good", Side::Buy, 1, 1}) == Why::None);
    const auto place = desk.orders().front().place;
    CHECK(order(desk, settings, here, {"good", Side::Sell, huge}) == Why::UnrepresentableQuantity);
    CHECK(desk.orders().size() == 1 && desk.orders().front().place == place);
    const auto fills = desk.jump(1);
    CHECK(fills.size() == 1 && fills.front().terms.key == "good" && fills.front().opened == 100'000'000);

    desk.start();
    desk.exit({"stop", "stop"}, {"good"}, QuantityIntent::all(), {{Price::Stop, 0.5}});
    const auto before = desk.state().tail;
    const auto check = [](const om::Outcomes& result) {
        CHECK(result.front().what == Outcome::What::Refused);
        CHECK(result.front().why == Why::UnrepresentableQuantity);
    };
    for (auto wish : {QuantityIntent::units(huge), QuantityIntent::fraction(huge, 1)}) {
        check(desk.close({"flat", "flat"}, {}, wish, false));
        check(desk.close({"flat", "flat"}, {}, wish, true));
        check(desk.exit({"stop", "stop"}, {"good"}, wish, {{Price::Limit, 2}}));
    }
    CHECK(desk.state().tail == before && desk.cover().size() == 1);
    CHECK(!desk.lots().front().exits.front().asleep);
    CHECK(desk.jump(0.5).size() == 1 && desk.held() == 0);
}

void boundary() {
    // The adjacent decimal inputs give 9,223,372,036,854,774,000 and
    // 9,223,372,036,854,776,000 steps, on opposite sides of 2^63.
    const double last = 92'233'720'368.54774;
    CHECK(om::whole_step_size(last, unit).steps == 9'223'372'036'854'774'000LL);
    CHECK(!om::whole_step_size(std::nextafter(last, infinity), unit).steps);
    Desk desk({unit, 1}, order_words::lot_rank);
    desk.jump(1);
    desk.start();
    desk.order({"held", "held"}, Side::Sell, 50'000'000'000.);
    CHECK(desk.jump(1).size() == 1);
    desk.start();
    auto result = desk.entry({"turn", "turn"}, Side::Buy, 50'000'000'000., 1);
    CHECK(result.front().why == Why::UnrepresentableQuantity && desk.orders().empty());
    CHECK(desk.projected() == -5'000'000'000'000'000'000LL);

    Desk coarse({1, 1}, order_words::lot_rank);
    coarse.jump(1);
    coarse.start();
    CHECK(entry(coarse, {1, 1, 1}, here, {"big", Side::Buy, huge}) == Why::None);
    CHECK(coarse.jump(1).front().opened == 100'000'000'000LL);
}
} // namespace

int main() {
    calls();
    boundary();
}
