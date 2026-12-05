#include "l4a_native_route_guard.hpp"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60000;
constexpr std::int64_t rollover = 1736208000000LL; // 00:00 UTC on F+1
constexpr double unset = std::numeric_limits<double>::quiet_NaN();
constexpr char close_id[] = "k:z";

enum class Entry { BuyStop, SellStop, SellLimit, BuyLimit };
enum class Exit { CapOnFillBar, CapOnNextBar, ScriptOnNextBar };

struct Row {
    const char* name;
    Bar fill_bar, next_bar;
    Entry entry;
    double level, qty, cap;
    int pyramiding;
    double grid;
    Exit exit;
    double exit_price;
    // #1253 rows only: the tick size and the percent commission of the row.
    double tick = 1, fee_percent = 0;
};

class Strategy final : public source::PineStrategyHost {
public:
    explicit Strategy(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.pyramiding = row.pyramiding;
        config.commission_value = row.fee_percent;
        config.calc_on_order_fills = false;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_path_order(0);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(row.tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", row.grid);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            set_pine_risk_max_intraday_loss(row_.cap, false);
            const bool limit = row_.entry == Entry::SellLimit || row_.entry == Entry::BuyLimit;
            strategy_entry(close_id, row_.entry == Entry::BuyStop || row_.entry == Entry::BuyLimit,
                           limit ? row_.level : unset, limit ? unset : row_.level, row_.qty);
        } else if (pine_bar_index() == 2 && row_.exit == Exit::ScriptOnNextBar) {
            strategy_close(close_id, close_id);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        if (event.opened_units != 0) {
            ++entries;
            entry_bar = context.coordinate.interval_index;
            entry_price = event.resolved_price;
            entry_units = event.opened_units;
        }
    }

    int entries = 0, entry_bar = -1;
    double entry_price = unset, entry_units = 0;

private:
    const Row& row_;
};

bool equal(const Row& row, const char* field, double actual, double expected, int line) {
    if (actual == expected) return true;
    std::fprintf(stderr, "%s FAIL %s:%d: %s expected %g, got %g\n",
                 row.name, __FILE__, line, field, expected, actual);
    return false;
}

bool check_row(const Row& row, const Bar& first_bar) {
    Strategy strategy(row);
    const Bar bars[] = {first_bar, row.fill_bar, row.next_bar};
    strategy.run(bars, 3, "1", "1", true, 4, MagnifierDistribution::ENDPOINTS);
    if (strategy.last_run_status() != 0 || !strategy.last_error().empty()) {
        std::fprintf(stderr, "%s NOT COMPARED: expected status 0 and empty error, got %d (%s)\n",
                     row.name, strategy.last_run_status(), strategy.last_error().c_str());
        return false;
    }

#define CHECK_EQ(actual, expected) equal(row, #actual, (actual), (expected), __LINE__)
    const double units = (row.entry == Entry::BuyStop || row.entry == Entry::BuyLimit) ? row.qty : -row.qty;
    if (!CHECK_EQ(strategy.entries, 1) || !CHECK_EQ(strategy.entry_bar, 1)
        || !CHECK_EQ(strategy.entry_price, row.level) || !CHECK_EQ(strategy.entry_units, units)) {
        std::fprintf(stderr, "%s exit NOT COMPARED: expected one entry on F at %g for %g units; "
                     "got %d entries, bar %d, price %g, units %g\n", row.name, row.level,
                     units, strategy.entries, strategy.entry_bar, strategy.entry_price,
                     strategy.entry_units);
        return false;
    }

    int closes = 0, exit_bar = -1;
    double exit_price = unset;
    std::string comment;
    for (int i = 0; i < strategy.trade_count(); ++i) {
        const auto& trade = strategy.get_trade(i);
        if (trade.open_at_end) continue;
        ++closes;
        exit_bar = trade.exit_bar_index;
        exit_price = trade.exit_price;
        comment = trade.exit_comment;
    }
    if (!CHECK_EQ(closes, 1)) {
        std::fprintf(stderr, "%s exit details NOT COMPARED: expected 1 closed trade, got %d\n",
                     row.name, closes);
        return false;
    }
    const bool bar_ok = CHECK_EQ(exit_bar, row.exit == Exit::CapOnFillBar ? 1 : 2);
    const bool price_ok = CHECK_EQ(exit_price, row.exit_price);
#undef CHECK_EQ
    const char* expected = row.exit == Exit::ScriptOnNextBar ? close_id : source::kIntradayLossComment;
    if (comment != expected) {
        std::fprintf(stderr, "%s FAIL %s:%d: exit comment expected '%s', got '%s'\n",
                     row.name, __FILE__, __LINE__, expected, comment.c_str());
        return false;
    }
    return bar_ok && price_ok;
}

bool check_row(const Row& row) {
    const double o = row.fill_bar.open;
    return check_row(row, {o, o + 2, o - 3, o, 1, rollover - 2 * minute});
}

// Issue #1253. Every expectation below comes from this rule only: the bar path
// runs on prices rounded to the tick, floor(p / tick + 0.5), in the order O,
// the extreme nearer the open, the other extreme, C, then each later bar the
// same way. A path point whose rounded price equals the previous point's (the
// printed fill right after the open counts as a point) raises no risk check.
// The first checked point whose start-of-day loss (day-start equity, entry
// commission included) is at or past the cap closes the position at that
// point's rounded price.
// All three bars of a row share one UTC day and the position is flat at the
// day's start, so the loss of a long at price p is fee + qty * (fill - p) and
// the loss of a short is fee + qty * (p - fill), fee = fill * qty * percent / 100.
// Each entry is a stop the fill bar's open reaches exactly, so the fill prints
// right after the open at the open's price.
struct Issue1253Row {
    Bar first_bar;
    Row row;
};

int run_issue_1253_rows() {
    const std::int64_t t0 = rollover - 3 * minute, t1 = rollover - 2 * minute, t2 = rollover - minute;
    const Issue1253Row rows[] = {
        // (a) Short 1 unit at 100, tick 1, fee 4 % of 100 = 4, cap 3. F = O 100, H 100, L 94, C 100.
        // O 100, then the printed fill at 100 = the bar's high. H is the nearer extreme (0 < 6):
        // H 100 equals the fill's 100, no check. L 94 differs from 100: check, loss 4 + (94 - 100) = -2 < 3.
        // C 100 differs from 94: check, loss 4 + 0 = 4 >= 3. Close on F at 100.
        {{104, 105, 103, 104, 1, t0},
         {"i1253_a_high_is_fill", {100, 100, 94, 100, 1, t1}, {100, 101, 99, 100, 1, t2},
          Entry::SellStop, 100, 1, 3, 1, 1, Exit::CapOnFillBar, 100, 1, 4}},
        // (b) Long 1 unit at 100, tick 1, fee 4 % of 100 = 4, cap 3. F = O 100, H 106, L 100, C 100.
        // O 100, then the printed fill at 100. L is the nearer extreme (0 < 6): L 100 equals the
        // fill's 100, no check. H 106 differs from 100: check, loss 4 + (100 - 106) = -2 < 3.
        // C 100 differs from 106: check, loss 4 + 0 = 4 >= 3. Close on F at 100.
        {{96, 97, 95, 96, 1, t0},
         {"i1253_b_low_is_open_is_fill", {100, 106, 100, 100, 1, t1}, {100, 101, 99, 100, 1, t2},
          Entry::BuyStop, 100, 1, 3, 1, 1, Exit::CapOnFillBar, 100, 1, 4}},
        // (c) Long 1 unit at 100, tick 0.5, fee 4 % of 100 = 4, cap 3. F = O 100, H 100.2, L 97, C 98.
        // O 100, then the printed fill at 100. H is the nearer extreme (0.2 < 3): 100.2 / 0.5 = 200.4,
        // floor(200.9) = 200, so H rounds to 100, the fill's price: no check. L 97 / 0.5 = 194,
        // rounds to 97, differs from 100: check, loss 4 + (100 - 97) = 7 >= 3. Close on F at 97.
        {{96, 97, 95, 96, 1, t0},
         {"i1253_c_off_grid_extreme", {100, 100.2, 97, 98, 1, t1}, {98, 99, 97, 98, 1, t2},
          Entry::BuyStop, 100, 1, 3, 1, 1, Exit::CapOnFillBar, 97, 0.5, 4}},
        // (d) Long 1 unit at 100, tick 0.5, fee 4 % of 100 = 4, cap 3. F = O 100, H 100.2, L 100, C 100.
        // O 100, then the printed fill at 100. L is the nearer extreme (0 < 0.2): L 100, no check.
        // H 100.2 rounds to 100 (floor(200.9) = 200), equals 100: no check. C 100, no check.
        // F+1 = O 102, H 103, L 97, C 99. O 102 differs from 100: check, loss 4 - 2 = 2 < 3.
        // H is the nearer extreme (1 < 5): 103 differs from 102: check, loss 4 - 3 = 1 < 3.
        // L 97 differs from 103: check, loss 4 + 3 = 7 >= 3. Close on F+1 at 97.
        {{96, 97, 95, 96, 1, t0},
         {"i1253_d_later_bar", {100, 100.2, 100, 100, 1, t1}, {102, 103, 97, 99, 1, t2},
          Entry::BuyStop, 100, 1, 3, 1, 1, Exit::CapOnNextBar, 97, 0.5, 4}},
        // (e) Control. Long 1 unit at 100, tick 1, fee 1 % of 100 = 1, cap 4. F = O 100, H 101, L 96, C 98.
        // O 100, then the printed fill at 100. H is the nearer extreme (1 < 4): 101 differs from 100:
        // check, loss 1 - 1 = 0 < 4. L 96 differs from 101: check, loss 1 + 4 = 5 >= 4. Close on F at 96.
        {{96, 97, 95, 96, 1, t0},
         {"i1253_e_control", {100, 101, 96, 98, 1, t1}, {98, 99, 97, 98, 1, t2},
          Entry::BuyStop, 100, 1, 4, 1, 1, Exit::CapOnFillBar, 96, 1, 1}},
        // (g) Guard: this row passes before the change too. Fill inside the bar.
        // Long 1 unit by a stop at 104, tick 1, fee 0, cap 0.5.
        // F = O 101, H 110, L 100, C 103. L is the nearer extreme (1 < 9), so the path is O 101, L 100,
        // H 110, C 103 and the stop at 104 fills on the way from L to H, flat before it.
        // H 110 differs from the fill's 104: check, loss 104 - 110 = -6 < 0.5. H lies above the fill's
        // price and C below it. C 103 differs from 110: check, loss 104 - 103 = 1 >= 0.5. Close on F at 103.
        {{101, 102, 100, 101, 1, t0},
         {"i1253_g_fill_inside_bar", {101, 110, 100, 103, 1, t1}, {103, 104, 102, 103, 1, t2},
          Entry::BuyStop, 104, 1, 0.5, 1, 1, Exit::CapOnFillBar, 103, 1, 0}},
        // (h) A variant of a measured case: the breach is checked at the rounded price, the raw
        // price is inside the cap and the rounded price is past it. Here the rounded price lies
        // inside the bar's range.
        // Long 1 unit by a stop at 104, tick 1, fee 0, cap 1.8. F = O 101, H 110, L 100, C 102.4.
        // L is the nearer extreme (1 < 9), so the path is O 101, L 100, H 110, C 102.4 and the stop
        // at 104 fills on the way from L to H, flat before it. H 110 differs from the fill's 104:
        // check, loss 104 - 110 = -6 < 1.8. C 102.4 + 0.5 = 102.9, floor 102, so C rounds to 102,
        // differs from 110: check, loss 104 - 102 = 2 >= 1.8. Close on F at 102, inside 100..110.
        // At the raw 102.4 the loss would be 1.6 < 1.8, so a raw test finds no breach there.
        {{101, 102, 100, 101, 1, t0},
         {"i1253_h_rounded_breach_in_range", {101, 110, 100, 102.4, 1, t1}, {102, 103, 101, 102, 1, t2},
          Entry::BuyStop, 104, 1, 1.8, 1, 1, Exit::CapOnFillBar, 102, 1, 0}},
    };
    int failures = 0;
    for (const auto& item : rows) {
        const bool ok = check_row(item.row, item.first_bar);
        std::fprintf(stderr, "%s %s\n", item.row.name, ok ? "PASS" : "FAIL");
        if (!ok) ++failures;
    }
    return failures;
}
} // namespace

int main() {
    const Bar up{214, 238, 209, 227, 1, rollover - minute};
    const Bar down{286, 291, 262, 273, 1, rollover - minute};
    const Bar up_next{227, 232, 209, 224, 1, rollover};
    const Bar down_next{273, 291, 268, 276, 1, rollover};
    const Bar inside_buy{214, 244, 208, 221, 1, rollover - minute};
    const Bar inside_sell{286, 304, 278, 282, 1, rollover - minute};
    const Bar buy_next{230, 235, 208, 222, 1, rollover};
    const Bar sell_next{275, 292, 271, 285, 1, rollover};
    const Bar gap_only_next{205, 209, 200, 204, 1, rollover};
    const Bar open_walk_next{240, 242, 210, 215, 1, rollover};
    const Bar close_only_next{215, 217, 205, 210, 1, rollover};
    const Bar stop_after_low{100, 110, 99, 105, 1, rollover - minute};
    const Bar stop_after_low_next{104, 106, 99, 103, 1, rollover};
    const Row rows[] = {
        // C1/C2: After the buy at H only C loses cash, 2*(238-227) > 17; measured on TradingView with owned scripts (2026-12-04).
        {"pa", up, up_next, Entry::BuyStop, up.high, 2, 17, 1, 1, Exit::CapOnFillBar, up.close},
        // C1/C2: After the sale at L only C loses cash, 2*(273-262) > 17; measured on TradingView with owned scripts (2026-12-04).
        {"pax", down, down_next, Entry::SellStop, down.low, 2, 17, 1, 1, Exit::CapOnFillBar, down.close},
        // C1/C3: The buy loses 22 on F and at most 36 on F+1, both below 40, so k:z gets C on F+1; measured on TradingView with owned scripts (2026-12-04).
        {"pac", up, up_next, Entry::BuyStop, up.high, 2, 40, 1, 1, Exit::ScriptOnNextBar, up_next.close},
        // C1/C3: The sale loses 22 on F and at most 36 on F+1, both below 40, so k:z gets C on F+1; measured on TradingView with owned scripts (2026-12-04).
        {"paxc", down, down_next, Entry::SellStop, down.low, 2, 40, 1, 1, Exit::ScriptOnNextBar, down_next.close},
        // C1/C2: For 3.75 units the buy first loses more than 36 at C, 3.75*(238-227) = 41.25; measured on TradingView with owned scripts (2026-12-04).
        {"pav", up, up_next, Entry::BuyStop, up.high, 3.75, 36, 4, 0.25, Exit::CapOnFillBar, up.close},
        // C1/C2: For 3.75 units the sale first loses more than 36 at C, 3.75*(273-262) = 41.25; measured on TradingView with owned scripts (2026-12-04).
        {"paxv", down, down_next, Entry::SellStop, down.low, 3.75, 36, 4, 0.25, Exit::CapOnFillBar, down.close},
        // C1/C2: The buy at 235 on L-H gains at H and first breaches at C, 2*(235-221) > 17; measured on TradingView with owned scripts (2026-12-04).
        {"pb", inside_buy, buy_next, Entry::BuyStop, 235, 2, 17, 1, 1, Exit::CapOnFillBar, inside_buy.close},
        // C1/C2/L: The sale at 295 on L-H first breaches at that leg's H, 2*(304-295) > 13; measured on TradingView with owned scripts (2026-12-04, 2026-12-05).
        {"pbx", inside_sell, sell_next, Entry::SellLimit, 295, 2, 13, 1, 1, Exit::CapOnFillBar, inside_sell.high},
        // A long carried over F's close: F+1's day loss counts from F+1's first-bar open, not from F's close.
        // The base (the day's first-bar open) is measured on TradingView with owned scripts (2026-12-05); these
        // bars are a constructed instance of the measured classes. The buy at 238 loses 22 < 40 on F.
        // Gap alone: from F's close the open is 2*(227-205) = 44 >= 40 down, but from the open the loss is at
        // most 2*(205-200) = 10 < 40, so no cap and k:z gets C.
        {"pdg", up, gap_only_next, Entry::BuyStop, up.high, 2, 40, 1, 1, Exit::ScriptOnNextBar, gap_only_next.close},
        // C1/C2: Walk from the open: the path O 240, H 242, L 210 reaches 2*(240-210) = 60 >= 40 at L (only 34 from
        // F's close), so the cap closes at L, the first checked path point past it, as in rows pa to pbx.
        {"pdw", up, open_walk_next, Entry::BuyStop, up.high, 2, 40, 1, 1, Exit::CapOnNextBar, open_walk_next.low},
        // Previous close only: at L the loss from F's close is 2*(227-205) = 44 >= 40, but from the open it is
        // at most 2*(215-205) = 20 < 40, so no cap and k:z gets C. Without #1253's fix, pdg and pdc fail on the entry bar's fill point, not the day base.
        {"pdc", up, close_only_next, Entry::BuyStop, up.high, 2, 40, 1, 1, Exit::ScriptOnNextBar, close_only_next.close},
        // #1262: F = O 100, L 99 (the nearer extreme), H 110, C 105. The buy stop at 110 fills at H, so the walk starts there: C loses
        // 110-105 = 5 < 8, and the earlier L 99 (11 >= 8, before the position existed) is never counted. F+1 is a new day: from its
        // open 104 the loss is at most 104-99 = 5 < 8, so no cap and k:z gets C. A constructed instance of #1253's fill-point rule,
        // measured on TradingView with owned scripts (2026-12-04).
        {"i1262_stop_fill_after_earlier_low", stop_after_low, stop_after_low_next, Entry::BuyStop, 110, 1, 8, 1, 1,
         Exit::ScriptOnNextBar, stop_after_low_next.close},
    };
    int failures = run_issue_1253_rows();
    for (const auto& row : rows)
        if (!check_row(row)) ++failures;
    return failures == 0 ? 0 : 1;
}
