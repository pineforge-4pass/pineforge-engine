// Refs #1146: same-cycle opposite-side market entry fill order under
// process_orders_on_close = true, calc_on_order_fills = false, fixed qty 1,
// commission 0, slippage 0. TradingView fills the long market entry before the
// short one whatever the call order and whatever the base side.
// Pinned values are TradingView readings (pineforge-engine#1146):
//   - two same-bar pairs (t7, t8: trades 19-21 and 22-24),
//   - 12 fill-cycle segments (pyramiding=3: f1-f4, fk1, fk2;
//     pyramiding=1: h1-h4, hk1, hk2).
// Two BOUNDARY rows (limit pair, stop pair) pin that non-market entries keep
// their existing order ("TradingView not read; this change leaves it as it was").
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

enum class RowKind {
    MarketPair,
    BoundaryLimitPair,
    BoundaryStopPair,
    NamedCloses,
    HeldBracket,
};

struct ExpectedTrade {
    std::string entry_id;
    std::string exit_id;
    bool is_long;
    double qty;
    int entry_at_close = -1;
    int exit_at_close = -1;
};

struct Row {
    const char* row;
    const char* tag;
    RowKind kind;
    int pyramiding;
    CommissionType commission_type;
    bool lot_is_long;
    bool with_close;
    bool turn_first;
    double expected_pos;
    std::size_t expected_lots;
    std::vector<ExpectedTrade> expected_trades;
    bool process_orders_on_close = true;
    bool bar_magnifier = false;
    double commission_value = 0.0;
    int slippage = 0;
    double base_qty = 1.0;
    double entry_qty = 1.0;
    bool with_exit_on_base = false;
    bool with_oca_order = false;
    bool with_bar2_order_limit = false;
    double default_qty_value = 1.0;
    double base2_qty = 0.0;
    bool use_ls_ids = false;
    double margin = 100.0;
    QtyType default_qty_type = QtyType::FIXED;
    double margin_long_override = kNaN;
    double margin_short_override = kNaN;
    bool with_pending_rel_exit_on_turn = false;
    double pending_rel_exit_qty = kNaN;
    bool with_bar2_close_all = false;
    double bar2_close_qty = kNaN;
    bool with_other_id_close_setup = false;
    bool base_via_order = false;
    double partial_exit_base_qty = 0.0;
    bool with_second_reopen = false;
    bool with_second_turn = false;
    bool with_exit_limit_only = false;
    bool with_exit_stop_only = false;
    bool with_exit_trail_only = false;
    bool with_oca_name_only = false;
    bool with_oca_type_only = false;
    bool with_bar2_entry_limit = false;
    bool with_bar2_entry_stop = false;
    double qty_step = kNaN;
    // Set on a shape that was not measured on TradingView: the row runs and prints what the engine does, and
    // neither its position nor its trades are compared.
    const char* not_compared = nullptr;
    bool bracket_before_pair = false;
    bool bracket_stop_marketable = false;
    bool synthetic_closes = false;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Row& r) : r_(r) {
        source::PineStrategyConfig cfg;
        cfg.process_orders_on_close = r.process_orders_on_close;
        cfg.calc_on_order_fills = false;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(r.default_qty_type);
        cfg.default_qty_value = r.default_qty_value;
        cfg.pyramiding = r.pyramiding;
        if (r.kind == RowKind::HeldBracket) cfg.close_entries_rule_any = true;
        cfg.commission_type = static_cast<int>(r.commission_type);
        cfg.commission_value = r.commission_value;
        cfg.slippage = r.slippage;
        cfg.margin_long = std::isfinite(r.margin_long_override) ? r.margin_long_override : r.margin;
        cfg.margin_short = std::isfinite(r.margin_short_override) ? r.margin_short_override : r.margin;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        if (std::isfinite(r.qty_step) && r.qty_step > 0.0) {
            set_syminfo_metadata("qty_step", r.qty_step);
        }
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        const std::string tag(r_.tag);
        const bool lot_long = r_.lot_is_long;
        const bool opp_long = !lot_long;
        if (r_.kind == RowKind::HeldBracket && i <= 2) {
            if (i == 0) strategy_entry("H", lot_long, kNaN, kNaN, r_.base_qty);
            if (i == 2) {
                pos_before = live_position_size();
                const auto bracket = [&] {
                    // Both levels are inside the bar. Only the named leg is marketable at its close.
                    const double edge = r_.bracket_stop_marketable == lot_long ? bar.high : bar.low;
                    strategy_exit("X", "H", (bar.close + edge) / 2, (bar.close + 3 * edge) / 4);
                };
                if (r_.bracket_before_pair) bracket();
                strategy_entry("S", false, kNaN, kNaN, r_.entry_qty);
                strategy_entry("B", true, kNaN, kNaN, r_.entry_qty);
                if (!r_.bracket_before_pair) bracket();
            }
            return;
        }
        if (r_.kind == RowKind::NamedCloses && i <= 2) {
            if (i == 0) strategy_entry("A", lot_long, kNaN, kNaN, r_.base_qty);
            if (i == 1) strategy_entry("B", lot_long, kNaN, kNaN, r_.base2_qty);
            if (i == 2) {
                pos_before = live_position_size();
                const auto turn = [&] { strategy_entry("T", opp_long, kNaN, kNaN, r_.entry_qty); };
                if (r_.turn_first) turn();
                if (r_.synthetic_closes) {
                    strategy_close("A");
                    strategy_close("B");
                } else {
                    strategy_close("A", "", kNaN, kNaN, false, (12ULL << 32) | 5ULL);
                    strategy_close("B", "", kNaN, kNaN, false, (13ULL << 32) | 5ULL);
                }
                if (!r_.turn_first) turn();
            }
            return;
        }
        if (r_.kind == RowKind::BoundaryLimitPair) {
            if (i == 2) {
                pos_before = live_position_size();
                strategy_entry(tag + "-short", false, 200.0, kNaN, 1.0);
                strategy_entry(tag + "-long", true, 205.0, kNaN, 1.0);
            } else if (i == 3) {
                pos_after = live_position_size();
                lots_after = physical_position().lot_count;
                strategy_close_all();
            } else if (i == 4) {
                strategy_cancel_all();
                pos_final = live_position_size();
                lots_final = physical_position().lot_count;
            }
            return;
        }
        if (r_.kind == RowKind::BoundaryStopPair) {
            if (i == 2) {
                pos_before = live_position_size();
                strategy_entry(tag + "-short", false, kNaN, 199.75, 1.0);
                strategy_entry(tag + "-long", true, kNaN, 200.25, 1.0);
            } else if (i == 3) {
                pos_after = live_position_size();
                lots_after = physical_position().lot_count;
                strategy_close_all();
            } else if (i == 4) {
                strategy_cancel_all();
                pos_final = live_position_size();
                lots_final = physical_position().lot_count;
            }
            return;
        }
        if (r_.with_other_id_close_setup) {
            if (i == 0) {
                strategy_entry(tag + "-other", lot_long, kNaN, kNaN, r_.base_qty);
            } else if (i == 1) {
                strategy_entry(tag + "-base", lot_long, kNaN, kNaN, r_.base_qty);
            } else if (i == 2) {
                strategy_close(tag + "-base");
            } else if (i == 3) {
                pos_before = live_position_size();
                strategy_close(tag + "-other");
                strategy_entry(tag + "-reopen", lot_long, kNaN, kNaN, r_.entry_qty);
                strategy_entry(tag + "-turn", opp_long, kNaN, kNaN, r_.entry_qty);
            } else if (i == 4) {
                pos_after = live_position_size();
                lots_after = physical_position().lot_count;
                strategy_close_all();
            } else if (i == 5) {
                strategy_cancel_all();
                pos_final = live_position_size();
                lots_final = physical_position().lot_count;
            }
            return;
        }
        if (i == 0) {
            if (r_.base_qty > 0.0) {
                if (r_.base_via_order) {
                    strategy_order(tag + "-base", lot_long, r_.base_qty);
                } else {
                    strategy_entry(tag + "-base", lot_long, kNaN, kNaN, r_.base_qty);
                }
            }
        } else if (i == 1) {
            if (r_.base2_qty > 0.0) {
                strategy_entry(tag + "-base2", lot_long, kNaN, kNaN, r_.base2_qty);
            }
            if (r_.partial_exit_base_qty > 0.0) {
                strategy_exit(tag + "-px", tag + "-base", lot_long ? 50.0 : 205.0, kNaN,
                              kNaN, kNaN, kNaN, 100.0, {}, r_.partial_exit_base_qty);
            }
            if (r_.with_exit_on_base) {
                strategy_exit(tag + "-exit", tag + "-base", 50.0, 500.0);
            }
            if (r_.with_exit_limit_only) {
                strategy_exit(tag + "-exit", tag + "-base", 50.0, kNaN);
            }
            if (r_.with_exit_stop_only) {
                strategy_exit(tag + "-exit", tag + "-base", kNaN, 500.0);
            }
            if (r_.with_exit_trail_only) {
                strategy_exit(tag + "-exit", tag + "-base", kNaN, kNaN, kNaN, 50.0, 50.0);
            }
            if (r_.with_oca_order) {
                strategy_entry(tag + "-oca", true, 50.0, kNaN, 1.0, {}, tag + "-grp", 1);
            }
            if (r_.with_oca_name_only) {
                strategy_entry(tag + "-oca", true, 50.0, kNaN, 1.0, {}, tag + "-grp", 0);
            }
            if (r_.with_oca_type_only) {
                strategy_entry(tag + "-oca", true, 50.0, kNaN, 1.0, {}, {}, 1);
            }
        } else if (i == 2) {
            pos_before = live_position_size();
            if (r_.with_bar2_close_all) {
                strategy_close_all();
            } else if (std::isfinite(r_.bar2_close_qty)) {
                strategy_close(tag + "-base", {}, r_.bar2_close_qty);
            } else if (r_.with_close) {
                strategy_close(tag + "-base");
            }
            const std::string reopen_id = r_.use_ls_ids
                ? (lot_long ? tag + "-L" : tag + "-S")
                : (r_.base_qty == 0.0
                       ? (lot_long ? tag + "-long" : tag + "-short")
                       : (tag + "-reopen"));
            const std::string turn_id = r_.use_ls_ids
                ? (opp_long ? tag + "-L" : tag + "-S")
                : (r_.base_qty == 0.0
                       ? (opp_long ? tag + "-long" : tag + "-short")
                       : (tag + "-turn"));
            if (r_.turn_first) {
                strategy_entry(turn_id, opp_long, kNaN, kNaN, r_.entry_qty);
                strategy_entry(reopen_id, lot_long, kNaN, kNaN, r_.entry_qty);
            } else {
                strategy_entry(reopen_id, lot_long, kNaN, kNaN, r_.entry_qty);
                if (r_.with_second_reopen) {
                    strategy_entry(tag + "-reopen2", lot_long, kNaN, kNaN, r_.entry_qty);
                }
                strategy_entry(turn_id, opp_long, kNaN, kNaN, r_.entry_qty);
                if (r_.with_second_turn) {
                    strategy_entry(tag + "-turn2", opp_long, kNaN, kNaN, r_.entry_qty);
                }
            }
            if (r_.with_pending_rel_exit_on_turn) {
                strategy_exit(tag + "-px", turn_id, kNaN, kNaN, kNaN, kNaN, kNaN,
                              100.0, {}, r_.pending_rel_exit_qty, {}, 100.0, 100.0);
            }
            if (r_.with_bar2_order_limit) {
                strategy_order(tag + "-ord", true, 1.0, 50.0, kNaN);
            }
            if (r_.with_bar2_entry_limit) {
                strategy_entry(tag + "-lim", true, 50.0, kNaN, 1.0);
            }
            if (r_.with_bar2_entry_stop) {
                strategy_entry(tag + "-stp", true, kNaN, 500.0, 1.0);
            }
        } else if (i == 3) {
            pos_after = live_position_size();
            lots_after = physical_position().lot_count;
            strategy_close_all();
        } else if (i == 4) {
            strategy_cancel_all();
            pos_final = live_position_size();
            lots_final = physical_position().lot_count;
        }
    }

    const Row& r_;
    double pos_before = kNaN;
    double pos_after = kNaN;
    std::size_t lots_after = 0;
    double pos_final = kNaN;
    std::size_t lots_final = 0;
};

int run_row(const Row& r) {
    constexpr int kBars = 6;
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(kBars));
    for (int i = 0; i < kBars; ++i) {
        const double p = r.kind == RowKind::BoundaryStopPair ? 200.0 : (200.0 + i);
        bars.push_back({p, p + 0.5, p - 0.5, p, 1000.0, kStart + i * kStep});
    }
    Host host(r);
    if (r.bar_magnifier) {
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", true, 4,
                 MagnifierDistribution::ENDPOINTS);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    }

    const double total_base = r.base_qty + r.base2_qty - r.partial_exit_base_qty;
    const double expected_before = r.kind == RowKind::MarketPair || r.kind == RowKind::NamedCloses
        || r.kind == RowKind::HeldBracket
        ? (total_base > 0.0 ? (r.lot_is_long ? total_base : -total_base) : 0.0)
        : 0.0;
    if (!host.last_error().empty() || !near(host.pos_before, expected_before)
        || std::isnan(host.pos_after) || std::isnan(host.pos_final)) {
        std::fprintf(
            stderr,
            "NOT COMPARED %s: error='%s' pos_before=%g expected=%g pos_after=%g pos_final=%g\n",
            r.row, host.last_error().c_str(), host.pos_before, expected_before,
            host.pos_after, host.pos_final);
        return 2;
    }

    if (r.not_compared != nullptr) {
        std::printf("NOT COMPARED %s: %s; pos=%g lots=%zu trades=%zu\n", r.row, r.not_compared,
                    host.pos_after, host.lots_after, host.closed_trade_count());
        for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            std::printf("  got[%zu]: entry=%s exit=%s side=%s qty=%g\n", idx,
                        got.entry_id.c_str(), got.exit_id.c_str(),
                        got.is_long ? "long" : "short", got.qty);
        }
        return 0;
    }

    bool ok = near(host.pos_after, r.expected_pos)
        && host.lots_after == r.expected_lots
        && near(host.pos_final, 0.0)
        && host.lots_final == 0U
        && host.closed_trade_count() == r.expected_trades.size();
    if (ok) {
        for (std::size_t idx = 0; idx < r.expected_trades.size(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            const ExpectedTrade& want = r.expected_trades[idx];
            if (got.entry_id != want.entry_id || got.exit_id != want.exit_id
                || got.is_long != want.is_long || !near(got.qty, want.qty)
                || (want.entry_at_close >= 0 && (got.entry_bar_index != want.entry_at_close
                    || !near(got.entry_price, bars.at(want.entry_at_close).close)))
                || (want.exit_at_close >= 0 && (got.exit_bar_index != want.exit_at_close
                    || !near(got.exit_price, bars.at(want.exit_at_close).close)))) {
                ok = false;
                break;
            }
        }
    }
    std::printf(
        "%s %s: pos=%g (expected %g) lots=%zu (expected %zu) pos_final=%g lots_final=%zu trades=%zu (expected %zu)\n",
        ok ? "PASS" : "FAIL", r.row, host.pos_after, r.expected_pos,
        host.lots_after, r.expected_lots, host.pos_final, host.lots_final,
        host.closed_trade_count(), r.expected_trades.size());
    for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
        const Trade got = host.get_trade(static_cast<int>(idx));
        std::printf("  got[%zu]: entry=%s exit=%s side=%s qty=%g\n", idx,
                    got.entry_id.c_str(), got.exit_id.c_str(),
                    got.is_long ? "long" : "short", got.qty);
    }
    return ok ? 0 : 1;
}

Row two_named_closes(const char* name, bool held_long, bool turn_first, bool synthetic = false) {
    // measured on TradingView with owned scripts (2026-12-05)
    Row r{name, "", RowKind::NamedCloses, 2, CommissionType::CASH_PER_ORDER,
          held_long, false, turn_first, held_long ? -1.0 : 1.0, 1U,
          {{"A", turn_first ? "T" : "__close__A", held_long, 1.0, 0, 2},
           {"B", turn_first ? "T" : "__close__B", held_long, 2.0, 1, 2},
           {"T", "__close__", !held_long, 1.0, 2}}};
    r.base2_qty = 2.0;
    r.synthetic_closes = synthetic;
    return r;
}

Row held_bracket(const char* name, bool held_long, bool before_pair, bool marketable_stop) {
    // measured on TradingView with owned scripts (2026-12-05)
    const bool stop_fills = held_long && !before_pair && marketable_stop;
    Row r{name, "", RowKind::HeldBracket, 3, CommissionType::CASH_PER_ORDER,
          held_long, false, false, stop_fills ? 0.0 : 1.0, stop_fills ? 0U : 1U,
          {{"H", held_long ? "S" : "B", held_long, 1.0, 0, 2},
           {"B", "S", true, 1.0, 2, 2},
           {"B", stop_fills ? "X" : "__close__", true, 1.0, 2, stop_fills ? 2 : -1}}};
    r.bracket_before_pair = before_pair;
    r.bracket_stop_marketable = marketable_stop;
    return r;
}
} // namespace

int main() {
    const std::vector<Row> rows = {
        two_named_closes("nc2l_closes_first", true, false),
        two_named_closes("nc2l_entry_first", true, true),
        two_named_closes("nc2s_closes_first", false, false),
        two_named_closes("nc2s_entry_first", false, true),
        // Source-less synthetic calls (token 0); generated code never takes this path.
        two_named_closes("nc2l_closes_first_synthetic", true, false, true),
        two_named_closes("nc2l_entry_first_synthetic", true, true, true),
        two_named_closes("nc2s_closes_first_synthetic", false, false, true),
        two_named_closes("nc2s_entry_first_synthetic", false, true, true),
        held_bracket("long_exit_after_stop", true, false, true),
        held_bracket("long_exit_after_limit", true, false, false),
        held_bracket("long_exit_before_stop", true, true, true),
        held_bracket("short_exit_after_stop", false, false, true),
        // TradingView reading, trades 19-21 (tag t7):
        // long base -> bar 2 close(t7-base), entry(t7-reopen, long), entry(t7-turn, short)
        // -> bar 3 pos=-1, lots=1, closed by strategy_close_all().
        {
            "t7_long_base_reopen_then_turn",
            "t7",
            RowKind::MarketPair,
            3,
            CommissionType::PERCENT,
            true,
            true,
            false,
            -1.0,
            1U,
            {
                {"t7-base", "__close__t7-base", true, 1.0},
                {"t7-reopen", "t7-turn", true, 1.0},
                {"t7-turn", "__close__", false, 1.0},
            },
        },
        // TradingView reading, trades 22-24 (tag t8):
        // short base -> bar 2 close(t8-base), entry(t8-reopen, short), entry(t8-turn, long)
        // -> bar 3 pos=+1, lots=1, closed by strategy_close_all().
        {
            "t8_short_base_turn_then_reopen",
            "t8",
            RowKind::MarketPair,
            3,
            CommissionType::PERCENT,
            false,
            true,
            false,
            1.0,
            1U,
            {
                {"t8-base", "__close__t8-base", false, 1.0},
                {"t8-turn", "t8-reopen", true, 1.0},
                {"t8-turn", "__close__", true, 1.0},
            },
        },
        // TradingView reading, tag f1, pyramiding 3:
        // long base; bar 2 close, reopen(long), turn(short); tv_pos_bar3 = -1.
        {
            "f1_p3_long_base_close_reopen_turn",
            "f1",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            true,
            true,
            false,
            -1.0,
            1U,
            {
                {"f1-base", "__close__f1-base", true, 1.0},
                {"f1-reopen", "f1-turn", true, 1.0},
                {"f1-turn", "__close__", false, 1.0},
            },
        },
        // TradingView reading, tag f2, pyramiding 3:
        // long base; bar 2 close, turn(short), reopen(long); tv_pos_bar3 = +1.
        {
            "f2_p3_long_base_close_turn_reopen",
            "f2",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            true,
            true,
            true,
            1.0,
            1U,
            {
                {"f2-base", "__close__f2-base", true, 1.0},
                {"f2-reopen", "f2-turn", true, 1.0},
                {"f2-reopen", "__close__", true, 1.0},
            },
        },
        // TradingView reading, tag f3, pyramiding 3:
        // short base; bar 2 close, reopen(short), turn(long); tv_pos_bar3 = +1.
        {
            "f3_p3_short_base_close_reopen_turn",
            "f3",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            true,
            false,
            1.0,
            1U,
            {
                {"f3-base", "__close__f3-base", false, 1.0},
                {"f3-turn", "f3-reopen", true, 1.0},
                {"f3-turn", "__close__", true, 1.0},
            },
        },
        // TradingView reading, tag f4, pyramiding 3:
        // short base; bar 2 close, turn(long), reopen(short); tv_pos_bar3 = -1.
        {
            "f4_p3_short_base_close_turn_reopen",
            "f4",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            true,
            true,
            -1.0,
            1U,
            {
                {"f4-base", "__close__f4-base", false, 1.0},
                {"f4-turn", "f4-reopen", true, 1.0},
                {"f4-reopen", "__close__", false, 1.0},
            },
        },
        // TradingView reading, tag fk1, pyramiding 3:
        // long base; bar 2 reopen(long), turn(short) (no close); tv_pos_bar3 = -1.
        {
            "fk1_p3_long_base_no_close_reopen_turn",
            "fk1",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            true,
            false,
            false,
            -1.0,
            1U,
            {
                {"fk1-base", "fk1-turn", true, 1.0},
                {"fk1-reopen", "fk1-turn", true, 1.0},
                {"fk1-turn", "__close__", false, 1.0},
            },
        },
        // TradingView reading, tag fk2, pyramiding 3:
        // short base; bar 2 reopen(short), turn(long) (no close); tv_pos_bar3 = +1.
        // Same position as engine main (+1), different attribution (turn closed by reopen).
        {
            "fk2_p3_short_base_no_close_reopen_turn",
            "fk2",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"fk2-base", "fk2-turn", false, 1.0},
                {"fk2-turn", "fk2-reopen", true, 1.0},
                {"fk2-turn", "__close__", true, 1.0},
            },
        },
        // TradingView reading, tag h1, pyramiding 1:
        // long base; bar 2 close, reopen(long), turn(short); tv_pos_bar3 = -1.
        {
            "h1_p1_long_base_close_reopen_turn",
            "h1",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            true,
            true,
            false,
            -1.0,
            1U,
            {
                {"h1-base", "__close__h1-base", true, 1.0},
                {"h1-reopen", "h1-turn", true, 1.0},
                {"h1-turn", "__close__", false, 1.0},
            },
        },
        // TradingView reading, tag h2, pyramiding 1:
        // long base; bar 2 close, turn(short), reopen(long); tv_pos_bar3 = +1.
        {
            "h2_p1_long_base_close_turn_reopen",
            "h2",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            true,
            true,
            true,
            1.0,
            1U,
            {
                {"h2-base", "__close__h2-base", true, 1.0},
                {"h2-reopen", "h2-turn", true, 1.0},
                {"h2-reopen", "__close__", true, 1.0},
            },
        },
        // TradingView reading, tag h3, pyramiding 1:
        // short base; bar 2 close, reopen(short), turn(long); tv_pos_bar3 = +1.
        {
            "h3_p1_short_base_close_reopen_turn",
            "h3",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            false,
            true,
            false,
            1.0,
            1U,
            {
                {"h3-base", "__close__h3-base", false, 1.0},
                {"h3-turn", "h3-reopen", true, 1.0},
                {"h3-turn", "__close__", true, 1.0},
            },
        },
        // TradingView reading, tag h4, pyramiding 1:
        // short base; bar 2 close, turn(long), reopen(short); tv_pos_bar3 = -1.
        {
            "h4_p1_short_base_close_turn_reopen",
            "h4",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            false,
            true,
            true,
            -1.0,
            1U,
            {
                {"h4-base", "__close__h4-base", false, 1.0},
                {"h4-turn", "h4-reopen", true, 1.0},
                {"h4-reopen", "__close__", false, 1.0},
            },
        },
        // TradingView reading, tag hk1, pyramiding 1:
        // long base; bar 2 reopen(long), turn(short) (no close); tv_pos_bar3 = -1.
        {
            "hk1_p1_long_base_no_close_reopen_turn",
            "hk1",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            true,
            false,
            false,
            -1.0,
            1U,
            {
                {"hk1-base", "hk1-turn", true, 1.0},
                {"hk1-turn", "__close__", false, 1.0},
            },
        },
        // TradingView reading, tag hk2, pyramiding 1:
        // short base; bar 2 reopen(short), turn(long) (no close); tv_pos_bar3 = +1.
        {
            "hk2_p1_short_base_no_close_reopen_turn",
            "hk2",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"hk2-base", "hk2-turn", false, 1.0},
                {"hk2-turn", "__close__", true, 1.0},
            },
        },
        // BOUNDARY (TradingView not read; this change leaves it as it was):
        // opposite-side limit pair keeps existing order (short limit first).
        {
            "boundary_limit_pair_keeps_existing_order",
            "bl",
            RowKind::BoundaryLimitPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            0.0,
            0U,
            {
                {"bl-short", "bl-long", false, 1.0},
            },
        },
        // BOUNDARY (TradingView not read; this change leaves it as it was):
        // opposite-side stop pair keeps existing order (short stop first on O->L->H->C).
        {
            "boundary_stop_pair_keeps_existing_order",
            "bs",
            RowKind::BoundaryStopPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            0.0,
            0U,
            {
                {"bs-short", "bs-long", false, 1.0},
            },
        },
        // Boundary (a): process_orders_on_close off.
        {
            "boundary_a_pooc_off",
            "ba",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"ba-base", "ba-turn", false, 1.0},
                // expectation corrected: TradingView fills the buy before the short reopen.
                // Measured on TradingView with owned scripts (2026-12-02)
                {"ba-turn", "ba-reopen", true, 1.0},
                {"ba-turn", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/false,
        },
        // BOUNDARY (b): bar magnifier on. Not measured on TradingView and not compared. The rule of this change
        // predicts the result of the row without the magnifier: the turn fills first with two units.
        []() { Row r{
            "boundary_b_magnifier_on",
            "bb",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"bb-base", "bb-turn", false, 1.0},
                {"bb-reopen", "bb-turn", false, 1.0},
                {"bb-turn", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/true,
        };
            r.not_compared = "bar magnifier on, close, reopen and turn at one closing print";
            return r; }(),
        // Boundary (c): pyramiding 2.
        {
            "boundary_c_pyramiding_2",
            "bc",
            RowKind::MarketPair,
            2,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"bc-base", "bc-turn", false, 1.0},
                // expectation corrected: TradingView fills the buy before the short reopen.
                // Measured on TradingView with owned scripts (2026-12-02)
                {"bc-turn", "bc-reopen", true, 1.0},
                {"bc-turn", "__close__", true, 1.0},
            },
        },
        // TradingView reading, case d2: long first, sized by call order.
        {
            "flat_p1_commission_025_short_then_long",
            "d2",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"d2-L", "d2-S", true, 1.0},
                {"d2-L", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.25,
            /*slippage=*/0,
            /*base_qty=*/0.0,
            /*entry_qty=*/kNaN,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/1.0,
            /*base2_qty=*/0.0,
            /*use_ls_ids=*/true,
        },
        // BOUNDARY (e): slippage 1. Not measured on TradingView and not compared. The rule of this change predicts
        // the result of the row without slippage: the turn fills first with two units.
        []() { Row r{
            "boundary_e_slippage_nonzero",
            "be",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"be-base", "be-turn", false, 1.0},
                {"be-reopen", "be-turn", false, 1.0},
                {"be-turn", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/1,
        };
            r.not_compared = "slippage 1, reopen and turn at one closing print";
            return r; }(),
        // TradingView reading, case c2: long first, sized by call order.
        {
            "flat_p3_qty2_short_then_long",
            "c2",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            2.0,
            1U,
            {
                {"c2-L", "c2-S", true, 2.0},
                {"c2-L", "__close__", true, 2.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/0.0,
            /*entry_qty=*/kNaN,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/2.0,
            /*base2_qty=*/0.0,
            /*use_ls_ids=*/true,
        },
        // BOUNDARY: (g) live strategy.exit leg on the base. With an exit of the held lot live at the same close
        // TradingView still fills the buy first (measured on TradingView with owned scripts, 2026-12-05); the
        // engine keeps the call order here. Not asserted in this change, tracked in #1305.
        []() { Row r{
            "boundary_g_live_exit_leg",
            "bg",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"bg-base", "bg-turn", false, 1.0},
                {"bg-reopen", "bg-turn", false, 1.0},
                {"bg-turn", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/1.0,
            /*entry_qty=*/1.0,
            /*with_exit_on_base=*/true,
        };
            r.not_compared = "strategy.exit of the held lot live at the closing print, tracked in #1305";
            return r; }(),
        // BOUNDARY (not read; kept as today): (h) live OCA order on the book.
        {
            "boundary_h_live_oca_order",
            "bh",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"bh-base", "bh-turn", false, 1.0},
                {"bh-reopen", "bh-turn", false, 1.0},
                {"bh-turn", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/1.0,
            /*entry_qty=*/1.0,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/true,
        },
        // BOUNDARY (not read; kept as today): (i) live strategy.order limit on bar 2.
        {
            "boundary_i_same_bar_order_limit",
            "bi",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"bi-base", "bi-turn", false, 1.0},
                {"bi-reopen", "bi-turn", false, 1.0},
                {"bi-turn", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/1.0,
            /*entry_qty=*/1.0,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/true,
        },
        // TradingView reading, case a2: long first, sized by call order. From a flat book a short entry and
        // then a long entry are called at one close: the long fills first with two units, the short closes one of
        // them and opens nothing; measured on TradingView with owned scripts (2026-12-05)
        {
            "flat_p3_qty1_short_then_long",
            "a2",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"a2-L", "a2-S", true, 1.0},
                {"a2-L", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/0.0,
            /*entry_qty=*/kNaN,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/1.0,
            /*base2_qty=*/0.0,
            /*use_ls_ids=*/true,
        },
        // The same pair called the other way round, long entry and then short entry: the long still fills
        // first, with one unit; the short closes it and opens one unit, so the bar ends short;
        // measured on TradingView with owned scripts (2026-12-05)
        {
            "flat_p3_qty1_long_then_short",
            "a3",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            true,
            false,
            false,
            -1.0,
            1U,
            {
                {"a3-L", "a3-S", true, 1.0},
                {"a3-S", "__close__", false, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/0.0,
            /*entry_qty=*/kNaN,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/1.0,
            /*base2_qty=*/0.0,
            /*use_ls_ids=*/true,
        },
        // TradingView reading, case b2: long first, sized by call order.
        {
            "flat_p1_qty1_short_then_long",
            "b2",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"b2-L", "b2-S", true, 1.0},
                {"b2-L", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/0.0,
            /*entry_qty=*/kNaN,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/1.0,
            /*base2_qty=*/0.0,
            /*use_ls_ids=*/true,
        },
        // TradingView reading, case e1: long first, sized by call order.
        {
            "base_long_6_p1_qty2_short_then_long",
            "e1",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            true,
            false,
            true,
            2.0,
            1U,
            {
                {"e1-base", "e1-S", true, 6.0},
                {"e1-L", "e1-S", true, 2.0},
                {"e1-L", "__close__", true, 2.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/6.0,
            /*entry_qty=*/kNaN,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/2.0,
            /*base2_qty=*/0.0,
            /*use_ls_ids=*/true,
        },
        // TradingView reading, case g1: long first, sized by call order.
        {
            "base_long_6_p1_qty1_short_then_long",
            "g1",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            true,
            false,
            true,
            1.0,
            1U,
            {
                {"g1-base", "g1-S", true, 6.0},
                {"g1-L", "g1-S", true, 1.0},
                {"g1-L", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/6.0,
            /*entry_qty=*/kNaN,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/1.0,
            /*base2_qty=*/0.0,
            /*use_ls_ids=*/true,
        },
        // BOUNDARY: one base lot of three units. Not measured on TradingView and not compared (three market
        // entries' worth of units at one closing print follow the same buy-first order).
        []() { Row r{
            "boundary_j2_base_qty_3",
            "bj3",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            true,
            false,
            true,
            1.0,
            1U,
            {
                {"bj3-base", "bj3-turn", true, 3.0},
                {"bj3-turn", "bj3-reopen", false, 1.0},
                {"bj3-reopen", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/3.0,
            /*entry_qty=*/kNaN,
        };
            r.not_compared = "a base lot of three units under a default-sized turn at one closing print";
            return r; }(),
        // BOUNDARY: a base of two lots. Not measured on TradingView and not compared.
        []() { Row r{
            "boundary_j1_two_base_lots",
            "bj2",
            RowKind::MarketPair,
            3,
            CommissionType::CASH_PER_ORDER,
            true,
            false,
            true,
            1.0,
            1U,
            {
                {"bj2-base", "bj2-turn", true, 1.0},
                {"bj2-base2", "bj2-turn", true, 1.0},
                {"bj2-turn", "bj2-reopen", false, 1.0},
                {"bj2-reopen", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/1.0,
            /*entry_qty=*/kNaN,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/1.0,
            /*base2_qty=*/1.0,
        };
            r.not_compared = "a base of two lots under a default-sized turn at one closing print";
            return r; }(),
        // BOUNDARY (not read; kept as today): margin other than 100
        {
            "boundary_k_margin_25",
            "bk",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            1.0,
            1U,
            {
                {"bk-S", "bk-L", false, 1.0},
                {"bk-L", "__close__", true, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/0.0,
            /*entry_qty=*/kNaN,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/1.0,
            /*base2_qty=*/0.0,
            /*use_ls_ids=*/true,
            /*margin=*/25.0,
        },
        // BOUNDARY (not read; kept as today): a default quantity type other than fixed
        {
            "boundary_l_qty_type_percent",
            "bqt",
            RowKind::MarketPair,
            1,
            CommissionType::CASH_PER_ORDER,
            false,
            false,
            false,
            0.0,
            0U,
            {
                {"bqt-S", "bqt-L", false, 1.0},
            },
            /*process_orders_on_close=*/true,
            /*bar_magnifier=*/false,
            /*commission_value=*/0.0,
            /*slippage=*/0,
            /*base_qty=*/0.0,
            /*entry_qty=*/1.0,
            /*with_exit_on_base=*/false,
            /*with_oca_order=*/false,
            /*with_bar2_order_limit=*/false,
            /*default_qty_value=*/1.0,
            /*base2_qty=*/0.0,
            /*use_ls_ids=*/true,
            /*margin=*/100.0,
            /*default_qty_type=*/QtyType::PERCENT_OF_EQUITY,
        },
        // BOUNDARY: not measured on TradingView and not compared. The rule of this change predicts that the buys fill
        // first and that the turn opens its own units plus the units still held after the closes due at that print.
        []() {
            Row r{"boundary_turn_first_no_close_p1", "btf", RowKind::MarketPair, 1,
                  CommissionType::CASH_PER_ORDER, true, false, true, 0.0, 0U,
                  {{"btf-base", "btf-turn", true, 1.0},
                   {"btf-turn", "btf-reopen", false, 1.0}}};
            r.not_compared = "turn called before the reopen with no close due at the closing print, pyramiding 1";
            return r;
        }(),
        // One short lot is closed by its id, a short reopen and then a long turn are called on the same bar, and a
        // relative exit waits on the turn. At that close the buys fill before the sell: the close takes the held
        // lot, the turn opens two units, the reopen closes one of them and the exit closes the other;
        // measured on TradingView with owned scripts (2026-12-05)
        []() {
            Row r{"boundary_pending_relative_exit", "bpx", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, true, false, 0.0, 0U,
                  {{"bpx-base", "__close__bpx-base", false, 1.0},
                   {"bpx-turn", "bpx-reopen", true, 1.0},
                   {"bpx-turn", "bpx-px", true, 1.0}}};
            r.with_pending_rel_exit_on_turn = true;
            return r;
        }(),
        // With its own quantity the exit never fills, so one unit of the turn stays open after the reopen
        // closed the other; measured on TradingView with owned scripts (2026-12-05)
        []() {
            Row r{"boundary_pending_relative_exit_unanchored", "bpxu", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, true, false, 1.0, 1U,
                  {{"bpxu-base", "__close__bpxu-base", false, 1.0},
                   {"bpxu-turn", "bpxu-reopen", true, 1.0},
                   {"bpxu-turn", "__close__", true, 1.0}}};
            r.with_pending_rel_exit_on_turn = true;
            r.pending_rel_exit_qty = 1.0;
            return r;
        }(),
        // BOUNDARY (not read; engine main's result): close-all
        []() {
            Row r{"boundary_close_all", "bca", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 0.0, 0U,
                  {{"bca-base", "__close__", false, 1.0},
                   {"bca-turn", "bca-reopen", true, 1.0}}};
            r.with_bar2_close_all = true;
            return r;
        }(),
        // BOUNDARY (not read; engine main's result): partial-close
        []() {
            Row r{"boundary_partial_close", "bpc", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, -4.0, 2U,
                  {{"bpc-base", "__close__bpc-base", false, 2.0},
                   {"bpc-base", "bpc-turn", false, 1.0},
                   {"bpc-base", "__close__", false, 3.0},
                   {"bpc-reopen", "__close__", false, 1.0}}};
            r.base_qty = 6.0;
            r.bar2_close_qty = 2.0;
            return r;
        }(),
        // BOUNDARY: not measured on TradingView and not compared. The rule of this change predicts that the buys fill
        // first and that the turn opens its own units plus the units still held after the closes due at that print.
        []() {
            Row r{"boundary_other_id_close", "boic", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 0.0, 0U,
                  {{"boic-other", "__close__boic-base", false, 1.0},
                   {"boic-base", "__close__boic-other", false, 1.0},
                   {"boic-reopen", "boic-turn", false, 1.0}}};
            r.with_other_id_close_setup = true;
            r.not_compared = "two named closes due at one closing print (turn sizing), tracked in #1309";
            return r;
        }(),
        // BOUNDARY: not measured on TradingView and not compared. The rule of this change predicts that the buys fill
        // first and that the turn opens its own units plus the units still held after the closes due at that print.
        []() {
            Row r{"boundary_order_base", "bob", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bob-base", "bob-turn", false, 1.0},
                   {"bob-reopen", "bob-turn", false, 1.0},
                   {"bob-turn", "__close__", true, 1.0}}};
            r.base_via_order = true;
            r.not_compared = "base opened by strategy.order, reopen and turn at one closing print";
            return r;
        }(),
        // BOUNDARY: not measured on TradingView and not compared. The rule of this change predicts that the buys fill
        // first and that the turn opens its own units plus the units still held after the closes due at that print.
        []() {
            Row r{"boundary_partial_exit_base", "bpeb", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bpeb-base", "bpeb-px", false, 1.0},
                   {"bpeb-base", "bpeb-turn", false, 1.0},
                   {"bpeb-reopen", "bpeb-turn", false, 1.0},
                   {"bpeb-turn", "__close__", true, 1.0}}};
            r.base_qty = 2.0;
            r.partial_exit_base_qty = 1.0;
            r.not_compared = "base partly closed by an exit, reopen and turn at one closing print";
            return r;
        }(),
        // BOUNDARY: not measured on TradingView and not compared. The rule of this change predicts that the buys fill
        // first and that the turn opens its own units plus the units still held after the closes due at that print.
        []() {
            Row r{"boundary_two_same_side_short", "btss", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"btss-base", "btss-turn", false, 1.0},
                   {"btss-reopen", "btss-turn", false, 1.0},
                   {"btss-reopen2", "btss-turn", false, 1.0},
                   {"btss-turn", "__close__", true, 1.0}}};
            r.with_second_reopen = true;
            r.not_compared = "three market entries at one closing print, two of them sells";
            return r;
        }(),
        // BOUNDARY: not measured on TradingView and not compared. The rule of this change predicts that the buys fill
        // first and that the turn opens its own units plus the units still held after the closes due at that print.
        []() {
            Row r{"boundary_two_same_side_long", "btsl", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 2.0, 2U,
                  {{"btsl-base", "btsl-turn", false, 1.0},
                   {"btsl-reopen", "btsl-turn", false, 1.0},
                   {"btsl-turn", "__close__", true, 1.0},
                   {"btsl-turn2", "__close__", true, 1.0}}};
            r.with_second_turn = true;
            r.not_compared = "three market entries at one closing print, two of them buys";
            return r;
        }(),
        // BOUNDARY (not asserted in this change; see row (g)): live exit limit leg only
        []() {
            Row r{"boundary_g_exit_limit_only", "bgl", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bgl-base", "bgl-turn", false, 1.0},
                   {"bgl-reopen", "bgl-turn", false, 1.0},
                   {"bgl-turn", "__close__", true, 1.0}}};
            r.with_exit_limit_only = true;
            r.not_compared = "strategy.exit limit leg of the held lot live at the closing print, tracked in #1305";
            return r;
        }(),
        // BOUNDARY (not asserted in this change; see row (g)): live exit stop leg only
        []() {
            Row r{"boundary_g_exit_stop_only", "bgs", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bgs-base", "bgs-turn", false, 1.0},
                   {"bgs-reopen", "bgs-turn", false, 1.0},
                   {"bgs-turn", "__close__", true, 1.0}}};
            r.with_exit_stop_only = true;
            r.not_compared = "strategy.exit stop leg of the held lot live at the closing print, tracked in #1305";
            return r;
        }(),
        // BOUNDARY (not asserted in this change; see row (g)): live exit trail leg only
        []() {
            Row r{"boundary_g_exit_trail_only", "bgt", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bgt-base", "bgt-turn", false, 1.0},
                   {"bgt-reopen", "bgt-turn", false, 1.0},
                   {"bgt-turn", "__close__", true, 1.0}}};
            r.with_exit_trail_only = true;
            r.not_compared = "strategy.exit trail leg of the held lot live at the closing print, tracked in #1305";
            return r;
        }(),
        // BOUNDARY (not read; engine main's result): live OCA order with name only
        []() {
            Row r{"boundary_h_oca_name_only", "bhn", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bhn-base", "bhn-turn", false, 1.0},
                   {"bhn-reopen", "bhn-turn", false, 1.0},
                   {"bhn-turn", "__close__", true, 1.0}}};
            r.with_oca_name_only = true;
            return r;
        }(),
        // BOUNDARY (not read; engine main's result): live OCA order with type only
        []() {
            Row r{"boundary_h_oca_type_only", "bht", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bht-base", "bht-turn", false, 1.0},
                   {"bht-reopen", "bht-turn", false, 1.0},
                   {"bht-turn", "__close__", true, 1.0}}};
            r.with_oca_type_only = true;
            return r;
        }(),
        // BOUNDARY (not read; engine main's result): same-bar entry with a limit level
        []() {
            Row r{"boundary_i_same_bar_entry_limit", "bil", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bil-base", "bil-turn", false, 1.0},
                   {"bil-reopen", "bil-turn", false, 1.0},
                   {"bil-turn", "__close__", true, 1.0}}};
            r.with_bar2_entry_limit = true;
            return r;
        }(),
        // BOUNDARY (not read; engine main's result): same-bar entry with a stop level
        []() {
            Row r{"boundary_i_same_bar_entry_stop", "bis", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bis-base", "bis-turn", false, 1.0},
                   {"bis-reopen", "bis-turn", false, 1.0},
                   {"bis-turn", "__close__", true, 1.0}}};
            r.with_bar2_entry_stop = true;
            return r;
        }(),
        // BOUNDARY (not read; engine main's result): margin_long other than 100
        []() {
            Row r{"boundary_k_margin_long_25_only", "bkl", RowKind::MarketPair, 1,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bkl-S", "bkl-L", false, 1.0},
                   {"bkl-L", "__close__", true, 1.0}}};
            r.base_qty = 0.0;
            r.entry_qty = kNaN;
            r.use_ls_ids = true;
            r.margin_long_override = 25.0;
            r.margin_short_override = 100.0;
            return r;
        }(),
        // BOUNDARY (not read; engine main's result): margin_short other than 100
        []() {
            Row r{"boundary_k_margin_short_25_only", "bks", RowKind::MarketPair, 1,
                  CommissionType::CASH_PER_ORDER, false, false, false, 1.0, 1U,
                  {{"bks-S", "bks-L", false, 1.0},
                   {"bks-L", "__close__", true, 1.0}}};
            r.base_qty = 0.0;
            r.entry_qty = kNaN;
            r.use_ls_ids = true;
            r.margin_long_override = 100.0;
            r.margin_short_override = 25.0;
            return r;
        }(),
        // TradingView reading: long first, sized by call order.
        []() {
            Row r{"flat_p1_commission_01_pct_short_then_long", "cp1", RowKind::MarketPair, 1,
                  CommissionType::PERCENT, false, false, false, 1.0, 1U,
                  {{"cp1-L", "cp1-S", true, 1.0},
                   {"cp1-L", "__close__", true, 1.0}}};
            r.commission_value = 0.1;
            r.base_qty = 0.0;
            r.entry_qty = kNaN;
            r.default_qty_value = 1.0;
            r.use_ls_ids = true;
            return r;
        }(),
        // TradingView reading: long first, sized by call order.
        []() {
            Row r{"flat_p3_qty5_short_then_long", "q5f", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 5.0, 1U,
                  {{"q5f-L", "q5f-S", true, 5.0},
                   {"q5f-L", "__close__", true, 5.0}}};
            r.base_qty = 0.0;
            r.entry_qty = kNaN;
            r.default_qty_value = 5.0;
            r.use_ls_ids = true;
            return r;
        }(),
        // BOUNDARY: not measured on TradingView and not compared. The rule of this change predicts that the buys fill
        // first and that the turn opens its own units plus the units still held after the closes due at that print.
        []() {
            Row r{"boundary_close_all_qty_step", "bcaq", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, 0.0, 0U,
                  {{"bcaq-base", "__close__", false, 1.0},
                   {"bcaq-reopen", "bcaq-turn", false, 1.0}}};
            r.with_bar2_close_all = true;
            r.qty_step = 1.0;
            r.not_compared = "close_all with a quantity step, reopen and turn at one closing print";
            return r;
        }(),
        // BOUNDARY: partial close with a quantity step. Not measured on TradingView and not compared. The rule of
        // this change predicts that the turn opens its own unit plus the four units the partial close leaves held.
        []() {
            Row r{"boundary_partial_close_qty_step", "bpcq", RowKind::MarketPair, 3,
                  CommissionType::CASH_PER_ORDER, false, false, false, -4.0, 2U,
                  {{"bpcq-base", "__close__bpcq-base", false, 2.0},
                   {"bpcq-base", "bpcq-turn", false, 1.0},
                   {"bpcq-base", "__close__", false, 3.0},
                   {"bpcq-reopen", "__close__", false, 1.0}}};
            r.base_qty = 6.0;
            r.bar2_close_qty = 2.0;
            r.qty_step = 1.0;
            r.not_compared = "partial close with a quantity step, reopen and turn at one closing print";
            return r;
        }(),
    };
    int status = 0;
    for (const auto& r : rows) {
        const int rc = run_row(r);
        if (rc > status) status = rc;
    }
    return status;
}
