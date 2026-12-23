#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

// A same-bar reversal (an opposite entry at 100% of equity, then a
// close of the held id and a close_all) whose next open gaps above
// the signal close costs more there than the equity it was sized
// from. TradingView refuses the whole reversal and holds the
// position through that bar; neither close fills (TradingView
// reference tape, captured 2026-12-01). The repository records the
// rule on a fractional lot grid
// (tests/test_declined_reversal_close_leg_l4c.cpp,
// tests/test_reversal_close_all_tapes.cpp); this file pins it on a
// whole-unit grid.
namespace {
using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kCapital = 2498.0;
constexpr double kHeldUnits = 53.0;
constexpr double kSeedPrice = 47.0;
constexpr double kSignalClose = 51.0;
constexpr double kGappedOpen = 55.0;
constexpr int kFillBar = 2;
constexpr int kNextBar = 3;
constexpr std::int64_t kBarMs = 900'000;

enum class CloseAll { Omit, Dedicated, EmptyId };

struct Case {
    const char* name;
    bool gap;
    bool close_id;
    CloseAll close_all;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.pyramiding = 1;
        config.margin_long = config.margin_short = 100.0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("Held", true);
        if (index == 1) {
            before = signed_position_size();
            strategy_entry("Turn", false);
            if (row_.close_id) strategy_close("Held");
            if (row_.close_all == CloseAll::Dedicated) strategy_close_all();
            if (row_.close_all == CloseAll::EmptyId) strategy_close("");
        }
        if (index == kFillBar) after = signed_position_size();
        if (index == kNextBar) next = signed_position_size();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.interval_index() != kFillBar) return;
        ++fills_on_reversal_bar;
        if (fill.request().label == "Turn" && fill.cursor.point.path_phase == NativePathPhase::Open
            && fill.closed_units == kHeldUnits && fill.opened_units == -kHeldUnits) {
            ++whole_turns_at_open;
        }
    }

    double before = kNaN, after = kNaN, next = kNaN;
    int fills_on_reversal_bar = 0, whole_turns_at_open = 0;

private:
    const Case& row_;
};

int run_case(const Case& row) {
    // The long costs 2491. At the signal, equity is 2710 and the short
    // freezes at 53 units: it costs 2703 at the close or 2915 at the gap.
    const double open = row.gap ? kGappedOpen : kSignalClose;
    const Bar bars[] = {
        {kSeedPrice, kSeedPrice, kSeedPrice, kSeedPrice, 1.0, kBarMs},
        {kSeedPrice, kSignalClose, kSeedPrice, kSignalClose, 1.0, 2 * kBarMs},
        {open, open, open, open, 1.0, 3 * kBarMs},
        {open, open, open, open, 1.0, 4 * kBarMs},
    };
    Host host(row);
    host.run(bars, 4, "15", "15");
    if (!host.last_error().empty() || host.before != kHeldUnits
        || std::isnan(host.after) || std::isnan(host.next)) {
        std::fprintf(stderr, "%s: NOT COMPARED: error '%s' expected '', "
                     "carried units %g expected %g, position samples %g and %g expected both present\n",
                     row.name, host.last_error().c_str(), host.before, kHeldUnits,
                     host.after, host.next);
        return 1;
    }

    int failures = 0;
    const auto expect = [&](const char* what, double actual, double expected) {
        if (actual == expected) return;
        std::fprintf(stderr, "%s: FAIL %s: %g expected %g\n", row.name, what, actual, expected);
        ++failures;
    };
    const double held = row.gap ? kHeldUnits : -kHeldUnits;
    expect("position on the reversal bar", host.after, held);
    expect("position on the next bar", host.next, held);
    expect("fills on the reversal bar", host.fills_on_reversal_bar, row.gap ? 0 : 1);
    expect("whole reversals at the open", host.whole_turns_at_open, row.gap ? 0 : 1);
    const int trades = host.trade_count();
    expect("closed trades", trades, row.gap ? 0 : 1);
    if (!row.gap) {
        if (trades != 1) {
            std::fprintf(stderr, "%s: NOT COMPARED: reversal trade, count %d expected 1\n",
                         row.name, trades);
            return failures;
        }
        const Trade closed = host.get_trade(0);
        expect("closed long units", closed.is_long ? closed.qty : 0.0, kHeldUnits);
        expect("close bar", closed.exit_bar_index, kFillBar);
        expect("close price", closed.exit_price, open);
        if (closed.entry_id != "Held" || closed.exit_id != "Turn") {
            std::fprintf(stderr, "%s: FAIL trade ids: %s/%s expected Held/Turn\n",
                         row.name, closed.entry_id.c_str(), closed.exit_id.c_str());
            ++failures;
        }
    }
    return failures;
}
} // namespace

int main() {
    const Case cases[] = {
        {"gap with both closes", true, true, CloseAll::Dedicated},
        {"funded with both closes", false, true, CloseAll::Dedicated},
        {"gap with named close only", true, true, CloseAll::Omit},
        {"gap with close all only", true, false, CloseAll::Dedicated},
        {"gap with both closes and empty id", true, true, CloseAll::EmptyId},
        {"funded with both closes and empty id", false, true, CloseAll::EmptyId},
        {"gap with close all by empty id only", true, false, CloseAll::EmptyId},
    };
    int failures = 0;
    for (const auto& row : cases) failures += run_case(row);
    return failures ? 1 : 0;
}
