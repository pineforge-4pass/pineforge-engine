// What one more put costs a map that lives in the backing of the script's store:
// the calls of the backing, and the pages that they change. A put writes a slot,
// a link, a bucket and the header where they lie, so both numbers are the same
// in a small map and in a large one.
#include <pineforge/detail/o1_store.hpp>
#include <pineforge/detail/scratch_backing.hpp>
#include <pineforge/map.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::detail;

constexpr std::uint32_t kPage = 4096;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

class CountingBacking final : public ScratchBacking {
public:
    explicit CountingBacking(ScratchBacking& inner)
        : ScratchBacking(inner.kind(), inner.page_size()), inner_(inner) {}
    std::uint64_t page_count() const noexcept override { return inner_.page_count(); }
    void restart() {
        calls = 0;
        changed.clear();
    }

    mutable std::uint64_t calls = 0;
    std::set<ScratchPageId> changed;

protected:
    ScratchStatus do_read_page(ScratchPageId id, ScratchBuffer destination) const noexcept override {
        ++calls;
        return inner_.read_page(id, destination);
    }
    // Pages 0 and 1 are the superblocks. The last 16 bytes of every other page
    // are zero, unless it keeps the old bytes of a page: then they name it.
    ScratchStatus do_write_page(ScratchPageId id, ScratchBytes source) noexcept override {
        ++calls;
        const std::byte* const end = source.data + source.size;
        if (id > 1 && std::all_of(end - 16, end - 8, [](std::byte b) { return b == std::byte{0}; }))
            changed.insert(id);
        return inner_.write_page(id, source);
    }
    ScratchStatus do_sync(ScratchDurability durability) noexcept override {
        ++calls;
        return inner_.sync(durability);
    }

private:
    ScratchBacking& inner_;
};

struct Cost {
    std::uint64_t calls = 0;
    std::uint64_t pages = 0;
};

std::string text(const Cost& cost) {
    return std::to_string(cost.calls) + " calls and " + std::to_string(cost.pages) + " pages";
}

// The usual cost of one more put in a map of so many pairs.
Cost one_more_put(int pairs) {
    std::vector<std::byte> storage(std::size_t{8192} * kPage);
    FixedMemoryScratchBacking memory(ScratchBuffer{storage.data(), storage.size()}, kPage);
    CountingBacking backing(memory);
    o1::Shape shape;
    shape.page_bytes = kPage;
    shape.resident_pages = o1::kMaxResidentPages;
    const auto store = o1::Store::open(shape, backing);
    MapStoreScope scope(std::make_shared<MapStoreHolder>(*store));
    auto map = pineforge::PineMap<int, double>::new_(0);
    {
        auto fill = store->begin();
        for (int key = 0; key < pairs; ++key) map.put(key, key + 0.5);
        fill->commit();
    }

    constexpr int kMore = 64;
    std::vector<std::uint64_t> calls;
    std::vector<std::uint64_t> pages;
    for (int key = pairs; key < pairs + kMore; ++key) {
        // The first put of the key brings its pages in. What is counted then is
        // the second one, which finds them all in the cache.
        map.put(key, 0.0);
        map.remove(key);
        backing.restart();
        map.put(key, key + 0.5);
        const Cost cost{backing.calls, backing.changed.size()};
        // Its four pieces of 56, 40, 8 and 64 bytes reach at most nine cells,
        // each on another page. A page costs three calls and a commit three.
        require(cost.pages >= 1 && cost.pages <= 9 && cost.calls <= 30,
                "put of key " + std::to_string(key) + " takes " + text(cost));
        calls.push_back(cost.calls);
        pages.push_back(cost.pages);
    }
    require(map.size() == pairs + kMore, "every pair is in the map");
    for (int key = 0; key < pairs + kMore; ++key)
        require(map.get(key) == key + 0.5, "the value of key " + std::to_string(key));
    std::sort(calls.begin(), calls.end());
    std::sort(pages.begin(), pages.end());
    return {calls[kMore / 2], pages[kMore / 2]};
}

// The most that the first put costs when a loop makes a new map in each pass.
Cost first_put_of_a_new_map() {
    std::vector<std::byte> storage(std::size_t{1024} * kPage);
    FixedMemoryScratchBacking memory(ScratchBuffer{storage.data(), storage.size()}, kPage);
    CountingBacking backing(memory);
    const auto store = o1::Store::open(o1::Shape{}, backing);
    MapStoreScope scope(std::make_shared<MapStoreHolder>(*store));
    Cost most;
    for (int pass = 0; pass < 3; ++pass) {
        auto map = pineforge::PineMap<std::string, double>::new_(0);
        backing.restart();
        map.put("key", pass + 0.5);
        most.calls = std::max<std::uint64_t>(most.calls, backing.calls);
        most.pages = std::max<std::uint64_t>(most.pages, backing.changed.size());
        require(map.size() == 1 && map.get("key") == pass + 0.5, "the pair is in the new map");
    }
    return most;
}
} // namespace

int main() {
    try {
        const Cost small = one_more_put(500);
        const Cost large = one_more_put(50000);
        const std::string both = "one more put takes " + text(small) + " with 500 pairs, " + text(large)
                               + " with 50,000";
        require(small.calls == large.calls && small.pages == large.pages, both);
        // The slot and the link before it, the bucket, the header: three pages.
        // One more where the slot starts a page.
        require(large.pages <= 4 && large.calls <= 15, both);
        // It makes room for 4,096 pairs, more than 100 pages. The room is only a
        // size: the pair, its bucket and the headers are what is written.
        const Cost first = first_put_of_a_new_map();
        std::printf("the first put of a new map takes %s\n", text(first).c_str());
        require(first.pages <= 8, "the first put of a new map takes " + text(first));
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "test_map_put_calls: %s\n", error.what());
        return 1;
    }
}
