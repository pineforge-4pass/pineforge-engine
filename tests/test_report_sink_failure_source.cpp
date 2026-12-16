// A7 source-side restore and sealed-T translators, through a real source host.
// The frozen batch-C compiles these calls; its behavioral red is the lost
// reason at the actual corruption / socket failure. Lab records fail-before.
#include "report_sink_failure_fixture.hpp"
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <dirent.h>

namespace {
using namespace cr150_w1;
namespace detail = pineforge::detail;
constexpr auto chunk = detail::ScratchArena::kChunkBytes;
constexpr const char* retired_id = "W1-retired-corrupted-cohort";

namespace orders = pineforge::native_order;
using RootRow = std::array<std::uint64_t, 2>;
using RootBatch = std::array<RootRow, orders::TailWindowConfig{}.successor_root_rows>;

// Use the adapter's own stores and codecs, as in test_id_adapter_storage.
using Adapter = pineforge::source::PineExecutionAdapter;
template<class Tag, auto Member> struct Access {
    friend auto access(Tag) { return Member; }
};
struct Cohorts { friend auto access(Cohorts); };
struct ExitRanks { friend auto access(ExitRanks); };
template struct Access<Cohorts, &Adapter::cohorts_by_id_>;
template struct Access<ExitRanks, &Adapter::exit_rank_keys_>;

// Match the full batch of (successor, root) pairs before clearing the first root.
bool poison_at(int fd, std::uint64_t base, const RootBatch& expected) {
    RootBatch rows{};
    if (::pread(fd, rows.data(), sizeof rows, static_cast<off_t>(base))
            != static_cast<ssize_t>(sizeof rows) || rows != expected)
        return false;
    require(rows.front()[1] != 0, "spilled successor must have a valid root");
    const std::uint64_t invalid_root = 0;
    require(::pwrite(fd, &invalid_root, sizeof invalid_root,
                     static_cast<off_t>(base + sizeof(std::uint64_t)))
                == static_cast<ssize_t>(sizeof invalid_root),
            "corrupt the first spilled successor root");
    return true;
}

void poison_root(int arena_fd, const RootBatch& expected) {
    if (arena_fd >= 0) {
        const auto supplied = detail::ScratchArena::attached()->stats().bytes_supplied;
        for (std::uint64_t base = 0; base + chunk <= supplied; base += chunk)
            if (poison_at(arena_fd, base, expected)) return;
    } else {
#if defined(__linux__)
        DIR* descriptors = ::opendir("/proc/self/fd");
#else
        DIR* descriptors = ::opendir("/dev/fd");
#endif
        require(descriptors != nullptr, "inspect real open scratch descriptors");
        bool found = false;
        while (const auto* entry = ::readdir(descriptors)) {
            char* end = nullptr;
            const long number = std::strtol(entry->d_name, &end, 10);
            if (!*entry->d_name || *end || number < 0 || number > std::numeric_limits<int>::max())
                continue;
            struct stat status{};
            const int fd = static_cast<int>(number);
            if (::fstat(fd, &status) == 0 && S_ISREG(status.st_mode) && status.st_nlink == 0
                    && poison_at(fd, 0, expected)) {
                found = true;
                break;
            }
        }
        ::closedir(descriptors);
        if (found) return;
    }
    throw std::runtime_error("production successor root batch was not materialized");
}

enum class Mode { corrupt_cohort, sealed_trade, table_exhaustion };

class Host final : public pineforge::source::PineStrategyHost {
public:
    Mode mode;
    Socket* socket = nullptr;
    int arena_fd = -1;
    int callbacks = 0;
    bool poisoned = false;
    std::string active;
    explicit Host(Mode selected_mode) : mode(selected_mode) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.process_orders_on_close = true;
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }
    void on_source_bar(const pineforge::Bar&) override {
        const int index = pine_bar_index();
        ++callbacks;
        const auto na = std::numeric_limits<double>::quiet_NaN();
        if (mode == Mode::table_exhaustion) {
            // The order machine now owns entry names. Exercise the two
            // production scratch tables directly inside the source callback.
            auto row = (adapter_.*access(Cohorts{})).emplace(active, {});
            row.first->second.handle = cohort_open();
            (adapter_.*access(ExitRanks{})).insert(active, 1);
            return;
        }
        if (mode == Mode::corrupt_cohort && index == 32) {
            const orders::Request request{orders::Transact{1.0}, retired_id, ""};
            const auto root = submit(request).handle.value();
            const auto first = replace(root, request).successor.value();
            const auto cohort = cohort_open();
            cohort_add(cohort, first);
            // The replacement after the last pair spills the entire batch.
            RootBatch expected{};
            auto live = first;
            std::generate(expected.begin(), expected.end(), [&] {
                const RootRow row{live.incarnation, root.incarnation};
                live = replace(live, request).successor.value();
                return row;
            });
            poison_root(arena_fd, expected);
            poisoned = true;
            // Removing a replaced member must restore its root from scratch.
            cohort_remove(cohort, first);
            return;
        }
        if (index % 4 == 0) {
            if (index == 0) {
                active = mode == Mode::sealed_trade ? std::string(64 * 1024 + 1, 't') : retired_id;
                if (socket) socket->close_peer();
            } else {
                active = "W1-later-" + std::to_string(index);
            }
            strategy_entry(active, true, na, na, 1.0);
        } else if (index % 4 == 1) {
            strategy_close(active);
        }
    }
};

void cohort_restore_translator(bool arena) {
    Directory directory;
    Environment temporary("TMPDIR", directory.path.c_str());
    const auto path = directory.file("arena");
    Fd backing;
    if (arena) {
        backing.value = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
        const auto supplied = 8 * chunk + 13;
        require(backing.value >= 0 && ::ftruncate(backing.value, static_cast<off_t>(supplied)) == 0,
                "create real cohort arena");
        detail::ScratchArena::attach(backing.value, supplied);
    }
    {
        Host host(Mode::corrupt_cohort);
        host.arena_fd = backing.value;
        run(host, tape(64));
        std::fprintf(stderr,
            "C21 cohort restore: backend=%s poisoned=%d callbacks=%d last_run_status=%d "
            "code=%s args=%s last_error=%s\n",
            arena ? "arena" : "file", host.poisoned, host.callbacks, host.last_run_status(),
            pineforge::run_failure_code_of(host), pineforge::run_failure_args_of(host),
            host.last_error().c_str());
        // No fill recalculations: callbacks at indices 0..32 total 32 + 1.
        // Rejecting the invalid root must prevent the next callback.
        require(host.poisoned && host.callbacks == 33,
                "invalid successor root must interrupt cohort removal");
        expect_engine_failure(host, "{}", pineforge::RunFailureCode::scratch_io_failed,
                              pineforge::RunFailureClass::resource);
    }
    if (arena) detail::ScratchArena::detach();
}

void sealed_trade_writer_translator() {
    Directory directory;
    Environment temporary("TMPDIR", directory.path.c_str());
    Socket socket;
    Host host(Mode::sealed_trade);
    host.socket = &socket;
    host.set_trade_history_streamable(true);
    install_fd(host, socket.writer.value);
    const auto bars = tape(64);
    run(host, bars);
    // The E lines of this short tape fit one buffer. The first final T's long
    // id forces a real write at sealing, before fill_report is ever called.
    require(host.callbacks >= 10 && host.callbacks < static_cast<int>(bars.size()),
            "sealed T must fail mid-run after the protected exit groups become final");
    expect_engine_failure(host, reason_args("sink_peer_closed"));
    require(::fcntl(socket.writer.value, F_GETFD) >= 0, "sealed T translator closed borrowed fd");
}

void production_table_identity(bool large_key) {
    Directory directory;
    Environment temporary("TMPDIR", directory.path.c_str());
    const auto path = directory.file("arena");
    Fd backing(::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600));
    const auto supplied = chunk + 17;
    require(backing.value >= 0 && ::ftruncate(backing.value, static_cast<off_t>(supplied)) == 0,
            "create real source exhaustion backing");
    detail::ScratchArena::attach(backing.value, supplied);
    {
        Host host(Mode::table_exhaustion);
        host.active = large_key ? std::string(static_cast<std::size_t>(chunk), 'c') : retired_id;
        run(host, tape(2));
        // A large cohort key spills into a second chunk during insertion.
        // A short key fits; the separate exit-rank store then needs a chunk.
        require(host.callbacks == 1, "production table must fail during its first entry");
        expect_engine_failure(host, exhaustion_args(supplied, chunk, chunk, chunk,
                                                    large_key ? "cohort" : "exit_rank"));
    }
    detail::ScratchArena::detach();
}

} // namespace

int main() {
    try {
        Environment arena_fd("PF_SCRATCH_ARENA_FD", nullptr);
        Environment arena_bytes("PF_SCRATCH_ARENA_BYTES", nullptr);
        Environment window("PF_SCRATCH_WINDOW_BYTES", nullptr);
        cohort_restore_translator(false);
        cohort_restore_translator(true);
        sealed_trade_writer_translator();
        production_table_identity(true);
        production_table_identity(false);
        std::puts("source sink reasons: actual cohort restore and sealed T failures checked");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "test_report_sink_failure_source: %s\n", error.what());
        return 1;
    }
}
