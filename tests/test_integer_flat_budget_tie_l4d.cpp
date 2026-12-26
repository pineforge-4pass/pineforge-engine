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

// An equity of 9999.999999999998 shows as 10000 to ten digits and buys 800 lots
// at 12.50. They cost 10000, one last place more: E-Q*P=-1.8189894035458565e-12.
// TradingView skips such an entry. This synthetic fixture isolates that
// rounded-sizing exact-budget shortfall, not a general change to admission float
// guards. The prices are quarters, so nothing else here has a rounding.
#include <cmath>
#include <cstdio>
#include <limits>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

using namespace pineforge;
static int passed=0,failed=0;
#define CHECK(x) do { if(x) ++passed; else { ++failed; \
    std::printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#x); } } while(0)

namespace {
constexpr double N=std::numeric_limits<double>::quiet_NaN();
enum class Mode { Default, Short, Explicit, Cash, Fixed, Half, Pooc, Coof,
                  Fee, Slip, Fx, Competing, Replacement, Fractional };
class BudgetProbe : public pineforge::source::PineStrategyHost {
public:
    BudgetProbe(double equity,Mode mode=Mode::Default,int pyramiding=0):mode_(mode) {
        initial_capital_=equity;
        default_qty_type_=QtyType::PERCENT_OF_EQUITY;
        default_qty_value_=mode==Mode::Half?50:100;
        if(mode==Mode::Cash) {default_qty_type_=QtyType::CASH;default_qty_value_=10000;}
        if(mode==Mode::Fixed) {default_qty_type_=QtyType::FIXED;default_qty_value_=800;}
        margin_long_=margin_short_=100;
        // -1 leaves the inherited default untouched, as the real Pine source
        // and its generated constructor do when pyramiding is omitted.
        if(pyramiding>=0) pyramiding_=pyramiding;
        qty_step_=mode==Mode::Fractional?.01:1;
        syminfo_.pointvalue=1;
        set_syminfo_mintick(.01);
        commission_type_=CommissionType::PERCENT;
        commission_value_=mode==Mode::Fee?.01:0;
        slippage_=mode==Mode::Slip?1:0;
        process_orders_on_close_=mode==Mode::Pooc;
        calc_on_order_fills_=mode==Mode::Coof;
        account_currency_fx_=mode==Mode::Fx?2:1;
    }
    void on_source_bar(const Bar&) override {
        if(bar_index_==0) {
            if(mode_==Mode::Competing) strategy_order("Idle",true,1,N,1000);
            if(mode_==Mode::Replacement) strategy_entry("E",true);
            strategy_entry("E",mode_!=Mode::Short,N,N,mode_==Mode::Explicit?800:N);
        }
        if(bar_index_==1 && position_side_!=PositionSide::FLAT)
            strategy_close("E");
    }
    uint64_t fills() const { return broker_fill_event_seq_; }
    double remaining() const { return signed_position_size(); }
private:
    Mode mode_;
};
// expectation corrected: the sizes and prices of the old bars -> those below,
// because the prices are made up.
const Bar bars[]={
    {12.25,12.75,12.25,12.5,1,1000},
    {12.5,12.75,12.5,12.75,1,2000},
    {13,13,13,13,1,3000},
};
void boundary(double equity,bool should_fill,int pyramiding) {
    BudgetProbe p(equity,Mode::Default,pyramiding);
    for(int repeat=0;repeat<2;++repeat) {
        p.run(bars,3);
        CHECK(p.last_error().empty());
        CHECK(p.trade_count()==(should_fill?1:0));
        CHECK(p.fills()==(should_fill?2:0));
        CHECK(p.remaining()==0);
        if(should_fill && p.trade_count()==1) {
            CHECK(p.get_trade(0).entry_bar_index==1);
            CHECK(p.get_trade(0).exit_bar_index==2);
            CHECK(p.get_trade(0).qty==800);
            CHECK(std::abs(p.get_trade(0).entry_price-12.5)<1e-12);
            CHECK(p.get_trade(0).commission==0);
        }
    }
}
void guards() {
    const double e=std::nextafter(10000.0,0.0);
    for(Mode m:{Mode::Short,Mode::Explicit,Mode::Cash,Mode::Fixed,Mode::Half,
                Mode::Pooc,Mode::Coof,Mode::Fee,Mode::Slip,Mode::Fx,
                Mode::Competing,Mode::Replacement,Mode::Fractional}) {
        BudgetProbe p(e,m);p.run(bars,3);CHECK(p.last_error().empty());
        std::printf("guard %d trades %d fills %llu remaining %.9f",static_cast<int>(m),
            p.trade_count(),static_cast<unsigned long long>(p.fills()),p.remaining());
        for(int j=0;j<p.trade_count();++j) {
            const auto& t=p.get_trade(j);
            std::printf(" | %d,%d,%.9f,%.9f,%.9f,%.9f",t.entry_bar_index,
                t.exit_bar_index,t.entry_price,t.exit_price,t.qty,t.pnl);
        }
        std::puts("");
        // On a 0.01 lot grid the admission's placement half judges this
        // default long from flat: rule 2 drops it, E being under
        // sig10(Q x c') by one ulp. TradingView books no trade on a fractional
        // grid either.
        if(m==Mode::Fractional) {
            CHECK(p.trade_count()==0);
            CHECK(p.fills()==0);
            CHECK(p.remaining()==0);
        }
    }
}
} // namespace
int main(int argc,char**) {
    if(argc==1) for(int pyramiding:{0,-1}) {
        boundary(std::nextafter(10000.0,0.0),false,pyramiding);
        boundary(10000.0,true,pyramiding);
        boundary(std::nextafter(10000.0,std::numeric_limits<double>::infinity()),true,pyramiding);
        boundary(10001.0,true,pyramiding);
    }
    guards();
    std::printf("%d passed, %d failed\n",passed,failed);
    return failed?1:0;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost
