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
    // Is every lot of the account a whole number of this unit?
    static bool can_count_in(const Account& account, const order_action::SizeStep& unit);
    // Both count what they hold anew.
    static void count_in(Machine& machine, Account& account, const order_action::SizeStep& unit);
    // What one point of the price is worth on all that is held. A short loses by it.
    static double point_worth(const Account& account) {
        return account.basis_.signed_units * account.terms_.point_value * account.rate_;
    }
    static double tick(const Account& account) { return account.market_.tick; }
    static Account::LookResult balance(Account& account, double price, std::optional<Steps> waiting);
    // A call that this look finds trades at `fill`. Slippage or a price grid can put it off `price`.
    static Account::LookResult margin(Account& account, double price, double fill, Steps waiting,
                                      const order_action::SizeStep& grid);
    // The look behind a round, where calls trade at once, for an account that holds nothing or has
    // no margin to keep: it only takes the mark. False, and nothing changes, where the account has
    // to look at its money and where a call of a fill can still stand in the queue.
    static bool passes(const Machine& machine, Account& account, double price);
    static Due book_cuts(Account& account, const Booked& lot, Steps waiting,
                         const order_action::SizeStep& grid,
                         const Account::ObserveEquity& observe, const Account::ObserveLot& after_lot,
                         const Account::ObserveCut& settle);
    // The same cuts for a caller that has the lots in a book of its own: no lot's best or
    // worst is worked out here. `rows` gets what each cut has posted.
    static Due post(Account& account, const Booked& lot, Steps waiting, const order_action::SizeStep& grid,
                    CutRows<Account::Posted>* rows = nullptr, const storage::Shared& pool = {},
                    const Account::ObserveEquity& observe = {});
private:
    static Account::LookResult balance(Account&, double price, double fill, std::optional<Steps> waiting,
                                       const order_action::SizeStep& grid);
};

} // namespace pineforge::order_machine
