// A29 CHECK-parity native-route twin. Base body copied from ab9714be;
// rewrite only owner-private drives/reads while retaining literal checks.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define OrderType L4dOrderType
#define ShortSeedCollisionRole L4dShortSeedRole
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

/*
 * Close-first all-in admission: strategy.close(current) followed by
 * strategy.entry(opposite) still checks the rounded SIGNAL cost (rule 2),
 * but does not take the price-scale whole-drop (rule 5).
 *
 * Six capitals pin the boundary: one lot below the rounded cost, four just
 * short of it, and one that covers it. One more passes rule 2 and fails
 * rule 5: with the close first it is admitted, with the entry first it is
 * dropped. The gap control judges the frozen signal equity, then lets a
 * fill-time deficit be trimmed rather than declining the entry. The prices
 * and the money are made up, on a tick of 0.00001 and lots of 0.01.
 */
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;
using pineforge::order_action::money_round;

static int passed = 0;
static int failed = 0;
#define CHECK(expr) do { \
    if (expr) { ++passed; } else { \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); ++failed; \
    } \
} while (0)

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// One set of numbers: the position that is held, the signal's price, and the capital of each control.
struct Numbers {
    double seed_price, signal_price, seed_units;
    struct { double capital, expected; } boundary[6];
    double tie_capital, tie_units;  // passes rule 2, fails rule 5
    double mirrored_capital;        // the short behind a held long, just short of its cost
    double gap_capital, gap_open;   // covers the cost at the signal, not at the next open
};

// Short 850000 from 1.10500: at 1.10350 they have won 1275. There 906207.51 cost 999999.987285, in ten digits
// 999999.9873, and 906207.50 cost 999999.97625. The tick price of 1.10350 is one last bit above the decimal.
// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are made up.
constexpr Numbers made_up{
    1.10500, 1.10350, 850000.0,
    {
        {998724.98714, 906207.50},  // the equity 999999.9871 buys one lot less
        {998724.98726, 0.0},        // it buys 906207.51 in ten digits, and lies below their cost
        {998724.98727, 0.0},
        {998724.98728, 0.0},
        {998724.98729, 0.0},
        {998724.98731, 906207.51},  // it covers the rounded cost
    },
    // 906207.52 cost 999999.9983. The highest price of 999999.9985 for them is 1.103500000 in ten digits.
    998724.9985, 906207.52,
    1001274.98726,
    998724.98731, 1.10360,
};

#if __has_include("fixtures/close_first_admission/numbers.hpp")
#include "fixtures/close_first_admission/numbers.hpp"
#define PF_MORE_NUMBERS 1
#else
#define PF_MORE_NUMBERS 0
#endif

enum class Ordering { CloseFirst, EntryFirst };

class CloseFirstProbe : public pineforge::source::PineStrategyHost {
public:
    CloseFirstProbe(const Numbers& numbers, double capital, Ordering ordering = Ordering::CloseFirst,
                    bool seed_long = false)
        : seed_units_(numbers.seed_units), ordering_(ordering), seed_long_(seed_long) {
        initial_capital_ = capital;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.0;
        margin_long_ = margin_short_ = 100.0;
        pyramiding_ = 1;
        slippage_ = 0;
        syminfo_.pointvalue = 1.0;
        set_syminfo_mintick(0.00001);
        qty_step_ = 0.01;
        process_orders_on_close_ = false;
    }

    double fill_position = kNaN;
    double settled_position = kNaN;
    double frozen_qty = kNaN;
    double signal_equity = kNaN;
    double signal_price = kNaN;
    int margin_rows = 0;

    void on_source_bar(const Bar& bar) override {
        if (bar_index_ == 0) {
            strategy_entry("Seed", seed_long_, kNaN, kNaN, seed_units_);
        } else if (bar_index_ == 1) {
            if (ordering_ == Ordering::CloseFirst) strategy_close("Seed");
            // Rule 18 sizes once at the call. Use the same tick price for
            // the equity mark and the quote, even if the next open gaps.
            signal_price = round_to_mintick(bar.close);
            signal_equity = native_marked_equity(signal_price);
            frozen_qty = default_entry_qty(signal_price);
            strategy_entry("Next", !seed_long_);
            if (ordering_ == Ordering::EntryFirst) strategy_close("Seed");
        } else if (bar_index_ == 2) {
            fill_position = signed_position_size();
        } else if (bar_index_ == 3) {
            settled_position = signed_position_size();
            for (const Trade& trade : trades_) {
                if (trade.exit_comment == "Margin call") ++margin_rows;
            }
            strategy_close_all();
        }
    }

private:
    double seed_units_;
    Ordering ordering_;
    bool seed_long_;
};

void execute(CloseFirstProbe& engine, const Numbers& numbers, double fill) {
    const double seed = numbers.seed_price, signal = numbers.signal_price;
    const std::vector<Bar> bars = {
        {seed, seed, seed, seed, 1, 1000},
        {seed, seed, signal, signal, 1, 2000},
        {fill, fill, fill, fill, 1, 3000},
        {fill, fill, fill, fill, 1, 4000},
        {fill, fill, fill, fill, 1, 5000},
    };
    engine.run(bars.data(), static_cast<int>(bars.size()));
}

void six_pinned_capitals(const Numbers& numbers) {
    for (const auto& c : numbers.boundary) {
        CloseFirstProbe engine(numbers, c.capital);
        execute(engine, numbers, numbers.signal_price);
        std::printf("capital %.6f: position %.2f, expected %.2f\n",
                    c.capital, engine.fill_position, c.expected);
        CHECK(std::abs(engine.fill_position - c.expected) < 1e-6);
        CHECK(engine.margin_rows == 0);
        CHECK((engine.signal_equity + 1e-9
               < money_round(engine.frozen_qty * engine.signal_price))
              == (c.expected == 0.0));
    }
}

void rule5_is_ordering_specific(const Numbers& numbers) {
    // The same money passes rule 2 but fails rule 5. Close-first
    // admits; entry-first drops the reversal while its separate close fills.
    CloseFirstProbe close_first(numbers, numbers.tie_capital);
    execute(close_first, numbers, numbers.signal_price);
    CHECK(close_first.signal_equity + 1e-9 >= money_round(
        close_first.frozen_qty * close_first.signal_price));
    CHECK(money_round(money_round(close_first.signal_equity)
                      / close_first.frozen_qty) < close_first.signal_price);
    CHECK(std::abs(close_first.fill_position - numbers.tie_units) < 1e-6);

    CloseFirstProbe entry_first(numbers, numbers.tie_capital, Ordering::EntryFirst);
    execute(entry_first, numbers, numbers.signal_price);
    CHECK(entry_first.fill_position == 0.0);
}

void short_direction_and_fill_gap_controls(const Numbers& numbers) {
    // Mirrored money boundary: the close survives and the short is declined.
    CloseFirstProbe short_drop(numbers, numbers.mirrored_capital, Ordering::CloseFirst, true);
    execute(short_drop, numbers, numbers.signal_price);
    CHECK(short_drop.fill_position == 0.0);

    // Rule 2 passes at the signal, then the gap worsens both the short's
    // closing equity and the new long's cost. The entry must fill and trim.
    CloseFirstProbe gap(numbers, numbers.gap_capital);
    execute(gap, numbers, numbers.gap_open);
    CHECK(gap.signal_equity + 1e-9 >= money_round(
        gap.frozen_qty * gap.signal_price));
    CHECK(gap.fill_position > 0.0);
    CHECK(gap.settled_position > 0.0);
    CHECK(gap.settled_position < gap.frozen_qty);
    CHECK(gap.margin_rows > 0);
}

void check(const Numbers& numbers) {
    six_pinned_capitals(numbers);
    rule5_is_ordering_specific(numbers);
    short_direction_and_fill_gap_controls(numbers);
}
} // namespace

int main() {
    check(made_up);
#if PF_MORE_NUMBERS
    check(more_numbers);
#endif
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef PineStrategyHost
