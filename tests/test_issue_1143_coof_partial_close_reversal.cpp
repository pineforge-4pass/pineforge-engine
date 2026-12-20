// Issue #1143: with calc_on_order_fills enabled and process_orders_on_close off,
// an opposite market entry placed after a same-bar partial strategy.close()
// reverses the remaining opposite position rather than netting by its own qty.
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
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

struct ExpectedTrade {
    const char* entry_id;
    const char* exit_id;
    bool is_long;
    double qty;
    int entry_bar;
    int exit_bar;
};

struct Case {
    const char* name;
    bool long_first;
    bool control_no_close;
    bool two_lots_only;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 3;
        cfg.process_orders_on_close = false;
        cfg.calc_on_order_fills = true;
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
        if (i == 0 && near(live_position_size(), 0.0) && closed_trade_count() == 0) {
            strategy_entry("base", c_.long_first, kNaN, kNaN, 1.0);
        }
        if (i == 1 && (!c_.two_lots_only || std::fabs(live_position_size()) < 2.0)) {
            strategy_entry("extra", c_.long_first, kNaN, kNaN, 1.0);
        }
        if (i == 3) {
            pos_before = live_position_size();
            if (!c_.control_no_close) strategy_close("base");
            strategy_entry("turn", !c_.long_first, kNaN, kNaN, 1.0);
        }
        if (i == 5) pos_after = live_position_size();
        if (i == 6) strategy_close_all();
        if (i == 8) pos_final = live_position_size();
    }

    const Case& c_;
    double pos_before = kNaN;
    double pos_after = kNaN;
    double pos_final = kNaN;
};

std::vector<ExpectedTrade> expected_trades_for(const Case& c) {
    const char* first_exit = c.control_no_close ? "turn" : "Close entry(s) order base";
    std::vector<ExpectedTrade> expected;
    expected.push_back({"base", first_exit, c.long_first, 1.0, 1, 4});
    expected.push_back({"extra", "turn", c.long_first, 1.0, 1, 4});
    if (!c.two_lots_only) {
        expected.push_back({"extra", "turn", c.long_first, 1.0, 1, 4});
    }
    expected.push_back({"turn", "Close position order", !c.long_first, 1.0, 4, 7});
    return expected;
}

int run_case(const Case& c) {
    std::vector<Bar> bars;
    bars.reserve(9);
    for (int i = 0; i < 9; ++i) {
        bars.push_back(Bar{200.0, 200.5, 199.5, 200.0, 1000.0,
                           kStart + static_cast<std::int64_t>(i) * kStep});
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const double side = c.long_first ? 1.0 : -1.0;
    const double expected_before = side * (c.two_lots_only ? 2.0 : 3.0);
    if (!host.last_error().empty() || !near(host.pos_before, expected_before)) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' pos_before=%g expected=%g\n",
                     c.name, host.last_error().c_str(), host.pos_before, expected_before);
        return 2;
    }

    const double expected_after = -side * 1.0;
    const std::vector<ExpectedTrade> expected = expected_trades_for(c);

    bool ok = near(host.pos_after, expected_after)
        && near(host.pos_final, 0.0)
        && host.closed_trade_count() == expected.size();
    if (ok) {
        for (std::size_t idx = 0; idx < expected.size(); ++idx) {
            const Trade t = host.get_trade(static_cast<int>(idx));
            const ExpectedTrade& e = expected[idx];
            if (t.entry_id != e.entry_id || t.exit_id != e.exit_id
                || t.is_long != e.is_long || !near(t.qty, e.qty)
                || t.entry_bar_index != e.entry_bar || t.exit_bar_index != e.exit_bar) {
                ok = false;
                break;
            }
        }
    }
    std::printf("%s %s: pos_after=%g (expected %g) pos_final=%g trades=%zu (expected %zu)\n",
                ok ? "PASS" : "FAIL", c.name, host.pos_after, expected_after,
                host.pos_final, host.closed_trade_count(), expected.size());
    if (!ok) {
        for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
            const Trade t = host.get_trade(static_cast<int>(idx));
            std::printf("  trade[%zu]: entry=%s exit=%s long=%d qty=%g bars=%d->%d\n",
                        idx, t.entry_id.c_str(), t.exit_id.c_str(), t.is_long ? 1 : 0,
                        t.qty, t.entry_bar_index, t.exit_bar_index);
        }
    }
    return ok ? 0 : 1;
}
} // namespace

int main() {
    // TradingView's book for #1143 is the two-lot pair (xc1_two_lots / xc2_two_lots);
    // the three-lot xc1 / xc2 rows reproduce the issue's engine figure (+1 / -1 before the fix).
    const Case cases[] = {
        {"xc1", true, false, false},
        {"xc2", false, false, false},
        {"xk1", true, true, false},
        {"xc1_two_lots", true, false, true},
        {"xc2_two_lots", false, false, true},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
