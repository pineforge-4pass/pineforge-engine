// Linux physical-I/O specification. Execute on the verification host.
// The reversal fixture follows the source host's market-entry fixtures;
// the wire oracle follows the independent deferred-sink-sync fixture.
#if !defined(__linux__)
#error "Physical ledger accounting requires Linux linker wrapping"
#endif
#if !defined(PINEFORGE_LIBRARY_DEBUG_CHECKS)
#error "tests/CMakeLists.txt defines PINEFORGE_LIBRARY_DEBUG_CHECKS from the build type"
#endif
#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/version.h>
#include "../src/sha256.hpp"
#include "closed_trade_io_fixture.hpp"
#include "ledger_default_cache_rows.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>
#include <vector>

namespace ledger_io {
using Count = std::uint64_t;
enum class File : std::size_t { index, payload, other };
struct Io {
    Count pwrite_calls = 0, pwrite_bytes = 0, pread_calls = 0, pread_bytes = 0;
    Count alternate_calls = 0;
};
struct Counters {
    std::array<Io, static_cast<std::size_t>(File::other)> files{};
    bool classification_error = false, transfer_error = false;
};
bool measuring = false;
Counters counters;

// Resolve every fd anew: descriptor reuse cannot inherit another file's class.
// No product counter, inferred transfer size, allocation or replacement I/O.
File identify(int fd) noexcept {
    struct stat status{};
    char path[sizeof("/proc/self/fd/") + 3 * sizeof(int)]{};
    char name[4096]{};
    const int length = std::snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    if (length <= 0 || static_cast<std::size_t>(length) >= sizeof(path)
        || ::fstat(fd, &status) != 0) {
        counters.classification_error = true;
        return File::other;
    }
    const auto used = ::readlink(path, name, sizeof(name) - 1);
    if (used < 0 || static_cast<std::size_t>(used) == sizeof(name) - 1) {
        counters.classification_error = true;
        return File::other;
    }
    name[static_cast<std::size_t>(used)] = '\0';
    const char* slash = std::strrchr(name, '/');
    const char* base = slash ? slash + 1 : name;
    constexpr const char* prefixes[]{"pineforge-trade-index", "pineforge-trade-payload"};
    for (std::size_t i = 0; i < std::size(prefixes); ++i) {
        const auto bytes = std::strlen(prefixes[i]);
        if (std::strncmp(base, prefixes[i], bytes) == 0 && base[bytes] == '-') {
            if (!S_ISREG(status.st_mode)) counters.classification_error = true;
            return static_cast<File>(i);
        }
    }
    return File::other;
}
void record(int fd, std::size_t bytes, ssize_t result, bool write) noexcept {
    if (!measuring) return;
    const int saved = errno;
    const auto file = identify(fd);
    if (file != File::other) {
        auto& io = counters.files[static_cast<std::size_t>(file)];
        ++(write ? io.pwrite_calls : io.pread_calls);
        if (result >= 0)
            (write ? io.pwrite_bytes : io.pread_bytes) += static_cast<Count>(result);
        counters.transfer_error |= result < 0 || static_cast<std::size_t>(result) != bytes;
    }
    errno = saved;
}
void alternate(int fd) noexcept {
    if (!measuring || fd < 0) return;
    const int saved = errno;
    const auto file = identify(fd);
    if (file != File::other)
        ++counters.files[static_cast<std::size_t>(file)].alternate_calls;
    errno = saved;
}
struct Measure {
    Measure() {
        if (measuring) throw std::runtime_error("Nested physical I/O measurement");
        counters = {};
        measuring = true;
    }
    ~Measure() { measuring = false; }
    Counters finish() {
        measuring = false;
        return counters;
    }
};
} // namespace ledger_io

extern "C" ssize_t __real_pwrite(int, const void*, std::size_t, off_t);
extern "C" ssize_t __real_pread(int, void*, std::size_t, off_t);
extern "C" ssize_t __real_write(int, const void*, std::size_t);
extern "C" ssize_t __real_read(int, void*, std::size_t);
extern "C" ssize_t __real_writev(int, const struct iovec*, int);
extern "C" ssize_t __real_readv(int, const struct iovec*, int);
extern "C" ssize_t __real_pwritev(int, const struct iovec*, int, off_t);
extern "C" ssize_t __real_preadv(int, const struct iovec*, int, off_t);
extern "C" void* __real_mmap(void*, std::size_t, int, int, int, off_t);

extern "C" ssize_t __wrap_pwrite(int fd, const void* data, std::size_t bytes, off_t offset) {
    const auto result = __real_pwrite(fd, data, bytes, offset);
    ledger_io::record(fd, bytes, result, true);
    return result;
}
extern "C" ssize_t __wrap_pread(int fd, void* data, std::size_t bytes, off_t offset) {
    const auto result = __real_pread(fd, data, bytes, offset);
    ledger_io::record(fd, bytes, result, false);
    return result;
}
extern "C" ssize_t __wrap_write(int fd, const void* data, std::size_t bytes) {
    const auto result = __real_write(fd, data, bytes);
    ledger_io::alternate(fd);
    return result;
}
extern "C" ssize_t __wrap_read(int fd, void* data, std::size_t bytes) {
    const auto result = __real_read(fd, data, bytes);
    ledger_io::alternate(fd);
    return result;
}
extern "C" ssize_t __wrap_writev(int fd, const struct iovec* data, int count) {
    const auto result = __real_writev(fd, data, count);
    ledger_io::alternate(fd);
    return result;
}
extern "C" ssize_t __wrap_readv(int fd, const struct iovec* data, int count) {
    const auto result = __real_readv(fd, data, count);
    ledger_io::alternate(fd);
    return result;
}
extern "C" ssize_t __wrap_pwritev(int fd, const struct iovec* data, int count, off_t offset) {
    const auto result = __real_pwritev(fd, data, count, offset);
    ledger_io::alternate(fd);
    return result;
}
extern "C" ssize_t __wrap_preadv(int fd, const struct iovec* data, int count, off_t offset) {
    const auto result = __real_preadv(fd, data, count, offset);
    ledger_io::alternate(fd);
    return result;
}
extern "C" void* __wrap_mmap(void* address, std::size_t length, int protection,
                              int flags, int fd, off_t offset) {
    auto* result = __real_mmap(address, length, protection, flags, fd, offset);
    if ((flags & MAP_ANONYMOUS) == 0) ledger_io::alternate(fd);
    return result;
}

namespace pineforge::detail {
// The existing ledger-fixture friend; used only by the refusal controls.
struct TradeLedgerStorageProbe {
    static void retire_history(TradeLedger& ledger) { ledger.set_history_retirement(true); }
};
} // namespace pineforge::detail

namespace {
using namespace pineforge;
using ledger_io::Count;
int failures = 0;
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void check(bool condition, const char* message) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL %s\n", message);
    }
}
void bound(const char* metric, Count actual, Count allowed, Count trades) {
    const bool ok = actual <= allowed;
    std::printf("%s total=%llu per_closed_trade=%.9Lf allowed=%llu T=%llu %s\n",
        metric, static_cast<unsigned long long>(actual),
        static_cast<long double>(actual) / trades, static_cast<unsigned long long>(allowed),
        static_cast<unsigned long long>(trades), ok ? "PASS" : "FAIL");
    if (!ok) ++failures;
}
void valid(const ledger_io::Counters& io) {
    require(!io.classification_error && !io.transfer_error,
            "Physical ledger I/O classification failed, or transfer was short/failed");
    for (const auto& file : io.files)
        require(file.alternate_calls == 0, "Ledger used unaccounted alternate physical I/O");
}
struct Directory {
    std::string path;
    Directory() {
        std::string refusal;
        int error = 0;
        // Use the production disk-directory selection, including its tmpfs
        // refusal/fallback, before selecting a unique child for this fixture.
        path = detail::resolve_scratch_directory("", refusal, error);
        require(!path.empty(), "Cannot select disk-backed fixture directory: " + refusal);
        path += "/pineforge-closed-trade-io-XXXXXX";
        require(::mkdtemp(path.data()) != nullptr, "Cannot create fixture directory");
    }
    ~Directory() {
        ::unlink((path + "/report.ndjson").c_str());
        ::rmdir(path.c_str());
    }
};

// Thirty-two descriptor windows yield 2,048 closed rows, well below the
// default decoded-cache cap. Signal geometry, not an observed I/O count.
constexpr std::size_t kClosedRows = 32 * TradeLedger::kResidentRows;
constexpr std::int64_t kStart = INT64_C(1704067200000), kStep = 60000;
constexpr double kCapital = 1000000.0, kPrice = 100.0, kQuantity = 1.0;
constexpr char kRunId[] = "closed-trade-ledger";
static_assert(kClosedRows >= 2000 && kClosedRows < TradeLedger::kDefaultCacheRows);
const char* entry_id(std::size_t signal) { return signal % 2 == 0 ? "Long" : "Short"; }

std::vector<Bar> tape() {
    std::vector<Bar> bars;
    // Entries at [0,T), flatten at T, fill at T+1, then one quiet bar.
    for (std::size_t i = 0; i < kClosedRows + 3; ++i)
        bars.push_back({kPrice, kPrice, kPrice, kPrice, 1.0,
                       kStart + static_cast<std::int64_t>(i) * kStep});
    return bars;
}
struct Host final : source::PineStrategyHost {
    std::size_t callbacks = 0;
    Count history_reads = 0;
    bool read_history;
    explicit Host(bool history = false) : read_history(history) {
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_value = kQuantity;
        configure_pine_strategy(config);
        // Retain indexed history: no physical retirement and no interleaved
        // seal T output. This is the ordinary history-reading report route.
        set_trade_history_streamable(false);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        syminfo_mintick_ = 0.25;
    }
    void on_source_bar(const Bar& bar) override {
        const auto signal = callbacks++;
        require(pine_bar_index() == static_cast<int>(signal)
                && bar.timestamp == kStart + static_cast<std::int64_t>(signal) * kStep,
                "Source callback skipped, duplicated or reordered an input");
        if (read_history) {
            const auto expected_rows = signal > 1 ? std::min(signal - 1, kClosedRows) : 0;
            require(closed_trade_count() == expected_rows,
                    "History population differs from next-open reversal geometry");
            for (std::size_t i = 0; i < closed_trade_count(); ++i) {
                check(closed_trade_entry_id_equals(static_cast<int>(i), entry_id(i)),
                      "History wrapper differs from the independent entry ID");
                check(!closed_trade_entry_id_equals(static_cast<int>(i), entry_id(i + 1)),
                      "History wrapper accepted the opposite entry ID");
                ++history_reads;
            }
        }
        if (signal < kClosedRows) {
            const auto missing = std::numeric_limits<double>::quiet_NaN();
            strategy_entry(entry_id(signal), signal % 2 == 0, missing, missing, kQuantity, "");
        } else if (signal == kClosedRows) {
            strategy_close_all();
        }
    }
    std::size_t cache_rows() const { return trades_.cache_rows(); }
    Count cache_allocations() const { return trades_.read_cache_stats().allocation_attempt_count; }
};

// Independent v1 header, as in the deferred-sink-sync known-answer fixture.
// No production formatter, report accessor or measured stream builds it.
std::string header_line() {
    return std::string("{\"schema\":\"pf-report-sink\",\"version\":1,\"run_id\":\"") + kRunId
        + "\",\"engine\":\"" + PINEFORGE_VERSION_STRING + "\",\"records\":["
        "{\"type\":\"E\",\"fields\":[\"time_ms\",\"equity\",\"open_profit\"],"
        "\"types\":[\"i64\",\"f64?\",\"f64?\"],"
        "\"units\":[\"unix_ms\",\"account_ccy\",\"account_ccy\"]},"
        "{\"type\":\"T\",\"fields\":[\"n\",\"side\",\"entry_time\",\"exit_time\",\"entry_price\","
        "\"exit_price\",\"qty\",\"pnl\",\"pnl_pct\",\"max_runup\",\"max_drawdown\",\"commission\","
        "\"entry_bar_index\",\"exit_bar_index\",\"open_at_end\",\"entry_incarnation\","
        "\"close_cause\",\"entry_id\",\"exit_id\",\"exit_comment\",\"entry_commission\"],"
        "\"types\":[\"i64\",\"str\",\"i64\",\"i64\",\"f64?\",\"f64?\",\"f64?\",\"f64?\",\"f64?\","
        "\"f64?\",\"f64?\",\"f64?\",\"i64\",\"i64\",\"bool\",\"u64\",\"i64\",\"str\",\"str\",\"str\",\"f64?\"],"
        "\"units\":[\"\",\"\",\"unix_ms\",\"unix_ms\",\"quote_ccy\",\"quote_ccy\",\"qty\","
        "\"account_ccy\",\"percent\",\"account_ccy\",\"account_ccy\",\"account_ccy\","
        "\"script_bar\",\"script_bar\",\"\",\"\",\"\",\"\",\"\",\"\",\"account_ccy\"]}]}\n";
}
std::string integer_real(double value) {
    const auto integer = static_cast<std::int64_t>(value);
    require(value == static_cast<double>(integer), "Oracle requires exact integral prices/equity");
    return std::to_string(integer) + ".0";
}
struct Golden {
    std::vector<Trade> rows;
    std::string prefix, digest, stream;
};
Golden recompute(const std::vector<Bar>& bars) {
    Golden result;
    result.prefix = header_line();
    // Equal OHLC, no commissions/slippage and unit reversals imply zero
    // realized and open P&L, zero excursions, unchanged initial equity.
    for (const auto& bar : bars)
        result.prefix += "[\"E\"," + std::to_string(bar.timestamp) + ","
            + integer_real(kCapital) + "," + integer_real((bar.close - bar.open) * kQuantity)
            + "]\n";
    for (std::size_t signal = 0; signal < kClosedRows; ++signal) {
        Trade row{};
        row.entry_bar_index = static_cast<int>(signal + 1);
        row.exit_bar_index = row.entry_bar_index + 1;
        row.entry_time = bars[static_cast<std::size_t>(row.entry_bar_index)].timestamp;
        row.exit_time = bars[static_cast<std::size_t>(row.exit_bar_index)].timestamp;
        row.entry_price = bars[static_cast<std::size_t>(row.entry_bar_index)].open;
        row.exit_price = bars[static_cast<std::size_t>(row.exit_bar_index)].open;
        row.qty = kQuantity;
        row.is_long = signal % 2 == 0;
        row.entry_id = entry_id(signal);
        // Exit identity derived from rule 15 and the Pine mapping. A turn
        // closes with the next entry; the last order closes the position.
        // The ledger and the wire both keep the displayed id, and an omitted
        // comment shows that same id.
        struct ExitText { const char* ledger; const char* report; };
        const auto exit = signal + 1 < kClosedRows
            ? ExitText{entry_id(signal + 1), entry_id(signal + 1)}
            : ExitText{"Close position order", "Close position order"};
        row.exit_id = exit.ledger;
        row.entry_incarnation = signal + 1; // One accepted request per source calculation.
        row.pnl = (row.is_long ? row.exit_price - row.entry_price
                               : row.entry_price - row.exit_price) * row.qty;
        row.pnl_pct = row.pnl / (row.entry_price * row.qty) * 100.0;
        result.rows.push_back(row);
        result.prefix += "[\"T\"," + std::to_string(signal + 1)
            + (row.is_long ? ",\"long\"," : ",\"short\",")
            + std::to_string(row.entry_time) + "," + std::to_string(row.exit_time);
        for (double value : {row.entry_price, row.exit_price, row.qty, row.pnl, row.pnl_pct,
                             row.max_runup, row.max_drawdown, row.commission})
            result.prefix += "," + integer_real(value);
        result.prefix += "," + std::to_string(row.entry_bar_index) + ","
            + std::to_string(row.exit_bar_index) + ",false,"
            + std::to_string(row.entry_incarnation) + ","
            + std::to_string(static_cast<int>(execution::CloseCause::Script)) + ",\""
            + row.entry_id + "\",\"" + exit.report + "\",\"" + exit.report + "\",0.0]\n";
    }
    report_sink::Sha256 hash;
    hash.update(result.prefix);
    result.digest = hash.hex_digest();
    result.stream = result.prefix
        + "{\"trailer\":\"pf-report-sink\",\"version\":1,\"counts\":{\"E\":"
        + std::to_string(bars.size()) + ",\"T\":" + std::to_string(result.rows.size())
        + "},\"sha256\":\"" + result.digest + "\"}\n";
    return result;
}
std::string contents(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    require(bool(input), "Cannot read completed report");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
struct Report {
    ReportC value{};
    ~Report() { BacktestEngine::free_report(&value); }
};

void forwarding_control(const Directory& directory) {
    report_sink::Sha256 known_answer;
    known_answer.update("abc");
    require(known_answer.hex_digest()
                == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "SHA-256 FIPS known-answer control failed");
    detail::ScratchFile index, payload;
    index.set_directory(directory.path);
    payload.set_directory(directory.path);
    index.open("pineforge-trade-index");
    payload.open("pineforge-trade-payload");
    const std::array<unsigned char, TradeLedger::kRecordBytes> descriptor{};
    const std::string text = entry_id(0);
    auto copy = descriptor;
    std::string copied(text.size(), '\0');
    ledger_io::Measure measurement;
    index.write(0, descriptor.data(), descriptor.size());
    payload.write(0, text.data(), text.size());
    index.read(0, copy.data(), copy.size());
    payload.read(0, copied.data(), copied.size());
    const auto io = measurement.finish();
    valid(io);
    const auto& a = io.files[static_cast<std::size_t>(ledger_io::File::index)];
    const auto& b = io.files[static_cast<std::size_t>(ledger_io::File::payload)];
    require(a.pwrite_calls == 1 && a.pread_calls == 1
            && a.pwrite_bytes == descriptor.size() && a.pread_bytes == descriptor.size()
            && b.pwrite_calls == 1 && b.pread_calls == 1
            && b.pwrite_bytes == text.size() && b.pread_bytes == text.size()
            && copy == descriptor && copied == text,
            "Real syscall forwarding/classification control failed");
}
template<class Operation> void invariant(Operation operation) {
    bool refused = false;
    try { operation(); }
    catch (const std::logic_error& error) {
        require(dynamic_cast<const RunFailureInfo*>(&error) != nullptr
                && classify_run_failure(error).code == RunFailureCode::engine_invariant,
                "Ledger refusal lost its registered typed failure");
        refused = true;
    }
    check(refused, "Ledger accepted a sealed edit or retired-history read");
}
void refusal_controls(const Directory& directory) {
    Trade row{};
    row.entry_id = entry_id(0);
    TradeLedger retained;
    retained.set_scratch_directory(directory.path);
    retained.push_back(row);
    retained.seal(retained.size());
    invariant([&] { retained.replace(0, row); }); // Even an unchanged row must be refused.
    invariant([&] { retained.modify(0, [](Trade&) {}); });
    check(retained.at(0).entry_id == row.entry_id, "Retaining seal lost readable history");
    TradeLedger retired;
    retired.set_scratch_directory(directory.path);
    detail::TradeLedgerStorageProbe::retire_history(retired);
    for (std::size_t i = 0; i < 2 * TradeLedger::kResidentRows; ++i) retired.push_back(row);
    retired.seal(retired.size());
    invariant([&] { (void)retired.at(0); });
    invariant([&] { (void)retired.numeric_at(0); });
    invariant([&] { (void)retired.entry_id_at(0); });
}

Trade packed_row(std::size_t n) {
    Trade row{};
    row.entry_id = std::string("id\0", 3) + std::to_string(n);
    row.entry_comment = "entry";
    row.exit_id = entry_id(n);
    row.exit_comment.assign(TradeLedger::kCacheStringBytes - row.entry_id.size()
                            - row.entry_comment.size() - row.exit_id.size(), 'x');
    row.pnl = static_cast<double>(n);
    return row;
}
Count same_packed_row(const TradeLedger& ledger, std::size_t i, const Trade& expected) {
    const auto actual = ledger.read(i);
    check(actual.entry_id == expected.entry_id && actual.entry_comment == expected.entry_comment
          && actual.exit_comment == expected.exit_comment && actual.exit_id == expected.exit_id
          && actual.pnl == expected.pnl, "Memory-filled row differs from its independent input");
    check(ledger.entry_id_equals(i, expected.entry_id)
          && ledger.entry_comment_equals(i, expected.entry_comment)
          && ledger.exit_comment_equals(i, expected.exit_comment)
          && ledger.exit_id_equals(i, expected.exit_id),
          "Memory-filled packed comparisons differ from their independent inputs");
    return actual.entry_id.size() + actual.entry_comment.size()
        + actual.exit_comment.size() + actual.exit_id.size();
}
void memory_fill_controls(const Directory& directory) {
    TradeLedger ledger;
    ledger.set_scratch_directory(directory.path);
    // One page of 256 slots, 64 four-way sets: the fixed capacity this control
    // isolates from page growth. The default cache spreads consecutive ordinals
    // over many pages (sixty-four sets to a page), so appending through it
    // would allocate a page every sixty-four rows (ledger_default_cache_rows.hpp).
    ledger.set_cache_rows(TradeLedger::kCachePageSlots);
    const auto fixed_bytes = ledger.cache_resident_bytes();
    // A first reader at 2*64+1 rows touches page zero. Append through its
    // min(256,cap) slots: early new rows leave the 64-record window without
    // another page allocation, isolating memory fill from page growth.
    const auto initial = 2 * TradeLedger::kResidentRows + 1;
    const auto population = 4 * TradeLedger::kResidentRows;
    std::vector<Trade> expected;
    for (std::size_t i = 0; i < population; ++i) expected.push_back(packed_row(i));
    for (std::size_t i = 0; i < initial; ++i) ledger.push_back(expected[i]);
    ledger.replace(0, expected[0]);
    check(ledger.cache_size() == 0 && ledger.cache_resident_bytes() == fixed_bytes,
          "Write-only appends allocated or populated the read cache");
    same_packed_row(ledger, 0, expected[0]);
    const auto allocated_bytes = ledger.cache_resident_bytes();
    const Count page_slots = 256;
    const Count cap = ledger.cache_rows();
    const Count table_bytes = ((cap + page_slots - 1) / page_slots) * sizeof(void*);
    // Only page zero was touched: one page times its real clipped slot count.
    // Eager full-cap allocation or omitted table accounting fails this row.
    const Count expected_slots = std::min(page_slots, cap);
    require(allocated_bytes == fixed_bytes + table_bytes
                               + expected_slots * TradeLedger::kLedgerEntryBytes,
            "Memory-fill control did not allocate its derived cache geometry");
    for (std::size_t i = initial; i < population; ++i) ledger.push_back(expected[i]);
    require(ledger.resident_base() > initial
            && ledger.cache_resident_bytes() == allocated_bytes,
            "Memory-fill control did not evict appended descriptors at fixed capacity");
    Count cacheable_rows = 0;
    ledger_io::Measure append_measurement;
    for (std::size_t i = initial; i < population; ++i)
        cacheable_rows += same_packed_row(ledger, i, expected[i]) <= TradeLedger::kCacheStringBytes;
    const auto appended = append_measurement.finish();
    valid(appended);
    const Count appended_rows = population - initial;
    // Every newly appended row fits both the 256-slot allocation and the
    // exact 128-byte packing: cold = A-min(A,capacity,cacheable) = 0.
    const Count capacity = (allocated_bytes - fixed_bytes - table_bytes)
        / TradeLedger::kLedgerEntryBytes;
    require(capacity == expected_slots, "Memory-fill allocation has the wrong slot count");
    const Count cold = appended_rows - std::min(
        {appended_rows, capacity, cacheable_rows});
    bound("memory-append.index.pread_calls", appended.files[0].pread_calls, cold, appended_rows);
    bound("memory-append.payload.pread_calls", appended.files[1].pread_calls, cold, appended_rows);

    expected[0] = packed_row(population + 1);
    ledger.replace(0, expected[0]);
    ledger_io::Measure replace_measurement;
    same_packed_row(ledger, 0, expected[0]);
    const auto replaced = replace_measurement.finish();
    valid(replaced);
    bound("memory-replace.index.pread_calls", replaced.files[0].pread_calls, cold, 1);
    bound("memory-replace.payload.pread_calls", replaced.files[1].pread_calls, cold, 1);

    // Zero changed fields imply zero changed descriptor/payload bytes.
    // Re-enabling an unconditional descriptor write must break this row.
    ledger_io::Measure unchanged_measurement;
    ledger.replace(0, expected[0]);
    const auto unchanged = unchanged_measurement.finish();
    valid(unchanged);
    check(unchanged.files[0].pwrite_calls == 0 && unchanged.files[1].pwrite_calls == 0,
          "Unchanged replacement rewrote descriptor or payload bytes");

    // One additional byte makes 129: numeric caching must survive, but the
    // strings must take the disk fallback once a later payload fills the
    // fixed tail (64*168 bytes). This input is the packing-bound mutant.
    expected[0].exit_comment.push_back('y');
    ledger.replace(0, expected[0]);
    auto tail = packed_row(population + 2);
    tail.exit_comment.assign(TradeLedger::kResidentRows * TradeLedger::kRecordBytes + 1, 'z');
    ledger.replace(1, tail);
    ledger_io::Measure wide_measurement;
    same_packed_row(ledger, 0, expected[0]);
    const auto wide = wide_measurement.finish();
    valid(wide);
    check(wide.files[0].pread_calls == 0 && wide.files[1].pread_calls > cold,
          "Oversized memory-filled row lost numeric caching or skipped the string fallback");
}

void scenario(const Directory& directory, bool read_history = false) {
    const auto bars = tape();
    const auto golden = recompute(bars);
    Host host(read_history);
    const std::string path = directory.path + "/report.ndjson";
    const pf_report_sink_v1 sink{sizeof sink, 1, path.c_str(), kRunId, directory.path.c_str()};
    require(host.set_report_sink_v1(&sink) == 0, "Report sink setup refused");
    ledger_io::Measure measurement;
    closed_trade_io::run(host, bars);
    const auto io = measurement.finish();
    require(host.last_run_status() == 0 && host.last_error().empty(),
            "Source run failed: " + host.last_error());
    require(host.callbacks == bars.size() && host.closed_trade_count() == golden.rows.size()
            && host.physical_position().signed_units == 0.0 && host.pending_order_count() == 0,
            "Reversal driver did not produce the complete flat closed-trade population");
    // Counts at successive callbacks are 0,0,1,...,T,T: sum = T*(T+3)/2.
    // Each visited row must match its own ID and reject the opposite ID.
    require(host.history_reads == (read_history
                ? golden.rows.size() * (golden.rows.size() + 3) / 2 : 0),
            "History wrapper did not visit every closed row on every source bar");
    std::printf("history_per_bar=%s\n", read_history ? "yes" : "no");
    // An omitted cache setting holds the provisional byte default's geometry,
    // not the legacy 65,536-row one (ledger_default_cache_rows.hpp).
    require(host.closed_trade_count() < host.cache_rows()
            && host.cache_rows() == ledger_oracle::default_cache_rows(),
            "Row population exceeds the declared resident-cache geometry");
    valid(io);
    // Only a strategy that reads its history sets up the cache of decoded rows.
    // The run writes a closed row once and must not read it back.
    check((host.cache_allocations() != 0) == read_history,
          "The run set up the decoded-row cache without a history read, or read history without it");

    Count extents = 0, text_bytes = 0, cacheable_text_rows = 0;
    for (std::size_t i = 0; i < golden.rows.size(); ++i) {
        const auto row = host.closed_trade(i);
        const auto& expected = golden.rows[i];
        check(row.entry_id == expected.entry_id && row.exit_id == expected.exit_id
              && row.entry_comment.empty() && row.exit_comment == expected.exit_id,
              "Produced row text differs from independent reversal geometry");
        Count bytes = 0;
        for (const auto* text : {&row.entry_id, &row.entry_comment, &row.exit_comment, &row.exit_id}) {
            extents += !text->empty();
            bytes += text->size();
        }
        require(bytes <= TradeLedger::kCacheStringBytes, "Row text exceeds packed resident cache");
        cacheable_text_rows += bytes <= TradeLedger::kCacheStringBytes;
        text_bytes += bytes;
    }
    const auto trades = static_cast<Count>(host.closed_trade_count());
    const auto& index = io.files[static_cast<std::size_t>(ledger_io::File::index)];
    const auto& payload = io.files[static_cast<std::size_t>(ledger_io::File::payload)];
    // (a) One logical descriptor store per row, plus at most floor(bytes/65536)
    // splits: ScratchFile::write limits each pwrite to the remaining 64 KiB
    // write budget (include/pineforge/detail/scratch_file.hpp:525-536).
    // Restoring three stores per trade must exceed this observed-call bound.
    const Count descriptor_calls = trades + index.pwrite_bytes / (64 * 1024);
    bound("descriptor-write count", index.pwrite_calls, descriptor_calls, trades);
    bound("index.pwrite_bytes", index.pwrite_bytes, trades * TradeLedger::kRecordBytes, trades);
    // (b) calls/T <= sum_rows sum_four_fields(!empty)/T; bytes <= sum(length).
    // put_string writes only nonempty extents: src/engine_orders.cpp:572-579;
    // store/reuse preserve equal extents: :633-655. Derive from PRODUCED rows.
    bound("payload.pwrite_calls", payload.pwrite_calls, extents, trades);
    bound("payload.pwrite_bytes", payload.pwrite_bytes, text_bytes, trades);
    // The complete fixed-width index must reach disk; payload deduplication
    // may reduce its byte traffic, but cannot remove the backing altogether.
    require(index.pwrite_bytes >= trades * TradeLedger::kRecordBytes
            && (text_bytes == 0 || payload.pwrite_bytes != 0),
            "Physical scratch writes disappeared from accounting");
    // (c) reads/T <= (T-min(T,cache_rows,cacheable_text_rows))/T = 0:
    // short current rows are resident
    // during execution; src/engine_orders.cpp:412-424,490-493,
    // :582-599,770-775. T < the default row geometry, sum(text lengths) <= 128.
    // Deliberate cold report/history materialization is OUTSIDE run accounting.
    const Count cold_required = trades - std::min(
        {trades, static_cast<Count>(host.cache_rows()), cacheable_text_rows});
    // A library with its debug checks folds every closed row once more when the
    // run ends (NativeExecutionConsumer::verify_closed_rows). Since 2.0.0 a row
    // is written once and not read back, so unless the strategy reads its
    // history no decoded row is in memory. That check then reads each row below
    // the resident window from the index, split every 64 KiB as in (a).
    const Count checked_rows = PINEFORGE_LIBRARY_DEBUG_CHECKS && !read_history
        ? trades - TradeLedger::kResidentRows : 0;
    const Count checked_calls =
        checked_rows + checked_rows * TradeLedger::kRecordBytes / (64 * 1024);
    bound("index.pread_calls", index.pread_calls, cold_required + checked_calls, trades);
    bound("payload.pread_calls", payload.pread_calls, cold_required, trades);
    std::printf("index.pread_bytes=%llu payload.pread_bytes=%llu\n",
        static_cast<unsigned long long>(index.pread_bytes),
        static_cast<unsigned long long>(payload.pread_bytes));

    // The first pass above goes by and leaves the newest rows in memory. The
    // second one asks again for the rows that had to go, and from then on all of
    // them stay (trade_ledger.hpp, set_cache_auto). A third full-history read
    // must require no disk reads.
    for (std::size_t i = 0; i < golden.rows.size(); ++i) (void)host.closed_trade(i);
    ledger_io::Measure warm_measurement;
    for (std::size_t i = 0; i < golden.rows.size(); ++i) {
        const auto row = host.closed_trade(i);
        check(row.entry_id == golden.rows[i].entry_id && row.pnl == golden.rows[i].pnl,
              "Warm history differs from the independent row");
    }
    const auto warm = warm_measurement.finish();
    valid(warm);
    bound("warm.index.pread_calls", warm.files[0].pread_calls, cold_required, trades);
    bound("warm.payload.pread_calls", warm.files[1].pread_calls, cold_required, trades);

    // (d) Entire wire stream equality, not a projection or a self-hash:
    // E from every OHLC bar, T from next-open unit reversals, v1 header and
    // trailer; src/report_sink_writer.cpp:563-613,628-665. No product
    // serializer or product rows build the expected E/T lines or digest.
    Report report;
    host.fill_report(&report.value);
    pf_report_sink_receipt_v1 receipt{sizeof receipt, 1};
    require(host.report_sink_receipt_v1(&receipt) == 0 && receipt.complete == 1,
            "Completed source report has no complete sink receipt");
    const auto actual = contents(path);
    check(actual == golden.stream, "Complete report E/T/header/trailer bytes differ from golden");
    if (actual != golden.stream) {
        const auto end = std::mismatch(actual.begin(), actual.end(),
                                       golden.stream.begin(), golden.stream.end());
        std::fprintf(stderr, "report first_difference=%llu actual_bytes=%llu golden_bytes=%llu\n",
            static_cast<unsigned long long>(std::distance(actual.begin(), end.first)),
            static_cast<unsigned long long>(actual.size()),
            static_cast<unsigned long long>(golden.stream.size()));
    }
    check(receipt.count_e == static_cast<std::int64_t>(bars.size())
          && receipt.count_t == static_cast<std::int64_t>(golden.rows.size())
          && golden.digest == receipt.sha256_hex, "Report counts or stream SHA-256 differ from golden");
    std::printf("report E=%lld T=%lld golden_sha256=%s actual_sha256=%s\n",
        static_cast<long long>(receipt.count_e), static_cast<long long>(receipt.count_t),
        golden.digest.c_str(), receipt.sha256_hex);
}
} // namespace

int main() {
    try {
        Directory directory;
        forwarding_control(directory);
        scenario(directory);
        scenario(directory, true);
        memory_fill_controls(directory);
        refusal_controls(directory);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL closed-trade scratch I/O: %s\n", error.what());
        return EXIT_FAILURE;
    }
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
