// A linefill goes with either of its lines, whether the script deleted the line
// or the limit on lines collected it. One made over na lines stays.
#include <pineforge/drawing.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    std::cerr << "FAIL " << what << '\n';
    ++failures;
}

std::vector<std::int32_t> standing(const DrawingArena<LinefillRec>& fills) {
    return {fills.order().begin(), fills.order().end()};
}

Line line(DrawingArena<LineRec>& lines) { return pf_line_new(lines, 0, 1.0, 1, 2.0); }

#ifdef PINEFORGE_HAS_LINEFILLS_FOLLOW_V1

template<class... Tag>
void deleted_lines(const std::string& name, Tag... tag) {
    DrawingArena<LineRec> lines(tag...);
    DrawingArena<LinefillRec> fills(tag...);
    const Line a = line(lines), b = line(lines), c = line(lines), d = line(lines);
    const Linefill ab = pf_linefill_new(fills, a, b);
    const Linefill bc = pf_linefill_new(fills, b, c);
    const Linefill cd = pf_linefill_new(fills, c, d);
    const Linefill none = pf_linefill_new(fills, Line{}, Line{});
    const Linefill again = pf_linefill_new(fills, c, d);

    pf_linefills_follow(fills, lines);
    check(standing(fills).size() == 5, name + ": a linefill went although its lines stand");

    const auto saved = fills;
    pf_line_delete(lines, b);
    pf_linefills_follow(fills, lines);
    check(!fills.alive(ab.id), name + ": the second line went and the linefill stayed");
    check(!fills.alive(bc.id), name + ": the first line went and the linefill stayed");
    check(standing(fills) == std::vector<std::int32_t>{cd.id, none.id, again.id},
          name + ": the wrong linefills are left");
    check(standing(saved).size() == 5 && saved.alive(ab.id), name + ": a saved state changed");

    pf_line_delete(lines, d);
    pf_linefills_follow(fills, lines);
    check(standing(fills) == std::vector<std::int32_t>{none.id},
          name + ": only the linefill over na lines has none to lose");
}

// The creation that takes the lines past their limit collects the oldest six.
void collected_lines() {
    DrawingArena<LineRec> lines(50);
    DrawingArena<LinefillRec> fills(std::numeric_limits<int>::max());
    std::vector<Line> made;
    for (int i = 0; i < 56; ++i) made.push_back(line(lines));
    std::size_t expected = 0;
    for (std::size_t i = 0; i + 1 < made.size(); i += 2) {
        pf_linefill_new(fills, made[i], made[i + 1]);
        expected += lines.alive(made[i].id) && lines.alive(made[i + 1].id);
    }
    check(expected && expected < standing(fills).size(), "no line was collected");
    pf_linefills_follow(fills, lines);
    check(standing(fills).size() == expected, "linefills stayed when their lines were collected");
}

void linefills_follow() {
    deleted_lines("an ordinary arena", 50);
    deleted_lines("an arena of standing drawings", StandingDrawings{});
    collected_lines();
}

#else

void linefills_follow() { check(false, "a linefill stays when one of its lines has gone"); }

#endif

} // namespace

int main() {
    linefills_follow();
    return failures != 0;
}
