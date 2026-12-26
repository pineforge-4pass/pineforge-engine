#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

// The margin calls of a short in whole shares, as on TradingView: they come
// before the script's state at the bar's close. So does the stop of a bracket
// that is revived behind a reversal which the opening declines.
//
// The prices are made up. 400 shares go short at 25.00 with 10010.
//   Bar 1, high 25.15: equity 9950, needed 10060. The 110 that are missing buy
//   4.37 shares, cut to 4, and the call takes four times as many: 16.
//   Bar 2 opens at 25.30, above the close of 25.15 at which the reversal was
//   sized, so the reversal is declined and the short stays. High 25.65: equity
//   9758, needed 9849.60. 91.60 buy 3.57 shares, cut to 3: the call takes 12,
//   and the revived stop takes the other 372 at the same high.
// With 11010 the money suffices at both highs, and there is no call. A single
// share is called as soon as twice the price exceeds its entry and the capital.
// Timestamps and distances are made up as well; no strategy of the corpus runs
// here.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;
namespace {
constexpr double qnan = std::numeric_limits<double>::quiet_NaN();
int passed = 0, failed = 0;
#define CHECK(x) do { if (x) ++passed; else { ++failed; std::printf("FAIL %d %s\n", __LINE__, #x); } } while (0)
bool near(double a, double b) { return std::abs(a - b) < 1e-7; }

enum class Mode { OPENING_HALF, CARRIED_HALF, DYNAMIC, EXPLICIT, UNIT };
class IntegerScript : public pineforge::source::PineStrategyHost {
public:
    Mode mode;
    double opening_view = qnan, carried_view = qnan, carried_average = qnan;
    double carried_balance = qnan;
    std::size_t carried_closed = 0;
    explicit IntegerScript(Mode value, double capital = 10010.0)
        : mode(value) {
        initial_capital_ = capital;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        qty_step_ = 1.0;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1.0;
        margin_short_ = 100.0;
        margin_long_ = mode == Mode::UNIT ? 50.0 : 100.0;
        pyramiding_ = 0;
    }
    void reverse(double distance) {
        const auto position = physical_position();
        const double average = position.signed_units == 0.0
            ? qnan : position.average_price;
        strategy_entry("L", true);
        if (mode == Mode::EXPLICIT && pine_bar_index() == 2) {
            strategy_exit("XL", "L", 25.90, 25.40);
        } else {
            strategy_exit("XL", "L", average + 2.0 * distance, average - distance);
        }
        strategy_exit("XS", "S", average - 2.0 * distance, average + distance);
        strategy_close("S");
    }
    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("S", false, qnan, qnan, mode == Mode::UNIT ? 1.0 : 400.0);
        if (index == 1) {
            opening_view = physical_position().signed_units;
            if (mode == Mode::OPENING_HALF) strategy_close("S", "half", std::floor(-opening_view / 2.0));
            if (mode == Mode::DYNAMIC || mode == Mode::EXPLICIT) reverse(0.10);
        }
        if (index == 2) {
            const auto position = physical_position();
            carried_view = position.signed_units;
            carried_average = carried_view == 0.0 ? qnan : position.average_price;
            carried_balance = current_equity();
            carried_closed = static_cast<std::size_t>(trade_count());
            if (mode == Mode::CARRIED_HALF) strategy_close("S", "half", std::floor(-carried_view / 2.0));
            if (mode == Mode::DYNAMIC || mode == Mode::EXPLICIT)
                reverse(0.12);
            if (mode == Mode::UNIT) strategy_entry("Observer", true, qnan, qnan, 1.0);
        }
        // The EXPLICIT child must survive on its original incarnation;
        // reissuing it here would mask a lost pending-parent bracket.
        if (physical_position().signed_units > 0.0 && index >= 3 && mode == Mode::DYNAMIC) {
            strategy_exit("XL", "L", 25.90, 25.40);
        }
        if (index == 5) strategy_close_all();
    }
    Trade row(int index) const { return get_trade(index); }
};

const std::vector<Bar> bars = {
    {25.05, 25.05, 24.98, 25.00, 1, 1000},
    {25.00, 25.15, 24.95, 25.15, 1, 2000}, // in at the open; a call at the high
    {25.30, 25.65, 25.28, 25.60, 1, 3000}, // the reversal is declined; a call at the high
    {25.60, 25.75, 25.60, 25.70, 1, 4000}, // a long at the open
    {25.70, 25.80, 25.65, 25.75, 1, 5000},
    {25.75, 25.95, 25.75, 25.85, 1, 6000}, // reaches the long's limit
    {25.80, 25.80, 25.80, 25.80, 1, 7000},
};

// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are
// made up.

void test_revival_precedes_replacement_script() {
    for (Mode mode : {Mode::DYNAMIC, Mode::EXPLICIT}) {
        IntegerScript engine(mode);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(near(engine.opening_view, -384.0));
        CHECK(near(engine.carried_view, 0.0));
        CHECK(std::isnan(engine.carried_average));
        CHECK(near(engine.carried_balance, 9758.0));
        CHECK(engine.carried_closed == 3);
        CHECK(engine.trade_count() == 4);
        if (engine.trade_count() != 4) continue;
        CHECK(engine.row(0).exit_id == "Close position order");
        CHECK(near(engine.row(0).qty, 16.0));
        CHECK(near(engine.row(0).exit_price, 25.15));
        CHECK(engine.row(1).exit_id == "Close position order");
        CHECK(near(engine.row(1).qty, 12.0));
        CHECK(engine.row(1).exit_time == 3000);
        CHECK(near(engine.row(1).exit_price, 25.65));
        CHECK(engine.row(2).exit_id == "XS");
        CHECK(near(engine.row(2).qty, 372.0));
        CHECK(engine.row(2).exit_time == 3000);
        CHECK(near(engine.row(2).exit_price, 25.65));
        CHECK(engine.row(3).entry_time == 4000);
        CHECK(near(engine.row(3).qty, 381.0));
        CHECK(near(engine.row(3).entry_price, 25.60));
        CHECK(engine.row(3).exit_id == "XL");
        CHECK(engine.row(3).exit_time == 6000);
        CHECK(near(engine.row(3).exit_price, 25.90));
    }
}

void test_partial_state_and_funded_control() {
    for (Mode mode : {Mode::OPENING_HALF, Mode::CARRIED_HALF}) {
        IntegerScript engine(mode);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(near(engine.opening_view, -384.0));
        CHECK(engine.trade_count() == (mode == Mode::OPENING_HALF ? 3 : 4));
        if (mode == Mode::CARRIED_HALF) CHECK(near(engine.carried_view, -372.0));
        bool found_half = false;
        for (int index = 0; index < engine.trade_count(); ++index) {
            const auto& trade = engine.row(index);
            if (trade.exit_comment != "half") continue;
            found_half = true;
            CHECK(near(trade.qty, mode == Mode::OPENING_HALF ? 192.0 : 186.0));
        }
        CHECK(found_half);
    }
    IntegerScript funded(Mode::DYNAMIC, 11010.0);
    funded.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(funded.opening_view, -400.0));
    CHECK(near(funded.carried_view, -400.0));
    CHECK(funded.carried_closed == 0);
    CHECK(funded.trade_count() == 2);
    if (funded.trade_count() != 2) return;
    CHECK(funded.row(0).exit_time == 4000);
    CHECK(near(funded.row(0).qty, 400.0));
    CHECK(funded.row(1).entry_time == 4000);
    CHECK(funded.row(1).exit_time == 4000);
    CHECK(funded.row(1).exit_id == "XL");
    CHECK(near(funded.row(1).qty, 420.0));
}

// Called at bar 1's high, at bar 2's open and at bar 2's high.
void test_one_unit_adverse_high() {
    for (double capital : {25.10, 25.45, 25.80}) {
        IntegerScript engine(Mode::UNIT, capital);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(near(engine.opening_view, capital == 25.10 ? 0.0 : -1.0));
        CHECK(near(engine.carried_view, 0.0));
        CHECK(engine.carried_closed == 1);
        CHECK(engine.trade_count() == 2);
        if (engine.trade_count() != 2) continue;
        CHECK(engine.row(0).exit_id == "Close position order");
        CHECK(near(engine.row(0).qty, 1.0));
        CHECK(engine.row(0).exit_time == (capital == 25.10 ? 2000 : 3000));
        CHECK(near(engine.row(0).exit_price,
                   capital == 25.10 ? 25.15 : (capital == 25.45 ? 25.30 : 25.65)));
    }
}
}

int main() {
    test_revival_precedes_replacement_script();
    test_partial_state_and_funded_control();
    test_one_unit_adverse_high();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
