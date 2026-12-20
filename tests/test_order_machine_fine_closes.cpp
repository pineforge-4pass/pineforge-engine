#include <pineforge/order_money.hpp>

#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    const Market market{1e-14, 1};
    Account account(market, {1, 1, 0, 0});
    Machine book(market, [](const auto&, auto, auto) { return std::size_t{0}; }, &account);
    book.jump(1);
    book.start();
    const auto size = whole_step_size(0.00053, market.step);
    book.place(book.quote({"open", "lot"}, Side::Buy, size.clipped(), {}));
    if (book.jump(1).size() != 1 || book.lots().size() != 1) {
        std::cerr << "Expected one opening lot\n";
        return 1;
    }

    // With no fees and one point of profit, each trade earns its booked size.
    constexpr double unit = pineforge::order_action::quantity_unit;
    for (int i = 0; i < 256; ++i) {
        book.start();
        book.place(book.closing({"close", "lot"}, {"lot"},
                                pineforge::QuantityIntent::units(0.00000123456789)));
        const auto fills = book.jump(2);
        const auto trades = account.closed();
        if (fills.size() != 1 || trades.size() != 1 || trades.front().profit != 123 * unit) {
            std::cerr << "Expected a trade of 0.00000123 at close " << i + 1 << '\n';
            return 1;
        }
    }
    // expectation corrected: 21512 printed units -> 21395062016 steps, because each cut spends 123456789 steps.
    const double left = account.balance(2).open;
    constexpr auto remaining = 53'000'000'000LL - 256 * 123'456'789LL;
    if (left != 21395 * unit || book.lots().size() != 1 || book.lots().front().steps != remaining) {
        std::cerr << "Expected 0.00021395 in the first lot, got " << left << '\n';
        return 1;
    }
}
