#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

// As on TradingView, a full opening-bar short liquidation is visible to the
// close-time script; a replacement may receive its own explicit bracket.
// Timestamps, quantities, prices and exit distances are made up.
//
// 0.20001 go short at the open of 40000 with 8000.70.
//   High 40001.50: 0.30003 is missing, less than one step's worth, so the call
//   takes one whole unit, which is all of it.
//   The next 0.20013 fill at 39975. High 39985: 3.799365 are missing, 9.5 steps,
//   cut to 9, times four: the call takes 0.00036, and the bracket the rest.
// With 8000.49 the first high lacks 1.28 steps: cut to 1, times four, 0.00004.
// The carried short has two such calls before the one that takes all of it.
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

enum class Mode { DYNAMIC, EXPLICIT_BRACKET, DIFFERENT_ID, EXPLICIT_QTY, FIXED, PARTIAL_CLOSE };
class ScriptView : public pineforge::source::PineStrategyHost {
public:
    Mode mode;
    double visible_first = qnan, visible_second = qnan;
    double first_equity = qnan;
    std::size_t first_closed = 0;
    ScriptView(Mode value, double capital = 8000.70) : mode(value) {
        initial_capital_ = capital;
        default_qty_type_ = mode == Mode::FIXED ? QtyType::FIXED : QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = mode == Mode::FIXED ? 0.20001 : 100.0;
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
    }
    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 1) {
            visible_first = physical_position().signed_units;
            first_equity = current_equity();
            first_closed = static_cast<std::size_t>(trade_count());
        }
        if (index == 2) visible_second = physical_position().signed_units;
        if (index == 0 || (index == 1 && mode != Mode::PARTIAL_CLOSE)) {
            const std::string id = mode == Mode::DIFFERENT_ID && index == 0 ? "First" : "Short";
            const double qty = mode == Mode::EXPLICIT_QTY ? (index == 0 ? 0.20001 : 0.20013) : qnan;
            strategy_entry(id, false, qnan, qnan, qty);
        }
        if (mode == Mode::EXPLICIT_BRACKET) {
            if (index == 1) strategy_exit("Short Exit", "Short", 39900.0, 40100.0);
        } else {
            const auto position = physical_position();
            const double average = position.signed_units == 0.0 ? qnan : position.average_price;
            // The first one puts the limit between two ticks, 39900.004: it stands on 39900.
            const double distance = index <= 1 ? 49.998 : 30.0;
            strategy_exit("Short Exit", "Short", average - 2 * distance, average + distance);
        }
        if (index == 1 && mode == Mode::PARTIAL_CLOSE) {
            strategy_close("Short", "half", qnan, 50.0);
        }
        if (index == 3) strategy_close_all();
    }
    std::vector<Trade> rows() const {
        std::vector<Trade> result;
        for (int index = 0; index < trade_count(); ++index) result.push_back(get_trade(index));
        return result;
    }
};

const std::vector<Bar> bars = {
    {40000.00, 40000.00, 40000.00, 40000.00, 1, 1000},
    {40000.00, 40001.50, 39950.00, 39975.00, 1, 2000},
    {39975.00, 39985.00, 39880.00, 39920.00, 1, 3000},
    {39920.00, 40050.00, 39919.00, 40030.00, 1, 4000},
    {40030.00, 40040.00, 39990.00, 40000.00, 1, 5000},
};

// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are
// made up.

void test_full_liquidation_and_replacement() {
    for (Mode mode : {Mode::DYNAMIC, Mode::DIFFERENT_ID, Mode::EXPLICIT_QTY}) {
        ScriptView engine(mode);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(near(engine.visible_first, 0.0));
        CHECK(engine.first_closed == 1);
        CHECK(near(engine.first_equity, 8000.70 - 0.300015));
        CHECK(near(engine.visible_second, -0.19977));
        CHECK(engine.rows().size() == 3);
        if (engine.rows().size() != 3) continue;
        CHECK(engine.rows()[0].exit_time == 2000);
        CHECK(engine.rows()[0].exit_id == "Close position order");
        CHECK(near(engine.rows()[0].qty, 0.20001));
        CHECK(near(engine.rows()[0].exit_price, 40001.50));
        CHECK(engine.rows()[1].exit_time == 3000);
        CHECK(engine.rows()[1].exit_id == "Close position order");
        CHECK(near(engine.rows()[1].qty, 0.00036));
        CHECK(engine.rows()[2].exit_time == 4000);
        CHECK(engine.rows()[2].exit_id == "Short Exit");
        CHECK(near(engine.rows()[2].qty, 0.19977));
        CHECK(near(engine.rows()[2].exit_price, 40005.0));
    }
}

void test_explicit_bracket_survives() {
    ScriptView engine(Mode::EXPLICIT_BRACKET);
    engine.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(engine.visible_first, 0.0));
    CHECK(engine.rows().size() == 3);
    if (engine.rows().size() != 3) return;
    CHECK(engine.rows()[2].exit_time == 3000);
    CHECK(engine.rows()[2].exit_id == "Short Exit");
    CHECK(near(engine.rows()[2].exit_price, 39900.0));
    CHECK(near(engine.rows()[2].qty, 0.19977));
}

void test_partial_and_funded() {
    ScriptView partial(Mode::DYNAMIC, 8000.49);
    partial.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(partial.visible_first, -0.19997));
    CHECK(partial.first_closed == 1);
    CHECK(partial.rows().size() == 2);
    if (partial.rows().size() == 2) {
        CHECK(partial.rows()[0].exit_id == "Close position order");
        CHECK(near(partial.rows()[0].qty, 0.00004));
        CHECK(near(partial.rows()[1].qty, 0.19997));
        CHECK(partial.rows()[1].exit_time == 3000);
    }
    ScriptView funded(Mode::FIXED, 8100.0);
    funded.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(funded.visible_first, -0.20001));
    CHECK(funded.first_closed == 0);
    CHECK(funded.rows().size() == 1);
    if (funded.rows().size() == 1) {
        CHECK(funded.rows()[0].exit_id == "Short Exit");
        CHECK(near(funded.rows()[0].qty, 0.20001));
        CHECK(funded.rows()[0].exit_time == 3000);
    }
}

void test_partial_close_reads_reduced_quantity() {
    ScriptView engine(Mode::PARTIAL_CLOSE, 8000.49);
    engine.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(engine.visible_first, -0.19997));
    CHECK(engine.rows().size() == 3);
    if (engine.rows().size() != 3) return;
    CHECK(engine.rows()[0].exit_id == "Close position order");
    CHECK(near(engine.rows()[0].qty, 0.00004));
    CHECK(engine.rows()[1].exit_comment == "half");
    CHECK(near(engine.rows()[1].qty, 0.09998));
    CHECK(near(engine.rows()[1].exit_price, 39975.0));
    CHECK(engine.rows()[2].exit_id == "Short Exit");
    CHECK(near(engine.rows()[2].qty, 0.09999));
    CHECK(near(engine.rows()[2].exit_price, 39900.0));
}

class CarriedView : public pineforge::source::PineStrategyHost {
public:
    bool resting_bracket, partial_close;
    double carried_partial_view = qnan, full_close_view = qnan;
    bool old_bracket_at_full_close = false;
    CarriedView(bool resting, bool partial) : resting_bracket(resting), partial_close(partial) {
        initial_capital_ = 10001.0;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
    }
    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("Short", false, qnan, qnan, 0.25);
        if (index == 2) carried_partial_view = physical_position().signed_units;
        if (index == 3) {
            full_close_view = physical_position().signed_units;
            old_bracket_at_full_close = pending_order_count() > 0;
        }
        if (resting_bracket && physical_position().signed_units < 0.0) {
            strategy_exit("Short Exit", "Short", 39000.0, 41000.0);
        }
        if (partial_close && index == 2) strategy_close("Short", "part", qnan, 10.0);
        if (index == 3 && physical_position().signed_units == 0.0) {
            strategy_entry("Long", true);
            strategy_exit("Long Exit", "Long", 41000.0, 39990.0);
        }
        if (index == 5) strategy_close_all();
    }
    std::vector<Trade> rows() const {
        std::vector<Trade> result;
        for (int index = 0; index < trade_count(); ++index) result.push_back(get_trade(index));
        return result;
    }
};

void test_carried_liquidation_script_state() {
    // 0.25 short at 40000 with 10001. The highs lack 2.5 steps, 14.5 steps and
    // less than one: calls of 0.00008 and 0.00056, and then all that is left.
    const std::vector<Bar> carry_bars = {
        {40000.00, 40000.00, 40000.00, 40000.00, 1, 1000},
        {40000.00, 40004.00, 39997.00, 40002.00, 1, 2000},
        {40002.00, 40020.00, 39999.00, 40010.00, 1, 3000},
        {40030.00, 40054.00, 40010.00, 40045.00, 1, 4000},
        {40045.00, 40060.00, 40015.00, 40020.00, 1, 5000},
        {40020.00, 40021.00, 39980.00, 39990.00, 1, 6000},
        {40000.00, 40000.00, 40000.00, 40000.00, 1, 7000},
    };
    for (bool resting : {false, true}) {
        CarriedView engine(resting, false);
        engine.run(carry_bars.data(), static_cast<int>(carry_bars.size()));
        CHECK(near(engine.carried_partial_view, -0.24936));
        CHECK(near(engine.full_close_view, 0.0));
        CHECK(!engine.old_bracket_at_full_close);
        CHECK(engine.rows().size() == 4);
        if (engine.rows().size() != 4) continue;
        CHECK(near(engine.rows()[0].qty, 0.00008));
        CHECK(near(engine.rows()[1].qty, 0.00056));
        CHECK(engine.rows()[2].exit_id == "Close position order");
        CHECK(engine.rows()[2].exit_time == 4000);
        CHECK(near(engine.rows()[2].qty, 0.24936));
        CHECK(near(engine.rows()[2].exit_price, 40054.0));
        CHECK(engine.rows()[3].entry_time == 5000);
        CHECK(engine.rows()[3].exit_id == "Long Exit");
        CHECK(near(engine.rows()[3].qty, 0.2494));
        CHECK(near(engine.rows()[3].entry_price, 40045.0));
        CHECK(near(engine.rows()[3].exit_price, 39990.0));
    }
    auto partial_bars = carry_bars;
    partial_bars[3] = {40005.0, 40015.0, 39995.0, 40000.0, 1, 4000};
    CarriedView partial(true, true);
    partial.run(partial_bars.data(), static_cast<int>(partial_bars.size()));
    CHECK(near(partial.carried_partial_view, -0.24936));
    CHECK(partial.rows().size() == 4);
    if (partial.rows().size() == 4) {
        CHECK(partial.rows()[2].exit_comment == "part");
        CHECK(near(partial.rows()[2].qty, 0.02493));
        CHECK(near(partial.rows()[2].exit_price, 40005.0));
        CHECK(near(partial.rows()[3].qty, 0.22443));
    }
}

}
int main() {
    test_full_liquidation_and_replacement();
    test_explicit_bracket_survives();
    test_partial_and_funded();
    test_partial_close_reads_reduced_quantity();
    test_carried_liquidation_script_state();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
