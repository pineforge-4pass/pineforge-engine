#include <pineforge/order_money.hpp>

#include <iomanip>
#include <iostream>
#include <utility>

namespace {
using namespace pineforge::order_machine;

struct Row {
    const char* name;
    Steps held, own;
    double capital;
    bool refused;
};

// Derived from rule 19 (machine play); no outside check on these numbers.
constexpr Row rows[] = {
    {"A", 123456789, 211, 123469345.71, true},
    {"B", 123456211, 1000, 123469556.71, false},
};

struct TwoLots {
    const char* name;
    double capital, lot, add;
    bool refused;
    Steps final_steps;
};

// derived by hand
constexpr TwoLots pairs[] = {
    {"B-b", 3'000'000'001.3, 20'000'000.011, 20'000'000.006, false, 60'000'000'028},
    {"A-b", 3'000'000'001.6, 20'000'000.008, 20'000'000.012, true, 40'000'000'016},
};

double allowed_price(const Account& account, Side side, Steps held, Steps own, double mark) {
    const double funds = account.available_at_call(side, held, mark, account.equity(mark));
    return account.price_ceiling(funds, 1, side, own);
}

bool check(const Row& row, Side side) {
    constexpr double price = 100.01;
    Account account({1, 0.01}, {row.capital, 1, 0.01, 0.01});
    const Steps held = side == Side::Buy ? row.held : -row.held;
    const char* label = side == Side::Buy ? "buy" : "sell";
    const auto due = account.booked({1, held, price, true, 1, row.held, {}}, 0);
    const auto& lots = account.state().lots;
    if (due.sent || lots.size() != 1 || lots.front().steps != held) {
        std::cerr << row.name << ' ' << label << " NOT COMPARED: margin call " << due.sent
                  << "/0 lots " << lots.size() << "/1 held " << (lots.empty() ? 0 : lots.front().steps)
                  << '/' << held << '\n';
        return false;
    }
    const auto result = account.asked({false, side, row.own, row.own, {}, held, price});
    const Steps expected = row.refused ? 0 : row.own;
    const double mark = pineforge::order_action::nearest_tick(price, 0.01, 0).mark;
    const bool ok = result.refused == row.refused && result.units == expected;
    std::cout << row.name << ' ' << label << (ok ? " PASS" : " FAIL")
              << " allowed price " << allowed_price(account, side, held, row.own, mark)
              << " refused " << result.refused << '/' << row.refused
              << " steps " << result.units << '/' << expected << '\n';
    return ok;
}

bool check(const TwoLots& row) {
    constexpr double price = 100;
    const Market market{0.001, 0.01};
    Account account(market, {row.capital, 1, 0.5, 0.5});
    Machine book(market, [](const auto&, auto, auto) { return 0u; }, &account);
    const Steps lot = whole_step_size(row.lot, market.step).clipped();
    const Steps own = whole_step_size(row.add, market.step).clipped();
    book.jump(price);
    for (const char* id : {"first", "second"}) {
        book.start();
        book.place(book.quote({id, id}, Side::Buy, lot, {}, 3));
        const auto fills = book.jump(price);
        if (fills.size() != 1 || fills.front().opened != lot || fills.front().price != price) {
            std::cerr << row.name << ' ' << id << " NOT COMPARED: fills " << fills.size()
                      << "/1 steps " << (fills.empty() ? 0 : fills.front().opened) << '/' << lot
                      << " price " << (fills.empty() ? 0 : fills.front().price) << '/' << price << '\n';
            return false;
        }
    }
    if (account.state().lots.size() != 2 || book.held() != 2 * lot || book.has_waiting_call()) {
        std::cerr << row.name << " NOT COMPARED: lots " << account.state().lots.size()
                  << "/2 held steps " << book.held() << '/' << 2 * lot
                  << " margin call " << book.has_waiting_call() << "/0\n";
        return false;
    }
    book.start();
    const double ceiling = allowed_price(account, Side::Buy, book.held(), own, book.mark(price));
    auto quote = book.quote({"third", "third"}, Side::Buy, own, {}, 3);
    const bool refused = quote.why == Outcome::Why::Money;
    const Steps admitted = quote.order.steps;
    book.place(std::move(quote));
    const auto fills = book.jump(price);
    const Steps expected = row.refused ? 0 : own;
    const bool filled = row.refused ? fills.empty()
        : fills.size() == 1 && fills.front().opened == own && fills.front().price == price;
    const bool ok = refused == row.refused && admitted == expected && filled
        && book.held() == row.final_steps && !book.has_waiting_call();
    std::cout << row.name << " buy" << (ok ? " PASS" : " FAIL") << " allowed price " << ceiling
              << " refused " << refused << '/' << row.refused << " steps " << admitted << '/' << expected
              << " fills " << fills.size() << '/' << !row.refused
              << " held steps " << book.held() << '/' << row.final_steps
              << " margin call " << book.has_waiting_call() << "/0\n";
    return ok;
}
}

int main() {
    std::cout << std::fixed << std::setprecision(10);
    bool ok = true;
    for (const auto& row : rows) {
        ok &= check(row, Side::Buy);
        ok &= check(row, Side::Sell);
    }
    for (const auto& row : pairs) ok &= check(row);
    return ok ? 0 : 1;
}
