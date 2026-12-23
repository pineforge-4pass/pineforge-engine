// SPDX-License-Identifier: Apache-2.0
#include "batch_memory.hpp"
#include <pineforge/detail/feed_projection.hpp>
#include <cerrno>
#include <cinttypes>
#include <csignal>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <new>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/uio.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#ifdef __linux__
#include <link.h>
#include <sys/auxv.h>
#endif

namespace pineforge::batch {
namespace {
namespace fs = std::filesystem;
constexpr std::uint64_t kib = 1024, mib = 1024 * kib;
// All that the program holds when it starts beside the mapped program files:
// its first heap and the small blocks of the system. One size for every start.
constexpr std::uint64_t start_bytes = 4 * mib;
// The usual stack of a main thread. A script can recurse as deep as before.
constexpr std::uint64_t stack_bytes = 8 * mib;
// What the number of a run has above its minimum: free room for what the script
// makes up, and more for the engine's stores. With the smallest stores a run
// gives the same report, but it can take many times as long.
constexpr std::uint64_t script_room = 16 * mib, store_room = 48 * mib;
// What a container holds beside the program: the shell that waits for it and the
// system's own pages. A report channel adds the program that watches the run. The
// files that the command names lie there too.
constexpr std::uint64_t container_bytes = 8 * mib, channel_bytes = 32 * mib;
// The size of one bar in a binary file, and so of one that is only counted.
constexpr std::uint64_t bar_file_bytes = sizeof(pf_bar_t);
// What one bar of the chart leaves in files when a trade closes on every bar.
// Work files: 128 for the bar and 768 for the trade, in the engine's file of
// report rows and in its own lists. The report: 64 for the row of the bar and 640
// for the trade. The program's own lists for the report are made before it is
// there, and the engine's files are gone when it is written, unless the program
// makes no lists. So both numbers together hold all files at every moment.
constexpr std::uint64_t chart_work_bytes = 128 + 768, chart_report_bytes = 64 + 640;
// The same for each recorded series: the text of one value with its comma, twice
// in work files and once in the report.
constexpr std::uint64_t series_work_bytes = 2 * 24, series_report_bytes = 24;
// Beside a bar of any other file: its close time, which has a file of its own.
constexpr std::uint64_t feed_room_bytes = sizeof(int64_t);
// Beside an auxiliary feed, which counts at least as many bars as the chart, the numbers of
// the first and last row of each chart bar lie in files.
constexpr std::uint64_t aux_room_bytes = 2 * sizeof(std::size_t);
// Small files, and the rest of the last block of every file.
constexpr std::uint64_t small_files_bytes = 4 * mib;
// The smallest scratch area of a jailed run. Every work file takes a whole MiB of it
// with its first byte, and a list of orders gets a 16th of it.
constexpr std::uint64_t least_area_bytes = 128 * mib;
// What the allocator needs on top of the blocks it hands out: 2 MiB and a 50th.
constexpr std::uint64_t spare_bytes = 2 * mib, spare_divisor = 50;
// Kept back from the run, so that a failure can still be written.
constexpr std::uint64_t reserve = 512 * kib;
// The longest line of a CSV file that is counted.
constexpr std::uint64_t longest_line = 64 * kib;
// The windows of the two columns beside a finer feed, in the engine and in the
// script, and the lists that name the feeds.
constexpr std::uint64_t finer_feed_bytes = 512 * kib;
// A byte of JSON text takes up to 16 bytes as values, and a report holds the
// values of its settings and feed lists in up to eight places.
constexpr std::uint64_t json_values = 16, json_copies = 8 * json_values;
// The text of a symbol's facts. Only longer facts, as with a long list of
// session days, count by their length.
constexpr std::uint64_t facts_bytes = 2 * kib;

constexpr const char* part_words[] = {"program","bars","reading","engine","arena","outputs","report"};
// One for each bit of open_places, where a run can need more than was counted.
constexpr const char* open_words[] = {
    "exit names", "exits on open lots", "session texts", "text patterns", "open lots", nullptr,
    "ids or comments", "waiting orders", "objects of the script's own types, texts in lists"};

std::uint64_t sum(std::initializer_list<std::uint64_t> parts) {
    std::uint64_t total = 0;
    for (const auto n : parts) total = n > UINT64_MAX - total ? UINT64_MAX : total + n;
    return total;
}
std::uint64_t product(std::uint64_t a, std::uint64_t b) {
    return b && a > UINT64_MAX / b ? UINT64_MAX : a * b;
}
std::uint64_t size_of(const string& path) {
    std::error_code error;
    const std::uint64_t size = path.empty() ? 0 : fs::file_size(path, error);
    return error ? 0 : size;
}

// The mappings of this process now. The system counts writable private memory
// as data. Every other readable mapping counts whole, also where no page of it
// is resident yet. The stack is left out: it has a limit of its own. So is a
// mapping that is shared and writable: it shows a piece of the scratch area.
struct Mapped { std::uint64_t data = 0, other = 0; };
Mapped mapped() {
    std::ifstream maps("/proc/self/maps");
    if (!maps) throw Unsupported("counting memory without /proc/self/maps");
    Mapped result;
    for (string line; std::getline(maps, line);) {
        std::uint64_t start = 0, end = 0;
        char rights[5]{};
        check(std::sscanf(line.c_str(), "%" SCNx64 "-%" SCNx64 " %4s", &start, &end, rights) == 3,
              "cannot read /proc/self/maps");
        constexpr string_view stack = "[stack]";
        const bool writable = rights[1] == 'w';
        if ((rights[0] != 'r' && !writable) || (writable && rights[3] == 's') ||
            (line.size() > stack.size() && string_view(line).substr(line.size()-stack.size()) == stack)) continue;
        (writable ? result.data : result.other) += end - start;
    }
    return result;
}

// The memory of the program and its libraries, from the tables in their files:
// the same for the same files, whatever else is mapped.
std::uint64_t program_files() {
    std::uint64_t bytes = 0;
#ifdef __linux__
    ::dl_iterate_phdr([](dl_phdr_info* info, std::size_t, void* total) {
        // The code that the system maps by itself is no file, and each system has its own.
        const auto system = ::getauxval(AT_SYSINFO_EHDR);
        if (system && info->dlpi_addr == system) return 0;
        const auto page = static_cast<std::uint64_t>(::getpagesize());
        for (int i = 0; i < info->dlpi_phnum; ++i) {
            const auto& piece = info->dlpi_phdr[i];
            if (piece.p_type != PT_LOAD) continue;
            const std::uint64_t first = piece.p_vaddr / page, end = (piece.p_vaddr + piece.p_memsz + page - 1) / page;
            *static_cast<std::uint64_t*>(total) += (end - first) * page;
        }
        return 0;
    }, &bytes);
#endif
    return bytes;
}

// A kind of bar file, with the refusal of its loader for one that is not there.
struct FileKind { const char *option, *code, *reason; };
constexpr FileKind chart_file{"--ohlcv: ", "chart_bars_unreadable", "io"},
    index_file{"--symbol-feeds: ", "symbol_feeds_refused", "feed_unreadable"},
    finer_file{"--aux-security-feed: ", "security_feed_refused", "aux_feed_shape"};

struct FileSize { std::uint64_t rows = 0, bytes = 0; };
// A number of bars stands for a binary file with so many.
FileSize bars_alone(std::uint64_t rows) { return {rows, rows * bar_file_bytes}; }

// Rows from the size, or from one pass over a CSV file in small pieces.
FileSize count_file(const FileKind& kind, const fs::path& path, bool binary) {
    const auto refused = [&](const string& why) {
        return Failure(kind.option + path.string() + ": " + why, kind.code, object({{"reason",kind.reason}}));
    };
    const auto uncounted = [&](const string& why) {
        return Failure("the memory of a run can only be counted for " + why + ": " + path.string(),
                       "run_request_invalid", object({{"option","arguments"}}));
    };
    std::error_code error;
    const auto status = fs::status(path, error);
    if (error) throw refused(error.message());
    if (!fs::is_regular_file(status)) throw uncounted("regular bar files");
    FileSize size;
    if (binary) {
        size.bytes = fs::file_size(path, error);
        if (error) throw refused(error.message());
        size.rows = size.bytes / bar_file_bytes;
        return size;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) throw refused(std::strerror(errno));
    std::array<char, 64 * kib> piece;
    std::uint64_t lines = 0, line = 0;
    while (in.read(piece.data(), piece.size()) || in.gcount()) {
        size.bytes += static_cast<std::uint64_t>(in.gcount());
        for (auto at = piece.data(), end = at + in.gcount(); at != end; ++at) {
            const bool ends = *at == '\n' || *at == '\r';
            lines += ends && line;
            line = ends ? 0 : line + 1;
            if (line > longest_line)
                throw uncounted("lines of up to " + std::to_string(longest_line) + " bytes");
        }
    }
    lines += line != 0;
    size.rows = lines ? lines - 1 : 0; // the first line names the columns
    return size;
}

// The recorded outputs, for any number of bars. Every list of the report has an
// open file with its buffer: both times, the events and each series. Beside
// them there is one row with its text, and one piece on its way out.
std::uint64_t recorded_lists(std::uint64_t series, bool in_memory) {
    // The file's record and buffer, or the last piece of a text that waits in
    // memory. And one value of the row while it is read.
    const std::uint64_t list = in_memory ? Column::piece_bytes : 9 * kib, value = kib;
    return (3 + series) * (list + value) + mib + 64 * kib;
}

// All that the engine counts outside its stores.
std::uint64_t engine_bytes(const pf_memory_plan_v1& p) {
    return sum({p.fixed_bytes, p.feed_bytes, p.request_bytes,
                p.position_bytes, p.order_bytes, p.script_bytes, p.list_bytes});
}

// Never raises a limit that the caller has set. Returns the former one.
std::uint64_t lower(int resource, std::uint64_t bytes) {
    struct rlimit limit{};
    check(!::getrlimit(resource, &limit), "cannot read a limit of the system");
    const std::uint64_t former = limit.rlim_cur;
    limit.rlim_cur = std::min(former, bytes);
    check(!::setrlimit(resource, &limit), "cannot set a limit of the system");
    return former;
}

// The line of a memory record. Its texts are made while there is memory, and
// nothing is allocated when it is written.
struct MemoryRecord {
    string path;
    string sizes = "{\"version\":1,\"number_bytes\":null,\"limit_bytes\":null,\"peak_bytes\":";
    string bars = ",\"chart_bars\":null,\"feed_bars\":null,\"trades\":";
    string open = ",\"open_places\":null,\"code\":";
    int file() const { return ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666); }
} memory_record;

// A size of this process in bytes, as the system counts it. Nothing is allocated for it.
std::optional<std::uint64_t> status_bytes(const char* name) {
    char status[4096];
    const int file = ::open("/proc/self/status", O_RDONLY | O_CLOEXEC);
    const auto size = file < 0 ? -1 : ::read(file, status, sizeof status - 1);
    if (file >= 0) ::close(file);
    status[size < 0 ? 0 : size] = 0;
    const auto* line = std::strstr(status, name);
    if (!line) return std::nullopt;
    return std::strtoull(line + std::strlen(name), nullptr, 10) * kib;
}
// The most memory that this process ever had.
void read_peak(char (&peak)[24]) {
    if (const auto bytes = status_bytes("VmHWM:")) std::snprintf(peak, sizeof peak, "%" PRIu64, *bytes);
}

// An allocation that fails in code that may not throw reaches no handler. Its
// document is made while there is memory and written from here.
struct LastWord {
    int output = -1;
    string line;
    std::terminate_handler next = nullptr;
} last_word;
void write_last_word() {
    try {
        if (const auto error = std::current_exception()) std::rethrow_exception(error);
    } catch (const std::bad_alloc&) {
        try { write_all(last_word.output, last_word.line); } catch (...) {}
        write_memory_record({}, "out_of_memory");
        ::_exit(1);
    } catch (...) {}
    last_word.next();
}
} // namespace

std::optional<std::uint64_t> container_limit(const string& root) {
    // The older file writes that there is no limit as the most whole pages that its number can hold.
    const auto page = static_cast<std::uint64_t>(::getpagesize());
    for (const auto* name : {"/memory.max", "/memory/memory.limit_in_bytes"}) {
        std::ifstream file(root + name);
        if (!file) continue;
        string text;
        std::getline(file, text);
        std::uint64_t bytes = 0;
        const auto end = text.data() + text.size();
        const auto read = std::from_chars(text.data(), end, bytes);
        if (read.ec != std::errc{} || read.ptr != end || bytes >= INT64_MAX / page * page) return std::nullopt;
        return bytes;
    }
    return std::nullopt;
}

string in_mib(std::uint64_t bytes) {
    return std::to_string(bytes / mib) + " MiB (" + std::to_string(bytes) + " bytes)";
}

// Below an overlay a folder does not say that it is memory, but the pages of a mapped file do:
// Linux counts them as RssShmem then, and as RssFile on a disk. It can show them late, so up to
// 8 MiB are mapped until it does.
bool files_in_memory(const string& directory) {
    const auto shared = status_bytes("RssShmem:"), usual = status_bytes("RssFile:");
    auto name = directory + "/pineforge-batch-XXXXXX";
    const int file = shared && usual ? ::mkstemp(name.data()) : -1;
    if (file < 0) return false;
    ::unlink(name.c_str());
    // Where the caller limits the size of files, a write fails here as on a full disk.
    const auto former = std::signal(SIGXFSZ, SIG_IGN);
    const auto page = static_cast<std::size_t>(::getpagesize());
    const string block(mib, '\0');
    vector<void*> views;
    bool in_memory = false;
    while (views.size() < 8 && ::write(file, block.data(), mib) == static_cast<ssize_t>(mib)) {
        auto* view = ::mmap(nullptr, mib, PROT_READ, MAP_SHARED, file, static_cast<off_t>(views.size() * mib));
        if (view == MAP_FAILED) break;
        views.push_back(view);
        for (std::size_t at = 0; at < mib; at += page) (void)static_cast<const volatile char*>(view)[at];
        const auto memory = static_cast<std::int64_t>(status_bytes("RssShmem:").value_or(0) - *shared);
        const auto disk = static_cast<std::int64_t>(status_bytes("RssFile:").value_or(0) - *usual);
        // Less than half can be the program's own files, which are mapped too.
        if (2 * std::max(memory, disk) < static_cast<std::int64_t>(views.size() * mib)) continue;
        in_memory = memory > disk;
        break;
    }
    for (auto* view : views) ::munmap(view, mib);
    ::close(file);
    std::signal(SIGXFSZ, former);
    return in_memory;
}

void open_memory_record(const string& path) {
    memory_record.path = path;
    // Where the caller limits the size of files, a line too long fails like any other write.
    std::signal(SIGXFSZ, SIG_IGN);
    const int file = memory_record.file();
    if (file >= 0) {
        ::close(file);
        return;
    }
    const string why = std::strerror(errno);
    memory_record.path.clear();
    throw Failure("error: the memory record " + path + " cannot be written: " + why, "run_request_invalid",
                  object({{"option","arguments"}}), 2);
}
void write_memory_record(std::optional<std::int64_t> trades, const char* code) noexcept {
    if (memory_record.path.empty()) return;
    char closed[24] = "null", peak[24] = "null";
    if (trades) std::snprintf(closed, sizeof closed, "%" PRId64, *trades);
    read_peak(peak);
    const char* const quote = code ? "\"" : "";
    const string_view line[] = {memory_record.sizes, peak, memory_record.bars, closed, memory_record.open,
                                quote, code ? code : "null", quote, "}\n"};
    std::array<iovec, std::size(line)> pieces;
    ssize_t size = 0;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        pieces[i] = {const_cast<char*>(line[i].data()), line[i].size()};
        size += static_cast<ssize_t>(line[i].size());
    }
    const int file = memory_record.file();
    if (file < 0 || ::writev(file, pieces.data(), static_cast<int>(pieces.size())) != size)
        std::fputs("pineforge-run: the memory record could not be written\n", stderr);
    if (file >= 0) ::close(file);
}
void ProcessMemory::note() const {
    const auto known = [&](std::uint64_t n) { return plan_ ? std::to_string(n) : string("null"); };
    auto feeds_of = array();
    for (const auto rows : symbol_bars) feeds_of.items.emplace_back(rows);
    memory_record.sizes = "{\"version\":1,\"number_bytes\":" + known(number()) + ",\"limit_bytes\":" +
        (knows_limit() ? std::to_string(limit()) : "null") + ",\"peak_bytes\":";
    memory_record.bars = ",\"chart_bars\":" + std::to_string(counts[chart_bars]) +
        ",\"feed_bars\":" + feeds_of.dump() + ",\"trades\":";
    memory_record.open = ",\"open_places\":" + known(open_) + ",\"code\":";
}

BarFiles::BarFiles(const Options& o, const Inputs& in) : makes_no_file(o.jailed || o.rows_out) {
    const auto add = [&](Count kind, const FileSize& file) {
        counts[kind] += file.rows;
        file_bytes += file.bytes;
        return file.rows;
    };
    const auto count = [&](const FileKind& kind, const fs::path& path, bool binary) {
        const auto file = count_file(kind, path, binary);
        if (!binary) csv_rows[path.string()] = file.rows;
        return file;
    };
    if (o.chart_bars) add(chart_bars, bars_alone(*o.chart_bars));
    else if (!o.chart.empty()) add(chart_bars, count(chart_file, o.chart, o.binary));
    // An auxiliary feed counts at least as many bars as the chart.
    const auto raised = [&](std::uint64_t rows) { return rows ? std::max(rows, counts[chart_bars]) : 0; };
    if (o.aux_bars) add(aux_bars, bars_alone(raised(*o.aux_bars)));
    else if (!o.aux_feed.empty()) {
        auto file = count(finer_file, o.aux_feed, false);
        file.rows = raised(file.rows);
        add(aux_bars, file);
    }
    if (!o.finer_feed.empty()) {
        constexpr FileKind second{"--aux-security-finer-feed: ", "security_feed_refused", "aux_feed_shape"};
        add(aux_bars, count(second, o.finer_feed, false));
    }
    // These files have their own rows, separate from the chart and the feeds of each symbol.
    if (!o.magnifier_chart.empty()) {
        constexpr FileKind daily{"--magnifier-chart: ", "chart_bars_unreadable", "io"};
        file_bytes += count(daily, o.magnifier_chart, false).bytes;
    }
    for (const auto& series : in.index.get("recorded").items) {
        const auto& name = series.get("file");
        if (name.kind == Value::Kind::String && !name.value.empty())
            file_bytes += count(index_file, fs::path(o.index).parent_path() / name.value, false).bytes;
    }

    const auto table = [&](Count kind, const Value& files) {
        std::uint64_t rows = 0;
        for (const auto& name : files.items) {
            ++counts[feeds];
            if (name.kind == Value::Kind::String && !name.value.empty()) {
                const auto path = fs::path(o.index).parent_path() / name.value;
                rows += add(kind, count(index_file, path, path.extension() == ".bin"));
            } else if (o.memory_plan) {
                // A plan takes a number of bars in place of a file. In a run the loader refuses it.
                if (!name.integral() || name.value.size() > 10 || name.integer() < 0 || name.integer() > INT32_MAX)
                    throw Failure("--symbol-feeds: a feed must be a file or a number of bars, got " + name.dump(),
                                  "symbol_feeds_refused", object({{"reason","feed_path_invalid"}}));
                rows += add(kind, bars_alone(static_cast<std::uint64_t>(name.integer())));
            }
        }
        return rows;
    };
    // Every feed of the index is loaded, also one the script never asks for.
    const auto& index = in.index.get("symbols").items;
    for (const auto& symbol : index) symbol_bars.push_back(table(feed_bars, symbol.get("feeds")));
    counts[symbols] = index.size();
    table(own_feed_bars, in.index.get("own_feeds"));
}
void BarFiles::add_warnings(const pf_memory_plan_v1& plan) {
    warning_text = plan.chart_bar_text_bytes;
    // The engine keeps the row and its text, and the list for the report is the text once more.
    warning_work = plan.chart_bar_row_bytes + (makes_no_file ? 0 : warning_text);
}
std::uint64_t BarFiles::chart_work(std::uint64_t series) const {
    return chart_work_bytes + series * series_work_bytes + warning_work;
}
std::uint64_t BarFiles::chart_report(std::uint64_t series) const {
    return chart_report_bytes + series * series_report_bytes + warning_text;
}
std::uint64_t BarFiles::work_bytes(std::uint64_t series) const {
    return sum({product(chart_work(series), counts[chart_bars]),
                product(feed_room_bytes, counts[feed_bars] + counts[own_feed_bars]),
                product(aux_room_bytes, counts[aux_bars])});
}
std::uint64_t BarFiles::work_limit(std::uint64_t series) const {
    return sum({small_files_bytes, work_bytes(series)});
}
std::uint64_t BarFiles::file_limit(std::uint64_t series) const {
    return sum({work_limit(series), product(chart_report(series), counts[chart_bars])});
}
std::uint64_t BarFiles::area(std::uint64_t series) const {
    return std::max(least_area_bytes, sum({work_limit(series), mib - 1}) / mib * mib);
}

ProcessMemory::ProcessMemory(const Options& o, const Inputs& in, const BarFiles& bar_files)
    : BarFiles(bar_files), limit_(o.process_limit), store_limit_(o.memory_limit), made_area_(o.area),
      container_limit_(o.container_limit), named_files_(size_of(o.so) + size_of(o.cpp)),
      limited_(o.limited()), contained_(o.contained()), recorded_(o.outputs), channel_(o.channel),
      jailed_(o.jailed), keeps_text_(o.keeps_text()) {
    const auto settings = o.inputs.dump().size() + o.overrides.dump().size();
    const auto now = mapped();
    const auto all = now.data + now.other, files = program_files();
    const auto held = all > files ? all - files : 0;
#ifdef PINEFORGE_TEST_PROGRAM
    diagnostic("start bytes " + std::to_string(held));
#endif
    // The texts read so far belong to the report's part.
    if (held > start_bytes + json_values * (size_of(o.index) + size_of(o.inventory) + settings))
        throw Failure("the program holds " + std::to_string(held) + " bytes when it starts, more than the " +
                      std::to_string(start_bytes) + " bytes that are counted for it", "harness_internal_error");
    parts_[program].fixed = files + start_bytes + stack_bytes;

    constexpr std::uint64_t row = sizeof(pf_bar_t), close = sizeof(int64_t);
    auto& bar = parts_[bars].each;
    bar[chart_bars] = row;
    bar[feed_bars] = row + close;
    bar[own_feed_bars] = 2 * row + close; // the engine keeps a copy
    // Beside an auxiliary feed the engine keeps the chart's rows once more. They
    // are counted with that feed, which has at least as many.
    bar[aux_bars] = 2 * row;

    // The tables every report has, and the settings and facts it repeats. For
    // each file its record and the rest of the pages its rows end in.
    const auto file = 16 * kib + 4 * static_cast<std::uint64_t>(::getpagesize());
    auto& rest = parts_[report];
    rest.fixed = mib + 2 * file + json_copies * (settings + std::max(facts_bytes, size_of(o.info)));
    rest.each[feeds] = file;
    rest.each[symbols] = json_copies * facts_bytes;
    // Only the named inputs have these rows. The chart and extra columns are copied
    // into the engine. A recorded series needs its times and values here.
    const auto indexed_rows = [&](const Value& name) -> std::uint64_t {
        if (o.memory_plan && name.integral()) return name.integer();
        return in.rows_of((fs::path(o.index).parent_path() / name.value).string());
    };
    auto& extra = parts_[bars].fixed;
    if (!o.magnifier_chart.empty()) {
        extra = product(2 * row, in.rows_of(o.magnifier_chart));
        rest.fixed += file;
    }
    if (!o.finer_feed.empty()) rest.fixed += file;
    for (const auto& series : in.index.get("recorded").items) {
        // The engine reads its copy from a file through a bounded page cache.
        const auto rows = indexed_rows(series.get("file"));
        extra = sum({extra, product(close + sizeof(double), rows),
                     rows ? detail::kFeedProjectionCacheBytes : 0});
        rest.fixed += file;
    }
    const auto& index = in.index.get("symbols");
    for (std::size_t i = 0; i < index.items.size(); ++i) {
        const auto facts = index.keys[i].size() + index.items[i].get("syminfo").dump().size();
        rest.fixed += json_copies * (std::max<std::uint64_t>(facts_bytes, facts) - facts_bytes);
        const auto& columns = index.items[i].get("extras");
        for (const auto& frame : columns.keys) {
            const auto n = columns.get(frame).items.size();
            const auto rows = indexed_rows(index.items[i].get("feeds").get(frame));
            extra = sum({extra, product(product(n, rows), 2 * sizeof(double))});
            rest.fixed = sum({rest.fixed, product(n, file)});
        }
    }

    // What loading a CSV file takes beyond its rows, one file after the other: a
    // piece of the text. A long line needs a longer piece, held twice while it
    // grows, and a cell in quotes is copied.
    parts_[reading].fixed = mib + 8 * longest_line;
    parts_[arena].each[area_bytes] = 1;
}

void ProcessMemory::add(const EngineMemory& asked) {
    parts_[report].fixed += json_copies * asked.text;
    series_ = asked.series;
    if (!asked.plans.empty()) add_warnings(asked.plans.back());
    if (recorded_) parts_[outputs].fixed = recorded_lists(series_, keeps_text_);
    if (keeps_text_) {
        // The rows of the bars and of the trades, with the last piece of both texts. The list
        // of the warnings does not wait here.
        parts_[report].fixed += 2 * Column::piece_bytes;
        parts_[report].each[chart_bars] = chart_report(series_) - warning_text;
    }
    // One piece of that list on its way out of the engine's file.
    if (makes_no_file && warning_text) parts_[report].fixed += Column::piece_bytes;
    // An area that the caller has made counts with its own size.
    if (made_area_ || jailed_) counts[area_bytes] = made_area_.value_or(area(series_));
    if (asked.plans.empty()) return;
    const auto none = engine_bytes(asked.plans[0]), far = engine_bytes(asked.plans[1]);
    const auto each = (engine_bytes(asked.plans[2]) - far) / EngineMemory::far;
    // The line lies on or above the engine's answer for every number of bars.
    parts_[engine].each[chart_bars] = each;
    parts_[engine].fixed = sum({std::max(none, far - each * EngineMemory::far), finer_feed_bytes});
    for (const auto& plan : asked.plans) {
        smallest_stores_ = std::max(smallest_stores_, plan.store_minimum_bytes);
        open_ |= plan.open_places;
    }
    plan_ = asked.plans.back();
    // The area of a run in its container counts below, where the container is shared out.
    if (contained_ && jailed_) counts[area_bytes] = area(series_);
    usual_container_ = container(files());
    if (container_limit_) share_container();
}

// First comes what no run can do without: the program's smallest number, the bar files and the
// small files, and what lies beside the program. When the rest is enough for all that a plan
// names, the program and the files both get that and half of what is left over. When it is not,
// both get half of the rest, and what one of them has more than its room goes to the other.
void ProcessMemory::share_container() {
    const auto all = sum({number(), container_share(), files()});
    // With what lifts the usual container to whole MiB, so that there both get their usual numbers.
    const auto taken = sum({container_share(), file_bytes, (mib - all % mib) % mib});
    const auto room = number() > minimum() ? number() - minimum() : 0;
    auto least = minimum(), trades = files() - file_bytes;
    if (jailed_) {
        // A closed run has its work files in the area, which is a part of its number.
        counts[area_bytes] = least_area_bytes;
        trades = least - minimum();
        least = minimum();
    }
    const auto left = *container_limit_ > taken ? *container_limit_ - taken : 0;
    const auto rest = left > least ? left - least : 0, planned = sum({room, trades});
    const auto program_gets = rest >= planned ? room + (rest - planned) / 2
                                              : std::min(room, rest - std::min(trades, rest / 2));
    const auto files_get = rest - program_gets;
    file_share_ = small_files_bytes;
    if (jailed_) {
        // The largest area, in whole MiB, that fits with its spare.
        auto& size = counts[area_bytes];
        size += (product(files_get, spare_divisor) / (spare_divisor + 1) / mib + 1) * mib;
        while (size > least_area_bytes && minimum() > least + files_get) size -= mib;
        named_area_ = size;
        size = made_area_.value_or(size);
        least = minimum();
        limit_ = left;
    } else {
        file_share_ += files_get;
        limit_ = left - files_get;
    }
    smallest_container_ = sum({taken, least, mib - 1}) / mib * mib;
}

std::uint64_t ProcessMemory::counted(const Part& part) const {
    std::uint64_t bytes = 0;
    for (std::size_t i = 0; i < counts.size(); ++i) bytes = sum({bytes, product(part.each[i], counts[i])});
    return bytes;
}
std::uint64_t ProcessMemory::counted() const {
    std::uint64_t bytes = 0;
    for (const auto& part : parts_) bytes = sum({bytes, counted(part)});
    return bytes;
}
// Raised until the number begins with whole MiB, so that the text of a setting
// seldom moves it.
std::uint64_t ProcessMemory::fixed() const {
    std::uint64_t bytes = 0;
    for (const auto& part : parts_) bytes = sum({bytes, part.fixed});
    bytes = sum({bytes, bytes / spare_divisor, spare_bytes});
    const auto over = (bytes + store_share()) % mib;
    return sum({bytes, over ? mib - over : 0});
}
std::uint64_t ProcessMemory::others() const {
    const auto n = counted();
    return sum({fixed(), n, n / spare_divisor});
}
std::uint64_t ProcessMemory::spare() const {
    auto bytes = others();
    for (const auto& part : parts_) bytes -= part.fixed + counted(part);
    return bytes;
}
std::uint64_t ProcessMemory::minimum() const { return sum({others(), smallest_stores_}); }
// What the number has above all the other parts.
std::uint64_t ProcessMemory::store_share() const {
    return sum({store_limit_.value_or(smallest_stores_ + store_room), script_room});
}
std::uint64_t ProcessMemory::number() const { return sum({others(), store_share()}); }
std::uint64_t ProcessMemory::container_share() const {
    return container_bytes + small_files_bytes + named_files_ + (channel_ ? channel_bytes : 0);
}
std::uint64_t ProcessMemory::files() const {
    // A jailed run has its work files in the area, and the text of the report in memory or,
    // for the list of the warnings, in the area too.
    if (jailed_) return file_bytes;
    return sum({file_bytes, work_bytes(series_), product(chart_report(series_), counts[chart_bars])});
}
std::uint64_t ProcessMemory::container(std::uint64_t in_memory) const {
    return sum({number(), container_share(), in_memory, mib - 1}) / mib * mib;
}
std::uint64_t ProcessMemory::stores() const {
    if (!plan_) return 0;
    const auto above = limit() > minimum() ? limit() - minimum() : 0;
    // The script keeps half of it, and no more than its room.
    const auto kept = std::min(above - above / 2, script_room);
    // The engine names the total that is set, or the sum of its usual sizes.
    return std::min(smallest_stores_ + above - kept, plan_->store_bytes);
}

string ProcessMemory::open_places() const {
    string text;
    for (std::size_t bit = 0; bit < 32; ++bit) {
        if (!(open_ >> bit & 1)) continue;
        const auto* words = bit < std::size(open_words) ? open_words[bit] : nullptr;
        text += (text.empty() ? "" : ", ") + (words ? string(words) : "bit " + std::to_string(bit));
    }
    return text;
}

Value ProcessMemory::document() const {
    // Without the engine's part there is no sum either.
    const auto known = [&](std::uint64_t n) { return plan_ ? Value(n) : Value{}; };
    auto doc = object({{"program_name","pineforge-run"}});
    for (std::size_t i = 0; i < parts_.size(); ++i) {
        const auto bytes = parts_[i].fixed + counted(parts_[i]);
        doc[part_words[i]] = i == engine ? known(bytes) : Value(bytes);
    }
    doc["spare"] = spare();
    doc["stores"] = known(stores());
    doc["minimum_bytes"] = known(minimum());
    doc["total_bytes"] = known(number());
    doc["files_bytes"] = files();
    // For a machine where all these files lie in memory, and for one with a disk. A
    // jailed run writes nothing to a disk, so both numbers are the same.
    doc["container_bytes"] = known(usual_container_);
    doc["container_disk_bytes"] = known(jailed_ ? usual_container_ : container(0));
    if (jailed_) doc["scratch_area_bytes"] = named_area_ ? named_area_ : area(series_);
    // What a container of this size leaves to the program and to its files.
    if (contained_) {
        doc["container_memory_limit"] = container_limit_ ? Value(*container_limit_) : Value{};
        if (!jailed_) doc["work_file_limit"] = knows_limit() ? Value(file_share_) : Value{};
    }
    if (limited_) doc["process_memory_limit"] = knows_limit() ? Value(limit()) : Value{};
    if (!plan_) {
        doc["open"] = Value{};
        doc["formula"] = Value{};
        return doc;
    }
    doc["open"] = open_ ? object({{"engine",open_places()}}) : object();
    doc["engine_parts"] = object({{"fixed",plan_->fixed_bytes},{"feeds",plan_->feed_bytes},
        {"requests",plan_->request_bytes},{"position",plan_->position_bytes},{"orders",plan_->order_bytes},
        {"script",plan_->script_bytes},{"lists",plan_->list_bytes},
        {"smallest_stores",plan_->store_minimum_bytes},
        {"open_places",open_}});
    // number = fixed_bytes + n + n / spare_divisor, where n adds up every count with its bytes.
    // files = bar_file_bytes for each bar, or the real size of the files, and for each bar what
    // the run leaves in files. Both numbers of a container begin with container_fixed_bytes in
    // place of fixed_bytes and are raised to whole MiB. The first one has the files on top.
    // work files = work_file_fixed_bytes and the work and room bytes of each bar. A jailed run
    // has them in its area: scratch_area_least_bytes, or the work files raised to whole MiB when
    // that is more. Its n has the area on top, and the text of the report is in chart_bar_bytes,
    // without the list of the warnings. Both its numbers of a container have only the bar files
    // on top.
    const auto each = [&](Count kind) {
        std::uint64_t bytes = 0;
        for (const auto& part : parts_) bytes += part.each[kind];
        return bytes;
    };
    const auto first = sum({fixed(), store_share()});
    auto& formula = doc["formula"];
    formula = object({{"version",1},{"fixed_bytes",first},
        {"container_fixed_bytes",sum({first, container_share()})},{"bar_file_bytes",bar_file_bytes},
        {"work_file_fixed_bytes",small_files_bytes}});
    if (jailed_) formula["scratch_area_least_bytes"] = least_area_bytes;
    const std::pair<const char*, std::uint64_t> factors[] = {
        {"chart_bar_work_bytes",chart_work(series_)},{"chart_bar_report_bytes",chart_report(series_)},
        {"feed_bar_room_bytes",feed_room_bytes},{"aux_bar_room_bytes",aux_room_bytes},
        {"chart_bar_bytes",each(chart_bars)},{"feed_bar_bytes",each(feed_bars)},
        {"own_feed_bar_bytes",each(own_feed_bars)},{"aux_bar_bytes",each(aux_bars)},
        {"symbol_bytes",each(symbols)},{"feed_bytes",each(feeds)},{"spare_divisor",spare_divisor}};
    for (const auto& [name, bytes] : factors) formula[name] = bytes;
    return doc;
}
string ProcessMemory::parts(std::uint64_t stores) const {
    string text;
    for (std::size_t i = 0; i < parts_.size(); ++i)
        text += string(part_words[i]) + " " + std::to_string(parts_[i].fixed + counted(parts_[i])) + ", ";
    return text + "spare " + std::to_string(spare()) + ", stores " + std::to_string(stores);
}
string ProcessMemory::advice() const {
    return (contained_ ? "; give the run a larger container" : "; raise --process-memory-limit") +
        (open_ ? "; not counted in full: " + open_places() : string());
}

void ProcessMemory::admit() const {
    if (contained_) {
        if (*container_limit_ >= smallest_container_) return;
        throw Failure("the container has " + in_mib(*container_limit_) + ", and this run needs at least " +
                      in_mib(smallest_container_) + ": " + parts(smallest_stores_) + ", bar files " +
                      std::to_string(file_bytes) + ", small files " + std::to_string(small_files_bytes) +
                      ", beside the program " + std::to_string(container_share() - small_files_bytes) +
                      "; a container of " + in_mib(std::max(usual_container_, smallest_container_)) +
                      " has room for a closed trade on every bar" + advice(), "setting_rejected",
                      object({{"input","container_memory_limit"},{"reason","value_below_minimum"},
                              {"minimum_bytes",std::to_string(smallest_container_)}}));
    }
    if (limit() >= minimum()) return;
    const auto smallest = std::to_string(minimum());
    throw Failure("the process memory limit of " + std::to_string(limit()) + " bytes is below the " + smallest +
                  " bytes that this run needs: " + parts(smallest_stores_) + advice(), "setting_rejected",
                  object({{"input","process_memory_limit"},{"reason","value_below_minimum"},{"minimum_bytes",smallest}}));
}

void ProcessMemory::hold(int output) {
    lower(RLIMIT_STACK, stack_bytes);
    // The system counts data only, so everything else is taken off first. It
    // reads a limit of 0 as no limit.
    const auto taken = sum({mapped().other, stack_bytes, reserve, counts[area_bytes]});
    former_data_limit_ = lower(RLIMIT_DATA, limit() > taken ? limit() - taken : 1);
    last_word = {output, object({{"engine","pineforge"},{"error",exhausted()},
                                 {"code","out_of_memory"},{"args",object()}}).dump() + "\n",
                 std::set_terminate(write_last_word)};
    held_ = true;
}
string ProcessMemory::exhausted() const {
    return "the run needed more memory than its " +
        (contained_ ? "share of " + in_mib(limit()) + " in a container of " + in_mib(*container_limit_)
                    : "process memory limit of " + std::to_string(limit()) + " bytes") +
        ", which was divided into " + parts(stores()) + advice();
}
Failure ProcessMemory::failure() const {
    struct rlimit data{};
    if (!::getrlimit(RLIMIT_DATA, &data)) {
        data.rlim_cur = std::min<std::uint64_t>(former_data_limit_, data.rlim_cur + reserve);
        ::setrlimit(RLIMIT_DATA, &data);
    }
    return Failure(exhausted(), "out_of_memory");
}
string ProcessMemory::area_advice() const {
    return "; for these files --memory-plan names an area of scratch_area_bytes: " +
        (contained_ ? std::to_string(named_area_) + " in a container of " + in_mib(*container_limit_) +
                          ": give the run a larger container"
                    : std::to_string(area(series_)));
}
string ProcessMemory::share_advice(string told) const {
    // Nobody has set this option here.
    constexpr string_view option = "; raise --work-file-limit";
    if (const auto at = told.find(option); at != told.npos) told.erase(at, option.size());
    const auto container = in_mib(*container_limit_), share = in_mib(file_share_);
    return told + (jailed_ ? "; in a container of " + container + " a closed run has only " + share +
                                 " for files outside its area: send its report into a pipe"
                           : "; their share of a container of " + container + " is " + share +
                                 ": give the run a larger container");
}

void steady_allocator() {
#ifdef __GLIBC__
    ::mallopt(M_ARENA_MAX, 1);
    ::mallopt(M_MMAP_THRESHOLD, 128 * 1024);
    ::mallopt(M_TRIM_THRESHOLD, 128 * 1024);
#endif
}

string file_sha(const string& path) {
    std::ifstream in(path, std::ios::binary);
    check(in.good(), "cannot read " + path);
    Sha256 hash;
    std::array<char, 64 * kib> piece;
    while (in.read(piece.data(), piece.size()) || in.gcount())
        hash.update({piece.data(), static_cast<std::size_t>(in.gcount())});
    check(in.eof() && !in.bad(), "read failed: " + path);
    return hash.hex_digest();
}
} // namespace pineforge::batch
