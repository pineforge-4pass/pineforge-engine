// The drawings of a script come back under their numbers. An arena that was loaded
// answers like the one that never stopped, gives the next drawing the same number and
// lets the oldest one go at the same moment.
#include "saved_and_played_on.hpp"

#include <pineforge/cache_policy.hpp>
#include <pineforge/save/drawing.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <tuple>
#include <type_traits>

namespace saved_test {

// A record of the script's own, as the one of a polyline.
struct Plain {
    int number = 0;
    bool alive = true;
};

} // namespace saved_test

namespace pineforge::save {

PF_SAVED(saved_test::Plain, number, alive);

} // namespace pineforge::save

namespace {

using namespace pineforge;
using namespace saved_test;

struct Number {
    std::int32_t id = -1;
};

enum class Form { Standing, Ordinary, Counted };

template<class Rec>
constexpr bool built_in = pineforge::detail::is_builtin_drawing_record_v<Rec>;

template<class Rec>
DrawingArena<Rec> arena_of(Form form) {
    if constexpr (built_in<Rec>)
        if (form == Form::Standing) return DrawingArena<Rec>{StandingDrawings{}};
    return DrawingArena<Rec>(form == Form::Counted ? 20 : std::numeric_limits<int>::max());
}

// Some texts lie in the record itself, some don't.
std::string text(int i) {
    return std::string(static_cast<std::size_t>(i % 60), static_cast<char>('a' + i % 26));
}
template<class Rec>
Rec record(int i) {
    const auto at = i % 3 ? XLoc::bar_index : XLoc::bar_time;
    if constexpr (std::is_same_v<Rec, LineRec>)
        return {i, i + 1, i / 8.0, -i / 8.0, at, i % 2 == 0, i % 5 == 0, true};
    else if constexpr (std::is_same_v<Rec, BoxRec>) return {i, i + 1, i / 8.0, -i / 8.0, at, true};
    else if constexpr (std::is_same_v<Rec, LabelRec>)
        return {i, i / 8.0, at, i % 2 ? YLoc::price : YLoc::abovebar, text(i), true};
    else if constexpr (std::is_same_v<Rec, LinefillRec>) return {i, i + 1, true};
    else return {i, true};
}

auto fields(const LineRec& r) { return std::tie(r.x1, r.x2, r.y1, r.y2, r.xloc, r.ext_l, r.ext_r, r.alive); }
auto fields(const BoxRec& r) { return std::tie(r.left, r.right, r.top, r.bottom, r.xloc, r.alive); }
auto fields(const LabelRec& r) { return std::tie(r.x, r.y, r.xloc, r.yloc, r.text, r.alive); }
auto fields(const LinefillRec& r) { return std::tie(r.line1, r.line2, r.alive); }
auto fields(const Plain& r) { return std::tie(r.number, r.alive); }

void change(DrawingArena<LineRec>& arena, std::int32_t id, int i) {
    if (i % 2) pf_line_set_xy1(arena, Line{id}, -i, i / 4.0);
    else pf_line_set_xloc(arena, Line{id}, i, i + 7, XLoc::bar_time);
}
void change(DrawingArena<BoxRec>& arena, std::int32_t id, int i) {
    pf_box_set_rightbottom(arena, Box{id}, -i, i / 4.0);
}
void change(DrawingArena<LabelRec>& arena, std::int32_t id, int i) {
    if (i % 2) pf_label_set_text(arena, Label{id}, text(i));
    else pf_label_set_xy(arena, Label{id}, -i, i / 4.0);
}
void change(DrawingArena<LinefillRec>&, std::int32_t, int) {}   // no script can change one
void change(DrawingArena<Plain>& arena, std::int32_t id, int i) { arena.at(id).number = i; }

template<class Rec>
Rec known(const DrawingArena<Rec>& arena, std::int32_t id) {
    if constexpr (built_in<Rec>)
        return pineforge::detail::DrawingBuiltinAccess::copy_source(arena, Number{id});
    else return arena.at(id);
}
template<class Rec>
void copy(DrawingArena<Rec>& arena, std::int32_t id) {
    if constexpr (built_in<Rec>) pineforge::detail::drawing_builtin_copy(arena, Number{id});
    else arena.alloc(known(arena, id));
}

// One call that a script can make. The choice hangs on the seed and on the arena.
template<class Rec>
void call(DrawingArena<Rec>& arena, Form form, std::uint32_t seed) {
    std::mt19937 random(seed);
    const auto below = [&random](std::size_t limit) { return static_cast<int>(random() % limit); };
    const int what = below(100), i = below(1000);
    const auto& standing = arena.order();
    if (what < 50 || standing.empty()) {
        arena.alloc(record<Rec>(i));
        return;
    }
    const std::int32_t any = standing[static_cast<std::size_t>(below(standing.size()))];
    if (what < 65) arena.erase(standing.front());
    else if (what < 70) arena.erase(standing.back());
    else if (what < 75) arena.erase(any);
    else if (what < 90) change(arena, any, i);
    else copy(arena, form == Form::Standing ? any : below(static_cast<std::size_t>(arena.size())));
}

template<class Rec>
bool same(const DrawingArena<Rec>& one, const DrawingArena<Rec>& other, Form form) {
    if (one.size() != other.size() || one.order() != other.order()) return false;
    for (std::int32_t id = 0; id < one.size(); ++id) {
        if (one.alive(id) != other.alive(id)) return false;
        if (form == Form::Standing && !one.alive(id)) continue;   // nothing is left of it
        if (fields(known(one, id)) != fields(known(other, id))) return false;
    }
    return true;
}

template<class Rec>
void stopped(const std::string& name, Form form, int stops) {
    constexpr int kCalls = 100;
    auto whole = arena_of<Rec>(form), used = arena_of<Rec>(form);
    std::mt19937 random(11);
    for (int i = 0; i < 2 * kCalls; ++i) call(used, form, random());
    for (int stop = 0; stop < stops; ++stop) {
        const auto at = name + ", behind " + std::to_string(stop * kCalls) + " calls";
        const auto bytes = bytes_of(whole);
        auto fresh = arena_of<Rec>(form);
        for (auto* loaded : {&fresh, &used}) {
            load(bytes, *loaded);
            expect(same(*loaded, whole, form) && bytes_of(*loaded) == bytes, at + ": loaded");
        }
        for (int i = 0; i < kCalls; ++i) {
            const auto seed = random();
            for (auto* arena : {&whole, &fresh, &used}) call(*arena, form, seed);
        }
        for (auto* loaded : {&fresh, &used})
            expect(same(*loaded, whole, form) && bytes_of(*loaded) == bytes_of(whole), at + ": played on");
    }
    expect(!whole.order().empty() && whole.order().size() + 32 < static_cast<std::size_t>(whole.size()),
           name + ": too few drawings came and went");
}

template<class Rec>
void every_form(const std::string& what, int stops) {
    if constexpr (built_in<Rec>) stopped<Rec>(what + " that are forgotten when they go", Form::Standing, stops);
    stopped<Rec>(what, Form::Ordinary, stops);
    stopped<Rec>(what + " that go by their count", Form::Counted, stops);
}

void every_kind(const std::string& where, int stops) {
    every_form<LineRec>("lines" + where, stops);
    every_form<BoxRec>("boxes" + where, stops);
    every_form<LabelRec>("labels" + where, stops);
    every_form<LinefillRec>("linefills" + where, stops);
    every_form<Plain>("records of the script's own" + where, stops);
}

void what_is_refused() {
    DrawingArena<LineRec> lines{StandingDrawings{}};
    const auto two = [](std::int32_t first, std::int32_t second) {
        save::Writer out;
        out.number(std::int32_t{3});
        out.count(2);
        for (const auto id : {first, second}) {
            out.number(id);
            save::write(out, record<LineRec>(id));
        }
        return out.take();
    };
    load(two(0, 2), lines);
    expect(lines.size() == 3 && lines.order().size() == 2 && !lines.alive(1), "a drawing between two that is gone");
    expect(refuses(two(1, 1), lines), "a number that comes twice");
    expect(refuses(two(1, 3), lines), "a number that nobody got yet");

    bool refused = false;
    try {
        bytes_of(DrawingArena<LineRec>(drawing_bound(5)));
    } catch (const save::Refused&) {
        refused = true;
    }
    expect(refused, "an arena with a fixed number of places");
}

void values_of_a_script() {
    Line line;
    Box box;
    Label label;
    Linefill fill;
    load(bytes_of(Line{1}), line);
    load(bytes_of(Box{2}), box);
    load(bytes_of(Label{3}), label);
    load(bytes_of(Linefill{4}), fill);
    expect(line.id == 1 && box.id == 2 && label.id == 3 && fill.id == 4, "the variable of a drawing");
    ChartPoint point;
    load(bytes_of(ChartPoint{5, 1700000000000, 6.5}), point);
    expect(point.index == 5 && point.time == 1700000000000 && point.price == 6.5, "a point");
}

} // namespace

int main() {
    every_kind("", 12);
    {
        // Without room in memory the arenas keep their drawings in work files.
        ScriptCachePolicy policy;
        policy.resident_bytes = 0;
        ScriptCacheScope scope(policy);
        every_kind(" in a work file", 4);
    }
    what_is_refused();
    values_of_a_script();
    std::printf("%d failures\n", failures);
    return failures != 0;
}
