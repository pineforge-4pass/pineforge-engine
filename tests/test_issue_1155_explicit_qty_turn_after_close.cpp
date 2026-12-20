// Issue #1155: with process_orders_on_close on and pyramiding 0, two lots of
// one side are open, one from strategy.entry("Old") and one from
// strategy.order("Extra"). On one bar the script calls strategy.close("Old")
// and then an opposite strategy.entry("New") with an explicit qty of 1. The
// entry reverses as it does with the default quantity: Old is closed by its
// close order, Extra is closed by New, and New opens its own 1 unit on the
// other side, in both directions.
//
// The strategy and bars follow tests/test_issue_1131_close_reversal_remainder.cpp,
// whose c09/c10 rows run the same calls with a cancelled bracket added.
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
    const char* name;
    bool target_is_long;
    bool explicit_qty;
    bool check_trades;
};

class Script final : public source::PineStrategyHost {
public:
    explicit Script(const Case& c) : c_(c) {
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
        const bool old_long = !c_.target_is_long;
        if (i == 0) strategy_entry("Old", old_long, kNaN, kNaN, 1.0);
        if (i == 1) strategy_order("Extra", old_long, 1.0);
        if (i == 2) {
            pos_before = live_position_size();
            strategy_close("Old");
            strategy_entry("New", c_.target_is_long, kNaN, kNaN,
                           c_.explicit_qty ? 1.0 : kNaN);
        }
        if (i == 3) {
            pos_after = live_position_size();
            strategy_close_all();
        }
        if (i == 4) pos_final = live_position_size();
    }

    const Case& c_;
    double pos_before = kNaN;
    double pos_after = kNaN;
    double pos_final = kNaN;
};

int run_case(const Case& c) {
    std::vector<Bar> bars;
    for (int i = 0; i < 5; ++i) {
        bars.push_back(Bar{200.0, 200.5, 199.5, 200.0, 1000.0, kStart + i * kStep});
    }
    Script script(c);
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const double dir = c.target_is_long ? 1.0 : -1.0;
    const double expected_before = -2.0 * dir;
    if (!script.last_error().empty() || !near(script.pos_before, expected_before)) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' position before the turn=%g"
                     " expected=%g\n", c.name, script.last_error().c_str(), script.pos_before,
                     expected_before);
        return 2;
    }

    bool ok = near(script.pos_after, dir) && near(script.pos_final, 0.0);
    const bool old_long = !c.target_is_long;
    const std::vector<ExpectedTrade> expected = {
        {"Old", "Close entry(s) order Old", old_long, 1.0},
        {"Extra", "New", old_long, 1.0},
        {"New", "Close position order", c.target_is_long, 1.0},
    };
    if (c.check_trades) {
        ok = ok && script.closed_trade_count() == expected.size();
        for (std::size_t idx = 0; ok && idx < expected.size(); ++idx) {
            const Trade got = script.get_trade(static_cast<int>(idx));
            const ExpectedTrade& want = expected[idx];
            if (got.entry_id != want.entry_id || got.exit_id != want.exit_id
                || got.is_long != want.is_long || !near(got.qty, want.qty)) {
                ok = false;
            }
        }
    }
    std::printf("%s %s: position on bar 3=%g (expected %g) trades=%zu\n",
                ok ? "PASS" : "FAIL", c.name, script.pos_after, dir,
                script.closed_trade_count());
    if (!ok) {
        for (std::size_t idx = 0; idx < script.closed_trade_count(); ++idx) {
            const Trade got = script.get_trade(static_cast<int>(idx));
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
        // Red rows. Measured on TradingView with owned scripts (#1155, 2026-12-08): Old is
        // closed by its close order, Extra is closed by New, and New opens 1 on
        // the other side; the position on bar 3 is +1 (short to long).
        {"red-short-to-long", true, true, true},
        // Measured on TradingView with owned scripts (#1155, 2026-12-08): the mirror ends
        // at -1 (long to short), with the same trade list on the other sides.
        {"red-long-to-short", false, true, true},
        // Guard rows, the issue's control: New with no qty (the default
        // quantity, also 1). Measured on TradingView with owned scripts
        // (#1155, 2026-12-08): +1 / -1, which the engine already gives.
        {"guard-default-qty-short-to-long", true, false, false},
        {"guard-default-qty-long-to-short", false, false, false},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
