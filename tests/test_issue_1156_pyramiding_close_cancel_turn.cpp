// Refs #1156 (follow-up to #1010 and #1131): under process_orders_on_close, a
// turn bar that closes one lot by strategy.close, cancels that lot's exit and
// then places an opposite explicit-qty market strategy.entry, while a second
// lot on the same side stays open, opens the new entry's own quantity plus the
// book held before the close at pyramiding 1 and above, as it already does at
// pyramiding 0 (t1-t4), with controls (k1-k4).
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

enum class Mode {
    // Second lot by strategy.order "Extra"; turn bar: close Old, cancel OldX,
    // opposite entry New.
    SecondLotByOrder,
    // Second lot by strategy.entry "Old2"; turn bar as above.
    SecondLotByEntry,
    // One lot, no exit, no cancel: close Old, then opposite entry New.
    BracketFree,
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
    int pyramiding;
    double expected_after;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = c.pyramiding;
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
        if (c_.mode == Mode::BracketFree) {
            if (i == 0) strategy_entry("Old", !c_.target_is_long, kNaN, kNaN, 1.0);
            if (i == 1) {
                pos_before = live_position_size();
                strategy_close("Old");
                strategy_entry("New", c_.target_is_long, kNaN, kNaN, 1.0);
            }
            if (i == 2) {
                pos_after = live_position_size();
                strategy_close_all();
            }
            if (i == 4) pos_final = live_position_size();
            return;
        }
        if (i == 0) {
            strategy_entry("Old", !c_.target_is_long, kNaN, kNaN, 1.0);
            strategy_exit("OldX", "Old", 200.0 - dir * 50.0, 200.0 + dir * 50.0);
        }
        if (i == 1) {
            if (c_.mode == Mode::SecondLotByOrder) {
                strategy_order("Extra", !c_.target_is_long, 1.0);
            } else {
                strategy_entry("Old2", !c_.target_is_long, kNaN, kNaN, 1.0);
            }
        }
        if (i == 2) {
            pos_before = live_position_size();
            strategy_close("Old");
            strategy_cancel("OldX");
            strategy_entry("New", c_.target_is_long, kNaN, kNaN, 1.0);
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

std::vector<ExpectedTrade> expected_trades_for(const Case& c) {
    const bool old_long = !c.target_is_long;
    switch (c.mode) {
    case Mode::SecondLotByOrder:
        return {
            {"Old", "Close entry(s) order Old", old_long, 1.0},
            {"Extra", "New", old_long, 1.0},
            {"New", "Close position order", c.target_is_long, 2.0},
        };
    case Mode::SecondLotByEntry:
        return {
            {"Old", "Close entry(s) order Old", old_long, 1.0},
            {"Old2", "New", old_long, 1.0},
            {"New", "Close position order", c.target_is_long, 2.0},
        };
    case Mode::BracketFree:
        return {
            {"Old", "Close entry(s) order Old", old_long, 1.0},
            {"New", "Close position order", c.target_is_long, 1.0},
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

    const bool two_lot = c.mode != Mode::BracketFree;
    const double expected_before = two_lot ? -dir * 2.0 : -dir * 1.0;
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
        // TradingView: both directions. Pyramiding 1, second lot
        // by strategy.order: the close exits Old, New's fill exits Extra and
        // New opens two.
        {"t1", "pyr1-order-lot-close-cancel-turn-short-to-long", true, Mode::SecondLotByOrder, 1, 2.0},
        {"t2", "pyr1-order-lot-close-cancel-turn-long-to-short", false, Mode::SecondLotByOrder, 1, -2.0},
        // TradingView: both directions. Pyramiding 3, second lot
        // by strategy.entry: the close exits Old, New's fill exits Old2 and
        // New opens two.
        {"t3", "pyr3-entry-lot-close-cancel-turn-short-to-long", true, Mode::SecondLotByEntry, 3, 2.0},
        {"t4", "pyr3-entry-lot-close-cancel-turn-long-to-short", false, Mode::SecondLotByEntry, 3, -2.0},
        // Control: the t1 / t2 calls at pyramiding 0 (the #1131 c09 / c10 rows).
        {"k1", "control-pyr0-order-lot-close-cancel-turn-short-to-long", true, Mode::SecondLotByOrder, 0, 2.0},
        {"k2", "control-pyr0-order-lot-close-cancel-turn-long-to-short", false, Mode::SecondLotByOrder, 0, -2.0},
        // Control: close then reverse with no exit and no cancel at pyramiding 1
        // (the #1131 c05 / c06 rows): New opens its own quantity only.
        {"k3", "control-pyr1-bracket-free-close-turn-short-to-long", true, Mode::BracketFree, 1, 1.0},
        {"k4", "control-pyr1-bracket-free-close-turn-long-to-short", false, Mode::BracketFree, 1, -1.0},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
