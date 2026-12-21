// Two fills on a fine grid whose step counts add past 2^53. Each fill is on
// the grid; their sum is a finite quantity. A deferred group total is this
// sum (pending_sum): an infinite result there refuses the run's next fill
// as an unrepresentable reservation.
#include <pineforge/order_action.hpp>

#include <cmath>
#include <cstdio>

namespace {
namespace order = pineforge::order_action;
int failures = 0;

void check(const char* name, double got, double want) {
    if (std::isfinite(got) && got == want) {
        std::printf("PASS %s %a\n", name, got);
        return;
    }
    ++failures;
    std::printf("FAIL %s got %a want %a\n", name, got, want);
}
} // namespace

int main() {
    const double step = 0.00000001;
    // 67108864 units: 6710886400000000 steps of 1e-8, under 2^53 on its own.
    const double fill = 0x1p26;
    if (!order::on_quantity_grid(fill, step) || !order::on_quantity_grid(0.1, step)
        || !order::on_quantity_grid(0.2, step)) {
        std::printf("NOT COMPARED: a quantity of this test is off the 1e-8 grid\n");
        return 1;
    }
    // Below 2^53 steps the sum is still counted on the grid.
    check("counted sum", order::StepBalance::sum(0.1, 0.2, step), order::step_units(30000000.0, step));
    // 13421772800000000 steps, past 2^53: the plain sum of the two fills.
    check("past 2^53 steps", order::StepBalance::sum(fill, fill, step), fill + fill);
    return failures == 0 ? 0 : 1;
}
