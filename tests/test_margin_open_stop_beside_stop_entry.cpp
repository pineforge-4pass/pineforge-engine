/*
 * test_margin_open_stop_beside_stop_entry.cpp -- a held short's own stop at a
 * gapped opening print while a long STOP entry, placed while short, waits.
 *
 * The shape of an owned measure script: a short sized at 99 percent of the
 * equity, margin 100 percent on each side. While short, the short's stop
 * (strategy.exit "SX", 0.3 percent above its price) and a long stop entry
 * ("Long") are issued again on every bar; flat, the long entry is cancelled;
 * long, it is closed. Point value 4, tick 0.01, whole lots, capital 100000,
 * no commission, no slippage:
 *   - the short is sized at the first close, 100: floor(0.99 * 100000 / 400)
 *     = 247, and fills at the next open, 100;
 *   - bars 1 and 2 stay at 100: the stop, 100.3, and the long entry rest;
 *   - bar 3 opens above the stop.
 *
 * TradingView, owned scripts: while the waiting opposite entry is a stop entry
 * (reached by the print or not), the short's stop fills first, whole, at the
 * opening print, and no margin call comes on the short. A long stop entry the
 * same print reaches then opens from flat with its placed size (the short's
 * 247 it carried at placement plus its own default size) when its own units
 * cost no more there than the equity they were sized from, and the margin
 * check at its fill takes the whole long there, on that bar. When they cost
 * more, the entry is not filled at that print.
 *
 * F1: the long stop entry waits far above, at 150. Bar 3 opens at 100.8: the
 *     short has lost 247 * 0.8 * 4 = 790.4, the equity is 99209.6 and the
 *     short needs 247 * 100.8 * 4 = 99590.4 there, so it is under margin. The
 *     stop closes the 247 at 100.8 through "SX"; no call.
 * A1: the long stop entry waits at the stop's level, 100.3; the same 100.8
 *     open. The stop closes the 247 first; the long opens from flat with about
 *     twice the equity's worth (247 plus its own size) and four times its
 *     shortfall's units is above its size, so the call takes it whole at 100.8.
 * A2: A1 at a smaller gap, 100.4: the short is not under margin there (equity
 *     99604.8, margin 247 * 100.4 * 4 = 99191.2), so only the long's check at
 *     its fill is on the path. The call takes the whole long at 100.4.
 * A3: A1 at a larger gap, 102 (high 103): the long entry's own size at its
 *     stop price, floor(99000 / 401.2) = 246, needs 246 * 102 * 4 = 100368
 *     there, over the placement equity of 100000. A stop entry placed against
 *     a position whose own units cost more at the gapped opening print than
 *     the equity they were sized from is not filled there. The stop closes
 *     the short whole at 102 with no call, the long does not open, and the
 *     flat bar's script cancels it: one trade.
 * G1: guard, a long MARKET entry placed once, on the short's first bar, with
 *     no stop entry. Bar 2 opens at 101.5: the turn's 247 units need
 *     247 * 101.5 * 4 = 100282, over the placement equity of 100000, so the
 *     turn is declined. The same print reaches the short's stop and leaves the
 *     short under margin (equity 98518 against 100282): the stop is held and
 *     the margin call of the short comes first, 4 * floor(247 - 98518 / 406)
 *     = 16 at 101.5. The rest's close belongs to the declined-reversal rows
 *     (test_bracket_lifecycle_declined_reversal_l4c) and is not compared here.
 *     No TradingView side: this market-entry guard was not measured by the
 *     stop-entry script.
 */

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

using namespace pineforge;

namespace {

int failures = 0;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kEpoch = 946684800000LL;
constexpr std::int64_t kPeriod = 900000LL;
constexpr int kBars = 5;

constexpr double kPointValue = 4.0;
constexpr double kCapital = 100000.0;
constexpr double kPrice = 100.0;     // The short's fill and every close before the gap.
constexpr double kStop = 100.3;      // The short's stop and, in A1 to A3, the long entry's stop.
constexpr double kFarEntry = 150.0;  // F1's long entry stop, never reached.
constexpr double kShort = 247.0;     // floor(0.99 * 100000 / (100 * 4)).

// What waits beside the short's stop.
enum class Shape {
    FarEntry,    // F1: a long stop entry far above.
    LevelEntry,  // A1 to A3: a long stop entry at the stop's level.
    MarketTurn,  // G1: a long market entry placed once, on the short's first bar.
};

class StopBesideEntry final : public source::PineStrategyHost {
public:
    explicit StopBesideEntry(Shape shape) : shape_(shape) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 99.0;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(kPointValue);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        const double held = signed_position_size();
        if (index >= 0 && index < kBars) positions[index] = held;
        if (held == 0.0) {
            if (index > 0 && shape_ != Shape::MarketTurn) strategy_cancel("Long");
            if (index == 0) strategy_entry("Short", false);
        } else if (held < 0.0) {
            strategy_exit("SX", "Short", kNaN, kStop);
            if (shape_ == Shape::FarEntry) strategy_entry("Long", true, kNaN, kFarEntry);
            if (shape_ == Shape::LevelEntry) strategy_entry("Long", true, kNaN, kStop);
            if (shape_ == Shape::MarketTurn && !tried_) {
                strategy_entry("Long", true);
                tried_ = true;
            }
        } else {
            strategy_close("Long");
        }
    }

    double positions[kBars] = {kNaN, kNaN, kNaN, kNaN, kNaN};

private:
    Shape shape_;
    bool tried_ = false;
};

std::int64_t bar_time(int index) { return kEpoch + index * kPeriod; }

void expect(const char* row, const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", row, field, actual, expected);
    ++failures;
}

// Bars before gap_bar flat at kPrice; bar gap_bar opens at gap_open with the given high and
// closes at gap_open; later bars flat at gap_open. False, with the reason printed, when the
// row cannot be compared: an error, or no short of kShort held on the bar before the gap.
bool run_book(const char* row, StopBesideEntry& book, int gap_bar, double gap_open,
              double gap_high) {
    Bar bars[kBars];
    for (int i = 0; i < kBars; ++i) {
        const double price = i < gap_bar ? kPrice : gap_open;
        const double high = i == gap_bar ? gap_high : price;
        bars[i] = Bar{price, high, price, price, 1.0, bar_time(i)};
    }
    book.run(bars, kBars, "15", "15");
    if (!book.last_error().empty() || book.positions[gap_bar - 1] != -kShort) {
        std::fprintf(stderr,
                     "%s: NOT COMPARED: error '%s' expected '', "
                     "position before the gap %.17g expected %.17g\n",
                     row, book.last_error().c_str(), book.positions[gap_bar - 1], -kShort);
        ++failures;
        return false;
    }
    return true;
}

// False, with the reason printed, when the trade count is outside least..most.
bool has_trades(const char* row, StopBesideEntry& book, int least, int most) {
    if (book.trade_count() >= least && book.trade_count() <= most) return true;
    std::fprintf(stderr, "%s: FAIL trades %d expected %d to %d; trade details NOT COMPARED\n",
                 row, book.trade_count(), least, most);
    ++failures;
    return false;
}

// The short's stop closes the whole short at the gap's opening print, with no call before it.
void expect_stop_first(const char* row, const Trade& stopped, double gap_open) {
    expect(row, "short side", stopped.is_long, false);
    expect(row, "short closed whole", stopped.qty, kShort);
    expect(row, "short fill price", stopped.entry_price, kPrice);
    expect(row, "short exit time", static_cast<double>(stopped.exit_time),
           static_cast<double>(bar_time(3)));
    expect(row, "short exit price", stopped.exit_price, gap_open);
    expect(row, "short closed by its stop", stopped.exit_id == "SX", true);
    expect(row, "short not called", stopped.exit_comment != "Margin call", true);
}

// F1: only the short's stop fills; the far entry is cancelled when flat.
void far_entry_row(const char* row) {
    const int before = failures;
    StopBesideEntry book(Shape::FarEntry);
    const double gap_open = 100.8;
    if (!run_book(row, book, 3, gap_open, gap_open) || !has_trades(row, book, 1, 1)) return;
    expect_stop_first(row, book.get_trade(0), gap_open);
    expect(row, "position after the gap bar", book.positions[3], 0.0);
    expect(row, "position on the last bar", book.positions[4], 0.0);
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

// A1 and A2: the short's stop, then the long from flat, called whole at its fill.
void level_entry_row(const char* row, double gap_open, double gap_high) {
    const int before = failures;
    StopBesideEntry book(Shape::LevelEntry);
    if (!run_book(row, book, 3, gap_open, gap_high) || !has_trades(row, book, 2, 2)) return;
    expect_stop_first(row, book.get_trade(0), gap_open);
    const Trade call = book.get_trade(1);
    expect(row, "long side", call.is_long, true);
    expect(row, "long entry id", call.entry_id == "Long", true);
    expect(row, "long carries the short's size", call.qty > kShort, true);
    expect(row, "long entry time", static_cast<double>(call.entry_time),
           static_cast<double>(bar_time(3)));
    expect(row, "long entry price", call.entry_price, gap_open);
    expect(row, "long called", call.exit_comment == "Margin call", true);
    expect(row, "call time", static_cast<double>(call.exit_time), static_cast<double>(bar_time(3)));
    expect(row, "call price", call.exit_price, gap_open);
    expect(row, "position after the gap bar, the whole long called", book.positions[3], 0.0);
    expect(row, "position on the last bar", book.positions[4], 0.0);
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

// A3: the long costs more at the gapped open than its sizing equity: only the short's stop fills.
void refused_entry_row(const char* row, double gap_open, double gap_high) {
    const int before = failures;
    StopBesideEntry book(Shape::LevelEntry);
    if (!run_book(row, book, 3, gap_open, gap_high) || !has_trades(row, book, 1, 1)) return;
    expect_stop_first(row, book.get_trade(0), gap_open);
    expect(row, "position after the gap bar, the long not filled", book.positions[3], 0.0);
    expect(row, "position on the last bar", book.positions[4], 0.0);
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

// G1: a declined market turn keeps the stop held; the call of the short comes first.
// No TradingView side: control for the market turn, separate from the stop entries.
void market_turn_row(const char* row) {
    const int before = failures;
    StopBesideEntry book(Shape::MarketTurn);
    const double gap_open = 101.5;
    if (!run_book(row, book, 2, gap_open, gap_open) || !has_trades(row, book, 1, 5)) return;
    const Trade call = book.get_trade(0);
    expect(row, "call side", call.is_long, false);
    expect(row, "call entry id", call.entry_id == "Short", true);
    expect(row, "call first", call.exit_comment == "Margin call", true);
    expect(row, "call size", call.qty, 16.0);
    expect(row, "call time", static_cast<double>(call.exit_time), static_cast<double>(bar_time(2)));
    expect(row, "call price", call.exit_price, gap_open);
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

}  // namespace

int main() {
    far_entry_row("F1 a far stop entry: the short's stop fills first, whole, no call");
    level_entry_row("A1 a stop entry at the stop's level: stop first, then the long called whole",
                    100.8, 100.8);
    level_entry_row("A2 the short not under margin: the long from flat is called at its fill",
                    100.4, 100.4);
    refused_entry_row("A3 a gap over the long entry's own size: the stop fills, the long does not",
                      102.0, 103.0);
    market_turn_row("G1 guard: a declined market turn keeps the stop held, the call first");
    return failures == 0 ? 0 : 1;
}
