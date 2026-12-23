#include "planted_lots.hpp"

#include <pineforge/native_host.hpp>

#include <iomanip>
#include <iostream>
#include <optional>

namespace {
using namespace pineforge;

struct Row {
    CommissionType kind;
    double rate, price, whole, part;
    double lot_fee, entry, exit, old_entry;
};

constexpr auto contract = CommissionType::CASH_PER_CONTRACT;
constexpr auto percent = CommissionType::PERCENT;

// The exit at 100 closes just this part, so its ticket is its entire share.
// Each comment gives the exact entry share, then the old binary64 F / S * q.
// The last column is the old entry after rounding; the exit is the same.
constexpr Row rows[] = {
    // 3 * 0.3200005 = 0.9600015; 0.10000015625 vs 0.10000015624999999
    {contract, 0.3200005, 100, 3, 0.3125, 0.9600015, 0.1000001563, 0.1000001563, 0.1000001562},
    // 5 * 0.2345675 = 1.1728375; 0.10037143325 vs 0.10037143324999999
    {contract, 0.2345675, 100, 5, 0.4279, 1.1728375, 0.1003714333, 0.1003714333, 0.1003714332},
    // 7 * 0.4523165 = 3.1662155; 0.10000717815 vs 0.10000717814999999
    {contract, 0.4523165, 100, 7, 0.2211, 3.1662155, 0.1000071782, 0.1000071782, 0.1000071781},
    // 6 * 100.05 * 0.125% = 0.750375; 0.10023759375 vs 0.10023759374999999
    {percent, 0.125, 100.05, 6, 0.8015, 0.750375, 0.1002375938, 0.1001875, 0.1002375937},
    // 7 * 110.15 * 0.185% = 1.4264425; 0.10170535025 vs 0.10170535024999999
    {percent, 0.185, 110.15, 7, 0.4991, 1.4264425, 0.1017053503, 0.0923335, 0.1017053502},
    // 11 * 123.45 * 0.235% = 3.1911825; 0.14955041625 vs 0.14955041624999998
    {percent, 0.235, 123.45, 11, 0.5155, 3.1911825, 0.1495504163, 0.1211425, 0.1495504162},
    // 5 * 0.2345675 = 1.1728375; 5 / 5 takes the whole ticket in both orders.
    {contract, 0.2345675, 100, 5, 5, 1.1728375, 1.1728375, 1.1728375, 1.1728375},
};

class Book final : public NativeStrategyHost {
public:
    Book() {
        syminfo_.mintick = 0.01;
        syminfo_.pointvalue = 1;
        qty_step_ = 0.0001;
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    bool check(const Row& r) {
        commission_type_ = r.kind;
        commission_value_ = r.rate;
        current_bar_ = {r.price, r.price, r.price, r.price, 1, 1};
        bar_index_ = 0;
        const auto opened = planted::settle(*this, order_action::Transact{r.whole},
            {r.price, "entry", "", 1}, {1, 0, std::nullopt, 1.0});
        current_bar_ = {100, 100, 100, 100, 1, 2};
        bar_index_ = 1;
        const auto closed = planted::settle(*this, order_action::Reduce{r.part},
            {100, "exit", "", 2}, {2, 1, std::nullopt, 1.0});
        if (opened.status != execution::Status::Applied || opened.current_ticket != r.lot_fee
            || closed.status != execution::Status::Applied || trades_.size() != 1) {
            std::cerr << "Settlement failed for " << r.part << " of " << r.whole
                      << ", opening ticket " << opened.current_ticket << '/' << r.lot_fee << '\n';
            return false;
        }
        const auto& trade = trades_[0];
        if (trade.qty == r.part && trade.entry_commission == r.entry
            && trade.exit_commission == r.exit && trade.commission == r.entry + r.exit)
            return true;
        std::cerr << std::setprecision(17) << r.part << " of " << r.whole
                  << ": entry/exit/total " << trade.entry_commission << '/' << trade.exit_commission
                  << '/' << trade.commission << ", expected " << r.entry << '/' << r.exit
                  << '/' << r.entry + r.exit << ", old " << r.old_entry << '/' << r.exit
                  << '/' << r.old_entry + r.exit << '\n';
        return false;
    }
};
} // namespace

int main() {
    int failures = 0;
    for (const auto& row : rows)
        if (!Book{}.check(row)) ++failures;
    return failures != 0;
}
