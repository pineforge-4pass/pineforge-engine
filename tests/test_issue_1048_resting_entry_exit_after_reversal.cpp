// Issue #1048: a relative strategy.exit bound to a resting stop entry order
// survives an intervening reversal and close_all and exits that entry's later
// market fill, in both directions, matching TradingView.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1794787200000LL; // 2026-11-16 00:00 UTC
constexpr std::int64_t kBarMs = 900000LL;

struct Case {
    const char* name;
    bool is_long;
    bool with_reversal;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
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

    void on_source_bar(const Bar& b) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("base6", c_.is_long);
        if (i == 1) {
            base_pos = live_position_size();
            const double far_stop = c_.is_long ? b.close * 2.0 : b.close * 0.5;
            strategy_entry("p6", c_.is_long, kNaN, far_stop);
            strategy_exit("pb6", "p6", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0,
                          "", kNaN, "", 20.0, 20.0);
        }
        if (i == 2 && c_.with_reversal) strategy_entry("turn6", !c_.is_long);
        if (i == 3) {
            if (c_.with_reversal) rev_pos = live_position_size();
            strategy_close_all();
        }
        if (i == 4) {
            flat_pos = live_position_size();
            strategy_entry("p6", c_.is_long);
        }
        if (i == 5) after_p6_bar = live_position_size();
        if (i == 6) strategy_close_all();
    }

    const Case& c_;
    double base_pos = kNaN;
    double rev_pos = kNaN;
    double flat_pos = kNaN;
    double after_p6_bar = kNaN;
};

int run_case(const Case& c) {
    const double sign = c.is_long ? 1.0 : -1.0;
    std::vector<Bar> bars;
    for (int i = 0; i < 8; ++i) {
        // Bar 5 spans 99..101 around open 100, crossing the 20-tick (0.20)
        // profit/loss levels of pb6 once p6 fills at bar 5 open.
        const double h = (i == 5) ? 101.0 : 100.05;
        const double l = (i == 5) ? 99.0 : 99.95;
        bars.push_back({100.0, h, l, 100.0, 1000.0, kStart + i * kBarMs});
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const bool setup_ok = host.last_error().empty()
        && host.base_pos == sign
        && (!c.with_reversal || host.rev_pos == -sign)
        && host.flat_pos == 0.0;
    if (!setup_ok) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' base=%g rev=%g flat=%g\n",
                     c.name, host.last_error().c_str(), host.base_pos, host.rev_pos,
                     host.flat_pos);
        return 2;
    }

    const std::size_t expected_trades = c.with_reversal ? 3U : 2U;
    bool ok = host.closed_trade_count() == expected_trades && host.after_p6_bar == 0.0;
    std::string actual_exit;
    int actual_exit_bar = -1;
    if (host.closed_trade_count() > 0) {
        const Trade last = host.get_trade(static_cast<int>(host.closed_trade_count() - 1));
        actual_exit = last.exit_id;
        actual_exit_bar = last.exit_bar_index;
        ok = ok && last.entry_id == "p6" && last.exit_id == "pb6"
            && last.is_long == c.is_long && last.qty == 1.0
            && last.entry_bar_index == 5 && last.exit_bar_index == 5;
    }
    std::printf("%s %s: trades=%zu p6_exit='%s'@bar%d after_bar5=%g\n",
                ok ? "PASS" : "FAIL", c.name, host.closed_trade_count(),
                actual_exit.c_str(), actual_exit_bar, host.after_p6_bar);
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"long-with-reversal", true, true},
        {"short-with-reversal", false, true},
        {"long-no-reversal-control", true, false},
        {"short-no-reversal-control", false, false},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
