// Expected red on a3e7822e: the empty map declares a 50,000-slot arena,
// exceeding the fixed-step initial geometry bound below. If that assertion
// is bypassed, put 50,001 still refuses and neither root ever resizes.
#include "p2_a5strmap_fixture.hpp"
#include "cr559_map_capacity_fixture.hpp"

#include <pineforge/detail/scratch_store.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <unistd.h>

namespace {
constexpr int kSliceCount = 2;
struct Part {
    int slice;
    cr559::Scalar first;
    cr559::Scalar end;
};
// Stop setup between the last two index rebuilds. Both measured maps still
// end at their original sizes, with one standalone transaction per key.
constexpr cr559::Scalar kPrefix = 524288;
constexpr Part kParts[] = {
    {1, 0, 839680},
    {2, 839680, 1000000},
};

// One parent process, one producer and one consumer per file. Never
// replace an existing fixture or fall back to a local build on a miss.
class Images {
    using Word = std::uint64_t;
    struct Header {
        Word owner, end, pairs, pages, next_id, live, arena, index, step, fixed, heap;
    };
    using Fold = pineforge::detail::scratch_impl::Fold;
    using Page = std::array<std::byte, a5_fixture::page_bytes>;
    const Word owner_ = static_cast<Word>(::getppid());
    const Word end_;
    char path_[96];
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_{nullptr, &std::fclose};

    void write(const void* data, std::size_t bytes) {
        cr559::require(std::fwrite(data, 1, bytes, file_.get()) == bytes,
                       "resident fixture write failed");
    }
    void read(void* data, std::size_t bytes) {
        cr559::require(std::fread(data, 1, bytes, file_.get()) == bytes,
                       "incomplete resident fixture");
    }

public:
    Images(cr559::Scalar end, const char* mode) : end_(end) {
        std::snprintf(path_, sizeof path_, "cr559-resident-%llu-%lld.pages",
                      static_cast<unsigned long long>(owner_), static_cast<long long>(end));
        file_.reset(std::fopen(path_, mode));
        cr559::require(file_ != nullptr, "missing, stale or inaccessible resident fixture");
        std::setbuf(file_.get(), nullptr); // Use only the single page below for transfers.
    }

    void save(const cr559::Session& session, cr559::Scalar pairs, std::size_t heap) {
        const auto& store = session.store;
        const auto& backing = session.disk.backing;
        const Header h{owner_, end_, static_cast<Word>(pairs), backing.page_count(),
                       store.next_id, store.stats().bytes_live, store.arena_growths,
                       store.index_growths, store.arena_step_bytes, store.fixed_arena_steps, heap};
        Fold fold;
        fold.bytes(reinterpret_cast<const unsigned char*>(&h), sizeof h);
        write(&h, sizeof h);
        Page page;
        for (Word id = 0; id < h.pages; ++id) {
            cr559::require(backing.read_page(id, {page.data(), page.size()}) ==
                               pineforge::detail::ScratchStatus::ok,
                           "cannot read committed resident page");
            fold.bytes(reinterpret_cast<const unsigned char*>(page.data()), page.size());
            write(page.data(), page.size());
        }
        write(&fold.value, sizeof fold.value);
    }

    void finish() {
        write(&end_, sizeof end_);
        cr559::require(std::fclose(file_.release()) == 0, "cannot publish resident fixture");
    }

    cr559::Scalar load(cr559::Session& session, std::size_t& carried_heap) {
        Header h;
        read(&h, sizeof h);
        auto& disk = session.disk;
        auto& store = session.store;
        cr559::require(h.owner == owner_ && h.end == end_ && h.pairs > 0 && h.pairs <= end_ &&
                           h.next_id == store.next_id && h.pages >= disk.backing.page_count() &&
                           h.heap <= a5_fixture::operation_ceiling,
                       "wrong resident fixture generation or geometry");
        Fold fold;
        fold.bytes(reinterpret_cast<const unsigned char*>(&h), sizeof h);
        // Replace, never stack, the provider's fixed workspace. No transaction
        // or borrowed cache entry may survive the change of backing contents.
        store.epoch = store.rollback_epoch() + 1;
        disk.store.reset();
        Page page;
        for (Word id = 0; id < h.pages; ++id) {
            read(page.data(), page.size());
            fold.bytes(reinterpret_cast<const unsigned char*>(page.data()), page.size());
            cr559::require(disk.backing.write_page(id, {page.data(), page.size()}) ==
                               pineforge::detail::ScratchStatus::ok,
                           "cannot restore committed resident page");
        }
        Word saved;
        read(&saved, sizeof saved);
        cr559::require(saved == fold.value, "damaged resident fixture");
        if (h.pairs == end_) {
            read(&saved, sizeof saved);
            cr559::require(saved == end_ && std::fgetc(file_.get()) == EOF && std::feof(file_.get()),
                           "unfinished or trailing resident fixture");
            cr559::require(::unlink(path_) == 0, "cannot consume resident fixture");
        }
        disk.store = cr559::o1::Store::reopen(disk.shape, disk.backing, h.next_id);
        cr559::require(store.stats().bytes_live == h.live && store.stats().objects_live == 2,
                       "resident fixture did not recover both roots");
        store.arena_growths = h.arena;
        store.index_growths = h.index;
        store.arena_step_bytes = h.step;
        store.fixed_arena_steps = h.fixed != 0;
        carried_heap = static_cast<std::size_t>(h.heap);
        return static_cast<cr559::Scalar>(h.pairs);
    }
};

int run(const Part& part) {
    try {
        const bool preparing = part.slice < 0;
        const auto prefix = part.slice > 0 ? std::max(kPrefix, part.first) : 0;
        std::optional<Images> input, output;
        if (prefix) input.emplace(prefix, "rb");
        if (part.end < kParts[kSliceCount - 1].end) output.emplace(part.end, "wbx");
        cr559::Session session;
        const auto baseline = session.store.stats();
        const auto resident_ceiling = a5_fixture::store_ceiling(session.disk.shape);
        cr559::require(baseline.bytes_resident <= resident_ceiling,
                       "Store workspace exceeds the neighbouring geometry helper");
        {
            auto map = cr559::Map::new_();
            constexpr std::uint64_t step = 4096;
            constexpr std::uint64_t header = sizeof(pineforge::detail::MapHeader);
            constexpr std::uint64_t slot =
                (sizeof(pineforge::detail::MapLinks) + 2 * sizeof(cr559::Scalar) + 7) / 8 * 8;
            constexpr std::uint64_t bucket = sizeof(pineforge::detail::MapLinks{}.chain);
            // Up to one arena step at open; a power-of-two bucket table with
            // <= 3/4 load needs fewer than four buckets per reserved slot.
            cr559::require(session.store.stats().bytes_live - baseline.bytes_live <=
                               header + step * (slot + 4 * bucket),
                           "empty map still declares the whole historical capped arena");

            // The Store stats prove its fixed resident window. The adjacent
            // A5 heap census also catches a map-sized C++ rehash directory or
            // retained node table hidden outside that window.
            const auto heap_before = a5_heap::live.load();
            a5_heap::reset_peak();
            std::optional<a5_heap::Window> measured{std::in_place};
            // Charge retained bytes from the producer against the same
            // operation budget, even though its process has exited.
            std::size_t carried_heap = 0;
            const auto heap_growth = [&](std::size_t now) {
                return carried_heap + a5_heap::growth(now, heap_before);
            };
            cr559::Scalar inserted = 0, loaded = 0;
            std::unique_ptr<cr559::o1::Tx> reading;
            const auto next_image = [&] {
                if (!input) return;
                // Provider construction is outside the operation census, as
                // at open. Keep the same live baseline and peak throughout.
                measured.reset();
                loaded = input->load(session, carried_heap);
                measured.emplace();
                cr559::require(loaded > inserted, "out-of-order resident fixture");
                // The joined prefix batch now verifies the committed map.
                // End its read-only outer transaction without publishing an
                // extra superblock before the next standalone put.
                if (part.first) reading = session.store.begin();
            };
            next_image();
            const auto fill_to = [&](cr559::Scalar end) {
                if (inserted < loaded) {
                    cr559::require(loaded == std::min(end, prefix) && map.size() == loaded,
                                   "resident fixture has the wrong population");
                    inserted = loaded;
                } else if (reading) {
                    reading->rollback();
                    reading.reset();
                }
                while (inserted < end) {
                    (void)map.put(cr559::key_for(inserted), cr559::value_for(inserted));
                    ++inserted;
                }
            };
            const cr559::Scalar checkpoints[] = {1, 4096, 4097, 50000, 50001, 120000, part.end};
            for (const auto wanted : checkpoints) {
                if (inserted < part.first) {
                    auto batch = session.store.scope();
                    fill_to(std::min(wanted, part.first));
                    batch.commit();
                }
                fill_to(wanted);
                const auto stats = session.store.stats();
                const auto capacity =
                    (static_cast<std::uint64_t>(wanted) + step - 1) / step * step;
                cr559::require(stats.bytes_resident == baseline.bytes_resident &&
                                   stats.bytes_resident <= resident_ceiling,
                               "map population grew the Store resident workspace");
                cr559::require(stats.bytes_live - baseline.bytes_live <=
                                   header + capacity * (slot + 4 * bucket),
                               "map logical footprint grew faster than pairs plus one step");
                cr559::require(heap_growth(a5_heap::live.load()) <= a5_fixture::operation_ceiling &&
                                   heap_growth(a5_heap::peak.load()) <= a5_fixture::operation_ceiling,
                               "map growth retained or materialized population-sized C++ heap");
                cr559::require(3 * session.store.bucket_count() >=
                                   4 * static_cast<std::uint64_t>(wanted),
                               "bucket population no longer bounds average hash-chain load");
                cr559::require(map.get(cr559::key_for(wanted - 1)) ==
                                   cr559::value_for(wanted - 1),
                               "resident sample lost its last written value");
                if (output) {
                    cr559::require(heap_growth(a5_heap::peak.load()) <= a5_fixture::operation_ceiling,
                                   "resident fixture exceeded the heap budget before handoff");
                    output->save(session, wanted, heap_growth(a5_heap::live.load()));
                }
                if (!preparing)
                    std::printf("CR559 resident pairs=%lld resident=%llu live=%llu buckets=%llu\n",
                                static_cast<long long>(wanted),
                                static_cast<unsigned long long>(stats.bytes_resident),
                                static_cast<unsigned long long>(stats.bytes_live),
                                static_cast<unsigned long long>(session.store.bucket_count()));
                if (wanted != part.end) next_image();
            }
            cr559::require(session.store.arena_growths > 1 && session.store.index_growths > 1,
                           "map arena/index did not grow through Store::resize");
            cr559::require(session.store.fixed_arena_steps &&
                               session.store.arena_step_bytes == step * slot,
                           "unlimited arena growth did not use the documented fixed step");
            const auto stats = session.store.stats();
            cr559::require(stats.bytes_backing > stats.bytes_resident,
                           "resident row did not spill beyond its fixed working set");
            // Setup only supplies pages. Both consumers check their entire
            // map, including every key that came from a predecessor.
            if (!preparing) {
                const auto reads_before = session.store.read_calls;
                for (cr559::Scalar index = 0; index < inserted; ++index)
                    cr559::require(map.get(cr559::key_for(index)) == cr559::value_for(index),
                                   "resident map rehash changed a stored value");
                // For this distributed integer population, uncached get reads a
                // header, a bucket, a short chain, a key and a value. Count Store
                // reads instead of timing: allocating unused extra buckets while
                // still hashing into the old 16-bit domain must fail too.
                cr559::require(session.store.read_calls - reads_before <=
                                   8 * static_cast<std::uint64_t>(inserted),
                               "resident map lookup chains still grow with population");
                cr559::require(heap_growth(a5_heap::live.load()) <= a5_fixture::operation_ceiling &&
                                   heap_growth(a5_heap::peak.load()) <= a5_fixture::operation_ceiling,
                               "map lookups retained or materialized population-sized C++ heap");
            }
        }
        cr559::require(session.store.stats().bytes_live == baseline.bytes_live,
                       "resident row retained dead map roots");
        if (output) output->finish();
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "CR559 resident FAIL: %s\n", error.what());
        return 1;
    }
}
} // namespace

#ifdef CR559_MAP_CAPACITY_PREFIX
// test_cr559_map_capacity_prefix.cpp prepares the pairs both parts start from.
int main() { return run({-1, 0, kPrefix}); }
#else
int main(int argc, char** argv) {
    // No argument means the original uninterrupted million-pair run.
    int slice = 0;
    if (argc != 1) {
        if (argc != 3 || std::strcmp(argv[1], "--slice") != 0
                || std::strlen(argv[2]) != 3
                || argv[2][0] < '1' || argv[2][0] > '0' + kSliceCount
                || argv[2][1] != '/' || argv[2][2] != '0' + kSliceCount) {
            std::fprintf(stderr, "usage: %s [--slice I/%d], 1 <= I <= %d\n",
                         argv[0], kSliceCount, kSliceCount);
            return 2;
        }
        slice = argv[2][0] - '0';
    }

    // Without a slice, put every pair individually on one map.
    if (slice == 0) return run({0, 0, kParts[kSliceCount - 1].end});
    for (const auto& part : kParts) {
        if (slice != 0 && part.slice != slice) continue;
        return run(part);
    }
    return 2;
}
#endif
