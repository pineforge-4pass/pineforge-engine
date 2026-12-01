// SPDX-License-Identifier: Apache-2.0
// Engine #1165 (a): pineforge-live must call strategy_stream_end at the end of
// a live run so a trailing session-closed bucket seals and matches batch replay.
#include <pineforge/pineforge.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {
namespace fs = std::filesystem;

void require(bool cond, const std::string& msg) {
    if (!cond) throw std::runtime_error(msg);
}

struct TempDir {
    fs::path path;
    TempDir() {
        auto pattern = (fs::temp_directory_path() / "pineforge-1165-live-XXXXXX").string();
        std::vector<char> buf(pattern.begin(), pattern.end());
        buf.push_back('\0');
        char* created = ::mkdtemp(buf.data());
        require(created != nullptr, "cannot create temporary directory");
        path = created;
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    require(static_cast<bool>(in), "cannot read " + path.string());
    return std::string(std::istreambuf_iterator<char>(in), {});
}

void write_text(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
    require(static_cast<bool>(out), "cannot write " + path.string());
}

int run_process(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    const pid_t pid = ::fork();
    require(pid >= 0, "fork failed");
    if (pid == 0) {
        ::execv(argv[0], argv.data());
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::runtime_error("waitpid failed");
    }
    require(WIFEXITED(status), "child terminated abnormally");
    return WEXITSTATUS(status);
}

int run_process_capture(const std::vector<std::string>& args, std::string& stdout_out) {
    stdout_out.clear();
    int pipefd[2]{-1, -1};
    require(::pipe(pipefd) == 0, "pipe failed");
    struct CloseFd {
        int fd;
        ~CloseFd() { if (fd >= 0) ::close(fd); }
    };
    CloseFd read_end{pipefd[0]};
    CloseFd write_end{pipefd[1]};

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    require(pid >= 0, "fork failed");
    if (pid == 0) {
        ::close(pipefd[0]);
        while (::dup2(pipefd[1], STDOUT_FILENO) < 0) {
            if (errno != EINTR) ::_exit(126);
        }
        ::close(pipefd[1]);
        ::execv(argv[0], argv.data());
        ::_exit(127);
    }
    ::close(write_end.fd);
    write_end.fd = -1;

    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(read_end.fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error("read from child pipe failed");
        }
        if (n == 0) break;
        stdout_out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(read_end.fd);
    read_end.fd = -1;

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::runtime_error("waitpid failed");
    }
    require(WIFEXITED(status), "child terminated abnormally");
    return WEXITSTATUS(status);
}

std::vector<std::string> split_nonempty_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t nl = text.find('\n', start);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(std::move(line));
        start = nl + 1;
    }
    return lines;
}

bool has_json_token(const std::string& json, const std::string& key,
                    const std::string& expected_value) {
    const std::string needle = "\"" + key + "\":" + expected_value;
    std::size_t pos = json.find(needle);
    while (pos != std::string::npos) {
        const std::size_t end = pos + needle.size();
        if (end == json.size() || json[end] == ',' || json[end] == '}' || json[end] == ']') {
            return true;
        }
        pos = json.find(needle, pos + 1);
    }
    return false;
}

struct BatchOracle {
    int script_bars_processed = 0;
    int total_trades = 0;
    int open_at_end = 0;
    std::string entry_id;
    std::string exit_id;
    std::string exit_comment;
    std::uint64_t entry_incarnation = 0;
};

std::vector<pf_bar_t> make_rth_day() {
    // Mon 2025-06-02 09:30..15:59 UTC (390 one-minute bars).
    constexpr std::int64_t kDayOpenMs = 1748856600000LL;
    std::vector<pf_bar_t> bars;
    bars.reserve(390);
    for (int i = 0; i < 390; ++i) {
        const double px = 100.0 + static_cast<double>(i) * 0.25;
        bars.push_back({px, px + 0.5, px - 0.5, px + 0.25, 10.0, kDayOpenMs + i * 60000LL});
    }
    return bars;
}

BatchOracle check_batch_oracle(const std::string& library_path, std::vector<pf_bar_t>& bars) {
    void* lib = ::dlopen(library_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    require(lib != nullptr, "cannot dlopen strategy library");
    struct Close { void* h; ~Close() { if (h) ::dlclose(h); } } close{lib};

    auto create = reinterpret_cast<decltype(&strategy_create)>(::dlsym(lib, "strategy_create"));
    auto destroy = reinterpret_cast<decltype(&strategy_free)>(::dlsym(lib, "strategy_free"));
    auto cfg = reinterpret_cast<decltype(&strategy_configure_native_v1)>(
        ::dlsym(lib, "strategy_configure_native_v1"));
    auto run_full = reinterpret_cast<decltype(&run_backtest_full)>(::dlsym(lib, "run_backtest_full"));
    auto free_rep = reinterpret_cast<decltype(&report_free)>(::dlsym(lib, "report_free"));
    auto entry_id = reinterpret_cast<decltype(&strategy_closed_trade_entry_id)>(
        ::dlsym(lib, "strategy_closed_trade_entry_id"));
    auto exit_id = reinterpret_cast<decltype(&strategy_closed_trade_exit_id)>(
        ::dlsym(lib, "strategy_closed_trade_exit_id"));
    auto exit_comment = reinterpret_cast<decltype(&strategy_closed_trade_exit_comment)>(
        ::dlsym(lib, "strategy_closed_trade_exit_comment"));
    auto inc = reinterpret_cast<decltype(&strategy_closed_trade_entry_incarnation)>(
        ::dlsym(lib, "strategy_closed_trade_entry_incarnation"));
    require(create && destroy && cfg && run_full && free_rep && entry_id && exit_id
            && exit_comment && inc, "missing required ABI symbol");

    pf_strategy_t s = create(nullptr);
    require(s != nullptr, "strategy_create returned null");
    struct Free { decltype(&strategy_free) f; pf_strategy_t p; ~Free() { f(p); } } guard{destroy, s};

    pf_native_run_spec_v1 spec{};
    spec.struct_size = sizeof(spec);
    spec.session_key = "issue-1165-live-end";
    spec.run_number = 1;
    spec.input_tf = "1";
    spec.script_tf = "60";
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "stock";
    spec.currency = "USD";
    spec.basecurrency = "USD";
    spec.description = "issue-1165 live stream end";
    spec.volumetype = "base";
    spec.timezone = "UTC";
    spec.session = "0930-1600:23456";
    spec.chart_timezone = "UTC";
    spec.initial_capital = 10000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.slippage_ticks = 0;
    spec.fee_kind = 0;
    spec.fee_value = 0.0;
    spec.optional_mask = 0;
    spec.close_execution = 0;
    spec.allowed_open_directions = 3;
    require(cfg(s, &spec) == 0, "batch strategy_configure_native_v1 failed");

    pf_report_t report{};
    run_full(s, bars.data(), static_cast<int>(bars.size()), "1", "60",
             0, 4, PF_MAGNIFIER_ENDPOINTS, &report);
    struct FreeRep { decltype(&report_free) f; pf_report_t* r; ~FreeRep() { f(r); } } rep_guard{free_rep, &report};

    require(report.script_bars_processed == 7, "batch expected 7 hourly RTH bars");
    require(report.total_trades == 1 && report.trades_len == 1, "batch expected 1 closed trade");
    require(report.trades[0].open_at_end == 0, "batch trade must be closed on trailing bucket");
    require(std::string(entry_id(s, 0)) == "rth-open", "batch entry_id mismatch");
    require(std::string(exit_id(s, 0)) == "rth-close", "batch exit_id mismatch");
    require(std::string(exit_comment(s, 0)) == "close-tail", "batch exit_comment mismatch");
    require(inc(s, 0) == 1, "batch entry_incarnation mismatch");

    BatchOracle oracle{};
    oracle.script_bars_processed = static_cast<int>(report.script_bars_processed);
    oracle.total_trades = static_cast<int>(report.total_trades);
    oracle.open_at_end = static_cast<int>(report.trades[0].open_at_end);
    oracle.entry_id = entry_id(s, 0);
    oracle.exit_id = exit_id(s, 0);
    oracle.exit_comment = exit_comment(s, 0);
    oracle.entry_incarnation = static_cast<std::uint64_t>(inc(s, 0));
    return oracle;
}

void write_live_rth_inputs(const fs::path& dir, const std::vector<pf_bar_t>& bars,
                           fs::path& config, fs::path& warmup, fs::path& feed) {
    config = dir / "native.json";
    write_text(config,
        "{\"run\":{\"session_key\":\"issue-1165-live-end\",\"run_number\":1},"
        "\"clock\":{\"input_tf\":\"1\",\"script_tf\":\"60\",\"timezone\":\"UTC\","
        "\"session\":\"0930-1600:23456\",\"chart_timezone\":\"UTC\"},"
        "\"instrument\":{\"ticker\":\"MOCK\",\"tickerid\":\"TEST:MOCK\",\"type\":\"stock\","
        "\"currency\":\"USD\",\"basecurrency\":\"USD\",\"description\":\"issue-1165 live stream end\","
        "\"volumetype\":\"base\"},"
        "\"execution\":{\"initial_capital\":10000,\"point_value\":1,\"account_fx\":1,"
        "\"price_tick\":0.01,\"slippage_ticks\":0,\"fee_kind\":\"Percent\",\"fee_value\":0,"
        "\"quantity_grid\":null,\"close_execution\":\"NextEligiblePoint\","
        "\"max_abs_units\":null,\"max_open_lots\":null,\"allowed_open_directions\":3,"
        "\"initial_margin_fraction\":null}}\n");

    warmup = dir / "warmup.csv";
    {
        std::ostringstream csv;
        csv << "timestamp,open,high,low,close,volume\n";
        for (int i = 0; i < 360; ++i) {
            const auto& b = bars[static_cast<std::size_t>(i)];
            csv << b.timestamp << ',' << b.open << ',' << b.high << ',' << b.low << ','
                << b.close << ',' << b.volume << '\n';
        }
        write_text(warmup, csv.str());
    }
    feed = dir / "feed.jsonl";
    {
        std::ostringstream jsonl;
        for (int i = 360; i < 390; ++i) {
            const auto& b = bars[static_cast<std::size_t>(i)];
            jsonl << "{\"type\":\"bar\",\"bar\":{\"ts_open\":" << b.timestamp
                  << ",\"o\":" << b.open << ",\"h\":" << b.high << ",\"l\":" << b.low
                  << ",\"c\":" << b.close << ",\"v\":" << b.volume << "}}\n";
        }
        write_text(feed, jsonl.str());
    }
}

// Engine #1194: a clean end must commit the trailing-bar completion's actions
// and final report to the journal before delivery finishes, matching batch replay.
void check_live_stream_end_journal_and_report(const std::string& runner,
                                              const std::string& library,
                                              const std::vector<pf_bar_t>& bars,
                                              const BatchOracle& oracle) {
    TempDir tmp;
    fs::path config;
    fs::path warmup;
    fs::path feed;
    write_live_rth_inputs(tmp.path, bars, config, warmup, feed);

    const fs::path ledger = tmp.path / "orders.sqlite3";
    const fs::path trade_text = tmp.path / "trade-text.jsonl";

    const int rc = run_process({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", feed.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
        "--trade-text", trade_text.string(),
    });
    require(rc == 0, "issue-1194 live run exited with " + std::to_string(rc));

    std::string actions_out;
    const int actions_rc = run_process_capture({
        runner, "actions",
        "--ledger", ledger.string(),
    }, actions_out);
    require(actions_rc == 0, "pineforge-live actions exited with " + std::to_string(actions_rc));

    const auto action_lines = split_nonempty_lines(actions_out);
    require(action_lines.size() == 1,
            "issue-1194 expected 1 journal action for trailing-bar close (got "
            + std::to_string(action_lines.size()) + "): " + actions_out);

    const std::string& action = action_lines[0];
    require(has_json_token(action, "schema_version", "\"pineforge-native-order-action/v1\""),
            "journal action schema_version mismatch: " + action);
    require(has_json_token(action, "event", "\"order_action\""),
            "journal action event mismatch: " + action);
    require(has_json_token(action, "timeframe", "\"60\""),
            "journal action timeframe mismatch: " + action);
    require(action.find("\"order\":{") != std::string::npos,
            "journal action missing order object: " + action);
    require(has_json_token(action, "id", "\"" + oracle.exit_id + "\""),
            "journal action order.id does not match batch exit_id: " + action);
    require(has_json_token(action, "comment", "\"" + oracle.exit_comment + "\""),
            "journal action order.comment does not match batch exit_comment: " + action);
    require(has_json_token(action, "action", "\"sell\""),
            "journal action order.action mismatch for long flatten: " + action);
    require(has_json_token(action, "leg", "\"exit\""),
            "journal action order.leg mismatch: " + action);
    require(has_json_token(action, "contracts", "1"),
            "journal action order.contracts mismatch: " + action);
    require(has_json_token(action, "reduce_only", "true"),
            "journal action order.reduce_only mismatch: " + action);
    require(has_json_token(action, "entry_incarnation", std::to_string(oracle.entry_incarnation)),
            "journal action order.entry_incarnation does not match batch: " + action);

    std::string report_out;
    const int report_rc = run_process_capture({
        runner, "report",
        "--ledger", ledger.string(),
    }, report_out);
    require(report_rc == 0, "pineforge-live report exited with " + std::to_string(report_rc));
    require(!report_out.empty() && report_out.front() == '{',
            "pineforge-live report did not return a JSON object: " + report_out);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3, "usage: test_issue_1165_live_stream_end <pineforge-live> <strategy.so>");
        const std::string runner = argv[1];
        const std::string library = argv[2];
        const auto bars = make_rth_day();
        auto batch_bars = bars;
        const BatchOracle oracle = check_batch_oracle(library, batch_bars);

        TempDir tmp;
        fs::path config;
        fs::path warmup;
        fs::path feed;
        write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
        const fs::path ledger = tmp.path / "orders.sqlite3";
        const fs::path trade_text = tmp.path / "trade-text.jsonl";

        const int rc = run_process({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--trade-text", trade_text.string(),
        });
        require(rc == 0, "pineforge-live exited with " + std::to_string(rc));

        const std::string companion = read_text(trade_text);
        require(companion.find("\"counts\":{\"T\":1}") != std::string::npos,
                "pineforge-live did not seal trailing bucket via strategy_stream_end: " + companion);
        require(companion.find(",0,1,\"rth-open\",\"rth-close\",\"open-0930\",\"close-tail\"]")
                != std::string::npos,
                "trade-text row does not match batch close on trailing bucket: " + companion);

        check_live_stream_end_journal_and_report(runner, library, bars, oracle);
        std::puts("test_issue_1165_live_stream_end: OK");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL test_issue_1165_live_stream_end: %s\n", error.what());
        return 1;
    }
}
