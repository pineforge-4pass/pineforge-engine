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
};

class Strategy final : public source::PineStrategyHost {
public:
    explicit Strategy(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.pyramiding = row.pyramiding;
        config.commission_value = 0;
        config.calc_on_order_fills = false;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_path_order(0);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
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

bool check_row(const Row& row) {
    Strategy strategy(row);
    const double o = row.fill_bar.open;
    const Bar bars[] = {{o, o + 2, o - 3, o, 1, rollover - 2 * minute},
                        row.fill_bar, row.next_bar};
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
    const Bar gap{217, 230, 212, 224, 1, rollover};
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
        // C1/C2: The sale at 295 on L-H first breaches at that leg's H, 2*(304-295) > 13; measured on TradingView with owned scripts (2026-12-04).
        {"pbx", inside_sell, sell_next, Entry::SellLimit, 295, 2, 13, 1, 1, Exit::CapOnFillBar, inside_sell.high},
        // derived from the C2 rule: the buy at 205 on H-L first loses 2*(205-196) = 18 > 13 at L, so it closes at 196 on F.
        {"pbl", {214, 222, 196, 218, 1, rollover - minute}, buy_next, Entry::BuyLimit, 205, 2, 13, 1, 1, Exit::CapOnFillBar, 196},
        // derived from the C2 rule: the sale at 295 on L-H first loses 3.75*(304-295) = 33.75 > 30 at H, so it closes at 304 on F.
        {"pbxv", inside_sell, sell_next, Entry::SellLimit, 295, 3.75, 30, 4, 0.25, Exit::CapOnFillBar, inside_sell.high},
        // C1/C3/C4: F loses at most 28 and F+1 loses 2*(221-208) = 26 < 33 despite a 54 peak-to-trough fall, so k:z gets C; measured on TradingView with owned scripts (2026-12-04).
        {"pbc", inside_buy, buy_next, Entry::BuyStop, 235, 2, 33, 1, 1, Exit::ScriptOnNextBar, buy_next.close},
        // C1/C3/C4: F loses at most 18 and F+1 loses 2*(292-282) = 20 < 27 despite a 42 peak-to-trough fall, so k:z gets C; measured on TradingView with owned scripts (2026-12-04).
        {"pbxc", inside_sell, sell_next, Entry::SellLimit, 295, 2, 27, 1, 1, Exit::ScriptOnNextBar, sell_next.close},
        // C1/C2/C4: F loses 22 < 26 and F+1 loses 20 at O then 30 at L from F's close of 227, so the cap gets L; measured on TradingView with owned scripts (2026-12-04).
        {"pbr", up, gap, Entry::BuyStop, up.high, 2, 26, 1, 1, Exit::CapOnNextBar, gap.low},
    };
    int failures = 0;
    for (const auto& row : rows)
        if (!check_row(row)) ++failures;
    return failures == 0 ? 0 : 1;
}
