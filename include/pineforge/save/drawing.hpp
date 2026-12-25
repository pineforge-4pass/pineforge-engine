#pragma once
// Lines, boxes, labels, linefills and polylines. A script holds a drawing by its
// number, so every drawing comes back under the number that it had, and the next
// new one gets the number that it would have got.
#include <pineforge/drawing.hpp>
#include <pineforge/save/value.hpp>

#include <cstddef>
#include <cstdint>
#include <tuple>
#include <utility>

namespace pineforge::save {

// Line alone is the line of a type here.
PF_SAVED(pineforge::Line, id);
PF_SAVED(pineforge::Box, id);
PF_SAVED(pineforge::Label, id);
PF_SAVED(pineforge::Linefill, id);
PF_SAVED(ChartPoint, index, time, price);

PF_SAVED(LineRec, x1, x2, y1, y2, xloc, ext_l, ext_r, alive);
PF_SAVED(BoxRec, left, right, top, bottom, xloc, alive);
PF_SAVED(LabelRec, x, y, xloc, yloc, text, alive);
PF_SAVED(LinefillRec, line1, line2, alive);

PF_SAVED_BY_HAND(DrawingArena<LineRec>, recs_);
PF_SAVED_BY_HAND(DrawingArena<BoxRec>, recs_);
PF_SAVED_BY_HAND(DrawingArena<LabelRec>, recs_);
PF_SAVED_BY_HAND(DrawingArena<LinefillRec>, recs_);
PF_SAVED_NOT(DrawingArena<LineRec>, order_, "the numbers of the drawings that stand, given out again by the reader");
PF_SAVED_NOT(DrawingArena<LineRec>, cap_, "from the script");
PF_SAVED_NOT(DrawingArena<LineRec>, bound_, "an arena with a fixed number of places is not saved");
PF_SAVED_NOT(DrawingArena<LineRec>, bound_config_, "an arena with a fixed number of places is not saved");
PF_SAVED_NOT(DrawingArena<LineRec>, stale_sink_, "where a write to a removed drawing goes");
PF_SAVED_NOT(DrawingArena<LineRec>, last_allocation_diagnostic_, "an arena with a fixed number of places is not saved");

// How many drawings an arena has made, and those that it still knows. An arena of
// standing drawings knows those that stand. Any other also knows the removed ones,
// because a script can copy them.
//
// Where a drawing lies, in memory or in a work file, is not saved.
template<class Rec>
struct DrawingsKind {
    using Arena = DrawingArena<Rec>;
    static constexpr bool built_in = detail::is_builtin_drawing_record_v<Rec>;
    struct Number {
        std::int32_t id;
    };

    static void write(Writer& out, const Arena& arena) {
        if (arena.is_bound()) throw Refused("drawings that have a fixed number of places are not saved");
        const std::int32_t made = arena.size();
        out.number(made);
        const auto one = [&out, &arena](std::int32_t id) {
            out.number(id);
            if constexpr (built_in) {
                const Rec drawing = detail::DrawingBuiltinAccess::copy_source(arena, Number{id});
                save::write(out, drawing);
            } else {
                save::write(out, arena.at(id));
            }
        };
        bool only_standing = false;
        if constexpr (built_in) only_standing = std::get<0>(tie_by_hand(arena)).forgets();
        if (only_standing) {
            out.count(arena.order().size());
            for (const std::int32_t id : arena.order()) one(id);
        } else {
            out.count(static_cast<std::size_t>(made));
            for (std::int32_t id = 0; id < made; ++id) one(id);
        }
    }

    // Every drawing is made again, one after the other, and removed again if it
    // doesn't stand. So the arena counts on as before.
    static void read(Reader& in, Arena& arena) {
        // An arena that is moved from is empty and keeps its kind.
        { const Arena before(std::move(arena)); }
        const auto made = in.number<std::int32_t>();
        const auto make = [&arena](Rec drawing) {
            const bool stands = drawing.alive;
            const auto id = arena.alloc(std::move(drawing));
            if (!stands) arena.erase(id);
        };
        const auto make_removed_until = [&arena, &make](std::int32_t id) {
            while (arena.size() < id) {
                Rec drawing{};
                drawing.alive = false;
                make(std::move(drawing));
            }
        };
        for (std::size_t left = in.count(); left; --left) {
            const auto id = in.number<std::int32_t>();
            if (id < arena.size() || id >= made)
                throw Refused("the saved state holds a drawing with a number that it can't have");
            make_removed_until(id);
            Rec drawing{};
            save::read(in, drawing);
            make(std::move(drawing));
        }
        make_removed_until(made);
    }
};
// A record of the script's own, as the one of a polyline.
template<class Rec>
struct Kind<DrawingArena<Rec>> : DrawingsKind<Rec> {};

#ifndef PINEFORGE_DRAWINGS_IN_HEADER
// The four kinds that every script has are saved and loaded by src/source/pine_drawing.cpp.
PF_SAVED_APART(DrawingArena<LineRec>);
PF_SAVED_APART(DrawingArena<BoxRec>);
PF_SAVED_APART(DrawingArena<LabelRec>);
PF_SAVED_APART(DrawingArena<LinefillRec>);
#endif

} // namespace pineforge::save
