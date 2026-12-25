#pragma once
// What a script's calls for its lines, boxes, labels and linefills do. The
// library compiles this once (src/source/pine_drawing.cpp), so no strategy reads
// it. A program that links the kernel alone gets it from drawing.hpp, which says
// how ("where the code is").
#include <pineforge/drawing.hpp>

#ifdef PINEFORGE_DRAWINGS_IN_HEADER
#define PF_DRAWING_CALL inline
#else
#define PF_DRAWING_CALL
#endif

namespace pineforge {

// ============================ line ==========================================
PF_DRAWING_CALL Line pf_line_new(DrawingArena<LineRec>& a, int64_t x1, double y1, int64_t x2, double y2,
                                 XLoc xloc, bool el, bool er) {
    // *_new(na,na,na,na) allocates a LIVE record with na coords (NOT a na handle).
    return detail::drawing_builtin_allocate<Line>(
        a, LineRec{ x1, x2, y1, y2, xloc, el, er, true });
}
PF_DRAWING_CALL Line pf_line_new_pts(DrawingArena<LineRec>& a, ChartPoint p1, ChartPoint p2, XLoc xloc) {
    return detail::drawing_builtin_allocate<Line>(
        a, LineRec{ pf_point_x(p1, xloc), pf_point_x(p2, xloc),
                    p1.price, p2.price, xloc, false, false, true });
}

PF_DRAWING_CALL int64_t pf_line_get_x1(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::get(a, h, &LineRec::x1); }
PF_DRAWING_CALL int64_t pf_line_get_x2(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::get(a, h, &LineRec::x2); }
PF_DRAWING_CALL double  pf_line_get_y1(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::get(a, h, &LineRec::y1); }
PF_DRAWING_CALL double  pf_line_get_y2(DrawingArena<LineRec>& a, Line h) { return detail::DrawingBuiltinAccess::get(a, h, &LineRec::y2); }

PF_DRAWING_CALL void pf_line_set_x1(DrawingArena<LineRec>& a, Line h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x1 = v; }); }
PF_DRAWING_CALL void pf_line_set_x2(DrawingArena<LineRec>& a, Line h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x2 = v; }); }
PF_DRAWING_CALL void pf_line_set_y1(DrawingArena<LineRec>& a, Line h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.y1 = v; }); }
PF_DRAWING_CALL void pf_line_set_y2(DrawingArena<LineRec>& a, Line h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.y2 = v; }); }
PF_DRAWING_CALL void pf_line_set_xy1(DrawingArena<LineRec>& a, Line h, int64_t x, double y) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x1 = x; r.y1 = y; });
}
PF_DRAWING_CALL void pf_line_set_xy2(DrawingArena<LineRec>& a, Line h, int64_t x, double y) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x2 = x; r.y2 = y; });
}
PF_DRAWING_CALL void pf_line_set_first_point(DrawingArena<LineRec>& a, Line h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x1 = pf_point_x(p, r.xloc); r.y1 = p.price; });
}
PF_DRAWING_CALL void pf_line_set_second_point(DrawingArena<LineRec>& a, Line h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x2 = pf_point_x(p, r.xloc); r.y2 = p.price; });
}
PF_DRAWING_CALL void pf_line_set_xloc(DrawingArena<LineRec>& a, Line h, int64_t x1, int64_t x2, XLoc xloc) {
    // REINTERPRET: stores new numbers + flag; does NOT convert coord spaces (spec §3.9).
    detail::DrawingBuiltinAccess::edit(a, h, [=](LineRec& r) { r.x1 = x1; r.x2 = x2; r.xloc = xloc; });
}

PF_DRAWING_CALL double pf_line_get_price(DrawingArena<LineRec>& a, Line h, int64_t x) {
    // A missing line reads as the na record, so its price is na.
    return detail::DrawingBuiltinAccess::get(a, h, [x](const LineRec& r) {
        if (r.xloc == XLoc::bar_time)                 // bar_time lines are an argument error
            detail::drawing_argument_error("line.get_price", "xloc",
                                           DiagnosticCode::index_required,
                                           "line.get_price requires xloc.bar_index");
        if (r.x1 == r.x2) return na<double>();              // degenerate vertical -> na
        return r.y1 + (r.y2 - r.y1) / (double)(r.x2 - r.x1) * (double)(x - r.x1); // infinite line, ignores extend
    });
}

PF_DRAWING_CALL Line pf_line_copy(DrawingArena<LineRec>& a, Line h) {
    return detail::drawing_builtin_copy(a, h);
}

// ============================ box ===========================================
PF_DRAWING_CALL Box pf_box_new(DrawingArena<BoxRec>& a, int64_t left, double top, int64_t right, double bottom,
                               XLoc xloc) {
    return detail::drawing_builtin_allocate<Box>(
        a, BoxRec{ left, right, top, bottom, xloc, true });
}
PF_DRAWING_CALL Box pf_box_new_pts(DrawingArena<BoxRec>& a, ChartPoint top_left, ChartPoint bottom_right,
                                   XLoc xloc) {
    return detail::drawing_builtin_allocate<Box>(
        a, BoxRec{ pf_point_x(top_left, xloc), pf_point_x(bottom_right, xloc),
                   top_left.price, bottom_right.price, xloc, true });
}

PF_DRAWING_CALL int64_t pf_box_get_left  (DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::get(a, h, &BoxRec::left); }
PF_DRAWING_CALL int64_t pf_box_get_right (DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::get(a, h, &BoxRec::right); }
PF_DRAWING_CALL double  pf_box_get_top   (DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::get(a, h, &BoxRec::top); }
PF_DRAWING_CALL double  pf_box_get_bottom(DrawingArena<BoxRec>& a, Box h) { return detail::DrawingBuiltinAccess::get(a, h, &BoxRec::bottom); }

PF_DRAWING_CALL void pf_box_set_left  (DrawingArena<BoxRec>& a, Box h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.left = v; }); }
PF_DRAWING_CALL void pf_box_set_right (DrawingArena<BoxRec>& a, Box h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.right = v; }); }
PF_DRAWING_CALL void pf_box_set_top   (DrawingArena<BoxRec>& a, Box h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.top = v; }); }
PF_DRAWING_CALL void pf_box_set_bottom(DrawingArena<BoxRec>& a, Box h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.bottom = v; }); }
PF_DRAWING_CALL void pf_box_set_lefttop(DrawingArena<BoxRec>& a, Box h, int64_t left, double top) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.left = left; r.top = top; });
}
PF_DRAWING_CALL void pf_box_set_rightbottom(DrawingArena<BoxRec>& a, Box h, int64_t right, double bottom) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.right = right; r.bottom = bottom; });
}
PF_DRAWING_CALL void pf_box_set_top_left_point(DrawingArena<BoxRec>& a, Box h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.left = pf_point_x(p, r.xloc); r.top = p.price; });
}
PF_DRAWING_CALL void pf_box_set_bottom_right_point(DrawingArena<BoxRec>& a, Box h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.right = pf_point_x(p, r.xloc); r.bottom = p.price; });
}
PF_DRAWING_CALL void pf_box_set_xloc(DrawingArena<BoxRec>& a, Box h, int64_t left, int64_t right, XLoc xloc) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](BoxRec& r) { r.left = left; r.right = right; r.xloc = xloc; });
}

PF_DRAWING_CALL Box pf_box_copy(DrawingArena<BoxRec>& a, Box h) {
    return detail::drawing_builtin_copy(a, h);
}

// ============================ label =========================================
PF_DRAWING_CALL Label pf_label_new(DrawingArena<LabelRec>& a, int64_t x, double y, std::string text,
                                   XLoc xloc, YLoc yloc) {
    return detail::drawing_builtin_allocate<Label>(
        a, LabelRec{ x, y, xloc, yloc, std::move(text), true });
}
PF_DRAWING_CALL Label pf_label_new_pt(DrawingArena<LabelRec>& a, ChartPoint point, std::string text,
                                      YLoc yloc) {
    // A point label takes the point's bar index and price, with xloc.bar_index.
    return pf_label_new(a, point.index, point.price, std::move(text), XLoc::bar_index, yloc);
}

PF_DRAWING_CALL int64_t     pf_label_get_x(DrawingArena<LabelRec>& a, Label h)    { return detail::DrawingBuiltinAccess::get(a, h, &LabelRec::x); }
PF_DRAWING_CALL double      pf_label_get_y(DrawingArena<LabelRec>& a, Label h)    { return detail::DrawingBuiltinAccess::get(a, h, &LabelRec::y); }
PF_DRAWING_CALL std::string pf_label_get_text(DrawingArena<LabelRec>& a, Label h) { return detail::DrawingBuiltinAccess::get(a, h, &LabelRec::text); }

PF_DRAWING_CALL void pf_label_set_x(DrawingArena<LabelRec>& a, Label h, int64_t v) { detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.x = v; }); }
PF_DRAWING_CALL void pf_label_set_y(DrawingArena<LabelRec>& a, Label h, double v)  { detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.y = v; }); }
PF_DRAWING_CALL void pf_label_set_xy(DrawingArena<LabelRec>& a, Label h, int64_t x, double y) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.x = x; r.y = y; });
}
PF_DRAWING_CALL void pf_label_set_point(DrawingArena<LabelRec>& a, Label h, ChartPoint p) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.x = pf_point_x(p, r.xloc); r.y = p.price; });
}
PF_DRAWING_CALL void pf_label_set_xloc(DrawingArena<LabelRec>& a, Label h, int64_t x, XLoc xloc) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.x = x; r.xloc = xloc; });
}
PF_DRAWING_CALL void pf_label_set_yloc(DrawingArena<LabelRec>& a, Label h, YLoc yloc) {
    detail::DrawingBuiltinAccess::edit(a, h, [=](LabelRec& r) { r.yloc = yloc; });
}
PF_DRAWING_CALL void pf_label_set_text(DrawingArena<LabelRec>& a, Label h, std::string text) {
    detail::DrawingBuiltinAccess::edit(a, h, detail::DrawingTextEdit{text});
}

PF_DRAWING_CALL Label pf_label_copy(DrawingArena<LabelRec>& a, Label h) {
    return detail::drawing_builtin_copy(a, h);
}

// ============================ linefill ======================================
PF_DRAWING_CALL Line pf_linefill_get_line1(DrawingArena<LinefillRec>& a, Linefill h) {
    return Line{ detail::DrawingBuiltinAccess::get(a, h, &LinefillRec::line1) };
}
PF_DRAWING_CALL Line pf_linefill_get_line2(DrawingArena<LinefillRec>& a, Linefill h) {
    return Line{ detail::DrawingBuiltinAccess::get(a, h, &LinefillRec::line2) };
}

PF_DRAWING_CALL void pf_linefills_follow(DrawingArena<LinefillRec>& fills, const DrawingArena<LineRec>& lines) {
    const auto gone = [&](std::int32_t line) { return line >= 0 && !lines.alive(line); };
    std::vector<std::int32_t> without;
    for (const auto id : fills.order()) {
        const auto fill = detail::DrawingBuiltinAccess::read(fills, Linefill{id});
        if (gone(fill->line1) || gone(fill->line2)) without.push_back(id);
    }
    for (const auto id : without) fills.erase(id);
}

} // namespace pineforge

#undef PF_DRAWING_CALL
