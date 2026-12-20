#include <pineforge/detail/scratch_store.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>

namespace {
using namespace pineforge::detail;
using namespace pineforge::detail::scratch_impl;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void ok(ScratchStatus status) {
    require(status == ScratchStatus::ok, "scratch operation failed");
}

// Use the page interface directly so the two eviction reads never depend on
// which route a key comparison takes. Only the backing can supply a missing page.
struct Pages final : ScratchBacking {
    static constexpr std::size_t size = 512;
    std::array<std::array<Byte, size>, 16> pages{};
    std::uint64_t extent = 0;
    bool fail = false;
    std::unique_ptr<Byte[]> workspace;
    Core* store;

    Pages() : ScratchBacking(ScratchBackingKind::test_memory, size) {
        const auto compare = [](void*, const ScratchByteSource& a, const ScratchByteSource& b,
                                int& result) noexcept {
            result = (a.size() > b.size()) - (a.size() < b.size());
            return ScratchStatus::ok;
        };
        ScratchStoreConfig config{2, size, 1, 2, {1, nullptr, compare}, ScratchOpenMode::create_empty};
        const auto bytes = Core::required_bytes(config, this);
        workspace = std::make_unique<Byte[]>(bytes);
        store = new (workspace.get()) Core(config, this, bytes);
        ok(store->open_status_);
        extent = store->cur_.hw = 8;
        store->cur_.iheight = 2;
        for (std::size_t i = 2; i < extent; ++i) {
            st32(pages[i].data() + 4, 3);
            st64(pages[i].data() + 32, 100 + i);
            st64(pages[i].data() + 48, 200 + i);
        }
    }
    ~Pages() override { store->~Core(); }
    std::uint64_t page_count() const noexcept override { return extent; }
    ScratchStatus do_read_page(ScratchPageId id, ScratchBuffer dst) const noexcept override {
        if (id >= extent) return ScratchStatus::not_found;
        if (fail) {
            std::memset(dst.data, 0xee, size);
            return ScratchStatus::io_error;
        }
        std::memcpy(dst.data, pages[id].data(), size);
        return ScratchStatus::ok;
    }
    ScratchStatus do_write_page(ScratchPageId id, ScratchBytes src) noexcept override {
        if (id >= pages.size()) return ScratchStatus::io_error;
        std::memcpy(pages[id].data(), src.data, size);
        if (id >= extent) extent = id + 1;
        return ScratchStatus::ok;
    }
    ScratchStatus do_sync(ScratchDurability) noexcept override { return ScratchStatus::ok; }

    void evict() {
        Byte page[size];
        ok(store->rd_full(6, page));
        ok(store->rd_full(7, page));
    }
    std::uint64_t word(std::uint64_t id, std::size_t offset) {
        Byte raw[8];
        ok(store->rd(id, offset, sizeof raw, raw));
        return ld64(raw);
    }
};

void short_read_after_eviction() {
    Pages p;
    auto& s = *p.store;
    require(p.word(2, 48) == 202, "cold probe");
    p.evict();
    const auto before = s.stats().page_reads;
    require(p.word(2, 48) == 202, "evicted probe");
    require(s.stats().page_reads == before, "short probe fetched the page twice");
    p.fail = true;
    Byte page[Pages::size];
    require(s.rd_full(2, page) == ScratchStatus::io_error, "full read must reach backing");
    Byte raw[8]{};
    require(s.rd(2, 48, 8, raw) == ScratchStatus::io_error && ld64(raw) == 0,
            "failed read left a usable span or published partial bytes");
    p.fail = false;
    require(p.word(2, 48) == 202, "recovery must load the page");
    ok(s.begin());
    ok(s.wr64(2, 48, 999));
    require(p.word(2, 48) == 999, "pending write hidden");
    p.evict();
    ok(s.rollback());
    require(p.word(2, 48) == 202, "rolled-back bytes survived");

    // A short hit still takes its ordinary place in the page cache. Page
    // three is dirty and older than four, so it must be written out now.
    ok(s.begin());
    ok(s.wr64(3, 48, 888));
    require(p.word(4, 48) == 204, "clean neighbour");
    const auto dirty = s.stats();
    require(p.word(2, 48) == 202 && s.stats().page_reads == dirty.page_reads, "expected short hit");
    require(s.stats().page_writes == dirty.page_writes + 1 && ld64(p.pages[3].data() + 48) == 888,
            "short hit skipped the dirty victim");
    ok(s.rollback());
}

void disposable_cell_links() {
    Pages p;
    auto& s = *p.store;
    ok(s.begin());
    constexpr std::uint64_t cell = (2u << 16) | 5;
    st64(p.pages[2].data() + 368, 61);
    for (std::size_t i = 1; i <= 4; ++i) st64(p.pages[2].data() + 24 + 64 * i, i);
    require(p.word(2, 368) == 61, "old cell tail");
    for (std::size_t i = 1; i <= 4; ++i) require(p.word(2, 24 + 64 * i) == i, "cell payload");
    ok(s.blob_free(cell << 1));
    p.evict();
    const auto freed = s.stats().page_reads;
    require(p.word(2, 88) == 1 && s.stats().page_reads == freed, "free link displaced a probe");
    std::uint64_t taken = 0;
    ok(s.cell_alloc(taken));
    require(taken == cell && s.cur_.cell_free == 0, "wrong cell or successor");
    p.evict();
    const auto taken_reads = s.stats().page_reads;
    require(p.word(2, 152) == 2 && s.stats().page_reads == taken_reads, "allocation displaced a probe");
    ok(s.wr64(2, 368, 123));
    require(p.word(2, 368) == 123, "reused cell returned its old payload");
    ok(s.rollback());
}

void count_and_first_entry() {
    Pages p;
    auto& s = *p.store;
    std::uint64_t handle = 0;
    ok(s.leaf_entry(2, 0, handle));
    require(handle == 102, "first handle");
    p.evict();
    const auto before = s.stats().page_reads;
    std::uint32_t count = 0;
    ok(s.index_count(2, count));
    require(count == 3 && s.stats().page_reads == before, "count not kept with first handle");
    ok(s.begin());
    ok(s.wr64(2, 48, 444));
    require(p.word(2, 8) == 1, "stale journal stamp");
    ok(s.wr32(2, 4, 2));
    ok(s.index_count(2, count));
    require(count == 2, "stale node count");
    ok(s.rollback());
}

void collisions_during_stream() {
    Pages p;
    auto& s = *p.store;
    // These four cells share a set; the first and last also shared one
    // position when each position could hold only a single probe.
    constexpr std::array<std::size_t, 4> offsets{24, 88, 152, 280};
    for (auto off : offsets) st64(p.pages[2].data() + off, off);
    constexpr std::uint64_t cell = (2u << 16) | 5;
    st64(p.pages[2].data() + 336, cell + 1);
    std::array<Byte, 112> expected{}, actual{};
    for (std::size_t i = 0; i < expected.size(); ++i) expected[i] = static_cast<Byte>(i + 1);
    std::memcpy(p.pages[2].data() + 344, expected.data(), 56);
    std::memcpy(p.pages[2].data() + 408, expected.data() + 56, 56);
    for (auto off : offsets) require(p.word(2, off) == off, "warm probe");
    Core::BlobPos pos;
    ok(s.blob_read(cell << 1, 0, actual.size(), actual.data(), pos));
    require(actual == expected, "stream followed the wrong link");
    for (auto off : offsets) {
        p.evict();
        const auto before = s.stats().page_reads;
        require(p.word(2, off) == off, "collision returned another cell");
        require(s.stats().page_reads == before, "collision evicted a reusable probe");
    }
    ok(s.begin());
    ok(s.free_page(2));
    std::uint64_t id = 0;
    ok(s.alloc_page(id));
    require(id == 2, "expected the freed page");
    std::array<Byte, Pages::size> replacement{};
    st64(replacement.data() + 280, 777);
    ok(s.wr_page(id, replacement.data()));
    require(p.word(id, 280) == 777, "reused page returned the previous cell");
    ok(s.rollback());
}
} // namespace

int main() {
    short_read_after_eviction();
    disposable_cell_links();
    count_and_first_entry();
    collisions_during_stream();
}
