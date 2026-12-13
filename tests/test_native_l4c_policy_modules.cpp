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
} // namespace

int main() {
    reservation_policy();
    std::printf("L4c policy modules: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
