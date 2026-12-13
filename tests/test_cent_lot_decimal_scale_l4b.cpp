// R22 covered TV cent-lot controls: at E10048.501888699982 and price 1.169 the fills use 8595.81; one step less uses 8595.80.
// Money sizing cuts the decimal quotient before the machine counts steps; the double just below a cent must not buy that cent.
#include <orders/sizes.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "oracle_fixture_config_shim.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>
using namespace pineforge;
using pineforge::order_action::money_round;
namespace {
constexpr double qnan=std::numeric_limits<double>::quiet_NaN();
int passed=0,failed=0;
#define CHECK(x) do{if(x)++passed;else{++failed;std::printf("FAIL %d %s\n",__LINE__,#x);}}while(0)
bool near(double a,double b){return std::abs(a-b)<1e-8;}
double tick(double x){return order_action::nearest_tick(x,0.00001,0).mark;}
void test_recorded_quantities(){
    const auto ordered_units = [](double units, double step) {
        const double whole = pine::orders::detail::whole_step_units(units, step);
        return order_action::asked_step_count(whole, step) * step;
    };
    const double e=10048.501888699982;
    CHECK(near(ordered_units(money_round(e)/tick(1.169),0.01),8595.81));
    CHECK(near(ordered_units(money_round(e-0.0001)/tick(1.169),0.01),8595.80));
    CHECK(near(ordered_units(money_round(e+0.0001)/tick(1.169),0.01),8595.81));
    const double q=money_round(996097.5955029)/tick(1.085);
    CHECK(near(ordered_units(q,0.01),918062.29)); // existing TV pin
    CHECK(std::floor(q/0.01+1e-6)*0.01>ordered_units(q,0.01));
    const double grid=859581.0*0.01;
    CHECK(ordered_units(grid,0.01)==grid);
    CHECK(near(ordered_units(std::nextafter(grid,0.0),0.01),8595.80));
    CHECK(ordered_units(std::nextafter(grid,INFINITY),0.01)==grid);
    for(double step:{0.0,0.00001,0.0001,0.02,0.1,1.0}){
        const double x=8595.809999999998;
        const double effective_step = step > 0 ? step : 0.0001;
        // derived from the rule; the old value had no TradingView reading
        const double expected = step == 0 ? 85958099 * 0.0001
                                          : std::min(std::floor(x / step) * step, x);
        CHECK(ordered_units(x, effective_step) == expected);
    }
}
class Reversal : public pineforge::source::PineStrategyHost {
public:
    int side_after=-1;
    explicit Reversal(double extra, double short_margin=100.0){
        initial_capital_=10029.333566899983+extra;
        default_qty_type_=QtyType::PERCENT_OF_EQUITY;default_qty_value_=100;
        qty_step_=0.01;syminfo_mintick_=0.00001;commission_value_=0;slippage_=0;
        margin_short_=short_margin;
    }
    void on_source_bar(const Bar&) override {
        if(bar_index_==0)strategy_entry("L",true,qnan,qnan,8595.66);
        if(bar_index_==1)strategy_entry("S",false);
        if(bar_index_==2){side_after=static_cast<int>(position_side_);strategy_close_all();}
    }
    int exits_at_reversal()const{int n=0;for(const auto&t:trades_)if(t.exit_time==3000)++n;return n;}
};
void test_close_only_band(){
    const std::vector<Bar>b={
        {1.16677,1.16677,1.16677,1.16677,1,1000},
        {1.16677,1.16918,1.16677,1.169,1,2000},
        {1.16901,1.16911,1.16894,1.169,1,3000},
        {1.16884,1.16884,1.16884,1.16884,1,4000}};
    for(double extra:{-0.0001,0.0,0.0001,0.001}){
        Reversal r(extra);r.run(b.data(),static_cast<int>(b.size()));
        CHECK(r.last_error().empty());
        CHECK(r.side_after==static_cast<int>(extra==0?PositionSide::FLAT:PositionSide::LONG));
        CHECK(r.exits_at_reversal()==(extra==0?1:0));

        // Only the short margin changes. The same signal sizes S at 1.169,
        // but now the gap to 1.16901 can fill it and reveal the whole lot.
        // derived from the rule; the old value had no TradingView reading
        Reversal funded(extra,50.0);
        funded.run(b.data(),static_cast<int>(b.size()));
        CHECK(funded.last_error().empty());
        CHECK(funded.trade_count()==2);
        if(funded.trade_count()==2){
            const auto sold=funded.get_trade(1);
            CHECK(sold.entry_id=="S" && !sold.is_long);
            CHECK(sold.entry_time==3000 && near(sold.entry_price,1.16901));
            CHECK(near(sold.qty,extra<0?8595.8:8595.81));
        }
    }
}
}
int main(){test_recorded_quantities();test_close_only_band();std::printf("%d passed, %d failed\n",passed,failed);return failed?1:0;}
