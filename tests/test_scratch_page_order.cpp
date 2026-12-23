// Which page leaves the page cache of the scratch store. A long random run goes
// through the cache and through a plain model side by side, and every call of
// the backing has to be the same, one by one. The model gives each use of a
// page a number and looks at every slot when it needs one: an empty slot goes
// first, the lowest one, and then the page whose last use is the longest ago.
#include <pineforge/detail/scratch_store.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge::detail;
using namespace pineforge::detail::scratch_impl;

constexpr std::size_t kPage = 512;
constexpr std::uint64_t kSteps = 100000;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::uint64_t mix(std::uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

struct Call {
    bool write;
    std::uint64_t page;
    bool failed;
    bool operator==(const Call& other) const {
        return write == other.write && page == other.page && failed == other.failed;
    }
};

// The calls of one side. Some of them fail, by their number alone: as long as
// both sides make the same calls, the same calls fail.
struct Calls {
    std::vector<Call> latest;
    std::uint64_t count = 0;
    std::uint64_t failed_reads = 0;
    std::uint64_t failed_writes = 0;

    bool works(bool write, std::uint64_t page) {
        const bool failed = mix(~count++) % 32 == 0;
        latest.push_back({write, page, failed});
        if (failed) ++(write ? failed_writes : failed_reads);
        return !failed;
    }
};

struct File final : ScratchBacking {
    explicit File(std::size_t pages) : ScratchBacking(ScratchBackingKind::test_memory, kPage), bytes(pages * kPage) {}
    std::uint64_t page_count() const noexcept override { return extent; }
    ScratchStatus do_read_page(ScratchPageId id, ScratchBuffer destination) const noexcept override {
        if (!calls.works(false, id)) {
            std::memset(destination.data, 0xEE, destination.size);
            return ScratchStatus::io_error;
        }
        std::memcpy(destination.data, bytes.data() + id * kPage, kPage);
        return ScratchStatus::ok;
    }
    ScratchStatus do_write_page(ScratchPageId id, ScratchBytes source) noexcept override {
        if (!calls.works(true, id)) return ScratchStatus::io_error;
        std::memcpy(bytes.data() + id * kPage, source.data, kPage);
        return ScratchStatus::ok;
    }
    ScratchStatus do_sync(ScratchDurability) noexcept override { return ScratchStatus::ok; }

    std::vector<std::byte> bytes;
    std::uint64_t extent = 0;
    mutable Calls calls;
};

struct Model {
    struct Slot {
        std::uint64_t page = 0;
        std::uint64_t used = 0;
        std::uint64_t word = 0;
        bool valid = false;
        bool dirty = false;
        bool deferred = false;
    };

    Model(std::size_t slot_count, std::size_t pages) : slots(slot_count), file(pages) {}

    bool read(Slot& slot) {
        if (!calls.works(false, slot.page)) return false;
        slot.word = file[slot.page];
        return true;
    }
    bool write(Slot& slot) {
        if (!calls.works(true, slot.page)) return false;
        file[slot.page] = slot.word;
        slot.dirty = false;
        return true;
    }
    // The slot that holds the page now, or -1 when a call failed.
    std::int32_t use(std::uint64_t page, bool load, bool defer) {
        std::size_t at = 0;
        while (at < slots.size() && !(slots[at].valid && slots[at].page == page)) ++at;
        if (at < slots.size()) {
            if (slots[at].deferred && !defer) {
                if (load && !read(slots[at])) return -1;
                slots[at].deferred = false;
                ++late_loads;
            }
        } else {
            at = 0;
            for (std::size_t s = 0; s < slots.size(); ++s) {
                if (!slots[s].valid) {
                    at = s;
                    break;
                }
                if (slots[s].used < slots[at].used) at = s;
            }
            if (slots[at].valid) {
                if (slots[at].dirty && !write(slots[at])) return -1;
                ++dropped;
            }
            slots[at] = Slot{};
            slots[at].page = page;
            slots[at].deferred = defer;
            if (load && !defer && !read(slots[at])) return -1;
            slots[at].valid = true;
        }
        slots[at].used = ++uses;
        return static_cast<std::int32_t>(at);
    }
    bool flush() {
        for (Slot& slot : slots)
            if (slot.valid && slot.dirty && !write(slot)) return false;
        return true;
    }
    void forget() {
        for (Slot& slot : slots) slot = Slot{};
    }

    std::vector<Slot> slots;
    std::vector<std::uint64_t> file;
    Calls calls;
    std::uint64_t uses = 0;
    std::uint64_t dropped = 0;
    std::uint64_t late_loads = 0;
};

ScratchStatus no_order(void*, const ScratchByteSource&, const ScratchByteSource&, int&) noexcept {
    return ScratchStatus::programming_error;
}

void the_same_page_leaves(std::size_t slot_count) {
    const std::string label = std::to_string(slot_count) + " slots: ";
    const std::size_t pages = slot_count + slot_count / 2 + 3;
    File file(pages);
    ScratchStoreConfig config;
    config.page_count = slot_count;
    config.page_size = kPage;
    config.journal_slots = 1;
    config.index_slots = 1;
    config.order = ScratchKeyOrder{1, nullptr, &no_order};
    config.mode = ScratchOpenMode::create_empty;
    const std::size_t total = Core::required_bytes(config, &file);
    const auto workspace = std::make_unique<Byte[]>(total);
    Core& core = *new (workspace.get()) Core(config, &file, total);
    require(core.open_status_ == ScratchStatus::ok, label + "open");
    file.extent = pages;
    Model model(slot_count, pages);

    std::uint64_t draws = slot_count;
    const auto below = [&draws](std::uint64_t bound) { return mix(draws++) % bound; };
    std::array<std::uint64_t, 4> recent{};
    for (std::uint64_t step = 1; step <= kSteps; ++step) {
        const std::string where = label + "step " + std::to_string(step) + ": ";
        if (below(16 * slot_count + 1000) == 0) {  // as a rollback does
            core.invalidate_all();
            model.forget();
        } else if (below(250) == 0) {  // as a commit does
            const ScratchStatus status = core.flush();
            require((status == ScratchStatus::ok) == model.flush(), where + "the result of a flush");
        } else {
            enum : std::uint64_t { read, short_read, change, replace };
            const std::uint64_t kind = below(4);
            const std::uint64_t page = below(2) == 0 ? recent[below(4)] : below(pages);
            recent[step % 4] = page;
            const bool load = kind != replace;
            const bool defer = kind == short_read;
            std::int32_t slot = -1;
            const ScratchStatus status = core.fetch(page, load, slot, defer);
            require(slot == model.use(page, load, defer), where + "the slot of the page");
            require(status == (slot >= 0 ? ScratchStatus::ok : ScratchStatus::io_error), where + "the status");
            if (slot >= 0) {
                Model::Slot& held = model.slots[static_cast<std::size_t>(slot)];
                if (kind == read || kind == change)
                    require(ld64(core.page_at(slot)) == held.word, where + "the bytes of the page");
                if (kind == change || kind == replace) {
                    st64(core.page_at(slot), step);
                    core.mark_dirty(slot);
                    held.word = step;
                    held.dirty = true;
                }
            }
        }
        require(file.calls.latest == model.calls.latest, where + "the calls of the backing");
        file.calls.latest.clear();
        model.calls.latest.clear();
    }
    require(model.dropped > 1000 && model.late_loads > 100, label + "pages left the cache and came late");
    require(model.calls.failed_reads > 50 && model.calls.failed_writes > 50, label + "both kinds of calls failed");
    core.~Core();
}
} // namespace

int main() {
    for (const std::size_t slot_count : {std::size_t{2}, std::size_t{3}, std::size_t{64}, std::size_t{1024}})
        the_same_page_leaves(slot_count);
}
