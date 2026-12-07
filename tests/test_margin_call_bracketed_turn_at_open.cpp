/*
 * test_margin_call_bracketed_turn_at_open.cpp -- a market entry with its own
 * stop and limit exit turns a held short into a long at the next bar's
 * opening print, one tick against the long, while the short's own exit still
 * rests. The opening print leaves the short itself under margin. The turn
 * fills first and closes the short whole; the margin check then runs on the
 * long at its fill, and a margin call closes the long's excess there, on that
 * bar.
 *
 * B1: the turn and the short each carry a resting bracket.
 * B2: the same series with no bracket (the plain turn), the same outcome.
 * M1: the mirror, a held long turned short at an open that leaves the long
 *     under margin. Control: behaviour unproven, documents current.
 *
 * B1 and B2: point value 4, tick 1, margin 100 % on each side, 100 % of
 * equity, no commission, capital 20204:
 *   - the short is sized at the first close, 100: floor(20204 / 400) = 50,
 *     margin 50 * 100 * 4 = 20000, and fills at the next open, 100;
 *   - the signal bar closes at 100: the short's open profit is 0, the equity
 *     20204, the long's size floor(20204 / 400) = 50; its margin at the
 *     turn's open, 50 * 101 * 4 = 20200, is under that equity, so the turn
 *     is admitted;
 *   - at the open, 101, the short has lost 50 * 1 * 4 = 200: the equity is
 *     20004. The short needs 50 * 101 * 4 = 20200 there, and so does the
 *     long after the turn: 196 short, under one contract's margin of
 *     101 * 4 = 404, so a call takes 1 contract.
 * TradingView fills the turn first: the short closes whole, 50 at 101. It
 * then calls 1 contract of the LONG at 101, and the long goes on with 49.
 * Calling the short before the turn instead slices the short and leaves an
 * uncalled long of 50.
 *
 * M1: the same account at margin 50 % on each side, an explicit long of 90
 * and an explicit short of 50, each with its bracket:
 *   - the long fills at 100: margin 90 * 100 * 4 * 0.5 = 18000, under 20204;
 *   - the turn's bar opens at 87: the long has lost 90 * 13 * 4 = 4680, the
 *     equity is 15524 and the long needs 90 * 87 * 4 * 0.5 = 15660: 136
 *     short, under one contract's margin of 87 * 4 * 0.5 = 174, so a call
 *     takes 1 contract;
 *   - the short of 50 needs 50 * 87 * 4 * 0.5 = 8700 at its fill, under the
 *     15524 left, so no call follows it.
 * Behaviour unproven, documents current: no TradingView tape decides this
 * side. The engine calls 1 contract of the held LONG at 87 before the turn
 * fills; the turn then closes the other 89 and opens the short of 50.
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
constexpr std::int64_t kTurnBar = kEpoch + 3 * kPeriod;

constexpr double kPointValue = 4.0;
constexpr double kCapital = 20204.0;
constexpr double kSignal = 100.0;  // The first fill and every close before the turn.
constexpr double kOpen = 101.0;    // The turn's opening print: one tick against the long.
constexpr double kHeld = 50.0;     // floor(20204 / (100 * 4)), the short's and the long's size.

// The mirror.
constexpr double kLeveraged = 50.0;    // Margin percent on each side.
constexpr double kLevered = 90.0;      // The held long.
constexpr double kGapOpen = 87.0;      // The turn's opening print, 13 below the long's fill.
constexpr double kTurnedShort = 50.0;  // The short the turn opens.

class BracketedTurn final : public source::PineStrategyHost {
public:
    BracketedTurn(bool brackets, bool mirror) : brackets_(brackets), mirror_(mirror) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = config.margin_short = mirror ? kLeveraged : 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(kPointValue);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0 && !mirror_) {
            strategy_entry("Short", false);
            // Limit 50 and stop 200: the opening print reaches neither.
            if (brackets_) strategy_exit("Short Exit", "Short", kSignal / 2, 2 * kSignal);
        }
        if (index == 2 && !mirror_) {
            strategy_entry("Long", true);
            // Limit 200 and stop 50: the turn's own bracket.
            if (brackets_) strategy_exit("Long Exit", "Long", 2 * kSignal, kSignal / 2);
        }
        if (index == 0 && mirror_) {
            strategy_entry("Long", true, kNaN, kNaN, kLevered);
            // Limit 200 and stop 25: the opening print reaches neither.
            strategy_exit("Long Exit", "Long", 2 * kSignal, kSignal / 4);
        }
        if (index == 2 && mirror_) {
            strategy_entry("Short", false, kNaN, kNaN, kTurnedShort);
            // Limit 25 and stop 200: the turn's own bracket.
            strategy_exit("Short Exit", "Short", kSignal / 4, 2 * kSignal);
        }
        if (index >= 0 && index < 5) positions[index] = signed_position_size();
    }

    double positions[5] = {kNaN, kNaN, kNaN, kNaN, kNaN};

private:
    bool brackets_;
    bool mirror_;
};

void expect(const char* row, const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", row, field, actual, expected);
    ++failures;
}

// Bars 0 to 2 flat at the signal price, bars 3 and 4 flat at the turn's opening print. False,
// with the reason printed, when the row cannot be compared trade by trade.
bool run_book(const char* row, BracketedTurn& book, double turn_open, double signal_position) {
    const Bar bars[] = {
        {kSignal, kSignal, kSignal, kSignal, 1.0, kEpoch},
        {kSignal, kSignal, kSignal, kSignal, 1.0, kEpoch + kPeriod},
        {kSignal, kSignal, kSignal, kSignal, 1.0, kEpoch + 2 * kPeriod},
        {turn_open, turn_open, turn_open, turn_open, 1.0, kTurnBar},
        {turn_open, turn_open, turn_open, turn_open, 1.0, kTurnBar + kPeriod},
    };
    book.run(bars, 5, "15", "15");
    if (!book.last_error().empty() || book.positions[2] != signal_position) {
        std::fprintf(stderr,
                     "%s: NOT COMPARED: error '%s' expected '', "
                     "signal-bar position %.17g expected %.17g\n",
                     row, book.last_error().c_str(), book.positions[2], signal_position);
        ++failures;
        return false;
    }
    if (book.trade_count() != 2) {
        std::fprintf(stderr, "%s: FAIL trades %d expected 2; trade details NOT COMPARED\n",
                     row, book.trade_count());
        ++failures;
        return false;
    }
    return true;
}

void turn_row(const char* row, bool brackets) {
    const int before = failures;
    BracketedTurn book(brackets, false);
    if (!run_book(row, book, kOpen, -kHeld)) return;
    const Trade turned = book.get_trade(0);
    expect(row, "short side", turned.is_long, false);
    expect(row, "short size, closed whole", turned.qty, kHeld);
    expect(row, "short fill price", turned.entry_price, kSignal);
    expect(row, "short exit time", static_cast<double>(turned.exit_time),
           static_cast<double>(kTurnBar));
    expect(row, "short exit price", turned.exit_price, kOpen);
    expect(row, "short closed by the turn", turned.exit_comment != "Margin call", true);
    const Trade call = book.get_trade(1);
    expect(row, "call side", call.is_long, true);
    expect(row, "call entry id", call.entry_id == "Long", true);
    expect(row, "call reason", call.exit_comment == "Margin call", true);
    expect(row, "call size", call.qty, 1.0);
    expect(row, "call entry time", static_cast<double>(call.entry_time),
           static_cast<double>(kTurnBar));
    expect(row, "call time", static_cast<double>(call.exit_time), static_cast<double>(kTurnBar));
    expect(row, "call entry price", call.entry_price, kOpen);
    expect(row, "call price", call.exit_price, kOpen);
    expect(row, "position after the turn bar", book.positions[3], kHeld - 1.0);
    expect(row, "position on the last bar", book.positions[4], kHeld - 1.0);
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

// Behaviour unproven, documents current: the held long is called before the turn fills.
void mirror_row(const char* row) {
    const int before = failures;
    BracketedTurn book(true, true);
    if (!run_book(row, book, kGapOpen, kLevered)) return;
    const Trade call = book.get_trade(0);
    expect(row, "call side", call.is_long, true);
    expect(row, "call entry id", call.entry_id == "Long", true);
    expect(row, "call reason", call.exit_comment == "Margin call", true);
    expect(row, "call size", call.qty, 1.0);
    expect(row, "call entry price", call.entry_price, kSignal);
    expect(row, "call time", static_cast<double>(call.exit_time), static_cast<double>(kTurnBar));
    expect(row, "call price", call.exit_price, kGapOpen);
    const Trade turned = book.get_trade(1);
    expect(row, "long side", turned.is_long, true);
    expect(row, "long rest closed by the turn", turned.qty, kLevered - 1.0);
    expect(row, "long fill price", turned.entry_price, kSignal);
    expect(row, "long exit time", static_cast<double>(turned.exit_time),
           static_cast<double>(kTurnBar));
    expect(row, "long exit price", turned.exit_price, kGapOpen);
    expect(row, "long closed by the turn", turned.exit_comment != "Margin call", true);
    expect(row, "position after the turn bar", book.positions[3], -kTurnedShort);
    expect(row, "position on the last bar", book.positions[4], -kTurnedShort);
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

}  // namespace

int main() {
    turn_row("B1 bracketed turn closes the short whole, then calls the long", true);
    turn_row("B2 plain turn closes the short whole, then calls the long", false);
    mirror_row("M1 control: the held long is called, then the turn closes the rest");
    return failures == 0 ? 0 : 1;
}
