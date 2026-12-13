#include <pineforge/bar.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
constexpr double step = .1;
constexpr double tick = .01;
constexpr int lots = 100;

class Book final : public source::PineStrategyHost {
public:
    using Script = std::function<void(Book&, int)>;

    Book(Script script, double capital, int slip = 0, double fee = 0, double grid = step)
        : script_(script) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        config.pyramiding = lots;
        config.slippage = slip;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", grid);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        positions.push_back(physical_position());
        script_(*this, pine_bar_index());
    }

    bool play(const char* name, int count) {
        std::vector<Bar> bars(count, Bar{100, 100, 100, 100, 1, 0});
        for (int i = 0; i < count; ++i) bars[i].timestamp = (i + 1) * 60'000;
        run(bars.data(), count, "1", "1");
        if (last_run_status() || !last_error().empty() || int(positions.size()) != count) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %zu/%d\n",
                         name, last_run_status(), last_error().c_str(), positions.size(), count);
            return false;
        }
        for (const auto& row : native_events(0)) {
            if (!row.command) continue;
            if (std::holds_alternative<no::RejectedEvent>(*row.command)
                || std::holds_alternative<no::MatchRejectedEvent>(*row.command)) ++refused;
            if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command))
                fills.push_back(*fill);
        }
        return true;
    }

    bool result(const char* name, int trades, int applied, double held = 0) const {
        const auto book = physical_position();
        const std::size_t expected_lots = held == 0 ? 0 : 1;
        if (!refused && trade_count() == trades && int(fills.size()) == applied
            && book.signed_units == held && book.lot_count == expected_lots) return true;
        std::fprintf(stderr, "%s FAIL: refused %d/0, trades %d/%d, fills %zu/%d, "
                     "held %.17g/%.17g, lots %zu/%zu; fill details NOT COMPARED\n",
                     name, refused, trade_count(), trades, fills.size(), applied,
                     book.signed_units, held, book.lot_count, expected_lots);
        return false;
    }

    std::vector<NativePhysicalPosition> positions;
    std::vector<no::ExecutionAppliedEvent> fills;

private:
    Script script_;
    int refused = 0;
};

// Derived, not measured: the open needs 380 steps. The call sells the
// 100 steps held, even when adding the lots puts their sum off the grid.
bool whole_book() {
    double sum = 0;
    for (int i = 0; i < lots; ++i) sum += step;
    if (no::quantity_on_grid(sum, step)) {
        std::fprintf(stderr, "whole book NOT COMPARED: sum %.17g, product %.17g, on grid 1/0\n",
                     sum, lots * step);
        return false;
    }
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("seed", true, market, market, step);
        if (bar == 1)
            for (int i = 1; i < lots; ++i)
                b.strategy_entry(std::to_string(i), true, market, market, step);
    }, 50, 2);
    if (!book.play("whole book", 3)) return false;
    int entries = 0;
    for (const auto& fill : book.fills)
        if (fill.opened_units == step && fill.cursor.point.path_phase == NativePathPhase::Open
            && fill.interval_index() == (entries == 0 ? 1 : 2)) ++entries;
    if (entries != lots) {
        std::fprintf(stderr, "whole book NOT COMPARED: one-step entries at the two opens %d/%d\n",
                     entries, lots);
        return false;
    }
    if (!book.result("whole book", lots, lots + 1)) return false;
    // Recorded on TradingView: a call whose shortage the open's own look finds
    // trades at the open's price, and an order sent on its fill fills at the
    // next point of the path. Derived from that rule, not measured: the call's
    // fill opens the stretch toward the first extreme, here the low, so it
    // carries the low's phase. The old value, Open, had no TradingView reading.
    const auto& call = book.fills.back();
    if (call.definition->origin != no::RequestOrigin::KernelLiquidation
        || call.interval_index() != 2 || call.cursor.point.path_phase != NativePathPhase::Low
        || call.closed_units != lots * step || call.opened_units != 0) {
        std::fprintf(stderr, "whole book FAIL: expected one call at the second open, "
                     "bar %d/2, closed %.17g/%.17g, opened %.17g/0, origin %d/%d, phase %d/%d\n",
                     call.interval_index(), call.closed_units, lots * step, call.opened_units,
                     int(call.definition->origin), int(no::RequestOrigin::KernelLiquidation),
                     int(call.cursor.point.path_phase), int(NativePathPhase::Low));
        return false;
    }
    for (int i = 0; i < lots; ++i) {
        const auto trade = book.get_trade(i);
        const int entry = i == 0 ? 1 : 2;
        if (!trade.is_long || trade.entry_bar_index != entry || trade.qty != step
            || trade.entry_price != 10002 * tick || trade.exit_bar_index != 2
            || trade.exit_price != 9998 * tick || trade.exit_id != "__margin_call__") {
            std::fprintf(stderr, "whole book FAIL: lot %d entry %d/%d, qty %.17g/%.17g, "
                         "exit %s bar %d/2, prices %.17g/100.02 and %.17g/99.98\n",
                         i, trade.entry_bar_index, entry, trade.qty, step,
                         trade.exit_id.c_str(), trade.exit_bar_index, trade.entry_price, trade.exit_price);
            return false;
        }
    }
    return true;
}

// Derived, not measured: buying four steps against three short opens
// exactly one. One more makes two, and a sale of two closes both lots.
bool turn_and_add() {
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_order("short", false, .3);
        if (bar == 1) b.strategy_order("turn", true, .4);
        if (bar == 2) b.strategy_order("add", true, step);
        if (bar == 3) b.strategy_order("sale", false, 2 * step);
    }, 1000);
    if (!book.play("turn", 5) || !book.result("turn", 3, 4)) return false;
    if (book.positions[1].signed_units == -.3 && book.positions[2].signed_units == step
        && book.positions[3].lot_count == 2 && book.get_trade(0).qty == .3
        && book.get_trade(1).qty == step && book.get_trade(2).qty == step) return true;
    std::fprintf(stderr, "turn FAIL: before %.17g/-.3, after %.17g/.1, lots after add %zu/2\n",
                 book.positions[1].signed_units, book.positions[2].signed_units,
                 book.positions[3].lot_count);
    return false;
}

// Derived, not measured: a sale capped at the three steps of a single
// decimal lot must not open a short for the excess of the binary product.
bool one_lot() {
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("long", true, market, market, .3);
        if (bar == 1) b.strategy_order("sale", false, 3 * step);
    }, 1000);
    if (!book.play("one lot", 3) || !book.result("one lot", 1, 2)) return false;
    const auto trade = book.get_trade(0);
    if (trade.qty == .3 && trade.exit_id == "sale" && book.fills.back().opened_units == 0) return true;
    std::fprintf(stderr, "one lot FAIL: closed %.17g/.3 by %s/sale, opened %.17g/0\n",
                 trade.qty, trade.exit_id.c_str(), book.fills.back().opened_units);
    return false;
}

// Derived, not measured: the entry fee leaves 169 against 180. A call
// sells four steps at the open. Closing all fourteen remaining steps
// must let a script which waits for an empty book enter again.
bool enter_again() {
    constexpr double entry = 1.8, sold = .4, rest = 14 * step;
    constexpr double difference = entry - sold;
    if (entry - difference == sold || difference == rest) {
        std::fprintf(stderr, "re-entry NOT COMPARED: need inexact subtraction, recovered %.17g "
                     "versus %.17g, difference %.17g versus product %.17g\n",
                     entry - difference, sold, difference, rest);
        return false;
    }
    Book book([](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("first", true, market, market, entry);
        if (bar == 2) b.strategy_close("first", "", market, market, true);
        if (bar == 3 && b.live_position_size() == 0)
            b.strategy_entry("next", true, market, market, .5);
    }, 181, 0, 12);
    if (!book.play("re-entry", 5) || !book.result("re-entry", 2, 4, .5)) return false;
    const auto call = book.get_trade(0), close = book.get_trade(1);
    const auto flat = book.positions[3];
    if (call.exit_id == "__margin_call__" && call.entry_bar_index == 1 && call.exit_bar_index == 1
        && call.qty == sold && close.entry_id == "first" && close.exit_id == "__close__first"
        && close.exit_bar_index == 2
        && close.qty == 1.4 && flat.signed_units == 0 && flat.lot_count == 0
        && book.fills.back().request().label == "next" && book.fills.back().interval_index() == 4)
        return true;
    std::fprintf(stderr, "re-entry FAIL: call %s bar %d/1 qty %.17g/.4, close bar %d/2 "
                 "qty %.17g/1.4, held %.17g/0, lots %zu/0, last fill %s/next\n",
                 call.exit_id.c_str(), call.exit_bar_index, call.qty, close.exit_bar_index,
                 close.qty, flat.signed_units, flat.lot_count, book.fills.back().request().label.c_str());
    return false;
}

// Recorded on TradingView, 2026-12-13: a quantity cut to zero steps counts
// as not given. A percentage on the same call then sizes it; with none, the
// call takes the whole lot. A quantity of at least one step takes precedence
// over the percentage.
template<class Place>
bool reduce_held(const char* name, double held, Place place, double closed) {
    Book book([&](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("held", true, market, market, held);
        if (bar == 1) place(b);
    }, 1000 * held, 0, 0, 1);
    if (!book.play(name, 3)) return false;
    if (book.positions[1].signed_units != held || book.positions[1].lot_count != 1) {
        std::fprintf(stderr, "%s NOT COMPARED: held %.17g/%.17g, lots %zu/1\n",
                     name, book.positions[1].signed_units, held, book.positions[1].lot_count);
        return false;
    }
    if (!book.result(name, 1, 2, held - closed)) return false;
    const auto trade = book.get_trade(0);
    const auto& fill = book.fills.back();
    if (trade.entry_id == "held" && trade.exit_bar_index == 2 && trade.qty == closed
        && fill.closed_units == closed && fill.opened_units == 0) return true;
    std::fprintf(stderr, "%s FAIL: entry %s/held, bar %d/2, trade %.17g/%.17g, "
                 "closed %.17g/%.17g, opened %.17g/0\n", name, trade.entry_id.c_str(),
                 trade.exit_bar_index, trade.qty, closed, fill.closed_units, closed, fill.opened_units);
    return false;
}

template<class Place>
bool reduce_three(const char* name, Place place, double closed) {
    return reduce_held(name, 3, place, closed);
}

bool unit_exit(const char* name, double qty, double limit, double stop, double closed,
               double percent = 50, double held = 3) {
    return reduce_held(name, held, [=](Book& b) {
        b.strategy_exit("exit", "held", limit, stop, market, market, market, percent, "", qty);
    }, closed);
}

// Recorded on TradingView: a margin call cuts the shortage over the step
// down to whole steps, with no allowance for the last bit. Derived, not
// measured: a shortage of 117.1 at 11.71 a unit is 9.9999999999999982
// units in binary, so nine steps are short and four times nine are called.
bool shortage_below_whole_step() {
    const order_action::MaintenanceTerms terms{1.0, 4.0};
    const double called = terms.slice(1000, 11.71, 1, 1, 11592.9, 1.0);
    if (called == 36) return true;
    std::fprintf(stderr, "shortage below a whole step FAIL: called %.17g/36\n", called);
    return false;
}

// A margin call capped at a book off the grid sells that book as it is.
// Derived, not measured: 2.5 held at 100 needs 250; equity 100 is short
// 150, one and a half units, so one step times four is called and the
// cap of 2.5 held takes the whole book, not three rounded steps.
bool cap_keeps_book_off_grid() {
    const order_action::MaintenanceTerms terms{1.0, 4.0};
    const double called = terms.slice(2.5, 100, 1, 1, 100, 1.0);
    if (called == 2.5) return true;
    std::fprintf(stderr, "cap keeps the book off the grid FAIL: called %.17g/2.5\n", called);
    return false;
}

// Keep the behavioral rows runnable on the base, which lacks the share helper.
using namespace pineforge::order_action;
template<class Units>
auto shares(Units grid) -> decltype(share_step_count(grid, grid), bool{}) {
    const double small = share_step_count(3 * 10.0 / 100, grid);
    const double half = share_step_count(3 * 50.0 / 100, grid);
    const double large = share_step_count(3 * 67.0 / 100, grid);
    if (small == 1 && half == 1 && large == 2) return true;
    std::fprintf(stderr, "shares FAIL: steps %.17g/1, %.17g/1, %.17g/2\n", small, half, large);
    return false;
}

[[maybe_unused]] bool shares(...) {
    std::fprintf(stderr, "shares NOT COMPARED: share_step_count absent, expected steps 1, 1, 2\n");
    return false;
}
} // namespace

int main() {
    bool ok = whole_book();
    ok &= turn_and_add();
    ok &= one_lot();
    ok &= enter_again();
    ok &= unit_exit("half unit, half percent", .5, 100, market, 1);
    ok &= unit_exit("half unit, whole percent", .5, 100, market, 3, 100);
    ok &= unit_exit("one and a half", 1.5, 100, market, 1);
    ok &= unit_exit("two and a half", 2.5, market, 100, 2);
    ok &= unit_exit("half unit of ten, half percent", .5, 100, market, 5, 50, 10);
    ok &= unit_exit("half unit of ten, four percent", .5, 100, market, 1, 4, 10);
    ok &= unit_exit("two of ten, half percent", 2, 100, market, 2, 50, 10);
    ok &= unit_exit("seven of ten, half percent", 7, 100, market, 7, 50, 10);
    ok &= reduce_three("zero close", [](Book& b) { b.strategy_close("held", "", 0); }, 3);
    ok &= reduce_three("half close, half percent",
                       [](Book& b) { b.strategy_close("held", "", .5, 50); }, 1);
    ok &= reduce_held("zero close of ten, half percent", 10,
                      [](Book& b) { b.strategy_close("held", "", 0, 50); }, 5);
    ok &= shares(1.0);
    ok &= shortage_below_whole_step();
    ok &= cap_keeps_book_off_grid();
    return ok ? 0 : 1;
}
