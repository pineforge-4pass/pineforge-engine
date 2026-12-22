// "The nearer of the fixed stop and the trail's stop counts, the two compared as the
// bare numbers they are, before they are brought to a tick. When they are equal, the
// fixed one counts." This sentence of docs/order-machine.md comes from trades recorded
// on TradingView. The prices here are our own.
#include "order_words.hpp"

#include <cmath>
#include <cstddef>
#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    using pineforge::QuantityIntent;
    enum Text : std::size_t { Fixed = 1, Trailing };
    bool good = true;
    for (const int d : {1, -1}) {
        // Points count toward the profit: at(3) is 103 for a long and 97 for a short.
        const auto at = [d](double points) { return 100 + d * points; };
        // The best price is at(3), the offset is five points and a tick a quarter. So
        // the trail's stop is at(3 - 5), exactly on a tick.
        const double trail = at(-2);
        const struct { const char* name; Leg stop; double price; Text text; } rows[] = {
            {"equal", {Price::Stop, trail, false, 0, Fixed}, trail, Fixed},
            {"equal, the stop as a distance", {Price::Stop, 2, true, 0, Fixed}, trail, Fixed},
            {"fixed stop nearer by its last bit",
             {Price::Stop, std::nextafter(trail, at(3)), false, 0, Fixed}, trail, Fixed},
            {"trail nearer by its last bit",
             {Price::Stop, std::nextafter(trail, at(-9)), false, 0, Fixed}, trail, Trailing},
            {"fixed stop nearer by many ticks", {Price::Stop, at(1), false, 0, Fixed}, at(1), Fixed},
            {"trail nearer by many ticks", {Price::Stop, at(-9), false, 0, Fixed}, trail, Trailing},
        };
        for (const auto& row : rows) {
            pine::orders::Desk m({1, 0.25}, order_words::lot_rank);
            m.jump(100);
            m.start();
            m.order({"L", "L"}, d > 0 ? Side::Buy : Side::Sell, 10);
            m.jump(100);
            m.point(at(3));
            m.start();
            m.exit({"X", "X"}, {"L"}, QuantityIntent::all(),
                   {row.stop, {Price::Trail, at(0), false, 5, Trailing}});
            // Nothing trades one tick before the price.
            const bool waits = m.held() == d * 10 && m.point(row.price + d * 0.25).empty();
            const auto fills = m.point(row.price);
            if (waits && fills.size() == 1 && fills[0].price == row.price && fills[0].steps == 10
                && m.sender(fills[0]).text == row.text) continue;
            std::cerr << "FAIL " << row.name << (d > 0 ? ", long\n" : ", short\n");
            good = false;
        }
    }
    return good ? 0 : 1;
}
