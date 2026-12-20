#include <pineforge/order_money.hpp>

#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    const Market market{0.000000003, 1};
    Account account(market, {1, 1, 0, 0});
    Machine book(market, [](const auto&, auto, auto) { return std::size_t{0}; }, &account);
    book.jump(1);
    book.start();
    // Eighteen steps display as five units and three steps as one.
    constexpr double unit = pineforge::order_action::quantity_unit;
    const auto size = whole_step_size(0.000000054, market.step);
    book.place(book.quote({"open", "lot"}, Side::Buy, size.clipped(), {}));
    if (book.jump(1).size() != 1 || account.balance(2).open != 5 * unit) {
        std::cerr << "Expected five units at the opening\n";
        return 1;
    }
    // expectation corrected: five fills -> six, because each order spends three of eighteen steps.
    for (int left = 15; left >= 0; left -= 3) {
        book.start();
        book.place(book.closing({"close", "lot"}, {"lot"},
                                pineforge::QuantityIntent::units(0.000000009)));
        const auto fills = book.jump(2);
        const auto trades = account.closed();
        const double remaining = account.balance(2).open;
        if (fills.size() != 1 || trades.size() != 1 || trades.front().profit != unit
            || remaining != ((left * 3 + 5) / 10) * unit) {
            std::cerr << "Expected a trade of one unit leaving " << left << " steps"
                      << ", got a balance of " << remaining << '\n';
            return 1;
        }
    }
    if (!book.lots().empty() || !account.state().lots.empty()) {
        std::cerr << "The six trades must exhaust the lot\n";
        return 1;
    }
}
