#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

#define pending_orders_ source_pending_view()

// A carried short's completed adverse-path liquidation is visible to the
// process_orders_on_close script, before a close or reversal sizes its order,
// as on TradingView. Timestamps, quantities and prices are made up.
//
// 10 are short at 40000 with 401000.
//   Bar 1, high 40100: equity 400000, needed 401000. The 1000 that are missing
//   buy 0.0249377, cut to 0.02493, times four: the call takes 0.09972.
//   Bar 2, high 40300: 961.34 are missing for 9.90028. They buy 0.0238546, cut
//   to 0.02385, times four: 0.0954. 9.80488 are left.
// Nothing is missing at either close, so what the script reads there comes
// from the high.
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

enum class Action { HOLD, REVERSE, HALF };
class CarriedShort : public pineforge::source::PineStrategyHost {
public:
    Action action;
    bool trail = false;
    bool parked_entry = false;
    double first_view = qnan, second_view = qnan, final_view = qnan;
    std::size_t second_closed = 0;
    explicit CarriedShort(Action value, double capital = 401000.0, double price_scale = 1.0)
        : action(value) {
        initial_capital_ = capital * price_scale;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1.0;
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01 * price_scale;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("S", false, qnan, qnan, 10.0);
        if (bar_index_ == 1) first_view = signed_position_size();
        if (bar_index_ == 2) {
            second_view = signed_position_size();
            second_closed = trades_.size();
            if (action == Action::REVERSE) strategy_entry("L", true, qnan, qnan, 2.0);
            if (action == Action::HALF) strategy_close("S", "half", qnan, 50.0);
        }
        if (trail) strategy_exit("Trail", "S", qnan, qnan, 1000.0, 1000.0);
        if (parked_entry && bar_index_ == 0) strategy_entry("Parked", true, 1.0, qnan, 0.001);
        if (bar_index_ == 3) { final_view = signed_position_size(); strategy_close_all(); }
    }
    const TradeLedger& rows() const { return trades_; }
};

const std::vector<Bar> bars = {
    {40080.00, 40150.00, 40000.00, 40000.00, 1, 1000},
    {40000.00, 40100.00, 39995.00, 40090.00, 1, 2000},
    {40100.00, 40300.00, 40090.00, 40200.00, 1, 3000},
    {40200.00, 40250.00, 40150.00, 40160.00, 1, 4000},
};

// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are
// made up.

void test_carried_script_reads_partial_before_close_or_reverse() {
    for (Action action : {Action::HOLD, Action::REVERSE, Action::HALF}) {
        for (bool trail : {false, true}) {
            CarriedShort engine(action);
            engine.trail = trail;
            engine.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(near(engine.first_view, -9.90028));
            CHECK(near(engine.second_view, -9.80488));
            CHECK(engine.second_closed == 2);
            CHECK(engine.rows().size() == (action == Action::HOLD ? 3u : 4u));
            if (engine.rows().size() < 3) continue;
            CHECK(engine.rows()[0].exit_id == "Close position order");
            CHECK(engine.rows()[0].exit_time == 2000);
            CHECK(near(engine.rows()[0].qty, 0.09972));
            CHECK(near(engine.rows()[0].exit_price, 40100.0));
            CHECK(engine.rows()[1].exit_id == "Close position order");
            CHECK(engine.rows()[1].exit_time == 3000);
            CHECK(near(engine.rows()[1].qty, 0.0954));
            CHECK(near(engine.rows()[1].exit_price, 40300.0));
            if (action == Action::HALF) {
                CHECK(near(engine.rows()[2].qty, 4.90244));
                CHECK(near(engine.final_view, -4.90244));
            } else if (action == Action::REVERSE) {
                CHECK(near(engine.rows()[2].qty, 9.80488));
                CHECK(near(engine.final_view, 2.0));
            } else {
                CHECK(near(engine.final_view, -9.80488));
            }
        }
    }
}

void test_funded_and_competing_order_controls() {
    CarriedShort funded(Action::REVERSE, 600000.0);
    funded.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(funded.first_view, -10.0));
    CHECK(near(funded.second_view, -10.0));
    CHECK(funded.second_closed == 0);
    CHECK(funded.rows().size() == 2);
    CHECK(near(funded.final_view, 2.0));
    // A competing pending ENTRY beside the short changes nothing: the bar-2
    // call is taken on the path before the script reads the book, as without
    // it. (Without a path slice the script would read -9.90028 here.)
    CarriedShort competing(Action::REVERSE);
    competing.parked_entry = true;
    competing.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(near(competing.second_view, -9.80488));
    // The same command topology with prices and capital rescaled together
    // enters the broker's rounded-margin financial class: its calls are taken
    // before the script too. (Deferred until after the script they would
    // leave it -10 and one row closed.)
    std::vector<Bar> smaller = bars;
    for (auto& bar : smaller) {
        bar.open *= 0.00001; bar.high *= 0.00001;
        bar.low *= 0.00001; bar.close *= 0.00001;
    }
    CarriedShort rounded_margin(Action::REVERSE, 401000.0, 0.00001);
    rounded_margin.run(smaller.data(), static_cast<int>(smaller.size()));
    CHECK(near(rounded_margin.first_view, -9.90028));
    CHECK(rounded_margin.second_closed == 2);
}

class FreshShort : public pineforge::source::PineStrategyHost {
public:
    double view = qnan;
    explicit FreshShort(bool stop) : stop_(stop) {
        initial_capital_ = 1000.0;
        qty_step_ = 0.01;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        process_orders_on_close_ = true;
        commission_value_ = 0.0;
        slippage_ = 0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("S", false, qnan, qnan, 10.0);
            if (stop_) strategy_exit("Stop", "S", qnan, 101.0);
        }
        if (bar_index_ == 1) { view = signed_position_size(); strategy_close_all(); }
    }
    const TradeLedger& rows() const { return trades_; }
private:
    bool stop_;
};

void test_fresh_close_fill_and_earlier_stop_are_not_replayed() {
    const std::vector<Bar> fresh = {
        {100.0, 200.0, 99.0, 100.0, 1, 1000},
        {100.0, 100.0, 99.0, 99.0, 1, 2000},
    };
    FreshShort engine(false);
    engine.run(fresh.data(), static_cast<int>(fresh.size()));
    CHECK(near(engine.view, -10.0));
    CHECK(engine.rows().size() == 1);
    CHECK(!engine.rows().empty() && engine.rows()[0].exit_comment != "Margin call");
    const std::vector<Bar> stop = {
        {100.0, 100.0, 100.0, 100.0, 1, 1000},
        {100.0, 120.0, 99.0, 110.0, 1, 2000},
    };
    FreshShort stopped(true);
    stopped.run(stop.data(), static_cast<int>(stop.size()));
    CHECK(near(stopped.view, 0.0));
    CHECK(stopped.rows().size() == 1);
    CHECK(!stopped.rows().empty() && stopped.rows()[0].exit_id == "Stop");
}

class FullReplacement : public pineforge::source::PineStrategyHost {
public:
    double view = qnan;
    bool dead_bracket_visible = false;
    FullReplacement() {
        initial_capital_ = 8001.1;
        qty_step_ = 0.00001;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        process_orders_on_close_ = true;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("S", false, qnan, qnan, 0.2);
            strategy_exit("Owned", "S", qnan, 45000.0);
        }
        if (bar_index_ == 1) {
            view = signed_position_size();
            for (const auto& order : pending_orders_) {
                if (order.id == "Owned") dead_bracket_visible = true;
            }
            if (view == 0.0) {
                strategy_entry("S", false, qnan, qnan, 0.15);
                strategy_exit("Owned", "S", qnan, 39960.0);
            }
        }
        if (bar_index_ == 3) strategy_close_all();
    }
    const TradeLedger& rows() const { return trades_; }
};

void test_full_liquidation_retires_only_the_old_owned_bracket() {
    // 0.2 short at 40000 with 8001.1. At the high of 40003 only 0.1 is missing,
    // less than one step's worth, so the call takes one whole unit: all of it.
    const std::vector<Bar> replacement = {
        {40050.00, 40060.00, 40000.00, 40000.00, 1, 1000},
        {40000.00, 40003.00, 39900.00, 39910.00, 1, 2000},
        {39900.00, 40012.20, 39890.00, 39950.00, 1, 3000},
        {39950.00, 39990.00, 39930.00, 39940.00, 1, 4000},
    };
    FullReplacement engine;
    engine.run(replacement.data(), static_cast<int>(replacement.size()));
    CHECK(near(engine.view, 0.0));
    CHECK(!engine.dead_bracket_visible);
    CHECK(engine.rows().size() == 2);
    if (engine.rows().size() != 2) return;
    CHECK(engine.rows()[0].exit_id == "Close position order");
    CHECK(near(engine.rows()[0].qty, 0.2));
    CHECK(near(engine.rows()[0].exit_price, 40003.0));
    CHECK(engine.rows()[1].entry_time == 2000);
    CHECK(near(engine.rows()[1].qty, 0.15));
    CHECK(near(engine.rows()[1].entry_price, 39910.0));
    CHECK(engine.rows()[1].exit_id == "Owned");
    CHECK(engine.rows()[1].exit_time == 3000);
    CHECK(near(engine.rows()[1].exit_price, 39960.0));
}
}

int main() {
    test_carried_script_reads_partial_before_close_or_reverse();
    test_funded_and_competing_order_controls();
    test_fresh_close_fill_and_earlier_stop_are_not_replayed();
    test_full_liquidation_retires_only_the_old_owned_bracket();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
