#include <pineforge/drawing.hpp>

#include <cassert>
#include <cstdint>

using namespace pineforge;

namespace {

void test_box_bounds_after_both_corner_edits() {
    DrawingArena<BoxRec> arena;
    const Box box = pf_box_new(arena, 1, 100.0, 5, 50.0);

    constexpr std::int64_t left = 2;
    constexpr double top = 110.0;
    constexpr std::int64_t right = 6;
    constexpr double bottom = 40.0;
    pf_box_set_lefttop(arena, box, left, top);
    pf_box_set_rightbottom(arena, box, right, bottom);

    assert(pf_box_get_left(arena, box) == left);
    assert(pf_box_get_top(arena, box) == top);
    assert(pf_box_get_right(arena, box) == right);
    assert(pf_box_get_bottom(arena, box) == bottom);
}

void test_live_line_reads_updated_level() {
    DrawingArena<LineRec> arena;
    const Line line = pf_line_new(arena, 0, 100.0, 0, 100.0);

    constexpr double level = 150.0;
    pf_line_set_y2(arena, line, level);
    assert(pf_line_get_y2(arena, line) == level);
}

} // namespace

int main() {
    test_box_bounds_after_both_corner_edits();
    test_live_line_reads_updated_level();
    return 0;
}
