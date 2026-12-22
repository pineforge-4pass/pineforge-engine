#include <pineforge/order_machine.hpp>

#include <iostream>

// At a halt that a trail's start has made, every trail that looks there
// sees the tick, and only the next pass shows the chart's own price. A
// point of 100.4 counts as tick 100, the trail's start. This one call has
// both passes, so the best price is 100.4 after it.
int main() {
    using namespace pineforge::order_machine;
    Machine book({1, 1}, [](const auto&, auto, auto) { return 0u; });
    book.jump(90);
    book.start();
    book.place(book.quote({"open", "lot"}, Side::Buy, 1, {}));
    if (book.jump(90).size() != 1 || book.lots().size() != 1 || book.held() != 1) {
        std::cerr << "Expected one open lot at 90\n";
        return 1;
    }

    book.start();
    book.protect({{"trail", "lot"}, {"lot"}, pineforge::QuantityIntent::all(),
                  {{Price::Trail, 100, false, 3}}}, {{book.lots().front().number, 0}});
    if (book.lots().front().exits.size() != 1 || book.lots().front().exits.front().trail.best) {
        std::cerr << "Expected one trail that has not started below its start\n";
        return 1;
    }

    const auto fills = book.point(100.4);
    const auto& exits = book.lots().front().exits;
    // expectation corrected: 100.0 -> 100.4, because the call now has the next pass as well.
    // docs/order-machine.md: "The next look there, after the second round, sees the raw chart
    // price."
    if (!fills.empty() || exits.size() != 1 || !exits.front().trail.best
        || *exits.front().trail.best != 100.4) {
        std::cerr << "Expected the pass after the start's halt to show the trail 100.4\n";
        return 1;
    }
    return 0;
}
