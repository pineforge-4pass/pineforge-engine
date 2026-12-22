#include <pineforge/drawing.hpp>

#include <cstddef>
#include <iostream>
#include <string>
#include <utility>

using namespace pineforge;

namespace {

int failures = 0;

void check(bool ok, const char* kind, const char* what) {
    if (!ok) {
        std::cerr << "FAIL " << kind << ": " << what << '\n';
        ++failures;
    }
}

template<class Rec>
bool live_count(const DrawingArena<Rec>& arena, std::size_t expected) {
    return arena.order().size() == expected && arena.occupied_slots() == expected;
}

template<class Rec, class Handle, class Delete, class Copy, class Fields>
void deleted_copy(const char* kind, DrawingArena<Rec>& arena, Handle source,
                  Delete erase, Copy copy, Fields fields) {
    check(live_count(arena, 1) && arena.alive(source.id), kind, "one live before delete");
    erase(arena, source);
    check(live_count(arena, 0) && !arena.alive(source.id), kind, "none live after delete");

    const Handle result = copy(arena, source);
    check(live_count(arena, 1) && arena.order().front() == result.id
          && arena.alive(result.id) && !arena.alive(source.id), kind, "only the copy is live");
    check(arena.alive(result.id) && fields(*std::as_const(arena).at(result.id)),
          kind, "copy lost the last live fields");
}

template<class Config>
void deleted_drawings(Config config) {
    DrawingArena<LineRec> lines(config);
    const Line line = pf_line_new(lines, 2, 3.5, 4, 5.5, XLoc::bar_time, true, false);
    pf_line_set_xy2(lines, line, 8, 9.5);
    deleted_copy("line", lines, line, pf_line_delete, pf_line_copy, [](const LineRec& r) {
        return r.x1 == 2 && r.y1 == 3.5 && r.x2 == 8 && r.y2 == 9.5
            && r.xloc == XLoc::bar_time && r.ext_l && !r.ext_r;
    });

    DrawingArena<BoxRec> boxes(config);
    const Box box = pf_box_new(boxes, 1, 20, 5, 10, XLoc::bar_time);
    pf_box_set_lefttop(boxes, box, 3, 25);
    deleted_copy("box", boxes, box, pf_box_delete, pf_box_copy, [](const BoxRec& r) {
        return r.left == 3 && r.top == 25 && r.right == 5 && r.bottom == 10
            && r.xloc == XLoc::bar_time;
    });

    DrawingArena<LabelRec> labels(config);
    const Label label = pf_label_new(labels, 7, 11, "first", XLoc::bar_time, YLoc::belowbar);
    const std::string text = std::string(64, 'x') + '\0' + "last";
    pf_label_set_text(labels, label, text);
    deleted_copy("label", labels, label, pf_label_delete, pf_label_copy, [&](const LabelRec& r) {
        return r.x == 7 && r.y == 11 && r.xloc == XLoc::bar_time
            && r.yloc == YLoc::belowbar && r.text == text;
    });
}

void retired_copy() {
    DrawingArena<LineRec> lines(drawing_bound_from_declared_count<LineRec>(1, 0));
    const Line first = pf_line_new(lines, 1, 2, 3, 4);
    pf_line_set_y2(lines, first, 12);
    for (int i = 0; i < 6; ++i) pf_line_new(lines, i, 20, i + 1, 30);
    check(live_count(lines, 1) && !lines.alive(first.id), "line", "cap retired the first batch");
    const Line copy = pf_line_copy(lines, first);
    check(live_count(lines, 2) && lines.alive(copy.id) && !lines.alive(first.id)
          && pf_line_get_y2(lines, copy) == 12, "line", "retired fields after slot reuse");
}

template<class Config>
void copy_at_collection(Config config) {
    DrawingArena<LineRec> lines(config);
    const Line first = pf_line_new(lines, 1, 2, 3, 4);
    for (int i = 0; i < 4; ++i) pf_line_new(lines, i, 20, i + 1, 30);
    const Line copy = pf_line_copy(lines, first);
    check(live_count(lines, 1) && !lines.alive(first.id) && lines.alive(copy.id)
          && pf_line_get_y2(lines, copy) == 4, "line", "collection must leave the new copy live");
}

void sparse_deletes() {
    DrawingArena<BoxRec> boxes(drawing_bound(257, 0));
    const Box first = pf_box_new(boxes, 1, 2, 3, 0);
    for (int i = 1; i < 256; ++i) pf_box_new(boxes, i, 5, i + 1, 0);
    const Box last = pf_box_new(boxes, 7, 8, 9, 0);
    pf_box_delete(boxes, first);
    const auto saved = boxes;
    pf_box_delete(boxes, last);
    const Box high = pf_box_copy(boxes, last);
    const Box low = pf_box_copy(boxes, first);
    check(boxes.alive(high.id) && pf_box_get_top(boxes, high) == 8
          && boxes.alive(low.id) && pf_box_get_top(boxes, low) == 2,
          "box", "widely separated released IDs must retain distinct fields");
    boxes = saved;
    pf_box_set_top(boxes, last, 19);
    pf_box_delete(boxes, last);
    const Box replay = pf_box_copy(boxes, last);
    check(boxes.alive(replay.id) && pf_box_get_top(boxes, replay) == 19,
          "box", "restored branch must copy its own final fields");
}

// Keep the field checks runnable against headers predating the diagnostic.
// An unavailable measurement is a failure, never evidence of zero growth.
template<class Arena>
void replay_archive(Arena&, ...) {
    check(false, "label", "NOT COMPARED: expected archive_bytes(), header has no byte reader");
}

template<class Arena>
auto replay_archive(Arena& labels, int) -> decltype(labels.archive_bytes(), void()) {
    // Give the saved arena a real archive. Otherwise each replay would
    // create a new file and could not leak into the checkpoint's file.
    const Label seed = pf_label_new(labels, 1, 2, "seed");
    pf_label_delete(labels, seed);
    const Label source = pf_label_new(labels, 7, 11, "initial", XLoc::bar_time, YLoc::belowbar);
    const std::string text = std::string(257, 'v') + '\0' + "final";
    pf_label_set_text(labels, source, text);
    const auto saved = labels;
    const auto prefix = saved.archive_bytes();

    pf_label_delete(labels, source);
    const auto one_more = labels.archive_bytes();
    check(prefix > 0 && one_more >= prefix + text.size(), "label", "archive includes the text");
    Label copy;
    for (int i = 0; i < 1000; ++i) {
        labels = saved;
        check(labels.archive_bytes() == prefix, "label", "restore retained replay bytes");
        pf_label_delete(labels, source);
        copy = pf_label_copy(labels, source);
        check(labels.archive_bytes() == one_more, "label", "replay grew beyond one record");
    }
    check(labels.alive(copy.id) && pf_label_get_x(labels, copy) == 7
          && pf_label_get_y(labels, copy) == 11 && pf_label_get_text(labels, copy) == text
          && labels.at(copy.id)->xloc == XLoc::bar_time && labels.at(copy.id)->yloc == YLoc::belowbar,
          "label", "last replay lost the final fields");
}

} // namespace

int main() {
    deleted_drawings(drawing_bound(1, 0));
    deleted_drawings(1);
    retired_copy();
    copy_at_collection(0);
    copy_at_collection(drawing_bound_from_declared_count<LineRec>(0, 0));
    sparse_deletes();
    ScriptCachePolicy policy;
    policy.resident_bytes = 1;
    ScriptCacheScope scope(policy);
    DrawingArena<LabelRec> labels(drawing_bound(1, 0));
    replay_archive(labels, 0);
    return failures == 0 ? 0 : 1;
}
