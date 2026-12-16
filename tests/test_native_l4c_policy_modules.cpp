#include <pineforge/engine.hpp>
#include <pineforge/reservation_expansion.hpp>

#include <cstdio>

using namespace pineforge;
namespace {
int failures = 0;
#define CHECK(value) do { if (!(value)) { ++failures; \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #value); } } while (0)

void reservation_policy() {
    ReservationExpansion expansion;
    expansion.capture(50, 7, PositionSide::LONG, 10.0);
    double projected = 10.0;
    expansion.grow(projected, 7, PositionSide::LONG, 10.0,
                   7, PositionSide::LONG, 12.0, 1e-9);
    CHECK(projected == 12.0);
    expansion.close_population(51);
    CHECK(!expansion.population_open());
}

void growth_counts_each_positive_step() {
    ReservationExpansion expansion;
    expansion.capture(1, 1, PositionSide::LONG, 1.0);
    double projected = 1.0;
    const double next = 1.0 + 0x1p-32;
    expansion.grow(projected, 1, PositionSide::LONG, 1.0,
                   1, PositionSide::LONG, next, 1e-9);
    // Derived from rule 10 and rule 16 (machine play); no TradingView reading
    CHECK(projected == next);
}
} // namespace

int main() {
    reservation_policy();
    growth_counts_each_positive_step();
    std::printf("L4c policy modules: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
