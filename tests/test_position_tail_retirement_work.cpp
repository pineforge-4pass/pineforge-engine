#include "position_tail_retirement_fixture.hpp"

int main() {
    try {
        using namespace o1w_tail;
        const int small = 1000;
        const int large = 2000;
        scale_run(small, true);
        scale_run(large, true);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "test_position_tail_retirement_work: %s\n", error.what());
        return 1;
    }
}
