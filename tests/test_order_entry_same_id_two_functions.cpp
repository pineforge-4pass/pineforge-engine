#include "entry_amount_fixture.hpp"

#include <algorithm>
#include <iostream>

namespace {
using namespace entry_amount;

class Book final : public Host {
public:
    explicit Book(bool buy) : Host(Amount::Fixed, true, 3, 100), buy_(buy) {
        auto config = fixture_configuration();
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("B", !buy_, missing, missing, 3);
        if (last_bar == 1) strategy_entry("B", !buy_, missing, missing, 1);
        if (last_bar == 2)
            strategy_entry("D", buy_, bar.close * (buy_ ? 0.95 : 1.05), missing, 3);
        if (last_bar == 3) {
            strategy_cancel("A");
            strategy_entry("D", buy_, missing, missing, 1);
            strategy_order("D", buy_, 3);
            strategy_entry("A", buy_, missing, missing, 1);
            strategy_cancel("B");
        }
        if (last_bar == 4) {
            after = live_position_size();
            strategy_close_all(); // Make any extra unit visible as a third trade.
        }
    }

    double after = missing;

private:
    bool buy_;
};

int check(bool buy) {
    const char* side = buy ? "buy" : "sell";
    Book book(buy);
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100),
                                      flat(3, 100), flat(4, 100), flat(5, 100)});
    if (!done || !std::isfinite(book.after)) {
        std::cerr << "NOT COMPARED " << side << ": completed " << done << "/1, last bar "
                  << book.last_bar << "/5, error '" << book.last_error()
                  << "'/'', expected a position after the fills, got " << book.after << '\n';
        return 2;
    }

    bool ok = book.after == 0;
    if (!ok)
        std::cerr << "FAIL " << side << ": expected flat after the fills, got " << book.after << '\n';
    if (book.closed_trade_count() != 2) {
        std::cerr << "FAIL " << side << ": expected two trades, got " << book.closed_trade_count()
                  << "; NOT COMPARED trade fields\n";
        return 1;
    }
    const auto check_close = [&](int index, const char* id, double units) {
        const auto trade = book.get_trade(index);
        const auto* fill = book.only_fill(id);
        if (trade.entry_id == "B" && trade.entry_bar_index == index && trade.is_long == !buy
            && trade.exit_id == id && trade.qty == units && trade.exit_bar_index == 3
            && fill && fill->at_close(ClosePoint::AfterCalculation)) return true;
        std::cerr << "FAIL " << side << ": expected B from bar " << index << " closed by "
                  << id << " for " << units << " at bar 3 close; got " << trade.entry_id
                  << " from bar " << trade.entry_bar_index << " long=" << trade.is_long
                  << " closed by " << trade.exit_id << " for " << trade.qty << " on bar "
                  << trade.exit_bar_index << ", unique fill at close="
                  << (fill && fill->at_close(ClosePoint::AfterCalculation)) << '\n';
        return false;
    };
    ok &= check_close(0, "D", 3);
    ok &= check_close(1, "A", 1);
    return ok ? 0 : 1;
}
} // namespace

int main() {
    // Recorded on TradingView, a script that makes exactly these calls.
    const int buy = check(true);
    // Derived, not measured: the mirror of the recorded case.
    const int sell = check(false);
    return std::max(buy, sell);
}
