// A margin call cuts part of a short; the script then closes the rest below
// the call's price and buys, either as the reversal's opposite entry or as a
// flat entry a bar later. The long is checked against the plain equity after
// the close: nothing stays held back for the units the call left open. A long
// that fits opens at the asked quantity with no margin call. All bars are
// invented.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t at(int bar) { return 946684800000LL + bar * 900000LL; }
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
// Cash 1000 buys ten short units at 100 at full margin. At 110 the short is
// 1100 - 900 = 200 short of its margin: 4 x trunc(200 / 110) = 4 units are
// called at 110 and six stay open. Closing the six at 90 leaves
// 1000 - 4 x 10 + 6 x 10 = 1020. The money a call would hold back for the six
// is 6 x (110 - 90) = 120, which leaves 900.
constexpr double kCapital = 1000.0, kEntry = 100.0, kCall = 110.0, kClose = 90.0;
constexpr double kShortUnits = 10.0, kHeldUnits = 6.0;
constexpr int kSignalBar = 3, kCloseBar = 4, kFinishBar = 6, kBars = 8;
int failures = 0;

void expect(const char* row, const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", row, field, actual, expected);
    ++failures;
}

struct Row {
    const char* name;
    // true: the long turns the short; false: a plain close, then a flat long a bar later.
    bool reversal;
    double asked;
    double called; // units the margin call takes on the long's fill bar
};

class CallThenLong final : public source::PineStrategyHost {
public:
    explicit CallThenLong(const Row& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("Short", false, kNaN, kNaN, kShortUnits);
            break;
        case kSignalBar:
            signal_position = signed_position_size();
            if (row_.reversal) {
                strategy_entry("Long", true, kNaN, kNaN, row_.asked);
            } else {
                strategy_close("Short", "close");
            }
            break;
        case kCloseBar:
            if (!row_.reversal) {
                flat_position = signed_position_size();
                strategy_entry("Long", true, kNaN, kNaN, row_.asked);
            }
            break;
        case kFinishBar:
            after_fill = signed_position_size();
            strategy_close("Long", "finish");
            break;
        }
    }

    double signal_position = kNaN, flat_position = kNaN, after_fill = kNaN;

private:
    const Row& row_;
};

void check(const Row& row) {
    CallThenLong book(row);
    const double prices[kBars] = {kEntry, kEntry, kCall, kClose, kClose, kClose, kClose, kClose};
    std::vector<Bar> bars;
    for (int i = 0; i < kBars; ++i) {
        bars.push_back({prices[i], prices[i], prices[i], prices[i], 1.0, at(i)});
    }
    book.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!book.last_error().empty() || book.signal_position != -kHeldUnits
        || (!row.reversal && book.flat_position != 0.0)) {
        std::fprintf(stderr,
                     "%s: NOT COMPARED: error '%s' expected '', signal position %.17g "
                     "expected %.17g, flat position %.17g expected 0 for a flat entry\n",
                     row.name, book.last_error().c_str(), book.signal_position, -kHeldUnits,
                     book.flat_position);
        ++failures;
        return;
    }
    const int before = failures;
    const int fill_bar = row.reversal ? kCloseBar : kCloseBar + 1;
    int short_closes = 0;
    double opened = 0.0, called = 0.0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.entry_id == "Short" && trade.exit_comment != "Margin call") {
            ++short_closes;
            expect(row.name, "short rest closed", trade.qty, kHeldUnits);
            expect(row.name, "short close at the next open",
                   trade.exit_time == at(kCloseBar), true);
            expect(row.name, "short close price", trade.exit_price, kClose);
            if (row.reversal) {
                expect(row.name, "short closed by the reversal", trade.exit_id == "Long", true);
            } else {
                expect(row.name, "short closed by the script", trade.exit_comment == "close", true);
            }
        }
        if (trade.entry_id != "Long") continue;
        expect(row.name, "long side", trade.is_long, true);
        expect(row.name, "long fill bar", trade.entry_time == at(fill_bar), true);
        expect(row.name, "long fill price", trade.entry_price, kClose);
        opened += trade.qty;
        if (trade.exit_comment == "Margin call") {
            called += trade.qty;
            expect(row.name, "call on the fill bar", trade.exit_time == at(fill_bar), true);
            expect(row.name, "call at the fill price", trade.exit_price, kClose);
        } else {
            expect(row.name, "script exit reason", trade.exit_comment == "finish", true);
            expect(row.name, "script exit next bar", trade.exit_time == at(kFinishBar + 1), true);
            expect(row.name, "script exit price", trade.exit_price, kClose);
        }
    }
    expect(row.name, "short rest closes", short_closes, 1);
    expect(row.name, "long units opened", opened, row.asked);
    expect(row.name, "long units called", called, row.called);
    expect(row.name, "long after its fill bar", book.after_fill, row.asked - row.called);
    std::fprintf(stderr, "%s: %s\n", row.name, failures == before ? "PASS" : "FAIL");
}

}  // namespace

int main() {
    const Row rows[] = {
        // TradingView, measured 2026-12-09 (run 0): the reversal's long after a partial margin
        // call, the rest of the short closed below the call's price, slack after the turn 112.74
        // against a held-back 118.14; the long opened at the asked quantity with no margin call.
        // Here: 11 units cost 990 against 1020, above the 900 left after a hold-back.
        {"reversal long inside the held-back money", true, 11.0, 0.0},
        // TradingView, measured 2026-12-09 (run 6): a plain close below the call's price, then a
        // flat long a bar later, slack 2.75 against a held-back 3545.40; the long opened at the
        // asked quantity with no margin call. Here: the same 11 units at 90 a bar later.
        {"flat long a bar later inside the held-back money", false, 11.0, 0.0},
    };
    for (const auto& row : rows) check(row);
    return failures == 0 ? 0 : 1;
}
