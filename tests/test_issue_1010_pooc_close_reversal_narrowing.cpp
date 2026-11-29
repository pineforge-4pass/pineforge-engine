// Issue #1010 (narrowing rows): under process_orders_on_close, deferred-flip
// doubling is restricted to a whole-position named close followed by
// cancelling the old position's exit; bracket-free reversals (pyramiding 0 and
// 1, explicit and default qty), partial-close + cancel rows (both reversing
// the residual lot and flattened before the entry), unrelated cancels, and
// cancel_all all open 1 unit in both directions.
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
    PartialCloseCancel,
    PartialCloseCancelFlattenedByOrder,
    CancelUnrelated,
    CancelAll,
};

struct Case {
    const char* name;
    bool reversal_is_long;
    Mode mode;
    int pyramiding;
    bool explicit_qty;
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
        const double dir = c_.reversal_is_long ? 1.0 : -1.0;
        const double q = c_.explicit_qty ? 1.0 : kNaN;
        if (i == 0) {
            strategy_entry("Old", !c_.reversal_is_long, kNaN, kNaN, q);
            if (c_.mode != Mode::BracketFree) {
                strategy_exit("OldX", "Old", 200.0 - dir * 50.0, 200.0 + dir * 50.0);
            }
        }
        if (c_.mode == Mode::PartialCloseCancel
            || c_.mode == Mode::PartialCloseCancelFlattenedByOrder) {
            if (i == 1) strategy_order("Extra", !c_.reversal_is_long, 1.0);
            if (i == 2) {
                pos_before = live_position_size();
                strategy_close("Old");
                strategy_cancel("OldX");
                if (c_.mode == Mode::PartialCloseCancelFlattenedByOrder) {
                    strategy_order("Trim", c_.reversal_is_long, 2.0);
                }
                strategy_entry("New", c_.reversal_is_long, kNaN, kNaN, 1.0);
            }
            if (i == 3) {
                pos_after = live_position_size();
                strategy_close_all();
            }
            if (i == 4) pos_final = live_position_size();
            return;
        }
        if (i == 1) {
            pos_before = live_position_size();
            strategy_close("Old");
            if (c_.mode == Mode::CancelUnrelated) strategy_cancel("Unrelated");
            else if (c_.mode == Mode::CancelAll) strategy_cancel_all();
            strategy_entry("New", c_.reversal_is_long, kNaN, kNaN, q);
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

    const bool two_lot = c.mode == Mode::PartialCloseCancel
        || c.mode == Mode::PartialCloseCancelFlattenedByOrder;
    const double expected_before = two_lot ? -dir * 2.0 : -dir * 1.0;
    if (!host.last_error().empty() || !near(host.pos_before, expected_before)) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' pos_before=%g expected=%g\n",
                     c.name, host.last_error().c_str(), host.pos_before, expected_before);
        return 2;
    }

    const double expected_qty = 1.0;
    const double expected_after = dir * expected_qty;
    const std::size_t expected_trades = two_lot ? 3U : 2U;

    bool ok = near(host.pos_after, expected_after)
        && near(host.pos_final, 0.0)
        && host.closed_trade_count() == expected_trades;
    if (ok) {
        const Trade last = host.get_trade(static_cast<int>(expected_trades - 1));
        ok = last.entry_id == "New" && last.exit_id == "__close__"
            && last.is_long == c.reversal_is_long
            && near(last.qty, expected_qty);
        const Trade first = host.get_trade(0);
        if (c.mode == Mode::PartialCloseCancelFlattenedByOrder) {
            const Trade mid = host.get_trade(1);
            ok = ok && first.entry_id == "Old" && first.exit_id == "Trim"
                && near(first.qty, 1.0)
                && mid.entry_id == "Extra" && mid.exit_id == "Trim"
                && near(mid.qty, 1.0);
        } else {
            ok = ok && first.entry_id == "Old" && first.exit_id == "__close__Old"
                && near(first.qty, 1.0);
            if (c.mode == Mode::PartialCloseCancel) {
                const Trade mid = host.get_trade(1);
                ok = ok && mid.entry_id == "Extra" && mid.exit_id == "New"
                    && near(mid.qty, 1.0);
            }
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
        {"bracket-free-pyr0-explicit-short-to-long", true, Mode::BracketFree, 0, true},
        {"bracket-free-pyr0-explicit-long-to-short", false, Mode::BracketFree, 0, true},
        {"bracket-free-pyr0-default-short-to-long", true, Mode::BracketFree, 0, false},
        {"bracket-free-pyr0-default-long-to-short", false, Mode::BracketFree, 0, false},
        {"bracket-free-pyr1-explicit-short-to-long", true, Mode::BracketFree, 1, true},
        {"bracket-free-pyr1-explicit-long-to-short", false, Mode::BracketFree, 1, true},
        {"bracket-free-pyr1-default-short-to-long", true, Mode::BracketFree, 1, false},
        {"bracket-free-pyr1-default-long-to-short", false, Mode::BracketFree, 1, false},
        {"partial-close-cancel-short-to-long", true, Mode::PartialCloseCancel, 0, true},
        {"partial-close-cancel-long-to-short", false, Mode::PartialCloseCancel, 0, true},
        {"partial-close-cancel-flat-by-order-short-to-long", true, Mode::PartialCloseCancelFlattenedByOrder, 0, true},
        {"partial-close-cancel-flat-by-order-long-to-short", false, Mode::PartialCloseCancelFlattenedByOrder, 0, true},
        {"cancel-unrelated-short-to-long", true, Mode::CancelUnrelated, 0, true},
        {"cancel-unrelated-long-to-short", false, Mode::CancelUnrelated, 0, true},
        {"cancel-all-short-to-long", true, Mode::CancelAll, 0, true},
        {"cancel-all-long-to-short", false, Mode::CancelAll, 0, true},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
