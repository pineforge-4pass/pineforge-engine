// R18 covered TV controls (OANDA:XAUUSD, 2025-04-01..2026-05-01):
// same-id default-percent short replacement is a plain sell transaction.
// Seed 4.54, First 4.53 => 0.01 LONG; seed 10 => 5.47 LONG;
// seed 3 => 1.53 SHORT under First; equal quantities => FLAT. A later
// same-direction MARKET does not fill. The old long bracket stays dormant
// until reissued. The buy-side mirror is deliberately outside this fix.
// Lane R1-CONSOLIDATE widened the rule on TradingView's tapes
// (tests/fixtures/same_bar_reissue): the same-bar reissue of a reversing
// MARKET entry is a plain transaction on either side and for every
// quantity kind, so the explicit-qty row below now expects it.
// Small synthetic unit bars below scale that arithmetic to 3 - 2 = 1.
// The rows of the TradingView measurement 2026-12-07 (arms A to D, at the
// end of the file) pin the buy side over a held short: the later call's own
// quantity, a default size or an explicit one, larger or smaller than the
// earlier call's.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "oracle_fixture_config_shim.hpp"

using namespace pineforge;
namespace {
constexpr double nan = std::numeric_limits<double>::quiet_NaN();
int failed = 0;
int passed = 0;
#define CHECK(x) do { if (x) ++passed; else { ++failed; \
    std::printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)
bool near(double a, double b) { return std::abs(a-b) < 1e-9; }

class Probe : public pineforge::source::PineStrategyHost {
public:
    double seed_qty = 3;
    int calls = 2;
    bool sibling = true, child = true, last_child = true;
    bool mirror = false, revive = false, default_seed = false;
    bool long_only_at_race = false;
    bool replace_after_sibling = false, explicit_qty = false;
    bool priced_first = false, cancel_first = false, reenter = false;
    int issued_calls = 0;
    struct State { PositionSide side; double qty; std::string id; size_t closed; };
    std::vector<State> seen;
    std::vector<Trade> closed;
    Probe() {
        initial_capital_ = 10000;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 2;
        pyramiding_ = 1;
        commission_value_ = 0;
        slippage_ = 0;
        qty_step_ = 0.01;
    }
    void percent(double value) { default_qty_value_ = value; }
    void first() {
        if (cancel_first && issued_calls == 1) strategy_cancel("First");
        strategy_entry("First", mirror, nan,
            priced_first && issued_calls == 0 ? 90 : nan,
            explicit_qty ? 2 : nan, "");
        ++issued_calls;
        if (child) strategy_exit("First exit", "First", mirror ? 120 : 80,
            mirror ? 80 : 120, nan, nan, nan, 100, "", nan, "");
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            issued_calls = 0;
            strategy_entry("Seed", !mirror, nan, nan,
                default_seed ? nan : seed_qty, "");
            strategy_exit("Seed exit", "Seed", mirror ? 80 : 110,
                mirror ? 120 : 80, nan, nan, nan, 100, "", nan, "");
        }
        if (bar_index_ == 2) {
            if (long_only_at_race) risk_direction_ = RiskDirection::LONG_ONLY;
            for (int i=0; i<(replace_after_sibling ? 1 : calls); ++i) first();
            if (sibling) {
                strategy_entry("Last", mirror, nan, nan, nan, "");
                if (last_child) strategy_exit("Last exit", "Last", mirror ? 125 : 75,
                    mirror ? 75 : 125, nan, nan, nan, 100, "", nan, "");
            }
            if (replace_after_sibling) for (int i=1;i<calls;++i) first();
        }
        if (bar_index_ == 4 && reenter)
            strategy_entry("Last", false, nan, nan, nan, "");
        if (bar_index_ == 5 && revive) {
            strategy_exit("Seed exit", "Seed", 110, 80,
                nan, nan, nan, 100, "", nan, "");
        }
        seen.push_back({position_side_,position_qty_,
            pyramid_entries_.empty() ? "" : pyramid_entries_.front().entry_id,
            trades_.size()});
        closed.assign(trades_.begin(), trades_.end());
    }
};
std::vector<Bar> feed(bool touch = false) {
    std::vector<Bar> bars(8);
    for (int i=0;i<8;++i) bars[i] = {
        100,100.5,99.5,100,1000,(i+1)*900000LL};
    if (touch) { bars[4].high=112; bars[6].high=112; }
    return bars;
}
void run(Probe& p,bool touch=false) {
    p.seen.clear(); p.closed.clear();
    const auto bars=feed(touch); p.run(bars.data(),static_cast<int>(bars.size()));
}
void test_partial_and_topology() {
    for (int variant=0;variant<6;++variant) {
        Probe p;
        p.sibling=variant!=1; p.child=variant!=2;
        p.calls=variant==3 ? 3 : 2;
        p.replace_after_sibling=variant==4;
        p.last_child=variant!=5;
        run(p); run(p);  // reuse must not carry a cancelled sibling marker
        CHECK(p.seen[3].side==PositionSide::LONG);
        CHECK(near(p.seen[3].qty,1));
        CHECK(p.seen[3].id=="Seed");
        CHECK(p.closed.size()==1);
        if (p.closed.size()==1) {
            CHECK(near(p.closed[0].qty,2));
            CHECK(p.closed[0].entry_id=="Seed");
            CHECK(p.closed[0].exit_id=="First");
        }
    }
}
void test_equal_and_crossing() {
    Probe equal; equal.seed_qty=2; run(equal);
    CHECK(equal.seen[3].side==PositionSide::FLAT);
    CHECK(near(equal.seen[3].qty,0));
    CHECK(equal.closed.size()==1);
    Probe cross; cross.seed_qty=1; run(cross);
    CHECK(cross.seen[3].side==PositionSide::SHORT);
    CHECK(near(cross.seen[3].qty,1));
    CHECK(cross.seen[3].id=="First");
    CHECK(cross.closed.size()==1);
    Probe tiny; tiny.seed_qty=2.01; run(tiny);
    CHECK(tiny.seen[3].side==PositionSide::LONG);
    CHECK(near(tiny.seen[3].qty,0.01));
}
void test_old_bracket_lifetime() {
    Probe p; p.revive=true; run(p,true);
    CHECK(p.seen[4].side==PositionSide::LONG);
    CHECK(near(p.seen[4].qty,1));
    CHECK(p.seen[6].side==PositionSide::FLAT);
    CHECK(p.closed.size()==2);
    if (p.closed.size()==2) {
        CHECK(p.closed[1].entry_id=="Seed");
        CHECK(p.closed[1].exit_id=="Seed exit");
        CHECK(near(p.closed[1].qty,1));
        CHECK(near(p.closed[1].exit_price,110));
    }
}
void test_default_seed_and_high_percent() {
    Probe p; p.default_seed=true;
    auto bars=feed();
    for (int i=0;i<2;++i) bars[i]={99,99.5,98.5,99,1000,(i+1)*900000LL};
    p.run(bars.data(),static_cast<int>(bars.size()));
    CHECK(near(p.seen[1].qty,2.02));
    CHECK(p.seen[3].side==PositionSide::LONG);
    CHECK(near(p.seen[3].qty,0.02));
    CHECK(p.closed.size()==1);
    if (p.closed.size()==1) CHECK(near(p.closed[0].qty,2));
    // Reversal admission has held=0 (only SAME-direction adds reserve the
    // held margin), so a funded 75/99-percent sell is not declined at 50%.
    for (double pct : {51.0,75.0,99.0}) {
        Probe high; high.percent(pct); run(high);
        CHECK(high.seen[3].side==PositionSide::SHORT);
        CHECK(near(high.seen[3].qty,pct-3));
        CHECK(high.seen[3].id=="First");
        CHECK(high.closed.size()==1);
    }
}
void test_direction_risk_exclusion() {
    Probe p; p.seed_qty=1; p.long_only_at_race=true; run(p);
    CHECK(p.seen[3].side==PositionSide::FLAT);
    CHECK(near(p.seen[3].qty,0));
    CHECK(p.closed.size()==1);
    if (p.closed.size()==1) CHECK(near(p.closed[0].qty,1));
}
// Preserve the existing engine lanes that this narrow sell-side repair
// does not claim to redefine. The old same-tick suite pins their details.
void test_excluded_lanes() {
    Probe single; single.calls=1; single.sibling=false; run(single);
    CHECK(single.seen[3].side==PositionSide::SHORT);
    CHECK(near(single.seen[3].qty,2));
    CHECK(single.seen[3].id=="First");
    Probe mirror; mirror.mirror=true; run(mirror);
    CHECK(mirror.seen[3].side==PositionSide::LONG);
    CHECK(near(mirror.seen[3].qty,2));
    CHECK(mirror.seen[3].id=="Last");
    // An explicit qty re-issued the same way is TradingView's plain
    // transaction too: 3 - 2 = 1 LONG (lab tv tapes w8a-dbl-p10 cell C and
    // w8a-dbl-scope3 cells G and H, tests/fixtures/same_bar_reissue); this
    // row pinned a full reversal to SHORT 2 that no tape backed.
    Probe explicit_order; explicit_order.explicit_qty=true;
    explicit_order.sibling=false; run(explicit_order);
    CHECK(explicit_order.seen[3].side==PositionSide::LONG);
    CHECK(near(explicit_order.seen[3].qty,1));
    for (bool priced : {false,true}) {
        Probe replaced; replaced.sibling=false;
        replaced.priced_first=priced; replaced.cancel_first=!priced;
        run(replaced);
        CHECK(replaced.seen[3].side==PositionSide::SHORT);
        CHECK(near(replaced.seen[3].qty,2));
    }
    Probe fresh; fresh.reenter=true; run(fresh);
    CHECK(fresh.seen[3].side==PositionSide::LONG);
    CHECK(fresh.seen[5].side==PositionSide::SHORT);
    CHECK(near(fresh.seen[5].qty,2));
}

// A same-id buy reissue over a short where each call is followed by its
// strategy.exit, as in a script whose several blocks each enter with one id
// and then attach that entry's bracket. The bracket call materializes the
// staged entry, so every later call meets a live order of its id placed on
// this bar. TradingView books each later call, the third as well as the
// second, as a plain buy of its own default size against the short: the short
// closes and only the difference opens long, never the full reversal. The
// seed is sized at 101 (1.98 short); each call at 100 with the seed's profit
// (2.00), so the plain buy leaves 0.02 long and a full reversal 2.00.
void run_buy_reissue_after_exits(Probe& p, int calls) {
    p.mirror=true; p.sibling=false; p.default_seed=true; p.calls=calls;
    auto bars=feed();
    for (int i=0;i<2;++i) bars[i]={101,101.5,100.5,101,1000,(i+1)*900000LL};
    p.run(bars.data(),static_cast<int>(bars.size()));
}
void test_second_buy_reissue_after_exit() {
    Probe p; run_buy_reissue_after_exits(p, 2);
    CHECK(p.seen[1].side==PositionSide::SHORT);
    CHECK(near(p.seen[1].qty,1.98));
    CHECK(p.seen[3].side==PositionSide::LONG);
    CHECK(near(p.seen[3].qty,0.02));
    CHECK(p.seen[3].id=="First");
    CHECK(p.closed.size()==1);
    if (p.closed.size()==1) {
        CHECK(near(p.closed[0].qty,1.98));
        CHECK(p.closed[0].exit_id=="First");
    }
}
// The third call finds the second call's order live as a same-bar
// replacement of a market order. It replaces that order in turn and stays a
// plain buy; cancelling it instead would book the third call as a fresh
// reversal (2.00 long).
void test_third_buy_reissue_after_exit() {
    Probe p; run_buy_reissue_after_exits(p, 3);
    CHECK(p.seen[1].side==PositionSide::SHORT);
    CHECK(near(p.seen[1].qty,1.98));
    CHECK(p.seen[3].side==PositionSide::LONG);
    CHECK(near(p.seen[3].qty,0.02));
    CHECK(p.seen[3].id=="First");
    CHECK(p.closed.size()==1);
    if (p.closed.size()==1) {
        CHECK(near(p.closed[0].qty,1.98));
        CHECK(p.closed[0].exit_id=="First");
    }
}

// TradingView measurement 2026-12-07 (BINANCE:ETHUSDT.P, 15 minutes,
// 2026-04-29 UTC; capital 100000, default size 10 % of equity, lot 0.0001,
// tick 0.01). Four arms on one chart, each counted from its own first bar
// k0: a short "S" on k0 (filled at the next open), strategy.entry("L", long)
// on k2, and a close of everything on k4.
//   arm A (01:00): one call, default size -- the control;
//   arm B (03:00): two calls, default size both;
//   arm C (05:00): S is qty 2; qty 1, then qty 3;
//   arm D (07:00): S is qty 2; qty 3, then qty 1.
// One call reverses: the whole short closes and a default-size long opens.
// A second call of "L" on the bar replaces the first call's order, and the
// replacement fills as a plain order of its own quantity against the short;
// nothing is added for the short. B only shrinks the short, by one default
// size; C closes 2 and opens 1; D takes the short from 2 to 1.
// Every fill bar below opens at the measured fill price. Each default-size
// signal bar closes where 10 % of the marked equity floors to the measured
// lots, 0.3 lot or more inside that floor: arm B's call bar closes at
// 2313.07, under the 2313.10 open its order fills at.
constexpr std::int64_t kReissueDay = 1777420800000LL;  // 2026-04-29 00:00 UTC
constexpr std::int64_t kReissueStep = 900000LL;        // 15 minutes
constexpr double kReissueLot = 0.0001;
constexpr double kReissueTick = 0.01;
std::int64_t reissue_at(int hour, int minute) {
    return kReissueDay + (hour * 60LL + minute) * 60000LL;
}
long long reissue_lots(double qty) { return std::llround(qty / kReissueLot); }
long long reissue_ticks(double price) { return std::llround(price / kReissueTick); }

class ReissuedEntryArms : public pineforge::source::PineStrategyHost {
public:
    // The position each arm's k4 bar sees, before its close.
    double position_at_k4[4] = {nan, nan, nan, nan};
    ReissuedEntryArms() {
        initial_capital_ = 100000;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 10;
        pyramiding_ = 1;
        commission_value_ = 0;
        slippage_ = 0;
        qty_step_ = kReissueLot;
    }
    void on_source_bar(const Bar& bar) override {
        for (int arm = 0; arm < 4; ++arm) {
            const std::int64_t k0 = reissue_at(1 + 2 * arm, 0);
            if (bar.timestamp < k0 || bar.timestamp >= k0 + 5 * kReissueStep) continue;
            const std::int64_t k = (bar.timestamp - k0) / kReissueStep;
            const std::string name(1, static_cast<char>('A' + arm));
            if (k == 0) strategy_entry("S", false, nan, nan, arm >= 2 ? 2 : nan, "S");
            if (k == 2) {
                strategy_entry("L", true, nan, nan, arm == 2 ? 1 : arm == 3 ? 3 : nan,
                               name + "-c1");
                if (arm != 0)
                    strategy_entry("L", true, nan, nan, arm == 2 ? 3 : arm == 3 ? 1 : nan,
                                   name + "-c2");
            }
            if (k == 4) {
                position_at_k4[arm] = position_side_ == PositionSide::LONG ? position_qty_
                    : position_side_ == PositionSide::SHORT ? -position_qty_ : 0.0;
                strategy_close_all();
            }
        }
    }
};

struct ArmsRun {
    std::vector<Trade> trades;
    double position_at_k4[4] = {nan, nan, nan, nan};
};

ArmsRun run_reissued_entry_arms() {
    // Each 15-minute bar: hour, minute, open, close (high and low half a
    // point outside them). The notes name the arm's bar k.
    struct Row { int hour, minute; double open, close; };
    const Row rows[] = {
        {0, 45, 2283.00, 2283.20},
        {1, 0, 2283.20, 2283.39},   // A k0: S sized at 2283.39, 4.3794
        {1, 15, 2283.37, 2284.50},  // S fills
        {1, 30, 2284.50, 2285.96},  // A k2: L sized at 2285.96, 4.374
        {1, 45, 2285.96, 2288.00},  // L fills
        {2, 0, 2288.00, 2291.69},   // A k4
        {2, 15, 2291.69, 2291.00},  // the close fills
        {2, 30, 2291.00, 2290.50},
        {2, 45, 2290.50, 2290.60},
        {3, 0, 2290.60, 2290.77},   // B k0: S sized at 2290.77, 4.3659
        {3, 15, 2290.77, 2300.00},
        {3, 30, 2300.00, 2313.07},  // B k2: each call sized at 2313.07, 4.3196
        {3, 45, 2313.10, 2310.00},
        {4, 0, 2310.00, 2308.61},   // B k4
        {4, 15, 2308.61, 2315.00},
        {4, 30, 2315.00, 2320.00},
        {4, 45, 2320.00, 2324.00},
        {5, 0, 2324.00, 2324.43},   // C k0
        {5, 15, 2324.43, 2325.00},
        {5, 30, 2325.00, 2325.64},  // C k2
        {5, 45, 2325.64, 2328.00},
        {6, 0, 2328.00, 2330.15},   // C k4
        {6, 15, 2330.15, 2328.00},
        {6, 30, 2328.00, 2326.00},
        {6, 45, 2326.00, 2325.80},
        {7, 0, 2325.80, 2325.53},   // D k0
        {7, 15, 2325.53, 2326.00},
        {7, 30, 2326.00, 2326.14},  // D k2
        {7, 45, 2326.14, 2324.00},
        {8, 0, 2324.00, 2323.34},   // D k4
        {8, 15, 2323.34, 2323.00},
        {8, 30, 2323.00, 2322.50},
        {8, 45, 2322.50, 2322.80},
    };
    std::vector<Bar> bars;
    for (const Row& row : rows) {
        Bar b{};
        b.open = row.open;
        b.high = std::max(row.open, row.close) + 0.5;
        b.low = std::min(row.open, row.close) - 0.5;
        b.close = row.close;
        b.volume = 1000;
        b.timestamp = reissue_at(row.hour, row.minute);
        bars.push_back(b);
    }
    ReissuedEntryArms host;
    host.run(bars.data(), static_cast<int>(bars.size()));
    ArmsRun out;
    for (int i = 0; i < host.trade_count(); ++i) out.trades.push_back(host.get_trade(i));
    for (int arm = 0; arm < 4; ++arm) out.position_at_k4[arm] = host.position_at_k4[arm];
    return out;
}

// Lots the order "L" took off the short at the fill at `fill_ms`.
long long lots_closed_by_l(const ArmsRun& run, std::int64_t fill_ms) {
    long long lots = 0;
    for (const Trade& t : run.trades)
        if (!t.is_long && t.exit_time == fill_ms && t.exit_id == "L") lots += reissue_lots(t.qty);
    return lots;
}
// Lots the order "L" opened long at the fill at `fill_ms`.
long long lots_opened_by_l(const ArmsRun& run, std::int64_t fill_ms) {
    long long lots = 0;
    for (const Trade& t : run.trades)
        if (t.is_long && t.entry_time == fill_ms && t.entry_id == "L") lots += reissue_lots(t.qty);
    return lots;
}
bool arm_position_is(const ArmsRun& run, int arm, double signed_qty) {
    const double seen = run.position_at_k4[arm];
    return std::isfinite(seen) && reissue_lots(seen) == reissue_lots(signed_qty);
}

// TradingView measurement 2026-12-07, arm A (the control): one call closes
// the whole short, 4.3794, and opens a default-size long, 4.374.
void test_one_entry_call_reverses_the_short(const ArmsRun& run) {
    CHECK(lots_closed_by_l(run, reissue_at(1, 45)) == reissue_lots(4.3794));
    CHECK(lots_opened_by_l(run, reissue_at(1, 45)) == reissue_lots(4.374));
    CHECK(arm_position_is(run, 0, 4.374));
}
// TradingView measurement 2026-12-07, arm B: the second default-size call
// replaces the first; its order takes one default size, 4.3196, off the
// 4.3659 short, opens nothing, and 0.0463 stays short.
void test_second_default_call_reduces_the_short(const ArmsRun& run) {
    CHECK(run.position_at_k4[1] < 0.0);
    CHECK(lots_closed_by_l(run, reissue_at(3, 45)) == reissue_lots(4.3196));
    CHECK(lots_opened_by_l(run, reissue_at(3, 45)) == 0);
    CHECK(arm_position_is(run, 1, -0.0463));
}
// TradingView measurement 2026-12-07, arm C: qty 1, then qty 3, over a short
// of 2: the qty-3 order closes 2 and opens 1.
void test_larger_second_qty_crosses(const ArmsRun& run) {
    CHECK(lots_closed_by_l(run, reissue_at(5, 45)) == reissue_lots(2));
    CHECK(lots_opened_by_l(run, reissue_at(5, 45)) == reissue_lots(1));
    CHECK(arm_position_is(run, 2, 1));
}
// TradingView measurement 2026-12-07, arm D: qty 3, then qty 1, over a short
// of 2: the qty-1 order closes 1 and a short of 1 stays.
void test_smaller_second_qty_reduces(const ArmsRun& run) {
    CHECK(lots_closed_by_l(run, reissue_at(7, 45)) == reissue_lots(1));
    CHECK(lots_opened_by_l(run, reissue_at(7, 45)) == 0);
    CHECK(arm_position_is(run, 3, -1));
}
// The eight trades TradingView served for the four arms, in its order:
// entry time, side, entry price, quantity, exit time and exit price.
void test_reissued_entry_served_trades(const ArmsRun& run) {
    struct Served {
        std::int64_t entry_ms; bool is_long; double entry_price; double qty;
        std::int64_t exit_ms; double exit_price;
    };
    const Served served[] = {
        {reissue_at(1, 15), false, 2283.37, 4.3794, reissue_at(1, 45), 2285.96},
        {reissue_at(1, 45), true, 2285.96, 4.374, reissue_at(2, 15), 2291.69},
        {reissue_at(3, 15), false, 2290.77, 4.3196, reissue_at(3, 45), 2313.10},
        {reissue_at(3, 15), false, 2290.77, 0.0463, reissue_at(4, 15), 2308.61},
        {reissue_at(5, 15), false, 2324.43, 2, reissue_at(5, 45), 2325.64},
        {reissue_at(5, 45), true, 2325.64, 1, reissue_at(6, 15), 2330.15},
        {reissue_at(7, 15), false, 2325.53, 1, reissue_at(7, 45), 2326.14},
        {reissue_at(7, 15), false, 2325.53, 1, reissue_at(8, 15), 2323.34},
    };
    const std::size_t count = sizeof(served) / sizeof(served[0]);
    CHECK(run.trades.size() == count);
    for (std::size_t i = 0; i < count && i < run.trades.size(); ++i) {
        const Trade& t = run.trades[i];
        const Served& s = served[i];
        const bool same = t.entry_time == s.entry_ms && t.is_long == s.is_long
            && reissue_ticks(t.entry_price) == reissue_ticks(s.entry_price)
            && reissue_lots(t.qty) == reissue_lots(s.qty) && t.exit_time == s.exit_ms
            && reissue_ticks(t.exit_price) == reissue_ticks(s.exit_price);
        if (!same) {
            std::printf("  trade %zu: engine %lld %s @%.2f q=%.4f -> %lld @%.2f\n", i + 1,
                        static_cast<long long>(t.entry_time), t.is_long ? "long" : "short",
                        t.entry_price, t.qty, static_cast<long long>(t.exit_time),
                        t.exit_price);
        }
        CHECK(same);
    }
}
}
int main() {
    test_partial_and_topology(); test_equal_and_crossing();
    test_old_bracket_lifetime(); test_excluded_lanes();
    test_default_seed_and_high_percent(); test_direction_risk_exclusion();
    test_second_buy_reissue_after_exit(); test_third_buy_reissue_after_exit();
    const ArmsRun arms = run_reissued_entry_arms();
    test_one_entry_call_reverses_the_short(arms);
    test_second_default_call_reduces_the_short(arms);
    test_larger_second_qty_crosses(arms);
    test_smaller_second_qty_reduces(arms);
    test_reissued_entry_served_trades(arms);
    std::printf("%d passed, %d failed\n",passed,failed);
    return failed ? 1 : 0;
}
