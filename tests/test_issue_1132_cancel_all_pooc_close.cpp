// Refs #1132: strategy.cancel_all() after strategy.close("Old") on the same
// bar withdraws the queued close under process_orders_on_close = true
// (c17/c18), matching TradingView and the process_orders_on_close = false
// controls (k7/k8).
#include <pineforge/bar.hpp>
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
};

struct Case {
    const char* tag;
    const char* name;
    bool process_orders_on_close;
    bool is_long;
    double expected_after;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 0;
        cfg.process_orders_on_close = c.process_orders_on_close;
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
        if (i == 0) strategy_entry("Old", c_.is_long);
        if (i == 1) {
            pos_before = live_position_size();
            strategy_close("Old");
            strategy_cancel_all();
        }
        if (i == 2) {
            pos_after = live_position_size();
            trades_before_close_all = closed_trade_count();
            strategy_close_all();
        }
        if (i == 4) pos_final = live_position_size();
    }

    const Case& c_;
    double pos_before = kNaN;
    double pos_after = kNaN;
    double pos_final = kNaN;
    std::size_t trades_before_close_all = 0U;
};

int run_case(const Case& c) {
    std::vector<Bar> bars;
    bars.reserve(5);
    for (int i = 0; i < 5; ++i) {
        const double p = 200.0 + i;
        bars.push_back({p, p + 0.5, p - 0.5, p, 1000.0, kStart + i * kStep});
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const double expected_before = c.is_long ? 1.0 : -1.0;
    if (!host.last_error().empty() || !near(host.pos_before, expected_before)
        || std::isnan(host.pos_after) || std::isnan(host.pos_final)) {
        std::fprintf(
            stderr,
            "NOT COMPARED %s %s: error='%s' pos_before=%g expected=%g pos_after=%g pos_final=%g\n",
            c.tag, c.name, host.last_error().c_str(), host.pos_before, expected_before,
            host.pos_after, host.pos_final);
        return 2;
    }

    const std::vector<ExpectedTrade> expected = {
        {"Old", "Close position order", c.is_long, 1.0},
    };
    bool ok = near(host.pos_after, c.expected_after)
        && host.trades_before_close_all == 0U
        && near(host.pos_final, 0.0)
        && host.closed_trade_count() == expected.size();
    if (ok) {
        for (std::size_t idx = 0; idx < expected.size(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            const ExpectedTrade& want = expected[idx];
            if (got.entry_id != want.entry_id || got.exit_id != want.exit_id
                || got.is_long != want.is_long || !near(got.qty, want.qty)) {
                ok = false;
                break;
            }
        }
    }
    std::printf(
        "%s %s %s: pos_after=%g (expected %g) trades_bar2=%zu trades=%zu (expected %zu)\n",
        ok ? "PASS" : "FAIL", c.tag, c.name, host.pos_after, c.expected_after,
        host.trades_before_close_all, host.closed_trade_count(), expected.size());
    if (!ok) {
        for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            std::printf("  got[%zu]: entry=%s exit=%s side=%s qty=%g\n", idx,
                        got.entry_id.c_str(), got.exit_id.c_str(),
                        got.is_long ? "long" : "short", got.qty);
        }
    }
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"c17", "pooc-close-then-cancel-all-long", true, true, 1.0},
        {"c18", "pooc-close-then-cancel-all-short", true, false, -1.0},
        {"k7", "no-pooc-close-then-cancel-all-long", false, true, 1.0},
        {"k8", "no-pooc-close-then-cancel-all-short", false, false, -1.0},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
