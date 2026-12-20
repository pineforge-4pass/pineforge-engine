// Recorded on TradingView: P1-P8. A close after the turn places nothing.
// A close before the turn takes its share and the turn opens its full size.
// Derived, not measured: on these invented bars 100000 at 100 buys 1000.
// At 101 an initial short leaves 99000 equity against 101000 required,
// whether still short or long after closing first. Maintenance takes
// 4 * floor(2000 / 101) = 76 units of the position left after matching.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <cstdint>
#include <initializer_list>
#include <limits>

namespace {
using namespace pineforge;

enum class Calls {
    EntryThenClose, EntryThenHalf, CloseFirst, HalfFirst, EntryOnly,
    TwoHalves, RepeatHalf, AcrossTurn, BothEntries
};

constexpr bool four_units(Calls calls) {
    return calls == Calls::TwoHalves || calls == Calls::RepeatHalf || calls == Calls::AcrossTurn;
}

class Book final : public source::PineStrategyHost {
public:
    Book(Calls calls, bool start_short) : calls_(calls), short_(start_short) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = four_units(calls) ? 400 : 100000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.pyramiding = 0;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const char* held = short_ ? "S" : "L";
        if (pine_bar_index() == 1) strategy_entry(held, !short_);
        if (pine_bar_index() != 3) return;
        before = live_position_size();
        if (before == 0) return;
        before_price = open_trade_entry_price(0);
        before_bar = open_trade_entry_bar_index(0);
        before_closed = trade_count();
        constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
        const auto half = [&](const char* comment, std::uint64_t site) {
            strategy_close(held, comment, omitted, 50, false, site);
        };
        if (calls_ == Calls::TwoHalves || calls_ == Calls::RepeatHalf) {
            half("first", 1);
            half("second", calls_ == Calls::RepeatHalf ? 1 : 2);
            return;
        }
        if (calls_ == Calls::CloseFirst) strategy_close(held);
        if (calls_ == Calls::HalfFirst || calls_ == Calls::AcrossTurn) half("first", 1);
        strategy_entry(short_ ? "L" : "S", short_);
        if (calls_ == Calls::BothEntries) strategy_entry("S", false);
        const auto events = native_events(0);
        const auto cursor = events.empty() ? 0 : events.back().ordinal;
        const auto rows = adapter_.fixture_pending_snapshots().size();
        if (calls_ == Calls::EntryThenClose) strategy_close(held);
        if (calls_ == Calls::EntryThenHalf) half("after", 1);
        if (calls_ == Calls::AcrossTurn) half("second", 1);
        if (calls_ == Calls::BothEntries) {
            strategy_close("L");
            strategy_close("S");
        }
        changed_book = rows != adapter_.fixture_pending_snapshots().size()
            || !native_events(cursor).empty();
    }

    double before = 0, before_price = 0;
    int before_bar = -1, before_closed = -1;
    bool changed_book = false;

private:
    Calls calls_;
    bool short_;
};

struct Lot {
    const char* id;
    double units;  // Signed by entry side.
    int bar;
    double price;
    const char* exit = nullptr;  // Omitted for a lot still open at the end.
    const char* comment = nullptr;
};

bool check(const char* name, bool start_short, Calls calls, double next,
           std::initializer_list<Lot> expected) {
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 60'000},
        {100, 100, 100, 100, 1, 120'000},
        {100, 100, 100, 100, 1, 180'000},
        {100, 100, 100, 100, 1, 240'000},
        {next, next, next, next, 1, 300'000},
    };
    Book book(calls, start_short);
    book.run(bars, 5, "1", "1");
    const double held = four_units(calls) ? 4 : (start_short ? -1000 : 1000);
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != 5 || book.before != held
        || book.before_price != 100 || book.before_bar != 2 || book.before_closed != 0) {
        std::fprintf(stderr, "NOT COMPARED: %s status %d/0 error '%s'/'' bars %lld/5 "
                     "held %g/%g at %g/100 on bar %d/2 closed %d/0 (actual/expected)\n",
                     name, book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), book.before, held,
                     book.before_price, book.before_bar, book.before_closed);
        return false;
    }
    const int rows = static_cast<int>(expected.size());
    const auto& last = *(expected.end() - 1);
    const double position = last.exit ? 0 : last.units;
    const int closed = rows - (position != 0);
    if (book.trade_count() != closed || book.report_trade_count() != rows
        || book.live_position_size() != position) {
        std::fprintf(stderr, "FAIL: %s closed %d/%d rows %d/%d position %g/%g "
                     "(actual/expected); lot details NOT COMPARED\n", name,
                     book.trade_count(), closed, book.report_trade_count(), rows,
                     book.live_position_size(), position);
        return false;
    }
    if (book.changed_book) {
        std::fprintf(stderr, "FAIL: %s close after entry changed pending rows or emitted events; "
                     "expected neither\n", name);
        return false;
    }
    int i = 0;
    for (const auto& want : expected) {
        const auto got = book.get_report_trade(i);
        const double units = got.is_long ? got.qty : -got.qty;
        if (got.entry_id != want.id || units != want.units || got.entry_bar_index != want.bar
            || got.entry_price != want.price || got.open_at_end != (want.exit == nullptr)
            || (want.comment && got.exit_comment != want.comment)
            || (want.exit && (got.exit_id != want.exit || got.exit_bar_index != 4
                              || got.exit_price != next))) {
            std::fprintf(stderr, "FAIL: %s lot %d: %s %g on bar %d at %g -> %s on bar %d at %g (%s); "
                         "expected %s %g on bar %d at %g -> %s on bar 4 at %g (%s)\n",
                         name, i, got.entry_id.c_str(), units, got.entry_bar_index, got.entry_price,
                         got.open_at_end ? "open" : got.exit_id.c_str(), got.exit_bar_index,
                         got.exit_price, got.exit_comment.c_str(), want.id, want.units, want.bar,
                         want.price, want.exit ? want.exit : "open", next,
                         want.comment ? want.comment : "any comment");
            return false;
        }
        ++i;
    }
    return true;
}
} // namespace

int main() {
    const Lot long_held{"L", 1000, 2, 100};
    const Lot short_call{"S", -76, 2, 100, "Close position order"}; // Margin call.
    const Lot short_left{"S", -924, 2, 100};
    // Recorded on TradingView: P2, whole close after the refused turn.
    bool ok = check("1 P2 long refused", false, Calls::EntryThenClose, 101, {long_held});
    // Recorded on TradingView: P6, whole close after the funded turn.
    ok &= check("2 P6 long filled", false, Calls::EntryThenClose, 99,
                {{"L", 1000, 2, 100, "S"}, {"S", -1000, 4, 99}});
    // Recorded on TradingView: P4, whole close first, higher open.
    ok &= check("3 P4 long close first", false, Calls::CloseFirst, 101,
                {{"L", 1000, 2, 100, "Close entry(s) order L"}, {"S", -1000, 4, 101}}); // Named entry close.
    ok &= check("4 long entry only", false, Calls::EntryOnly, 101, {long_held});
    // Recorded on TradingView: P2 mirrored; the full-margin short also owes maintenance.
    ok &= check("5.1 short refused", true, Calls::EntryThenClose, 101, {short_call, short_left});
    // Recorded on TradingView: P6 mirrored.
    ok &= check("5.2 short filled", true, Calls::EntryThenClose, 99,
                {{"S", -1000, 2, 100, "L"}, {"L", 1000, 4, 99}});
    // Recorded on TradingView: P4 mirrored; the full-margin long also owes maintenance.
    ok &= check("5.3 short close first", true, Calls::CloseFirst, 101,
                {{"S", -1000, 2, 100, "Close entry(s) order S"}, {"L", 76, 4, 101, "Close position order"}, // Entry close then margin call.
                 {"L", 924, 4, 101}});
    ok &= check("5.4 short entry only", true, Calls::EntryOnly, 101, {short_call, short_left});
    // Recorded on TradingView: P1, half close after the refused turn.
    ok &= check("P1", false, Calls::EntryThenHalf, 101, {long_held});
    // Recorded on TradingView: P5, half close after the funded turn.
    ok &= check("P5", false, Calls::EntryThenHalf, 99,
                {{"L", 1000, 2, 100, "S"}, {"S", -1000, 4, 99}});
    // Recorded on TradingView: P3, half close first, higher open.
    ok &= check("P3", false, Calls::HalfFirst, 101,
                {{"L", 500, 2, 100, "Close entry(s) order L"}, {"L", 500, 2, 100, "S"}, {"S", -1000, 4, 101}}); // Entry close before turn.
    // Recorded on TradingView: P7, half close first, lower open.
    ok &= check("P7", false, Calls::HalfFirst, 99,
                {{"L", 500, 2, 100, "Close entry(s) order L"}, {"L", 500, 2, 100, "S"}, {"S", -1000, 4, 99}}); // Entry close before turn.
    // Recorded on TradingView: P8, whole close first, lower open.
    ok &= check("P8", false, Calls::CloseFirst, 99,
                {{"L", 1000, 2, 100, "Close entry(s) order L"}, {"S", -1000, 4, 99}}); // Named entry close.
    // Recorded on TradingView: point 3, two sites each take half of four.
    ok &= check("two halves", false, Calls::TwoHalves, 100,
                {{"L", 2, 2, 100, "Close entry(s) order L", "first"}, {"L", 2, 2, 100, "Close entry(s) order L", "second"}}); // Both close the same entry.
    // Recorded on TradingView: point 3, same site twice replaces the first order.
    ok &= check("same site twice", false, Calls::RepeatHalf, 100,
                {{"L", 2, 2, 100, "Close entry(s) order L", "second"}, {"L", 2, 2, 100}}); // Named entry close.
    // Recorded on TradingView: point 4, same site before and after a turn.
    ok &= check("same site across turn", false, Calls::AcrossTurn, 100,
                {{"L", 2, 2, 100, "Close entry(s) order L", "first"}, {"L", 2, 2, 100, "S"}, {"S", -4, 4, 100}}); // Entry close before turn.
    // Derived, not measured: the entry back to short is refused in full.
    // Neither close places an order, so the long stays open.
    ok &= check("pending long", true, Calls::BothEntries, 100,
                {{"S", -1000, 2, 100, "L"}, {"L", 1000, 4, 100}});
    return ok ? 0 : 1;
}
