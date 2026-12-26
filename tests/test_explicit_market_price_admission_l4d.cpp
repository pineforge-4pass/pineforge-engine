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

// An explicit market entry at a margin of 100 percent goes in if two things hold, at the tick price of the signal's
// close and again at that of the next open:
//   the cost: units * price, in ten digits, lies within the equity with all its digits;
//   the last bit: (the equity in ten digits) / units, in ten digits again, reaches the price. Both are doubles there,
//   and 121000 * 0.00001 lies one last bit above 1.21, while 127000 * 0.00001 is 1.27.
// Neither the side nor the fee changes that. The test does not recompute the rule.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>
using namespace pineforge;
namespace {
struct Case { const char* name; bool is_long; double capital, qty, signal, fill, fee; bool admitted; };
// Each row is played as a long and as a short, with a fee of 0.05 percent and without one.
// expectation corrected: the sizes and prices of the old rows -> those below, because the prices are made up.
const struct { const char* name; double capital, qty, signal, fill; bool admitted; } rows[] = {
    // 1700000.32 * 1.21 = 2057000.3872, and the cost is 2057000.387. Of the equity, 2057000.388 gives 1.210000000 and
    // 2057000.389 gives 1.210000001, so its last digits have to round up to that.
    {"last-bit-base", 2057000.3874, 1700000.32, 1.21, 1.21, false},
    {"last-bit-more-digits", 2057000.3874004873, 1700000.32, 1.21, 1.21, false},
    {"last-bit-a-thousandth-more", 2057000.3884, 1700000.32, 1.21, 1.21, false},
    {"last-bit-below-the-half", 2057000.38849, 1700000.32, 1.21, 1.21, false},
    {"last-bit-above-the-half", 2057000.38851, 1700000.32, 1.21, 1.21, true},
    {"last-bit-two-thousandths-more", 2057000.3894, 1700000.32, 1.21, 1.21, true},
    {"last-bit-less-lot", 2057000.3874, 1700000.31, 1.21, 1.21, true},
    {"last-bit-more-lot", 2057000.3874, 1700000.33, 1.21, 1.21, false},
    {"last-bit-other-units", 2056988.1131, 1699990.17, 1.21, 1.21, true},
    // A lower open doesn't bring back what the signal's close has refused.
    {"last-bit-lower-open", 2057000.3874, 1700000.32, 1.21, 1.20997, false},
    {"last-bit-lower-open-more-lot", 2057000.3874, 1700000.33, 1.21, 1.20997, false},
    // 1600000.18 * 1.27 = 2032000.2286, and the cost is 2032000.229.
    {"rounded-cost-base", 2032000.2287, 1600000.18, 1.27, 1.27, false},
    {"rounded-cost-below", 2032000.2289, 1600000.18, 1.27, 1.27, false},
    {"rounded-cost-equal", 2032000.229, 1600000.18, 1.27, 1.27, true},
    {"rounded-cost-above", 2032000.2291, 1600000.18, 1.27, 1.27, true},
    {"rounded-cost-less-lot", 2032000.2287, 1600000.17, 1.27, 1.27, true},
    {"rounded-cost-more-lot", 2032000.2287, 1600000.19, 1.27, 1.27, false},
    // The signal's close admits the entry. An open one tick higher costs 17 more.
    {"no-gap", 2142000.4042, 1700000.32, 1.26, 1.26, true},
    {"gap-up", 2142000.4042, 1700000.32, 1.26, 1.26001, false},
    {"gap-down", 2159000.4074, 1700000.32, 1.27, 1.26999, true},
};
#if __has_include("fixtures/explicit_market_price_admission/cases.hpp")
#include "fixtures/explicit_market_price_admission/cases.hpp"
#define PF_MORE_CASES 1
#else
#define PF_MORE_CASES 0
#endif
int passed = 0, failed = 0;
int current_defaults = -1;
void check(bool value, const Case& f, const char* property) {
    if (value) ++passed;
    else {
        ++failed;
        std::printf("FAIL %s %s fee=%g default=%d: %s\n", f.name, f.is_long ? "long" : "short", f.fee,
                    current_defaults, property);
    }
}
class Probe : public pineforge::source::PineStrategyHost {
    const Case& fixture_;
public:
    double admitted_qty = 0;
    double balance_on_signal = 0;
    std::size_t pending_after_fill = 0;
    explicit Probe(const Case& f, QtyType defaults, double margin = 100) : fixture_(f) {
        initial_capital_ = f.capital;
        default_qty_type_ = defaults;
        default_qty_value_ = 100;
        margin_long_ = margin_short_ = margin;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = f.fee;
        slippage_ = 0;
        pyramiding_ = 0;
        qty_step_ = 0.01;
        syminfo_.pointvalue = 1;
        set_syminfo_mintick(0.00001);
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            balance_on_signal = current_equity();
            const double na = std::numeric_limits<double>::quiet_NaN();
            strategy_entry("Entry", fixture_.is_long, na, na, fixture_.qty);
        }
        if (bar_index_ == 1) {
            admitted_qty = std::abs(signed_position_size());
            for (const auto& trade : trades_) {
                if (trade.entry_id == "Entry") admitted_qty += trade.qty;
            }
            pending_after_fill = pending_orders_.size();
        }
    }
    bool flat_without_trades() const {
        return position_side_ == PositionSide::FLAT && trades_.empty();
    }
};
Bar bar(int n, double price) {
    Bar result;
    result.timestamp = 1000000LL + n * 900000LL;
    result.open = result.high = result.low = result.close = price;
    result.volume = 1;
    return result;
}
void run(const Case& f, QtyType defaults, double margin = 100, bool force_admit = false) {
    current_defaults = static_cast<int>(defaults);
    Probe p(f, defaults, margin);
    const std::vector<Bar> bars = {bar(0, f.signal), bar(1, f.fill), bar(2, f.fill)};
    p.run(bars.data(), static_cast<int>(bars.size()));
    const bool expected = f.admitted || force_admit;
    check(p.balance_on_signal == f.capital, f, "unaltered initial capital");
    check((p.admitted_qty > 0) == expected, f, "admission decision");
    if (expected) {
        check(std::abs(p.admitted_qty - f.qty) < 1e-6, f, "actual floored qty including margin fragments");
    } else {
        check(p.flat_without_trades(), f, "decline creates no position or trade");
        check(p.pending_after_fill == 0, f, "decline leaves no pending parent");
    }
}
}
int main() {
    std::vector<Case> cases;
    for (const auto& row : rows)
        for (const bool is_long : {false, true})
            for (const double fee : {0.05, 0.0})
                cases.push_back({row.name, is_long, row.capital, row.qty, row.signal, row.fill, fee, row.admitted});
#if PF_MORE_CASES
    cases.insert(cases.end(), std::begin(more_cases), std::end(more_cases));
#endif
    for (const auto& f : cases) {
        for (const auto defaults : {QtyType::FIXED, QtyType::CASH, QtyType::PERCENT_OF_EQUITY}) {
            run(f, defaults);
        }
    }
    // Existing lower-margin admission is outside this price-scale scope.
    run(cases[0], QtyType::FIXED, 50, true);
    std::printf("explicit market price admission: %d passed / %d failed\n", passed, failed);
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
