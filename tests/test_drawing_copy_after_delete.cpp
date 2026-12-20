#include <pineforge/drawing.hpp>

#include <array>
#include <cstdint>
#include <deque>
#include <iostream>
#include <string>

using namespace pineforge;

namespace {

int failures = 0;

bool check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << "FAIL " << message << '\n';
        ++failures;
    }
    return ok;
}

template<class Rec, class Handle>
bool only_copy(const DrawingArena<Rec>& arena, Handle source, Handle copy) {
    return !arena.alive(source.id) && arena.alive(copy.id)
        && arena.order().size() == 1 && arena.order().front() == copy.id;
}

void deleted_line() {
    DrawingArena<LineRec> lines;
    const Line line = pf_line_new(lines, 1, 10, 2, 15);
    pf_line_set_y2(lines, line, 20);
    pf_line_delete(lines, line);
    pf_line_set_xy1(lines, line, 3, 30);
    pf_line_set_xy2(lines, line, 4, 40);
    check(lines.order().empty(), "line.all before copy");
    const Line copy = pf_line_copy(lines, line);
    if (!check(only_copy(lines, line, copy), "line.all must contain only the new line")) return;
    check(pf_line_get_x1(lines, copy) == 1 && pf_line_get_y1(lines, copy) == 10
          && pf_line_get_x2(lines, copy) == 2 && pf_line_get_y2(lines, copy) == 20,
          "deleted line: expected (1, 10) to (2, 20)");
}

void deleted_box() {
    DrawingArena<BoxRec> boxes;
    const Box box = pf_box_new(boxes, 3, 40, 5, 10);
    pf_box_delete(boxes, box);
    pf_box_set_lefttop(boxes, box, 1, 80);
    pf_box_set_rightbottom(boxes, box, 7, 5);
    check(boxes.order().empty(), "box.all before copy");
    const Box copy = pf_box_copy(boxes, box);
    if (!check(only_copy(boxes, box, copy), "box.all must contain only the new box")) return;
    check(pf_box_get_left(boxes, copy) == 3 && pf_box_get_top(boxes, copy) == 40
          && pf_box_get_right(boxes, copy) == 5 && pf_box_get_bottom(boxes, copy) == 10,
          "deleted box: expected (3, 40) to (5, 10)");
}

void deleted_label() {
    DrawingArena<LabelRec> labels;
    const Label label = pf_label_new(labels, 6, 12, "initial");
    pf_label_set_text(labels, label, "last live");
    pf_label_delete(labels, label);
    pf_label_set_xy(labels, label, 8, 24);
    pf_label_set_text(labels, label, "too late");
    check(labels.order().empty(), "label.all before copy");
    const Label copy = pf_label_copy(labels, label);
    if (!check(only_copy(labels, label, copy), "label.all must contain only the new label")) return;
    check(pf_label_get_x(labels, copy) == 6 && pf_label_get_y(labels, copy) == 12
          && pf_label_get_text(labels, copy) == "last live",
          "deleted label: expected (6, 12) and last live");
}

void retired_label() {
    DrawingArena<LabelRec> labels(2);
    std::array<Label, 8> held;
    for (int i = 0; i < 8; ++i) {
        if (i == 7) check(labels.order().size() == 7, "label.all before the eighth label");
        held[i] = pf_label_new(labels, i + 1, 10 + i, "label " + std::to_string(i + 1));
    }
    for (int i = 0; i < 6; ++i)
        check(!labels.alive(held[i].id), "the eighth label must retire the first six");
    const auto& all = labels.order();
    check(all == std::deque<std::int32_t>{held[6].id, held[7].id}, "label.all after retirement");
    const Label copy = pf_label_copy(labels, held[0]);
    if (!check(copy.id > held.back().id && labels.alive(copy.id) && !labels.alive(held[0].id)
               && all == std::deque<std::int32_t>{held[6].id, held[7].id, copy.id},
               "label.all must append the new label after both survivors")) return;
    check(pf_label_get_x(labels, copy) == 1 && pf_label_get_y(labels, copy) == 10
          && pf_label_get_text(labels, copy) == "label 1",
          "retired label: expected (1, 10) and label 1");
}

} // namespace

int main() {
    deleted_line();
    deleted_box();
    deleted_label();
    retired_label();
    return failures == 0 ? 0 : 1;
}
