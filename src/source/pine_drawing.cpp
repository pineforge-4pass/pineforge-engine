// The lines, boxes, labels and linefills of a script: what its calls do, the long
// part of their arenas and what saves and loads them. Compiled here once, and no
// longer in every script that draws (include/pineforge/drawing.hpp).
#define PINEFORGE_DRAWINGS_IN_LIBRARY 1
#include <pineforge/detail/drawing_calls.hpp>
#include <pineforge/save/drawing.hpp>

namespace pineforge {

// What the header declares as compiled elsewhere.
#define PF_DRAWINGS_COMPILED_HERE(Rec)                                                   \
    template DrawingArena<Rec>::DrawingArena(int);                                       \
    template DrawingArena<Rec>::DrawingArena(StandingDrawings);                          \
    template DrawingArena<Rec>::DrawingArena(const DrawingArena<Rec>&);                  \
    template DrawingArena<Rec>::DrawingArena(DrawingArena<Rec>&&);                       \
    template DrawingArena<Rec>::~DrawingArena();                                         \
    template DrawingArena<Rec>& DrawingArena<Rec>::operator=(const DrawingArena<Rec>&);  \
    template DrawingArena<Rec>& DrawingArena<Rec>::operator=(DrawingArena<Rec>&&);       \
    template std::int32_t DrawingArena<Rec>::alloc(Rec);                                 \
    template void DrawingArena<Rec>::erase(std::int32_t);                                \
    template bool DrawingArena<Rec>::find_alive(std::int32_t) const;                     \
    template const std::deque<std::int32_t>& DrawingArena<Rec>::bound_order() const
// The form with a fixed number of places, which linefills don't have.
#define PF_BOUND_DRAWINGS_COMPILED_HERE(Rec)                                             \
    template DrawingArena<Rec>::DrawingArena(DrawingBoundConfig);                        \
    template DrawingAllocationResult DrawingArena<Rec>::try_alloc(Rec)

PF_DRAWINGS_COMPILED_HERE(LineRec);
PF_DRAWINGS_COMPILED_HERE(BoxRec);
PF_DRAWINGS_COMPILED_HERE(LabelRec);
PF_DRAWINGS_COMPILED_HERE(LinefillRec);
PF_BOUND_DRAWINGS_COMPILED_HERE(LineRec);
PF_BOUND_DRAWINGS_COMPILED_HERE(BoxRec);
PF_BOUND_DRAWINGS_COMPILED_HERE(LabelRec);

namespace save {

#define PF_DRAWINGS_SAVED_HERE(Rec) \
    void Kind<DrawingArena<Rec>>::write(Writer& out, const DrawingArena<Rec>& arena) { DrawingsKind<Rec>::write(out, arena); } \
    void Kind<DrawingArena<Rec>>::read(Reader& in, DrawingArena<Rec>& arena) { DrawingsKind<Rec>::read(in, arena); } \
    static_assert(has_line<ByHand<DrawingArena<Rec>>>, "the line of these drawings stands in the header")

PF_DRAWINGS_SAVED_HERE(LineRec);
PF_DRAWINGS_SAVED_HERE(BoxRec);
PF_DRAWINGS_SAVED_HERE(LabelRec);
PF_DRAWINGS_SAVED_HERE(LinefillRec);

} // namespace save

} // namespace pineforge
