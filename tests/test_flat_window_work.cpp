// One target: what a window does beside keeping values. One of up to 1,024
// values never looks at the page table, a walk over a longer one looks once for
// each page, and the way back to a saved copy costs the places written since,
// whatever the window's length.
#include <pineforge/series.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace pineforge;

namespace {

void require_equal(std::uint64_t counted, std::uint64_t expected, const char* what, int length) {
    if (counted == expected) return;
    std::fprintf(stderr, "FAIL: %s: %llu, expected %llu (length %d)\n", what,
                 static_cast<unsigned long long>(counted),
                 static_cast<unsigned long long>(expected), length);
    std::exit(1);
}

// At each bar a push, an update and a read.
DynamicRingBuffer<double> filled(int length, int bars, WindowCacheCapacity capacity) {
    DynamicRingBuffer<double> ring(static_cast<std::size_t>(length), capacity);
    int newest = 0;
    for (int bar = 0; bar != bars; ++bar) {
        ring.push_front(bar);
        ring.update_front(bar + 0.5);
        newest += ring[0] == bar + 0.5;
    }
    require_equal(newest, bars, "bars that read their own value", length);
    return ring;
}

// One calculation writes one place, so going back brings one value.
void ways_back(int length, WindowCacheCapacity capacity, std::uint64_t file_writes) {
    auto ring = filled(length, 2 * length + 3, capacity);
    auto saved = ring;
    // The first write after a save may give the window memory of its own.
    ring.push_front(-1.0);
    ring = saved;
    const auto before = ring.cache_stats();
    const auto alone = saved.cache_stats();
    for (int i = 0; i != 100; ++i) {
        ring.push_front(-1.0);
        ring.update_front(-2.0);
        ring = saved;
    }
    const auto after = ring.cache_stats();
    require_equal(after.copied_values - before.copied_values, 100, "values brought back", length);
    require_equal(after.backing_writes - before.backing_writes, file_writes,
                  "writes to the work file", length);
    // Several threads may copy a saved window at a time: its read lines rest.
    const auto copied = saved.cache_stats();
    require_equal(copied.hits + copied.misses, alone.hits + alone.misses,
                  "values looked up in the saved window's read lines", length);
    // A save into the copy that stands there is the same way.
    const auto saves = saved.cache_stats();
    for (int i = 0; i != 100; ++i) {
        ring.push_front(i);
        saved = ring;
    }
    require_equal(saved.cache_stats().copied_values - saves.copied_values, 100,
                  "values saved", length);
}

// From the oldest value to the newest, at every bar or some bars apart: the ring
// begins at another slot each time, and at first it holds only a part of its length.
void walks(int length, WindowCacheCapacity capacity, std::size_t bars, std::size_t apart,
           std::uint64_t most) {
    DynamicRingBuffer<double> ring(static_cast<std::size_t>(length), capacity);
    std::vector<double> sent;
    while (sent.size() != bars) {
        sent.push_back(static_cast<double>(sent.size()) + 0.5);
        ring.push_front(sent.back());
        if (sent.size() % apart) continue;
        const auto before = ring.cache_stats().page_looks;
        int wrong = 0;
        auto value = ring.oldest();
        for (auto i = sent.size() - ring.size(); i != sent.size(); ++i, ++value)
            wrong += *value != sent[i];
        require_equal(wrong, 0, "values of a walk that are not the ones sent", length);
        const auto looks = ring.cache_stats().page_looks - before;
        if (looks <= most) continue;
        std::fprintf(stderr, "FAIL: looks at the page table in one walk: %llu, expected at most %llu "
                             "(length %d)\n", static_cast<unsigned long long>(looks),
                     static_cast<unsigned long long>(most), length);
        std::exit(1);
    }
}

}  // namespace

int main() {
    const auto room = WindowCacheScope::current();
    for (const int length : {10, 1'024})
        require_equal(filled(length, 30'000, room).cache_stats().page_looks, 0,
                      "looks at the page table", length);
    // A longer window looks once for each value.
    require_equal(filled(10'000, 30'000, room).cache_stats().page_looks, 90'000,
                  "looks of a window in pages", 10'000);
    for (const int length : {10, 10'000}) ways_back(length, room, 0);
    // On the work file: a push, its correction and the value brought back.
    ways_back(10'000, {1}, 300);
    // One look for each page, and one more for the page in which the ring begins and ends.
    walks(5'000, room, 10'000, 5'000, 6);
    for (const int length : {1'023, 1'024}) walks(length, room, 2'050, 1, 0);
    for (const int length : {1'025, 2'047, 2'048}) walks(length, room, 4'098, 1, 3);
    walks(2'049, room, 4'100, 1, 4);
    // Declared longer than the memory for it: its two ends lie there, with nothing between them.
    walks(static_cast<int>((room.pages + 8) * 1'024), room, 3'000, 89, 4);
    // On the work file each value is read by itself.
    walks(2'049, {1}, 4'100, 89, 2'049);
    std::puts("a window does its own work and no more");
}
