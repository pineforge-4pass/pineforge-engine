#pragma once

#include <pineforge/order_money.hpp>

namespace pineforge::order_machine {

// At the queue boundary a price ceiling is read only for a nonzero call.
// A public Account query, in contrast, returns the entire quote.
struct AccountTurn {
    // A fresh book and its account must read the same counts before either rebuilds its balance.
    static void set_book_unit(Machine& machine, Account& account, const order_action::SizeStep& unit) {
        machine.market_.step = account.market_.step = unit;
    }
    static Steps position(const Account& account) { return account.basis_.position; }
    // The account and machine receive the same signed steps at each booking.
    static void look(Machine& machine, const Account& account, double price) {
        machine.look_with_position(price, position(account));
    }
    static Account::LookResult balance(Account& account, double price, std::optional<Steps> waiting);
    static Account::LookResult margin(Account& account, double price, Steps waiting,
                                      const order_action::SizeStep& grid);
    static Due book_cuts(Account& account, const Booked& lot, Steps waiting,
                         const order_action::SizeStep& grid,
                         const Account::ObserveEquity& observe, const Account::ObserveLot& after_lot,
                         const Account::ObserveCut& settle);
private:
    static Account::LookResult balance(Account&, double price, std::optional<Steps> waiting,
                                       const order_action::SizeStep& grid);
};

} // namespace pineforge::order_machine
