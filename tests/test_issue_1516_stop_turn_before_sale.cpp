#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

struct Turn final : source::PineStrategyHost {
    Turn(double capital, double margin) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = margin;
        config.calc_on_order_fills = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(10);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("short", false, omitted, omitted, 3);
        if (bar == 2) strategy_entry("buy", true, omitted, 104, 3);
        if (bar == 3) positions.push_back(signed_position_size());
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        quantities.push_back(event.filled_working);
    }

    std::vector<double> positions, quantities;
};

bool check(double capital, double margin) {
    // The low comes first. Nothing has called the short going into the rise.
    const Bar bars[] = {
        {100, 100, 100, 100, 1,  900'000},
        {100, 100, 100, 100, 1, 1'800'000},
        {100, 100, 100, 100, 1, 2'700'000},
        {100, 110,  99, 107, 1, 3'600'000},
    };
    Turn host(capital, margin);
    host.run(bars, 4, "15", "15");
    // Derived from recorded rules 2, 3, 15, 21, 23 (order model v5); reading pending
    if (!host.last_error().empty() || host.trade_count() != 2 || host.positions.size() != 2
        || host.quantities.size() != 3) {
        std::cerr << "NOT COMPARED margin " << margin << ": error '" << host.last_error()
                  << "'/'' closed trades " << host.trade_count() << "/2 calculations on bar 3 "
                  << host.positions.size() << "/2 fills " << host.quantities.size() << "/3\n";
        return false;
    }
    // Derived from recorded rules 4, 13, 15, 16, 21 (order model v5); reading pending
    if (host.quantities != std::vector<double>{3, 6, 1}) {
        std::cerr << "FAIL margin " << margin << ": gross fills " << host.quantities[0] << ' '
                  << host.quantities[1] << ' ' << host.quantities[2] << " expected 3 6 1\n";
        return false;
    }
    const auto cover = host.get_trade(0);
    const auto sale = host.get_trade(1);
    // Derived from recorded rules 4, 13, 15, 16, 19, 20 (order model v5); reading pending
    // The six-unit buy at 104 covers all three and opens three before the high's reply.
    if (cover.is_long || cover.entry_id != "short" || cover.entry_bar_index != 1
        || cover.entry_price != 100 || cover.qty != 3 || cover.exit_id != "buy"
        || cover.exit_bar_index != 3 || cover.exit_price != 104 || host.positions[0] != 3) {
        std::cerr << "FAIL margin " << margin << ": " << cover.entry_id << ' ' << cover.qty
                  << " from " << cover.entry_bar_index << '@' << cover.entry_price << " -> "
                  << cover.exit_id << ' ' << cover.exit_bar_index << '@' << cover.exit_price
                  << " position " << host.positions[0] << " expected short 3 from 1@100 -> buy 3@104 position 3\n";
        return false;
    }
    // Derived from recorded rules 2, 3, 17, 21, 23 (order model v5); reading pending
    if (!sale.is_long || sale.entry_id != "buy" || sale.entry_bar_index != 3
        || sale.entry_price != 104 || sale.qty != 1 || sale.exit_comment != "Margin call"
        || sale.exit_bar_index != 3 || sale.exit_price != 110 || host.positions[1] != 2
        || host.live_position_size() != 2) {
        std::cerr << "FAIL margin " << margin << ": " << sale.entry_id << ' ' << sale.qty
                  << " from " << sale.entry_bar_index << '@' << sale.entry_price << " -> "
                  << sale.exit_comment << ' ' << sale.exit_bar_index << '@' << sale.exit_price
                  << " close/live " << host.positions[1] << '/' << host.live_position_size()
                  << " expected buy 1 from 3@104 -> Margin call 3@110 close/live 2/2\n";
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Derived from recorded rules 17, 19, 20, 21 (order model v5); reading pending
    // 3160 funds 3120. Posting the short's 120 loss leaves an 80 deficit
    // at both the stop and the high. Less than one contract calls for one.
    bool ok = check(3160, 100);
    // Derived from recorded rules 2, 17, 21 (order model v5); reading pending
    // 1620 funds 1560. At 104 equity is 1500, short by 60. At 110 it is
    // 1680 against 1650: only the earlier lot look can explain this sale.
    ok &= check(1620, 50);
    return ok ? 0 : 1;
}
