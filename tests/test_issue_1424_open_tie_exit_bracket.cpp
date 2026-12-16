// #1431 (part of #1424): an exit whose limit and stop both equal the opening print of the bar on which
// its entry filled. The rule, measured on TradingView with owned scripts (2026-12-07),
// calc_on_order_fills on: after a long market entry at the open, when the exit's stop and limit are
// both touched at that open, the stop fills first, with the script's slippage.
// The bars below are built here, not read from a chart. Row 1 is the rule instance. Rows 5-9 are
// controls: brackets that are not a tie keep their prices. Rows 2-4 (a limit or stop entry, and the
// short side) are HELD: the measurement covers a long market entry only, so they return with one.
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>
#include <optional>

namespace {
using namespace pineforge;

constexpr double absent = std::numeric_limits<double>::quiet_NaN();
enum class Entry { Market, Limit, Stop };

struct Row {
    const char* name;
    Entry entry;
    bool buy;
    double limit, stop;
    double entry_price;
    int exit_bar;
    const char* leg;
    double exit_price;
};

class Bracket final : public source::PineStrategyHost {
public:
    explicit Bracket(const Row& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100'000;
        config.calc_on_order_fills = true;
        config.slippage = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 1)
            strategy_entry("entry", row_.buy, row_.entry == Entry::Limit ? 101 : absent,
                           row_.entry == Entry::Stop ? 100 : absent, 34);
        if (pine_bar_index() != 2 || placed || signed_position_size() == 0)
            return;
        // The calculation after a fill stands at the end of a leg; the closing one at none.
        const auto point = current_execution_point();
        if (!point || point->decision.coordinate.path_phase == NativePathPhase::None)
            return;
        placed = true;
        strategy_exit_with_leg_comments("exit", "entry", row_.limit, row_.stop, absent, absent,
                                        absent, 100, "", absent, "", absent, absent, "limit",
                                        "stop", std::nullopt);
    }

    bool placed = false;
    bool entry_at_open = false, exit_at_open = false;
    double raw_entry = absent, raw_exit = absent;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        const auto phase = fill.cursor.point.path_phase;
        // Both extremes of the entry bar differ from its open. Fraction zero
        // of the first excursion is the same raw opening print.
        const bool at_open = fill.raw_price == 100 &&
                             (phase == NativePathPhase::Open ||
                              (fill.cursor.t == 0 &&
                               (phase == NativePathPhase::High || phase == NativePathPhase::Low)));
        if (fill.request().label == "entry") {
            raw_entry = fill.raw_price;
            entry_at_open = at_open;
        } else if (fill.request().label == "exit") {
            raw_exit = fill.raw_price;
            exit_at_open = at_open;
        }
    }

    const Row& row_;
};

bool check(const Row& row) {
    // The buy limit rests below 110; the buy stop rests above 90. Neither
    // priced parent can fill on its signal bar. Both first qualify at 100.
    const double signal = row.entry == Entry::Limit ? 110 : row.entry == Entry::Stop ? 90 : 100;
    const Bar bars[]{
        {signal, signal, signal, signal, 1, 60'000},
        {signal, signal, signal, signal, 1, 120'000},
        {100, 101, 99, 101, 1, 180'000},
        {101, 105, 100, 103, 1, 240'000},
        {103, 103, 103, 103, 1, 300'000},
    };
    Bracket book(row);
    book.run(bars, 5);
    if (!book.last_error().empty() || !book.entry_at_open || !book.placed ||
        book.trade_count() != 1) {
        std::fprintf(
            stderr,
            "%s: NOT COMPARED: expected entry at raw open 100, one bracket "
            "placed on that fill, one closed trade, no error; got raw %g, at open %d, placed %d, "
            "%d trades, error '%s'\n",
            row.name, book.raw_entry, book.entry_at_open, book.placed, book.trade_count(),
            book.last_error().c_str());
        return false;
    }
    const Trade trade = book.get_trade(0);
    if (trade.entry_id != "entry" || trade.is_long != row.buy || trade.qty != 34 ||
        trade.entry_bar_index != 2 || trade.entry_price != row.entry_price) {
        std::fprintf(stderr,
                     "%s: NOT COMPARED: expected entry long=%d qty 34 at %g on bar 2; "
                     "got '%s' long=%d qty %g at %g on bar %d\n",
                     row.name, row.buy, row.entry_price, trade.entry_id.c_str(), trade.is_long,
                     trade.qty, trade.entry_price, trade.entry_bar_index);
        return false;
    }
    if (!trade.exit_from_bracket || trade.exit_id != "exit" || trade.exit_comment != row.leg ||
        trade.exit_bar_index != row.exit_bar || trade.exit_price != row.exit_price ||
        (row.exit_bar == 2 && !book.exit_at_open)) {
        std::fprintf(stderr,
                     "%s: FAIL: expected exit/%s at %g on bar %d (opening print: %d); "
                     "got %s/%s at %g on bar %d (bracket: %d, raw %g, opening print: %d)\n",
                     row.name, row.leg, row.exit_price, row.exit_bar, row.exit_bar == 2,
                     trade.exit_id.c_str(), trade.exit_comment.c_str(), trade.exit_price,
                     trade.exit_bar_index, trade.exit_from_bracket, book.raw_exit,
                     book.exit_at_open);
        return false;
    }
    std::printf("%s: PASS: %s at %g on bar %d\n", row.name, row.leg, trade.exit_price,
                trade.exit_bar_index);
    return true;
}
}  // namespace

int main() {
    const Row rows[]{
        // Rule instance: the tie at the opening print; the stop fills first.
        // Buy 100 + 2. Both sells touch 100: the stop sells at 100 - 2.
        {"1 market buy tie", Entry::Market, true, 100, 100, 102, 2, "stop", 98},
        // Rows 2-4 are HELD (see the head of this file).
        // Controls (not rule instances): no tie at the open; each bracket keeps its price.
        // Buy at 102. Bar 2 spans 99..101; only bar 3 reaches the limit at 104.
        {"5 bracket waits", Entry::Market, true, 104, 98, 102, 3, "limit", 104},
        // Buy at 102. Only the limit is reached at 100; no slippage on the sale.
        {"6 limit at open", Entry::Market, true, 100, 96, 102, 2, "limit", 100},
        // Buy at 102. Only the stop is reached at 100; the sale slips to 98.
        {"7 stop at open", Entry::Market, true, 104, 100, 102, 2, "stop", 98},
        // Derived, not measured: the limit entry buys at 100. The callback's stop at 102 is
        // already passed there, so it sells at the market price, 100, less the slippage.
        {"8 through stop", Entry::Limit, true, 106, 102, 100, 2, "stop", 98},
        // Buy at 102. The sell limit 98 receives the better opening print, 100.
        {"9 through limit", Entry::Market, true, 98, 96, 102, 2, "limit", 100},
    };
    int failures = 0;
    for (const auto& row : rows)
        failures += !check(row);
    return failures != 0;
}
