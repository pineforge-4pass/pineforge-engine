#include <cstdint>
#include <cstdio>

#define PINEFORGE_L18_SCALE_OUT_100K
#define main r11_original_scale_main
#include "test_position_tail_scale_out.cpp"
#undef main
#undef PINEFORGE_L18_SCALE_OUT_100K

#ifndef PINEFORGE_POSITION_TAIL_SCALE_MAIN
#define PINEFORGE_POSITION_TAIL_SCALE_MAIN main
#endif
int PINEFORGE_POSITION_TAIL_SCALE_MAIN() {
    try {
        // Keep both small runs and the same-bar reversal before the large run.
        constexpr std::uint64_t small = 1024;
        differential(static_cast<int>(small), true, false, true);
        differential(static_cast<int>(small), true, false, true);
        differential(32, true, true, false);

        char name[] = "test_position_tail_summary_scale";
        char* arguments[] = {name, nullptr};
        require(r11_original_scale_main(1, arguments) == 0, "unchanged L18 differential failed");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Scale-out failure: %s\n", error.what());
        return 1;
    }
    return 0;
}
