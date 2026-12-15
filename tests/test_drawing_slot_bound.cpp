#include "drawing_slot_test.hpp"

#include <array>
#include <initializer_list>
#include <string>

using namespace pineforge;

namespace {

void label_checkpoint_at_capacity() {
    DrawingArena<LabelRec> labels(drawing_bound_from_declared_count<LabelRec>(10));
    const auto add = [&](int x) { return pf_label_new(labels, x, 100, std::to_string(x)); };
    for (int x = 0; x < 15; ++x) add(x);
    const auto checkpoint = labels;
    const auto newest = add(15);

    // Kept at the earlier value: no TradingView reading yet.
    // At max_labels_count = 10, all 16 labels created on one bar fit
    // in the original storage. Neither line reading measured label.all.
    assert(labels.occupied_slots() == 16 && labels.order().size() == 16);
    for (int id = 0; id < 16; ++id) assert(labels.order()[id] == id);
    assert(pf_label_get_text(labels, newest) == "15");
    // Kept at the earlier value: no TradingView reading yet.
    // After the same 16 creations, the saved labels still read "0" and "3".
    assert(pf_label_get_text(labels, Label{0}) == "0");
    assert(pf_label_get_text(labels, Label{3}) == "3");
    assert(pf_label_get_text(labels, Label{6}) == "6");
    const auto survivors = labels.order();
    labels = checkpoint;
    const auto replay = add(15);
    assert(replay.id == newest.id && labels.order() == survivors);
    assert(checkpoint.occupied_slots() == 15 && checkpoint.alive(0));
}

void zero_line_declaration() {
    // Kept at the earlier value: no TradingView reading yet.
    // At max_lines_count = 0 compare six creations on one bar with
    // the original storage of five slots plus the caller's workspace.
    for (const auto workspace : {0u, 1u}) {
        DrawingArena<LineRec> lines(drawing_bound_from_declared_count<LineRec>(0, workspace));
        DrawingArena<LineRec> storage(drawing_bound(5, workspace));
        for (int n = 1; n <= 6; ++n) {
            const auto expected = pf_line_new(storage, n, 100, n + 1, 101);
            const auto actual = pf_line_new(lines, n, 100, n + 1, 101);
            assert(actual.id == expected.id && lines.order() == storage.order());
            assert(lines.size() == storage.size());
            assert(lines.last_allocation_diagnostic().status ==
                   storage.last_allocation_diagnostic().status);
        }
    }
}

void line_limit_during_creation() {
    for (const auto workspace : {0u, 1u}) {
        DrawingArena<LineRec> lines(drawing_bound_from_declared_count<LineRec>(5, workspace));
        // Index the saved references by creation number, starting at one.
        std::array<Line, 13> saved{};
        const auto check_order = [&](const DrawingArena<LineRec>& arena,
                                     std::initializer_list<int> expected) {
            assert(arena.order().size() == expected.size());
            assert(arena.occupied_slots() == expected.size());
            auto it = arena.order().begin();
            for (const int n : expected) {
                assert(*it == saved[n].id && arena.alive(saved[n].id));
                ++it;
            }
        };
        // Recorded on TradingView (DRW reading).
        // With max_lines_count = 5, after 11 creations on one bar line.all
        // kept 7–11. Saved lines 1–5 read na for x1, y1, x2 and y2, also
        // after replacing line 10 and on the next bar.
        const auto check_trimmed = [&](DrawingArena<LineRec>& arena) {
            for (int n = 1; n <= 5; ++n) {
                assert(is_na(pf_line_get_x1(arena, saved[n])));
                assert(is_na(pf_line_get_y1(arena, saved[n])));
                assert(is_na(pf_line_get_x2(arena, saved[n])));
                assert(is_na(pf_line_get_y2(arena, saved[n])));
            }
        };
        const auto check_coordinates = [](DrawingArena<LineRec>& arena, Line line,
                                          std::int64_t x1, double y1, std::int64_t x2, double y2) {
            assert(pf_line_get_x1(arena, line) == x1);
            assert(pf_line_get_y1(arena, line) == y1);
            assert(pf_line_get_x2(arena, line) == x2);
            assert(pf_line_get_y2(arena, line) == y2);
        };

        // Recorded on TradingView (DRW reading).
        // With max_lines_count = 5, line.all kept 1–10 after ten creations
        // on one bar. Creation 11 left 7, 8, 9, 10, 11. The new line was
        // drawn from (5225, 264.25) to (5250, 265.75).
        for (int n = 1; n <= 10; ++n)
            saved[n] = pf_line_new(lines, n, 100, n + 1, 101);
        check_order(lines, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
        saved[11] = pf_line_new(lines, 5225, 264.25, 5250, 265.75);
        check_order(lines, {7, 8, 9, 10, 11});
        check_trimmed(lines);
        check_coordinates(lines, saved[11], 5225, 264.25, 5250, 265.75);
        assert(lines.size() == 11 && lines.last_allocation_diagnostic().status == DrawingAllocationStatus::ok);

        // Recorded on TradingView (DRW reading).
        // With max_lines_count = 5, deleting line 10 after 11 creations
        // on one bar left 7, 8, 9, 11 in line.all.
        pf_line_delete(lines, saved[10]);
        check_order(lines, {7, 8, 9, 11});
        // Recorded on TradingView (DRW reading).
        // With max_lines_count = 5, creation 12 on that bar left 7, 8, 9,
        // 11, 12 in line.all. Line 12 ran from (5226, 268.25) to
        // (5251, 269.75). Line 11 kept its coordinates. The next bar
        // showed the same list and coordinates.
        saved[12] = pf_line_new(lines, 5226, 268.25, 5251, 269.75);
        const auto check_final = [&](DrawingArena<LineRec>& arena) {
            check_order(arena, {7, 8, 9, 11, 12});
            check_trimmed(arena);
            check_coordinates(arena, saved[11], 5225, 264.25, 5250, 265.75);
            check_coordinates(arena, saved[12], 5226, 268.25, 5251, 269.75);
        };
        check_final(lines);
        assert(lines.size() == 12 && lines.last_allocation_diagnostic().status == DrawingAllocationStatus::ok);
        // The next bar starts with the committed arena.
        auto next_bar = lines;
        check_final(next_bar);
    }
}

// The oldest visible creation number after each call fixes the entire
// ordered list: every subsequent line up to the new one is still live.
void check_line_sequence(int limit, const std::array<int, 16>& oldest) {
    DrawingArena<LineRec> lines(drawing_bound_from_declared_count<LineRec>(limit));
    std::array<Line, 17> saved{};
    const auto check = [&](DrawingArena<LineRec>& arena, int last) {
        const int first = oldest[last - 1];
        assert(arena.order().size() == static_cast<std::size_t>(last - first + 1));
        // Recorded on TradingView (DRW2 reading).
        // With 16 creations on one bar, limit 3 left 7–9 at creation 9
        // and 13–15 at 15; limit 7 left 7–13 at 13. Each line removed
        // from line.all read na in all four fields. Each new line appeared
        // with its original coordinates, as did the other surviving lines.
        for (int n = 1; n < first; ++n) {
            assert(is_na(pf_line_get_x1(arena, saved[n])));
            assert(is_na(pf_line_get_y1(arena, saved[n])));
            assert(is_na(pf_line_get_x2(arena, saved[n])));
            assert(is_na(pf_line_get_y2(arena, saved[n])));
        }
        for (int n = first; n <= last; ++n) {
            assert(arena.order()[n - first] == saved[n].id);
            assert(pf_line_get_x1(arena, saved[n]) == n);
            assert(pf_line_get_y1(arena, saved[n]) == 100.25 + n);
            assert(pf_line_get_x2(arena, saved[n]) == n + 20);
            assert(pf_line_get_y2(arena, saved[n]) == 101.75 + n);
        }
    };
    for (int n = 1; n <= 16; ++n) {
        saved[n] = pf_line_new(lines, n, 100.25 + n, n + 20, 101.75 + n);
        assert(!is_na(saved[n]));
        check(lines, n);
    }
    auto next_bar = lines;
    check(next_bar, 16);
}

} // namespace

int main() {
    // Recorded on TradingView (DRW2 reading).
    // With max_lines_count = 3 and 16 creations on one bar, line.all
    // grew to 1–8, kept 7–9 at creation 9, grew to 7–14, then kept
    // 13–15 at creation 15. The bar and the next bar ended with 13–16.
    check_line_sequence(3, {1, 1, 1, 1, 1, 1, 1, 1, 7, 7, 7, 7, 7, 7, 13, 13});
    // Recorded on TradingView (DRW2 reading).
    // With max_lines_count = 7 and 16 creations on one bar, line.all
    // grew to 1–12, kept 7–13 at creation 13 and grew to 7–16.
    // The next bar kept 7–16.
    check_line_sequence(7, {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 7, 7, 7, 7});
    line_limit_during_creation();
    label_checkpoint_at_capacity();
    zero_line_declaration();

    // Kept at the earlier value: no TradingView reading yet.
    // B=1 plus one independently accounted pending record.
    DrawingArena<LineRec> arena(drawing_bound(1, 1));
    const auto first = drawing_test::line(arena, 10, 1010.0);
    const auto pending = drawing_test::line(arena, 20, 1020.0);
    const DrawingArena<LineRec> checkpoint = arena;
    LineRec& sink_source = arena.at(first.id);
    sink_source.ext_l = true;
    const auto rejected = arena.try_alloc(
        LineRec{30, 31, 1030.0, 1031.0, XLoc::bar_index, false, false, true});
    assert(!rejected.id);
    assert(rejected.diagnostic.status == DrawingAllocationStatus::drawing_slot_bound_exceeded);
    assert(rejected.diagnostic.kind == DrawingKind::line);
    assert(rejected.diagnostic.configured_bound == 1);
    assert(rejected.diagnostic.pending_creation_slots == 1);
    assert(rejected.diagnostic.required_slots == 3);
    assert(arena.size() == 2);
    assert(arena.occupied_slots() == 2);
    assert(arena.order().size() == 2);
    assert(arena.order()[0] == first.id && arena.order()[1] == pending.id);
    // The unsuccessful status preserves the existing borrow interval too.
    assert(sink_source.ext_l);
    assert(checkpoint.at(first.id).ext_l == false);
    pf_line_delete(arena, pending);
    const auto next = drawing_test::line(arena, 40, 1040.0);
    assert(next.id == 2);
    assert(pf_line_get_x1(arena, first) == 10);

    // Kept at the earlier value: no TradingView reading yet.
    DrawingArena<BoxRec> zero(drawing_bound(0, 0));
    const auto result = zero.try_alloc(BoxRec{1, 3, 2.0, 4.0, XLoc::bar_index, true});
    assert(!result.id && result.diagnostic.required_slots == 1);
    assert(result.diagnostic.status == DrawingAllocationStatus::drawing_slot_bound_exceeded);
    assert(zero.size() == 0 && zero.order().empty());
}
