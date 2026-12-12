// Literal broker schedules from independently covered TV controls. No feed,
// strategy indicator, historical backtest, verifier or grading loop is loaded.
// Positive slippage: the one-unit money event is at next O. COOF closes the
// survivor there; ordinary close-calc waits until C. A funded book has no event.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "oracle_fixture_config_shim.hpp"
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;
namespace {
int passed = 0, failed = 0;
#define CHECK(x) do { if (x) ++passed; else { ++failed; \
    std::printf("FAIL %d: %s\n", __LINE__, #x); } } while (false)
const double na = std::numeric_limits<double>::quiet_NaN();
constexpr double qty = 86654.03;
constexpr double equity = 98434.64537859998;
bool near(double a, double b, double epsilon = 1e-8) {
    return std::abs(a - b) < epsilon;
}

struct Seen {
    double qty, equity, cursor;
    bool recalc, at_open, raw_point;
};
enum class Guard { None, Pending, Fee, Risk, Fx, Pyramiding, Raw };

class Probe : public pineforge::source::PineStrategyHost {
    Guard guard_;
    bool cycle_, default_entry_;
    bool literal_shortfall_ = false;
public:
    std::vector<Seen> seen;
    explicit Probe(bool coof, bool funded, int slip = 2,
                   Guard guard = Guard::None, bool cycle = false,
                   bool default_entry = false, int pyramid_limit = 0)
        : guard_(guard), cycle_(cycle), default_entry_(default_entry) {
        initial_capital_ = equity - qty * (2 - slip) * 0.00001
                           + (funded ? 0.001 : 0.0);
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100;
        margin_long_ = margin_short_ = 100;
        pyramiding_ = pyramid_limit;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0;
        slippage_ = slip;
        qty_step_ = 0.01;
        syminfo_.pointvalue = 1;
        set_syminfo_mintick(0.00001);
        process_orders_on_close_ = true;
        calc_on_order_fills_ = coof;
        if (guard == Guard::Fee) commission_value_ = 1e-12;
        if (guard == Guard::Risk) set_pine_risk_max_intraday_filled_orders(100);
        if (guard == Guard::Pyramiding) pyramiding_ = 2;
        if (guard == Guard::Fx) {
            const int64_t times[] = {1000};
            const double rates[] = {1.0};
            CHECK(set_account_currency_fx_series(times, rates, 1));
        }
    }
    void on_source_bar(const Bar& bar) override {
        if (literal_shortfall_ && bar_index_ == 0) {
            // A RAW strategy.order for more than the account holds. On
            // TradingView it takes the same money test as strategy.entry
            // (recorded 2026-12-13), so it is never sent.
            strategy_order("Owned", true, qty, na, na, "ENTRY");
        }
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT
            && trades_.empty() && !literal_shortfall_) {
            if (guard_ == Guard::Raw) strategy_order("Owned", true, qty);
            else strategy_entry("Owned", true, na, na,
                                default_entry_ ? na : qty, "ENTRY");
            if (guard_ == Guard::Pending)
                strategy_exit("Resting", "Owned", 2.0, na);
        }
        if (bar_index_ == 1 && cycle_ && position_side_ == PositionSide::FLAT
            && trades_.size() == 2) {
            strategy_entry("Next", true, na, na, 10.0, "NEXT");
        }
        if (bar_index_ == 1 && position_side_ != PositionSide::FLAT) {
            const auto point = current_execution_point();
            const bool recalc = point && point->decision.coordinate.path_phase == NativePathPhase::Open
                && is_first_tick();
            const double mark = point ? point->price : bar.close;
            seen.push_back({signed_position_size(),
                current_equity() + open_profit(mark), mark,
                recalc, recalc, point.has_value()});
            strategy_close("", "SURVIVOR");
        }
    }
    const TradeLedger& rows() const { return trades_; }
    double remaining() const { return position_qty_; }
    void literal_shortfall_at_entry() {
        // The order costs 0.001 more than the account at its booked price
        // (the close plus the slippage).
        initial_capital_ = qty * 1.13595 - 0.001;
        literal_shortfall_ = true;
        const Bar tape[] = {
            {1.13593, 1.13593, 1.13593, 1.13593, 1, 1000},
        };
        run(tape, 1);
    }
};

const std::vector<Bar> bars = {
    {1.13575, 1.13644, 1.13558, 1.13593, 1, 1000},
    {1.13592, 1.13754, 1.13582, 1.13735, 1, 2000},
    {1.13735, 1.13754, 1.13692, 1.13698, 1, 3000},
};

void covered_control(bool coof, bool funded, int slip = 2, int pyramid_limit = 0) {
    Probe p(coof, funded, slip, Guard::None, false, false, pyramid_limit);
    p.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(p.last_error().empty());
    CHECK(near(p.remaining(), 0));
    const bool fire = !funded;
    CHECK(p.rows().size() == (fire ? 2u : 1u));
    double total = 0;
    for (const auto& row : p.rows()) {
        total += row.qty;
        CHECK(row.entry_time == 1000);
        CHECK(near(row.entry_price, 1.13593 + slip * 0.00001));
        CHECK(row.exit_time == 2000);
        CHECK(row.entry_id == "Owned");
    }
    CHECK(near(total, qty)); // Negative controls must actually have entered.
    CHECK(p.seen.size() == 1);
    if (p.rows().size() != (fire ? 2u : 1u) || p.seen.size() != 1) return;
    const auto& script = p.seen[0];
    CHECK(near(script.qty, qty - (fire ? 1.0 : 0.0)));
    CHECK(script.recalc == (coof && fire));
    CHECK(script.at_open == (coof && fire));
    if (fire) {
        const auto& call = *p.rows().begin();
        CHECK(call.exit_comment == "Margin call");
        CHECK(call.exit_id == "__margin_call__");
        CHECK(call.qty == 1.0);
        CHECK(near(call.exit_price, 1.13590));
        CHECK(near(call.pnl, -0.00005, 1e-10));
        CHECK(near(call.max_runup, 0.0, 1e-10));
        CHECK(near(call.max_drawdown, 0.00005, 1e-10));
        if (coof) {
            CHECK(script.raw_point);
            CHECK(near(script.cursor, 1.13592, 1e-12));
            CHECK(near(script.equity, 98432.04573769997, 1e-7));
        }
    }
    const auto& close = p.rows().back();
    CHECK(close.exit_comment == "SURVIVOR");
    CHECK(near(close.exit_price,
        coof && fire ? 1.13590 : 1.13735 - slip * 0.00001));
    if (coof && fire) CHECK(near(close.max_runup, 0.0, 1e-10));
}

void next_orders_keep_waypoint_order() {
    Probe p(true, false, 2, Guard::None, true);
    p.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(p.last_error().empty());
    CHECK(p.rows().size() == 3);
    CHECK(near(p.remaining(), 0));
    if (p.rows().size() != 3) return;
    CHECK(p.rows()[0].exit_comment == "Margin call");
    CHECK(near(p.rows()[0].exit_price, 1.13590));
    CHECK(near(p.rows()[1].exit_price, 1.13590));
    CHECK(near(p.rows()[1].max_runup, 0.0));
    const auto& next = p.rows()[2];
    CHECK(next.entry_id == "Next");
    CHECK(next.qty == 10);
    CHECK(next.entry_time == 2000 && next.exit_time == 2000);
    CHECK(near(next.entry_price, 1.13584)); // next low + slippage, never O again
    CHECK(near(next.exit_price, 1.13752));  // following high - slippage
}

void compatibility_scopes() {
    for (bool coof : {false, true}) {
        for (Guard guard : {Guard::Pending, Guard::Fee, Guard::Risk,
                            Guard::Fx, Guard::Pyramiding, Guard::Raw}) {
            Probe p(coof, false, 2, guard);
            p.run(bars.data(), static_cast<int>(bars.size()));
            if (guard == Guard::Fx && coof) {
                // Existing unsupported combination: no admitted position, so
                // it is not counted as a liquidation compatibility control.
                CHECK(p.last_error().find("does not support calc_on_order_fills")
                      != std::string::npos);
                CHECK(p.rows().empty());
                continue;
            }
            CHECK(p.last_error().empty());
            double total = 0;
            int calls = 0;
            for (const auto& row : p.rows()) {
                total += row.qty;
                if (row.exit_comment != "Margin call") continue;
                ++calls;
                // TradingView, recorded 2026-12-13 with orders on the close
                // and slippage 2 ticks: a far exit stop that waits, an entry
                // by strategy.order, a cap of 100 filled orders, pyramiding 2
                // and a 1e-12 percent commission each move nothing. The
                // one-unit call comes at the next open, less the slippage,
                // with and without calculation on fills, and never on the
                // entry's own bar. A conversion rate of exactly 1 was not
                // recorded with orders on the close, so that scope keeps its
                // old value until it is.
                if (guard == Guard::Fx) {
                    CHECK(row.exit_time == 1000);
                    continue;
                }
                CHECK(row.exit_time == 2000);
                CHECK(row.qty == 1.0);
                CHECK(near(row.exit_price, 1.13590));
            }
            if (guard != Guard::Fx) CHECK(calls == 1);
            CHECK(near(total, qty));
            CHECK(near(p.remaining(), 0));
        }
    }
}

void opening_only_and_real_deficit() {
    for (bool coof : {false, true}) {
        auto later = bars;
        later[1].open = 1.13600; // exact money at O; a later point has the deficit
        later[1].low = 1.13592;
        Probe p(coof, false);
        p.run(later.data(), static_cast<int>(later.size()));
        // TradingView, recorded 2026-12-13: the call that waits from the
        // entry's close is dropped at this open, because what would be left
        // does not fit there. The open lies nearer the low, so the low comes
        // next; it is short again and sends one unit, less the slippage. The
        // script's close then fills at the next point of the path, the high,
        // with calculation on fills, and at the bar's close without it.
        CHECK(p.rows().size() == 2);
        if (p.rows().size() == 2) {
            CHECK(p.rows()[0].exit_comment == "Margin call");
            CHECK(p.rows()[0].exit_time == 2000);
            CHECK(p.rows()[0].qty == 1.0);
            CHECK(near(p.rows()[0].exit_price, 1.13590));
            CHECK(p.rows()[1].exit_comment == "SURVIVOR");
            CHECK(near(p.rows()[1].exit_price, coof ? 1.13752 : 1.13733));
            CHECK(near(p.rows()[1].qty, qty - 1.0));
        }
        // TradingView, recorded 2026-12-13: strategy.order takes the same
        // money test as strategy.entry, strictly and without a tolerance. An
        // order that costs 0.001 more than the account is not sent, so nothing
        // fills and no call follows.
        Probe shortfall(coof, false);
        shortfall.literal_shortfall_at_entry();
        CHECK(shortfall.rows().empty());
        CHECK(near(shortfall.remaining(), 0));
    }
    Probe default_funded(true, true, 2, Guard::None, false, true);
    default_funded.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(default_funded.last_error().empty());
    CHECK(default_funded.rows().size() == 1);
    if (default_funded.rows().size() == 1) {
        CHECK(near(default_funded.rows()[0].qty, qty));
        CHECK(near(default_funded.rows()[0].exit_price, 1.13733));
        CHECK(default_funded.rows()[0].exit_comment == "SURVIVOR");
    }
}
}

int main() {
    for (int pyramid_limit : {0, 1}) {
        for (bool coof : {false, true}) {
            covered_control(coof, false, 2, pyramid_limit);
            covered_control(coof, true, 2, pyramid_limit);
            covered_control(coof, true, 0, pyramid_limit);
        }
    }
    next_orders_keep_waypoint_order();
    compatibility_scopes();
    opening_only_and_real_deficit();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
