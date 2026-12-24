#include <cstddef>

// Observe frame visits in this executable only, including collision probes
// and index maintenance. Count work, not elapsed time or logical I/O.
namespace line_work {
thread_local std::size_t* active = nullptr;
struct Scope {
    std::size_t* previous = active;
    explicit Scope(std::size_t& visits) { active = &visits; }
    ~Scope() { active = previous; }
};
}
#define PF_SCRATCH_LINE_WORK() do { if (line_work::active) ++*line_work::active; } while (false)
#include <pineforge/detail/scratch_file.hpp>
#undef PF_SCRATCH_LINE_WORK

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/disk_id_table.hpp>
#include <pineforge/detail/id_table_read_cache.hpp>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>
#include "order_link_replay.hpp"
#include "read_through_cache_test_support.hpp"
#include "../src/command_scratch_cache.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

// Measure the request itself, independently of the owner's accounting.
namespace requests {
thread_local std::size_t largest = 0;
thread_local bool measuring = false, refuse_next = false;
}
void* operator new[](std::size_t bytes, const std::nothrow_t&) noexcept {
    if (requests::measuring) requests::largest = std::max(requests::largest, bytes);
    if (requests::refuse_next) {
        requests::refuse_next = false;
        return nullptr;
    }
    try { return ::operator new[](bytes); }
    catch (...) { return nullptr; }
}

#if defined(__linux__) && defined(__LP64__)
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

// Count the physical calls below ScratchFile, not logical cache requests.
namespace spill_io {
thread_local bool active = false;
thread_local unsigned reads = 0, syncs = 0, creations = 0;
thread_local long read_bytes = 0, written_bytes = 0;
}
extern "C" int mkstemp(char* path) {
    const int fd = ::mkostemp(path, 0);
    if (spill_io::active && fd >= 0) ++spill_io::creations;
    return fd;
}
extern "C" ssize_t pread(int fd, void* data, std::size_t bytes, off_t offset) {
    if (spill_io::active) ++spill_io::reads;
    const long done = ::syscall(SYS_pread64, fd, data, bytes, offset);
    if (spill_io::active && done > 0) spill_io::read_bytes += done;
    return static_cast<ssize_t>(done);
}
extern "C" ssize_t pwrite(int fd, const void* data, std::size_t bytes, off_t offset) {
    const long done = ::syscall(SYS_pwrite64, fd, data, bytes, offset);
    if (spill_io::active && done > 0) spill_io::written_bytes += done;
    return static_cast<ssize_t>(done);
}
extern "C" ssize_t pwritev(int fd, const iovec* spans, int count, off_t offset) {
    const long done = ::syscall(SYS_pwritev, fd, spans, count, offset, 0L);
    if (spill_io::active && done > 0) spill_io::written_bytes += done;
    return static_cast<ssize_t>(done);
}
extern "C" int fdatasync(int fd) {
    if (spill_io::active) ++spill_io::syncs;
    return static_cast<int>(::syscall(SYS_fdatasync, fd));
}
extern "C" int fsync(int fd) {
    if (spill_io::active) ++spill_io::syncs;
    return static_cast<int>(::syscall(SYS_fsync, fd));
}
#endif

namespace {
using namespace pineforge;

// For 131072 bars: 128 double pages, 64 packed index pages,
// 128 rank pages. Allow 25% above the working set, in complete frames.
constexpr std::size_t width = 1024;
constexpr std::size_t page_bytes = width * sizeof(double);
constexpr std::size_t frame = page_bytes + 32;
constexpr std::size_t samples = 131072 - 1;
constexpr std::size_t column = (samples + width - 1) / width;
constexpr std::size_t frames(std::size_t bytes) {
    const auto pages = (bytes + page_bytes - 1) / page_bytes;
    return pages + (pages + 3) / 4;
}
// The input doubles on growth, with the previous half still live.
// Each of three equal private shares must fit this largest column.
constexpr std::size_t owner_budget = frames(3 * (column + column / 2) * page_bytes) * frame;
constexpr std::size_t rank_frames = frames((2 * column + column / 2) * page_bytes);
// Two possible entries per bar, with 1 KiB per event
// including its directory, and room for descriptors, text and fill indexes.
constexpr std::size_t short_bars = 13892;
constexpr std::size_t spill_frames = frames(short_bars * 2 * 2048);
constexpr std::size_t spill_budget = spill_frames * frame;
constexpr std::size_t budget = owner_budget + spill_budget;
// Four two-leg brackets (2 + 1 + 2 leg slots), five double working
// rows on amendment and rest (2 + 3), and ticket/index space.
constexpr std::size_t order_rows = 4 * 5 * 40 + 5 * 5 * 160 + 1344;
// Two ranks (1+2+4+8 slots plus five merge rows), four target
// indexes, two cancellations, retirement tables and settlement turns.
constexpr std::size_t match_rows = 2 * 20 * 24 + 4 * 8 * 56 + 2 * 8 * 48
                                 + 2 * (8 + 16 + 32) * 48 + 3392;
constexpr std::size_t orders = frames(short_bars * order_rows) * frame;
constexpr std::size_t matches = frames(short_bars * match_rows) * frame;
constexpr std::size_t accepted = frames(short_bars * (8 * (72 + 56) + 2 * 512)) * frame;
// expectation corrected: 129 pages -> one beyond the charged history
// allowance, because the former spill fixture now fits in memory.
constexpr int count = static_cast<int>((owner_budget / frame + 1) * width);

bool check_private_window() {
    constexpr std::size_t slots = 1024;
    constexpr auto pages = slots + 1;
    detail::WindowValues<double> window(pages * width, 0.0, {slots});
    for (std::size_t i = 0; i < pages; ++i) window.write(i * width, i + 0.5);
    const auto line = detail::ReadThroughCache::line_bytes(page_bytes);
    if (!window.cache_stats().scratch_backed || window.read_cache_policy().capacity_bytes != slots * line) {
        std::fprintf(stderr, "NOT COMPARED private window: scratch %d/1, cache %zu/%zu\n",
                     window.cache_stats().scratch_backed, window.read_cache_policy().capacity_bytes, slots * line);
        return false;
    }
    if (window.read(0) != 0.5 || window.read_cache_stats().current_bytes != 16 * line) {
        std::fprintf(stderr, "FAIL first private read: held %llu/%zu\n",
                     static_cast<unsigned long long>(window.read_cache_stats().current_bytes), 16 * line);
        return false;
    }
    for (std::size_t i = 0; i < pages * width; ++i) {
        if (window.read(i) != (i % width ? 0.0 : i / width + 0.5)) {
            std::fprintf(stderr, "FAIL private window at %zu\n", i);
            return false;
        }
    }
    const auto stats = window.read_cache_stats();
    if (stats.current_bytes != slots * line || stats.peak_bytes != slots * line ||
        stats.current_metadata_bytes + stats.current_payload_bytes != stats.current_bytes ||
        stats.misses != pages || stats.evictions != 1 || stats.hits != pages * (width - 1) + 1 ||
        stats.backing_read_bytes != pages * page_bytes) {
        std::fprintf(stderr, "FAIL private sweep: held %llu/%zu, misses %llu/%zu, evictions %llu/1\n",
                     static_cast<unsigned long long>(stats.current_bytes), slots * line,
                     static_cast<unsigned long long>(stats.misses), pages,
                     static_cast<unsigned long long>(stats.evictions));
        return false;
    }
    return true;
}

bool check_history_shares() {
    const detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(budget));
    // A single column and a replacement ring must not reclaim the run's
    // shared frames as private storage when they outgrow their own share.
    detail::TaSlots<double> column_values(count);
    column_values.write(count - 1, 7.5);
    OwnedStorage storage;
    column_values.observe_owned_storage(storage);
    const auto usage = storage.usage();
    detail::WindowValues<double> ring(width, 0.0);
    ring.write(0, 9.5);
    std::size_t head = 0;
    ring.resize_ring(count, 1, head);
    const auto resized = ring.cache_stats();
    if (!usage.complete() || !resized.storage_complete) {
        std::fprintf(stderr, "NOT COMPARED history storage: column %d/1, ring %d/1\n",
                     usage.complete(), resized.storage_complete);
        return false;
    }
    if (!usage.backing_bytes || !resized.scratch_backed || column_values[count - 1] != 7.5 ||
        ring.read(head) != 9.5 || ring.read(count - 1) != 0.0) {
        std::fprintf(stderr, "FAIL history shares: column bytes %llu/>0, ring backed %d/1\n",
                     static_cast<unsigned long long>(usage.backing_bytes), resized.scratch_backed);
        return false;
    }
    return true;
}

bool check_piece_refusal() {
    namespace rt = read_through_cache_test;
    rt::Backing backing;
    rt::Allocator allocator;
    for (unsigned i : {0u, 16u, 32u, 48u}) backing.seed(rt::key(i), rt::pattern(i));
    backing.reset_io();
    rt::ReadThroughCache cache(rt::policy(64), backing.callbacks(), allocator.callbacks());
    rt::Page page{};
    auto lease = cache.pin(rt::key(0), rt::buffer(page));
    const auto* first = lease.value().data;
    const auto get = [&](unsigned i) {
        return cache.get(rt::key(i), rt::buffer(page)) == rt::ScratchStatus::ok && page == rt::pattern(i);
    };
    if (!lease || lease.detached() || !get(16)) return false;
    allocator.fail = true;
    if (!get(32)) return false;
    allocator.fail = false;
    if (!get(48) || !get(32) || !get(16) || !get(0) || lease.value().data != first ||
        !rt::equal(lease.value(), rt::pattern(0)) || cache.slot_count() != 64 ||
        allocator.attempts != 3 || cache.stats().allocation_bypass_count != 1 ||
        cache.stats().bypass_reads != 3 || backing.reads != 5 || cache.stats().hits != 2 ||
        cache.stats().current_bytes != allocator.allocated_bytes) {
        std::fprintf(stderr, "FAIL piece refusal: attempts %zu/3, reads %llu/5, hits %llu/2\n",
                     allocator.attempts, static_cast<unsigned long long>(backing.reads),
                     static_cast<unsigned long long>(cache.stats().hits));
        return false;
    }
    return true;
}

bool check_cache_owners() {
    constexpr std::size_t bytes = 512, slots = 33;
    struct Source {
        mutable unsigned reads = 0;
        void read(std::uint64_t offset, void* out, std::size_t size) const {
            ++reads;
            std::memset(out, static_cast<int>(offset / bytes + 1), size);
        }
    } source;
    detail::IdTableReadCache ids(detail::IdTableReadCache::Policy{bytes, slots});
    std::array<std::byte, bytes * slots> data{};
    auto inner = std::make_unique<detail::FixedMemoryScratchBacking>(
        detail::ScratchBuffer{data.data(), data.size()}, bytes);
    detail::CachedScratchBacking command(std::move(inner), {}, 0, {}, data.size());
    std::array<std::byte, bytes> page{};
    for (unsigned i : {32u, 16u, 0u}) {
        page.fill(std::byte(i + 1));
        if (command.write_page(i, {page.data(), bytes}) != detail::ScratchStatus::ok) return false;
    }
    for (unsigned i : {32u, 16u, 0u, 32u, 16u, 0u}) {
        std::array<std::byte, bytes> expected{};
        expected.fill(std::byte(i + 1));
        ids.read(source, true, data.size(), 0, i * bytes, page.data(), bytes);
        if (page != expected) return false;
        page.fill(std::byte{});
        if (command.read_page(i, {page.data(), bytes}) != detail::ScratchStatus::ok || page != expected)
            return false;
    }
    if (source.reads != 3 || command.read_cache_stats().hits != 6 ||
        ids.resident_bytes() != slots * detail::ReadThroughCache::line_bytes(bytes)) {
        std::fprintf(stderr, "FAIL piece owners: ID reads %u/3, command hits %llu/6\n",
                     source.reads, static_cast<unsigned long long>(command.read_cache_stats().hits));
        return false;
    }
    return true;
}

bool check_spill() {
    // Keep this overflow independent of the other parts in the host run.
    const detail::ScratchRun::Scope scope(
        std::make_shared<detail::ScratchRun>(owner_budget + rank_frames * frame));
    detail::ScratchFile first, second;
    first.bound_cache();
    second.bound_cache();
    first.open("history-first");
    second.open("history-second");
    OwnedStorage initial;
    first.observe_owned_storage(initial);
    second.observe_owned_storage(initial);
    const auto controls = initial.usage();
    // expectation corrected: 24 -> one beyond the enlarged rank working set.
    constexpr std::size_t pages = rank_frames + 1;
    std::array<std::uint64_t, width> page{};
#if defined(__linux__) && defined(__LP64__)
    spill_io::reads = spill_io::syncs = spill_io::creations = 0;
    spill_io::active = true;
#endif
    for (std::size_t i = 0; i < pages; ++i) {
        if (i == rank_frames && first.descriptor() >= 0) {
            std::fprintf(stderr, "FAIL scratch created at or below %zu frames\n", rank_frames);
            return false;
        }
        for (std::size_t j = 0; j < width; ++j) page[j] = i * width + j;
        first.write(i * sizeof(page), page.data(), sizeof(page));
    }
    page.fill(42);
    second.write(0, page.data(), sizeof(page));
    bool equal = true;
#if defined(__linux__) && defined(__LP64__)
    spill_io::reads = 0;
#endif
    for (std::size_t i = 0; i < pages * width; ++i) {
        std::uint64_t value;
        first.read(i * sizeof(value), &value, sizeof(value));
        // logical offsets in different stores must not alias.
        equal &= value == i;
    }
    std::uint64_t other;
    second.read(0, &other, sizeof(other));
#if defined(__linux__) && defined(__LP64__)
    spill_io::active = false;
    // one physical read per page plus the other store's page.
    if (spill_io::creations != 1) {
        std::fprintf(stderr, "FAIL spill creations %u, expected 1\n", spill_io::creations);
        equal = false;
    }
    if (!spill_io::reads || spill_io::reads > pages + 1) {
        std::fprintf(stderr, "FAIL spill reads %u, allowed %zu\n", spill_io::reads, pages + 1);
        equal = false;
    }
    // temporary spill has no durability barrier.
    if (spill_io::syncs != 0) {
        std::fprintf(stderr, "FAIL spill syncs %u, expected 0\n", spill_io::syncs);
        equal = false;
    }
#endif
    // one file per run, with independent contents at offset zero.
    if (first.descriptor() < 0 || first.descriptor() != second.descriptor() || other != 42) {
        std::fprintf(stderr, "FAIL scratch descriptors %d/%d or second value %llu\n",
                     first.descriptor(), second.descriptor(), static_cast<unsigned long long>(other));
        equal = false;
    }
    OwnedStorage ownership;
    first.observe_owned_storage(ownership);
    second.observe_owned_storage(ownership);
    const auto charged = ownership.usage();
    // Include frame tags but exclude the already observed controls and
    // the one physical file allocated by the overflow.
    if (!controls.complete() || !charged.complete() ||
        charged.resident_payload_bytes != controls.resident_payload_bytes + rank_frames * page_bytes ||
        charged.resident_bytes() != controls.resident_bytes() + sizeof(detail::ScratchFile) + rank_frames * frame) {
        std::fprintf(stderr, "FAIL scratch resident %llu, allowance %zu\n",
                     static_cast<unsigned long long>(charged.resident_bytes()), rank_frames * frame);
        equal = false;
    }
    // a hot page must reflect replacement, including across
    // a page boundary. Shrink/growth cannot expose another store's bytes.
    const std::array<std::uint64_t, 2> replacement{88, 99};
    const auto edge = sizeof(page) - sizeof(other);
    first.read(edge, &other, sizeof(other));
    first.write(edge, replacement.data(), sizeof(replacement));
    std::array<std::uint64_t, 2> copy{};
    first.read(edge, copy.data(), sizeof(copy));
    second.truncate(0);
    second.ensure_size(sizeof(page));
    second.read(0, &other, sizeof(other));
    // exact written bytes and a fresh, zero-filled logical extent.
    if (copy != replacement || other != 0) {
        std::fprintf(stderr, "FAIL scratch rewrite or extent reuse\n");
        equal = false;
    }
    return equal;
}

// Exercise allocation, cancellation and publication through the host. A
// moving limit and repeated two-leg brackets reuse names but not offsets.
class Brackets final : public source::PineStrategyHost {
public:
    int seen = 0;
    order_machine::Machine::CacheUsage held{};
    OwnedStorageUsage scratch{};
    Brackets() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        config.pyramiding = 5;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.125);
    }
    void on_source_bar(const Bar& bar) override {
        ++seen;
        const bool up = (bar_index_ / 32) % 2 == 0;
        if (bar_index_ % 32 == 0) strategy_entry(up ? "Long" : "Short", up);
        strategy_cancel("AddLong");
        strategy_cancel("AddShort");
        strategy_entry(up ? "AddLong" : "AddShort", up, bar.close + (up ? -0.5 : 0.5));
        strategy_exit("LongBracket", "Long", bar.close + 3, bar.close - 2);
        strategy_exit("ShortBracket", "Short", bar.close - 3, bar.close + 2);
        strategy_exit("AddLongBracket", "AddLong", bar.close + 2, bar.close - 1.5);
        strategy_exit("AddShortBracket", "AddShort", bar.close - 2, bar.close + 1.5);
        if (requests::measuring && seen == 8) {
            held = source::OrderLinkTest::active(link_).machine.order_cache_usage();
            // Ensure that even a completely resident desk has staged a byte.
            detail::ScratchFile sample;
            sample.open("short-run");
            sample.write(0, &seen, sizeof(seen));
            OwnedStorage storage;
            sample.observe_owned_storage(storage);
            scratch = storage.usage();
        }
    }
};

bool check_small_run(const Bar* bars) {
    Brackets host;
    requests::largest = 0;
    requests::measuring = true;
    host.run(bars, 8);
    requests::measuring = false;
    const auto book = host.held.orders.resident_bytes, match = host.held.match.resident_bytes;
    if (host.last_run_status() || host.seen != 8 || !book || !match || !requests::largest) {
        std::fprintf(stderr, "NOT COMPARED short run: bars %d/8, book %zu/>0, match %zu/>0, request %zu/>0, error %s\n",
                     host.seen, book, match, requests::largest, host.last_error().c_str());
        return false;
    }
    if (requests::largest >= std::min(orders, matches) || book >= orders || match >= matches ||
        host.held.orders.spilled || host.held.match.spilled) {
        std::fprintf(stderr, "FAIL short run: largest %zu, book %zu/<%zu, match %zu/<%zu, spill %d/%d\n",
                     requests::largest, book, orders, match, matches,
                     host.held.orders.spilled, host.held.match.spilled);
        return false;
    }
    const auto lines = host.scratch.resident_payload_bytes / page_bytes;
    if (!host.scratch.complete() || !lines) {
        std::fprintf(stderr, "NOT COMPARED short scratch: complete %d/1, lines %zu/>0\n",
                     host.scratch.complete(), static_cast<std::size_t>(lines));
        return false;
    }
    if (lines >= spill_frames || requests::largest >= spill_budget) {
        std::fprintf(stderr, "FAIL short scratch: lines %zu/<%zu, request %zu/<%zu\n",
                     static_cast<std::size_t>(lines), spill_frames, requests::largest, spill_budget);
        return false;
    }
    return true;
}

// Standalone storage dedicates the last 4 KiB to reads. Keep every
// earlier row live through multiple growth steps and the first disk byte.
bool check_pool_growth(bool refuse) {
    constexpr std::size_t row_bytes = 4096;
    constexpr std::size_t cap = 5 * 1024 * 1024 + row_bytes;
    order_machine::storage::Pool pool(cap);
    std::array<std::uint64_t, row_bytes / sizeof(std::uint64_t)> row{};
    std::size_t increases = 0, held = 0;
    for (std::size_t at = 0; at < cap - row_bytes; at += row_bytes) {
        if (refuse && at == row_bytes) requests::refuse_next = true;
        const auto offset = pool.allocate(row_bytes);
        row.fill(at);
        pool.write(offset, row.data(), row_bytes);
        const auto now = pool.usage();
        increases += now.resident_bytes > held;
        held = now.resident_bytes;
        if (offset != at || held < row_bytes || now.spilled != (refuse && at + row_bytes > held - row_bytes)) {
            std::fprintf(stderr, "FAIL pool offset %llu/%zu, held %zu, spill %d, refusal %d\n",
                         static_cast<unsigned long long>(offset), at, held, now.spilled, refuse);
            return false;
        }
    }
    const unsigned char last = 91;
    const auto edge = pool.allocate(1);
    pool.write(edge, &last, 1);
    unsigned char copy = 0;
    pool.read(edge, &copy, 1);
    if (edge != cap - row_bytes || !pool.usage().spilled || copy != last || requests::refuse_next ||
        (refuse ? increases != 1 : increases < 3 || held != cap)) {
        std::fprintf(stderr, "FAIL pool steps %zu, held %zu/%zu, spill %d/1, byte %u/91, refusal %d\n",
                     increases, held, cap, pool.usage().spilled, unsigned(copy), refuse);
        return false;
    }
    for (std::size_t at = 0; at < edge; at += row_bytes) {
        pool.read(at, row.data(), row_bytes);
        if (!std::all_of(row.begin(), row.end(), [at](auto value) { return value == at; })) {
            std::fprintf(stderr, "FAIL pool row at %zu, refusal %d\n", at, refuse);
            return false;
        }
    }
    // Starting another calculation reuses the high-water allocation.
    pool.rewind();
    const auto retained = pool.usage().resident_bytes;
    requests::largest = 0;
    requests::measuring = true;
    const auto reused = pool.allocate(row_bytes);
    requests::measuring = false;
    if (reused || retained != held || pool.usage().resident_bytes != held || requests::largest) {
        std::fprintf(stderr, "FAIL rewind: held %zu/%zu, request %zu/0\n",
                     retained, held, requests::largest);
        return false;
    }
    return true;
}

bool check_shared_pool() {
    constexpr std::size_t cap = 5 * 1024 * 1024 + 3;
    detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(budget));
    order_machine::storage::Pool pool(cap);
    const auto first = pool.save("first");
    const auto jump = pool.allocate(cap - first.size);
    const auto before = pool.usage();
    const std::array<char, 2> pair{'a', 'b'};
    // One row can straddle two resident pieces as well as the spill edge.
    constexpr std::size_t seam = 1024 * 1024 - 1;
    pool.write(seam, pair.data(), pair.size());
    const auto edge = pool.allocate(1);
    pool.write(edge - 1, pair.data(), pair.size());
    std::array<char, 2> copy{}, inside{};
    pool.read(seam, inside.data(), inside.size());
    pool.read(edge - 1, copy.data(), copy.size());
    if (jump != first.size || edge != cap || before.spilled || before.resident_bytes != cap ||
        !pool.usage().spilled || inside != pair || copy != pair || pool.load(first) != "first") {
        std::fprintf(stderr, "FAIL shared pool: held %zu/%zu, spill before %d/0 and after %d/1\n",
                     before.resident_bytes, cap, before.spilled, pool.usage().spilled);
        return false;
    }
    return true;
}

bool check_line_work() {
    constexpr std::size_t n = 2048;
    detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(budget));
    detail::ScratchFile file;
    file.open("line-work");
    std::array<unsigned char, page_bytes> page{};
    std::size_t visits = 0, half = 0;
    {
        line_work::Scope count_visits(visits);
        for (std::size_t i = 0; i < 2 * n; ++i) {
            file.write(i * page_bytes, page.data(), page.size());
            if (i + 1 == n) half = visits;
        }
    }
    if (!half || file.descriptor() >= 0 || file.storage_bytes() != 2 * n * page_bytes) {
        std::fprintf(stderr, "NOT COMPARED line work: visits %zu/>0, fd %d/-1, bytes %llu/%zu\n",
                     half, file.descriptor(), static_cast<unsigned long long>(file.storage_bytes()),
                     2 * n * page_bytes);
        return false;
    }
    if (visits * 4 < half * 7 || visits * 4 > half * 9) {
        std::fprintf(stderr, "FAIL scratch visits: %zu at %zu, %zu at %zu, expected 1.75..2.25x\n",
                     half, n, visits, 2 * n);
        return false;
    }
    return true;
}

bool check_line_refusal() {
    detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(budget));
    detail::ScratchFile file;
    file.open("line-refusal");
    std::array<std::size_t, page_bytes / sizeof(std::size_t)> page{};
    page.fill(17);
    file.write(0, page.data(), page_bytes);
    OwnedStorage initial;
    file.observe_owned_storage(initial);
    const auto held = initial.usage().resident_payload_bytes / page_bytes;
    if (!initial.usage().complete() || !held) {
        std::fprintf(stderr, "NOT COMPARED first scratch allocation: complete %d/1, lines %zu/>0\n",
                     initial.usage().complete(), std::size_t(held));
        return false;
    }
    if (held > 15) {
        std::fprintf(stderr, "FAIL first scratch allocation: %zu lines/1..15\n", std::size_t(held));
        return false;
    }
    for (std::size_t i = 1; i <= held; ++i) {
        page.fill(17 + i);
        if (i == held) requests::refuse_next = true;
        file.write(i * page_bytes, page.data(), page_bytes);
    }
    if (requests::refuse_next || file.descriptor() < 0) {
        std::fprintf(stderr, "FAIL later scratch refusal: pending %d/0, fd %d/>=0\n",
                     requests::refuse_next, file.descriptor());
        return false;
    }
    for (std::size_t i = 0; i <= held; ++i) {
        file.read(i * page_bytes, page.data(), page_bytes);
        if (!std::all_of(page.begin(), page.end(), [i](auto value) { return value == 17 + i; }) ||
            (i < held && file.backing_reads())) {
            std::fprintf(stderr, "FAIL scratch refusal: page %zu, reads %llu\n",
                         i, static_cast<unsigned long long>(file.backing_reads()));
            return false;
        }
    }
    return true;
}

#if defined(__linux__) && defined(__LP64__)
bool check_ordered_insert() {
    for (const unsigned n : {384u, 768u}) {
        detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(3 * frame * 8));
        detail::DiskIdTable<std::array<std::uint64_t, 6>> table;
        const auto key = [](unsigned i) { return std::to_string(10000000u + i); };
        for (unsigned i = 1; i < n; ++i)
            if (!table.insert(key(i), {i}).second) {
                std::fprintf(stderr, "NOT COMPARED ordered prefix: rows %llu/%u\n",
                             static_cast<unsigned long long>(table.size()), n - 1);
                return false;
            }
        // Evict the prefix with three other pages. At 3*128 and 3*256
        // rows the root turns. Each row is 56 + 48 + 8 = 112 bytes;
        // the preceding row starts at 1 + (n-2)*112, within page 5 or
        // 10 at byte 1825 or 3873. One reload proves the complete last
        // key. The rotation needs only writes at known record offsets.
        detail::ScratchFile other;
        other.open("ordered-neighbor");
        for (unsigned i = 0; i < 3; ++i) other.write(i * page_bytes, &i, sizeof i);
        spill_io::reads = 0;
        spill_io::active = true;
        const auto inserted = table.insert(key(n), {n});
        spill_io::active = false;
        if (!inserted.second || table.size() != n || spill_io::reads != 1) {
            std::fprintf(stderr, "FAIL ordered insert: rows %llu/%u, reads %u/1\n",
                         static_cast<unsigned long long>(table.size()), n, spill_io::reads);
            return false;
        }
        // Leave the ordered run and follow the resulting parent links.
        if (!table.insert(key(0), {0}).second) return false;
        unsigned next = 0;
        bool sorted = true;
        table.for_each_sorted([&](const auto& id, const auto& value) {
            sorted &= id == key(next) && value[0] == next;
            ++next;
        });
        if (!sorted || next != n + 1) return false;
    }
    return true;
}
#endif

bool check_positional_window() {
    const detail::ScratchRun::Scope scope(std::make_shared<detail::ScratchRun>(2 * frame * 8));
    detail::ScratchFile file;
    file.open("positional");
    // The name of the folder for scratch files counts as well, where it is too long for the string itself.
    OwnedStorage initial;
    file.observe_owned_storage(initial);
    const auto controls = initial.usage();
    file.ensure_size(3 * page_bytes);
    if (file.descriptor() < 0) {
        std::fprintf(stderr, "NOT COMPARED positional: fd %d/>=0\n", file.descriptor());
        return false;
    }
    // Growing past the first extent takes one of two frames for the directory.
    // A cold suffix is readable without fetching its unwritten prefix.
    constexpr auto edge = 64 * 1024;
    const unsigned char value = 73;
    file.write_positional(edge + 5, &value, 1);
    unsigned char copy = 0;
    file.read(edge + 5, &copy, 1);
    if (copy != value || file.backing_reads()) return false;
    file.truncate(edge + 3);
    file.ensure_size(edge + 6);
    file.read(edge + 5, &copy, 1);
    OwnedStorage storage;
    file.observe_owned_storage(storage);
    const auto usage = storage.usage();
    const auto pages = usage.resident_payload_bytes - controls.resident_payload_bytes;
    if (!controls.complete() || !usage.complete() || pages != 2 * page_bytes || copy ||
        file.backing_reads() != 1) {
        std::fprintf(stderr, "FAIL positional: bytes %llu/%zu, regrown %u/0, reads %llu/1\n",
                     static_cast<unsigned long long>(pages), 2 * page_bytes,
                     unsigned(copy), static_cast<unsigned long long>(file.backing_reads()));
        return false;
    }
    return true;
}

bool check_external_pages() {
    auto run = std::make_shared<detail::ScratchRun>(3 * frame * 8);
    detail::ScratchRun::Scope scope(run);
    detail::ScratchRun::Part source;
    source.external = true;
    source.run = run;
    std::size_t reads = 0;
    const auto fetch = [&](std::size_t i) {
        unsigned char byte = 0;
        run->read_source(source, 4 * page_bytes, i * page_bytes, &byte, 1,
            [&](std::uint64_t start, void* out, std::size_t n) {
                ++reads;
                std::memset(out, 1 + start / page_bytes, n);
            });
        return byte == i + 1;
    };
    detail::ScratchFile file;
    file.open("mixed-pages");
    // A retired local page retains its old position behind external
    // entries. Using the hole first here would evict page zero on fetch(2).
    file.ensure_size(page_bytes);
    if (!fetch(0) || !fetch(1)) return false;
    file.truncate(0);
    file.ensure_size(page_bytes);
    if (!fetch(2) || !fetch(0) || reads != 3) {
        std::fprintf(stderr, "FAIL mixed retirement: reads %zu/3\n", reads);
        return false;
    }
    run->invalidate(source);
    file.truncate(0);
    reads = 0;
    // Read misses keep the recently revisited page. Staging reclaims the
    // first external entry in recency order, without spilling local data.
    if (!fetch(0) || !fetch(1) || !fetch(2) || !fetch(0) || !fetch(3) || !fetch(0) || reads != 4) {
        std::fprintf(stderr, "FAIL external LRU: reads %zu/4\n", reads);
        return false;
    }
    // Roll the recency clock in both directions. Page zero remains newest
    // and the next local write must still leave both older pages readable.
    for (std::size_t i = 0; i < 32768; ++i)
        if (!fetch(3) || !fetch(0)) return false;
    file.ensure_size(page_bytes);
    if (!fetch(2) || !fetch(3) || reads != 4 || file.descriptor() >= 0) {
        std::fprintf(stderr, "FAIL external reuse: reads %zu/4, fd %d/-1\n", reads, file.descriptor());
        return false;
    }
    file.ensure_size(3 * page_bytes);
    if (file.descriptor() >= 0 || !fetch(0) || file.descriptor() < 0 || reads != 5) {
        std::fprintf(stderr, "FAIL external overflow: reads %zu/5, fd %d/>=0\n", reads, file.descriptor());
        return false;
    }
    return true;
}

// A short run stays within its first pages and makes no file. A longer one keeps the rest in
// its one file. The run itself reads back less than it wrote, 249,048 bytes of 1,095,392 for
// the longer one here. Its report and the texts asked for behind it go through the file
// again, 1,772,760 bytes with the run's own, so the whole may be up to twice what was written.
// A library with its debug checks folds every closed trade once more when the run ends
// (NativeExecutionConsumer::verify_closed_rows). It reads records for it, and the pages that had to
// make room come back for the report: 589,824 bytes more here, less than all records in whole pages.
bool check_resident(const Bar* bars, int size, unsigned files) {
    Brackets host;
#if defined(__linux__) && defined(__LP64__)
    spill_io::creations = 0;
    spill_io::read_bytes = spill_io::written_bytes = 0;
    spill_io::active = true;
#endif
    host.run(bars, size);
#if defined(__linux__) && defined(__LP64__)
    const long during = spill_io::read_bytes;
#endif
    const auto trades = host.closed_trade_count();
    if (host.last_run_status() || host.seen != size || !trades) {
        std::fprintf(stderr, "NOT COMPARED brackets: bars %d/%d, trades %zu/>0, error %s\n",
                     host.seen, size, trades, host.last_error().c_str());
        return false;
    }
    ReportC report{};
    host.fill_report(&report);
    const auto reported = report.trades_len;
    BacktestEngine::free_report(&report);
    // Cross the first 64 KiB text block while the original C pointer is live.
    const auto exit_id = [&](int i) {
        return TradeLedger::report_text(host, i, TradeLedger::ReportText::ExitId);
    };
    const char* first = exit_id(0);
    const std::string saved(first);
    std::size_t bytes = 0;
    for (std::size_t i = 0; bytes <= 64 * 1024; ++i)
        bytes += std::strlen(exit_id(static_cast<int>(i % trades))) + 1;
#if defined(__linux__) && defined(__LP64__)
    spill_io::active = false;
    const long written = spill_io::written_bytes;
    const long checked = PINEFORGE_LIBRARY_DEBUG_CHECKS
        ? static_cast<long>(trades * TradeLedger::kRecordBytes + 2 * page_bytes) : 0;
    std::printf("resident %d: read back %ld bytes in the run, %ld in all, of %ld written; %zu trades\n",
                size, during, spill_io::read_bytes, written, trades);
    if (spill_io::creations != files || during > written || spill_io::read_bytes > 2 * written + checked) {
        std::fprintf(stderr, "FAIL resident %d: creations %u/%u, read back %ld bytes in the run, %ld in all, of %ld written\n",
                     size, spill_io::creations, files, during, spill_io::read_bytes, written);
        return false;
    }
#endif
    if (reported < static_cast<int>(trades) || saved != first) {
        std::fprintf(stderr, "FAIL report rows %d/%zu or unstable exit text\n", reported, trades);
        return false;
    }
    return true;
}

class History final : public source::PineStrategyHost {
public:
    std::optional<Series<double>> series;
    std::optional<ta::WMA> average;
    std::vector<double> outputs;
    WindowCacheStats initial_series, initial_average;
    bool short_resident = false;

    History() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
    }

    void prepare_script_run(const Bar*, int, bool) override {
        // Construct under the real run scope, including its byte-to-line conversion.
        series.emplace(count);
        average.emplace(count);
    }

    void on_source_bar(const Bar& bar) override {
        series->push(bar.close);
        outputs.push_back(average->compute(bar.close));
        // a few thousand bars fit even with a long declared lookback.
        if (outputs.size() == 4096)
            short_resident = !series->cache_stats().scratch_backed && !average->cache_stats().scratch_backed;
        if (outputs.size() == count - 1) {
            // Evict both staged histories just before the scans. Do this
            // after scalar writes to keep the spill traversal independent.
            if (series->cache_stats().scratch_backed) {
                detail::ScratchFile pressure;
                pressure.open("history-pressure");
                pressure.ensure_size((spill_frames + 1) * page_bytes);
                std::uint64_t value;
                for (std::size_t i = 0; i < spill_frames; ++i)
                    pressure.read(i * page_bytes, &value, sizeof(value));
            }
            // Neither store has yet performed a scan or allocated any read lines.
            initial_series = series->cache_stats();
            initial_average = average->cache_stats();
        }
        if (bar_index_ % 128 == 0)
            strategy_entry(bar_index_ % 256 ? "short" : "long", bar_index_ % 256 == 0);
    }

    std::size_t ledger_bytes() const {
        return trades_.cache_resident_bytes() - TradeLedger::resident_cache_bytes(0);
    }
};

bool same(double a, double b) {
    return std::memcmp(&a, &b, sizeof(double)) == 0;
}

bool bounded(const char* store, WindowCacheStats before, WindowCacheStats after) {
    // Memory rule: count payload and optional tags, excluding fixed owner metadata.
    if (!before.storage_complete || !after.storage_complete ||
        after.resident_metadata_bytes < before.resident_metadata_bytes) {
        std::fprintf(stderr, "NOT COMPARED %s: incomplete storage or metadata %zu -> %zu\n",
                     store, before.resident_metadata_bytes, after.resident_metadata_bytes);
        return false;
    }
    const auto bytes = after.resident_payload_bytes +
                       (after.resident_metadata_bytes - before.resident_metadata_bytes);
    // bounded residency and page reads across the entire logical window.
    // A complete traversal can revisit the page containing the ring seam once.
    constexpr auto pages = count / 1024;
    if (bytes > budget || !after.scratch_backed || !after.backing_reads ||
        after.backing_read_bytes < count * sizeof(double) ||
        after.backing_reads > pages + 1) {
        std::fprintf(stderr, "FAIL %s: resident %zu, budget %zu, backing reads %llu\n",
                     store, bytes, budget, static_cast<unsigned long long>(after.backing_reads));
        return false;
    }
    return true;
}
} // namespace

int main() {
#if defined(__linux__) && defined(__LP64__)
    if (!check_ordered_insert()) return 1;
#endif
    if (!check_private_window() || !check_history_shares() || !check_piece_refusal() ||
        !check_cache_owners()) return 1;
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const double price = 100.0 + (i % 97) * 0.125;
        bars.push_back({price, price + 1, price - 1, price + 0.25, 3.0,
                        INT64_C(1704067200000) + INT64_C(60000) * i});
    }
    if (!check_small_run(bars.data()) || !check_pool_growth(false) || !check_pool_growth(true) ||
        !check_shared_pool())
        return 1;
    if (!check_line_work() || !check_line_refusal() || !check_positional_window() ||
        !check_external_pages()) return 1;
    // expectation corrected: 0 files -> 1 for the longer run, which begins with 256 KiB of pages
    // now instead of the whole window.
    if (!check_resident(bars.data(), short_bars / 4, 0) || !check_resident(bars.data(), short_bars, 1))
        return 1;
    History defaults, reference;
    CacheDefaults policy;
    // Two possible openings per bar; FULL stores a numeric row per trade.
    const auto report_bytes = frames(short_bars * 2 * sizeof(TradeC)) * frame;
    if (policy.order_cache_bytes != orders || policy.match_cache_bytes != matches ||
        CacheDefaults::LinkWindows{}.order_window_bytes != accepted ||
        detail::ScratchRun::share(policy.ta_history_pages.capacity_bytes) != spill_budget ||
        TradeCachePolicy{}.report_trade_pages.capacity_bytes != report_bytes) {
        std::fprintf(stderr, "FAIL orders %zu/%zu, matches %zu/%zu, link %zu/%zu, run %zu/%zu, report %zu/%zu\n",
                     policy.order_cache_bytes, orders, policy.match_cache_bytes, matches,
                     CacheDefaults::LinkWindows{}.order_window_bytes, accepted,
                     detail::ScratchRun::share(policy.ta_history_pages.capacity_bytes), spill_budget,
                     TradeCachePolicy{}.report_trade_pages.capacity_bytes, report_bytes);
        return 1;
    }
    // Reference: explicitly retain the entire numeric history.
    policy.ta_history_pages.capacity_bytes = std::numeric_limits<std::size_t>::max();
    reference.set_cache_policy(policy);
    if (!check_spill()) return 1;
    reference.run(bars.data(), count);
    defaults.run(bars.data(), count);
    const auto trades = reference.closed_trade_count();
    // Memory rule: both runs must fill the window and close beyond the fixed ledger tail.
    if (defaults.last_run_status() || reference.last_run_status() ||
        defaults.outputs.size() != count || reference.outputs.size() != count ||
        defaults.closed_trade_count() != trades || trades <= TradeLedger::kResidentRows ||
        !std::isfinite(reference.outputs.back()) || reference.series->cache_stats().scratch_backed ||
        reference.average->cache_stats().scratch_backed) {
        std::fprintf(stderr, "NOT COMPARED default/reference: bars %zu/%zu, trades %zu/%zu, errors %s/%s\n",
                     defaults.outputs.size(), reference.outputs.size(), defaults.closed_trade_count(),
                     trades, defaults.last_error().c_str(), reference.last_error().c_str());
        return 1;
    }
    for (int i = 0; i < count; ++i) {
        // every offset and every TA result must match the unlimited run bitwise.
        if (!same((*reference.series)[i], bars[count - 1 - i].close) ||
            !same((*defaults.series)[i], (*reference.series)[i]) ||
            !same(defaults.outputs[i], reference.outputs[i])) {
            std::fprintf(stderr, "FAIL history offset or WMA bar %d\n", i);
            return 1;
        }
    }
    for (std::size_t i = 0; i < trades; ++i) {
        const auto a = defaults.closed_trade(i), b = reference.closed_trade(i);
        // compare old and recent closed-trade values with the unlimited run.
        if (a.entry_id != b.entry_id || a.exit_id != b.exit_id ||
            !same(a.entry_price, b.entry_price) || !same(a.exit_price, b.exit_price) ||
            !same(a.pnl, b.pnl)) {
            std::fprintf(stderr, "FAIL closed trade %zu\n", i);
            return 1;
        }
    }
    bool ok = bounded("Series", defaults.initial_series, defaults.series->cache_stats());
    ok &= bounded("WMA", defaults.initial_average, defaults.average->cache_stats());
    // no spill during the short prefix, then the same history on scratch.
    if (!defaults.short_resident) {
        std::fprintf(stderr, "FAIL short numeric history opened scratch\n");
        ok = false;
    }
    // Memory rule: the decoded ledger has its own inclusive budget.
    if (defaults.ledger_bytes() > policy.ledger_cache_max_bytes) {
        std::fprintf(stderr, "FAIL ledger: resident %zu, budget %zu\n",
                     defaults.ledger_bytes(), policy.ledger_cache_max_bytes);
        ok = false;
    }
    // the same fixed allowance applies outside an admitted run.
    const auto pages = CacheCapacity{budget}.lines(1024 * sizeof(double));
    const Series<double> standalone(count);
    if (CacheDefaults{}.ta_history_pages.capacity_bytes != budget ||
        standalone.cache_capacity().pages != pages || WindowCacheCapacity{}.pages != pages) {
        std::fprintf(stderr, "FAIL standalone history: %zu pages, expected %zu\n",
                     standalone.cache_capacity().pages, pages);
        ok = false;
    }
    return ok ? 0 : 1;
}
