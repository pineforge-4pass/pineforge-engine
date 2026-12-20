#include <pineforge/order_machine.hpp>

#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    Machine book({1, 0.25, 0, 0.25}, [](const auto&, auto, auto) { return std::size_t{0}; });
    const auto bracket = [&](double distance) {
        book.place(book.quote({"up", "up"}, Side::Buy, 1, {Price::Stop, 10 + distance}));
        book.place(book.quote({"down", "down"}, Side::Buy, 1, {Price::Limit, 10 - distance}));
        book.start();
    };
    bracket(0.25);
    const auto saved = book.state();
    book.cancel_all();
    bracket(1);
    if (book.orders().size() != 2 || book.next(10, 10.25) || book.next(10, 9.5)) {
        std::cerr << "NOT COMPARED: orders=" << book.orders().size()
                  << " expected=2 with no crossing at 10.25 or 9.5\n";
        return 1;
    }
    // Same queue length, closer bounds. The bid requires one tick through.
    book.restore(saved);
    book.start();
    const auto up = book.next(10, 10.125);
    const auto down = book.next(10, 9.5625);
    if (up != 10.25 || down != 9.5 || book.next(10, 10.0625) || book.next(10, 9.625)) {
        std::cerr << "FAIL: restored crossings " << up.value_or(0) << ',' << down.value_or(0)
                  << " expected=10.25,9.5 and neither one tick short\n";
        return 1;
    }
}
