// Issue #1048: when a filled lot and a resting stop entry share an id and
// strategy.close(id) runs, a relative strategy.exit bound to that id is
// discarded; the resting entry still fills later and is held past the exit's
// stop distance until strategy.close_all(), matching TradingView.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1794787200000LL;
constexpr std::int64_t kBarMs = 900000LL;

class Host final : public source::PineStrategyHost {
public:
    Host() {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 1000000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 2;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
        cfg.process_orders_on_close = false;
        cfg.calc_on_order_fills = false;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("X", true);
        if (i == 1) {
            pos_bar1 = live_position_size();
            strategy_entry("X", true, kNaN, 100.15);
            strategy_exit("ex", "X", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0,
                          "", kNaN, "", 1500.0, 1500.0);
            strategy_close("X");
        }
        if (i == 2) pos_bar2 = live_position_size();
        if (i == 3) pos_bar3 = live_position_size();
        if (i == 4) pos_bar4 = live_position_size();
        if (i == 5) strategy_close_all();
    }

    double pos_bar1 = kNaN;
    double pos_bar2 = kNaN;
    double pos_bar3 = kNaN;
    double pos_bar4 = kNaN;
};
} // namespace

int main() {
    const std::vector<Bar> bars = {
        {100.00, 100.05, 99.95, 100.00, 1000.0, kStart + 0 * kBarMs},
        {100.00, 100.05, 99.95, 100.00, 1000.0, kStart + 1 * kBarMs},
        {100.00, 100.05, 99.95, 100.00, 1000.0, kStart + 2 * kBarMs},
        // Bar 3 crosses the 100.15 resting stop entry.
        {100.00, 100.50, 99.95, 100.40, 1000.0, kStart + 3 * kBarMs},
        // Bar 4 falls to 80.00, below 100.15 - 1500 * 0.01 = 85.15.
        {100.40, 100.50, 80.00, 82.00, 1000.0, kStart + 4 * kBarMs},
        {82.00, 82.50, 81.50, 82.00, 1000.0, kStart + 5 * kBarMs},
        {82.00, 82.50, 81.50, 82.00, 1000.0, kStart + 6 * kBarMs},
    };
    Host host;
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const bool setup_ok = host.last_error().empty()
        && host.pos_bar1 == 1.0 && host.pos_bar2 == 0.0 && host.pos_bar3 == 1.0;
    if (!setup_ok) {
        std::fprintf(stderr,
                     "NOT COMPARED filled-and-resting-close: error='%s' b1=%g b2=%g b3=%g\n",
                     host.last_error().c_str(), host.pos_bar1, host.pos_bar2, host.pos_bar3);
        return 2;
    }

    bool ok = host.pos_bar4 == 1.0 && host.closed_trade_count() == 2U
        && host.live_position_size() == 0.0;
    std::string second_exit;
    int second_exit_bar = -1;
    if (host.closed_trade_count() == 2U) {
        const Trade t0 = host.get_trade(0);
        const Trade t1 = host.get_trade(1);
        second_exit = t1.exit_id;
        second_exit_bar = t1.exit_bar_index;
        // Rule 5 of docs/order-machine.md: a closed trade shows the name of its close.
        ok = ok && t0.entry_id == "X" && t0.exit_id == "Close entry(s) order X"
            && t0.is_long && t0.qty == 1.0
            && t0.entry_bar_index == 1 && t0.exit_bar_index == 2
            && t1.entry_id == "X" && t1.exit_id == "Close position order"
            && t1.is_long && t1.qty == 1.0
            && t1.entry_bar_index == 3 && t1.exit_bar_index == 6;
    }
    std::printf("%s filled-and-resting-close: pos_bar4=%g trades=%zu second_exit='%s'@bar%d\n",
                ok ? "PASS" : "FAIL", host.pos_bar4, host.closed_trade_count(),
                second_exit.c_str(), second_exit_bar);
    return ok ? 0 : 1;
}
