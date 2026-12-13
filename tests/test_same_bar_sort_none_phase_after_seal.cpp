// After a production seal, a High fill and a replacement limit at Close
// share one chart bar. Each trade must keep its phase when the sink streams
// the earlier rows.
#include "sealed_exit_phase_fixture.hpp"

int main() {
    try {
        sealed_exit_phase_fixture::exercise(sealed_exit_phase_fixture::Shape::SameBarClose);
        std::puts("PASS test_same_bar_sort_none_phase_after_seal");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL test_same_bar_sort_none_phase_after_seal: %s\n", error.what());
        return 1;
    }
}
