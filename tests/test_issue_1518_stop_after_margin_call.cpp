// #1518: a margin call and a refused opposite entry at one open must not put the
// short's once-sent stop to sleep.
//
// A short at 100 percent of equity is sent with its exit on the first bar and
// fills 3 units at 100 on the second. The exit has a stop at 110 and a
// trail_points activation at 95 that no price reaches. The third bar opens at
// 102, short of the stop. The fourth bar opens at 112, past it, where what a
// margin call left of the short is margined again with room to spare, so no
// further call comes to the stop's help.
//
// Rows:
//   margin_call_then_gap: the third bar's open margin-calls one unit;
//   margin_call_and_refused_turn: the same, and the long signalled on the second
//     bar is refused at that open.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

namespace {
using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kStop = 110;
constexpr double kTrailPoints = 500;
constexpr double kCapital = 301;
constexpr double kUnits = 3;
constexpr double kGapOpen = 112;
constexpr std::int64_t kBarMs = 900'000;

struct ExitRow {
    const char* name;
    bool long_signal;     // strategy.entry long on the fill bar
    double margin_short;  // 0: the short is never margin-called
    bool stop_fills;
};

const ExitRow kRows[] = {
    // The issue's reported TradingView trade list (2026-12-08): after a margin call the stop
    // fills the rest at the gap open. Invented bars; derived from the measured rule; not
    // measured: the numbers.
    {"margin_call_then_gap", false, 100, true},
    // The issue's reported TradingView trade list (2026-12-08), with the opposite signal it had on
    // the entry bar. Invented bars; derived from the measured rule; not measured: the numbers.
    {"margin_call_and_refused_turn", true, 100, true},
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const ExitRow& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.pyramiding = 1;
        config.margin_long = 100.0;
        config.margin_short = row.margin_short;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            strategy_entry("S", false);
            strategy_exit("X", "S", kNaN, kStop, kTrailPoints);
        }
        if (index == 1 && row_.long_signal) strategy_entry("L", true);
        if (index == 3) position_on_gap_bar = signed_position_size();
    }

    double position_on_gap_bar = kNaN;

private:
    const ExitRow& row_;
};

int check_row(const ExitRow& row) {
    const Bar bars[] = {
        {100, 100, 100, 100, 1.0, kBarMs},
        {100, 100, 99, 99, 1.0, 2 * kBarMs},
        {102, 102, 99, 99, 1.0, 3 * kBarMs},
        {kGapOpen, kGapOpen, 111, 111, 1.0, 4 * kBarMs},
        {111, 111, 111, 111, 1.0, 5 * kBarMs},
    };
    Host host(row);
    host.run(bars, 5, "15", "15");
    if (!host.last_error().empty() || std::isnan(host.position_on_gap_bar)) {
        std::fprintf(stderr, "ROW %s NOT COMPARED: error '%s'\n", row.name,
                     host.last_error().c_str());
        return 1;
    }

    const int trades = host.trade_count();
    double closed = 0;
    bool ok = row.stop_fills ? trades >= 2 : trades == 0;
    for (int i = 0; i < trades; ++i) {
        const Trade trade = host.get_trade(i);
        closed += trade.qty;
        const bool margin_call = trade.exit_comment == "Margin call" && trade.exit_bar_index == 2;
        const bool stop = trade.exit_id == "X" && trade.exit_from_bracket
            && trade.exit_bar_index == 3 && std::fabs(trade.exit_price - kGapOpen) <= 1e-9;
        ok = ok && !trade.is_long && (i == trades - 1 ? stop : margin_call);
    }
    // Filled: the margin calls and the stop add up to the entry. Held: all of it is still short.
    ok = ok && std::fabs(closed - (row.stop_fills ? kUnits : 0.0)) <= 1e-9
        && std::fabs(host.position_on_gap_bar - (row.stop_fills ? 0.0 : -kUnits)) <= 1e-9;
    if (ok) {
        std::printf("ROW %s PASS\n", row.name);
        return 0;
    }
    std::fprintf(stderr, "ROW %s FAIL: expected %s; trades=%d position on the gap bar=%g\n",
                 row.name,
                 row.stop_fills ? "margin calls on bar 2, then X filling the rest on bar 3 at 112"
                                : "no closed trade and the whole short still held",
                 trades, host.position_on_gap_bar);
    for (int i = 0; i < trades; ++i) {
        const Trade trade = host.get_trade(i);
        std::fprintf(stderr, "  trade %d: qty %g bar %d price %.4f id '%s' comment '%s'\n", i,
                     trade.qty, trade.exit_bar_index, trade.exit_price, trade.exit_id.c_str(),
                     trade.exit_comment.c_str());
    }
    return 1;
}

}  // namespace

int main() {
    int failed = 0;
    for (const ExitRow& row : kRows) failed += check_row(row);
    return failed == 0 ? 0 : 1;
}
