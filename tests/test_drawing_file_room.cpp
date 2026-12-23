// Drawings that went to a file are changed in their place there. The file holds
// at most twice what a program can still read, and a copy for each saved state.
#include <pineforge/drawing.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <vector>

using namespace pineforge;

namespace {

constexpr int kNoCount = std::numeric_limits<int>::max();
int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    std::cerr << "FAIL " << what << '\n';
    ++failures;
}

// The rows, 16 bytes for the way to each of them, and their texts.
template<class Rec>
std::uint64_t what_lives(std::uint64_t drawings, std::uint64_t text = 0) {
    return drawings * (sizeof(Rec) + 16 + text);
}

// A small file is left as it is, so 64 KiB come on top.
void holds(const std::string& name, std::uint64_t bytes, std::uint64_t lives,
           std::uint64_t saved = 0) {
    const auto room = 2 * lives + 64 * 1024 + saved;
    std::cerr << name << ": " << bytes << " bytes in the file, at most " << room << '\n';
    check(bytes <= room, name + ": the file keeps what nobody reads any more");
}

// Every line moves again and again, at first beside a saved state.
void lines_that_move(const std::string& where) {
    constexpr int n = 1000;
    DrawingArena<LineRec> lines(kNoCount);
    for (int i = 0; i < n; ++i) pf_line_new(lines, i, i + 0.5, i, 0);
    const auto move = [&](int first, int last) {
        for (int round = first; round <= last; ++round)
            for (int i = 0; i < n; ++i) pf_line_set_xy2(lines, Line{i}, i + round, round);
    };
    const auto stand_at = [](DrawingArena<LineRec>& arena, int round) {
        for (int i = 0; i < n; ++i) {
            const Line h{i};
            if (pf_line_get_x1(arena, h) != i || pf_line_get_y1(arena, h) != i + 0.5
                || pf_line_get_x2(arena, h) != i + round || pf_line_get_y2(arena, h) != round)
                return false;
        }
        return true;
    };
    const auto lives = what_lives<LineRec>(n);
    {
        auto saved = lines;
        move(1, 15);
        holds("lines that move beside a saved state" + where, lines.archive_bytes(), lives, lives);
        check(stand_at(saved, 0), "a saved state lost its lines" + where);
    }
    move(16, 30);
    holds("lines that move" + where, lines.archive_bytes(), lives);
    check(lines.spilled_records() == n && stand_at(lines, 30), "a line did not move" + where);
}

// A limit takes the oldest lines away. A copy can still ask for what they were.
template<class Limit>
void lines_with_a_limit(const std::string& name, Limit limit) {
    constexpr int n = 10000;
    DrawingArena<LineRec> lines(limit);
    for (int i = 0; i < n; ++i) pf_line_new(lines, i, i + 0.5, i + 1, -i);
    holds(name, lines.archive_bytes(), what_lives<LineRec>(n));
    bool same = true;
    for (int i = 0; i < n; i += 997) {
        const auto twin = pf_line_copy(lines, Line{i});
        same = same && pf_line_get_x1(lines, twin) == i && pf_line_get_y1(lines, twin) == i + 0.5
            && pf_line_get_x2(lines, twin) == i + 1 && pf_line_get_y2(lines, twin) == -i;
    }
    check(same, name + ": a copy of an old line is another line");
}

// A hundred lines stand, and each new one takes the place of the oldest.
void lines_that_stand(const std::string& where) {
    DrawingArena<LineRec> lines{StandingDrawings{}};
    std::deque<Line> standing;
    std::uint64_t most = 0;
    for (int i = 0; i < 10000; ++i) {
        standing.push_back(pf_line_new(lines, i, i + 0.5, i + 1, -i));
        if (standing.size() > 100) {
            pf_line_delete(lines, standing.front());
            standing.pop_front();
        }
        most = std::max(most, lines.archive_bytes());
    }
    holds("lines that stand" + where, most, what_lives<LineRec>(101));
    bool same = lines.spilled_records() != 0 && lines.order().size() == 100 && !lines.alive(17);
    for (const auto h : standing)
        same = same && pf_line_get_x1(lines, h) == h.id && pf_line_get_y2(lines, h) == -h.id;
    check(same, "a standing line is another line" + where);
}

std::string text(int i, int round) {
    return std::string(5 + (i * 7 + round * 11) % 56, static_cast<char>('a' + (i + round) % 26));
}

// Texts of all lengths, longer and shorter than the ones before.
void labels_with_new_texts(const std::string& where) {
    constexpr int n = 300, rounds = 60;
    DrawingArena<LabelRec> labels(kNoCount);
    for (int i = 0; i < n; ++i) pf_label_new(labels, i, i + 0.5, text(i, 0));
    std::uint64_t most = 0;
    for (int round = 1; round <= rounds; ++round)
        for (int i = 0; i < n; ++i) {
            pf_label_set_text(labels, Label{i}, text(i, round));
            pf_label_set_x(labels, Label{i}, i + round);
            most = std::max(most, labels.archive_bytes());
        }
    holds("labels with new texts" + where, most, what_lives<LabelRec>(n, 60));
    bool same = true;
    for (int i = 0; i < n; ++i)
        same = same && pf_label_get_x(labels, Label{i}) == i + rounds
            && pf_label_get_y(labels, Label{i}) == i + 0.5
            && pf_label_get_text(labels, Label{i}) == text(i, rounds);
    check(same, "a label has another text" + where);
}

// A state is saved before each change, as in a run that can take a bar back.
void a_saved_state_for_each_change(const std::string& where) {
    constexpr int n = 1000;
    DrawingArena<LineRec> lines(kNoCount);
    for (int i = 0; i < n; ++i) pf_line_new(lines, i, i + 0.5, i + 1, 0);
    std::vector<double> now(n, 0), before;
    auto saved = lines;
    std::uint64_t most = 0;
    bool apart = true;
    for (int step = 1; step <= 3000; ++step) {
        saved = lines;
        before = now;
        const Line h{step * 7 % n};
        pf_line_set_y2(lines, h, step);
        now[h.id] = step;
        most = std::max(most, lines.archive_bytes());
        apart = apart && pf_line_get_y2(saved, h) == before[h.id] && pf_line_get_y2(lines, h) == step;
    }
    // One change writes a row and the nodes on the way to it.
    holds("a saved state for each change" + where, most, what_lives<LineRec>(n), 1024);
    check(apart, "a change reached the saved state" + where);
    lines = saved;
    bool same = true;
    for (int i = 0; i < n; ++i)
        same = same && pf_line_get_x1(lines, Line{i}) == i && pf_line_get_y2(lines, Line{i}) == before[i];
    check(same, "a saved state brought back another line" + where);
}

void all_of_them(const std::string& where) {
    lines_that_move(where);
    lines_with_a_limit("lines with a limit" + where, 50);
    lines_with_a_limit("lines in slots" + where, drawing_bound_from_declared_count<LineRec>(50));
    lines_that_stand(where);
    labels_with_new_texts(where);
    a_saved_state_for_each_change(where);
}

// A run keeps its stores in one file. Two that grow there in turn stay where they
// are: a store that moved would leave the blocks of its old place behind.
void blocks_in_the_file_of_a_run() {
    constexpr int n = 22000;
    const auto run = std::make_shared<detail::ScratchRun>(std::size_t{1} << 20);
    const detail::ScratchRun::Scope scope(run);
    DrawingArena<LineRec> lines(kNoCount);
    DrawingArena<BoxRec> boxes(kNoCount);
    for (int i = 0; i < n; ++i) {
        pf_line_new(lines, i, i, i + 1, i);
        pf_box_new(boxes, i, i + 1, i + 1, i);
    }
    struct stat file {};
    if (::fstat(run->descriptor(false), &file) != 0) return check(false, "the run has no file");
    const auto blocks = static_cast<std::uint64_t>(file.st_blocks) * 512;
    const auto room = (what_lives<LineRec>(n) + what_lives<BoxRec>(n)) / 2 * 3;
    std::cerr << "blocks in the file of a run: " << blocks << ", at most " << room << '\n';
    check(blocks <= room, "the file of a run keeps old places of the drawings");
}

} // namespace

int main() {
    ScriptCachePolicy policy;
    policy.resident_bytes = 1; // no drawing stays in memory
    const ScriptCacheScope memory(policy);
    all_of_them("");
    for (const std::size_t budget : {std::size_t{0}, std::size_t{1} << 20}) {
        const detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(budget));
        all_of_them(budget ? ", in a run with a few pages in memory" : ", in a run");
    }
    blocks_in_the_file_of_a_run();
    return failures == 0 ? 0 : 1;
}
