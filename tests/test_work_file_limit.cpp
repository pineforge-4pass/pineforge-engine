// SPDX-License-Identifier: Apache-2.0
// The files that a run writes stop at PINEFORGE_WORK_FILE_LIMIT_BYTES, and the run ends with
// that as its reason. A run below the limit gives the same report as one without it. With
// PINEFORGE_WORK_FILES=memory these files are memory, and nothing of them goes to a disk.
#include "command_scratch_arena_fixture.hpp"
#include "work_file_limit_fixture.hpp"

#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/runtime_context.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <dirent.h>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
using namespace work_file_test;
using pineforge::BacktestEngine;
using pineforge::Bar;
using pineforge::RunFailureClass;
using pineforge::RunFailureCode;
using pineforge::RunFailureValue;
namespace detail = pineforge::detail;

constexpr const char* place_variable = "PINEFORGE_WORK_FILES";
constexpr std::uint64_t mib = 1024 * 1024;
// A file system hands out its blocks in groups.
constexpr std::uint64_t block_group = 64 * 1024;

std::string sentence(std::uint64_t limit) {
    return "the run's work files need more than their limit of " + std::to_string(limit)
        + " bytes; raise --work-file-limit";
}

// The blocks in use of the files that are open in the folder, as any other program sees them.
std::uint64_t blocks_in(const Folder& folder) {
    DIR* open_files = ::opendir("/proc/self/fd");
    require(open_files != nullptr, "NOT COMPARED: no list of the open files");
    const int list = ::dirfd(open_files);
    std::set<std::pair<dev_t, ino_t>> seen;
    std::uint64_t bytes = 0;
    while (const auto* entry = ::readdir(open_files)) {
        std::array<char, 4096> target;
        const auto length = ::readlinkat(list, entry->d_name, target.data(), target.size());
        if (length <= static_cast<ssize_t>(folder.path.size())
            || std::string_view(target.data(), folder.path.size()) != folder.path
            || target[folder.path.size()] != '/') continue;
        struct stat info{};
        if (::fstatat(list, entry->d_name, &info, 0) == 0
            && seen.emplace(info.st_dev, info.st_ino).second)
            bytes += static_cast<std::uint64_t>(info.st_blocks) * 512;
    }
    ::closedir(open_files);
    return bytes;
}

template<class... Values>
void add(std::string& to, const Values&... values) {
    (to.append(reinterpret_cast<const char*>(&values), sizeof values), ...);
}

// Every value of the report, without addresses and without the gaps between its fields.
std::string bytes_of(const pineforge::ReportC& report) {
    std::string all;
    add(all, report.total_trades, report.trades_len, report.net_profit, report.input_bars_processed,
        report.script_bars_processed, report.security_feeds_total, report.security_eval_complete_total,
        report.security_eval_partial_total, report.magnifier_sub_bars_total,
        report.magnifier_sample_ticks_total, report.input_tf_seconds, report.script_tf_seconds,
        report.script_tf_ratio, report.needs_aggregation, report.bar_magnifier_enabled,
        report.security_diag_len, report.trace_len, report.trace_names_len, report.metrics,
        report.equity_curve_len, report.broker_state_hash_len);
    for (int i = 0; i < report.trades_len; ++i) {
        const auto& trade = report.trades[i];
        add(all, trade.entry_time, trade.exit_time, trade.entry_price, trade.exit_price, trade.pnl,
            trade.pnl_pct, trade.is_long, trade.max_runup, trade.max_drawdown, trade.qty,
            trade.commission, trade.entry_bar_index, trade.exit_bar_index, trade.open_at_end,
            trade.entry_commission);
    }
    for (std::int64_t i = 0; i < report.equity_curve_len; ++i) {
        const auto& point = report.equity_curve[i];
        add(all, point.time_ms, point.equity, point.open_profit);
    }
    return all;
}

// One run with the smallest stores. It stays alive afterwards, and so do its files.
struct Trial {
    Turning host;
    std::shared_ptr<detail::WorkFiles> files; // the run's own count, null without a limit
    std::uint64_t on_bars = 0;                // most in use on a bar, seen from outside
    std::uint64_t highest = 0;                // the same with the report
    std::uint64_t behind = 0;                 // most that the count was behind that on a bar
    bool ended = false;                       // it read all its bars, whatever became of the report
    std::string report;
    double seconds = 0;

    Trial(const Folder& folder, int trades, const char* limit, bool watch = false) {
        const Environment variable(limit_variable, limit);
        const auto bars = bars_for(trades);
        take_smallest_stores(host, bars.size());
        const auto others = blocks_in(folder); // earlier runs, which do not write any more
        const auto look = [&] {
            const auto all = blocks_in(folder);
            const auto bytes = all - std::min(all, others);
            highest = std::max(highest, bytes);
            return bytes;
        };
        host.each_bar = [&] {
            if (host.bar == 0) files = detail::ScratchFile::work_files();
            if (!watch) return;
            const auto bytes = look();
            if (files) behind = std::max(behind, bytes - std::min(bytes, files->used()));
        };
        const auto start = std::chrono::steady_clock::now();
        cr150_w1::run(host, bars);
        host.each_bar = nullptr;
        on_bars = highest;
        // A run that is refused at its start has a text, but no failed status.
        ended = host.last_run_status() == 0 && host.last_error().empty();
        if (!ended) return;
        pineforge::ReportC rows{};
        try {
            host.fill_report(&rows);
        } catch (const std::exception& error) {
            // The same steps as in a compiled strategy.
            BacktestEngine::free_report(&rows);
            pineforge::note_run_failure(host, "report", error);
            return;
        }
        seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (watch) look();
        report = bytes_of(rows);
        const auto total = rows.total_trades;
        BacktestEngine::free_report(&rows);
        require(total == trades + 1, "NOT COMPARED: " + std::to_string(total) + " trades in the report, "
                + std::to_string(trades + 1) + " expected");
    }
    void must_end_well(const std::string& what) const {
        require(host.last_run_status() == 0 && host.last_error().empty(), what + ": " + host.last_error());
    }
};

// The whole reason of a run that went over its limit, and how late it stopped. A run that has
// read all its bars has ended well, and only its report is refused.
void expect_refusal(const BacktestEngine& host, std::uint64_t limit, const std::string& artifact,
                    bool ended = false) {
    const auto args = cr150_w1::args(pineforge::run_failure_value_of(host));
    const auto number = [&](const std::string& name) {
        const auto key = "\"" + name + "\":";
        const auto at = args.find(key);
        require(at != std::string::npos, "the run did not end at its limit of " + std::to_string(limit)
                + " bytes: " + args + " " + host.last_error());
        return std::stoull(args.substr(at + key.size()));
    };
    const auto used = number("used"), requested = number("requested"), peak = number("peak");
    std::cout << "limit " << limit << ", used " << used << ", peak " << peak << ", " << artifact << '\n';
    const auto expected = "{\"artifact\":\"" + artifact + "\",\"limit\":" + std::to_string(limit)
        + ",\"peak\":" + std::to_string(peak) + ",\"requested\":" + std::to_string(requested)
        + ",\"resource\":\"scratch_bytes\",\"stage\":\"execution\",\"used\":" + std::to_string(used) + "}";
    constexpr auto code = RunFailureCode::run_resource_quota_exceeded;
    if (ended) cr150_w1::expect_failure(pineforge::run_failure_value_of(host), expected, code, RunFailureClass::resource);
    else cr150_w1::expect_engine_failure(host, expected, code, RunFailureClass::resource);
    require(host.last_error() == sentence(limit), "wrong text: " + host.last_error());
    require(used > limit && peak == used, "a sum inside the limit was refused");
    require(peak - limit <= mib, "the run stopped more than 1 MiB late");
}

void trades() {
    constexpr int count = 20000;
    const Folder folder;
    const Trial plain(folder, count, nullptr, true);
    plain.must_end_well("NOT COMPARED: the run without a limit failed");
    require(!plain.files, "a run without a limit counts");

    const Trial watched(folder, count, out_of_reach, true);
    watched.must_end_well("NOT COMPARED: the run with a high limit failed");
    require(watched.files != nullptr, "a run with a limit does not count");
    const auto counted = watched.files->peak();
    const auto highest = std::max(plain.highest, counted);
    std::cout << "highest sum: " << plain.highest << " seen from outside without a limit, "
              << plain.on_bars << " of it on a bar, " << counted << " counted with a limit\n"
              << "the count was at most " << watched.behind << " behind\n";
    require(counted > 2 * mib, "NOT COMPARED: the work files stay under 2 MiB");
    require(watched.behind <= mib + block_group, "the count is more than 1 MiB behind");
    require(watched.report == plain.report, "a limit out of reach changes the report");

    // The part that refuses first differs from limit to limit. The last limit is just below
    // the highest sum, where it can be the report.
    std::vector<std::unique_ptr<Trial>> refused;
    for (const auto limit : {counted / 8, counted / 4, counted / 2, counted - block_group}) {
        refused.push_back(std::make_unique<Trial>(folder, count, std::to_string(limit).c_str()));
        const auto& trial = *refused.back();
        std::cout << (trial.ended ? "in the report: " : "on bar " + std::to_string(trial.host.bar) + ": ");
        expect_refusal(trial.host, limit, "table", trial.ended);
        require(!trial.ended || plain.on_bars <= limit + mib + block_group,
                "the run read all its bars although they fill more than the limit");
    }

    // The files of every run above are still open. This run starts at zero all the same.
    const Trial enough(folder, count, std::to_string(highest + 2 * mib).c_str());
    enough.must_end_well("2 MiB above the highest sum are not enough");
    require(enough.report == plain.report, "a limit changes the report");
}

// Records so many numbers that the sink is the only file that this run fills.
struct Recording final : pineforge::NativeStrategyHost {
    static constexpr int series = 512;
    int bar = 0;

    Recording() {
        pineforge::NativeRunSpec spec;
        spec.identity = {"work-file-limit", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "TEST:FILES";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 1000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.report_policy = pineforge::NativeReportPolicy::KernelRecorded;
        require(configure_native(spec).status == pineforge::NativeSetupStatus::Applied,
                "NOT COMPARED: the settings of the run are refused");
        declare_outputs(series, 1);
        require(set_outputs_enabled(true), "NOT COMPARED: the outputs are refused");
    }
    void on_native_run_begin() override { output_run_begin(); }
    void on_native_bar(const Bar&, const pineforge::NativeDecisionContext& context) override {
        output_bar(context.script_bar_open_ms, context.script_bar_open_ms + 60000);
        for (int slot = 0; slot < series; ++slot) output_value(slot, bar + slot / 7.0);
        ++bar;
    }
};

void sink() {
    constexpr int bars = 400;
    constexpr std::uint64_t limit = mib / 2;
    const Folder folder;
    const Environment variable(limit_variable, std::to_string(limit).c_str());
    Recording host;
    cr150_w1::install_path(host, folder.sink(), folder.path);
    cr150_w1::run(host, cr150_w1::tape(bars));
    expect_refusal(host, limit, "sink");
    require(host.bar < bars, "the run went on to its last bar");

    struct stat info{};
    require(::stat(folder.sink().c_str(), &info) == 0
                && static_cast<std::uint64_t>(info.st_blocks) * 512 > limit,
            "NOT COMPARED: the sink's file alone is not above the limit");
    std::ifstream file(folder.sink(), std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    require(text.find("{\"schema\":\"pf-report-sink\"") == 0, "NOT COMPARED: the sink has no header");
    require(text.find("{\"trailer\":") == std::string::npos, "the sink of a refused run looks complete");
}

void malformed() {
    const Folder folder;
    const std::pair<const char*, const char*> values[] = {
        {"12x", "nondecimal"}, {" 5", "nondecimal"}, {"-1", "nondecimal"}, {"0", "nonpositive"},
        {"18446744073709551616", "overflow"}};
    for (const auto& [value, reason] : values) {
        const Trial trial(folder, 4, value);
        require(trial.host.bar == 0, std::string("a bar was read with the limit ") + value);
        // Code and text as WorkFiles::require_limit in work_files.hpp gives them.
        cr150_w1::expect_failure(pineforge::run_failure_value_of(trial.host),
            std::string("{\"reason\":\"") + reason + "\",\"stage\":\"command_scratch_byte_cap\"}",
            RunFailureCode::scratch_configuration_invalid, RunFailureClass::input);
        require(trial.host.last_error() == std::string(limit_variable) + " is not positive decimal uint64_t",
                "wrong text: " + trial.host.last_error());
        // docs/pages/native-engine.md: a call that did not begin gets the empty report.
        pineforge::ReportC rows{};
        trial.host.fill_report(&rows);
        const bool empty = rows.total_trades == 0 && rows.trades_len == 0;
        BacktestEngine::free_report(&rows);
        require(empty, std::string("a refused run has trades with the limit ") + value);
    }
    // Neither does a run guess what another word than disk or memory means.
    const Environment place(place_variable, "Memory");
    const Trial trial(folder, 4, nullptr);
    require(trial.host.bar == 0, "a bar was read with files in an unknown place");
    cr150_w1::expect_failure(pineforge::run_failure_value_of(trial.host),
        "{\"input\":\"work_files\",\"reason\":\"invalid_enum_option\"}",
        RunFailureCode::setting_rejected, RunFailureClass::input);
    require(trial.host.last_error() == std::string(place_variable) + " is neither disk nor memory",
            "wrong text: " + trial.host.last_error());
}

// Every kind of file that the engine opens, with no folder in which it could make one.
void memory() {
    constexpr int count = 20000;
    constexpr const char* nowhere = "/nowhere";
    const Folder folder;
    // The system counts the blocks that a process gives to a disk, and none of a file in memory.
    const auto written = [] {
        struct rusage use{};
        require(::getrusage(RUSAGE_SELF, &use) == 0, "NOT COMPARED: the system counts no blocks");
        return use.ru_oublock;
    };
    const auto start = written();
    const Trial plain(folder, count, out_of_reach);
    plain.must_end_well("NOT COMPARED: the run on a disk failed");
    const auto usual = written();
    require(usual > start, "NOT COMPARED: the run on a disk gives it no block");

    const Environment place(place_variable, "memory");
    const Environment temporary("TMPDIR", nowhere), commands("PINEFORGE_COMMAND_SCRATCH_DIR", nowhere);
    const Trial trial(folder, count, out_of_reach);
    trial.must_end_well("a run with its files in memory failed");
    require(trial.report == plain.report, "files in memory change the report");
    // They count like files on a disk, also against the limit.
    const auto counted = trial.files->peak();
    std::cout << "highest sum: " << counted << " in memory, " << plain.files->peak() << " on a disk\n";
    require(counted > 2 * mib, "the files in memory are not counted");
    const Trial refused(folder, count, std::to_string(counted / 2).c_str());
    expect_refusal(refused.host, counted / 2, "table", refused.ended);

    // The other three do not lie in the one file of a run.
    const auto store = detail::make_command_scratch_backing(512, std::size_t{0});
    const std::array<std::byte, 512> page{};
    require(store->write_page(0, {page.data(), page.size()}) == detail::ScratchStatus::ok,
            "a command store outside a run is not in memory");

    pineforge::RuntimeContextService history;
    history.configure({0, std::nullopt, nowhere});
    history.enable_history();
    history.begin_live();
    for (const auto& bar : cr150_w1::tape(100)) history.append_live(bar);
    require(history.usage().spool_bytes == 100 * sizeof(Bar), "the bars of a live run are not in memory");

    const int file = detail::open_memory_file();
    require(file >= 0, "NOT COMPARED: the system refuses a file in memory");
    Recording host;
    cr150_w1::install_path(host, "/proc/self/fd/" + std::to_string(file), nowhere);
    cr150_w1::run(host, cr150_w1::tape(40));
    require(host.last_run_status() == 0 && host.last_error().empty(),
            "a sink in memory is refused: " + host.last_error());
    struct stat info{};
    require(::fstat(file, &info) == 0 && info.st_size > 0, "the sink in memory is empty");
    ::close(file);

    require(written() == usual, std::to_string(written() - usual) + " blocks went to a disk");
}

// A command store only answers that a write failed. The limit is still found as the reason.
void reason() {
    const Folder folder;
    const Environment variable(limit_variable, "1");
    RunFailureValue value;
    const auto text = [&] {
        value = pineforge::make_run_failure(RunFailureCode::scratch_io_failed, {});
        return detail::work_file_reason("a write failed", value, nullptr);
    };
    const auto store = detail::make_command_scratch_backing(512, std::size_t{0});
    require(text() == "a write failed" && value.code == RunFailureCode::scratch_io_failed,
            "a limit gives a reason before anything was refused");
    const std::array<std::byte, 512> page{};
    auto status = detail::ScratchStatus::ok;
    for (detail::ScratchPageId i = 0; i < 4096 && status == detail::ScratchStatus::ok; ++i)
        status = store->write_page(i, {page.data(), page.size()});
    require(status == detail::ScratchStatus::io_error, "a command store outside a run is not counted");
    require(text() == sentence(1) && value.code == RunFailureCode::run_resource_quota_exceeded,
            "the reason of the failed write is lost: " + text());
}

// A scratch area of the host has a count of its own.
void arena() {
    const Environment variable(limit_variable, "1");
    require(detail::WorkFiles::start() != nullptr, "NOT COMPARED: the limit has no effect");
    const command_arena_test::ArenaAttachment attached(command_arena_test::kSmallArenaBytes);
    require(!detail::WorkFiles::start() && !detail::WorkFiles::next(), "the limit counts beside a scratch area");
}

// So has a host that keeps a quota for the run.
void quota() {
    const Environment managed("PF_RUN_QUOTA_MODE", "managed");
    const Environment variable(limit_variable, "1");
    require(detail::mode() == detail::QuotaMode::managed, "NOT COMPARED: the host keeps no quota");
    require(!detail::WorkFiles::start() && !detail::WorkFiles::next(), "the limit counts beside a quota");
    // A file in memory would be missing there.
    const Environment place(place_variable, "memory");
    bool refused = false;
    try { (void)detail::work_files_in_memory(); } catch (const std::invalid_argument&) { refused = true; }
    require(refused, "the files go past the count of the host");
}

// Started by hand: it states a time and checks none.
void speed() {
    constexpr int count = 100000;
    const Folder folder;
    double best[2]{1e9, 1e9};
    for (int turn = 0; turn < 10; ++turn) {
        const bool limited = turn % 2 != 0;
        const Trial trial(folder, count, limited ? out_of_reach : nullptr);
        trial.must_end_well("NOT COMPARED: a timed run failed");
        best[limited] = std::min(best[limited], trial.seconds);
    }
    std::cout << count << " trades, best of five: " << best[0] << " s without a limit, " << best[1]
              << " s with one, ratio " << best[1] / best[0] << '\n';
}
} // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> rows[] = {
        {"trades", trades}, {"sink", sink}, {"malformed", malformed}, {"memory", memory},
        {"reason", reason}, {"arena", arena}, {"quota", quota}, {"speed", speed}};
    const std::string_view wanted = argc == 2 ? argv[1] : "";
    try {
        for (const auto& [name, check] : rows)
            if (name == wanted) {
                check();
                return 0;
            }
        throw std::runtime_error("unknown row");
    } catch (const std::exception& error) {
        const std::string_view text = error.what();
        std::cerr << (text.find("NOT COMPARED") == 0 ? "" : "FAIL: ") << text << '\n';
        return 1;
    }
}
