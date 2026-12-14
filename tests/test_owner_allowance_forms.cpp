#include "recorded_compare.hpp"

#include <iostream>

namespace om = pineforge::order_machine;

static_assert(om::F == 1e-6);
static_assert(om::units_allowance(0.125) == 1.25e-7);
static_assert(om::money_allowance(0.25, 8, 512) == 1.024e-3);

int main() {
    struct Printed {
        double played;
        const char* recorded;
        bool equal;
    };
    constexpr Printed profits[] = {
        {12.34567, "12.3457", true},
        {12.34567, "12.3456", false},
        {12.34567, "+12.3457", true},
        {12.3404, "12.34", true},
        {12.3404, "12.3400", false},
        {1.0000000000000002, "1.0000000000000002", true},
        {1.0000000000000002, "1.0000000000000000", false},
        {7.8, "8", true},
        {7.8, "8.", true},
        {7.4, "8", false},
        {2.5, "3", true},
        {9.99995, "10.0000", true},
        {-0.125, "-0.13", true},
        {-0.125, "-0.12", false},
        {-1.23458, "-1.2346", true},
        {-1.23458, "1.2346", false},
        {-0.00001, "0.0000", true},
        {0.00001, "-0.0000", true},
    };
    for (const auto& p : profits) {
        if (om::equal_as_printed(p.played, p.recorded) != p.equal) {
            std::cerr << "Printed value mismatch: " << p.played << " vs " << p.recorded << '\n';
            return 1;
        }
    }

    struct Example {
        double tick, step, units, point_value;
    };
    constexpr Example examples[] = {
        {0.01, 0.001, 0.125, 1},
        {0.25, 1, 3, 50},
        {5, 10, 20, 0.5},
        {1, 0.5, 0, 100},
    };
    for (const auto& e : examples) {
        if (om::units_allowance(e.step) != om::F * e.step ||
            om::money_allowance(e.tick, e.units, e.point_value) !=
                om::F * e.tick * e.units * e.point_value) {
            std::cerr << "Allowance mismatch at tick " << e.tick << " and step " << e.step << '\n';
            return 1;
        }
    }
}
