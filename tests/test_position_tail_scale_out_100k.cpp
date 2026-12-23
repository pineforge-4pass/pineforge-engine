#include <cstdio>

#define PINEFORGE_L18_SCALE_OUT_100K
#define main large_scale_out_main
#include "test_position_tail_scale_out.cpp"
#undef main
#undef PINEFORGE_L18_SCALE_OUT_100K

int main(int argc, char** argv) {
    try {
        require(argc == 1, "usage: test_position_tail_scale_out_100k");
        // Keep both small runs and the same-bar reversal before the large run.
        constexpr int small = 1024;
        differential(small, true, false, true);
        differential(small, true, false, true);
        differential(32, true, true, false);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Scale-out failure: %s\n", error.what());
        return 1;
    }
    return large_scale_out_main(argc, argv);
}
