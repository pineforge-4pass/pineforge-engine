#include <pineforge/bar.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>

namespace {
using namespace pineforge;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 1.0 / 512;
constexpr double entry = 128;
constexpr double mark = entry - tick;
constexpr double next_open = mark - tick;
constexpr double units = 10;

class Book final : public source::PineStrategyHost {
public:
    Book(int lots, double stop) : lots_(lots), stop_(stop) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = units * entry;
        config.margin_long = config.margin_short = 100;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.pyramiding = lots;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(tick);
        // Rule 12a counts in price steps. Declared, the step is the tick and
        // the stop's price is a whole count. The tick's decimals have nine places.
        set_syminfo_metadata("pricescale", 512);
        set_syminfo_metadata("minmove", 1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("first", true, market, market, units / lots_);
            if (lots_ == 2) strategy_entry("second", true, market, market, units / lots_);
        }
        if (pine_bar_index() == 1) {
            strategy_entry("turn", false, market, stop_);
            for (int i = 0; i < pending_order_count(); ++i) {
                pf_pending_order_v1_t row{};
                if (pending_intent_view().copy_v1(i, &row)) { close_only = -1; break; }
                if (std::string_view(row.id) == "turn") {
                    // derived from the call's terms (rules 18 and 19a): the turn's size is
                    // made at the call and shown even with no written qty. It covers the
                    // long, (units / lots) x lots = 10, and opens 0 (the probe below):
                    // 10 + 0 = 10. expectation corrected: NaN -> 10.
                    double opening = market;
                    int closing = -1, partition = -1;
                    close_only = !row.is_long && row.qty == units
                        && probe_fill_qty(i, mark, &opening, &closing, &partition) == 0
                        && closing == 1 && opening == 0;
                }
            }
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.opened_units > 0) ++openings;
        if (fill.definition->origin == native_order::RequestOrigin::KernelLiquidation) {
            ++calls;
            call_bar = fill.interval_index();
            call_phase = fill.cursor.point.path_phase;
            called = fill.closed_units;
            call_price = fill.resolved_price;
            before = live_position_size() + called;
        }
        if (fill.request().label == "turn") {
            ++turns;
            turn_bar = fill.interval_index();
            at_open = fill.cursor.point.path_phase == NativePathPhase::Open;
            closed = fill.closed_units;
            opened = fill.opened_units;
        }
    }

    int openings = 0, close_only = -1, calls = 0, call_bar = -1;
    NativePathPhase call_phase = NativePathPhase::None;
    double called = 0, call_price = 0, before = 0;
    int turns = 0, turn_bar = -1;
    bool at_open = false;
    double closed = 0, opened = 0;

private:
    int lots_;
    double stop_;
};

bool check(int lots, double stop) {
    // Derived from the rule: the closing mark values ten units at
    // 1279.98046875. Margin rounds up to 1279.980469, above equity.
    // That calls one unit and leaves only the close of the turn funded.
    const Bar bars[] = {{entry, entry, entry, entry, 1, 60'000},
                        {entry, entry, entry - 1, mark, 1, 120'000},
                        {next_open, next_open, next_open, next_open, 1, 180'000}};
    Book book(lots, stop);
    book.run(bars, 3, "1", "1");
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != 3
        || book.openings != lots || book.close_only != 1 || book.calls != 1 || book.call_bar != 1
        || book.call_phase != NativePathPhase::Close || book.before != units
        || book.called != 1 || book.call_price != mark) {
        std::fprintf(stderr, "%d lots NOT COMPARED: status %d/0, error '%s'/'', bars %lld/3, "
                     "opens %d/%d, close only %d/1, calls %d/1, bar %d/1, phase %d/%d, book %.17g/%.17g, "
                     "called %.17g/1, mark %.17g/%.17g\n", lots, book.last_run_status(),
                     book.last_error().c_str(), static_cast<long long>(book.script_bars_processed()),
                     book.openings, lots, book.close_only, book.calls, book.call_bar, int(book.call_phase),
                     int(NativePathPhase::Close), book.before, units, book.called, book.call_price, mark);
        return false;
    }
    if (book.turns != 1 || book.turn_bar != 2 || !book.at_open || book.closed != units - 1
        || book.opened != -1 || book.live_position_size() != -1) {
        std::fprintf(stderr, "%d lots FAIL: turns %d/1, bar %d/2, at open %d/1, "
                     "closed %.17g/%.17g, opened %.17g/-1, position %.17g/-1\n", lots,
                     book.turns, book.turn_bar, int(book.at_open), book.closed, units - 1,
                     book.opened, book.live_position_size());
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Derived from the rule: the stop sells ten at the next open even
    // though the closing call took one unit from the first of two lots.
    bool ok = check(2, next_open);
    // Derived from the rule: a market sale against one lot has the same
    // split when the call trades between submission and the next open.
    ok &= check(1, market);
    return ok ? 0 : 1;
}
