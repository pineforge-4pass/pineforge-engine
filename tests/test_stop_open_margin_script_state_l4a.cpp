#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

// As on TradingView, a pure STOP filled at the opening point exposes its
// completed margin event to the script; an unhit pending entry survives.
// Timestamps, quantities and prices are made up.
//
// A sell stop at 40005 fills at the open of 40000: 0.2 with 8001.1.
//   High 40003: equity 8000.5, needed 8000.6. Only 0.1 is missing, less than one
//   step's worth, so the call takes one whole unit, which is all of it.
//   The next 0.19998 fill at the open of 39900. High 40012.20: 23.577512 are
//   missing, 58.9 steps, cut to 58, times four: the call takes 0.00232.
// One step less at the first open, 0.19999, has enough at 40003 and is called for
// 8.4 steps, cut to 8, times four, at 40012.20. With 24403.15 the first stop
// sells 0.61, and 1.27 steps are missing at 40003: the call takes 0.00004.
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
bool near(double a, double b) { return std::abs(a - b) < 1e-8; }

const std::vector<Bar> bars = {
    {40050.0, 40060.0, 40000.0, 40000.0, 1, 1000},
    {40000.0, 40003.0, 39900.0, 39910.0, 1, 2000},
    {39900.0, 40012.2, 39890.0, 39950.0, 1, 3000},
    {39950.0, 39990.0, 39930.0, 39940.0, 1, 4000},
    {39940.0, 40020.0, 39935.0, 39980.0, 1, 5000},
    {39980.0, 40060.0, 39960.0, 40050.0, 1, 6000},
};

class StopBook : public pineforge::source::PineStrategyHost {
public:
    bool opposite, half_close, smaller, carried_half;
    double first_view = qnan;
    double carried_view = qnan;
    std::size_t first_closed = 0;
    StopBook(bool other = true, double capital = 8001.1,
             bool half = false, bool less = false, bool carry = false)
        : opposite(other), half_close(half), smaller(less), carried_half(carry) {
        initial_capital_ = capital;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100;
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1;
        commission_value_ = 0;
        slippage_ = 0;
        pyramiding_ = 0;
    }
    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 1) {
            first_view = physical_position().signed_units;
            first_closed = static_cast<std::size_t>(trade_count());
        }
        if (index == 2) carried_view = physical_position().signed_units;
        if (index <= 1 && physical_position().signed_units == 0) {
            if (opposite) strategy_entry("Long", true, qnan, 41000.0, live_current_equity() / 41000.0);
            const double quantity = smaller ? 0.19999 : live_current_equity() / 40005.0;
            strategy_entry("Short", false, qnan, 40005.0, quantity);
        }
        if (physical_position().signed_units < 0) {
            strategy_exit("Exit Short", "Short", qnan, 41000.0);
            strategy_cancel("Long");
        }
        if (physical_position().signed_units > 0) {
            strategy_exit("Exit Long", "Long", qnan, 40005.0);
            strategy_cancel("Short");
        }
        if (half_close && index == 1) strategy_close("Short", "half", qnan, 50.0);
        if (carried_half && index == 2) strategy_close("Short", "carry half", qnan, 50.0);
        if (index == 4) strategy_close_all();
    }
    std::vector<Trade> rows() const {
        std::vector<Trade> result;
        for (int index = 0; index < trade_count(); ++index) result.push_back(get_trade(index));
        return result;
    }
};

// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are
// made up.

void test_full_stop_liquidation_and_replacement() {
    for (bool opposite : {false, true}) {
        StopBook engine(opposite);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(near(engine.first_view, 0));
        CHECK(engine.first_closed == 1);
        CHECK(engine.rows().size() == 3);
        if (engine.rows().size() != 3) continue;
        CHECK(engine.rows()[0].exit_id == "Close position order");
        CHECK(engine.rows()[0].exit_time == 2000);
        CHECK(near(engine.rows()[0].qty, 0.2));
        CHECK(near(engine.rows()[0].exit_price, 40003.0));
        CHECK(engine.rows()[1].entry_time == 3000);
        CHECK(engine.rows()[1].exit_id == "Close position order");
        CHECK(near(engine.rows()[1].qty, 0.00232));
        CHECK(near(engine.rows()[1].entry_price, 39900.0));
        CHECK(engine.rows()[2].exit_time == 6000);
        CHECK(near(engine.rows()[2].qty, 0.19766));
        CHECK(near(engine.rows()[2].exit_price, 39980.0));
    }
}

void test_partial_and_no_opening_event() {
    StopBook partial(true, 24403.15, true);
    partial.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(partial.first_view, -0.60996));
    CHECK(partial.first_closed == 1);
    CHECK(partial.rows().size() == 3);
    if (partial.rows().size() == 3) {
        CHECK(partial.rows()[0].exit_id == "Close position order");
        CHECK(near(partial.rows()[0].qty, 0.00004));
        CHECK(partial.rows()[1].exit_comment == "half");
        CHECK(near(partial.rows()[1].qty, 0.30498));
        CHECK(near(partial.rows()[2].qty, 0.30498));
    }
    StopBook funded(true, 8001.1, false, true);
    funded.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(funded.first_view, -0.19999));
    CHECK(funded.first_closed == 0);
    CHECK(funded.rows().size() == 2);
    if (funded.rows().size() == 2) {
        CHECK(funded.rows()[0].exit_time == 3000);
        CHECK(near(funded.rows()[0].qty, 0.00032));
        CHECK(near(funded.rows()[1].qty, 0.19967));
    }
    // The script on the carried bar reads -0.19967 before the 50% close; that
    // closes 0.09983 and retains 0.09984. The original STOP's open provenance
    // remains attached to the same physical lot across this partial.
    StopBook carried(true, 8001.1, false, true, true);
    carried.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(carried.carried_view, -0.19967));
    CHECK(carried.rows().size() == 3);
    if (carried.rows().size() == 3) {
        CHECK(carried.rows()[0].exit_time == 3000);
        CHECK(near(carried.rows()[0].qty, 0.00032));
        CHECK(carried.rows()[1].exit_time == 4000);
        CHECK(carried.rows()[1].exit_comment == "carry half");
        CHECK(near(carried.rows()[1].qty, 0.09983));
        CHECK(near(carried.rows()[2].qty, 0.09984));
    }
}

class PathAndLifetime : public pineforge::source::PineStrategyHost {
public:
    bool preserve;
    double first_view = qnan;
    PathAndLifetime(bool keep) : preserve(keep) {
        initial_capital_ = 8001.1;
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1;
        commission_value_ = 0;
        slippage_ = 0;
        pyramiding_ = 0;
    }
    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            if (preserve) strategy_entry("Long", true, qnan, 41000.0, 0.01);
            strategy_entry("Short", false, qnan, preserve ? 40005.0 : 39990.0, 0.2);
        }
        if (index == 1) {
            first_view = physical_position().signed_units;
            if (!preserve) strategy_close_all();
        }
        if (preserve && physical_position().signed_units > 0) strategy_close_all();
    }
    std::vector<Trade> rows() const {
        std::vector<Trade> result;
        for (int index = 0; index < trade_count(); ++index) result.push_back(get_trade(index));
        return result;
    }
};

void test_prior_high_and_pending_entry_lifetime() {
    // Filled at 39990 on the way down from the high. Had that high of 40003 still
    // counted, 2.1 would have been missing.
    PathAndLifetime path(false);
    path.run(bars.data(), 3);
    CHECK(near(path.first_view, -0.2));
    CHECK(path.rows().size() == 1);
    if (path.rows().size() == 1) {
        CHECK(path.rows()[0].entry_time == 2000);
        CHECK(near(path.rows()[0].entry_price, 39990.0));
        CHECK(near(path.rows()[0].qty, 0.2));
        CHECK(path.rows()[0].exit_time == 3000);
    }
    std::vector<Bar> later = {bars[0], bars[1],
        {40950.0, 41010.0, 40940.0, 40990.0, 1, 3000},
        {40900.0, 40950.0, 40850.0, 40880.0, 1, 4000}};
    PathAndLifetime keep(true);
    keep.run(later.data(), static_cast<int>(later.size()));
    CHECK(near(keep.first_view, 0));
    CHECK(keep.rows().size() == 2);
    if (keep.rows().size() == 2) {
        CHECK(keep.rows()[0].exit_id == "Close position order");
        CHECK(keep.rows()[1].is_long);
        CHECK(keep.rows()[1].entry_time == 3000);
        CHECK(near(keep.rows()[1].entry_price, 41000.0));
        CHECK(near(keep.rows()[1].qty, 0.01));
    }
}

}
int main() {
    test_full_stop_liquidation_and_replacement();
    test_partial_and_no_opening_event();
    test_prior_high_and_pending_entry_lifetime();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
