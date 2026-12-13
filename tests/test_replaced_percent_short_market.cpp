// A same-bar reissue of a reversing market entry transacts its own quantity
// on either side, with default sizing or an explicit quantity. It was measured
// on TradingView with an owned script on 2026-12-07. The record and its values
// are kept in the private fixtures. The bars and inputs here are invented.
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
            if (long_only_at_race) set_pine_risk_direction(RiskDirection::LONG_ONLY);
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
    // Expectation corrected: flat -> the seed stays open. Recorded on
    // TradingView on 2026-12-13 with only longs allowed and the same calls:
    // the first First takes the long out of the projected position, so the
    // second has nothing left to close and is refused. A refused call ends
    // the older order of its id, and Last is refused too. Nothing trades.
    // The recording used fixed sizes; the percent sizes are derived.
    CHECK(p.seen[3].side==PositionSide::LONG);
    CHECK(near(p.seen[3].qty,1));
    CHECK(p.seen[3].id=="Seed");
    CHECK(p.closed.empty());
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
    // With an explicit quantity the same rule leaves one unit long:
    // the replacement sells two of the three held units.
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
// this bar. Each later call is a plain buy of its own default size: the short
// closes and only the difference opens long. The rule was measured on
// TradingView with an owned script. The record and its values are kept in
// the private fixtures. The seed is sized at 101 (1.98 short); each call is
// sized at 100 with the seed's profit (2.00), so the plain buy leaves 0.02
// long and a full reversal leaves 2.00.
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

// Four arms on an invented feed, each counted from its own first bar.
// A short entry is placed on k0, one or two same-id buys on k2, and
// a close of the remaining position on k4. Each fills at the next open.
// One buy call reverses; a second call on the same bar replaces the first
// and transacts only its own quantity. The rule was measured on TradingView
// with an owned script. The record and its values are kept in the private
// fixtures.
constexpr std::int64_t kReissueStep = 120'000LL;
constexpr double kReissueLot = 1.0;
constexpr double kReissueTick = 0.001;
std::int64_t reissue_at(int arm, int bar) {
    return (12LL + 8LL * arm + bar) * kReissueStep;
}
long long reissue_lots(double qty) { return std::llround(qty / kReissueLot); }
long long reissue_ticks(double price) { return std::llround(price / kReissueTick); }

class ReissuedEntryArms : public pineforge::source::PineStrategyHost {
public:
    // The position each arm's k4 bar sees, before its close.
    double position_at_k4[4] = {nan, nan, nan, nan};
    ReissuedEntryArms() {
        initial_capital_ = 3'000;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 25;
        pyramiding_ = 1;
        commission_value_ = 0;
        slippage_ = 0;
        qty_step_ = kReissueLot;
    }
    void on_source_bar(const Bar& bar) override {
        for (int arm = 0; arm < 4; ++arm) {
            const std::int64_t k0 = reissue_at(arm, 0);
            if (bar.timestamp < k0 || bar.timestamp >= k0 + 5 * kReissueStep) continue;
            const std::int64_t k = (bar.timestamp - k0) / kReissueStep;
            const std::string name(1, static_cast<char>('A' + arm));
            if (k == 0) strategy_entry("S", false, nan, nan, arm >= 2 ? 7 : nan, "S");
            if (k == 2) {
                strategy_entry("L", true, nan, nan, arm == 2 ? 4 : arm == 3 ? 10 : nan,
                               name + "-c1");
                if (arm != 0)
                    strategy_entry("L", true, nan, nan, arm == 2 ? 10 : arm == 3 ? 4 : nan,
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
    // Invented open and close pairs for k0 through k5, with the first pair
    // repeated for one warmup bar and the last for two idle bars per arm.
    // The high and low run half a point outside the pair.
    struct Row { double open, close; };
    const Row rows[4][6] = {
        {{140, 140}, {140, 140}, {140, 120}, {130, 130}, {130, 140}, {140, 140}},
        {{150, 150}, {150, 150}, {150, 170}, {175, 175}, {175, 160}, {160, 160}},
        {{180, 180}, {180, 180}, {180, 190}, {190, 190}, {190, 195}, {195, 195}},
        {{200, 200}, {200, 200}, {200, 210}, {210, 210}, {210, 205}, {205, 205}},
    };
    std::vector<Bar> bars;
    for (int arm = 0; arm < 4; ++arm) {
        for (int k = arm == 0 ? -1 : 0; k < 8; ++k) {
            const Row& row = rows[arm][std::clamp(k, 0, 5)];
            Bar b{};
            b.open = row.open;
            b.high = std::max(row.open, row.close) + 0.5;
            b.low = std::min(row.open, row.close) - 0.5;
            b.close = row.close;
            b.volume = 1000;
            b.timestamp = reissue_at(arm, k);
            bars.push_back(b);
        }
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

// One call closes the five-unit short and opens the six-unit default long.
void test_one_entry_call_reverses_the_short(const ArmsRun& run) {
    CHECK(lots_closed_by_l(run, reissue_at(0, 3)) == reissue_lots(5));
    CHECK(lots_opened_by_l(run, reissue_at(0, 3)) == reissue_lots(6));
    CHECK(arm_position_is(run, 0, 6));
}
// The second default-size call buys four units, leaving one unit short.
void test_second_default_call_reduces_the_short(const ArmsRun& run) {
    CHECK(run.position_at_k4[1] < 0.0);
    CHECK(lots_closed_by_l(run, reissue_at(1, 3)) == reissue_lots(4));
    CHECK(lots_opened_by_l(run, reissue_at(1, 3)) == 0);
    CHECK(arm_position_is(run, 1, -1));
}
// The ten-unit replacement closes seven short and opens three long.
void test_larger_second_qty_crosses(const ArmsRun& run) {
    CHECK(lots_closed_by_l(run, reissue_at(2, 3)) == reissue_lots(7));
    CHECK(lots_opened_by_l(run, reissue_at(2, 3)) == reissue_lots(3));
    CHECK(arm_position_is(run, 2, 3));
}
// The four-unit replacement closes four short and leaves three short.
void test_smaller_second_qty_reduces(const ArmsRun& run) {
    CHECK(lots_closed_by_l(run, reissue_at(3, 3)) == reissue_lots(4));
    CHECK(lots_opened_by_l(run, reissue_at(3, 3)) == 0);
    CHECK(arm_position_is(run, 3, -3));
}
// At k3 each buy closes all or part of the k1 short at that bar's open.
// At k5 the close takes the remaining short or the long opened at k3.
void test_reissued_entry_served_trades(const ArmsRun& run) {
    struct Expected {
        std::int64_t entry_ms; bool is_long; double entry_price; double qty;
        std::int64_t exit_ms; double exit_price;
    };
    const Expected expected[] = {
        {reissue_at(0, 1), false, 140, 5, reissue_at(0, 3), 130},
        {reissue_at(0, 3), true, 130, 6, reissue_at(0, 5), 140},
        {reissue_at(1, 1), false, 150, 4, reissue_at(1, 3), 175},
        {reissue_at(1, 1), false, 150, 1, reissue_at(1, 5), 160},
        {reissue_at(2, 1), false, 180, 7, reissue_at(2, 3), 190},
        {reissue_at(2, 3), true, 190, 3, reissue_at(2, 5), 195},
        {reissue_at(3, 1), false, 200, 4, reissue_at(3, 3), 210},
        {reissue_at(3, 1), false, 200, 3, reissue_at(3, 5), 205},
    };
    const std::size_t count = sizeof(expected) / sizeof(expected[0]);
    CHECK(run.trades.size() == count);
    for (std::size_t i = 0; i < count && i < run.trades.size(); ++i) {
        const Trade& t = run.trades[i];
        const Expected& s = expected[i];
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
