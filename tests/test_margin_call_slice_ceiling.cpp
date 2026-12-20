// SPDX-License-Identifier: Apache-2.0
#include <pineforge/order_money.hpp>

#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    const Market grid{1, 1};
    Account account(grid, {500, 1, 0.5, 0.5});
    Machine book(grid, [](const std::string&, std::size_t, std::size_t age) { return age; }, &account);
    book.jump(100);
    book.start();
    book.place(book.quote({"A", "A"}, Side::Buy, 1, {}));
    book.place(book.quote({"B", "B"}, Side::Buy, 9, {}));
    const auto opened = book.jump(100);
    if (opened.size() != 2 || book.held() != 10) {
        std::cerr << "NOT COMPARED openings " << opened.size() << "/2, held " << book.held() << "/10\n";
        return 1;
    }

    book.start();
    book.place(book.closing({"sale", "sale"}, {}, pineforge::QuantityIntent::units(4)));
    const auto sale = book.jump(80);
    if (sale.size() != 1 || sale.front().taken.size() != 2 || book.held() != 6) {
        std::cerr << "NOT COMPARED sales " << sale.size() << "/1, cuts "
                  << (sale.empty() ? 0 : sale.front().taken.size()) << "/2, held " << book.held() << "/6\n";
        return 1;
    }
    // After A, equity 320 falls 40 short: a call of four. After the cut of B
    // nothing is missing, so the call keeps its size. Its money is that of
    // this last look, 500 - 20 - 120 = 360. Selling four of six leaves two
    // at a ceiling of 360 / 0.5 / 2 = 360.
    const auto calls = book.jump(150);
    if (calls.size() != 1 || !calls.front().margin || calls.front().terms.highest != 360
        || calls.front().refused || calls.front().steps != 4 || book.held() != 2) {
        std::cerr << "FAIL expected one margin sale of 4 under 360, held " << book.held() << "/2\n";
        return 1;
    }
    return 0;
}
