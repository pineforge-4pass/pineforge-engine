// A percentage fee on a fill below zero follows the signed price.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdio>

using namespace pineforge;

namespace {

class Fees final : public source::PineStrategyHost {
public:
    Fees() {
        commission_type_ = CommissionType::PERCENT;
        commission_value_ = 0.1;
        syminfo_.pointvalue = 1.0;
    }
    void on_source_bar(const Bar&) override {}
    double fill(double price) const { return execution_commission_at(price, 1.0, 1.0); }
    double account(double price) const { return calc_commission_at(price, 1.0, 1.0); }
};

int failures = 0;

void expect(const char* name, double actual, double expected) {
    if (std::abs(actual - expected) <= 1e-9) return;
    ++failures;
    std::printf("FAIL %s: got %.17g want %.17g\n", name, actual, expected);
}

}  // namespace

int main() {
    const Fees fees;
    // Follows the rule; no measured case.
    // One unit long from -4600 to -21070 with a 0.1% fee: each fill is
    // credited, -4.6 and -21.07, so the trade's fee is -25.67 and its net
    // is the gross -16470 less -25.67, that is -16444.33.
    expect("entry fee below zero", fees.fill(-4600.0), -4.6);
    expect("exit fee below zero", fees.fill(-21070.0), -21.07);
    const double fee = fees.fill(-4600.0) + fees.fill(-21070.0);
    expect("trade fee", fee, -25.67);
    expect("trade net", (-21070.0 - -4600.0) - fee, -16444.33);
    // The trade list and the account charge the same fee.
    expect("list equals account", fees.fill(-21070.0), fees.account(-21070.0));
    // A fill above zero is unchanged.
    expect("fee above zero", fees.fill(4600.0), 4.6);
    return failures ? 1 : 0;
}
