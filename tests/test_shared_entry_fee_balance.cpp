#include <pineforge/engine.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>
#include <optional>

namespace {
using namespace pineforge;

// Derived from rules (machine play); no outside check on these numbers.
constexpr double capital = 150000;
constexpr double fee = 20000;
constexpr double price = 48;

struct Book final : BacktestEngine {
    Book() : BacktestEngine(NativeConsumerBindTag{}) {
        initial_capital_ = capital;
        commission_type_ = CommissionType::CASH_PER_ORDER;
        commission_value_ = fee;
        qty_step_ = 1;
    }
    void on_bar(const Bar&) override {}
    using BacktestEngine::marked_equity;
    using BacktestEngine::net_profit;
    using BacktestEngine::settle_native_execution_at;
};
}

int main() {
    using namespace pineforge;
    using namespace order_machine;
    Book book;
    Account account({1, 1}, {capital, 1, 1, 1, Terms::PerOrder, fee});
    const auto opened = book.settle_native_execution_at(order_action::Transact{3},
        {price, "open", "", 1}, {1, 0, std::nullopt, 1.0});
    account.booked({1, 3, price, true, 1, 3, {}}, 0);
    if (opened.status != execution::Status::Applied || account.state().lots.size() != 1) {
        std::cerr << "NOT COMPARED: open applied " << (opened.status == execution::Status::Applied)
                  << "/1 account lots " << account.state().lots.size() << "/1\n";
        return 1;
    }
    bool ok = true;
    for (int i = 1; i <= 3; ++i) {
        const auto ticket = static_cast<Ticket>(i + 1);
        const auto cut = book.settle_native_execution_at(order_action::Reduce{1},
            {price, "cut", "", ticket}, {i + 1, i, std::nullopt, 1.0});
        account.booked({1, 1, price, false, ticket, 1, {}}, 0);
        const auto rows = account.closed();
        if (cut.status != execution::Status::Applied || book.trade_count() != i || rows.size() != 1) {
            std::cerr << "NOT COMPARED: cut applied " << (cut.status == execution::Status::Applied)
                      << "/1 rows " << book.trade_count() << '/' << i << " account " << rows.size() << "/1\n";
            return 1;
        }
        const auto row = book.get_trade(i - 1);
        const double expected = capital - (i + 1) * fee;
        const double equity = book.marked_equity(price);
        const double funds = account.equity(price);
        if (row.entry_commission != 6666.666667 || row.commission != 6666.666667 + fee
            || rows.front().entry_fee != 6666.666667 || row.pnl != -row.commission
            || !(std::abs(equity - expected) < 1e-9 && std::abs(funds - expected) < 1e-9)) {
            std::cerr << std::setprecision(17) << "FAIL: cut " << i << " entry fees "
                      << row.entry_commission << ", " << rows.front().entry_fee << "/6666.666667"
                      << " commission " << row.commission << "/26666.666667 pnl " << row.pnl
                      << "/-26666.666667 equity " << equity << ", " << funds << '/' << expected << '\n';
            ok = false;
        }
    }
    if (!(std::abs(book.net_profit() + 80000) < 1e-9)) {
        std::cerr << std::setprecision(17) << "FAIL: net " << book.net_profit() << "/-80000\n";
        ok = false;
    }
    return ok ? 0 : 1;
}
