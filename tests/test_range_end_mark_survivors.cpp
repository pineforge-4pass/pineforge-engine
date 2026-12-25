#include "planted_lots.hpp"

#include <pineforge/native_host.hpp>

#include <cassert>

namespace {
using namespace pineforge;

class Book final : public NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    void fill(double units, double price, std::uint64_t ticket, double fee) {
        execution::PhysicalExecutionContext at{};
        at.account_fx = 1;
        at.interval_index = static_cast<int>(ticket);
        at.effective_time_ms = 1000 * at.interval_index;
        const auto result = planted::settle(*this, order_action::Transact{units},
            {price, "same", "", ticket, fee}, at);
        assert(result.status == execution::Status::Applied);
    }

public:
    void check() {
        syminfo_.pointvalue = 1;
        commission_value_ = 0;
        fill(1, 100, 1, 1);
        fill(2, 105, 2, 2);
        pyramid_entries_[1].sampled_max_runup_pct = 20;
        lot_excursion_hook_ = [](const ClosedLotExcursionFacts& facts) {
            return ClosedLotExcursion{10.0 * facts.entry_incarnation, facts.entry_price - 99};
        };
        range_end_trades_.begin(110, 3000, 3, 1, true, 2);
        const Trade second = range_end_trades_.row(1);
        assert(second.max_runup == 20 && range_end_trades_.pnl() == 17);

        // The first lot leaves and half of the second remains under its old mark.
        fill(-2, 110, 4, 0);
        assert(range_end_trades_.size() == 1);
        const Trade kept = range_end_trades_.row(0);
        assert(kept.entry_incarnation == 2 && kept.qty == 1 && kept.open_at_end);
        assert(kept.exit_time == 3000 && kept.exit_price == 110);
        assert(kept.max_runup == 20 && kept.max_drawdown == 6);
        assert(kept.sampled_max_runup_pct == second.sampled_max_runup_pct);
        assert(kept.pnl == 4 && range_end_trades_.pnl() == 4 && kept.cumulative_pnl == 16);

        // A reversal cannot transfer the last mark to the new opening.
        fill(-2, 112, 5, 0);
        assert(range_end_trades_.empty() && range_end_trades_.pnl() == 0);
    }
};
}

int main() {
    Book book;
    book.check();
}
