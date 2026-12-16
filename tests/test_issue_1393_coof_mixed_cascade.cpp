// Issue #1393: with calc_on_order_fills, a cascade on one historical bar that
// mixes a close or an exit with entries fills no more orders on that bar than
// a cascade of entries alone.
//
// Prices are invented. The close followed by three entries was measured on
// TradingView with owned scripts (2026-12-06); #1393 also describes the flat-bar exit below.
//
// 1. Pyramiding 6. The script closes its long lot and re-enters one unit per
//    calculation. TradingView fills the close plus three re-entries on that
//    bar; the fourth re-entry fills at the next bar's open. Four chained fills
//    on the bar, the fifth waits.
// 2. Pyramiding 0. A stop exit fills, the script re-enters, the re-entry's
//    own exit fills, the script re-enters once more, on a flat bar
//    (open = high = low = close). The issue describes four fills (exit, entry,
//    exit, entry) with the last entry held into the next bar
//    (not measured on TradingView; see row 2). The engine repeated exit
//    and re-entry on that bar many times.
//
// Both rows pin the same rule: a fill-triggered chain books at most four
// fills on one historical bar, whatever order kinds the chain mixes.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {

using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1'735'689'600'000LL;
constexpr std::int64_t kInterval = 15 * 60'000LL;

struct Ohlc { double open, high, low, close; };

std::vector<Bar> bars_of(const std::vector<Ohlc>& rows) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        bars.push_back({rows[i].open, rows[i].high, rows[i].low, rows[i].close, 1000.0,
                        kStart + static_cast<std::int64_t>(i) * kInterval});
    }
    return bars;
}

class Probe final : public source::PineStrategyHost {
public:
    using Script = std::function<void(Probe&, int, const Bar&)>;

    Probe(int pyramiding, Script script) : script_(std::move(script)) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig cfg{};
        cfg.calc_on_order_fills = true;
        cfg.pyramiding = pyramiding;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.margin_long = cfg.margin_short = 100.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar& bar) override { script_(*this, pine_bar_index(), bar); }

    void entry(const char* id, double qty) { strategy_entry(id, true, kNaN, kNaN, qty); }
    void close_id(const char* id) { strategy_close(id); }
    void exit_stop(const char* id, const char* from, double limit, double stop) {
        strategy_exit(id, from, limit, stop);
    }
    double position() const { return signed_position_size(); }
    int closed_trades() {
        int closed = 0;
        for (int i = 0; i < trade_count(); ++i) {
            if (!get_trade(i).open_at_end) ++closed;
        }
        return closed;
    }

private:
    Script script_;
};

void print_trades(const char* name, Probe& probe) {
    std::printf("%s: trades=%d final position=%.17g error=\"%s\"\n", name,
                probe.trade_count(), probe.position(), probe.last_error().c_str());
    for (int i = 0; i < probe.trade_count(); ++i) {
        const Trade& trade = probe.get_trade(i);
        std::printf("  entry=%s bar %d @ %.17g exit=%s bar %d @ %.17g qty=%.17g open=%d\n",
                    trade.entry_id.c_str(), trade.entry_bar_index, trade.entry_price,
                    trade.exit_id.c_str(), trade.exit_bar_index, trade.exit_price, trade.qty,
                    trade.open_at_end ? 1 : 0);
    }
    std::fflush(stdout);
}

// Row 1: close plus re-entries under pyramiding 6.
//
// Bar 0 places one six-unit long. It opens at bar 1's open. Bar 2 closes
// above 104, so its close calculation sends strategy.close("A"); the close
// fills at bar 3's open (fill 1 of bar 3). Every later calculation while
// flat or long below six units re-enters one unit. TradingView's shape: on
// bar 3 the close and three re-entries fill (four fills), and the fourth
// re-entry waits for the next bar. The run ends with bar 3, so the position
// it ends with is the number of re-entries bar 3 filled: 3, not 4.
bool close_then_reentries_cap_at_four_fills() {
    Probe probe(6, [](Probe& p, int bar, const Bar& b) {
        const double position = p.position();
        if (bar == 0) {
            p.entry("A", 6.0);
        } else if (position >= 6.0 && b.close > 104.0 && p.closed_trades() == 0) {
            p.close_id("A");
        } else if (p.closed_trades() > 0 && position >= 0.0 && position < 6.0) {
            p.entry("R", 1.0);
        }
    });
    const auto bars = bars_of({
        {100.0, 100.0, 100.0, 100.0},
        {100.0, 101.0, 99.0, 100.0},
        {100.0, 106.0, 99.0, 105.0},
        {105.0, 110.0, 95.0, 100.0},
    });
    probe.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    print_trades("close_then_reentries_cap_at_four_fills", probe);

    bool ok = probe.last_error().empty();
    int a_closed_on_bar3 = 0;
    for (int i = 0; i < probe.trade_count(); ++i) {
        const Trade& trade = probe.get_trade(i);
        if (trade.entry_id == "A" && !trade.open_at_end && trade.exit_bar_index == 3) {
            ++a_closed_on_bar3;
        }
    }
    // The close of the six-unit lot is one fill at bar 3's open.
    if (a_closed_on_bar3 == 0) {
        std::printf("FAIL row 1: the long lot did not close on bar 3\n");
        ok = false;
    }
    // Close + three re-entries = four fills on bar 3. A fourth re-entry on
    // bar 3 is the fifth fill of the chain: the engine's shape in #1393.
    if (probe.position() != 3.0) {
        std::printf("FAIL row 1: position after bar 3 actual=%.17g expected=3\n",
                    probe.position());
        ok = false;
    }
    return ok;
}

// Row 2: stop exit and re-entry on a flat bar under pyramiding 0.
// Not measured on TradingView: no dated reading of this shape exists; the
// shape is the one #1393 describes, with prices made up.
//
// Bar 0 enters long; it opens at bar 1's open (100). While long, every
// calculation sends strategy.exit("X", "L") with a limit 5 above the close and
// a stop 5 below it, or AT the close on a flat bar. Bar 2 is a flat bar at 90
// that gaps through the resting stop (95): the stop fills at 90 (fill 1), the
// re-entry fills at 90 (fill 2), its exit's stop sits at the flat bar's own
// price and fills (fill 3), the next re-entry fills (fill 4). TradingView
// holds that entry into the next bar: two closed trades on bar 2 and one open
// long at the end of the run.
bool flat_bar_exit_reentry_caps_at_four_fills() {
    Probe probe(0, [](Probe& p, int, const Bar& b) {
        const double position = p.position();
        if (position == 0.0) {
            p.entry("L", 1.0);
        } else if (position > 0.0) {
            const bool flat_bar = b.high == b.low;
            p.exit_stop("X", "L", b.close + 5.0, flat_bar ? b.close : b.close - 5.0);
        }
    });
    const auto bars = bars_of({
        {100.0, 100.0, 100.0, 100.0},
        {100.0, 101.0, 99.0, 100.0},
        {90.0, 90.0, 90.0, 90.0},
    });
    probe.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    print_trades("flat_bar_exit_reentry_caps_at_four_fills", probe);

    bool ok = probe.last_error().empty();
    int exits_on_bar2 = 0;
    int closed_entries_from_bar2 = 0;
    for (int i = 0; i < probe.trade_count(); ++i) {
        const Trade& trade = probe.get_trade(i);
        if (trade.open_at_end) continue;
        if (trade.exit_bar_index == 2) ++exits_on_bar2;
        if (trade.entry_bar_index == 2) ++closed_entries_from_bar2;
    }
    // Fills on bar 2: exit, entry, exit, entry. The engine looped exit and
    // re-entry on the flat bar (#1393): more closed trades on bar 2.
    if (exits_on_bar2 != 2) {
        std::printf("FAIL row 2: exits on bar 2 actual=%d expected=2\n", exits_on_bar2);
        ok = false;
    }
    // Of bar 2's two entries, the first is closed by fill 3 on bar 2.
    if (closed_entries_from_bar2 != 1) {
        std::printf("FAIL row 2: closed trades entered on bar 2 actual=%d expected=1\n",
                    closed_entries_from_bar2);
        ok = false;
    }
    // The fourth fill's entry is held into the next bar.
    if (probe.position() != 1.0) {
        std::printf("FAIL row 2: final position actual=%.17g expected=1\n", probe.position());
        ok = false;
    }
    return ok;
}

}  // namespace

int main() {
    int failed = 0;
    if (!close_then_reentries_cap_at_four_fills()) ++failed;
    if (!flat_bar_exit_reentry_caps_at_four_fills()) ++failed;
    std::printf("test_issue_1393_coof_mixed_cascade: %d row(s) failed\n", failed);
    return failed == 0 ? 0 : 1;
}
