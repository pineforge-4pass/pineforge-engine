// What one call of a script for a drawing costs: it looks for the drawing once
// at most, and it copies nothing but the field that it reads.
#include <cstddef>

namespace {
// The header calls this for every look-up. `walks`: the drawing lies in another
// block than the one before.
std::size_t lookups = 0, walked = 0;
} // namespace
#define PINEFORGE_TEST_DRAWING_LOOKUP(walks) (++::lookups, ::walked += (walks) ? 1 : 0)
// The library's code of the calls counts nothing, so this file compiles them itself.
#undef PINEFORGE_DRAWINGS_IN_LIBRARY

#include "global_allocation_replacement.hpp"

#include <pineforge/drawing.hpp>

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::size_t kCalls = 1000;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// The numbers of a label with a long text, read and set again and again.
void numbers_leave_the_text_alone(const char* arena, DrawingArena<LabelRec> labels) {
    const std::string page(4000, 'x');
    const auto h = pf_label_new(labels, 1, 2, page);
    double sum = 0;
    auto before = global_allocation::allocations;
    for (std::size_t i = 0; i < kCalls; ++i)
        sum += static_cast<double>(pf_label_get_x(labels, h)) + pf_label_get_y(labels, h);
    const auto read = global_allocation::allocations - before;
    before = global_allocation::allocations;
    for (std::size_t i = 0; i < kCalls; ++i) pf_label_set_xy(labels, h, 3, 4);
    const auto set = global_allocation::allocations - before;
    require(sum == 3.0 * kCalls && pf_label_get_x(labels, h) == 3 && pf_label_get_text(labels, h) == page,
            std::string(arena) + ": wrong answers");
    require(read == 0, std::string(arena) + ": 1,000 pairs of getters made "
                           + std::to_string(read) + " allocations");
    require(set == 0, std::string(arena) + ": 1,000 setters made " + std::to_string(set)
                          + " allocations");
}

void nothing_is_copied() {
    numbers_leave_the_text_alone("standing drawings", DrawingArena<LabelRec>{StandingDrawings{}});
    numbers_leave_the_text_alone("an ordinary arena", DrawingArena<LabelRec>(50));
    numbers_leave_the_text_alone("slots", DrawingArena<LabelRec>(drawing_bound(50)));
}

template<class Call>
void expect_lookups(const char* what, std::size_t most_walks, Call call) {
    lookups = walked = 0;
    for (std::size_t i = 0; i < kCalls; ++i) call(i);
    require(lookups != 0, "drawing.hpp counts no look-ups");
    require(lookups == kCalls && walked <= most_walks,
            "1,000 " + std::string(what) + " made " + std::to_string(lookups) + " look-ups, "
                + std::to_string(walked) + " of them in another block than the one before");
}

void one_lookup_a_call() {
    DrawingArena<BoxRec> boxes{StandingDrawings{}};
    std::vector<Box> all;
    for (int i = 0; i < 1000; ++i) all.push_back(pf_box_new(boxes, i, i, i, i));
    std::int64_t sum = 0;
    expect_lookups("setters on one box", 1, [&](std::size_t i) {
        pf_box_set_right(boxes, all[7], static_cast<std::int64_t>(i));
    });
    expect_lookups("getters on one box", 1, [&](std::size_t) { sum += pf_box_get_right(boxes, all[7]); });
    // A thousand boxes lie in 32 blocks.
    expect_lookups("setters on one box after the other", 32, [&](std::size_t i) {
        pf_box_set_top(boxes, all[i], 5);
    });
    expect_lookups("getters on one box after the other", 32, [&](std::size_t i) {
        sum += static_cast<std::int64_t>(pf_box_get_top(boxes, all[i]));
    });
    expect_lookups("setters on two boxes far apart", kCalls, [&](std::size_t i) {
        pf_box_set_left(boxes, all[i % 2 ? 0 : 999], static_cast<std::int64_t>(i));
    });
    require(sum == 999 * 1000 + 5 * 1000 && pf_box_get_left(boxes, all[0]) == 999
                && pf_box_get_left(boxes, all[999]) == 998,
            "wrong answers");
}

// A script asks on every bar about all that it ever drew. Only what stands is
// looked for.
void what_went_before_the_oldest_is_not_looked_for() {
    DrawingArena<LineRec> lines{StandingDrawings{}};
    std::vector<Line> all;
    for (int i = 0; i < 1000; ++i) all.push_back(pf_line_new(lines, i, i, i, i));
    for (int i = 0; i < 990; ++i) pf_line_delete(lines, all[i]);
    std::size_t standing = 0;
    lookups = 0;
    for (const auto line : all) standing += lines.alive(line.id);
    require(standing == 10, "wrong answers");
    require(lookups == 10, "1,000 questions, ten of them about lines that stand, made "
                               + std::to_string(lookups) + " look-ups");
}

// A long text that a short one replaces is given back once, not with every
// call that follows.
void a_long_text_is_given_back_once() {
    ScriptCacheScope scope{ScriptCachePolicy{}};
    DrawingArena<LabelRec> labels(50);
    const auto h = pf_label_new(labels, 1, 2, "short");
    const auto empty = scope.resident_bytes();
    pf_label_set_text(labels, h, std::string(4000, 'x'));
    require(scope.resident_bytes() >= 4000, "a long text is not paid for");
    pf_label_set_text(labels, h, "short");
    for (std::size_t i = 0; i < kCalls; ++i) pf_label_set_x(labels, h, static_cast<std::int64_t>(i));
    require(scope.resident_bytes() == empty,
            std::to_string(empty) + " bytes were paid for, and now it is "
                + std::to_string(scope.resident_bytes()));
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
    const bool copies = holds("a call copies nothing", nothing_is_copied);
    const bool finds = holds("a call looks once", one_lookup_a_call);
    const bool skips = holds("what went is not looked for", what_went_before_the_oldest_is_not_looked_for);
    const bool pays = holds("a long text is given back once", a_long_text_is_given_back_once);
    return copies && finds && skips && pays ? 0 : 1;
}
