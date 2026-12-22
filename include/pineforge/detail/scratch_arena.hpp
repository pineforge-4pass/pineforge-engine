#pragma once

#include <pineforge/run_failure.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

namespace pineforge::detail {

// Also used by the legacy ScratchFile backend. Keep errno and the typed run
// failure together, so callers keep their existing std::system_error catch.
class ReportScratchIoError final : public std::system_error, public RunFailureInfo {
public:
    ReportScratchIoError(int error, const char* operation,
                   const RunFailureArgs& args = {{"reason", "scratch_io"}})
        : std::system_error(error, std::generic_category(), operation),
          RunFailureInfo(RunFailureCode::report_sink_failed, args) {}
    // An already validated value, for payloads prepared before an allocation
    // can fail. This path does not canonicalize or allocate failure arguments.
    ReportScratchIoError(RunFailureValue failure, int error, const char* operation)
        : std::system_error(error, std::generic_category(), operation),
          RunFailureInfo(std::move(failure)) {}
};

// Prepared during library initialization, before run-owned allocations. Raising
// or carrying a copy only shares the existing message and validated payload.
// Use allocation provenance (bad_alloc or nothrow null), never syscall errno.
const ReportScratchIoError& scratch_out_of_memory_failure() noexcept;

// Re-emit the original typed failure (errno, English, validated args) if nonnull.
// nullptr does nothing; callers supply fallbacks, including Store's typed io_error.
inline void rethrow_carried_scratch_failure(const ReportScratchIoError* failure) {
    if (failure) throw *failure;
}

// Closed report_sink_failed.store vocabulary; never derive it from a path
// or an open() prefix. The port owners label each physical ScratchFile.
enum class ScratchStore : std::uint8_t {
    unknown,
    curve,
    position_tail,
    cohort,
    exit_rank,
    sequence_index,
    sequence_index_idx,
    erased_minima,
    erased_minima_idx,
    partial_cycles,
    partial_cycles_idx,
    successor_roots,
    command,
};

enum class ScratchArenaBackend : std::uint8_t {
    sealed_memfd,
    regular_file,
};

struct ScratchArenaStats {
    std::uint64_t bytes_total = 0;          // Complete, allocatable chunks.
    std::uint64_t bytes_used = 0;           // Claimed chunks, including slack.
    std::uint64_t chunks_total = 0;
    std::uint64_t chunks_free = 0;
    std::uint64_t windows_mapped_bytes = 0; // Current mappings, not dirty bytes.
    std::uint64_t high_water = 0;           // Peak bytes_used since attach; no byte above is touched.
    ScratchArenaBackend backend = ScratchArenaBackend::regular_file;
    std::uint64_t bytes_supplied = 0;       // Exact size given, including tail.
};

class ScratchFile;

// Explicit, process-wide scratch backing; ScratchFile::open never attaches.
// Attach/detach belong to single-threaded startup/teardown. Once attached,
// independent single-thread-owned ScratchFiles share a mutex-protected
// allocator and LRU. Close all arena ScratchFiles before detach.
//
// The wrapper owns sizing: this class never grows, shrinks, writes with
// write/pwrite, or changes seals on the backing fd. It owns a CLOEXEC dup;
// the caller keeps ownership of the supplied fd. Both backends require
// S_ISREG and exactly the supplied size. On Linux, F_GET_SEALS returning
// exactly F_SEAL_SEAL (sealing disabled) or EINVAL selects regular_file.
// A mask containing F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL selects
// sealed_memfd; F_SEAL_EXEC and other non-write seals may be added (e.g.
// MFD_NOEXEC_SEAL). A mask containing F_SEAL_WRITE or F_SEAL_FUTURE_WRITE
// is refused with report_sink_failed/arena_backing in every profile.
// Masks missing a required seal, except the regular-file cases, are refused.
// PF_SCRATCH_ARENA_JAILED=1 additionally requires sealed_memfd at attachment;
// direct attach(fd, bytes), unset or "0" may attach ordinary files.
// strategy_require_report_scratch_arena_v1 itself requires sealed_memfd on
// Linux regardless of PF_SCRATCH_ARENA_JAILED; off Linux it admits any
// attached arena.
// The wrapper preallocates regular files in a root-owned 0700 directory,
// mode 0600, and passes O_RDWR. New mappings and short preads recheck size.
// The one unrecoverable case is SIGBUS after a concurrent shrink invalidates
// an already mapped window (including the fstat-to-access race). There is no
// SIGBUS handler. With the wrapper retaining size until child exit, only the
// child itself can cause this by shrinking its inherited regular-file fd;
// the arena never shrinks it, and memfd SHRINK seals prevent it entirely.
//
// Successful attach deliberately sets process-wide SIGXFSZ to SIG_IGN, and
// detach does not restore it: a later EFBIG must be a typed refusal instead
// of killing the strategy child under RLIMIT_FSIZE=0.
//
// Capacity is checked under the allocator lock, before mapping or claiming
// any chunk for a grow. Lowest-free-chunk reuse depends only on prior claims
// and releases, never on LRU state, mapping addresses or a chunk's old rows.
// A single-threaded operation script therefore exhausts at the same operation
// index for a given arena size, across window caps, absent other I/O/resource
// failures. Concurrent regions share the same capacity bound, but scheduling
// decides which operation reaches it; no per-thread failing-index guarantee.
// Exhaustion snapshots high_water_bytes, arena_bytes, claimed_bytes (all
// currently owned chunks) and needed_bytes_lower_bound (the requesting
// region's additional whole chunks, or a bounded caller's supplied arena-size
// requirement), plus its store, under that same lock.
// Other failure reasons carry no byte counts or store identity.
class ScratchArena final {
public:
    static constexpr std::uint64_t kChunkBytes = 1024ULL * 1024ULL;
    static constexpr std::uint64_t kDefaultWindowBytes = 32ULL * kChunkBytes;
    static constexpr int kInheritedFd = 5;

    // Same fd/bytes on an existing attachment is an idempotent no-op;
    // replacing a live attachment is a std::logic_error.
    // Invalid backing/configuration and I/O failures throw ReportScratchIoError.
    static void attach(int fd, std::uint64_t bytes);

    // No PF_SCRATCH_ARENA_FD => no-op (even if the size variable is present).
    // Otherwise require FD=5 and a positive decimal PF_SCRATCH_ARENA_BYTES.
    // PF_SCRATCH_ARENA_JAILED: exactly "1" requires sealed_memfd at attachment;
    // unset or exactly "0" permits regular_file; all other values are refused.
    // Write-sealed masks are refused in every profile. The attach-time sealed
    // requirement also applies to an existing attachment. The admission export
    // requires sealed_memfd on Linux regardless of this variable; off Linux
    // it admits any attached arena.
    // attach also reads PF_SCRATCH_WINDOW_BYTES: a total mapping cap, default
    // 32 MiB, rounded down to whole pages; less than one page is refused.
    static void attach_from_environment();
    static ScratchArena* attached() noexcept;
    static void detach(); // std::logic_error if any arena file is still open.

    ScratchArenaStats stats() const;
    ScratchArena(const ScratchArena&) = delete;
    ScratchArena& operator=(const ScratchArena&) = delete;
    ~ScratchArena();

private:
    friend class ScratchFile;
    struct Region {
        // Four bytes per claimed 1 MiB chunk, in logical-file order.
        std::vector<std::uint32_t> chunks;
        std::uint64_t size = 0;
        // No value is the original unbounded report-region policy. A bounded
        // region (including a zero-byte share) reserves its directory at open.
        std::optional<std::uint64_t> max_bytes;
        ScratchStore store = ScratchStore::unknown;
    };
    struct Impl;
    ScratchArena(int fd, std::uint64_t bytes);
    void open_region(Region& region, std::optional<std::uint64_t> max_bytes = std::nullopt);
    void release_region(Region& region) noexcept;
    // Drop complete logical head chunks; surviving offsets are rebased by
    // bytes. No allocation and no change to the shared backing's file size.
    void release_prefix(Region& region, std::uint64_t bytes);
    void truncate(Region& region, std::uint64_t bytes);
    void ensure_size(Region& region, std::uint64_t bytes,
                     std::uint64_t needed_bytes_lower_bound = 0);
    void write(Region& region, std::uint64_t offset, const void* data, std::size_t length);
    void read(const Region& region, std::uint64_t offset, void* data, std::size_t length) const;

    std::unique_ptr<Impl> impl_;
    static std::unique_ptr<ScratchArena> singleton_;
};

} // namespace pineforge::detail
