#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"
// A carried short that was sized by the whole equity. Its margin calls come on
// the bar's path, before the script calculates, whatever the script holds beside
// it. The prices and the capital are made up.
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

enum class Action { DEFAULT_REVERSE, SMALL_REVERSE, HALF, HOLD };
enum class ExitShape { ABSOLUTE_TRAIL, RELATIVE_TRAIL, NONE, PARTIAL_TRAIL, PRICED };

// 833333.33 go short at 1.20000. The highs of the second and of the fourth bar bring
// a margin call, that of the third one doesn't. No later low lies below the entry.
//   1.20060: 999.995698 are missing, 83291.33 steps at that price, so 4 * 83291 go.
//   1.20330: of 830001.69 units 1482.037861 are missing, 123164.45 steps.
// At the fourth close 997919.055843 are left, which buy 829870.31 units.
// expectation corrected: the sizes and prices of the old bars -> those below,
// because the prices are made up.
const std::vector<Bar> bars = {
    {1.19950, 1.20020, 1.19930, 1.20000, 1, 1000},
    {1.20000, 1.20060, 1.20000, 1.20050, 1, 2000},
    {1.20060, 1.20200, 1.20040, 1.20180, 1, 3000},
    {1.20180, 1.20330, 1.20150, 1.20250, 1, 4000},
    {1.20250, 1.20300, 1.20150, 1.20200, 1, 5000},
    {1.20200, 1.20250, 1.20100, 1.20150, 1, 6000},
    {1.20150, 1.20220, 1.20110, 1.20180, 1, 7000},
};

class RoundedShort : public pineforge::source::PineStrategyHost {
public:
    Action action;
    ExitShape exit_shape;
    bool funded;
    bool competing = false;
    double first_view = qnan, boundary_view = qnan, boundary_equity = qnan;
    double after_action_view = qnan;
    std::size_t boundary_closed = 0;
    RoundedShort(Action a, ExitShape e = ExitShape::ABSOLUTE_TRAIL, bool extra_cash = false)
        : action(a), exit_shape(e), funded(extra_cash) {
        initial_capital_ = 1000000.0003 + (funded ? 10000.0 : 0.0);
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        qty_step_ = 0.01;
        syminfo_mintick_ = 0.00001;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar& bar) override {
        if (bar_index_ == 0) {
            strategy_entry("S", false, qnan, qnan, funded ? 833333.33 : qnan);
            if (competing) strategy_entry("Parked", true, 0.50, qnan, 1.0);
        }
        if (bar_index_ == 1) first_view = signed_position_size();
        if (bar_index_ == 3) {
            boundary_view = signed_position_size();
            boundary_equity = current_equity() + open_profit(bar.close);
            boundary_closed = trades_.size();
            if (action == Action::DEFAULT_REVERSE) strategy_entry("L", true);
            if (action == Action::SMALL_REVERSE) strategy_entry("L", true, qnan, qnan, 1.0);
            if (action == Action::HALF) strategy_close("S", "half", qnan, 50.0);
        }
        if (exit_shape == ExitShape::ABSOLUTE_TRAIL || exit_shape == ExitShape::PARTIAL_TRAIL) {
            strategy_exit("SX", "S", qnan, qnan, qnan, 1.0, 1.10,
                          exit_shape == ExitShape::PARTIAL_TRAIL ? 50.0 : 100.0);
        } else if (exit_shape == ExitShape::RELATIVE_TRAIL) {
            strategy_exit("SX", "S", qnan, qnan, 0.001, 0.001);
        } else if (exit_shape == ExitShape::PRICED) {
            strategy_exit("SX", "S", qnan, 1.30);
        }
        if (bar_index_ == 4) after_action_view = signed_position_size();
        if (bar_index_ == 6) strategy_close_all();
    }
    const TradeLedger& rows() const { return trades_; }
};

void test_margin_is_visible_before_script_actions() {
    for (ExitShape shape : {ExitShape::ABSOLUTE_TRAIL, ExitShape::RELATIVE_TRAIL}) {
        for (Action action : {Action::DEFAULT_REVERSE, Action::SMALL_REVERSE, Action::HALF, Action::HOLD}) {
            RoundedShort engine(action, shape);
            engine.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(near(engine.first_view, -830001.69));
            CHECK(near(engine.boundary_view, -825075.13));
            CHECK(near(engine.boundary_equity, 997919.055843));
            CHECK(engine.boundary_closed == 2);
            CHECK(engine.rows().size() == (action == Action::HOLD ? 3u : 4u));
            if (engine.rows().size() < 3) continue;
            CHECK(engine.rows()[0].exit_id == "Close position order");
            CHECK(engine.rows()[0].exit_time == 2000);
            CHECK(near(engine.rows()[0].qty, 3331.64));
            CHECK(near(engine.rows()[0].exit_price, 1.20060));
            CHECK(engine.rows()[1].exit_id == "Close position order");
            CHECK(engine.rows()[1].exit_time == 4000);
            CHECK(near(engine.rows()[1].qty, 4926.56));
            CHECK(near(engine.rows()[1].exit_price, 1.20330));
            if (action == Action::DEFAULT_REVERSE || action == Action::SMALL_REVERSE) {
                CHECK(engine.rows()[2].exit_time == 4000);
                CHECK(near(engine.rows()[2].qty, 825075.13));
                CHECK(near(engine.rows()[2].exit_price, 1.20250));
                CHECK(near(engine.after_action_view, action == Action::DEFAULT_REVERSE ? 829870.31 : 1.0));
            } else if (action == Action::HALF) {
                CHECK(near(engine.rows()[2].qty, 412537.56));
                CHECK(near(engine.after_action_view, -412537.57));
            } else {
                CHECK(near(engine.after_action_view, -825075.13));
            }
        }
    }
}

void test_funded_control_does_not_create_margin() {
    RoundedShort engine(Action::DEFAULT_REVERSE, ExitShape::ABSOLUTE_TRAIL, true);
    engine.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(engine.boundary_view, -833333.33));
    CHECK(near(engine.boundary_equity, 1007916.666975));
    CHECK(engine.boundary_closed == 0);
    CHECK(engine.rows().size() == 2);
    CHECK(near(engine.after_action_view, 838184.33));
}

// Every other order shape, and a competing pending entry, sees the margin
// before the script as the trailing exits do: TradingView takes a carried
// short's calls on the bar's path before the script runs, whatever the book
// holds. Put off until after the script, it would read -833333.33 and
// -830001.69 here.
void test_other_order_shapes_see_the_margin_before_the_script() {
    for (ExitShape shape : {ExitShape::NONE, ExitShape::PARTIAL_TRAIL, ExitShape::PRICED}) {
        RoundedShort engine(Action::HOLD, shape);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(near(engine.first_view, -830001.69));
        CHECK(near(engine.boundary_view, -825075.13));
        CHECK(engine.boundary_closed == 2);
        CHECK(engine.rows().size() == 3);
    }
    RoundedShort competing(Action::HOLD);
    competing.competing = true;
    competing.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(competing.boundary_view, -825075.13));
    CHECK(competing.boundary_closed == 2);
}

class ExcursionShort : public pineforge::source::PineStrategyHost {
public:
    ExcursionShort() {
        initial_capital_ = 1000000.25;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("S", false);
        strategy_exit("SX", "S", qnan, qnan, qnan, 1.0, 40000.0);
        if (bar_index_ == 2) strategy_close_all();
    }
    const TradeLedger& rows() const { return trades_; }
};

void test_margin_excursion_samples_only_the_traversed_prefix() {
    // 20 go short at 50000. The second bar's low precedes its adverse high, where
    // 59999.75 are missing, 1.165044 units at 51500, and four times 1.16504 go. The
    // low counts for that slice and for the survivor. An early terminal close
    // isolates the slice.
    // expectation corrected: the sizes and prices of the old bars -> those below,
    // because the prices are made up.
    const std::vector<Bar> low_first = {
        {49800.00, 50100.00, 49700.00, 50000.00, 1, 1000},
        {50000.00, 51500.00, 49900.00, 51000.00, 1, 2000},
        {51000.00, 51200.00, 50400.00, 50600.00, 1, 3000},
    };
    ExcursionShort engine;
    engine.run(low_first.data(), static_cast<int>(low_first.size()));
    CHECK(engine.rows().size() == 2);
    if (engine.rows().size() == 2) {
        const auto& margin = engine.rows()[0];
        CHECK(margin.exit_id == "Close position order");
        CHECK(margin.exit_time == 2000);
        CHECK(near(margin.qty, 4.66016));
        CHECK(near(margin.exit_price, 51500.0));
        CHECK(near(margin.max_runup, 4.66016 * 100.0));
        CHECK(near(engine.rows()[1].max_runup, 15.33984 * 100.0));
    }
    // Reverse the waypoint order: the favorable low comes AFTER liquidation.
    // It belongs to the survivor, never to the already-closed margin slice.
    const std::vector<Bar> high_first = {
        low_first[0],
        {50000.0, 50500.0, 48500.0, 50000.0, 1, 2000},
        {50000.0, 50100.0, 49900.0, 50000.0, 1, 3000},
    };
    ExcursionShort later_low;
    later_low.run(high_first.data(), static_cast<int>(high_first.size()));
    CHECK(later_low.rows().size() == 2);
    if (later_low.rows().size() == 2) {
        CHECK(later_low.rows()[0].exit_id == "Close position order");
        CHECK(near(later_low.rows()[0].exit_price, 50500.0));
        CHECK(near(later_low.rows()[0].max_runup, 0.0));
        CHECK(later_low.rows()[1].max_runup > 0.0);
    }
}
} // namespace

int main() {
    test_margin_is_visible_before_script_actions();
    test_funded_control_does_not_create_margin();
    test_other_order_shapes_see_the_margin_before_the_script();
    test_margin_excursion_samples_only_the_traversed_prefix();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
