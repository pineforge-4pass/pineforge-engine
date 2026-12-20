#include <cstdio>

#define PINEFORGE_POSITION_TAIL_SCALE_MAIN r11_scale_main
#include "test_position_tail_summary_scale.cpp"
#undef PINEFORGE_POSITION_TAIL_SCALE_MAIN

int main(int argc, char** argv) {
    if (argc != 1) {
        std::fprintf(stderr, "usage: test_position_tail_scale_out_100k\n");
        return 1;
    }
    (void)argv;
    return r11_scale_main();
}
