// Issue #1131 (follow-up to #1010): process_orders_on_close close-then-reverse
// sizing and trade-list parity against TradingView readings, one reading per
// case (c01-c18 and controls k1-k8; every case asserts both position and
// exact closed trade list).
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
    CloseThenCancelAll,
    Control1010Known,
    ControlPlainReversal,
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
    bool explicit_qty;
    bool pooc;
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
        cfg.process_orders_on_close = c.pooc;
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
        const double q = c_.explicit_qty ? 1.0 : kNaN;
        if (c_.mode == Mode::CloseThenCancelAll) {
            if (i == 0) strategy_entry("Old", c_.target_is_long, kNaN, kNaN, q);
            if (i == 1) {
                pos_before = live_position_size();
                strategy_close("Old");
                strategy_cancel_all();
            }
            if (i == 2) {
                pos_after = live_position_size();
                strategy_close_all();
            }
            if (i == 4) pos_final = live_position_size();
            return;
        }
        if (i == 0) {
            strategy_entry("Old", !c_.target_is_long, kNaN, kNaN, q);
            const bool has_old_bracket = c_.mode != Mode::BracketFree
                && c_.mode != Mode::ControlPlainReversal;
            if (has_old_bracket) {
                strategy_exit("OldX", "Old", 200.0 - dir * 50.0, 200.0 + dir * 50.0);
            }
        }
        if (c_.mode == Mode::PartialCloseCancel
            || c_.mode == Mode::PartialCloseCancelFlattenedByOrder) {
            if (i == 1) strategy_order("Extra", !c_.target_is_long, 1.0);
            if (i == 2) {
                pos_before = live_position_size();
                strategy_close("Old");
                strategy_cancel("OldX");
                if (c_.mode == Mode::PartialCloseCancelFlattenedByOrder) {
                    strategy_order("Trim", c_.target_is_long, 2.0);
                }
                strategy_entry("New", c_.target_is_long, kNaN, kNaN, 1.0);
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
            if (c_.mode != Mode::ControlPlainReversal) strategy_close("Old");
            if (c_.mode == Mode::Control1010Known) strategy_cancel("OldX");
            else if (c_.mode == Mode::CancelUnrelated) strategy_cancel("Unrelated");
            else if (c_.mode == Mode::CancelAll) strategy_cancel_all();
            strategy_entry("New", c_.target_is_long, kNaN, kNaN, q);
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
    case Mode::CloseThenCancelAll:
        return {{"Old", "Close position order", c.target_is_long, 1.0}};
    case Mode::PartialCloseCancel:
        return {
            {"Old", "Close entry(s) order Old", old_long, 1.0},
            {"Extra", "New", old_long, 1.0},
            {"New", "Close position order", c.target_is_long, 2.0},
        };
    case Mode::PartialCloseCancelFlattenedByOrder:
        return {
            {"Old", "Close entry(s) order Old", old_long, 1.0},
            {"Extra", "Trim", old_long, 1.0},
            {"Trim", "Close position order", c.target_is_long, 1.0},
            {"New", "Close position order", c.target_is_long, 1.0},
        };
    case Mode::Control1010Known:
        return {
            {"Old", "Close entry(s) order Old", old_long, 1.0},
            {"New", "Close position order", c.target_is_long, 2.0},
        };
    case Mode::CancelAll:
    case Mode::ControlPlainReversal:
        return {
            {"Old", "New", old_long, 1.0},
            {"New", "Close position order", c.target_is_long, 1.0},
        };
    case Mode::BracketFree:
    case Mode::CancelUnrelated:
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

    const bool two_lot = c.mode == Mode::PartialCloseCancel
        || c.mode == Mode::PartialCloseCancelFlattenedByOrder;
    const double expected_before = c.mode == Mode::CloseThenCancelAll
        ? dir * 1.0
        : (two_lot ? -dir * 2.0 : -dir * 1.0);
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
        {"c01", "bracket-free-pyr0-explicit-short-to-long", true, Mode::BracketFree, 0, true, true, 1.0},
        {"c02", "bracket-free-pyr0-explicit-long-to-short", false, Mode::BracketFree, 0, true, true, -1.0},
        {"c03", "bracket-free-pyr0-default-short-to-long", true, Mode::BracketFree, 0, false, true, 1.0},
        {"c04", "bracket-free-pyr0-default-long-to-short", false, Mode::BracketFree, 0, false, true, -1.0},
        {"c05", "bracket-free-pyr1-explicit-short-to-long", true, Mode::BracketFree, 1, true, true, 1.0},
        {"c06", "bracket-free-pyr1-explicit-long-to-short", false, Mode::BracketFree, 1, true, true, -1.0},
        {"c07", "bracket-free-pyr1-default-short-to-long", true, Mode::BracketFree, 1, false, true, 1.0},
        {"c08", "bracket-free-pyr1-default-long-to-short", false, Mode::BracketFree, 1, false, true, -1.0},
        {"c09", "partial-close-cancel-short-to-long", true, Mode::PartialCloseCancel, 0, true, true, 2.0},
        {"c10", "partial-close-cancel-long-to-short", false, Mode::PartialCloseCancel, 0, true, true, -2.0},
        {"c11", "partial-close-cancel-flat-by-order-short-to-long", true, Mode::PartialCloseCancelFlattenedByOrder, 0, true, true, 2.0},
        {"c12", "partial-close-cancel-flat-by-order-long-to-short", false, Mode::PartialCloseCancelFlattenedByOrder, 0, true, true, -2.0},
        {"c13", "cancel-unrelated-short-to-long", true, Mode::CancelUnrelated, 0, true, true, 1.0},
        {"c14", "cancel-unrelated-long-to-short", false, Mode::CancelUnrelated, 0, true, true, -1.0},
        {"c15", "cancel-all-short-to-long", true, Mode::CancelAll, 0, true, true, 1.0},
        {"c16", "cancel-all-long-to-short", false, Mode::CancelAll, 0, true, true, -1.0},
        {"c17", "pooc-close-then-cancel-all-long", true, Mode::CloseThenCancelAll, 0, true, true, 1.0},
        {"c18", "pooc-close-then-cancel-all-short", false, Mode::CloseThenCancelAll, 0, true, true, -1.0},
        {"k1", "control-1010-known-short-to-long", true, Mode::Control1010Known, 0, true, true, 2.0},
        {"k2", "control-1010-known-long-to-short", false, Mode::Control1010Known, 0, true, true, -2.0},
        {"k3", "control-plain-reversal-pyr0-short-to-long", true, Mode::ControlPlainReversal, 0, true, true, 1.0},
        {"k4", "control-plain-reversal-pyr0-long-to-short", false, Mode::ControlPlainReversal, 0, true, true, -1.0},
        {"k5", "control-plain-reversal-pyr1-short-to-long", true, Mode::ControlPlainReversal, 1, true, true, 1.0},
        {"k6", "control-plain-reversal-pyr1-long-to-short", false, Mode::ControlPlainReversal, 1, true, true, -1.0},
        {"k7", "no-pooc-close-then-cancel-all-long", true, Mode::CloseThenCancelAll, 0, true, false, 1.0},
        {"k8", "no-pooc-close-then-cancel-all-short", false, Mode::CloseThenCancelAll, 0, true, false, -1.0},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
