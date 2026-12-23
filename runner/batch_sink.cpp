// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"
#include <cerrno>
#include <dirent.h>
#include <filesystem>
#include <limits>
#include <new>
#include <set>
#include <sys/stat.h>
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
    std::array<string, 2> sinks;               // the files of the library that have a path
    std::uint64_t unseen = step, peak = 0;

    static void each_open(const std::function<void(const struct stat&)>& take) {
        const std::unique_ptr<DIR, void (*)(DIR*)> list(::opendir("/dev/fd"), [](DIR* open) { ::closedir(open); });
        check(bool(list), "cannot list the open files");
        while (const auto* entry = ::readdir(list.get())) {
            // What the library keeps in a file in memory counts as memory.
            std::array<char, 7> name{};
            if (::readlinkat(::dirfd(list.get()), entry->d_name, name.data(), name.size()) == 7 &&
                string_view(name.data(), 7) == "/memfd:") continue;
            struct stat file{};
            if (!::fstat(std::atoi(entry->d_name), &file) && S_ISREG(file.st_mode)) take(file);
        }
    }
    void admit(std::uint64_t blocks, std::size_t requested) {
        if (unseen + blocks > step) look(requested);
        unseen += blocks;
    }
    // `used` comes with what counts beside the files that are found here.
    void look(std::uint64_t requested, std::uint64_t used = 0, const char* artifact = "json",
              const char* stage = "assembly") {
        // What still waits in a buffer is in no file yet.
        check(!std::fflush(nullptr), "report column write failed");
        for (const auto& path : sinks) {
            struct stat file{};
            if (!::stat(path.c_str(), &file)) used += file.st_blocks * 512;
        }
        auto seen = callers;
        each_open([&](const struct stat& file) {
            if (!file.st_nlink && seen.emplace(file.st_dev, file.st_ino).second) used += file.st_blocks * 512;
        });
        peak = std::max(peak, used);
        if (used > *limit)
            throw Failure("the run's work files need more than their limit of " + std::to_string(*limit) +
                          " bytes; raise --work-file-limit", "run_resource_quota_exceeded",
                          object({{"artifact",artifact},{"limit",*limit},{"peak",peak},{"requested",requested},
                                  {"resource","scratch_bytes"},{"stage",stage},{"used",used}}));
        unseen = 0;
    }
} work_files;
// An extreme over a missing value, or over a sum too large for a double, is missing.
double extreme(double a, double b, double chosen) {
    return std::isfinite(a) && std::isfinite(b) ? chosen : std::numeric_limits<double>::quiet_NaN();
}
int temporary(const string& dir, string& path) {
    path = dir + "/pineforge-batch-XXXXXX";
    const int fd = ::mkstemp(path.data());
    if (fd < 0) throw Failure("report sink open failed", "report_sink_failed", object({{"reason","sink_io"}}));
    return fd;
}
}

void limit_own_files(std::uint64_t bytes) {
    if (!work_files.limit)
        WorkFiles::each_open([](const struct stat& file) { work_files.callers.emplace(file.st_dev, file.st_ino); });
    work_files.limit = bytes;
}
void admit_report(int fd, std::uint64_t bytes) {
    struct stat file{};
    if (::fstat(fd, &file) || !S_ISREG(file.st_mode)) return;
    work_files.look(bytes, file.st_blocks * 512 + blocks(bytes), "stdout", "publication");
}

Column::Column(const string& dir) {
    if (dir.empty()) return;
    string path;
    const int fd = temporary(dir, path);
    ::unlink(path.c_str());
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
    if (work_files.limit) {
        const auto length = row.size() + 1;
        work_files.admit(blocks(bytes_ + length) - blocks(bytes_), length);
        bytes_ += length;
    }
    if (std::fwrite(row.data(), 1, row.size(), f) != row.size() || std::fputc('\n', f) == EOF)
        throw std::runtime_error("report column write failed");
    ++size;
}
void Column::append_rows(string_view rows, std::size_t count) {
    if (!file_ || work_files.limit) {
        // Each row counts by itself. None of them has another object in it.
        while (!rows.empty()) {
            const auto length = rows.find('}') + 1;
            append(rows.substr(0, length));
            rows.remove_prefix(length + 1);
        }
        return;
    }
    if (std::fwrite(rows.data(), 1, rows.size(), file_.get()) != rows.size())
        throw std::runtime_error("report column write failed");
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
void Column::publish(int fd) {
    if (again_) {
        string piece;
        std::size_t rows = 0;
        again_([&](string_view row) {
            if (rows++) piece += ',';
            piece += row;
            if (piece.size() < piece_bytes) return;
            write_all(fd, piece);
            piece.clear();
        });
        check(rows == size, "column read failed");
        write_all(fd, piece);
        return;
    }
    if (!file_) {
        for (const auto& piece : pieces_) write_all(fd,piece);
        return;
    }
    // Replace only the inter-record separators, withhold the final LF or comma.
    std::array<char, 65536> data;
    bool pending = false;
    while (auto n = std::fread(data.data(), 1, data.size(), file_.get())) {
        if (pending) write_all(fd, ",");
        pending = data[n-1] == '\n' || data[n-1] == ',';
        if (pending) --n;
        std::replace(data.data(), data.data()+n, '\n', ',');
        write_all(fd, {data.data(),n});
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
void Report::publish(int fd) {
    string_view rest = start;
    for (auto& list : warnings) {
        const auto place = rest.find('\n');
        write_all(fd, rest.substr(0, place));
        list.publish(fd);
        rest.remove_prefix(place + 1);
    }
    write_all(fd, rest);
    if (!middle.empty()) {
        trades.publish(fd);
        write_all(fd, middle);
        equity.publish(fd);
    }
    write_all(fd, end);
    for (auto& [list, after] : lists) {
        list.publish(fd);
        write_all(fd, after);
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
}
void Capture::configure(const Options& o, const Library& lib, pf_strategy_t state, bool body) {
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
        if (send(state,&descriptor)) {
            check_engine_status(lib,state);
            throw Failure("report sink fd setup failed","report_sink_failed",object({{"reason","sink_io"}}));
        }
    } else if (!o.jailed && o.metrics.empty() && (version || set || get)) {
        check(version && set && get && version() == 1, "incompatible report sink ABI");
        if (o.supervised)
            throw Failure("the supervised internal sink handoff is unavailable",
                          "run_isolation_unavailable",object({{"reason","descriptor"}}));
        if (body && !o.sink.empty()) primary = o.sink;
        else {
            ::close(temporary(o.directory, primary));
            own_primary = true;
        }
        const pf_report_sink_v1 sink{sizeof(pf_report_sink_v1), 1, primary.c_str(),
                                     o.identity.c_str(), o.directory.c_str()};
        check(!set(state, &sink), "the fresh strategy refused its report sink");
    } else if (!o.sink.empty()) throw Unsupported("report sink API");
    if (body && o.replay) {
        if (o.jailed)
            throw Failure("the jailed profile does not admit replay companion paths","run_request_invalid",
                          object({{"option","arguments"}}));
        if ((writer || !o.sink.empty()) && o.replay_path.empty())
            throw Failure("a named or fd primary requires --report-replay-sink PATH for exact replay",
                          "run_request_invalid",object({{"option","arguments"}}));
        if (o.replay_path.empty()) {
            ::close(temporary(o.directory, companion));
            own_companion = true;
        } else companion = std::filesystem::absolute(o.replay_path).string();
        if (!primary.empty()) {
            namespace fs = std::filesystem;
            check(fs::weakly_canonical(fs::absolute(primary)) != fs::weakly_canonical(companion) &&
                  !(fs::exists(primary) && fs::exists(companion) && fs::equivalent(primary,companion)),
                  "primary and replay sinks must be separate files");
        }
        check(!PF_BATCH_API(lib, strategy_set_report_replay_v1)(state, companion.c_str(), o.identity.c_str()),
              "the fresh strategy refused report replay");
    }
    work_files.sinks = {primary, companion};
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
    if (!row.at("open_at_end").yes()) {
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
    closed = fold.count_t - fold.open_count;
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
// and the engine's own sums are the sums over them, so no number is read here again. Anything else is
// read line by line, from the start: that way has the words for a fault.
bool Rows::take_lines(const Capture& capture, const Options& o, const Library& lib, pf_strategy_t state, Wire& wire) {
    const auto take = PF_BATCH_OPTION(lib, pf_report_rows_take_v1);
    const auto count = PF_BATCH_OPTION(lib, strategy_report_sink_summary_v1);
    const auto ends = PF_BATCH_OPTION(lib, strategy_report_sink_diagnostics_v1);
    // A replay compares every row, and recorded outputs have rows of other kinds.
    if (!take || !count || !ends || replay || outputs) return false;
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
        pf_report_rows_v1 rows{sizeof rows, 1, nullptr, 0, equity.data(), equity.size(), trades.data(), trades.size(),
                               0, 0, 0, 0, 0};
        wire = scan(capture.primary, "pf-report-sink", o.identity,
            [](char, Value&&) { throw std::runtime_error("a row that is read"); },
            [&](string_view text, std::array<int64_t, 256>& counts) {
                std::size_t used = 0;
                for (int result = PF_REPORT_ROWS_NO_ROOM; result == PF_REPORT_ROWS_NO_ROOM;) {
                    rows.text = text.data() + used;
                    rows.text_size = text.size() - used;
                    result = take(&rows);
                    used += rows.text_used;
                    report.equity.append_rows({equity.data(), rows.equity_size}, rows.equity_rows);
                    report.trades.append_rows({trades.data(), rows.trades_size}, rows.trades_rows);
                    counts['E'] += rows.equity_rows;
                    counts['T'] += rows.trades_rows;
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
        return true;
    } catch (const std::exception&) {
        report.trades = Column(o.directory);
        report.equity = Column(o.directory);
        work_files.unseen = unseen;
        work_files.peak = peak_seen;
        return false;
    }
}
void Rows::load(const Capture& capture, const Options& o, const Library& lib,
                pf_strategy_t state, const pf_report_t& r) {
    if (capture.writer) {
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
            r.metrics.all.num_trades != fold.count_t - fold.open_count || fold.wins < 0 || fold.losses < 0 ||
            fold.wins > r.metrics.all.num_trades || fold.losses > r.metrics.all.num_trades - fold.wins)
            throw Failure("the report sink summary differs from its engine receipt","engine_invariant");
        if (PF_BATCH_API(lib,strategy_report_sink_diagnostics_v1)(state,&diag) || diag.complete != 1 ||
            receipt.count_e != diag.count_e || diag.trade_at_start > 1 ||
            (diag.count_e && diag.first.time_ms > diag.last.time_ms))
            throw Failure("the report sink diagnostics differ from its engine receipt","engine_invariant");
        if (o.supervised) capture.writer->finish();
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
        Wire wire;
        const bool taken = take_lines(capture, o, lib, state, wire);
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
