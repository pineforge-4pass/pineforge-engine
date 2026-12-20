#include <pineforge/order_machine.hpp>

#include <iostream>

// Rule 12b(5): at a halt that a trail's start has made, every trail that
// looks there sees the tick. A point of 100.4 counts as tick 100, the
// trail's start, so the trail starts with a best of 100, not the 100.4 of
// the chart's own price.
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
    if (!fills.empty() || exits.size() != 1 || !exits.front().trail.best
        || *exits.front().trail.best != 100.0) {
        std::cerr << "Expected the start's halt to give the trail the tick 100 as its best\n";
        return 1;
    }
    return 0;
}
