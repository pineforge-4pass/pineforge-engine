// A29 CHECK-parity native-route twin. Base body copied from ab9714be;
// rewrite only owner-private drives/reads while retaining literal checks.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define PendingOrder L4dPendingOrder
#define pending_orders_ l4d_pending_rows()
#define OrderType L4dOrderType
#define ShortSeedCollisionRole L4dShortSeedRole
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

// Price-scale admission for ordinary fractional market books whose minimum lot
// is worth >=1. The equity covers what the units cost, and the highest price
// that it pays for them, ten digits of the equity over the units, is the
// signal's own. The tick price is a double one last bit above that decimal, so
// the entry is refused. Behind a close that is called first, the entry opens its
// units less the lot that is still held, and for so few the equity pays more.
// The prices and the money are made up. Constant fill bars isolate admission
// from the later intrabar margin trims.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;
namespace {
constexpr double na = std::numeric_limits<double>::quiet_NaN();
int passed = 0, failed = 0;
#define CHECK(x) do { if (x) ++passed; else { ++failed; std::printf("FAIL %d %s\n", __LINE__, #x); } } while (0)
bool near(double a, double b) { return std::abs(a - b) < 1e-8; }
enum class Ordering { Bare, EntryFirst, CloseFirst };

struct FlatCase { double equity, funded_extra, price, step, tick, qty; };

// One set of numbers: a seed of one unit, the signal's price and the equity there.
struct Numbers {
    double seed_price, signal_price, move;  // the seed wins or loses the move between the two
    double equity;                          // pays the signal's own price for `units`, no more
    double units, one_step_less, of_99_percent;
    FlatCase flat[2];
};

// 6.50001 units cost 715001.3600004 at 110000.04, in ten digits 715001.3600. The equity in ten
// digits, 715001.3601, over the units is 110000.040015: 110000.0400 in ten digits. With 0.0002 more
// it is the same, with 0.0003 more 110000.0401, and with 0.0001 less the equity buys 6.5. 99 % of it,
// 707851.3465, buy 6.435. From flat 260 units cost 1040052 at 4000.2, and 1040052.0001 is
// 1040052.000 in ten digits; with 0.0006 more it is 1040052.001, which pays 4000.200004.
// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are made up.
constexpr Numbers made_up{
    110500.04, 110000.04, 500.0,
    715001.36012,
    6.50001, 6.5, 6.435,
    {
        {715001.36012, 0.0003, 110000.04, 0.00001, 0.01, 6.50001},
        {1040052.0001, 0.0006, 4000.2, 0.01, 0.001, 260.0},
    },
};

#if __has_include("fixtures/high_value_price_admission/numbers.hpp")
#include "fixtures/high_value_price_admission/numbers.hpp"
#define PF_MORE_NUMBERS 1
#else
#define PF_MORE_NUMBERS 0
#endif

class Reversal : public pineforge::source::PineStrategyHost {
public:
    Ordering ordering;
    bool seed_long;
    double literal_qty;
    // With no gap, New's own frozen size is the lot it actually opens.
    double frozen = na, after = na;
    int new_trades = 0;
    Reversal(const Numbers& numbers, Ordering order, bool direction, double extra = 0.0,
             double literal = na, double percent = 100.0)
        : ordering(order), seed_long(direction), literal_qty(literal) {
        initial_capital_ = numbers.equity + extra
            + (seed_long ? numbers.move : -numbers.move);
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = percent;
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("Seed", seed_long, na, na, 1.0);
        if (bar_index_ == 1) {
            if (ordering == Ordering::CloseFirst) strategy_close("Seed");
            strategy_entry("New", !seed_long, na, na, literal_qty);
            if (ordering == Ordering::EntryFirst) strategy_close("Seed");
        }
        if (bar_index_ == 2) { after = signed_position_size(); strategy_close_all(); }
    }
    const TradeLedger& rows() const { return trades_; }
};

void execute(Reversal& engine, const Numbers& numbers) {
    const double seed_price = numbers.seed_price, signal_price = numbers.signal_price;
    const Bar bars[] = {
        {seed_price, seed_price, seed_price, seed_price, 1, 1000},
        {seed_price, seed_price, signal_price, signal_price, 1, 2000},
        {signal_price, signal_price, signal_price, signal_price, 1, 3000},
        {signal_price, signal_price, signal_price, signal_price, 1, 4000},
    };
    engine.run(bars, 4);
    CHECK(engine.last_error().empty());
    for (const auto& trade : engine.rows()) {
        if (trade.entry_id != "New") continue;
        ++engine.new_trades;
        CHECK(trade.entry_time == 3000);
        CHECK(near(trade.entry_price, signal_price));
        engine.frozen = trade.qty;
    }
}

void test_ordering_and_direction(const Numbers& numbers) {
    for (bool seed_long : {false, true}) {
        for (Ordering ordering : {Ordering::Bare, Ordering::EntryFirst, Ordering::CloseFirst}) {
            Reversal engine(numbers, ordering, seed_long);
            execute(engine, numbers);
            const double sign = seed_long ? 1.0 : -1.0;
            // derived from the rule:
            // Only a preceding close leaves a small enough opening to fund.
            const bool admitted = ordering == Ordering::CloseFirst;
            CHECK(engine.new_trades == (admitted ? 1 : 0));
            if (admitted) CHECK(near(engine.frozen, numbers.units));
            else CHECK(std::isnan(engine.frozen));
            if (ordering == Ordering::CloseFirst) {
                CHECK(near(engine.after, -sign * numbers.units));
                CHECK(engine.rows().size() == 2);
            } else if (ordering == Ordering::EntryFirst) {
                CHECK(near(engine.after, 0.0));
                CHECK(engine.rows().size() == 1);
            } else {
                CHECK(near(engine.after, sign));
                CHECK(engine.rows().size() == 1);
            }
            CHECK(!engine.rows().empty());
            if (!engine.rows().empty()) {
                CHECK(engine.rows()[0].entry_id == "Seed");
                CHECK(engine.rows()[0].exit_time == (ordering == Ordering::Bare ? 4000 : 3000));
            }
        }
    }
}

void test_funding_and_sizing_controls(const Numbers& numbers) {
    for (double extra : {-0.0002, -0.0001, 0.0, 0.0002, 0.0003}) {
        Reversal engine(numbers, Ordering::EntryFirst, true, extra);
        execute(engine, numbers);
        const bool admitted = extra < 0.0 || extra >= 0.0003;
        const double qty = extra < 0.0 ? numbers.one_step_less : numbers.units;
        // derived from the rule:
        // A failed price check leaves no New trade.
        CHECK(engine.new_trades == (admitted ? 1 : 0));
        if (admitted) CHECK(near(engine.frozen, qty));
        else CHECK(std::isnan(engine.frozen));
        CHECK(near(engine.after, admitted ? -qty : 0.0));
        CHECK(engine.rows().size() == (admitted ? 2u : 1u));
    }
    // One step less by its name and 99 % of the equity lie clear of the last bit: both go in.
    Reversal less(numbers, Ordering::EntryFirst, true, 0.0, numbers.one_step_less);
    execute(less, numbers);
    CHECK(near(less.after, -numbers.one_step_less));
    CHECK(less.rows().size() == 2);
    Reversal fractional(numbers, Ordering::EntryFirst, true, 0.0, na, 99.0);
    execute(fractional, numbers);
    CHECK(near(fractional.after, -numbers.of_99_percent));
    CHECK(fractional.rows().size() == 2);
}

class Flat : public pineforge::source::PineStrategyHost {
public:
    bool is_long;
    double after = na;
    Flat(double equity, double step, double tick, bool direction) : is_long(direction) {
        initial_capital_ = equity;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        qty_step_ = step;
        syminfo_mintick_ = tick;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("New", is_long);
        if (bar_index_ == 1) { after = signed_position_size(); strategy_close_all(); }
    }
    const TradeLedger& rows() const { return trades_; }
};

void test_flat_across_price_scales(const Numbers& numbers) {
    for (const auto& c : numbers.flat) {
        for (bool is_long : {false, true}) {
            for (bool funded : {false, true}) {
                Flat engine(c.equity + (funded ? c.funded_extra : 0.0), c.step, c.tick, is_long);
                const Bar bars[] = {
                    {c.price, c.price, c.price, c.price, 1, 1000},
                    {c.price, c.price, c.price, c.price, 1, 2000},
                    {c.price, c.price, c.price, c.price, 1, 3000},
                };
                engine.run(bars, 3);
                CHECK(near(engine.after, funded ? (is_long ? c.qty : -c.qty) : 0.0));
                CHECK(engine.rows().size() == (funded ? 1u : 0u));
            }
        }
    }
}

void check(const Numbers& numbers) {
    test_ordering_and_direction(numbers);
    test_funding_and_sizing_controls(numbers);
    test_flat_across_price_scales(numbers);
}
} // namespace

int main() {
    check(made_up);
#if PF_MORE_NUMBERS
    check(more_numbers);
#endif
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost
