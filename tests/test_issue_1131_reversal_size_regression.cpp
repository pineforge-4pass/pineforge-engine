// Refs #1131 (narrow reversal-size regression fix after #1010): under
// process_orders_on_close with pyramiding=0, a named strategy.close() followed
// by an explicit-qty opposite market entry doubles the reversal quantity only
// when a strategy.cancel() names an exit leg belonging to that closed entry
// (controls k1/k2). Bracket-free closes (c01/c02), cancels of an unrelated id
// (c13/c14), and strategy.cancel_all() (c15/c16) open one lot, matching
// the position and trade quantities read on TradingView.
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

enum class Mode {
    BracketFree,
    CancelUnrelated,
    CancelAll,
    Control1010Known,
};

struct ExpectedTrade {
    const char* entry_id;
    const char* exit_id;
    bool is_long;
    double qty;
};

struct Case {
    const char* tag;
    const char* name;
    bool target_is_long;
    Mode mode;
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
        const double dir = c_.target_is_long ? 1.0 : -1.0;
        if (i == 0) {
            strategy_entry("Old", !c_.target_is_long, kNaN, kNaN, 1.0);
            if (c_.mode != Mode::BracketFree) {
                strategy_exit("OldX", "Old", 200.0 - dir * 50.0, 200.0 + dir * 50.0);
            }
        }
        if (i == 1) {
            pos_before = live_position_size();
            strategy_close("Old");
            if (c_.mode == Mode::Control1010Known) strategy_cancel("OldX");
            else if (c_.mode == Mode::CancelUnrelated) strategy_cancel("Unrelated");
            else if (c_.mode == Mode::CancelAll) strategy_cancel_all();
            strategy_entry("New", c_.target_is_long, kNaN, kNaN, 1.0);
        }
        if (i == 2) {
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

std::vector<ExpectedTrade> expected_trades_for(const Case& c) {
    const bool old_long = !c.target_is_long;
    switch (c.mode) {
    case Mode::Control1010Known:
        return {
            {"Old", "__close__Old", old_long, 1.0},
            {"New", "__close__", c.target_is_long, 2.0},
        };
    case Mode::CancelAll:
        // Note: on TradingView, strategy.cancel_all() also
        // withdraws the queued POOC strategy.close("Old"), so Old's exit_id is
        // "New" rather than "__close__Old". That separate #1057 / c17-c18
        // behavior stays untouched in this narrow reversal-size fix; position
        // and both trade quantities match TradingView.
        return {
            {"Old", "__close__Old", old_long, 1.0},
            {"New", "__close__", c.target_is_long, 1.0},
        };
    case Mode::BracketFree:
    case Mode::CancelUnrelated:
        return {
            {"Old", "__close__Old", old_long, 1.0},
            {"New", "__close__", c.target_is_long, 1.0},
        };
    }
    return {};
}

int run_case(const Case& c) {
    const double dir = c.target_is_long ? 1.0 : -1.0;
    const auto mk = [&](int i, double o, double h, double l, double cl) {
        return Bar{o, h, l, cl, 1000.0, kStart + i * kStep};
    };
    const std::vector<Bar> bars = {
        mk(0, 200.0, 200.5, 199.5, 200.0),
        mk(1, 200.0, 200.5, 199.5, 200.0),
        mk(2, 200.0, 200.5, 199.5, 200.0),
        c.target_is_long
            ? mk(3, 199.5, 200.0, 168.0, 169.0)
            : mk(3, 200.5, 232.0, 200.0, 231.0),
        c.target_is_long
            ? mk(4, 169.0, 169.5, 168.5, 169.0)
            : mk(4, 231.0, 231.5, 230.5, 231.0),
    };
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const double expected_before = -dir * 1.0;
    if (!host.last_error().empty() || !near(host.pos_before, expected_before)) {
        std::fprintf(stderr, "NOT COMPARED %s %s: error='%s' pos_before=%g expected=%g\n",
                     c.tag, c.name, host.last_error().c_str(), host.pos_before, expected_before);
        return 2;
    }

    const std::vector<ExpectedTrade> expected = expected_trades_for(c);
    bool ok = near(host.pos_after, c.expected_after)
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
    std::printf("%s %s %s: pos_after=%g (expected %g) trades=%zu (expected %zu)\n",
                ok ? "PASS" : "FAIL", c.tag, c.name, host.pos_after, c.expected_after,
                host.closed_trade_count(), expected.size());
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
        {"c01", "bracket-free-pyr0-explicit-short-to-long", true, Mode::BracketFree, 1.0},
        {"c02", "bracket-free-pyr0-explicit-long-to-short", false, Mode::BracketFree, -1.0},
        {"c13", "cancel-unrelated-short-to-long", true, Mode::CancelUnrelated, 1.0},
        {"c14", "cancel-unrelated-long-to-short", false, Mode::CancelUnrelated, -1.0},
        {"c15", "cancel-all-short-to-long", true, Mode::CancelAll, 1.0},
        {"c16", "cancel-all-long-to-short", false, Mode::CancelAll, -1.0},
        {"k1", "control-1010-known-short-to-long", true, Mode::Control1010Known, 2.0},
        {"k2", "control-1010-known-long-to-short", false, Mode::Control1010Known, -2.0},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
