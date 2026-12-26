// All the money goes into one entry that is placed and filled at the close. Three rules decide
// about it. The default size is the money over the slipped price, cut to steps. The cost, units
// times the close in ten digits, has to lie within the money with all its digits. The highest
// price, the money in ten digits over the units, has to reach the slipped tick price in ten
// digits, and the two are compared as doubles. The prices and the money are made up.
// Liquidation/callback timing is a separate factor; sum all fragments to recover
// the one accepted entry quantity rather than hiding a later margin slice.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "oracle_fixture_config_shim.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <vector>
using namespace pineforge;
namespace {
struct Case { const char* name; double capital; int slip; bool coof, explicit_qty;
    double qty, signal, next_close; bool admit; double expected_qty, expected_entry; };
// 90000.07 units cost 99045.9770357 at the close 1.10051, in ten digits 99045.97704, and
// 99047.7770371 at 1.10053, two ticks of slippage above it. 90000.08 units cost 99135.08812 at
// 1.10150, two ticks above the close 1.10148; that tick price is a double one last bit above 1.1015.
// expectation corrected: the sizes and prices of the old bars -> those below, because the prices are made up.
const Case cases[] = {
    {"default-coof1-slip2-covered", 99047.7770372, 2, true, false, 0, 1.10051, 1.10200, true, 90000.07, 1.10053},
    {"default-coof1-slip2-more", 99047.7780372, 2, true, false, 0, 1.10051, 1.10200, true, 90000.07, 1.10053},
    // Without slippage the money lies above the cost, and below the cost in ten digits.
    {"named-coof0-slip0-covered", 99045.977036, 0, false, true, 90000.07, 1.10051, 1.10200, false, 0, 0},
    {"named-coof0-slip0-more", 99045.978036, 0, false, true, 90000.07, 1.10051, 1.10200, true, 90000.07, 1.10051},
    {"named-coof0-slip2-covered", 99047.7770372, 2, false, true, 90000.07, 1.10051, 1.10200, true, 90000.07, 1.10053},
    {"named-coof0-slip2-more", 99047.7780372, 2, false, true, 90000.07, 1.10051, 1.10200, true, 90000.07, 1.10053},
    {"named-coof1-slip0-covered", 99045.977036, 0, true, true, 90000.07, 1.10051, 1.10200, false, 0, 0},
    {"named-coof1-slip0-more", 99045.978036, 0, true, true, 90000.07, 1.10051, 1.10200, true, 90000.07, 1.10051},
    {"named-coof1-slip2-covered", 99047.7770372, 2, true, true, 90000.07, 1.10051, 1.10200, true, 90000.07, 1.10053},
    {"named-coof1-slip2-more", 99047.7780372, 2, true, true, 90000.07, 1.10051, 1.10200, true, 90000.07, 1.10053},
    // The money covers 90000.08, and their highest price is 1.101500000: a last bit too low.
    {"default-last-bit-covered", 99135.08815, 2, true, false, 0, 1.10148, 1.10110, false, 0, 0},
    {"default-last-bit-more", 99135.08915, 2, true, false, 0, 1.10148, 1.10110, true, 90000.08, 1.10150},
    {"named-last-bit-covered", 99135.08815, 2, true, true, 90000.08, 1.10148, 1.10110, false, 0, 0},
    {"named-last-bit-more", 99135.08915, 2, true, true, 90000.08, 1.10148, 1.10110, true, 90000.08, 1.10150},
    {"default-coof1-slip0-covered", 99045.977036, 0, true, false, 0, 1.10051, 1.10200, false, 0, 0},
    {"default-coof1-slip0-more", 99045.978036, 0, true, false, 0, 1.10051, 1.10200, true, 90000.07, 1.10051},
    // The cost at 1.10053 itself, and a millionth less: 99047.77704 in ten digits, both.
    {"named-coof1-slip2-exact", 99047.7770371, 2, true, true, 90000.07, 1.10051, 1.10200, true, 90000.07, 1.10053},
    {"named-coof1-slip2-below", 99047.7770361, 2, true, true, 90000.07, 1.10051, 1.10200, true, 90000.07, 1.10053},
    {"default-coof1-slip2-exact", 99047.7770371, 2, true, false, 0, 1.10051, 1.10200, true, 90000.07, 1.10053},
    {"default-coof1-slip2-below", 99047.7770361, 2, true, false, 0, 1.10051, 1.10200, true, 90000.07, 1.10053},
    // Less than the cost: a default size loses a step. For the units that are named the highest
    // price is 1.100530000 with 0.00003 less, and 1.100529999 with 0.0001 less.
    {"default-deficit-0p00003", 99047.7770071, 2, true, false, 0, 1.10051, 1.10200, true, 90000.06, 1.10053},
    {"default-deficit-0p00010", 99047.7769371, 2, true, false, 0, 1.10051, 1.10200, true, 90000.06, 1.10053},
    {"named-deficit-0p00003", 99047.7770071, 2, true, true, 90000.07, 1.10051, 1.10200, true, 90000.07, 1.10053},
    {"named-deficit-0p00010", 99047.7769371, 2, true, true, 90000.07, 1.10051, 1.10200, false, 0, 0},
};
#if __has_include("fixtures/pooc_money_admission/cases.hpp")
#include "fixtures/pooc_money_admission/cases.hpp"
#define PF_MORE_CASES 1
#else
#define PF_MORE_CASES 0
#endif
int passed=0, failed=0;
void check(bool value, const Case& c, int cap, const char* what) {
    if (value) ++passed;
    else { ++failed; std::printf("FAIL %s pyramiding=%d: %s\n",c.name,cap,what); }
}
class Probe : public pineforge::source::PineStrategyHost {
    const Case& c_;
public:
    Probe(const Case& c, int cap, QtyType defaults) : c_(c) {
        initial_capital_=c.capital; default_qty_type_=defaults;
        default_qty_value_=100; margin_long_=margin_short_=100; pyramiding_=cap;
        commission_type_=CommissionType::PERCENT; commission_value_=0;
        slippage_=c.slip; qty_step_=0.01; syminfo_.pointvalue=1;
        set_syminfo_mintick(0.00001); process_orders_on_close_=true;
        calc_on_order_fills_=c.coof;
    }
    void on_source_bar(const Bar&) override {
        const double na=std::numeric_limits<double>::quiet_NaN();
        if (bar_index_==0 && position_side_==PositionSide::FLAT && trades_.empty())
            strategy_entry("L",true,na,na,c_.explicit_qty?c_.qty:na);
        if (bar_index_>0 && position_side_!=PositionSide::FLAT) strategy_close("L");
    }
    double live_qty() const { return position_qty_; }
    const TradeLedger& rows() const { return trades_; }
};
void run_case(const Case& c, int cap, QtyType defaults) {
    Probe p(c,cap,defaults);
    const std::vector<Bar> bars={
        {c.signal,c.signal,c.signal,c.signal,1,1000},
        {c.signal,std::max(c.signal,c.next_close),std::min(c.signal,c.next_close),c.next_close,1,2000}};
    p.run(bars.data(),static_cast<int>(bars.size()));
    check(p.last_error().empty(),c,cap,"no engine error");
    double entered=p.live_qty();
    for (const auto& row:p.rows()) entered+=row.qty;
    check((entered>0)==c.admit,c,cap,"admission decision");
    check(std::abs(entered-c.expected_qty)<1e-7,c,cap,"total entered quantity");
    if (c.admit) {
        for (const auto& row:p.rows())
            check(std::abs(row.entry_price-c.expected_entry)<1e-10,c,cap,"entry price");
    } else check(p.rows().empty() && p.live_qty()==0,c,cap,"rejection leaves no position/trade");
}
template <std::size_t N>
void run_all(const Case (&rows)[N]) {
    for (const auto& c:rows) for (int cap:{0,1}) {
        if (c.explicit_qty) {
            // An explicit quantity does not inherit the unused default mode.
            for (auto defaults:{QtyType::FIXED,QtyType::CASH,QtyType::PERCENT_OF_EQUITY})
                run_case(c,cap,defaults);
        } else run_case(c,cap,QtyType::PERCENT_OF_EQUITY);
    }
}
}
int main() {
    run_all(cases);
#if PF_MORE_CASES
    run_all(more_cases);
#endif
    std::printf("POOC admission: %d passed, %d failed\n",passed,failed);
    return failed?1:0;
}
