// A market long opened from flat at 100 % of equity, with a percent
// commission, on an instrument whose point value is not 1. The script passes
// no margin argument, so the margin is 100 %. When the entry's own costs leave
// the equity under the margin, one unit is closed by a margin call at the
// entry's fill point, at the open less the slippage, and the rest stays held.
// R4 is red before the fix: an exit placed beside the entry hides the call.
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
constexpr double kPoint = 20.0, kFeePercent = 0.1;
constexpr double kSignal = 999.0;  // The close the entry is sized on.
constexpr double kOpen = 1000.0;   // The print the entry fills from.
constexpr double kSized = 8.0;
constexpr int kSignalBar = 1, kEntryBar = 2, kLastBar = 3;
int failures = 0;

struct Row {
    const char* name;
    double capital;
    int slippage;
    bool exit_beside;  // A stop and limit exit placed right after the entry.
    double called;     // Units the margin call takes at the entry fill.
};

void expect(const char* row, const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", row, field, actual, expected);
    ++failures;
}

class EntryBook final : public source::PineStrategyHost {
public:
    explicit EntryBook(const Row& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;  // The margins keep their default.
        config.initial_capital = row.capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = kFeePercent;
        config.slippage = row.slippage;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(kPoint);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar >= 0 && bar <= kLastBar) positions[bar] = signed_position_size();
        if (bar != kSignalBar) return;
        strategy_entry("Entry", true);
        // Both levels are far from every print of the series: it never fills.
        if (row_.exit_beside) strategy_exit("Guard", "Entry", 1100.0, 900.0);
    }

    double positions[kLastBar + 1] = {kNaN, kNaN, kNaN, kNaN};

private:
    const Row& row_;
};

void check(const Row& row) {
    EntryBook book(row);
    // The entry bar's high, low and close all differ from its open, so a call
    // taken later on the bar books another price.
    const Bar bars[] = {
        {kSignal, kSignal, kSignal, kSignal, 1.0, at(0)},
        {kSignal, kSignal, kSignal, kSignal, 1.0, at(kSignalBar)},
        {kOpen, kOpen + 3.0, kOpen - 4.0, kOpen + 1.0, 1.0, at(kEntryBar)},
        {kOpen + 1.0, kOpen + 1.0, kOpen + 1.0, kOpen + 1.0, 1.0, at(kLastBar)},
    };
    book.run(bars, kLastBar + 1, "15", "15");
    if (!book.last_error().empty() || book.positions[kSignalBar] != 0.0) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', signal position %.17g expected 0\n",
                     row.name, book.last_error().c_str(), book.positions[kSignalBar]);
        ++failures;
        return;
    }
    const int before = failures;
    expect(row.name, "held after the entry bar", book.positions[kEntryBar], kSized - row.called);
    expect(row.name, "held on the last bar", book.positions[kLastBar], kSized - row.called);
    const int trades = row.called > 0.0 ? 1 : 0;
    if (book.trade_count() != trades) {
        std::fprintf(stderr, "%s: FAIL closed trades %d expected %d; trade details NOT COMPARED\n",
                     row.name, book.trade_count(), trades);
        ++failures;
    } else if (trades == 1) {
        const Trade call = book.get_trade(0);
        expect(row.name, "called entry id", call.entry_id == "Entry", true);
        expect(row.name, "call reason", call.exit_comment == "Margin call", true);
        expect(row.name, "called side", call.is_long, true);
        expect(row.name, "call size", call.qty, row.called);
        expect(row.name, "entry on the entry bar", call.entry_time == at(kEntryBar), true);
        expect(row.name, "call on the entry bar", call.exit_time == at(kEntryBar), true);
        expect(row.name, "entry at the open plus the slippage", call.entry_price, kOpen + row.slippage);
        expect(row.name, "call at the open minus the slippage", call.exit_price, kOpen - row.slippage);
    }
    std::fprintf(stderr, "%s: %s\n", row.name, failures == before ? "PASS" : "FAIL");
}

}  // namespace

int main() {
    // Derived from TradingView's trade lists (a 100 %-of-equity long
    // margin-called one unit at its entry fill when commission and slippage
    // leave the equity under the margin); the values here are invented and
    // chosen by the arithmetic shown.
    // Every row: point value 20, tick 1, commission 0.1 %, margin 100 %, a
    // signal close of 999 and an entry-bar open of 1000. Eight units need a
    // margin of 8 * 1000 * 20 = 160000 at the open.
    const Row rows[] = {
        // Sized at 999 + 2 = 1001: 160400 / (1001 * 20) = 8.012, and 8.004
        // with the commission in the divisor, so eight either way. The fill at
        // 1002 pays 8 * 1002 * 20 * 0.001 = 160.32. Marked at the open the
        // equity is 160400 - 160.32 - 8 * 2 * 20 = 159919.68: 80.32 under the
        // margin, less than one unit's. Without the commission it is 160080 and
        // without the slippage 160240, so neither alone makes the shortfall.
        {"R1 commission and slippage leave the long under its margin", 160400.0, 2, false, 1.0},
        // Sized at 999: 160100 / (999 * 20) = 8.013, and 8.005 with the
        // commission in the divisor. The fill at 1000 pays 160, and the equity
        // is 160100 - 160 = 159940: 60 under the margin from the commission.
        {"R2 commission alone leaves the long under its margin", 160100.0, 0, false, 1.0},
        // The control for R4: the same stop and limit exit right after the
        // entry, but one tick of slippage, so both costs fit the equity. Sized
        // at 1000: 160400 / (1000 * 20) = 8.02, and 8.012 with the commission
        // in the divisor. The fill at 1001 pays 160.16, and marked at the open
        // the equity is 160400 - 160.16 - 8 * 1 * 20 = 160079.84: 79.84 over
        // the margin. The open does not reach the exit, and nothing is called.
        {"R3 an exit beside the entry, and both costs fit the equity", 160400.0, 1, true, 0.0},
        // R1's numbers, with a stop and limit exit placed right after the
        // entry. The trade lists do not show whether an exit was resting; this
        // one is added here. The open does not reach it, so the long is 80.32
        // under its margin at the fill exactly as in R1 and the same unit goes.
        {"R4 an exit beside the entry keeps the call", 160400.0, 2, true, 1.0},
    };
    for (const auto& row : rows) check(row);
    return failures == 0 ? 0 : 1;
}
