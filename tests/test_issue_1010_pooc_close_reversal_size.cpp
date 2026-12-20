// Issue #1010: under process_orders_on_close with pyramiding=0, a named close
// followed by cancelling the old bracket and submitting an explicit-qty
// opposite market entry fills the close and opens the reversal quantity
// (held + qty), matching TradingView.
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
constexpr std::int64_t kStart = 1704067200000LL;
constexpr std::int64_t kStep = 900000LL;

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6; }

struct Case {
    const char* name;
    bool reversal_is_long;
    bool from_flat_control;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 0;
        cfg.process_orders_on_close = true;
        cfg.calc_on_order_fills = false;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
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
        const double dir = c_.reversal_is_long ? 1.0 : -1.0;
        if (i == 0 && !c_.from_flat_control) {
            strategy_entry("Old", !c_.reversal_is_long, kNaN, kNaN, 1.0);
            strategy_exit("OldX", "Old", 200.0 - dir * 50.0, 200.0 + dir * 50.0);
        }
        if (i == 1) {
            pos_before = live_position_size();
            if (!c_.from_flat_control) {
                strategy_close("Old");
                strategy_cancel("OldX");
            }
            strategy_entry("New", c_.reversal_is_long, kNaN, kNaN, 1.0);
            strategy_exit("NewX", "New", 200.0 + dir * 50.0, 200.0 - dir * 31.45);
        }
        if (i == 2) pos_after = live_position_size();
        if (i == 4) pos_final = live_position_size();
    }

    const Case& c_;
    double pos_before = kNaN;
    double pos_after = kNaN;
    double pos_final = kNaN;
};

int run_case(const Case& c) {
    const double dir = c.reversal_is_long ? 1.0 : -1.0;
    const auto mk = [&](int i, double o, double h, double l, double cl) {
        return Bar{o, h, l, cl, 1000.0, kStart + i * kStep};
    };
    const std::vector<Bar> bars = {
        mk(0, 200.0, 200.5, 199.5, 200.0),
        mk(1, 200.0, 200.5, 199.5, 200.0),
        mk(2, 200.0, 200.5, 199.5, 200.0),
        c.reversal_is_long
            ? mk(3, 199.5, 200.0, 168.0, 169.0)
            : mk(3, 200.5, 232.0, 200.0, 231.0),
        c.reversal_is_long
            ? mk(4, 169.0, 169.5, 168.5, 169.0)
            : mk(4, 231.0, 231.5, 230.5, 231.0),
    };
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const double expected_before = c.from_flat_control ? 0.0 : -dir * 1.0;
    if (!host.last_error().empty() || !near(host.pos_before, expected_before)) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' pos_before=%g expected=%g\n",
                     c.name, host.last_error().c_str(), host.pos_before, expected_before);
        return 2;
    }

    const double expected_qty = c.from_flat_control ? 1.0 : 2.0;
    const double expected_after = dir * expected_qty;
    const double expected_pnl = -31.45 * expected_qty;
    const std::size_t expected_trades = c.from_flat_control ? 1U : 2U;

    bool ok = near(host.pos_after, expected_after)
        && near(host.pos_final, 0.0)
        && host.closed_trade_count() == expected_trades;
    if (ok) {
        const Trade last = host.get_trade(static_cast<int>(expected_trades - 1));
        ok = last.entry_id == "New" && last.exit_id == "NewX"
            && last.is_long == c.reversal_is_long
            && near(last.qty, expected_qty) && near(last.pnl, expected_pnl);
        if (!c.from_flat_control) {
            const Trade first = host.get_trade(0);
            ok = ok && first.entry_id == "Old" && first.exit_id == "Close entry(s) order Old"
                && near(first.qty, 1.0);
        }
    }
    std::printf("%s %s: pos_after=%g (expected %g) trades=%zu\n",
                ok ? "PASS" : "FAIL", c.name, host.pos_after, expected_after,
                host.closed_trade_count());
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"short-close-then-long-entry", true, false},
        {"long-close-then-short-entry", false, false},
        {"flat-long-control", true, true},
        {"flat-short-control", false, true},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
