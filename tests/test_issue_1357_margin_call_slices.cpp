/*
 * test_issue_1357_margin_call_slices.cpp -- a market entry turns a short
 * into a full-margin long at the opening print of a session leg's first bar,
 * at a point value other than 1. Its fill money is short of the long's margin
 * by less than one contract's margin, so one contract of the long is closed by
 * a margin call at that fill, on that bar.
 *
 * C1: a protective exit of the short still rests at the fill.
 * C2: the same series with the margin met at the fill takes no call.
 * C3: the lone plain reversal keeps its call.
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
// The next session leg opens four hours after the close of the signal bar, the last bar of its leg.
constexpr std::int64_t kLegOpen = kEpoch + 3 * kPeriod + 16 * kPeriod;

constexpr double kPointValue = 4.0;
constexpr double kSignal = 100.0;  // The short's fill and the signal bar's close.
constexpr double kOpen = 101.0;    // The leg's first print: one tick against the long.
constexpr double kShort = 2.0;
// Percent of equity 100 at the signal: floor(capital / (kSignal * kPointValue)) for both capitals below.
constexpr double kLong = 50.0;
// The long costs 20200 at the fill. Turning the short there gives back 8 of the signal's equity:
// at 20204 the reversal is admitted on that equity and the fill leaves 20196, 4 short, under one
// contract's margin of 404; at 20212 the fill leaves 20204 and the margin is met.
constexpr double kShortCapital = 20204.0;
constexpr double kMetCapital = 20212.0;

class TurnAtLegOpen final : public source::PineStrategyHost {
public:
    TurnAtLegOpen(double capital, bool protective_exit) : protective_exit_(protective_exit) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = config.margin_short = 100.0;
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
        if (index == 0) strategy_entry("Short", false, kNaN, kNaN, kShort);
        if (index == 1 && protective_exit_) strategy_exit("Cover", "Short", kNaN, 2 * kSignal);
        if (index == 2) strategy_entry("Long", true);
        if (index >= 0 && index < 5) positions[index] = signed_position_size();
    }

    double positions[5] = {kNaN, kNaN, kNaN, kNaN, kNaN};

private:
    bool protective_exit_;
};

void expect(const char* row, const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", row, field, actual, expected);
    ++failures;
}

void expect_turned_short(const char* row, const Trade& turned) {
    expect(row, "short side", turned.is_long, false);
    expect(row, "short size", turned.qty, kShort);
    expect(row, "short fill price", turned.entry_price, kSignal);
    expect(row, "short exit time", static_cast<double>(turned.exit_time), static_cast<double>(kLegOpen));
    expect(row, "short exit price", turned.exit_price, kOpen);
    expect(row, "short closed by the long", turned.exit_comment != "Margin call", true);
}

void expect_call(const char* row, const Trade& call, double called) {
    expect(row, "call side", call.is_long, true);
    expect(row, "call entry id", call.entry_id == "Long", true);
    expect(row, "call reason", call.exit_comment == "Margin call", true);
    expect(row, "call size", call.qty, called);
    expect(row, "call entry time", static_cast<double>(call.entry_time), static_cast<double>(kLegOpen));
    expect(row, "call time", static_cast<double>(call.exit_time), static_cast<double>(kLegOpen));
    expect(row, "call entry price", call.entry_price, kOpen);
    expect(row, "call price", call.exit_price, kOpen);
}

// called is the margin call's size at the fill, 0 for none.
void turn_row(const char* row, double capital, bool protective_exit, double called) {
    const int before = failures;
    TurnAtLegOpen book(capital, protective_exit);
    const Bar bars[] = {
        {kSignal, kSignal, kSignal, kSignal, 1.0, kEpoch},
        {kSignal, kSignal, kSignal, kSignal, 1.0, kEpoch + kPeriod},
        {kSignal, kSignal, kSignal, kSignal, 1.0, kEpoch + 2 * kPeriod},
        {kOpen, kOpen + 1.0, kOpen - 2.0, kOpen, 1.0, kLegOpen},
        {kOpen, kOpen, kOpen, kOpen, 1.0, kLegOpen + kPeriod},
    };
    book.run(bars, 5, "15", "15");
    if (!book.last_error().empty() || book.positions[2] != -kShort) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', signal-bar position %.17g expected %.17g\n",
                     row, book.last_error().c_str(), book.positions[2], -kShort);
        ++failures;
        return;
    }
    const int trades = called > 0.0 ? 2 : 1;
    if (book.trade_count() != trades) {
        std::fprintf(stderr, "%s: FAIL trades %d expected %d; trade details NOT COMPARED\n",
                     row, book.trade_count(), trades);
        ++failures;
        return;
    }
    expect_turned_short(row, book.get_trade(0));
    if (called > 0.0) expect_call(row, book.get_trade(1), called);
    expect(row, "position after the fill bar", book.positions[3], kLong - called);
    expect(row, "position on the last bar", book.positions[4], kLong - called);
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

}  // namespace

int main() {
    turn_row("C1 turn beside a resting exit calls one contract at the fill", kShortCapital, true, 1.0);
    turn_row("C2 turn beside a resting exit with the margin met takes no call", kMetCapital, true, 0.0);
    turn_row("C3 lone plain turn keeps its one-contract call", kShortCapital, false, 1.0);
    return failures == 0 ? 0 : 1;
}
