#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1704067200000LL;
constexpr std::int64_t kStep = 900000LL;
constexpr int kOcaCancel = 1;

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6; }

enum class Shape { OnClose, OnFill, AddedLot, CancelGroup, Reversal, CloseOnly,
                   NamedReopen, TrailCycle, FlatGateAll, FlatGateNamed,
                   CancelAllThenGroup, CloseAllThenGroup, WithdrawGroupMember, UngroupedLimit,
                   WithdrawGroupMemberLater };

struct ExpectedTrade {
    const char* entry_id;
    const char* exit_id;
    bool is_long;
    double qty;
    int entry_bar;
    double entry_price;
    int exit_bar;
    double exit_price;
};

struct Case {
    const char* tag;
    const char* name;
    Shape shape;
    double expected_before;
    double expected_after;
    std::vector<ExpectedTrade> trades;
};

bool is_flat_gate(Shape shape) {
    return shape == Shape::FlatGateAll || shape == Shape::FlatGateNamed;
}

bool uses_turn_signal(Shape shape) {
    return shape == Shape::OnClose || shape == Shape::OnFill
        || shape == Shape::AddedLot || shape == Shape::CancelGroup;
}

bool is_limit_case(Shape shape) {
    return shape == Shape::CancelAllThenGroup || shape == Shape::CloseAllThenGroup
        || shape == Shape::WithdrawGroupMember || shape == Shape::UngroupedLimit
        || shape == Shape::WithdrawGroupMemberLater;
}

class Strategy final : public source::PineStrategyHost {
public:
    explicit Strategy(Shape shape) : shape_(shape) {
        const bool trail = shape == Shape::TrailCycle;
        source::PineStrategyConfig cfg;
        cfg.initial_capital = trail ? 25000.0 : 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = trail ? 8.0 : 1.0;
        cfg.commission_type = static_cast<int>(trail ? CommissionType::CASH_PER_CONTRACT
                                                     : CommissionType::PERCENT);
        cfg.commission_value = trail ? 1.2 : 0.0;
        cfg.slippage = trail ? 2 : 0;
        cfg.margin_long = cfg.margin_short = trail ? 1.0 : 100.0;
        cfg.pyramiding = shape == Shape::AddedLot || shape == Shape::CancelGroup
            || shape == Shape::NamedReopen
            || (is_limit_case(shape) && shape != Shape::UngroupedLimit) ? 2 : 1;
        cfg.process_orders_on_close = shape == Shape::OnClose || shape == Shape::CloseOnly
            || shape == Shape::NamedReopen || trail || is_flat_gate(shape);
        cfg.calc_on_order_fills = shape == Shape::OnFill;
        cfg.close_entries_rule_any = shape == Shape::FlatGateNamed;
        configure_pine_strategy(cfg);
        set_syminfo_mintick(0.01);
        if (!trail) {
            set_syminfo_pointvalue(1.0);
            set_syminfo_timezone("UTC");
            set_syminfo_session("24x7");
        }
        if (shape == Shape::OnClose) set_syminfo_metadata("qty_step", 0.5);
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (shape_ == Shape::TrailCycle) {
            if (i == 0) {
                market_entry("E", true, 8.0);
                strategy_exit("X", "E", kNaN, kNaN, 150.0, 100.0);
            } else if (i == 2) {
                pos_before = live_position_size();
                strategy_close_all();
                market_entry("E2", true, 8.0);
                strategy_exit("X2", "E2", kNaN, kNaN, 1.0, 10.0);
            } else if (i == 3) {
                pos_after = pos_final = live_position_size();
            }
            return;
        }
        if (i == 0) {
            if (is_limit_case(shape_) && shape_ != Shape::CloseAllThenGroup) return;
            if (is_flat_gate(shape_) && signed_position_size() != 0.0) return;
            ++seed_calls;
            if (is_flat_gate(shape_) || shape_ == Shape::NamedReopen) strategy_entry("L", true);
            else market_entry("L", true);
            return;
        }
        if (i == 5 && std::isnan(pos_after)) {
            pos_after = live_position_size();
            if (shape_ == Shape::WithdrawGroupMemberLater)
                working_after_levels = pending_order_count();
            if (uses_turn_signal(shape_) || shape_ == Shape::Reversal || shape_ == Shape::NamedReopen
                || (is_limit_case(shape_) && pos_after < 0.0))
                strategy_close_all();
            return;
        }
        if (i == 6) {
            pos_final = live_position_size();
            return;
        }

        const bool signal = bar.close >= 102.0;
        switch (shape_) {
        case Shape::OnClose:
            if (i == 2) {
                pos_before = live_position_size();
                strategy_close_all();
                if (signal) short_entry();
            }
            break;
        case Shape::OnFill:
            if (i == 2 && std::isnan(pos_before)) {
                pos_before = live_position_size();
                strategy_close_all();
            } else if (i == 3) {
                ++close_bar_evaluations;
                if (close_bar_evaluations == 1 && signal && signed_position_size() == 0.0)
                    short_entry(106.0);
            }
            break;
        case Shape::AddedLot:
            if (i == 1) {
                strategy_order("A", true, 1.0);
            } else if (i == 2) {
                raw_position = live_position_size();
                strategy_close("L", "", 1.0);
            } else if (i == 3) {
                pos_before = live_position_size();
                strategy_close_all();
                if (signal) short_entry();
            }
            break;
        case Shape::CancelGroup:
            if (i == 1) {
                strategy_exit("Guard", "L", 105.0, kNaN, kNaN, kNaN, kNaN, 100.0,
                              {}, kNaN, {}, kNaN, 600.0);
            } else if (i == 2) {
                pos_before = live_position_size();
                strategy_cancel_all();
                strategy_close_all();
                if (signal) {
                    turn_requested = true;
                    strategy_entry("S", false, 104.0, kNaN, 1.0, {}, "Turn", kOcaCancel);
                    strategy_entry("Peer", false, 105.0, kNaN, 1.0, {}, "Turn", kOcaCancel);
                    strategy_entry("Withdrawn", false, 103.5, kNaN, 1.0, {}, "Turn", kOcaCancel);
                    strategy_cancel("Withdrawn");
                }
            }
            break;
        case Shape::CancelAllThenGroup:
        case Shape::CloseAllThenGroup:
        case Shape::WithdrawGroupMember:
        case Shape::UngroupedLimit:
            if (i == 2) {
                pos_before = live_position_size();
                if (shape_ == Shape::CancelAllThenGroup) strategy_cancel_all();
                else if (shape_ == Shape::CloseAllThenGroup) strategy_close_all();
                const bool grouped = shape_ != Shape::UngroupedLimit;
                short_limit("Near", 103.5, grouped);
                if (grouped) {
                    short_limit("Middle", 104.0, true);
                    short_limit("Far", 105.0, true);
                    if (shape_ == Shape::WithdrawGroupMember) {
                        strategy_cancel("Near");
                        ++withdrawal_calls;
                    }
                }
            }
            break;
        case Shape::WithdrawGroupMemberLater:
            if (i == 2) {
                pos_before = live_position_size();
                short_limit("Near", 108.0, true);
                short_limit("Middle", 109.0, true);
                short_limit("Far", 110.0, true);
            } else if (i == 3) {
                working_before_withdrawal = pending_order_count();
                strategy_cancel("Near");
                ++withdrawal_calls;
                working_after_withdrawal = pending_order_count();
            }
            break;
        case Shape::Reversal:
            if (i == 2) {
                pos_before = live_position_size();
                market_entry("S", false);
            }
            break;
        case Shape::CloseOnly:
            if (i == 2) {
                pos_before = live_position_size();
                strategy_close_all();
            }
            break;
        case Shape::NamedReopen:
            if (i == 2 && signed_position_size() > 0.0) {
                pos_before = live_position_size();
                strategy_close("L");
                strategy_entry("L_add", true);
            }
            break;
        case Shape::FlatGateAll:
        case Shape::FlatGateNamed:
            if (i == 1) {
                pos_before = live_position_size();
                if (shape_ == Shape::FlatGateAll) strategy_close_all();
                else strategy_close("L");
                gate_position = signed_position_size();
                if (gate_position == 0.0) {
                    ++seed_calls;
                    strategy_entry("L", true);
                }
            }
            break;
        case Shape::TrailCycle:
            break;
        }
    }

    double pos_before = kNaN;
    double pos_after = kNaN;
    double pos_final = kNaN;
    double raw_position = kNaN;
    double gate_position = kNaN;
    int seed_calls = 0;
    int close_bar_evaluations = 0;
    int limit_entry_calls = 0;
    int withdrawal_calls = 0;
    int working_before_withdrawal = -1;
    int working_after_withdrawal = -1;
    int working_after_levels = -1;
    bool turn_requested = false;

private:
    void market_entry(const char* id, bool is_long, double qty = 1.0) {
        strategy_entry(id, is_long, kNaN, kNaN, qty);
    }

    void short_entry(double limit = kNaN) {
        turn_requested = true;
        strategy_entry("S", false, limit, kNaN, 1.0);
    }

    void short_limit(const char* id, double limit, bool grouped) {
        if (grouped) strategy_entry(id, false, limit, kNaN, 1.0, {}, "Turn", kOcaCancel);
        else strategy_entry(id, false, limit, kNaN, 1.0);
        ++limit_entry_calls;
    }

    Shape shape_;
};

std::vector<Bar> bars_for(Shape shape) {
    if (shape == Shape::TrailCycle) {
        return {
            {298.50, 300.00, 298.30, 300.00, 100000.0, 1000000LL},
            {300.80, 301.20, 300.70, 300.90, 100000.0, 1000000LL + kStep},
            {301.00, 301.90, 300.85, 301.70, 100000.0, 1000000LL + 2 * kStep},
            {301.65, 301.80, 300.80, 301.10, 100000.0, 1000000LL + 3 * kStep},
        };
    }
    return {
        {99.0, 101.0, 98.0, 100.0, 1000.0, kStart},
        {101.0, 103.0, 100.0, 101.0, 1000.0, kStart + kStep},
        {102.0, 104.0, 101.0, 102.0, 1000.0, kStart + 2 * kStep},
        {103.0, 107.0, 102.0, 104.0, 1000.0, kStart + 3 * kStep},
        {104.0, shape == Shape::WithdrawGroupMemberLater ? 111.0 : 106.0,
         103.0, 104.0, 1000.0, kStart + 4 * kStep},
        {105.0, 107.0, 104.0, 105.0, 1000.0, kStart + 5 * kStep},
        {106.0, 108.0, 105.0, 106.0, 1000.0, kStart + 6 * kStep},
    };
}

bool matches(const Trade& got, const ExpectedTrade& want) {
    return got.entry_id == want.entry_id && got.exit_id == want.exit_id
        && got.is_long == want.is_long && near(got.qty, want.qty)
        && got.entry_bar_index == want.entry_bar && near(got.entry_price, want.entry_price)
        && got.exit_bar_index == want.exit_bar && near(got.exit_price, want.exit_price);
}

void print_trade(const char* label, std::size_t i, const char* entry, const char* exit,
                 bool is_long, double qty, int entry_bar, double entry_price,
                 int exit_bar, double exit_price) {
    std::printf("  %s[%zu]: entry=%s exit=%s side=%s qty=%g bar=%d@%.8f -> %d@%.8f\n",
                label, i, entry, exit, is_long ? "long" : "short", qty,
                entry_bar, entry_price, exit_bar, exit_price);
}

int run_case(const Case& c) {
    auto bars = bars_for(c.shape);
    Strategy strategy(c.shape);
    if (c.shape == Shape::TrailCycle) {
        strategy.run(bars.data(), static_cast<int>(bars.size()));
    } else {
        strategy.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    }

    const bool needs_raw_lot = c.shape == Shape::AddedLot;
    const bool needs_turn = uses_turn_signal(c.shape);
    const bool needs_gate = is_flat_gate(c.shape);
    const bool needs_fill_eval = c.shape == Shape::OnFill;
    const bool needs_limits = is_limit_case(c.shape);
    const bool later_withdrawal = c.shape == Shape::WithdrawGroupMemberLater;
    const int expected_limit_entries = c.shape == Shape::UngroupedLimit ? 1 : 3;
    const int expected_withdrawals = c.shape == Shape::WithdrawGroupMember || later_withdrawal ? 1 : 0;
    if (!strategy.last_error().empty() || !near(strategy.pos_before, c.expected_before)
        || !std::isfinite(strategy.pos_after) || !std::isfinite(strategy.pos_final)
        || (needs_raw_lot && !near(strategy.raw_position, 2.0))
        || (needs_turn && !strategy.turn_requested)
        || (needs_fill_eval && strategy.close_bar_evaluations < 2)
        || (needs_limits && (strategy.limit_entry_calls != expected_limit_entries
                             || strategy.withdrawal_calls != expected_withdrawals))
        || (later_withdrawal && strategy.working_before_withdrawal != 3)
        || (needs_gate && !std::isfinite(strategy.gate_position))) {
        std::fprintf(
            stderr, "NOT COMPARED %s %s: error='%s' (expected empty) "
            "pos_before=%g (expected %g) pos_after=%g pos_final=%g (expected finite)\n",
            c.tag, c.name, strategy.last_error().c_str(), strategy.pos_before,
            c.expected_before, strategy.pos_after, strategy.pos_final);
        if (needs_raw_lot)
            std::fprintf(stderr, "  position after add=%g (expected 2)\n", strategy.raw_position);
        if (needs_turn)
            std::fprintf(stderr, "  entry signal issued=%d (expected 1)\n",
                         static_cast<int>(strategy.turn_requested));
        if (needs_fill_eval)
            std::fprintf(stderr, "  close-bar evaluations=%d (expected at least 2)\n",
                         strategy.close_bar_evaluations);
        if (needs_limits)
            std::fprintf(stderr, "  limit entry calls=%d (expected %d) withdrawal calls=%d (expected %d)\n",
                         strategy.limit_entry_calls, expected_limit_entries,
                         strategy.withdrawal_calls, expected_withdrawals);
        if (later_withdrawal)
            std::fprintf(stderr, "  working before withdrawal=%d (expected 3)\n",
                         strategy.working_before_withdrawal);
        if (needs_gate)
            std::fprintf(stderr, "  close-bar gate position=%g (expected finite)\n", strategy.gate_position);
        return 2;
    }

    const std::size_t count = strategy.closed_trade_count();
    const bool aligned = count == c.trades.size();
    bool trades_match = aligned;
    if (aligned) {
        for (std::size_t i = 0; i < count; ++i)
            trades_match = matches(strategy.get_trade(static_cast<int>(i)), c.trades[i]) && trades_match;
    }
    const bool gate_ok = !needs_gate || (near(strategy.gate_position, 1.0) && strategy.seed_calls == 1);
    const bool group_ok = !later_withdrawal || (strategy.working_after_withdrawal == 0
        && strategy.working_after_levels == 0);
    const bool ok = trades_match && near(strategy.pos_after, c.expected_after)
        && near(strategy.pos_final, 0.0) && gate_ok && group_ok;
    std::printf("%s %s %s: pos_after=%g (expected %g) trades=%zu (expected %zu)\n",
                ok ? "PASS" : "FAIL", c.tag, c.name, strategy.pos_after, c.expected_after,
                count, c.trades.size());
    if (!ok) {
        std::printf("  pos_final=%g (expected 0)\n", strategy.pos_final);
        if (later_withdrawal)
            std::printf("  working after withdrawal=%d (expected 0), after levels=%d (expected 0)\n",
                        strategy.working_after_withdrawal, strategy.working_after_levels);
        if (needs_gate) {
            std::printf("  close-bar gate position=%g (expected 1) entry calls=%d (expected 1)\n",
                        strategy.gate_position, strategy.seed_calls);
        }
        if (!aligned) {
            std::printf("  NOT COMPARED %s trade fields: count=%zu expected=%zu\n",
                        c.tag, count, c.trades.size());
        }
        for (std::size_t i = 0; i < count; ++i) {
            const Trade got = strategy.get_trade(static_cast<int>(i));
            print_trade("got", i, got.entry_id.c_str(), got.exit_id.c_str(), got.is_long,
                        got.qty, got.entry_bar_index, got.entry_price, got.exit_bar_index, got.exit_price);
        }
        for (std::size_t i = 0; i < c.trades.size(); ++i) {
            const auto& want = c.trades[i];
            print_trade("expected", i, want.entry_id, want.exit_id, want.is_long,
                        want.qty, want.entry_bar, want.entry_price, want.exit_bar, want.exit_price);
        }
    }
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        // TradingView matches this (measured 2026-12-02)
        // Long 1: 0@100 to 2@102; short 1: 2@102 to 5@105. At bar 5: 1 - 1 - 1 = -1.
        {"P1", "close-tick-overlap", Shape::OnClose, 1.0, -1.0,
         {{"L", "__close__", true, 1.0, 0, 100.0, 2, 102.0},
          {"S", "__close__", false, 1.0, 2, 102.0, 5, 105.0}}},

        // TradingView matches this (measured 2026-12-02)
        // Long 1: 1@101 to 3@103; short 1: 3@106 to 6@106. At bar 5: 1 - 1 - 1 = -1.
        {"C1", "fill-callback-overlap", Shape::OnFill, 1.0, -1.0,
         {{"L", "__close__", true, 1.0, 1, 101.0, 3, 103.0},
          {"S", "__close__", false, 1.0, 3, 106.0, 6, 106.0}}},

        // TradingView matches this (measured 2026-12-02)
        // Longs: 1@101 to 3@103 and 2@102 to 4@104; short: 4@104 to 6@106. At bar 5: 2 - 1 - 1 - 1 = -1.
        {"Y1", "next-open-overlap-after-add-and-reduction", Shape::AddedLot, 1.0, -1.0,
         {{"L", "__close__L", true, 1.0, 1, 101.0, 3, 103.0},
          {"A", "__close__", true, 1.0, 2, 102.0, 4, 104.0},
          {"S", "__close__", false, 1.0, 4, 104.0, 6, 106.0}}},

        // TradingView fills none of the three short limits (measured 2026-12-02).
        // Engine today: long 1, 1@101 to 3@103; short 1, 3@104 to 6@106.
        {"O1", "surviving-limit-after-close", Shape::CancelGroup, 1.0, 0.0,
         {{"L", "__close__", true, 1.0, 1, 101.0, 3, 103.0}}},

        // TradingView: 1 trade (measured 2026-12-02)
        // Bar 3 reaches 103.5 before 104 and 105. Short 1: 3@103.5 to 6@106; 0 - 1 + 1 = 0.
        {"OA", "cancel-all-before-group", Shape::CancelAllThenGroup, 0.0, -1.0,
         {{"Near", "__close__", false, 1.0, 3, 103.5, 6, 106.0}}},

        // TradingView: 2 trades (measured 2026-12-02)
        // Long 1: 1@101 to 3@103; short 1: 3@103.5 to 6@106. Position: 1 - 1 - 1 + 1 = 0.
        {"OB", "close-all-before-group", Shape::CloseAllThenGroup, 1.0, -1.0,
         {{"L", "__close__", true, 1.0, 1, 101.0, 3, 103.0},
          {"Near", "__close__", false, 1.0, 3, 103.5, 6, 106.0}}},

        // TradingView: 0 trades and flat (measured 2026-12-02)
        // Bar 3 would reach 103.5 before 104 and 105. Withdrawing 103.5 leaves 3 - 3 = 0 limits.
        {"OC", "withdraw-one-from-group", Shape::WithdrawGroupMember, 0.0, 0.0, {}},

        // TradingView: 1 trade (measured 2026-12-02)
        // Bar 3 opens at 103 and reaches 103.5. Short 1: 3@103.5 to 6@106; 0 - 1 + 1 = 0.
        {"OD", "ungrouped-limit", Shape::UngroupedLimit, 0.0, -1.0,
         {{"Near", "__close__", false, 1.0, 3, 103.5, 6, 106.0}}},

        // Recorded on TradingView: readoff-oca-1213.md:17 (resting orders) and
        // readoff-ocac-1213.md:13-16,20 (two stop entries).
        // Applying RULES.md:77,84 to OE: cancelling Near one bar after placing
        // the three limits cancels the whole group. The next bar reaches all three
        // levels, but none fills and the position stays flat.
        // expectation corrected: 2 working -> 0, 1 trade -> 0, position -1 -> 0,
        // because the withdrawal ends the whole cancel group before prices reach the limits.
        {"OE", "later-withdrawal-ends-group", Shape::WithdrawGroupMemberLater, 0.0, 0.0, {}},

        {"K1", "plain-reversal", Shape::Reversal, 1.0, -1.0,
         {{"L", "S", true, 1.0, 1, 101.0, 3, 103.0},
          {"S", "__close__", false, 1.0, 3, 103.0, 6, 106.0}}},
        {"K2", "close-without-entry", Shape::CloseOnly, 1.0, 0.0,
         {{"L", "__close__", true, 1.0, 0, 100.0, 2, 102.0}}},
        {"K3", "named-close-keeps-market-reopen", Shape::NamedReopen, 1.0, 1.0,
         {{"L", "__close__L", true, 1.0, 0, 100.0, 2, 102.0},
          {"L_add", "__close__", true, 1.0, 2, 102.0, 5, 105.0}}},
        {"K4", "close-and-reopen-starts-fresh-trail", Shape::TrailCycle, 8.0, 0.0,
         {{"E", "__close__", true, 8.0, 0, 300.02, 2, 301.68},
          {"E2", "X2", true, 8.0, 2, 301.72, 3, 301.68}}},
        {"K5", "close-all-keeps-flat-gate-closed", Shape::FlatGateAll, 1.0, 0.0,
         {{"L", "__close__", true, 1.0, 0, 100.0, 1, 101.0}}},
        {"K6", "named-close-keeps-flat-gate-closed", Shape::FlatGateNamed, 1.0, 0.0,
         {{"L", "__close__L", true, 1.0, 0, 100.0, 1, 101.0}}},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
