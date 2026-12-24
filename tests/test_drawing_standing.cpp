// Arenas of standing drawings, DrawingArena{StandingDrawings{}}. They answer
// like an ordinary arena as long as nobody copies a removed drawing or asks a
// removed linefill for its lines. The room they need is for the drawings that
// stand, not for all that were ever made.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"
#include "report_sink_failure_fixture.hpp"

#include <pineforge/drawing.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iostream>
#include <limits>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using cr150_w1::require;

constexpr int kNoCount = std::numeric_limits<int>::max();

// Linefills have no count of their own. They stay in memory like the other
// kinds: up to the arena's count, or as long as the budget has room.
void fills_stay_in_memory() {
    DrawingArena<LinefillRec> fills(kNoCount);
    for (int i = 0; i < 1000; ++i) pf_linefill_new(fills, Line{i}, Line{i + 1});
    require(fills.spilled_records() == 0 && pf_linefill_get_line2(fills, Linefill{999}).id == 1000,
            "the linefills of an arena without a count went to a file");
    DrawingArena<LinefillRec> counted(50);
    for (int i = 0; i < 56; ++i) pf_linefill_new(counted, Line{i}, Line{i + 1});
    require(counted.spilled_records() == 0, "fifty-six linefills of an arena of 50 went to a file");
}

#ifdef PINEFORGE_HAS_STANDING_DRAWINGS_V1

template<class Rec>
using Handle = std::conditional_t<std::is_same_v<Rec, LineRec>, Line,
               std::conditional_t<std::is_same_v<Rec, BoxRec>, Box,
               std::conditional_t<std::is_same_v<Rec, LabelRec>, Label, Linefill>>>;
template<class Rec>
constexpr bool is_fill = std::is_same_v<Rec, LinefillRec>;

std::string words(int i) {
    return std::string(i % 7 ? 9 : 300, static_cast<char>('a' + i % 26)) + std::to_string(i);
}

Line created(DrawingArena<LineRec>& a, int i) { return pf_line_new(a, i, i + 0.5, i + 1, i + 1.5); }
Box created(DrawingArena<BoxRec>& a, int i) { return pf_box_new(a, i, i + 0.5, i + 1, i + 1.5); }
Label created(DrawingArena<LabelRec>& a, int i) { return pf_label_new(a, i, i + 0.5, words(i)); }
Linefill created(DrawingArena<LinefillRec>& a, int i) {
    return pf_linefill_new(a, Line{i}, Line{i + 1});
}

void changed(DrawingArena<LineRec>& a, Line h, int i) { pf_line_set_xy1(a, h, -i, i * 0.25); }
void changed(DrawingArena<BoxRec>& a, Box h, int i) { pf_box_set_rightbottom(a, h, -i, i * 0.25); }
void changed(DrawingArena<LabelRec>& a, Label h, int i) {
    if (i % 2) pf_label_set_text(a, h, words(3 * i));
    else pf_label_set_xy(a, h, -i, i * 0.25);
}
void changed(DrawingArena<LinefillRec>&, Linefill, int) {}  // Pine has nothing that moves one

void removed(DrawingArena<LineRec>& a, Line h) { pf_line_delete(a, h); }
void removed(DrawingArena<BoxRec>& a, Box h) { pf_box_delete(a, h); }
void removed(DrawingArena<LabelRec>& a, Label h) { pf_label_delete(a, h); }
void removed(DrawingArena<LinefillRec>& a, Linefill h) { pf_linefill_delete(a, h); }

Line copied(DrawingArena<LineRec>& a, Line h) { return pf_line_copy(a, h); }
Box copied(DrawingArena<BoxRec>& a, Box h) { return pf_box_copy(a, h); }
Label copied(DrawingArena<LabelRec>& a, Label h) { return pf_label_copy(a, h); }

// What the getters answer for one drawing.
struct Reading {
    std::int64_t x1, x2;
    double y1, y2;
    std::string text;
};
bool same(double a, double b) { return (is_na(a) && is_na(b)) || a == b; }
bool operator==(const Reading& a, const Reading& b) {
    return a.x1 == b.x1 && a.x2 == b.x2 && same(a.y1, b.y1) && same(a.y2, b.y2) && a.text == b.text;
}
Reading reading(DrawingArena<LineRec>& a, Line h) {
    return {pf_line_get_x1(a, h), pf_line_get_x2(a, h), pf_line_get_y1(a, h), pf_line_get_y2(a, h), {}};
}
Reading reading(DrawingArena<BoxRec>& a, Box h) {
    return {pf_box_get_left(a, h), pf_box_get_right(a, h), pf_box_get_top(a, h),
            pf_box_get_bottom(a, h), {}};
}
Reading reading(DrawingArena<LabelRec>& a, Label h) {
    return {pf_label_get_x(a, h), 0, pf_label_get_y(a, h), 0, pf_label_get_text(a, h)};
}
Reading reading(DrawingArena<LinefillRec>& a, Linefill h) {
    return {pf_linefill_get_line1(a, h).id, pf_linefill_get_line2(a, h).id, 0, 0, {}};
}
// What they answer for one that was removed.
template<class Rec>
Reading nothing() {
    if constexpr (is_fill<Rec>) return {-1, -1, 0, 0, {}};
    else if constexpr (std::is_same_v<Rec, LabelRec>)
        return {na<std::int64_t>(), 0, na<double>(), 0, {}};
    else return {na<std::int64_t>(), na<std::int64_t>(), na<double>(), na<double>(), {}};
}

template<class Rec>
struct Pair {
    DrawingArena<Rec> ordinary{kNoCount};
    DrawingArena<Rec> standing{StandingDrawings{}};
};

template<class Rec>
void compare(Pair<Rec>& pair) {
    require(pair.ordinary.size() == pair.standing.size(), "the arenas issued different IDs");
    require(pair.ordinary.order() == pair.standing.order(), "the arenas have different orders");
    for (int id = 0; id < pair.ordinary.size(); ++id) {
        const Handle<Rec> h{id};
        const bool alive = pair.ordinary.alive(id);
        require(pair.standing.alive(id) == alive, "a drawing stands in one of the arenas only");
        require(reading(pair.standing, h)
                    == (alive ? reading(pair.ordinary, h) : nothing<Rec>()),
                "the arenas answer differently");
    }
}

// Every kind of call, in any order, with checkpoints kept and gone back to.
// `room` is what the arena of standing drawings may hold in memory.
template<class Rec>
void against_ordinary(std::size_t room, int steps, unsigned seed) {
    Pair<Rec> now;
    ScriptCachePolicy policy;
    policy.resident_bytes = room;
    ScriptCacheScope scope(policy);
    now.standing = DrawingArena<Rec>(StandingDrawings{});
    std::mt19937 dice(seed);
    const auto below = [&](std::size_t n) { return static_cast<std::size_t>(dice() % n); };
    // One of the newest most of the time, but also the oldest, and at times
    // one that has gone.
    const auto some = [&]() -> Handle<Rec> {
        const auto& order = now.ordinary.order();
        if (order.empty() || below(10) == 0)
            return {static_cast<int>(below(static_cast<std::size_t>(now.ordinary.size())))};
        const auto n = order.size();
        const auto kind = below(4);
        if (kind == 0) return {order.front()};
        if (kind == 1) return {order[below(n)]};
        return {order[n - 1 - below(std::min<std::size_t>(n, 40))]};
    };
    std::vector<Pair<Rec>> saved;
    bool in_memory = false, in_file = false;
    for (int step = 0; step < steps; ++step) {
        const auto what = below(100);
        if (now.ordinary.size() == 0 || what < 45) {
            const auto a = created(now.ordinary, step);
            require(created(now.standing, step).id == a.id, "a new drawing has another ID");
        } else if (what < 75) {
            const auto h = some();
            removed(now.ordinary, h);
            removed(now.standing, h);
        } else if (what < 90) {
            const auto h = some();
            changed(now.ordinary, h, step);
            changed(now.standing, h, step);
        } else if (what < 94) {
            if constexpr (!is_fill<Rec>) {
                const auto h = some();
                if (now.ordinary.alive(h.id)) {
                    const auto a = copied(now.ordinary, h);
                    require(copied(now.standing, h).id == a.id, "a copy has another ID");
                }
            }
        } else if (what < 97) {
            if (saved.size() == 3) saved.erase(saved.begin());
            saved.push_back(now);
        } else if (!saved.empty()) {
            now = saved[below(saved.size())];
        }
        (now.standing.spilled_records() ? in_file : in_memory) = true;
        if (step % 150 == 149) compare(now);
    }
    compare(now);
    for (auto& pair : saved) compare(pair);
    require(in_memory == (room > 1) && in_file == (room < 1024 * 1024),
            "the case did not lie where it should, in memory or in a file");
}

template<class Rec>
void answers_like_ordinary() {
    against_ordinary<Rec>(64 * 1024 * 1024, 6000, 1);
    against_ordinary<Rec>(64 * 1024 * 1024, 6000, 2);
    against_ordinary<Rec>(6 * 32 * sizeof(Rec), 1500, 3);  // a few blocks, then the file
    against_ordinary<Rec>(1, 900, 4);                      // the file from the start
}

bool close_bytes(std::size_t a, std::size_t b) {
    return std::max(a, b) - std::min(a, b) <= 4096;
}

// A script that draws anew on every bar and lets a hundred stand, with one
// drawing that stands from the first bar on.
template<class Rec>
void room_is_for_what_stands() {
    ScriptCacheScope scope{ScriptCachePolicy{}};
    DrawingArena<Rec> arena{StandingDrawings{}};
    struct Sample { std::size_t heap, resident; };
    const auto before = global_allocation::live_bytes;
    global_allocation::recording = true;
    const auto oldest = created(arena, 1);
    const auto first = reading(arena, oldest);
    std::deque<Handle<Rec>> standing;
    const auto run = [&](int bars) {
        for (int bar = 0; bar < bars; ++bar) {
            for (int k = 0; k < 6; ++k) standing.push_back(created(arena, bar));
            while (standing.size() > 100) {
                removed(arena, standing.front());
                standing.pop_front();
            }
        }
        return Sample{global_allocation::live_bytes - before, scope.resident_bytes()};
    };
    run(160);
    const auto one = run(16000);
    const auto two = run(16000);
    global_allocation::recording = false;
    std::cerr << "standing of " << arena.size() << ": heap/resident=" << one.heap << '/'
              << one.resident << ", then " << two.heap << '/' << two.resident << '\n';
    require(close_bytes(one.heap, two.heap) && close_bytes(one.resident, two.resident),
            "the room grows with the number of bars");
    require(two.heap < 64 * 1024 && two.resident < 64 * 1024, "a hundred drawings need too much room");
    require(arena.spilled_records() == 0 && arena.archive_bytes() == 0, "the drawings went to a file");
    require(arena.order().size() == 101 && reading(arena, oldest) == first,
            "the oldest drawing has changed");
    removed(arena, oldest);
    for (const auto h : standing) removed(arena, h);
    // Its newest block stays, with up to a page that its texts had.
    require(arena.order().empty() && scope.resident_bytes() <= 40 * sizeof(Rec) + 5000,
            "an arena without a drawing keeps its room");
}

// One drawing in ten thousand stands, which takes four levels of the tree.
void old_ones_stay_in_reach() {
    ScriptCacheScope scope{ScriptCachePolicy{}};
    DrawingArena<LineRec> lines{StandingDrawings{}};
    std::vector<Line> kept;
    for (int i = 0; i < 1100000; ++i) {
        const auto h = created(lines, i);
        if (i % 10007 == 0) kept.push_back(h);
        else pf_line_delete(lines, h);
    }
    for (const auto h : kept) changed(lines, h, h.id);
    const auto stands = [](DrawingArena<LineRec>& arena, Line h) {
        const Reading want{-h.id, h.id + 1, h.id * 0.25, h.id + 1.5, {}};
        return arena.alive(h.id) && reading(arena, h) == want;
    };
    auto saved = lines;
    const auto all = kept;
    while (!kept.empty()) {
        const auto h = kept[kept.size() / 2];
        kept.erase(kept.begin() + static_cast<std::ptrdiff_t>(kept.size() / 2));
        pf_line_delete(lines, h);
        require(!lines.alive(h.id) && lines.order().size() == kept.size(), "an old line did not go");
        for (const auto other : kept) require(stands(lines, other), "another old line went as well");
    }
    for (const auto h : all) require(stands(saved, h), "the checkpoint lost an old line");
    saved = lines;
    // The ring's eight blocks can stay, but no block or node of the tree.
    require(lines.spilled_records() == 0 && scope.resident_bytes() <= 8 * 40 * sizeof(LineRec),
            "the tree of the old lines keeps its room");
}

template<class Rec>
void a_removed_one_is_na(std::size_t room) {
    ScriptCachePolicy policy;
    policy.resident_bytes = room;
    ScriptCacheScope scope(policy);
    DrawingArena<Rec> arena{StandingDrawings{}};
    const auto first = created(arena, 1), second = created(arena, 2);
    removed(arena, first);
    removed(arena, first);
    removed(arena, Handle<Rec>{});
    changed(arena, first, 5);
    require(!arena.alive(first.id) && reading(arena, first) == nothing<Rec>()
                && arena.order() == std::deque<std::int32_t>{second.id},
            "something is left of a removed drawing");
    {
        const auto held = arena.at(first.id);
        require(!held->alive, "a borrow of a removed drawing is alive");
        held->alive = true;
        require(arena.alive(first.id), "a borrow does not answer for its drawing");
    }
    removed(arena, Handle<Rec>{});  // stores what was borrowed
    require(!arena.alive(first.id), "a borrow made a drawing out of nothing");
    if constexpr (!is_fill<Rec>) {
        const auto twin = copied(arena, second);
        require(twin.id == 2 && reading(arena, twin) == reading(arena, second), "copy of a drawing");
        require(copied(arena, Handle<Rec>{}).id == -1, "copy of na");
        auto code = RunFailureCode::pine_na_reference;
        try {
            (void)copied(arena, first);
        } catch (const std::logic_error& error) {
            code = classify_run_failure(error).code;
        }
        require(code == RunFailureCode::engine_invariant && arena.size() == 3,
                "a removed drawing was copied");
    }
}

void a_borrow_does_not_bring_one_back() {
    DrawingArena<LabelRec> labels{StandingDrawings{}};
    const auto h = created(labels, 1), other = created(labels, 2);
    {
        const auto held = labels.at(h.id), beside = labels.at(other.id);
        held->text = "by hand";
        beside->text = "by hand too";
        require(pf_label_get_text(labels, h) == "by hand", "a borrow's change is not seen");
        auto saved = labels;
        removed(labels, h);
        require(!held->alive && !labels.alive(h.id), "a borrow does not see its drawing go");
        require(pf_label_get_text(saved, h) == "by hand", "a checkpoint lost a borrow's change");
    }
    (void)created(labels, 3);  // stores what was borrowed
    require(!labels.alive(h.id) && pf_label_get_text(labels, h).empty()
                && pf_label_get_text(labels, other) == "by hand too",
            "a borrow brought a removed drawing back");
}

void texts_are_paid_for() {
    ScriptCacheScope scope{ScriptCachePolicy{}};
    DrawingArena<LabelRec> labels{StandingDrawings{}};
    const std::string page(100000, 'x');
    const auto h = pf_label_new(labels, 1, 2, "short");
    const auto empty = scope.resident_bytes();
    pf_label_set_text(labels, h, page);
    require(scope.resident_bytes() >= empty + page.size(), "a long text is not paid for");
    {
        auto saved = labels;
        pf_label_set_text(labels, h, "short again");
        require(scope.resident_bytes() >= empty + page.size(), "a checkpoint's text is not paid for");
        require(pf_label_get_text(saved, h) == page && pf_label_get_text(labels, h) == "short again",
                "a new text reached the checkpoint");
    }
    require(scope.resident_bytes() <= empty + 4096, "a text that went is still paid for");
}

void moves() {
    DrawingArena<LineRec> from{StandingDrawings{}};
    (void)created(from, 1);
    (void)created(from, 2);
    DrawingArena<LineRec> to(std::move(from));
    require(from.size() == 0 && from.order().empty() && created(from, 9).id == 0
                && from.spilled_records() == 0 && pf_line_get_x1(from, Line{0}) == 9,
            "a moved-from arena is not empty and ready");
    require(to.size() == 2 && pf_line_get_x1(to, Line{1}) == 2, "a move lost a drawing");
    to = DrawingArena<LineRec>{StandingDrawings{}};  // as at the start of a run
    require(to.size() == 0 && to.order().empty() && created(to, 3).id == 0, "an arena made new");
}

// A refused allocation leaves an arena and its checkpoint as they were.
void refusals() {
    DrawingArena<LineRec> lines{StandingDrawings{}};
    constexpr int n = 9 * 32;  // the next line sends the ring's oldest block to the tree
    for (int i = 0; i < n; ++i) (void)created(lines, i);
    auto saved = lines;
    const auto intact = [&](DrawingArena<LineRec>& arena) {
        if (arena.size() != n || arena.order().size() != n) return false;
        for (int id = 0; id < n; ++id)
            if (!(reading(arena, Line{id}) == Reading{id, id + 1, id + 0.5, id + 1.5, {}})) return false;
        return true;
    };
    const auto refuse = [&](auto operation) {
        int refused = 0;
        for (std::size_t calls = 0;; ++calls, ++refused) {
            global_allocation::fail_after = calls;
            try {
                operation();
                global_allocation::fail_after = std::numeric_limits<std::size_t>::max();
                break;
            } catch (const std::bad_alloc&) {
                require(intact(lines) && intact(saved), "a refused allocation changed an arena");
            }
        }
        require(refused > 0, "the operation allocates nothing");
        require(intact(saved), "an operation changed the checkpoint");
    };
    refuse([&] { pf_line_delete(lines, Line{3}); });
    require(!lines.alive(3) && lines.order().size() == n - 1, "a line did not go");
    lines = saved;
    refuse([&] { (void)created(lines, n); });
    require(lines.size() == n + 1 && pf_line_get_x1(lines, Line{n}) == n
                && pf_line_get_x1(lines, Line{40}) == 40,
            "a new line at the end of a block");
}

void standing_drawings() {
    answers_like_ordinary<LineRec>();
    answers_like_ordinary<BoxRec>();
    answers_like_ordinary<LabelRec>();
    answers_like_ordinary<LinefillRec>();
    room_is_for_what_stands<LineRec>();
    room_is_for_what_stands<BoxRec>();
    room_is_for_what_stands<LabelRec>();
    room_is_for_what_stands<LinefillRec>();
    old_ones_stay_in_reach();
    for (const std::size_t room : {std::size_t{64} * 1024 * 1024, std::size_t{1}}) {
        a_removed_one_is_na<LineRec>(room);
        a_removed_one_is_na<BoxRec>(room);
        a_removed_one_is_na<LabelRec>(room);
        a_removed_one_is_na<LinefillRec>(room);
    }
    a_borrow_does_not_bring_one_back();
    texts_are_paid_for();
    moves();
    refusals();
}

#else

void standing_drawings() {
    require(false, "drawing.hpp has no arenas of standing drawings");
}

#endif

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
    const bool fills = holds("linefills in memory", fills_stay_in_memory);
    const bool standing = holds("standing drawings", standing_drawings);
    return fills && standing ? 0 : 1;
}
