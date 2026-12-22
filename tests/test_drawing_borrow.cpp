#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"
#include "report_sink_failure_fixture.hpp"

#include <pineforge/drawing.hpp>

#include <cmath>
#include <iostream>
#include <type_traits>
#include <utility>

namespace {
using namespace pineforge;
using cr150_w1::require;

// The same workload must measure the old reference API and the holder API.
template<class R>
std::enable_if_t<detail::is_builtin_drawing_record_v<std::remove_const_t<R>>, R&>
record(R& value) { return value; }
template<class H>
auto record(H& held) -> decltype(*held) { return *held; }

std::string text(int i) {
    std::string s(4096, 'a' + i % 26);
    s[4] = '\0';
    s += std::to_string(i);
    return s;
}

bool negative_zero(double value) {
    return value == 0 && std::signbit(value);
}

struct Sample {
    std::size_t heap;
    std::size_t resident;
};

constexpr int n = 384;
// Allow one 4096-byte page for deque block alignment and lazy scratch bookkeeping.
constexpr std::size_t allowance = 4096;

bool close_bytes(std::size_t a, std::size_t b) {
    return std::max(a, b) - std::min(a, b) <= allowance;
}

template<class Rec, bool write>
bool growth(const char* name) {
    ScriptCachePolicy policy;
    policy.resident_bytes = 1;
    ScriptCacheScope scope(policy);
    DrawingArena<Rec> store(2);
    std::conditional_t<write, DrawingArena<Rec>, const DrawingArena<Rec>>& arena = store;
    constexpr bool line = std::is_same_v<Rec, LineRec>;
    auto step = [&](int i) {
        if constexpr (line) {
            const auto id = pf_line_new(store, i, i + 0.5, i + 1, i + 1.5).id;
            auto&& held = arena.at(id);
            auto& r = record(held);
            require(id == i && r.alive && r.x1 == i, "line borrow");
            if constexpr (write) {
                r.x1 = -i - 1;
                r.y1 = -0.0;
            }
        } else {
            const auto id = pf_label_new(store, i, i + 0.5, text(i)).id;
            auto&& held = arena.at(id);
            auto& r = record(held);
            require(id == i && r.alive && r.text == text(i), "label borrow");
            if constexpr (write) {
                r.x = -i - 1;
                r.y = -0.0;
                r.text.back() = '!';
            }
        }
    };
    const auto before = global_allocation::live_bytes;
    global_allocation::recording = true;
    const auto sample = [&](int first) {
        for (int i = first; i < first + n; ++i) step(i);
        return Sample{global_allocation::live_bytes - before, scope.resident_bytes()};
    };
    const auto one = sample(0);
    const auto two = sample(n);
    global_allocation::recording = false;
    if (arena.size() != 2 * n || arena.spilled_records() != 2 * n) {
        std::cerr << "NOT COMPARED " << name << ": issued=" << arena.size()
                  << " spilled=" << arena.spilled_records() << " expected=" << 2 * n << '\n';
        return false;
    }
    const bool bounded = close_bytes(one.heap, two.heap) && close_bytes(one.resident, two.resident);
    std::cerr << (bounded ? "" : "FAIL ") << name << " N=" << n
              << " heap/resident=" << one.heap << '/' << one.resident
              << " 2N=" << two.heap << '/' << two.resident << " allowance=" << allowance << '\n';

    // A getter on a deleted ID reports missing. Copying it exposes its last
    // fields through ordinary getters, even for the earliest collected IDs.
    store.erase(2 * n - 1);
    require(!arena.alive(2 * n - 1), "explicit deletion");
    int compared = 0;
    for (int i = 0; i < 2 * n; ++i) {
        const auto x = write ? -i - 1 : i;
        if constexpr (line) {
            if (i == 2 * n - 1) require(is_na(pf_line_get_x1(store, Line{i})), "deleted line");
            const auto h = pf_line_copy(store, Line{i});
            const auto y = pf_line_get_y1(store, h);
            require(pf_line_get_x1(store, h) == x && (write ? negative_zero(y) : y == i + 0.5)
                    && pf_line_get_x2(store, h) == i + 1 && pf_line_get_y2(store, h) == i + 1.5,
                    "line readback");
        } else {
            if (i == 2 * n - 1) require(pf_label_get_text(store, Label{i}).empty(), "deleted label");
            const auto h = pf_label_copy(store, Label{i});
            auto expected = text(i);
            if constexpr (write) expected.back() = '!';
            const auto y = pf_label_get_y(store, h);
            require(pf_label_get_x(store, h) == x && (write ? negative_zero(y) : y == i + 0.5)
                    && pf_label_get_text(store, h) == expected, "label readback");
        }
        ++compared;
    }
    if (!compared || compared != 2 * n) {
        std::cerr << "NOT COMPARED " << name << ": read=" << compared << " expected=" << 2 * n << '\n';
        return false;
    }
    return bounded;
}

void lifetime() {
    const auto original = text(7);
    auto check = [&](const LabelRec& r, bool alive) {
        require(r.alive == alive && r.x == 7 && negative_zero(r.y) && r.text == original
                && r.xloc == XLoc::bar_time && r.yloc == YLoc::abovebar, "held label bytes");
    };
    auto survivor = [&] {
        DrawingArena<LabelRec> arena(201);
        const auto h = pf_label_new(arena, 7, -0.0, original, XLoc::bar_time, YLoc::abovebar);
        auto held = pf_require_live(std::as_const(arena), h);
        check(record(held), true);
        DrawingArena<LabelRec> moved(std::move(arena));
        for (int i = 0; i < 200; ++i) {
            pf_label_new(moved, i, i, "later");
            check(record(held), true);
        }
        pf_label_delete(moved, h);
        check(record(held), false);
        return held;
    }();
    check(record(survivor), false);
}

void visibility_and_replacement() {
    DrawingArena<LineRec> arena;
    const auto h = pf_line_new(arena, 1, 2, 3, 4);
    auto held = pf_require_live(arena, h);
    record(held).x1 = 11;
    require(pf_line_get_x1(arena, h) == 11, "write visible before release");
    auto snapshot = arena;
    record(held).x1 = 12;
    require(pf_line_get_x1(snapshot, h) == 11 && pf_line_get_x1(arena, h) == 12,
            "checkpoint took current value only");
    record(held).alive = false;
    require(!arena.alive(h.id) && snapshot.alive(h.id), "alive sees held value");
    arena = snapshot;
    record(held).x1 = 13;
    require(pf_line_get_x1(arena, h) == 11 && pf_line_get_x1(snapshot, h) == 11,
            "replaced borrow detached");
}

void shared_borrow() {
    ScriptCachePolicy policy;
    policy.resident_bytes = 1;
    ScriptCacheScope scope(policy);
    DrawingArena<BoxRec> arena;
    const auto h = pf_box_new(arena, 1, 2, 3, 4);
    {
        auto&& reader = std::as_const(arena).at(h.id);
        pf_box_set_left(arena, h, 5);
        require(record(reader).left == 5, "reader sees setter");
    }
    require(scope.resident_bytes() == 0 && pf_box_get_left(arena, h) == 5,
            "setter retained the last reader or lost its edit");
    auto first = arena.at(h.id);
    {
        auto second = pf_require_live(arena, h);
        auto copy = second;
        auto moved = std::move(copy);
        auto reader = std::as_const(arena).at(h.id);
        require(&record(first) == &record(second) && &record(second) == &record(moved)
                && &record(reader) == &record(first), "one record per id");
        record(moved).left = 7;
        require(record(reader).left == 7, "const holder sees write");
    }
    require(record(first).left == 7, "surviving borrow");
    record(first).left = 8;
    require(pf_box_get_left(arena, h) == 8, "surviving writer");
    pf_box_set_left(arena, h, 9);
    require(record(first).left == 9, "holder sees setter");
}

void retry_write() {
    ScriptCachePolicy policy;
    policy.resident_bytes = 1;
    ScriptCacheScope scope(policy);
    DrawingArena<LabelRec> arena(2);
    const auto h = pf_label_new(arena, 1, 2, "before");
    const auto after = text(3);
    {
        cr150_w1::FileSizeLimit full(0);
        {
            auto&& held = arena.at(h.id);
            record(held).text = after;
        }
        // Erasing an invalid ID has no I/O of its own.
        cr150_w1::expect_io([&] { arena.erase(-1); }, EFBIG, "scratch_io");
        require(pf_label_get_text(arena, h) == after && scope.resident_bytes() >= after.size(),
                "failed write lost the pending label");
    }
    arena.erase(-1);
    require(scope.resident_bytes() == 0 && pf_label_get_text(arena, h) == after,
            "retry did not publish and release the pending label");
}
} // namespace

int main() try {
    bool ok = growth<LineRec, false>("line const");
    ok &= growth<LineRec, true>("line write");
    ok &= growth<LabelRec, false>("label const");
    ok &= growth<LabelRec, true>("label write");
    if (!ok) return 1;
    lifetime();
    visibility_and_replacement();
    shared_borrow();
    retry_write();
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL drawing borrow: " << error.what() << '\n';
    return 1;
}
