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

void check_batch_oracle(const std::string& library_path, std::vector<pf_bar_t>& bars) {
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
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3, "usage: test_issue_1165_live_stream_end <pineforge-live> <strategy.so>");
        const std::string runner = argv[1];
        const std::string library = argv[2];
        auto bars = make_rth_day();
        check_batch_oracle(library, bars);

        TempDir tmp;
        const fs::path config = tmp.path / "native.json";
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

        const fs::path warmup = tmp.path / "warmup.csv";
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
        const fs::path feed = tmp.path / "feed.jsonl";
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
        std::puts("test_issue_1165_live_stream_end: OK");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL test_issue_1165_live_stream_end: %s\n", error.what());
        return 1;
    }
}
