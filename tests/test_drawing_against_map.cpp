// Every call that a script can make for a drawing, in any order, against a plain
// map from ID to record. Checkpoints are kept and gone back to, and arenas are
// moved. After every step the arena and the map have to give the same answers,
// wherever the arena keeps its drawings: in memory, in a file once the budget
// is full, or in slots.
#include <pineforge/drawing.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Rec>
using Handle = std::conditional_t<std::is_same_v<Rec, LineRec>, Line,
               std::conditional_t<std::is_same_v<Rec, BoxRec>, Box,
               std::conditional_t<std::is_same_v<Rec, LabelRec>, Label, Linefill>>>;
template<class Rec>
constexpr bool is_fill = std::is_same_v<Rec, LinefillRec>;

// ---- the arenas ------------------------------------------------------------
enum class Kind {
    standing,  // keeps only what stands
    ordinary,  // keeps a removed drawing for a copy of it, here without a count
    slots,     // has room for kSlots drawings
};
constexpr std::size_t kSlots = 60;

template<class Rec>
DrawingArena<Rec> arena_of(Kind kind) {
    if (kind == Kind::standing) return DrawingArena<Rec>{StandingDrawings{}};
    if constexpr (!is_fill<Rec>)
        if (kind == Kind::slots)
            return DrawingArena<Rec>(drawing_bound(static_cast<std::int32_t>(kSlots), 0));
    return DrawingArena<Rec>(std::numeric_limits<int>::max());
}

// ---- the calls, each on an arena and on a record of the map -----------------
std::string words(int i) {
    constexpr std::size_t lengths[] = {0, 9, 15, 16, 40, 700};
    return std::string(lengths[i % 6], static_cast<char>('a' + i % 26));
}
XLoc place(int i) { return i % 3 ? XLoc::bar_index : XLoc::bar_time; }

template<class Rec>
Rec record(int i) {
    if constexpr (std::is_same_v<Rec, LineRec>)
        return {i, i + 1, i + 0.5, i + 1.5, place(i), false, false, true};
    else if constexpr (std::is_same_v<Rec, BoxRec>) return {i, i + 1, i + 0.5, i + 1.5, place(i), true};
    else if constexpr (std::is_same_v<Rec, LabelRec>)
        return {i, i + 0.5, place(i), YLoc::price, words(i), true};
    else return {i, i + 1, true};
}

Line created(DrawingArena<LineRec>& a, const LineRec& r) {
    return pf_line_new(a, r.x1, r.y1, r.x2, r.y2, r.xloc);
}
Box created(DrawingArena<BoxRec>& a, const BoxRec& r) {
    return pf_box_new(a, r.left, r.top, r.right, r.bottom, r.xloc);
}
Label created(DrawingArena<LabelRec>& a, const LabelRec& r) {
    return pf_label_new(a, r.x, r.y, r.text, r.xloc, r.yloc);
}
Linefill created(DrawingArena<LinefillRec>& a, const LinefillRec& r) {
    return pf_linefill_new(a, Line{r.line1}, Line{r.line2});
}

void removed(DrawingArena<LineRec>& a, Line h) { pf_line_delete(a, h); }
void removed(DrawingArena<BoxRec>& a, Box h) { pf_box_delete(a, h); }
void removed(DrawingArena<LabelRec>& a, Label h) { pf_label_delete(a, h); }
void removed(DrawingArena<LinefillRec>& a, Linefill h) { pf_linefill_delete(a, h); }

Line copied(DrawingArena<LineRec>& a, Line h) { return pf_line_copy(a, h); }
Box copied(DrawingArena<BoxRec>& a, Box h) { return pf_box_copy(a, h); }
Label copied(DrawingArena<LabelRec>& a, Label h) { return pf_label_copy(a, h); }

ChartPoint point(int i) { return {i, std::int64_t{60000} * i, i * 0.25}; }
std::int64_t along(const ChartPoint& p, XLoc xloc) {
    return xloc == XLoc::bar_time ? p.time : p.index;
}

// `r` is a record of nobody where the drawing has gone.
void changed(DrawingArena<LineRec>& a, Line h, LineRec& r, int i) {
    const auto p = point(i);
    switch (i % 9) {
    case 0: pf_line_set_x1(a, h, -i); r.x1 = -i; break;
    case 1: pf_line_set_x2(a, h, i + 2); r.x2 = i + 2; break;
    case 2: pf_line_set_y1(a, h, i * 0.5); r.y1 = i * 0.5; break;
    case 3: pf_line_set_y2(a, h, -i * 0.5); r.y2 = -i * 0.5; break;
    case 4: pf_line_set_xy1(a, h, i, i * 0.75); r.x1 = i; r.y1 = i * 0.75; break;
    case 5: pf_line_set_xy2(a, h, i + 3, i * 1.25); r.x2 = i + 3; r.y2 = i * 1.25; break;
    case 6: pf_line_set_first_point(a, h, p); r.x1 = along(p, r.xloc); r.y1 = p.price; break;
    case 7: pf_line_set_second_point(a, h, p); r.x2 = along(p, r.xloc); r.y2 = p.price; break;
    default: pf_line_set_xloc(a, h, i, i + 5, place(i / 9));
             r.x1 = i; r.x2 = i + 5; r.xloc = place(i / 9);
    }
}
void changed(DrawingArena<BoxRec>& a, Box h, BoxRec& r, int i) {
    const auto p = point(i);
    switch (i % 9) {
    case 0: pf_box_set_left(a, h, -i); r.left = -i; break;
    case 1: pf_box_set_right(a, h, i + 2); r.right = i + 2; break;
    case 2: pf_box_set_top(a, h, i * 0.5); r.top = i * 0.5; break;
    case 3: pf_box_set_bottom(a, h, -i * 0.5); r.bottom = -i * 0.5; break;
    case 4: pf_box_set_lefttop(a, h, i, i * 0.75); r.left = i; r.top = i * 0.75; break;
    case 5: pf_box_set_rightbottom(a, h, i + 3, i * 1.25); r.right = i + 3; r.bottom = i * 1.25; break;
    case 6: pf_box_set_top_left_point(a, h, p); r.left = along(p, r.xloc); r.top = p.price; break;
    case 7: pf_box_set_bottom_right_point(a, h, p); r.right = along(p, r.xloc); r.bottom = p.price; break;
    default: pf_box_set_xloc(a, h, i, i + 5, place(i / 9));
             r.left = i; r.right = i + 5; r.xloc = place(i / 9);
    }
}
void changed(DrawingArena<LabelRec>& a, Label h, LabelRec& r, int i) {
    const auto p = point(i);
    switch (i % 8) {
    case 0: pf_label_set_x(a, h, -i); r.x = -i; break;
    case 1: pf_label_set_y(a, h, i * 0.5); r.y = i * 0.5; break;
    case 2: pf_label_set_xy(a, h, i, i * 0.75); r.x = i; r.y = i * 0.75; break;
    case 3: pf_label_set_point(a, h, p); r.x = along(p, r.xloc); r.y = p.price; break;
    case 4: pf_label_set_xloc(a, h, i, place(i / 8)); r.x = i; r.xloc = place(i / 8); break;
    case 5: pf_label_set_yloc(a, h, YLoc::abovebar); r.yloc = YLoc::abovebar; break;
    default: pf_label_set_text(a, h, words(i / 8)); r.text = words(i / 8);
    }
}
void changed(DrawingArena<LinefillRec>&, Linefill, LinefillRec&, int) {}  // Pine has no such call

// ---- the answers -----------------------------------------------------------
struct Answer {
    std::int64_t x1, x2;
    double y1, y2;
    std::string text;
};
bool same(double a, double b) { return (is_na(a) && is_na(b)) || a == b; }
bool operator==(const Answer& a, const Answer& b) {
    return a.x1 == b.x1 && a.x2 == b.x2 && same(a.y1, b.y1) && same(a.y2, b.y2) && a.text == b.text;
}
Answer answer(DrawingArena<LineRec>& a, Line h) {
    return {pf_line_get_x1(a, h), pf_line_get_x2(a, h), pf_line_get_y1(a, h), pf_line_get_y2(a, h), {}};
}
Answer answer(DrawingArena<BoxRec>& a, Box h) {
    return {pf_box_get_left(a, h), pf_box_get_right(a, h), pf_box_get_top(a, h),
            pf_box_get_bottom(a, h), {}};
}
Answer answer(DrawingArena<LabelRec>& a, Label h) {
    return {pf_label_get_x(a, h), 0, pf_label_get_y(a, h), 0, pf_label_get_text(a, h)};
}
Answer answer(DrawingArena<LinefillRec>& a, Linefill h) {
    return {pf_linefill_get_line1(a, h).id, pf_linefill_get_line2(a, h).id, 0, 0, {}};
}
Answer fields(const LineRec& r) { return {r.x1, r.x2, r.y1, r.y2, {}}; }
Answer fields(const BoxRec& r) { return {r.left, r.right, r.top, r.bottom, {}}; }
Answer fields(const LabelRec& r) { return {r.x, 0, r.y, 0, r.text}; }
Answer fields(const LinefillRec& r) { return {r.line1, r.line2, 0, 0, {}}; }
template<class Rec>
Answer nothing() {
    if constexpr (is_fill<Rec>) return {-1, -1, 0, 0, {}};
    else if constexpr (std::is_same_v<Rec, LabelRec>)
        return {na<std::int64_t>(), 0, na<double>(), 0, {}};
    else return {na<std::int64_t>(), na<std::int64_t>(), na<double>(), na<double>(), {}};
}

template<class Rec>
struct Model {
    // By ID. alive is false for one that was removed; a standing arena has none.
    std::map<int, Rec> records;
    std::vector<int> live;  // the IDs of those that stand, in their order
    int issued = 0;

    Rec* find(int id) {
        const auto it = records.find(id);
        return it == records.end() ? nullptr : &it->second;
    }
    bool alive(int id) {
        const auto* r = find(id);
        return r && r->alive;
    }
    void add(Rec r) {
        r.alive = true;
        records.emplace(issued, std::move(r));
        live.push_back(issued++);
    }
    void remove(int id, bool keeps) {
        if (!alive(id)) return;
        if (keeps) records.at(id).alive = false;
        else records.erase(id);
        live.erase(std::lower_bound(live.begin(), live.end(), id));
    }
};

template<class Rec>
struct Both {
    DrawingArena<Rec> arena;
    Model<Rec> model;
};

// A price on the infinite line through both ends, for x = 7.
void check_price(DrawingArena<LineRec>& a, Line h, const LineRec* r) {
    double got = 0;
    bool refused = false;
    try {
        got = pf_line_get_price(a, h, 7);
    } catch (const pine_drawing_error&) {
        refused = true;
    }
    if (r && r->alive && r->xloc == XLoc::bar_time) return require(refused, "a price along the time");
    const double want = !r || !r->alive || r->x1 == r->x2
        ? na<double>()
        : r->y1 + (r->y2 - r->y1) / (double)(r->x2 - r->x1) * (double)(7 - r->x1);
    require(!refused && same(got, want), "line.get_price");
}

template<class Rec>
void check(Both<Rec>& now, int id, Kind kind) {
    const Handle<Rec> h{id};
    const auto* r = now.model.find(id);
    // A removed linefill still names its lines where the arena keeps it.
    const bool answers = r && (r->alive || (is_fill<Rec> && kind != Kind::standing));
    require(now.arena.alive(id) == (r && r->alive), "alive");
    require(answer(now.arena, h) == (answers ? fields(*r) : nothing<Rec>()), "a getter");
}

template<class Rec>
void check_all(Both<Rec>& now, Kind kind) {
    const auto& order = now.arena.order();
    require(std::equal(order.begin(), order.end(), now.model.live.begin(), now.model.live.end()),
            "the order of the drawings");
    for (const auto& known : now.model.records) check(now, known.first, kind);
}

// A handle of no drawing at all.
template<class Rec>
void check_no_drawing(Both<Rec>& now, int id, [[maybe_unused]] int i) {
    const auto refuses = [](auto&& call) {
        try {
            call();
        } catch (const pine_drawing_error&) {
            return true;
        }
        return false;
    };
    const Handle<Rec> h{id};
    require(refuses([&] { (void)answer(now.arena, h); }), "a getter took a handle of no drawing");
    if constexpr (!is_fill<Rec>) {
        Rec nobody{};
        require(refuses([&] { changed(now.arena, h, nobody, i); }),
                "a setter took a handle of no drawing");
        require(copied(now.arena, h).id == -1, "a copy of no drawing");
    }
    removed(now.arena, h);
}

template<class Rec>
void run(Kind kind, std::size_t room, int steps, unsigned seed) {
    ScriptCachePolicy policy;
    policy.resident_bytes = room;
    ScriptCacheScope scope(policy);
    const bool keeps = kind != Kind::standing;
    Both<Rec> now{arena_of<Rec>(kind), {}};
    std::vector<Both<Rec>> saved;
    std::mt19937 dice(seed);
    const auto below = [&](std::size_t n) { return static_cast<int>(dice() % n); };
    // The oldest, one of the newest or any, and at times one that has gone.
    const auto some = [&] {
        const auto& live = now.model.live;
        const auto n = live.size();
        const int which = below(10);
        if (n == 0 || which == 0) return below(static_cast<std::size_t>(now.model.issued));
        if (which < 4) return live.front();
        if (which < 7) return live[n - 1 - static_cast<std::size_t>(below(std::min<std::size_t>(n, 4)))];
        return live[static_cast<std::size_t>(below(n))];
    };
    bool in_memory = false, in_file = false;
    for (int step = 0; step < steps; ++step) {
        auto& model = now.model;
        const bool full = kind == Kind::slots && model.live.size() == kSlots;
        const int what = below(1000);
        int id = 0;
        if (model.issued == 0 || what < 330) {
            const auto r = record<Rec>(step);
            id = created(now.arena, r).id;
            require(id == (full ? -1 : model.issued), "the ID of a new drawing");
            if (!full) model.add(r);
        } else if (what < 600) {
            id = some();
            removed(now.arena, Handle<Rec>{id});
            model.remove(id, keeps);
        } else if (what < 850) {
            id = some();
            Rec nobody{};
            changed(now.arena, Handle<Rec>{id}, model.alive(id) ? *model.find(id) : nobody, step);
        } else if (what < 910) {
            id = some();
            if constexpr (!is_fill<Rec>) {
                if (const auto* source = model.find(id)) {  // nothing is left of any other
                    id = copied(now.arena, Handle<Rec>{id}).id;
                    require(id == (full ? -1 : model.issued), "the ID of a copy");
                    if (!full) model.add(*source);
                }
            }
        } else if (what < 940) {
            if (saved.size() == 3) saved.erase(saved.begin());
            saved.push_back(now);
        } else if (what < 970) {
            if (!saved.empty()) now = saved[static_cast<std::size_t>(below(saved.size()))];
        } else if (what < 980) {
            DrawingArena<Rec> moved(std::move(now.arena));
            require(now.arena.size() == 0 && now.arena.order().empty(), "a moved-from arena");
            now.arena = std::move(moved);
        } else if (what < 985) {
            check_no_drawing(now, below(2) ? -1 : model.issued + below(40), step);
        } else if (what == 999 && below(static_cast<std::size_t>(steps / 5000)) == 0) {
            now = Both<Rec>{arena_of<Rec>(kind), {}};  // as at the start of a run, some five times
        }
        // Many go at once, from anywhere, so that whole blocks of them go.
        while (now.model.live.size() > 400) {
            for (int gone = 0; gone < 300; ++gone) {
                const auto& live = now.model.live;
                id = live[static_cast<std::size_t>(gone % 3 ? 0 : below(live.size()))];
                removed(now.arena, Handle<Rec>{id});
                now.model.remove(id, keeps);
            }
        }
        require(now.arena.size() == now.model.issued
                    && now.arena.order().size() == now.model.live.size(),
                "the number of drawings");
        if (now.model.issued) {
            if (id >= 0 && id < now.model.issued) check(now, id, kind);
            const int other = some();
            check(now, other, kind);
            if constexpr (std::is_same_v<Rec, LineRec>)
                if (step % 8 == 0) check_price(now.arena, Line{other}, now.model.find(other));
        }
        if (step % 1000 == 999) check_all(now, kind);
        (now.arena.spilled_records() ? in_file : in_memory) = true;
    }
    check_all(now, kind);
    for (auto& state : saved) check_all(state, kind);
    require(room < ScriptCachePolicy{}.resident_bytes ? in_file : in_memory,
            "the case did not lie where it should, in memory or in a file");
}

template<class Rec>
void every_arena() {
    const auto all = ScriptCachePolicy{}.resident_bytes;
    const auto few = 12 * 32 * sizeof(Rec);  // some blocks of drawings, then the file
    run<Rec>(Kind::standing, all, 200000, 11);
    run<Rec>(Kind::standing, few, 10000, 12);
    run<Rec>(Kind::ordinary, all, 20000, 13);
    run<Rec>(Kind::ordinary, few, 5000, 14);
    if constexpr (!is_fill<Rec>) run<Rec>(Kind::slots, all, 20000, 15);
}

bool holds(const char* name, void (*check)()) {
    try {
        check();
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        return false;
    }
}

} // namespace

int main() {
    const bool lines = holds("lines", every_arena<LineRec>);
    const bool boxes = holds("boxes", every_arena<BoxRec>);
    const bool labels = holds("labels", every_arena<LabelRec>);
    const bool fills = holds("linefills", every_arena<LinefillRec>);
    return lines && boxes && labels && fills ? 0 : 1;
}
