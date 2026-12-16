// #1357, reported row "case 5, the later-bar call": a default-sized short
// from flat at full margin is called one contract three bars after its entry
// bar.
//
// TradingView's list for this shape: the short opens on its whole equity and
// stays funded until the price first reaches the level where it is short of
// margin, three bars after its entry bar. One contract is closed there by a
// margin call, at that print (here the bar's high), and the rest is held.
//
// The reported run sized this short one contract smaller, because its equity
// had fallen below TradingView's at an earlier row of the same run. That
// smaller short is never short of margin at this level, so the run made no
// call. The miss is that sizing difference, not the call's placement.
//
// Base reading (src/source/pine_adapter.cpp): with equal equity the held
// short is checked along each bar's path (schedule_margin_call_path) and the
// first point short of margin takes one contract. Expected to pass on the
// base: a pin.
//
// Synthetic numbers, not the reported run's. Cash in money units: capital
// 241000 opens 12 contracts at 500 (20000 each). The short is short of
// margin from 502 on (960 x price - 481000 > 0): 501 leaves it 40 over,
// 502 leaves it 920 short, less than one contract, so one contract is called.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

using namespace pineforge;

namespace {

constexpr std::int64_t at(int bar) { return 946684800000LL + bar * 900000LL; }
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kPoint = 40.0;
constexpr double kCapital = 241000.0;
constexpr double kEntry = 500.0, kCallPrice = 502.0;
constexpr double kUnits = 12.0;
constexpr int kEntryBar = 1, kCallBar = 4;  // three bars after the entry bar
int failures = 0;

void expect(const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "FAIL %s: %.17g expected %.17g\n", field, actual, expected);
    ++failures;
}

class LaterCallBook final : public source::PineStrategyHost {
public:
    LaterCallBook() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(kPoint);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("Short", false);
        if (bar == kEntryBar) entry_position = signed_position_size();
    }

    double position() const { return signed_position_size(); }

    double entry_position = kNaN;
};

}  // namespace

int main() {
    LaterCallBook book;
    const Bar bars[] = {
        {kEntry, kEntry, kEntry, kEntry, 1.0, at(0)},
        // The entry bar and the next two reach 501 at most: funded.
        {kEntry, kEntry + 1.0, kEntry - 1.0, kEntry, 1.0, at(kEntryBar)},
        {kEntry, kEntry + 1.0, kEntry - 2.0, kEntry - 1.0, 1.0, at(2)},
        {kEntry - 1.0, kEntry + 1.0, kEntry - 2.0, kEntry, 1.0, at(3)},
        // Opens at its low; its high is the first print short of margin.
        {kEntry, kCallPrice, kEntry, kEntry + 1.0, 1.0, at(kCallBar)},
        {kEntry + 1.0, kEntry + 1.0, kEntry + 1.0, kEntry + 1.0, 1.0, at(5)},
    };
    book.run(bars, 6, "15", "15");
    if (!book.last_error().empty() || book.entry_position != -kUnits) {
        std::fprintf(stderr,
                     "NOT COMPARED: error '%s' expected '', "
                     "position after the entry bar %.17g expected %.17g\n",
                     book.last_error().c_str(), book.entry_position, -kUnits);
        return 1;
    }

    int short_calls = 0;
    double called_units = 0.0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.entry_id != "Short" || trade.exit_comment != "Margin call") continue;
        ++short_calls;
        called_units += trade.qty;
        expect("called position is the short", trade.is_long, false);
        expect("called short entry bar", trade.entry_time == at(kEntryBar), true);
        expect("called short entry price", trade.entry_price, kEntry);
        expect("call three bars after the entry bar", trade.exit_time == at(kCallBar), true);
        expect("call price (the first print short of margin)", trade.exit_price, kCallPrice);
    }
    expect("margin-call slices of the short", short_calls, 1);
    expect("contracts called from the short", called_units, 1.0);
    expect("closed trades", book.trade_count(), 1);
    expect("short held after the call", book.position(), -(kUnits - 1.0));

    std::fprintf(stderr, "case 5 later-bar call: %s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
