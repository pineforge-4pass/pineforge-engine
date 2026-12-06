// Refs #1366: two limit orders of one side, placed on one bar, that both trade
// at the next bar's open. process_orders_on_close = false,
// calc_on_order_fills = false, fixed quantities, commission 0, slippage 0,
// pyramiding 4.
//
// #1366: TradingView fills two limit orders that trade at the same open least
// marketable first (lowest buy limit, highest sell limit), whatever the
// placement order; measured on a TradingView export of an owned diagnostic
// script, tests/fixtures/limit_open_order_tv/ (strategy.pine and
// tv_trades.csv).
//
// Each row places a more marketable limit (a buy limit above the close, a sell
// limit below it) and a less marketable one (a buy limit below the close, a
// sell limit above it) on one bar, in the row's order; the next bar opens
// through both levels, so both fill at that open price. In every row the less
// marketable limit fills first. The row asserts the closed trades in order:
// which order filled first, and the quantity each slice gets.
//   - entry rows: two strategy.order limit entries from flat, A (more
//     marketable, qty 2) and B (less marketable, qty 5), both lots closed
//     together by strategy.close_all, first in first out;
//   - exit rows: one market entry of 3, then two strategy.exit limit legs of
//     that position, X1 (more marketable, qty 1) and X2 (less marketable,
//     qty 2), which together close it.
//   The exit rows follow two TradingView exports of owned diagnostic
//   scripts. Long exit rows: shapes E and F of the fixture above, two
//   sell-limit exit legs of one long, where the higher sell limit fills
//   first. Short exit rows: a second capture (2026-12-06) of two buy-limit
//   exit legs of one short, the lower placed first (72 shapes) or the
//   higher placed first (72 shapes); in all 144 the lower buy limit fills
//   first, both legs at the next open.
//
// Two more rows read the adapter's working-order list (pending_intent_view())
// after the re-queue: the kernel queue is re-ranked for the shared open, the
// list keeps placement order.
#include <pineforge/bar.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1704067200000LL;
constexpr std::int64_t kStep = 900000LL;

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6; }

enum class RowKind {
    EntryPair,
    ExitPair,
};

struct ExpectedTrade {
    std::string entry_id;
    std::string exit_id;  // empty: not compared (a strategy.close_all row)
    bool is_long;
    double qty;
    double entry_price;
    double exit_price;
};

struct Row {
    const char* row;
    RowKind kind;
    bool is_long;  // the side of the entries (EntryPair) or of the position (ExitPair)
    std::vector<ExpectedTrade> expected_trades;
    bool less_marketable_first = false;  // place the less marketable limit first
};

// Bars 0 and 1 trade around 100; from bar 2 on the price stands at 99 (a gap
// down through both buy limits) or at 101 (a gap up through both sell limits).
double bar_price(int i, bool gap_up) {
    if (i < 2) return 100.0;
    return gap_up ? 101.0 : 99.0;
}

// The gap the row's limits need: buy limits (long entries, a short
// position's exits) are crossed by a gap down, sell limits by a gap up.
bool row_gaps_up(const Row& r) {
    return r.kind == RowKind::EntryPair ? !r.is_long : r.is_long;
}

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Row& r) : r_(r) {
        source::PineStrategyConfig cfg;
        cfg.process_orders_on_close = false;
        cfg.calc_on_order_fills = false;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 4;
        cfg.commission_type = static_cast<int>(CommissionType::PERCENT);
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const bool is_long = r_.is_long;
        if (r_.kind == RowKind::EntryPair) {
            if (i == 1) {
                // Close 100. A: the more marketable limit (qty 2); B: the
                // less marketable one (qty 5); placed in the row's order.
                const double more = is_long ? 100.50 : 99.50;
                const double less = is_long ? 99.80 : 100.20;
                if (r_.less_marketable_first) {
                    strategy_order("B", is_long, 5.0, less);
                    strategy_order("A", is_long, 2.0, more);
                } else {
                    strategy_order("A", is_long, 2.0, more);
                    strategy_order("B", is_long, 5.0, less);
                }
            } else if (i == 3) {
                pos_after = live_position_size();
                strategy_close_all();
            } else if (i == 4) {
                strategy_cancel_all();
                pos_final = live_position_size();
            }
            return;
        }
        if (i == 0) {
            strategy_entry("P", is_long, kNaN, kNaN, 3.0);
        } else if (i == 1) {
            // Close 100, position 3. X1: the more marketable exit limit
            // (qty 1); X2: the less marketable one (qty 2); placed in the
            // row's order.
            pos_before = live_position_size();
            const double more = is_long ? 99.50 : 100.50;
            const double less = is_long ? 100.20 : 99.80;
            if (r_.less_marketable_first) {
                strategy_exit("X2", "P", less, kNaN, kNaN, kNaN, kNaN, 100.0, {}, 2.0);
                strategy_exit("X1", "P", more, kNaN, kNaN, kNaN, kNaN, 100.0, {}, 1.0);
            } else {
                strategy_exit("X1", "P", more, kNaN, kNaN, kNaN, kNaN, 100.0, {}, 1.0);
                strategy_exit("X2", "P", less, kNaN, kNaN, kNaN, kNaN, 100.0, {}, 2.0);
            }
        } else if (i == 3) {
            pos_after = live_position_size();
        } else if (i == 4) {
            strategy_cancel_all();
            pos_final = live_position_size();
        }
    }

    const Row& r_;
    double pos_before = kNaN;
    double pos_after = kNaN;
    double pos_final = kNaN;
};

int run_row(const Row& r) {
    constexpr int kBars = 6;
    const bool gap_up = row_gaps_up(r);
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(kBars));
    for (int i = 0; i < kBars; ++i) {
        const double p = bar_price(i, gap_up);
        bars.push_back({p, p + 0.2, p - 0.2, p, 1000.0, kStart + i * kStep});
    }
    Host host(r);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const double expected_after = r.kind == RowKind::EntryPair ? (r.is_long ? 7.0 : -7.0) : 0.0;
    const bool exit_setup_ok = r.kind == RowKind::EntryPair
        || near(host.pos_before, r.is_long ? 3.0 : -3.0);
    if (!host.last_error().empty() || !exit_setup_ok || std::isnan(host.pos_after)
        || std::isnan(host.pos_final)) {
        std::fprintf(stderr,
                     "NOT COMPARED %s: error='%s' pos_before=%g pos_after=%g pos_final=%g\n",
                     r.row, host.last_error().c_str(), host.pos_before, host.pos_after,
                     host.pos_final);
        return 2;
    }

    bool ok = near(host.pos_after, expected_after)
        && near(host.pos_final, 0.0)
        && host.closed_trade_count() == r.expected_trades.size();
    if (ok) {
        for (std::size_t idx = 0; idx < r.expected_trades.size(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            const ExpectedTrade& want = r.expected_trades[idx];
            if (got.entry_id != want.entry_id
                || (!want.exit_id.empty() && got.exit_id != want.exit_id)
                || got.is_long != want.is_long || !near(got.qty, want.qty)
                || !near(got.entry_price, want.entry_price)
                || !near(got.exit_price, want.exit_price)) {
                ok = false;
                break;
            }
        }
    }
    std::printf("%s %s: pos_after=%g (expected %g) pos_final=%g trades=%zu (expected %zu)\n",
                ok ? "PASS" : "FAIL", r.row, host.pos_after, expected_after, host.pos_final,
                host.closed_trade_count(), r.expected_trades.size());
    for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
        const Trade got = host.get_trade(static_cast<int>(idx));
        std::printf("  got[%zu]: entry=%s exit=%s side=%s qty=%g entry_price=%g exit_price=%g\n",
                    idx, got.entry_id.c_str(), got.exit_id.c_str(),
                    got.is_long ? "long" : "short", got.qty, got.entry_price, got.exit_price);
    }
    return ok ? 0 : 1;
}

// The adapter's working-order list as pending_intent_view() reads it: order ids, in list order.
std::vector<std::string> working_order_ids(const source::PineStrategyHost& host) {
    std::vector<std::string> ids;
    const auto& view = host.pending_intent_view();
    for (int index = 0; index < view.size(); ++index) {
        pf_pending_order_v1_t row{};
        if (view.copy_v1(index, &row) == 0) ids.emplace_back(row.id);
    }
    return ids;
}

std::string joined(const std::vector<std::string>& ids) {
    std::string out;
    for (const auto& id : ids) out += (out.empty() ? "" : ",") + id;
    return out;
}

// Bars 0 and 1 at 100; from bar 2 on at 99 (gap_down) or still at 100.
std::vector<Bar> level_list_bars(bool gap_down) {
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) {
        const double p = gap_down ? bar_price(i, false) : 100.0;
        bars.push_back({p, p + 0.2, p - 0.2, p, 1000.0, kStart + i * kStep});
    }
    return bars;
}

// Places strategy.order buy limits of qty 1 on bar 1 (close 100), in the order given; reads the
// working-order list on bar 2 and at the run's first fill; closes everything on bar 3.
class LevelListHost final : public source::PineStrategyHost {
public:
    explicit LevelListHost(std::vector<std::pair<std::string, double>> limits)
        : limits_(std::move(limits)) {
        source::PineStrategyConfig cfg;
        cfg.process_orders_on_close = false;
        cfg.calc_on_order_fills = false;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 4;
        cfg.commission_type = static_cast<int>(CommissionType::PERCENT);
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 1) {
            for (const auto& placed : limits_) strategy_order(placed.first, true, 1.0, placed.second);
        } else if (i == 2) {
            on_bar_2 = working_order_ids(*this);
        } else if (i == 3) {
            strategy_close_all();
        }
    }

    std::vector<std::string> on_bar_2;
    std::vector<std::string> at_first_fill;
    bool filled = false;

protected:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent&,
                                 const NativeDecisionContext&) override {
        if (filled) return;
        filled = true;
        at_first_fill = working_order_ids(*this);
    }

private:
    std::vector<std::pair<std::string, double>> limits_;
};

// Buy limits A at 99.50 (the more marketable, placed first) and B at 99.00, so the re-queue re-prices
// A; no later bar reaches either. On bar 2 the list still holds A, B in placement order.
int run_list_keeps_placement_order_row() {
    const char* name = "long_limit_entries_working_list_keeps_placement_order";
    LevelListHost host({{"A", 99.50}, {"B", 99.00}});
    const auto bars = level_list_bars(false);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    if (!host.last_error().empty() || host.filled || host.on_bar_2.size() != 2) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' filled=%d list=[%s] (expected 2 orders, no fill)\n",
                     name, host.last_error().c_str(), host.filled ? 1 : 0, joined(host.on_bar_2).c_str());
        return 2;
    }
    const bool ok = host.on_bar_2 == std::vector<std::string>{"A", "B"};
    std::printf("%s %s: list on bar 2=[%s] (expected [A,B])\n", ok ? "PASS" : "FAIL", name,
                joined(host.on_bar_2).c_str());
    return ok ? 0 : 1;
}

// Buy limits A 100.50, B 100.20, C 99.80, placed in that order; bar 2 opens at 99, through all three.
// At the first fill the two still working stand in placement order, A, B. Three, not two: the filled
// order leaves the list before the observer runs, so a pair would leave one order to read. Only the
// list is asserted here; the fill order of three levels at one open is not measured.
int run_list_order_at_shared_open_fill_row() {
    const char* name = "long_limit_entries_shared_open_working_list_in_placement_order";
    LevelListHost host({{"A", 100.50}, {"B", 100.20}, {"C", 99.80}});
    const auto bars = level_list_bars(true);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    if (!host.last_error().empty() || host.at_first_fill.size() != 2 || host.closed_trade_count() != 3) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' list=[%s] (expected 2 orders) trades=%zu (expected 3)\n",
                     name, host.last_error().c_str(), joined(host.at_first_fill).c_str(),
                     host.closed_trade_count());
        return 2;
    }
    const bool ok = host.at_first_fill == std::vector<std::string>{"A", "B"};
    std::printf("%s %s: list at the first fill=[%s] (expected [A,B])\n", ok ? "PASS" : "FAIL", name,
                joined(host.at_first_fill).c_str());
    return ok ? 0 : 1;
}
} // namespace

int main() {
    // #1366: TradingView fills two limit orders that trade at the same open
    // least marketable first (lowest buy limit, highest sell limit), whatever
    // the placement order; measured on a TradingView export of an owned
    // diagnostic script, tests/fixtures/limit_open_order_tv/.
    const std::vector<Row> rows = {
        // Buy limits at close 100: A at 100.50 (qty 2) placed first, B at
        // 99.80 (qty 5) placed second; bar 2 opens at 99: B, the lower,
        // fills first, then A, both at 99.
        {
            "long_limit_entries_second_placed_fills_first",
            RowKind::EntryPair,
            true,
            {
                {"B", "", true, 5.0, 99.0, 99.0},
                {"A", "", true, 2.0, 99.0, 99.0},
            },
        },
        // Sell limits at close 100: A at 99.50 (qty 2) placed first, B at
        // 100.20 (qty 5) placed second; bar 2 opens at 101: B, the higher,
        // fills first, then A, both at 101.
        {
            "short_limit_entries_second_placed_fills_first",
            RowKind::EntryPair,
            false,
            {
                {"B", "", false, 5.0, 101.0, 101.0},
                {"A", "", false, 2.0, 101.0, 101.0},
            },
        },
        // Long 3 from 100; sell limits at close 100: X1 at 99.50 (qty 1)
        // placed first, X2 at 100.20 (qty 2) placed second; bar 2 opens at
        // 101: X2, the higher, closes 2 first, then X1 closes 1, both at 101.
        {
            "long_position_limit_exits_second_placed_fills_first",
            RowKind::ExitPair,
            true,
            {
                {"P", "X2", true, 2.0, 100.0, 101.0},
                {"P", "X1", true, 1.0, 100.0, 101.0},
            },
        },
        // Short 3 from 100; buy limits at close 100: X1 at 100.50 (qty 1)
        // placed first, X2 at 99.80 (qty 2) placed second; bar 2 opens at
        // 99: X2, the lower, closes 2 first, then X1 closes 1, both at 99.
        {
            "short_position_limit_exits_second_placed_fills_first",
            RowKind::ExitPair,
            false,
            {
                {"P", "X2", false, 2.0, 100.0, 99.0},
                {"P", "X1", false, 1.0, 100.0, 99.0},
            },
        },
        // The other placement: the less marketable limit placed first.
        // Buy limits at close 100: B at 99.80 (qty 5) placed first, A at
        // 100.50 (qty 2) placed second; bar 2 opens at 99: B, the lower,
        // fills first, then A, both at 99.
        {
            "long_limit_entries_lower_placed_first_fills_first",
            RowKind::EntryPair,
            true,
            {
                {"B", "", true, 5.0, 99.0, 99.0},
                {"A", "", true, 2.0, 99.0, 99.0},
            },
            true,
        },
        // Sell limits at close 100: B at 100.20 (qty 5) placed first, A at
        // 99.50 (qty 2) placed second; bar 2 opens at 101: B, the higher,
        // fills first, then A, both at 101.
        {
            "short_limit_entries_higher_placed_first_fills_first",
            RowKind::EntryPair,
            false,
            {
                {"B", "", false, 5.0, 101.0, 101.0},
                {"A", "", false, 2.0, 101.0, 101.0},
            },
            true,
        },
        // Long 3 from 100; sell limits at close 100: X2 at 100.20 (qty 2)
        // placed first, X1 at 99.50 (qty 1) placed second; bar 2 opens at
        // 101: X2, the higher, closes 2 first, then X1 closes 1, both at 101.
        {
            "long_position_limit_exits_higher_placed_first_fills_first",
            RowKind::ExitPair,
            true,
            {
                {"P", "X2", true, 2.0, 100.0, 101.0},
                {"P", "X1", true, 1.0, 100.0, 101.0},
            },
            true,
        },
        // Short 3 from 100; buy limits at close 100: X2 at 99.80 (qty 2)
        // placed first, X1 at 100.50 (qty 1) placed second; bar 2 opens at
        // 99: X2, the lower, closes 2 first, then X1 closes 1, both at 99.
        {
            "short_position_limit_exits_lower_placed_first_fills_first",
            RowKind::ExitPair,
            false,
            {
                {"P", "X2", false, 2.0, 100.0, 99.0},
                {"P", "X1", false, 1.0, 100.0, 99.0},
            },
            true,
        },
    };
    int status = 0;
    for (const auto& r : rows) {
        const int rc = run_row(r);
        if (rc > status) status = rc;
    }
    // The adapter's working-order list keeps placement order through the re-queue.
    for (const int rc : {run_list_keeps_placement_order_row(), run_list_order_at_shared_open_fill_row()}) {
        if (rc > status) status = rc;
    }
    return status;
}
