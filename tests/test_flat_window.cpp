// One target: a window holds the same bits whether it lies in one block, in
// pages or on its work file, through new bars, corrections, bars taken back,
// new lengths, saves and ways back.
#include <pineforge/series.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <random>

using namespace pineforge;

namespace {

std::uint64_t bits(double value) {
    std::uint64_t result;
    std::memcpy(&result, &value, sizeof result);
    return result;
}

void require(bool holds, const char* what, std::size_t length, int step) {
    if (holds) return;
    std::fprintf(stderr, "FAIL: %s (length %zu, step %d)\n", what, length, step);
    std::exit(1);
}

// Missing, infinite, equal and signed zero values among random ones.
double drawn(std::mt19937_64& random) {
    switch (random() % 12) {
        case 0: return na<double>();
        case 1: return std::numeric_limits<double>::infinity();
        case 2: return -std::numeric_limits<double>::infinity();
        case 3: return 0.0;
        case 4: return -0.0;
        case 5: return 100.25;
        default: return static_cast<double>(static_cast<std::int64_t>(random())) / 4294967296.0;
    }
}

// The same values in a plain list, the newest in front.
struct Model {
    std::size_t capacity;
    std::deque<double> values;
};

void compare(const DynamicRingBuffer<double>& ring, const Model& model, const char* what,
             std::size_t offset, int step) {
    const double expected = offset < model.values.size() ? model.values[offset] : na<double>();
    require(bits(ring[offset]) == bits(expected), what, model.capacity, step);
}

void walk(std::size_t length, int steps, std::uint64_t seed) {
    std::mt19937_64 random(seed);
    DynamicRingBuffer<double> ring(length);
    Model model{length, {}};
    auto saved_ring = std::make_unique<DynamicRingBuffer<double>>(ring);
    auto saved_model = model;
    for (int step = 0; step != steps; ++step) {
        const double value = drawn(random);
        bool all = step + 1 == steps;
        const auto kind = random() % 64;
        if (kind < 40) {
            const auto evicted = model.values.size() == model.capacity
                ? std::optional<double>(model.values.back()) : std::nullopt;
            ring.push_front(value);
            model.values.push_front(value);
            if (evicted) model.values.pop_back();
            if (kind < 4) {
                compare(ring, model, "a new bar", 0, step);
                ring.undo_push_front(evicted);
                model.values.pop_front();
                if (evicted) model.values.push_back(*evicted);
            }
        } else if (kind < 54) {
            ring.update_front(value);
            if (model.values.empty()) model.values.push_front(value);
            else model.values.front() = value;
        } else if (kind < 57) {
            // A save goes into the copy that stands there or into a new one.
            if (kind == 54) saved_ring = std::make_unique<DynamicRingBuffer<double>>(ring);
            else *saved_ring = ring;
            saved_model = model;
        } else if (kind < 63) {
            ring = *saved_ring;
            model = saved_model;
            all = true;
        } else if (random() % 8 == 0) {
            const auto wanted = 1 + random() % (2 * length);
            ring.resize(wanted);
            model.capacity = wanted;
            if (model.values.size() > wanted) model.values.resize(wanted);
            all = true;
        }
        require(ring.size() == model.values.size(), "the number of bars", length, step);
        for (const std::size_t offset : {std::size_t{0}, std::size_t{1}, model.capacity - 1,
                                         model.capacity, std::size_t{random() % model.capacity}})
            compare(ring, model, "the window", offset, step);
        for (std::size_t offset = 0; all && offset != model.values.size(); ++offset)
            compare(ring, model, "the whole window", offset, step);
    }
    for (std::size_t offset = 0; offset != saved_model.values.size(); ++offset)
        compare(*saved_ring, saved_model, "the saved copy", offset, steps);
}

// So many bytes for the windows of a run.
struct Memory {
    std::shared_ptr<detail::StoreMemory> before = detail::StoreMemory::current();
    explicit Memory(std::size_t bytes) {
        detail::StoreMemory::Limits limits;
        limits.fill(std::numeric_limits<std::size_t>::max());
        limits[static_cast<unsigned>(detail::Store::history)] = bytes;
        detail::StoreMemory::current() = std::make_shared<detail::StoreMemory>(limits);
    }
    ~Memory() { detail::StoreMemory::current() = before; }
};

}  // namespace

int main() {
    for (std::size_t length = 1; length <= 500; ++length) walk(length, 2000, length);
    for (const std::size_t length : {1023, 1024, 1025, 2057, 5000}) walk(length, 20000, length);
    // No room at all, room for one of the copies, room for some pages.
    for (const std::size_t bytes : {0, 1000, 5000, 20000, 60000}) {
        const Memory memory(bytes);
        for (const std::size_t length : {1, 2, 14, 100, 500, 1024, 3000}) walk(length, 2000, length + bytes);
    }
    std::puts("flat, paged and spilled windows agree");
}
