// A29 CHECK-parity native-route twin. Base body copied from ab9714be;
// rewrite only owner-private drives/reads while retaining literal checks.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define PendingOrder L4dPendingOrder
#define pending_orders_ l4d_pending_rows()
#define OrderType L4dOrderType
#define ShortSeedCollisionRole L4dShortSeedRole
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

// With process_orders_on_close a short's exit is tested against the close on
// its NEAREST TICK, as on TradingView, not against the raw close. The prices
// are made up. Each panel has four bars; the levels that already rest miss the
// third one, and the exit that is issued anew at its close owns the fill.
//   0  Close 9.675 counts as 9.68 and skips the limit of 9.678, which stands on
//      9.67. The raw close would reach it. The next bar's limit of 9.684 stands
//      on 9.68 and trades there.
//   1  Close 9.685 counts as 9.69 and reaches the stop of 9.687, which stands on
//      9.69. The raw close would not.
//   2  Close 9.655 counts as 9.65 and reaches the limit of 9.652, which stands
//      on 9.65. The raw close would not.
// A half cent has no exact double, so the quotient decides, not the decimal
// text: 9.675 / 0.01 is 967.5 and 9.685 / 0.01 is 968.5, both go up, but
// 9.655 / 0.01 is 965.4999999999999 and goes down.
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;
static int passed = 0, failed = 0;
#define CHECK(x) do { if (x) ++passed; else { \
    ++failed; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
} } while (0)

namespace {
constexpr double N = std::numeric_limits<double>::quiet_NaN();
bool near(double a, double b) { return std::abs(a-b) < 1e-8; }
enum class Guard { None, FreshId, Competing, Partial, Long, Coof,
                   NonPooc, Slip, Fx, EntryBar };

struct Panel {
    double entry, old_stop, old_limit, new_stop, new_limit;
    double next_stop, next_limit, expected_exit;
    int expected_bar;
    std::vector<Bar> bars;
};

// expectation corrected: the prices of the old bars -> those below, because the prices are made up.
Panel panel(int n) {
    if (n == 0) return {9.80,9.860,9.672,9.850,9.678,
        9.840,9.684,9.68,3,{
        {9.80,9.80,9.80,9.80,1,1000},
        {9.72,9.72,9.70,9.70,1,2000},
        {9.70,9.70,9.675,9.675,1,3000},
        {9.68,9.68,9.675,9.675,1,4000}}};
    if (n == 1) return {9.60,9.692,9.450,9.687,9.460,
        9.688,9.460,9.69,2,{
        {9.60,9.60,9.60,9.60,1,1000},
        {9.65,9.68,9.65,9.67,1,2000},
        {9.67,9.69,9.66,9.685,1,3000},
        {9.68,9.68,9.63,9.64,1,4000}}};
    return {9.80,9.870,9.648,9.860,9.652,
        9.850,9.654,9.65,2,{
        {9.80,9.80,9.80,9.80,1,1000},
        {9.73,9.73,9.70,9.71,1,2000},
        {9.71,9.72,9.655,9.655,1,3000},
        {9.66,9.66,9.62,9.64,1,4000}}};
}

class CloseTickProbe : public pineforge::source::PineStrategyHost {
public:
    CloseTickProbe(Panel data, Guard guard = Guard::None, bool unbound = false)
        : p_(std::move(data)), guard_(guard), unbound_(unbound) {
        initial_capital_ = 100000;
        margin_long_ = margin_short_ = 100;
        pyramiding_ = 0;
        qty_step_ = 1;
        syminfo_.pointvalue = 1;
        set_syminfo_mintick(.01);
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = .05;
        process_orders_on_close_ = guard != Guard::NonPooc;
        calc_on_order_fills_ = guard == Guard::Coof;
        slippage_ = guard == Guard::Slip ? 1 : 0;
        account_currency_fx_ = guard == Guard::Fx ? 2 : 1;
    }
    void on_source_bar(const Bar& b) override {
        const int seed_bar = guard_ == Guard::EntryBar ? 2 : 0;
        if (bar_index_ == seed_bar && position_side_ == PositionSide::FLAT
            && trades_.empty())
            strategy_entry("E", guard_ == Guard::Long, N, N, 1);
        if (bar_index_ >= 1 && position_side_ != PositionSide::FLAT) {
            if (bar_index_ == 2 && guard_ == Guard::FreshId)
                strategy_cancel("X");
            if (guard_ == Guard::Competing)
                strategy_order("Idle", true, 1, N, 1000);
            const double stop = bar_index_ == 1 ? p_.old_stop
                : (bar_index_ == 2 ? p_.new_stop : p_.next_stop);
            const double limit = bar_index_ == 1 ? p_.old_limit
                : (bar_index_ == 2 ? p_.new_limit : p_.next_limit);
            // A script can issue the brackets of both directions at each close.
            // This other parent never opened in this position cycle.
            if (unbound_)
                strategy_exit("Opposite", "Other", limit, stop);
            strategy_exit("X", "E", limit, stop, N, N, N,
                guard_ == Guard::Partial ? 50 : 100, "X");
        }
        seen_close = b.close;
    }
    double remaining() const { return position_qty_; }
    uint64_t fills() const { return broker_fill_event_seq_; }
    double seen_close = N;
private:
    Panel p_;
    Guard guard_;
    bool unbound_;
};

void positive(int n, bool unbound) {
    const auto d = panel(n);
    CloseTickProbe p(d, Guard::None, unbound);
    for (int repeat = 0; repeat < 2; ++repeat) {
        p.run(d.bars.data(), d.bars.size());
        CHECK(p.last_error().empty());
        CHECK(p.trade_count() == 1);
        CHECK(p.fills() == 2);
        CHECK(near(p.seen_close, d.bars.back().close));
        if (p.trade_count() != 1) continue;
        const auto& t = p.get_trade(0);
        CHECK(t.entry_bar_index == 0);
        CHECK(t.exit_bar_index == d.expected_bar);
        CHECK(near(t.entry_price, d.entry));
        CHECK(near(t.exit_price, d.expected_exit));
        CHECK(near(t.qty, 1));
        CHECK(!t.is_long);
        CHECK(t.exit_id == "X");
        CHECK(near(t.commission, (d.entry+d.expected_exit)*.0005));
        CHECK(near(t.pnl, d.entry-d.expected_exit-t.commission));
    }
}

// Signatures are compared with the unchanged parent's matching headers/lib.
// These excluded synthetic inputs characterize existing behavior only.
void guards() {
    for (Guard g : {Guard::FreshId, Guard::Competing, Guard::Partial,
                    Guard::Long, Guard::Coof, Guard::NonPooc, Guard::Slip,
                    Guard::Fx, Guard::EntryBar}) {
        for (int n = 0; n < 3; ++n) {
            const auto d = panel(n);
            CloseTickProbe p(d, g);
            p.run(d.bars.data(), d.bars.size());
            CHECK(p.last_error().empty());
            std::printf("guard %d panel %d trades %d fills %llu remaining %.9f",
                static_cast<int>(g), n, p.trade_count(),
                static_cast<unsigned long long>(p.fills()), p.remaining());
            for (int i = 0; i < p.trade_count(); ++i) {
                const auto& t = p.get_trade(i);
                std::printf(" | %d,%d,%.9f,%.9f,%.9f,%.9f",
                    t.entry_bar_index,t.exit_bar_index,t.entry_price,t.exit_price,t.qty,t.pnl);
            }
            std::puts("");
        }
    }
}
} // namespace

int main(int argc, char**) {
    if (argc == 1) for (int i = 0; i < 3; ++i) {
        positive(i, false);
        positive(i, true);
    }
    guards();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost
