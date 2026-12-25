// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"
#include "stored_pipe.hpp"
#include "trade_text_writer.hpp"
#include <pineforge/detail/heap_files.hpp>
#include <pineforge/detail/waiting_pages.hpp>
#include <pineforge/detail/work_files.hpp>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <new>
#include <poll.h>
#include <set>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace pineforge::batch {
namespace {
// A block counts with its first byte.
std::uint64_t blocks(std::uint64_t bytes) { return (bytes + 4095) / 4096 * 4096; }
// All files of a run share one limit. The strategy library counts only those that it opens, so
// the program adds up all of them before it writes on into a file of its own.
struct WorkFiles {
    // The sum is taken again before more than this could have been added to it.
    static constexpr std::uint64_t step = 15 * 64 * 1024;
    std::optional<std::uint64_t> limit;
    std::set<std::pair<dev_t, ino_t>> callers; // open before the run
    std::array<string, 4> sinks;               // with a name: primary and replay sink, trade text, trade totals
    std::uint64_t unseen = step, peak = 0;

    static void each_open(const std::function<void(const struct stat&)>& take) {
        pineforge::detail::HeapFiles::prepare(64 * 1024); // opendir asks malloc by itself
        const std::unique_ptr<DIR, void (*)(DIR*)> list(::opendir("/dev/fd"), [](DIR* open) { ::closedir(open); });
        check(bool(list), "cannot list the open files");
        constexpr string_view work_file = pineforge::detail::memory_file_name;
        while (const auto* entry = ::readdir(list.get())) {
            // What the library keeps in a file in memory counts as memory, unless it is a work file.
            std::array<char, 64> name{};
            const auto length = ::readlinkat(::dirfd(list.get()), entry->d_name, name.data(), name.size());
            const string_view target(name.data(), length < 0 ? 0 : static_cast<std::size_t>(length));
            if (target.substr(0, 7) == "/memfd:" && target.substr(7, work_file.size()) != work_file) continue;
            struct stat file{};
            if (!::fstat(std::atoi(entry->d_name), &file) && S_ISREG(file.st_mode)) take(file);
        }
    }
    void note_callers() {
        each_open([this](const struct stat& file) { callers.emplace(file.st_dev, file.st_ino); });
    }
    // The bytes in use of all files of the run that stand now.
    std::uint64_t standing() {
        // What still waits in a buffer is in no file yet.
        check(!std::fflush(nullptr), "report column write failed");
        std::uint64_t used = 0;
        for (const auto& path : sinks) {
            struct stat file{};
            if (!::stat(path.c_str(), &file)) used += file.st_blocks * 512;
        }
        auto seen = callers;
        each_open([&](const struct stat& file) {
            if (!file.st_nlink && seen.emplace(file.st_dev, file.st_ino).second) used += file.st_blocks * 512;
        });
        return used;
    }
    void admit(std::uint64_t blocks, std::size_t requested, const char* artifact = "json",
               const char* stage = "assembly") {
        if (unseen + blocks > step) look(requested, 0, artifact, stage);
        unseen += blocks;
    }
    // `used` comes with what counts beside the files that are found here.
    void look(std::uint64_t requested, std::uint64_t used = 0, const char* artifact = "json",
              const char* stage = "assembly") {
        used += standing();
        peak = std::max(peak, used);
        if (used > *limit)
            throw Failure("the run's work files need more than their limit of " + std::to_string(*limit) +
                          " bytes; raise --work-file-limit", "run_resource_quota_exceeded",
                          object({{"artifact",artifact},{"limit",*limit},{"peak",peak},{"requested",requested},
                                  {"resource","scratch_bytes"},{"stage",stage},{"used",used}}));
        unseen = 0;
    }
} work_files;
// The bars that came through pipes, by the paths of the pipes.
struct KeptPipe {
    runner::StoredPipe file;
    std::exception_ptr lost; // why the file doesn't have all of them
};
std::map<string, KeptPipe> pipes;
// What goes into a file lies in memory until the disk has it, and in a container with a limit that counts.
// There the bytes leave this buffer now and then, and the one who counts such pages sends them to the disk
// in time. False, with the system's number, when one of them is lost.
bool count_pages(std::FILE* file, std::uint64_t& uncounted, std::uint64_t bytes) {
    constexpr std::uint64_t piece = 64 * 1024;
    if (!pineforge::detail::WaitingPages::of_container() || (uncounted += bytes) < piece) return true;
    if (std::fflush(file)) return false;
    errno = pineforge::detail::pages_written(::fileno(file), std::exchange(uncounted, 0));
    return !errno;
}
// An extreme over a missing value, or over a sum too large for a double, is missing.
double extreme(double a, double b, double chosen) {
    return std::isfinite(a) && std::isfinite(b) ? chosen : std::numeric_limits<double>::quiet_NaN();
}
int temporary(const string& dir, string& path) {
    int fd;
    if (dir == open_files) {
        fd = pineforge::detail::open_memory_file();
        path = dir + "/" + std::to_string(fd);
    } else {
        path = dir + "/pineforge-batch-XXXXXX";
        fd = ::mkstemp(path.data());
    }
    if (fd < 0) throw Failure("report sink open failed", "report_sink_failed", object({{"reason","sink_io"}}));
    return fd;
}
// A file for rows that are read again under its path. It has no name, in memory or on a disk: whoever
// opens the path of the descriptor in this program gets the file. It is gone with the program, however
// that ends, so the library doesn't wait until the rows have reached the disk. Where a descriptor can't
// be opened again the file keeps its name. Then the answer is -1.
int nameless_file(const string& dir, string& path) {
    const int fd = temporary(dir, path);
    if (dir == open_files) return fd;
#ifdef PINEFORGE_TEST_PROGRAM
    // A test that reads the trace looks for the file under its name.
    if (std::getenv("PF_BATCH_DIAGNOSTIC_FD")) {
        ::close(fd);
        return -1;
    }
#endif
    const string open_path = "/dev/fd/" + std::to_string(fd);
    const int again = ::open(open_path.c_str(), O_RDWR | O_CLOEXEC);
    struct stat ours{}, found{};
    const bool same = again >= 0 && !::fstat(fd, &ours) && !::fstat(again, &found) &&
                      ours.st_dev == found.st_dev && ours.st_ino == found.st_ino &&
                      !::fcntl(fd, F_SETFD, FD_CLOEXEC) && !::unlink(path.c_str());
    if (again >= 0) ::close(again);
    if (!same) {
        ::close(fd);
        return -1;
    }
    path = open_path;
    return fd;
}
// The words of the library for its part of a sink.
[[noreturn]] void sink_failure(const char* what, int number) {
    throw Failure(string("report sink ") + what + ": " + std::generic_category().message(number),
                  "report_sink_failed",
                  object({{"reason",number == EPIPE || number == ECONNRESET ? "sink_peer_closed" : "sink_io"}}));
}
// The lowest byte first.
void number(string& out, std::uint64_t value, int bytes) {
    for (; bytes; --bytes, value >>= 8) out += static_cast<char>(value & 255);
}
// What begins a block of a result file that has no columns.
constexpr int block_head = 48;
string block(string_view kind, std::uint64_t content) {
    string head = "PFRESULT";
    number(head, 1, 4); // version 1, no flags
    number(head, block_head, 4);
    number(head, block_head + content, 8);
    number(head, 1, 8); // rows
    head += kind;
    head.resize(block_head, '\0');
    return head;
}
// What a result file gets behind an end block. The next check sum covers that block's own one too.
class NextPart {
    int fd_;
    bool file_; // else a stream, whose bytes wait in no page
    report_sink::Sha256 hash_;
    void write(string_view bytes) {
        while (!bytes.empty()) {
            const auto written = ::write(fd_, bytes.data(), bytes.size());
            if (written > 0) {
                const auto size = static_cast<std::size_t>(written);
                if (const int lost = file_ ? pineforge::detail::pages_written(fd_, size) : 0)
                    sink_failure("write failed", lost);
                bytes.remove_prefix(size);
                continue;
            }
            const int error = written ? errno : EIO;
            if (error == EAGAIN || error == EWOULDBLOCK) {
                pollfd ready{fd_, POLLOUT, 0};
                ::poll(&ready, 1, -1); // the next write says what is wrong
            } else if (error != EINTR) sink_failure("write failed", error);
        }
    }
public:
    NextPart(int fd, const string& sum) : fd_(fd), file_(is_file(fd)) {
        string raw;
        for (std::size_t i = 0; i < sum.size(); i += 2)
            raw += static_cast<char>(std::stoi(sum.substr(i, 2), nullptr, 16));
        hash_.update(raw);
    }
    void add(string_view bytes) {
        hash_.update(bytes);
        write(bytes);
    }
    void add_sum() {
        const auto sum = hash_.digest();
        write({reinterpret_cast<const char*>(sum.data()), sum.size()});
    }
};
}

void limit_own_files(std::uint64_t bytes) {
    if (!work_files.limit) work_files.note_callers();
    work_files.limit = bytes;
}
void note_open_files() { work_files.note_callers(); }
std::uint64_t own_files() { return work_files.standing(); }
void admit_report(int fd, std::uint64_t bytes) {
    struct stat file{};
    if (::fstat(fd, &file) || !S_ISREG(file.st_mode)) return;
    work_files.look(bytes, file.st_blocks * 512 + blocks(bytes), "stdout", "publication");
}
bool keep_pipe(const string& path, const string& folder, std::optional<std::uint64_t> limit) {
    const auto name = as_pathlib(path);
    if (pipes.count(name)) return true;
    if (limit) limit_own_files(*limit); // before there is the file, which counts in it
    auto& kept = pipes[name];
    if (!kept.file.open_in(folder)) {
        pipes.erase(name);
        return false;
    }
    const auto unreadable = [&](const string& why) { return FeedInputError(name + ": " + why, "feed_unreadable"); };
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in) throw unreadable(std::strerror(errno));
        std::array<char, 64 * 1024> piece;
        while (in.read(piece.data(), piece.size()) || in.gcount()) {
            const string_view bytes(piece.data(), static_cast<std::size_t>(in.gcount()));
            if (work_files.limit) work_files.admit(blocks(bytes.size()), bytes.size(), "spool", "admission");
            if (const int error = kept.file.write(bytes))
                throw unreadable("its bars can't be kept in a file in " + folder + ": " + std::strerror(error));
        }
        if (in.bad()) throw unreadable(std::strerror(errno));
    } catch (const std::exception&) {
        kept.lost = std::current_exception();
    }
    return true;
}
string bars_at(const string& path) {
    const auto kept = pipes.empty() ? pipes.end() : pipes.find(as_pathlib(path));
    if (kept == pipes.end()) return path;
    if (kept->second.lost) std::rethrow_exception(kept->second.lost);
    return kept->second.file.path();
}
void drop_pipes() {
    for (const auto& [name, kept] : pipes) {
        struct stat file{};
        // A later file of the run can get the number of this one, and that one counts.
        if (!::stat(kept.file.path().c_str(), &file))
            work_files.callers.erase(std::pair<dev_t, ino_t>(file.st_dev, file.st_ino));
    }
    pipes.clear();
}

Column::Column(const string& dir) {
    if (dir.empty()) return;
    string path;
    const int fd = temporary(dir, path);
    if (dir != open_files) ::unlink(path.c_str());
    pineforge::detail::HeapFiles::prepare(64 * 1024); // fdopen asks malloc by itself
    file_.reset(::fdopen(fd, "w+b"));
    if (!file_) {
        const bool memory = errno == ENOMEM;
        ::close(fd);
        if (memory) throw std::bad_alloc();
        throw std::runtime_error("cannot open report column");
    }
}
void Column::append(string_view row) {
    if (again_) {
        bytes_ += row.size() + 1;
        ++size;
        return;
    }
    if (!file_) {
        const auto length = row.size() + 1;
        if (pieces_.empty() || pieces_.back().capacity() - pieces_.back().size() < length) {
            // The first pieces are small: a report can have many short lists.
            const auto next = pieces_.empty() ? std::size_t{1024}
                                              : std::min(piece_bytes, 2 * pieces_.back().capacity());
            string piece;
            piece.reserve(std::max(next, length));
            pieces_.push_back(std::move(piece));
        }
        auto& piece = pieces_.back();
        if (size++) piece += ',';
        piece += row;
        return;
    }
    auto f = file_.get();
    const auto length = row.size() + 1;
    if (work_files.limit) work_files.admit(blocks(bytes_ + length) - blocks(bytes_), length);
    bytes_ += length;
    if (std::fwrite(row.data(), 1, row.size(), f) != row.size() || std::fputc('\n', f) == EOF ||
        !count_pages(f, uncounted_, length))
        throw std::runtime_error("report column write failed");
    ++size;
}
void Column::append_rows(string_view rows, std::size_t count) {
    if (!file_ || work_files.limit) {
        // Each row counts by itself: a number, or an object without another one in it.
        while (!rows.empty()) {
            const auto length = rows[0] == '{' ? rows.find('}') + 1 : rows.find(',');
            append(rows.substr(0, length));
            rows.remove_prefix(length + 1);
        }
        return;
    }
    if (std::fwrite(rows.data(), 1, rows.size(), file_.get()) != rows.size() ||
        !count_pages(file_.get(), uncounted_, rows.size()))
        throw std::runtime_error("report column write failed");
    bytes_ += rows.size();
    size += count;
}
void Column::rewind() {
    if (!file_) return;
    check(!std::fflush(file_.get()) && !std::fseek(file_.get(), 0, SEEK_SET), "column rewind failed");
}
Value Column::read() {
    char* line = nullptr;
    std::size_t capacity = 0;
    auto n = ::getline(&line, &capacity, file_.get());
    std::unique_ptr<char, decltype(&std::free)> owner(line, &std::free);
    check(n > 0 && line[n-1] == '\n', "incomplete replay column");
    return parse({line, static_cast<std::size_t>(n-1)}, true);
}
void Column::publish(const Write& write) {
    if (again_) {
        string piece;
        std::size_t rows = 0;
        again_([&](string_view row) {
            if (rows++) piece += ',';
            piece += row;
            if (piece.size() < piece_bytes) return;
            write(piece);
            piece.clear();
        });
        check(rows == size, "column read failed");
        write(piece);
        return;
    }
    if (!file_) {
        for (const auto& piece : pieces_) write(piece);
        return;
    }
    rewind();
    // Replace only the inter-record separators, withhold the final LF or comma.
    std::array<char, 65536> data;
    bool pending = false;
    while (auto n = std::fread(data.data(), 1, data.size(), file_.get())) {
        if (pending) write(",");
        pending = data[n-1] == '\n' || data[n-1] == ',';
        if (pending) --n;
        // Rows that came as a block have their commas already: then one look finds nothing.
        const char* const end = data.data()+n;
        char* at = data.data();
        while ((at = static_cast<char*>(std::memchr(at, '\n', static_cast<std::size_t>(end-at))))) *at++ = ',';
        write({data.data(),n});
    }
    check(!std::ferror(file_.get()) && (size == 0 || pending), "column read failed");
}
std::uint64_t Column::published() const {
    if (file_ || again_) return size ? bytes_ - 1 : 0; // nothing stands behind the last row
    std::uint64_t bytes = 0;
    for (const auto& piece : pieces_) bytes += piece.size();
    return bytes;
}
std::uint64_t Report::bytes() const {
    std::uint64_t total = start.size() - warnings.size() + end.size();
    for (const auto& list : warnings) total += list.published();
    if (!middle.empty()) total += trades.published() + middle.size() + equity.published();
    for (const auto& [list, after] : lists) total += list.published() + after.size();
    return total;
}
void Report::publish(const Write& write) {
    string_view rest = start;
    for (auto& list : warnings) {
        const auto place = rest.find('\n');
        write(rest.substr(0, place));
        list.publish(write);
        rest.remove_prefix(place + 1);
    }
    write(rest);
    if (!middle.empty()) {
        trades.publish(write);
        write(middle);
        equity.publish(write);
    }
    write(end);
    for (auto& [list, after] : lists) {
        list.publish(write);
        write(after);
    }
}

SinkWriter::~SinkWriter() {
    if (fd >= 0) ::close(fd);
}
void SinkWriter::finish() {
    const auto owned = std::exchange(fd,-1);
    if (owned >= 0 && ::close(owned) && errno != EBADF)
        throw Failure("report sink fd close failed","report_sink_failed",object({{"reason","sink_io"}}));
}
Capture::~Capture() {
#ifdef PINEFORGE_TEST_PROGRAM
    // The differential harness owns the diagnostic directory. Link before
    // normal cleanup so it can retain a zero-length file as evidence too.
    if (std::getenv("PF_BATCH_DIAGNOSTIC_FD")) {
        const auto* scratch = std::getenv("TMPDIR");
        if (scratch && *scratch) {
            if (own_primary) ::link(primary.c_str(), (string(scratch)+"/../primary.ndjson").c_str());
            if (own_companion) ::link(companion.c_str(), (string(scratch)+"/../replay.ndjson").c_str());
        }
    }
#endif
    if (own_primary) ::unlink(primary.c_str());
    if (own_companion) ::unlink(companion.c_str());
    for (const int fd : nameless)
        if (fd >= 0) ::close(fd);
}
// Whether the library refuses this sink. For a result file it gets the larger descriptor, and a
// library that takes only this one was compiled before there was such a file.
template<class Blocks, class Sink, class Set>
static bool refused(Set set, pf_strategy_t state, const Sink& lines, const Options& o, const string& origin) {
    if (!o.blocks) return set(state, &lines) != 0;
    Blocks blocks{lines, origin.c_str(), 1, 0};
    blocks.sink.struct_size = sizeof blocks;
    blocks.sink.version = 2;
    if (!set(state, &blocks.sink)) return false;
    if (!set(state, &lines))
        throw Failure("the strategy library only knows the text form of a report sink; compile it again with this "
                      "engine to use --report-sink-format 2",
                      "strategy_library_incompatible",object({{"reason","abi_mismatch"}}));
    return true;
}
void Capture::configure(const Options& o, const Library& lib, pf_strategy_t state, bool body,
                        const string& origin) {
    auto version = PF_BATCH_OPTION(lib, pf_report_sink_version);
    auto set = PF_BATCH_OPTION(lib, strategy_set_report_sink_v1);
    auto get = PF_BATCH_OPTION(lib, strategy_report_sink_receipt_v1);
#ifdef PINEFORGE_TEST_PROGRAM
    // Differential tests also exercise the resident ABI, like the Python
    // ArrayLibrary wrapper. Named sinks always require the real sink API.
    if (o.sink.empty() && env("PF_BATCH_TEST_ARRAY") == "1") {
        version = nullptr;
        set = nullptr;
        get = nullptr;
    }
#endif
    // A sink lets the engine drop the trades that it has sent there. The names for --trade-text are
    // read when the run is over, so that run has no sink.
    if (o.sink_fd >= 0) {
        auto send = PF_BATCH_OPTION(lib,strategy_set_report_sink_fd_v1);
        if (!version || !send || !get || !PF_BATCH_OPTION(lib,strategy_report_sink_summary_v1) ||
            !PF_BATCH_OPTION(lib,strategy_report_sink_diagnostics_v1))
            throw Failure("the strategy library has no fd report sink API",
                          "strategy_library_incompatible",object({{"reason","symbol_missing"}}));
        if (version() != 1)
            throw Failure("the strategy library has an incompatible report sink ABI","engine_invariant");
        writer = o.private_writer ? o.private_writer : std::make_shared<SinkWriter>(o.sink_fd);
        const pf_report_sink_fd_v1 descriptor{sizeof descriptor,1,writer->fd,o.identity.c_str()};
        if (refused<pf_report_sink_fd_blocks_v1>(send,state,descriptor,o,origin)) {
            check_engine_status(lib,state);
            throw Failure("report sink fd setup failed","report_sink_failed",object({{"reason","sink_io"}}));
        }
    } else if (!o.jailed && o.metrics.empty() && o.trade_text.empty() && (version || set || get)) {
        check(version && set && get && version() == 1, "incompatible report sink ABI");
        if (o.supervised)
            throw Failure("the supervised internal sink handoff is unavailable",
                          "run_isolation_unavailable",object({{"reason","descriptor"}}));
        if (body && !o.sink.empty()) primary = o.sink;
        else {
            nameless[0] = nameless_file(o.directory, primary);
            own_primary = nameless[0] < 0;
        }
        const pf_report_sink_v1 sink{sizeof(pf_report_sink_v1), 1, primary.c_str(),
                                     o.identity.c_str(), o.directory.c_str()};
        check(!refused<pf_report_sink_blocks_v1>(set, state, sink, o, origin),
              "the fresh strategy refused its report sink");
    } else if (!o.sink.empty()) throw Unsupported("report sink API");
    if (body && o.replay) {
        if (o.jailed)
            throw Failure("the jailed profile does not admit replay companion paths","run_request_invalid",
                          object({{"option","arguments"}}));
        if ((writer || !o.sink.empty()) && o.replay_path.empty())
            throw Failure("a named or fd primary requires --report-replay-sink PATH for exact replay",
                          "run_request_invalid",object({{"option","arguments"}}));
        if (o.replay_path.empty()) {
            nameless[1] = nameless_file(o.directory, companion);
            own_companion = nameless[1] < 0;
        } else companion = std::filesystem::absolute(o.replay_path).string();
        // A file without a name is no other one.
        if (!primary.empty() && nameless[0] < 0) {
            namespace fs = std::filesystem;
            check(fs::weakly_canonical(fs::absolute(primary)) != fs::weakly_canonical(companion) &&
                  !(fs::exists(primary) && fs::exists(companion) && fs::equivalent(primary,companion)),
                  "primary and replay sinks must be separate files");
        }
        check(!PF_BATCH_API(lib, strategy_set_report_replay_v1)(state, companion.c_str(), o.identity.c_str()),
              "the fresh strategy refused report replay");
    }
    if (body && !o.totals.empty()) {
        const auto refused = [](const string& message) {
            return Failure(message, "run_request_invalid", object({{"option","arguments"}}));
        };
        const int fd = ::open(o.totals.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        const int number = errno;
        if (fd < 0) throw refused("--trade-totals: " + o.totals + ": " + std::strerror(number));
        totals = std::make_unique<SinkWriter>(fd);
        if (const int status = PF_BATCH_API(lib, strategy_set_trade_totals_fd_v1)(state, fd))
            throw refused("engine rejected trade totals file (status " + std::to_string(status) + ")");
    }
    // Those without a name are found among the open files.
    work_files.sinks = {nameless[0] < 0 ? primary : string(), nameless[1] < 0 ? companion : string(), o.trade_text,
                        totals ? o.totals : string()};
}
void Capture::check_totals(const pf_report_t& report) const {
    if (!totals) return;
    struct stat file{};
    check(!::fstat(totals->fd, &file), "cannot read the size of the trade totals file");
    // The engine writes one record of 16 bytes for each trade of the report.
    const auto expected = 16 * static_cast<int64_t>(report.total_trades);
    if (file.st_size != expected)
        throw Failure("trade totals file has " + std::to_string(file.st_size) + " bytes, expected "
                      + std::to_string(expected), "engine_invariant");
}

namespace {
// The trades of the report, each with the names that its library shows.
class FinishedTrades {
    const Run& run_;
    const std::array<decltype(&strategy_closed_trade_entry_id), 4> texts_; // in the order of TradeTextV1
    const decltype(&strategy_closed_trade_entry_incarnation) incarnation_;
    mutable string_view text_; // the library keeps it until the run is freed
public:
    explicit FinishedTrades(const Run& run)
        : run_(run), texts_{PF_BATCH_API(run.lib, strategy_closed_trade_entry_id),
                            PF_BATCH_API(run.lib, strategy_closed_trade_entry_comment),
                            PF_BATCH_API(run.lib, strategy_closed_trade_exit_id),
                            PF_BATCH_API(run.lib, strategy_closed_trade_exit_comment)},
          incarnation_(PF_BATCH_API(run.lib, strategy_closed_trade_entry_incarnation)) {}
    std::uint64_t size() const { return static_cast<std::uint64_t>(run_.report.trades_len); }
    report::TradeRowV1 at(std::uint64_t row) const {
        report::TradeRowV1 trade;
        trade.entry_incarnation = incarnation_(run_.state, static_cast<int>(row));
        return trade;
    }
    std::uint64_t text_size(std::uint64_t row, report::TradeTextV1 field) const {
        const char* text = texts_.at(static_cast<std::size_t>(field))(run_.state, static_cast<int>(row));
        if (!text) throw std::runtime_error("the library has no names for trade " + std::to_string(row + 1));
        text_ = text;
        return text_.size();
    }
    std::size_t read_text(std::uint64_t, report::TradeTextV1, std::uint64_t from, char* out, std::size_t room) const {
        return text_.copy(out, room, static_cast<std::size_t>(from));
    }
};
}
void write_trade_text(const Options& o, const Run& run) {
    const auto failed = [&] {
        return Failure("cannot write " + o.trade_text + ": " + std::strerror(errno), "report_sink_failed",
                       object({{"reason","sink_io"}}));
    };
    const int fd = ::open(o.trade_text.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) throw failed();
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file(::fdopen(fd, "wb"), &std::fclose);
    check(bool(file), "cannot open the file of --trade-text");
    std::uint64_t uncounted = 0;
    report::write_trade_text_companion_to([&](string_view bytes) {
        if (work_files.limit) work_files.admit(bytes.size(), bytes.size());
        if (std::fwrite(bytes.data(), 1, bytes.size(), file.get()) != bytes.size() ||
            !count_pages(file.get(), uncounted, bytes.size())) throw failed();
    }, o.identity, FinishedTrades(run), 4096);
    if (std::fclose(file.release())) throw failed();
}
void Capture::finish(Report& report) {
    auto sink = writer;
    int64_t before = -1; // the length of a file
    if (!sink) {
        const int fd = ::open(primary.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
        if (fd < 0) sink_failure("open failed", errno);
        sink = std::make_shared<SinkWriter>(fd);
        struct stat file{};
        if (::fstat(fd, &file)) sink_failure("stat failed", errno);
        before = file.st_size;
    }
    const auto& counts = report.sink.at("counts");
    string tables;
    number(tables, 0, 4); // nothing follows
    number(tables, counts.keys.size(), 4);
    for (std::size_t i = 0; i < counts.keys.size(); ++i) {
        tables += counts.keys[i];
        tables.append(8 - counts.keys[i].size(), '\0');
        number(tables, counts.items[i].integer(), 8);
    }
    const auto size = report.bytes();
    const auto last = block("end", tables.size() + 32) + tables;
    try {
        if (before >= 0 && work_files.limit) {
            const auto length = block_head + size + last.size() + 32;
            work_files.look(length, blocks(before + length) - blocks(before), "sink");
        }
        NextPart part(sink->fd, report.sink.at("sha256").value);
        part.add(block("report", size));
        std::uint64_t written = 0;
        report.publish([&](string_view bytes) {
            part.add(bytes);
            written += bytes.size();
        });
        check(written == size, "the report differs from its size");
        part.add(last);
        part.add_sum();
        if (before >= 0 && ::fsync(sink->fd)) sink_failure("synchronize failed", errno);
        sink->finish();
    } catch (...) {
        // The file ends again where the library's part does, so that nobody takes it for a whole one.
        if (before >= 0 && sink->fd >= 0)
            while (::ftruncate(sink->fd, before) && errno == EINTR) {}
        throw;
    }
}

void Rows::trade(Value row) {
    check(row.at("n").integer() == static_cast<int64_t>(report.trades.size)+1, "trade sequence mismatch");
    // Every column must be there. A calculated value may be missing, the units may not.
    for (auto key : {"entry_price","exit_price","qty","pnl","pnl_pct","max_runup","max_drawdown","commission"})
        row.at(key);
    if (row.at("qty").null())
        throw Failure("the report result trades.qty is not finite", "report_result_invalid",
                      object({{"field","trades.qty"},{"reason","nonfinite"}}));
    double pnl = row.at("pnl").reported();
    if (open_counts || !row.at("open_at_end").yes()) {
        best = closed ? extreme(best, pnl, std::max(best,pnl)) : pnl;
        worst = closed ? extreme(worst, pnl, std::min(worst,pnl)) : pnl;
        ++closed;
        wins += pnl > 0;
        losses += pnl < 0;
    }
    cumulative += pnl;
    peak = extreme(peak, cumulative, std::max(peak,cumulative));
    drawdown = extreme(drawdown, cumulative-peak, std::min(drawdown,cumulative-peak));
    early |= row.at("entry_bar_index").integer() <= 0;
    if (replay) replay->join_trade(row, report.trades.size);
    report.trades.append(row.dump());
}
void Rows::point(Value row) {
    last = {row.at("time_ms").integer(), row.at("equity").reported(), row.at("open_profit").reported()};
    if (!report.equity.size) first = last;
    if (replay) replay->join_equity(row, report.equity.size);
    report.equity.append(row.dump());
}
void Rows::sums(const pf_report_sink_summary_v1& fold, const pf_report_sink_diagnostics_v1& diag) {
    closed = open_counts ? fold.count_t : fold.count_t - fold.open_count;
    wins = fold.wins;
    losses = fold.losses;
    best = fold.best_trade;
    worst = fold.worst_trade;
    drawdown = fold.max_drawdown;
    first = diag.first;
    last = diag.last;
    early = diag.trade_at_start;
}
// What the engine wrote has the digest of its receipt. The lines of such a file are rows as they stand,
// and the engine's own sums are the sums over them, so no number is read here again. With a replay the rows
// come joined with the lines of its file, which has its own digest. Anything else is read line by line, from
// the start: that way has the words for a fault.
bool Rows::take_lines(const Capture& capture, const Options& o, const Library& lib, pf_strategy_t state, Wire& wire) {
    const auto take = PF_BATCH_OPTION(lib, pf_report_rows_take_v1);
    const auto count = PF_BATCH_OPTION(lib, strategy_report_sink_summary_v1);
    const auto ends = PF_BATCH_OPTION(lib, strategy_report_sink_diagnostics_v1);
    if (!take || !count || !ends || (outputs && !outputs->whole())) return false;
    const auto unseen = work_files.unseen, peak_seen = work_files.peak;
    try {
        pf_report_sink_receipt_v1 receipt{};
        pf_report_sink_summary_v1 fold{};
        pf_report_sink_diagnostics_v1 diag{};
        receipt.struct_size = sizeof receipt;
        fold.struct_size = sizeof fold;
        diag.struct_size = sizeof diag;
        receipt.version = fold.version = diag.version = 1;
        check(!PF_BATCH_API(lib, strategy_report_sink_receipt_v1)(state, &receipt) && !count(state, &fold) &&
              !ends(state, &diag) && fold.complete == 1 && diag.complete == 1, "no sums of the engine");
        std::array<char, 64*1024> equity, trades;
        string places;
        vector<pf_report_list_v1> lists;
        if (outputs) lists = outputs->lists(places);
        std::optional<ReplayLines> joined;
        if (replay) joined.emplace(capture.companion, o.identity);
        pf_report_rows_v1 rows{sizeof rows, 1, nullptr, 0, equity.data(), equity.size(), trades.data(), trades.size(),
                               lists.data(), lists.size(), nullptr, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        wire = scan(capture.primary, "pf-report-sink", o.identity,
            [&](char tag, Value&& row) {
                check(tag != 'E' && tag != 'T', "a row that is read");
                if (outputs) outputs->read(tag, std::move(row));
            },
            [&](string_view text, std::array<int64_t, 256>& counts) {
                std::size_t used = 0;
                for (int result = PF_REPORT_ROWS_NO_ROOM; result == PF_REPORT_ROWS_NO_ROOM;) {
                    rows.text = text.data() + used;
                    rows.text_size = text.size() - used;
                    if (joined) joined->give(rows);
                    result = take(&rows);
                    if (joined) joined->taken(rows);
                    used += rows.text_used;
                    report.equity.append_rows({equity.data(), rows.equity_size}, rows.equity_rows);
                    report.trades.append_rows({trades.data(), rows.trades_size}, rows.trades_rows);
                    if (outputs) outputs->take(lists, rows.list_rows);
                    counts['E'] += rows.equity_rows;
                    counts['T'] += rows.trades_rows;
                    counts['O'] += rows.list_rows;
                }
                return used;
            });
        check(wire.trailer.at("sha256").value == receipt.sha256_hex, "another file");
        sums(fold, diag);
        // Of a number that isn't finite a line says that it is missing.
        for (auto* point : {&first, &last}) {
            point->equity = reported(point->equity).reported();
            point->open_profit = reported(point->open_profit).reported();
        }
        if (joined) joined->finish(*replay, lib, state);
        return true;
    } catch (const std::exception&) {
        report.trades = Column(o.directory);
        report.equity = Column(o.directory);
        if (outputs) outputs->restart();
        work_files.unseen = unseen;
        work_files.peak = peak_seen;
        return false;
    }
}
void Rows::load(const Capture& capture, const Options& o, const Library& lib,
                pf_strategy_t state, const pf_report_t& r) {
    open_counts = r.metrics.all.num_trades == r.total_trades;
    Wire wire;
    const bool elsewhere = capture.writer || o.blocks; // the rows went to a descriptor or into a result file
    const bool taken = !elsewhere && !capture.primary.empty() && take_lines(capture, o, lib, state, wire);
    if (replay && !taken) replay->verify(capture.companion, o, lib, state);
    if (elsewhere) {
        external = true;
        pf_report_sink_receipt_v1 receipt{};
        pf_report_sink_summary_v1 fold{};
        pf_report_sink_diagnostics_v1 diag{};
        receipt.struct_size = sizeof receipt;
        fold.struct_size = sizeof fold;
        diag.struct_size = sizeof diag;
        receipt.version = fold.version = diag.version = 1;
        if (PF_BATCH_API(lib,strategy_report_sink_receipt_v1)(state,&receipt) || receipt.complete != 1)
            throw Failure("the engine's report sink receipt is incomplete","engine_invariant");
        if (PF_BATCH_API(lib,strategy_report_sink_summary_v1)(state,&fold) || fold.complete != 1)
            throw Failure("the engine's report sink summary is incomplete","engine_invariant");
        if (std::min({receipt.count_e,receipt.count_t,receipt.count_v,receipt.count_o,
                      receipt.count_k,receipt.count_x,receipt.count_h}) < 0 ||
            fold.count_t != receipt.count_t || fold.count_t != r.total_trades ||
            fold.open_count < 0 || fold.open_count > fold.count_t ||
            (!open_counts && r.metrics.all.num_trades != fold.count_t - fold.open_count) ||
            fold.wins < 0 || fold.losses < 0 ||
            fold.wins > r.metrics.all.num_trades || fold.losses > r.metrics.all.num_trades - fold.wins)
            throw Failure("the report sink summary differs from its engine receipt","engine_invariant");
        if (PF_BATCH_API(lib,strategy_report_sink_diagnostics_v1)(state,&diag) || diag.complete != 1 ||
            receipt.count_e != diag.count_e || diag.trade_at_start > 1 ||
            (diag.count_e && diag.first.time_ms > diag.last.time_ms))
            throw Failure("the report sink diagnostics differ from its engine receipt","engine_invariant");
        if (o.supervised && !o.blocks) capture.writer->finish();
        if (o.outputs && receipt.count_k != 1)
            throw Failure("the report sink must contain one output constants record","engine_invariant");
        if (r.trades || r.trades_len || r.equity_curve || r.equity_curve_len)
            throw Failure("a report with a sink must contain summary scalars only","engine_invariant");
        if (fold.nonfinite_t_field) {
            constexpr const char* fields[] = {"entry_price","exit_price","qty","pnl","pnl_pct",
                                              "max_runup","max_drawdown","commission"};
            if (fold.nonfinite_t_field < 5 || fold.nonfinite_t_field > 12)
                throw Failure("the report sink summary has an unknown trade field","engine_invariant");
            const string field = string("trades.") + fields[fold.nonfinite_t_field-5];
            throw Failure("the report result " + field + " is not finite","report_result_invalid",
                          object({{"field",field},{"reason","nonfinite"}}));
        }
        sums(fold, diag);
        report.trades.size = receipt.count_t;
        report.equity.size = receipt.count_e;
        if (replay) check(replay->binding == receipt.sha256_hex,"replay companion binding mismatch");
        if (o.blocks) {
            // The tables of the file in its order. The receipt says which of them it has, also without a row.
            const int has = receipt.reserved[0];
            bool right = has < 2*PF_REPORT_SINK_HAS_HASHES;
            auto counts = object({{"equity",receipt.count_e},{"trades",receipt.count_t}});
            const auto table = [&](int number, const char* name, int64_t rows) {
                if (has & number) counts[name] = rows;
                else right &= !rows;
            };
            table(PF_REPORT_SINK_HAS_OUTPUTS,"series",receipt.count_o);
            table(PF_REPORT_SINK_HAS_OUTPUTS,"events",receipt.count_v);
            table(PF_REPORT_SINK_HAS_OUTPUTS,"constant",receipt.count_k);
            table(PF_REPORT_SINK_HAS_TRACE,"trace",receipt.count_x);
            table(PF_REPORT_SINK_HAS_HASHES,"hashes",receipt.count_h);
            if (!right)
                throw Failure("the report sink receipt counts rows of tables that it does not name","engine_invariant");
            reference = object();
            if (!o.sink.empty()) reference["path"] = o.sink;
            reference["schema"] = "pineforge-result";
            reference["version"] = 1;
            reference["run_id"] = o.identity;
            reference["counts"] = std::move(counts);
            reference["sha256"] = receipt.sha256_hex;
            report.sink = reference;
        }
    } else if (capture.primary.empty()) {
        auto incarnation = PF_BATCH_OPTION(lib, strategy_closed_trade_entry_incarnation);
        for (int i = 0; i < r.trades_len; ++i) {
            const auto& t = r.trades[i];
            trade(object({{"n",i+1},{"side",t.is_long ? "long" : "short"},
                          {"entry_time",t.entry_time},{"exit_time",t.exit_time},
                          {"entry_price",reported(t.entry_price)},{"exit_price",reported(t.exit_price)},
                          {"qty",t.qty},{"pnl",reported(t.pnl)},{"pnl_pct",reported(t.pnl_pct)},
                          {"max_runup",reported(t.max_runup)},{"max_drawdown",reported(t.max_drawdown)},
                          {"commission",reported(t.commission)},
                          {"entry_bar_index",t.entry_bar_index},{"exit_bar_index",t.exit_bar_index},
                          {"open_at_end",bool(t.open_at_end)},
                          {"entry_incarnation",incarnation ? incarnation(state,i) : 0},
                          {"entry_commission",reported(t.entry_commission)}}));
        }
        for (int64_t i = 0; i < r.equity_curve_len; ++i) {
            const auto& p = r.equity_curve[i];
            point(object({{"time_ms",p.time_ms},{"equity",reported(p.equity)},
                          {"open_profit",reported(p.open_profit)}}));
        }
    } else {
        check(!r.trades && !r.trades_len && !r.equity_curve && !r.equity_curve_len,
              "a report with a sink must contain summary scalars only");
        if (!taken) wire = scan(capture.primary, "pf-report-sink", o.identity, [&](char tag, Value&& row) {
            if (tag == 'T') {
                auto fee = row.at("entry_commission");
                check(row.items.size() == 21, "invalid trade shape");
                row.items.resize(16);
                row.keys.resize(16);
                row["entry_commission"] = std::move(fee);
                trade(std::move(row));
            } else if (tag == 'E') point(std::move(row));
            else if (outputs) outputs->read(tag, std::move(row));
        });
        pf_report_sink_receipt_v1 receipt{};
        receipt.struct_size = sizeof receipt;
        receipt.version = 1;
        check(!PF_BATCH_API(lib, strategy_report_sink_receipt_v1)(state, &receipt) && receipt.complete == 1,
              "incomplete report receipt");
        const auto& n = wire.counts;
        const auto& digest = wire.trailer.at("sha256");
        check(digest.value == receipt.sha256_hex && r.total_trades == n['T'] &&
              n['E'] == receipt.count_e && n['T'] == receipt.count_t && n['O'] == receipt.count_o &&
              n['V'] == receipt.count_v && n['K'] == receipt.count_k && n['X'] == receipt.count_x &&
              n['H'] == receipt.count_h, "report sink receipt mismatch");
        if (replay) check(replay->binding == digest.value, "replay companion binding mismatch");
        if (!o.sink.empty())
            reference = object({{"path",o.sink},{"schema",wire.header.at("schema")},{"version",1},
                                {"run_id",o.identity},{"counts",wire.trailer.at("counts")},{"sha256",digest}});
    }
    if (std::isnan(worst)) {
        // A missing profit has no sign left in its row; the engine counted it.
        wins = r.metrics.all.num_wins;
        losses = r.metrics.all.num_losses;
    }
    if (replay)
        check(report.trades.size == replay->trades.size && report.equity.size == replay->equity.size,
              "replay counts differ from report");
    report.trades.rewind();
    report.equity.rewind();
}
} // namespace pineforge::batch
