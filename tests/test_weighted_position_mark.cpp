#include "planted_lots.hpp"

#include <pineforge/native_host.hpp>
#include <pineforge/order_money.hpp>

#include <cassert>
#include <cstdint>
#include <cstring>

namespace {
using namespace pineforge;

constexpr double capital = 0.125;
constexpr double fee = 0.015625;

void same_bits(double actual, double expected) {
    assert(std::memcmp(&actual, &expected, sizeof actual) == 0);
}

void marks_after_cut_and_restore() {
    using namespace order_machine;
    const Market market{0.1, 0.25};
    const Terms terms{100, 1, 1, 1, Terms::PerOrder, fee};
    Account account(market, terms);
    account.booked({1, -3, 10, true, 0, 3, {}}, 0);
    account.booked({2, -2, 11.25, true, 1, 2, {}}, 0);
    // expectation corrected: 0.03125 -> 0, because the losses hold what the open lots have
    // paid (docs/order-machine.md, Equity). It is off the settled money already.
    same_bits(account.balance(11.25).outstanding, 0);
    same_bits(account.balance(11.25).settled, terms.capital - (fee + fee));
    account.booked({1, -2, 10.5, false, 2, 2, {}}, 0);

    // A third of the first lot stays, and its fee stays among the losses.
    // expectation corrected: 0.010416666667 -> 0.01041666667, because the
    // cut takes its own ten digits of 0.015625 * 2 / 3 out of them, and not
    // what the third leaves over (docs/order-machine.md, Equity).
    const double paid = order_action::rounded_money((2.0 / 3.0) * fee);
    const double lost = -((10.5 - 10) * -0.2 - paid - fee);
    const double settled = terms.capital - (lost + (fee + fee - paid));
    const double cost = 0.1 * 10 + 0.2 * 11.25;
    Account resumed(market, terms);
    resumed.restore(account.state());
    for (double rate : {1.0, 1.75}) {
        // Mark at the next bar's rate. The position and the liquidation
        // level both take the three held steps as 0.3.
        const double open = (12 - cost / 0.3) * -0.3 * rate;
        const double level = (settled + cost * rate) / ((0.3 * rate) * 2);
        for (Account* book : {&account, &resumed}) {
            book->rate(rate);
            const auto look = book->look_with_balance(12, 0);
            same_bits(look.balance.outstanding, 0);
            same_bits(look.balance.settled, settled);
            same_bits(look.balance.open, open);
            same_bits(look.equity, settled + open);
            same_bits(book->equity(12), look.equity);
            same_bits(book->liquidation_price().value(), level);
        }
    }
}

struct Book final : NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    void sell(double units, double price, std::uint64_t id, double average, double gross) {
        const execution::Action order = order_action::Transact{-units};
        const execution::Fill fill{price, "sell", "", id, fee};
        const auto quote = planted::project(*this, order, fill);
        assert(quote.status == execution::Status::Applied);
        const auto booked = planted::settle(*this, order, fill, {});
        assert(booked.status == execution::Status::Applied);
        assert(position_avg_price() == average);
        assert(open_profit(price) == gross);
        assert(quote.remaining_entry_cost == id * fee);
        assert(quote.marked_equity == capital + (gross - id * fee));
        assert(marked_equity(price) == quote.marked_equity);
    }

    void check() {
        initial_capital_ = capital;
        set_syminfo_mintick(0.01);
        // Derived from rule 17 (machine play); no TradingView reading
        // One product already changes the last bit. With both lots the
        // signed position loses 0.30, not the first lot's 0.30000000000000004.
        constexpr double first = 3 * 0.10 / 3;
        constexpr double average = (3 * 0.10 + 2 * 0.20) / 5;
        constexpr double gross = (0.20 - average) * -5;
        sell(3, 0.10, 1, first, (0.10 - first) * -3);
        sell(2, 0.20, 2, average, gross);

        order_machine::Terms terms;
        terms.capital = capital;
        terms.fee_kind = order_machine::Terms::PerOrder;
        terms.fee = fee;
        order_machine::Account account({1, 0.01}, terms);
        account.booked({1, -3, 0.10, true, 0, 3, {}}, 0);
        account.booked({2, -2, 0.20, true, 1, 2, {}}, 0);
        assert(account.equity(0.20) == marked_equity(0.20));
    }
};
} // namespace

int main() {
    Book book;
    book.check();
    marks_after_cut_and_restore();
}
