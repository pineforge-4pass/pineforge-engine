// Derived, not measured: 100000 of equity at 100 buys or sells 1000 units.
// The turn carries those units plus 1000 of its own. It projects the old
// side away, so a later close has nothing to sell or buy back. At 101 the
// turn exceeds its budget; at 99 it closes once and opens all 1000 units.
// A close placed first takes the old lot. The entry then sends only its
// own 1000 units, which fit against the live lot at submission.
// At 101 an initial short leaves 99000 equity against 101000 required,
// whether still short or long after closing first. Maintenance takes
// 4 * floor(2000 / 101) = 76 units of the position left after matching.
// With four held, each 50% call asks for two. The first leaves two
// available, so the second can take its full two as well.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <initializer_list>
#include <limits>

namespace {
using namespace pineforge;

enum class Calls { EntryThenClose, CloseFirst, EntryOnly, TwoHalves };

class Book final : public source::PineStrategyHost {
public:
    Book(Calls calls, bool start_short) : calls_(calls), short_(start_short) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = calls == Calls::TwoHalves ? 400 : 100000;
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
        if (calls_ == Calls::TwoHalves) {
            constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
            strategy_close(held, "first", omitted, 50, false, 1);
            strategy_close(held, "second", omitted, 50, false, 2);
            return;
        }
        if (calls_ == Calls::CloseFirst) strategy_close(held);
        strategy_entry(short_ ? "L" : "S", short_);
        if (calls_ == Calls::EntryThenClose) strategy_close(held);
    }

    double before = 0, before_price = 0;
    int before_bar = -1, before_closed = -1;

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
    const double held = calls == Calls::TwoHalves ? 4 : (start_short ? -1000 : 1000);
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
    int i = 0;
    for (const auto& want : expected) {
        const auto got = book.get_report_trade(i);
        const double units = got.is_long ? got.qty : -got.qty;
        if (got.entry_id != want.id || units != want.units || got.entry_bar_index != want.bar
            || got.entry_price != want.price || got.open_at_end != (want.exit == nullptr)
            || (want.exit && (got.exit_id != want.exit || got.exit_bar_index != 4
                              || got.exit_price != next))) {
            std::fprintf(stderr, "FAIL: %s lot %d: %s %g on bar %d at %g -> %s on bar %d at %g; "
                         "expected %s %g on bar %d at %g -> %s on bar 4 at %g\n",
                         name, i, got.entry_id.c_str(), units, got.entry_bar_index, got.entry_price,
                         got.open_at_end ? "open" : got.exit_id.c_str(), got.exit_bar_index,
                         got.exit_price, want.id, want.units, want.bar, want.price,
                         want.exit ? want.exit : "open", next);
            return false;
        }
        ++i;
    }
    return true;
}
} // namespace

int main() {
    const Lot long_held{"L", 1000, 2, 100};
    const Lot short_call{"S", -76, 2, 100, "__margin_call__"};
    const Lot short_left{"S", -924, 2, 100};
    bool ok = check("1 long refused", false, Calls::EntryThenClose, 101, {long_held});
    ok &= check("2 long filled", false, Calls::EntryThenClose, 99,
                {{"L", 1000, 2, 100, "S"}, {"S", -1000, 4, 99}});
    ok &= check("3 long close first", false, Calls::CloseFirst, 101,
                {{"L", 1000, 2, 100, "__close__L"}, {"S", -1000, 4, 101}});
    ok &= check("4 long entry only", false, Calls::EntryOnly, 101, {long_held});
    ok &= check("5.1 short refused", true, Calls::EntryThenClose, 101, {short_call, short_left});
    ok &= check("5.2 short filled", true, Calls::EntryThenClose, 99,
                {{"S", -1000, 2, 100, "L"}, {"L", 1000, 4, 99}});
    ok &= check("5.3 short close first", true, Calls::CloseFirst, 101,
                {{"S", -1000, 2, 100, "__close__S"}, {"L", 76, 4, 101, "__margin_call__"},
                 {"L", 924, 4, 101}});
    ok &= check("5.4 short entry only", true, Calls::EntryOnly, 101, {short_call, short_left});
    ok &= check("two halves", false, Calls::TwoHalves, 100,
                {{"L", 2, 2, 100, "__close__L"}, {"L", 2, 2, 100, "__close__L"}});
    return ok ? 0 : 1;
}
