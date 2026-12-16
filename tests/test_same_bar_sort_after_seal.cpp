// After a prefix is sealed, the report must keep the High fill before
// the next smaller bar's Open fill, even with one chart timestamp.
#include "sealed_exit_phase_fixture.hpp"

int main() {
    try {
        sealed_exit_phase_fixture::exercise(sealed_exit_phase_fixture::Shape::SameBar);
        std::puts("PASS test_same_bar_sort_after_seal");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL test_same_bar_sort_after_seal: %s\n", error.what());
        return 1;
    }
}
