// SPDX-License-Identifier: Apache-2.0
// Engine #1165 (a): pineforge-live must call strategy_stream_end at the end of
// a live run so a trailing session-closed bucket seals and matches batch replay.
#include <pineforge/pineforge.h>

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iterator>
#include <locale>
#include <map>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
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

struct ProcessResult {
    int exit_code = -1;
    std::string stdout_text;
    std::string stderr_text;
};

ProcessResult run_process_capture_both(const std::vector<std::string>& args,
                                       const fs::path& stdin_file = {}) {
    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    require(::pipe(out_pipe) == 0, "stdout pipe failed");
    struct CloseFd {
        int fd;
        ~CloseFd() { if (fd >= 0) ::close(fd); }
    };
    CloseFd out_r{out_pipe[0]}, out_w{out_pipe[1]};
    require(::pipe(err_pipe) == 0, "stderr pipe failed");
    CloseFd err_r{err_pipe[0]}, err_w{err_pipe[1]};

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    require(pid >= 0, "fork failed");
    if (pid == 0) {
        ::close(out_pipe[0]);
        ::close(err_pipe[0]);
        if (!stdin_file.empty()) {
            int in_fd = -1;
            do {
                in_fd = ::open(stdin_file.c_str(), O_RDONLY);
            } while (in_fd < 0 && errno == EINTR);
            if (in_fd < 0) ::_exit(125);
            while (::dup2(in_fd, STDIN_FILENO) < 0) {
                if (errno != EINTR) ::_exit(125);
            }
            ::close(in_fd);
        }
        while (::dup2(out_pipe[1], STDOUT_FILENO) < 0) {
            if (errno != EINTR) ::_exit(126);
        }
        while (::dup2(err_pipe[1], STDERR_FILENO) < 0) {
            if (errno != EINTR) ::_exit(126);
        }
        ::close(out_pipe[1]);
        ::close(err_pipe[1]);
        ::execv(argv[0], argv.data());
        ::_exit(127);
    }
    ::close(out_w.fd);
    out_w.fd = -1;
    ::close(err_w.fd);
    err_w.fd = -1;

    ProcessResult result;
    bool out_open = true;
    bool err_open = true;
    char buf[4096];
    while (out_open || err_open) {
        pollfd fds[2]{};
        int map_idx[2]{-1, -1};
        nfds_t count = 0;
        if (out_open) {
            fds[count] = {out_r.fd, POLLIN, 0};
            map_idx[count++] = 0;
        }
        if (err_open) {
            fds[count] = {err_r.fd, POLLIN, 0};
            map_idx[count++] = 1;
        }
        const int ready = ::poll(fds, count, -1);
        if (ready < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error("poll child pipes failed");
        }
        for (nfds_t i = 0; i < count; ++i) {
            if ((fds[i].revents & (POLLIN | POLLHUP | POLLERR)) == 0) continue;
            const int fd = map_idx[i] == 0 ? out_r.fd : err_r.fd;
            const ssize_t n = ::read(fd, buf, sizeof(buf));
            if (n < 0) {
                if (errno == EINTR) continue;
                throw std::runtime_error("read from child pipe failed");
            }
            if (n == 0) {
                if (map_idx[i] == 0) out_open = false;
                else err_open = false;
            } else {
                if (map_idx[i] == 0) result.stdout_text.append(buf, static_cast<std::size_t>(n));
                else result.stderr_text.append(buf, static_cast<std::size_t>(n));
            }
        }
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::runtime_error("waitpid failed");
    }
    require(WIFEXITED(status), "child terminated abnormally");
    result.exit_code = WEXITSTATUS(status);
    return result;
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

struct MiniJson {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    std::string text;
    std::vector<MiniJson> items;
    std::map<std::string, MiniJson> members;

    const MiniJson& at(const std::string& key) const {
        require(kind == Kind::Object, "expected JSON object for key " + key);
        const auto it = members.find(key);
        require(it != members.end(), "missing JSON key: " + key);
        return it->second;
    }
    bool has(const std::string& key) const {
        return kind == Kind::Object && members.find(key) != members.end();
    }
    std::int64_t as_int() const {
        require(kind == Kind::Number, "expected JSON number for integer");
        std::size_t used = 0;
        const long long value = std::stoll(text, &used, 10);
        require(used == text.size(), "non-integer JSON number: " + text);
        return static_cast<std::int64_t>(value);
    }
    double as_double() const {
        require(kind == Kind::Number, "expected JSON number");
        std::istringstream in(text);
        in.imbue(std::locale::classic());
        double value = 0.0;
        in >> value;
        require(static_cast<bool>(in) && in.eof(), "invalid JSON number: " + text);
        return value;
    }
    const std::string& as_string() const {
        require(kind == Kind::String, "expected JSON string");
        return text;
    }
    bool as_bool() const {
        require(kind == Kind::Bool, "expected JSON bool");
        return boolean;
    }
};

class MiniJsonParser {
public:
    explicit MiniJsonParser(const std::string& input) : s_(input) {}

    MiniJson parse() {
        skip_ws();
        MiniJson v = parse_value();
        skip_ws();
        require(pos_ == s_.size(), "trailing characters in JSON");
        return v;
    }

private:
    const std::string& s_;
    std::size_t pos_ = 0;

    void skip_ws() {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }
    char peek() const {
        require(pos_ < s_.size(), "unexpected end of JSON");
        return s_[pos_];
    }
    MiniJson parse_value() {
        skip_ws();
        const char c = peek();
        if (c == '{') return parse_object();
        if (c == '[') return parse_array();
        if (c == '"') {
            MiniJson v;
            v.kind = MiniJson::Kind::String;
            v.text = parse_string();
            return v;
        }
        if (c == 't') {
            require(s_.compare(pos_, 4, "true") == 0, "invalid JSON literal");
            pos_ += 4;
            MiniJson v;
            v.kind = MiniJson::Kind::Bool;
            v.boolean = true;
            return v;
        }
        if (c == 'f') {
            require(s_.compare(pos_, 5, "false") == 0, "invalid JSON literal");
            pos_ += 5;
            MiniJson v;
            v.kind = MiniJson::Kind::Bool;
            v.boolean = false;
            return v;
        }
        if (c == 'n') {
            require(s_.compare(pos_, 4, "null") == 0, "invalid JSON literal");
            pos_ += 4;
            return MiniJson{};
        }
        return parse_number();
    }
    std::string parse_string() {
        require(peek() == '"', "expected string quote");
        ++pos_;
        std::string out;
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return out;
            if (c == '\\') {
                require(pos_ < s_.size(), "unterminated string escape");
                const char esc = s_[pos_++];
                if (esc == '"' || esc == '\\' || esc == '/') out.push_back(esc);
                else if (esc == 'b') out.push_back('\b');
                else if (esc == 'f') out.push_back('\f');
                else if (esc == 'n') out.push_back('\n');
                else if (esc == 'r') out.push_back('\r');
                else if (esc == 't') out.push_back('\t');
                else if (esc == 'u') {
                    require(pos_ + 4 <= s_.size(), "short unicode escape");
                    pos_ += 4;
                    out.push_back('?');
                } else {
                    throw std::runtime_error("unknown JSON escape");
                }
            } else {
                out.push_back(c);
            }
        }
        throw std::runtime_error("unterminated JSON string");
    }
    MiniJson parse_number() {
        const std::size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        require(pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_])),
                "invalid JSON number");
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            require(pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_])),
                    "invalid JSON fraction");
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            require(pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_])),
                    "invalid JSON exponent");
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        MiniJson v;
        v.kind = MiniJson::Kind::Number;
        v.text = s_.substr(start, pos_ - start);
        return v;
    }
    MiniJson parse_array() {
        ++pos_;
        MiniJson v;
        v.kind = MiniJson::Kind::Array;
        skip_ws();
        if (peek() == ']') {
            ++pos_;
            return v;
        }
        for (;;) {
            v.items.push_back(parse_value());
            skip_ws();
            const char c = peek();
            ++pos_;
            if (c == ']') return v;
            require(c == ',', "expected comma in JSON array");
        }
    }
    MiniJson parse_object() {
        ++pos_;
        MiniJson v;
        v.kind = MiniJson::Kind::Object;
        skip_ws();
        if (peek() == '}') {
            ++pos_;
            return v;
        }
        for (;;) {
            skip_ws();
            std::string key = parse_string();
            skip_ws();
            require(peek() == ':', "expected colon in JSON object");
            ++pos_;
            v.members[std::move(key)] = parse_value();
            skip_ws();
            const char c = peek();
            ++pos_;
            if (c == '}') return v;
            require(c == ',', "expected comma in JSON object");
        }
    }
};

MiniJson parse_mini_json(const std::string& input) {
    return MiniJsonParser(input).parse();
}

bool double_equal(double a, double b) {
    return std::isfinite(a) && std::isfinite(b) &&
           std::abs(a - b) <= 1e-9 * std::max(1.0, std::max(std::abs(a), std::abs(b)));
}

std::uint64_t ledger_disk_bytes(const fs::path& ledger) {
    std::uint64_t total = 0;
    for (const char* suffix : {"", "-wal", "-shm"}) {
        std::error_code ec;
        const fs::path p(ledger.string() + suffix);
        if (fs::exists(p, ec)) {
            const auto sz = fs::file_size(p, ec);
            if (!ec) total += static_cast<std::uint64_t>(sz);
        }
    }
    return total;
}

struct BatchOracle {
    int script_bars_processed = 0;
    int total_trades = 0;
    int open_at_end = 0;
    std::string entry_id;
    std::string exit_id;
    std::string exit_comment;
    std::uint64_t entry_incarnation = 0;
    double entry_price = 0.0;
    double exit_price = 0.0;
    double qty = 0.0;
    double pnl = 0.0;
    std::int64_t entry_time = 0;
    std::int64_t exit_time = 0;
    double net_profit = 0.0;
    std::int64_t equity_curve_len = 0;
    std::int64_t last_equity_time_ms = 0;
    double last_equity = 0.0;
    double last_open_profit = 0.0;
};

pf_bar_t make_next_session_open_bar() {
    // Tue 2025-06-03 09:30 UTC (first bar of the next RTH session).
    constexpr std::int64_t kNextDayOpenMs = 1748856600000LL + 86400000LL;
    const double px = 100.0 + 390.0 * 0.25;
    return {px, px + 0.5, px - 0.5, px + 0.25, 10.0, kNextDayOpenMs};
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

    require(bars.size() != 390 || report.script_bars_processed == 7,
            "batch expected 7 hourly RTH bars");
    require(report.total_trades == 1 && report.trades_len == 1, "batch expected 1 closed trade");
    require(report.trades[0].open_at_end == 0, "batch trade must be closed on trailing bucket");
    require(report.equity_curve_len > 0 && report.equity_curve != nullptr,
            "batch expected non-empty equity curve");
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
    oracle.entry_price = report.trades[0].entry_price;
    oracle.exit_price = report.trades[0].exit_price;
    oracle.qty = report.trades[0].qty;
    oracle.pnl = report.trades[0].pnl;
    oracle.entry_time = report.trades[0].entry_time;
    oracle.exit_time = report.trades[0].exit_time;
    oracle.net_profit = report.net_profit;
    oracle.equity_curve_len = report.equity_curve_len;
    const auto& last_eq = report.equity_curve[report.equity_curve_len - 1];
    oracle.last_equity_time_ms = last_eq.time_ms;
    oracle.last_equity = last_eq.equity;
    oracle.last_open_profit = last_eq.open_profit;
    return oracle;
}

// The rows hold what the end of the run does. So the day's last bar has to wait at the close:
// the feed says that it sends closing prints, and none comes.
void write_live_rth_inputs(const fs::path& dir, const std::vector<pf_bar_t>& bars,
                           fs::path& config, fs::path& warmup, fs::path& feed,
                           bool closing_prints = true) {
    config = dir / "native.json";
    write_text(config, std::string(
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
        "\"initial_margin_fraction\":null")
        + (closing_prints ? ",\"closing_prints\":true" : "") + "}}\n");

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

void write_feed_bars(const fs::path& feed, const std::vector<pf_bar_t>& bars,
                     std::size_t begin_idx, std::size_t end_idx) {
    std::ostringstream jsonl;
    for (std::size_t i = begin_idx; i < end_idx; ++i) {
        const auto& b = bars[i];
        jsonl << "{\"type\":\"bar\",\"bar\":{\"ts_open\":" << b.timestamp
              << ",\"o\":" << b.open << ",\"h\":" << b.high << ",\"l\":" << b.low
              << ",\"c\":" << b.close << ",\"v\":" << b.volume << "}}\n";
    }
    write_text(feed, jsonl.str());
}

void check_trade_matches_oracle(const MiniJson& tr, const BatchOracle& oracle,
                                const std::string& label) {
    require(tr.at("open_at_end").as_int() == oracle.open_at_end,
            label + ": open_at_end mismatch");
    require(double_equal(tr.at("entry_price").as_double(), oracle.entry_price),
            label + ": entry_price mismatch");
    require(double_equal(tr.at("exit_price").as_double(), oracle.exit_price),
            label + ": exit_price mismatch");
    require(double_equal(tr.at("qty").as_double(), oracle.qty),
            label + ": qty mismatch");
    require(double_equal(tr.at("pnl").as_double(), oracle.pnl),
            label + ": pnl mismatch");
    require(tr.at("entry_time").as_int() == oracle.entry_time,
            label + ": entry_time mismatch");
    require(tr.at("exit_time").as_int() == oracle.exit_time,
            label + ": exit_time mismatch");
}

std::string with_report_snippet(const std::string& msg, const std::string& raw_json) {
    return msg + " | report: " + raw_json.substr(0, 1500);
}

void check_report_matches_oracle(const std::string& raw_json, const BatchOracle& oracle,
                                 const std::string& label) {
    try {
        const MiniJson doc = parse_mini_json(raw_json);
        const auto& rep = doc.at("report");
        require(rep.at("total_trades").as_int() == oracle.total_trades,
                label + ": total_trades mismatch");
        require(rep.at("trades_len").as_int() == 1,
                label + ": trades_len mismatch");
        require(rep.at("script_bars_processed").as_int() == oracle.script_bars_processed,
                label + ": script_bars_processed mismatch");
        require(double_equal(rep.at("net_profit").as_double(), oracle.net_profit),
                label + ": net_profit mismatch");
        const auto& trades = rep.at("trades");
        require(trades.items.size() == 1, label + ": expected 1 trade");
        std::size_t closed_count = 0;
        for (const auto& tr : trades.items) {
            if (tr.at("open_at_end").as_int() == 0) ++closed_count;
        }
        require(closed_count == 1, label + ": expected 1 closed trade row in report.trades");
        check_trade_matches_oracle(trades.items[0], oracle, label + " trades[0]");
        const auto& curve = rep.at("equity_curve");
        require(!curve.items.empty()
                    && static_cast<std::int64_t>(curve.items.size()) == oracle.equity_curve_len,
                label + ": equity_curve length mismatch");
        const auto& last_pt = curve.items.back();
        require(last_pt.at("time_ms").as_int() == oracle.last_equity_time_ms,
                label + ": last equity time_ms mismatch");
        require(double_equal(last_pt.at("equity").as_double(), oracle.last_equity),
                label + ": last equity value mismatch");
        require(double_equal(last_pt.at("open_profit").as_double(), oracle.last_open_profit),
                label + ": last open_profit mismatch");
    } catch (const std::exception& e) {
        throw std::runtime_error(with_report_snippet(e.what(), raw_json));
    }
}

void check_report_is_open(const std::string& raw_json, const std::string& label) {
    try {
        const MiniJson doc = parse_mini_json(raw_json);
        const auto& rep = doc.at("report");
        require(rep.at("total_trades").as_int() == 0,
                label + ": expected total_trades == 0");
        require(doc.at("closed_trades").items.empty(),
                label + ": expected empty top-level closed_trades");
        const auto& trades = rep.at("trades");
        std::size_t closed_rows = 0;
        for (const auto& tr : trades.items) {
            if (tr.at("open_at_end").as_int() == 0) ++closed_rows;
        }
        require(closed_rows == 0,
                label + ": expected no closed trade row in report.trades");
        require(rep.at("script_bars_processed").as_int() == 6,
                label + ": expected 6 script bars before trailing bucket ends");
        const auto& curve = rep.at("equity_curve");
        require(!curve.items.empty(),
                label + ": expected non-empty equity_curve");
        const double open_profit = doc.at("open_profit").as_double();
        // Source: derived: rules :259, :202, the last close is above the one-unit entry at 115.
        require(open_profit > 0.0,
                label + ": expected positive open_profit for open position");
        // Source: derived: rules-o :253 (6e), lines 528-529,632,647,753-759; expectation corrected: 0 -> 75, because the mark uses the chart close.
        require(double_equal(curve.items.back().at("open_profit").as_double(), (100.0 + 360 * 0.25) - 115.0),
                label + ": expected the open gain at the sixth hourly close");
        const double equity = doc.at("equity").as_double();
        // Source: derived: rules-o :253 (6e), lines 528-529,637,647,753-759; expectation corrected: 10000 -> 10075, because the mark uses the chart close.
        require(double_equal(curve.items.back().at("equity").as_double(), 10000.0 + ((100.0 + 360 * 0.25) - 115.0)),
                label + ": expected capital plus the open gain at the sixth hourly close");
        // Source: derived: rules :259, :202, the open gain raises the final equity above 10000.
        require(equity > 10000.0,
                label + ": expected equity above initial capital for open position");
        require(double_equal(equity, 10000.0 + open_profit),
                label + ": closing equity must include the open gain once");
    } catch (const std::exception& e) {
        throw std::runtime_error(with_report_snippet(e.what(), raw_json));
    }
}

void check_exit_action_matches_oracle(const std::string& action, const BatchOracle& oracle,
                                      const std::string& label) {
    require(has_json_token(action, "schema_version", "\"pineforge-native-order-action/v1\""),
            label + ": schema_version mismatch: " + action);
    require(has_json_token(action, "event", "\"order_action\""),
            label + ": event mismatch: " + action);
    require(has_json_token(action, "id", "\"" + oracle.exit_id + "\""),
            label + ": order.id mismatch: " + action);
    require(has_json_token(action, "comment", "\"" + oracle.exit_comment + "\""),
            label + ": order.comment mismatch: " + action);
    require(has_json_token(action, "action", "\"sell\""),
            label + ": order.action mismatch: " + action);
    require(has_json_token(action, "leg", "\"exit\""),
            label + ": order.leg mismatch: " + action);
    require(has_json_token(action, "reduce_only", "true"),
            label + ": order.reduce_only mismatch: " + action);
    require(has_json_token(action, "entry_incarnation", std::to_string(oracle.entry_incarnation)),
            label + ": entry_incarnation mismatch: " + action);
    const MiniJson parsed = parse_mini_json(action);
    const auto& order = parsed.at("order");
    require(double_equal(order.at("price").as_double(), oracle.exit_price),
            label + ": order.price mismatch: " + action);
    require(double_equal(order.at("contracts").as_double(), oracle.qty),
            label + ": order.contracts mismatch: " + action);
}

class LoopbackReceiver {
public:
    std::vector<std::string> bodies;

    explicit LoopbackReceiver(std::size_t max_requests = 1) : max_requests_(max_requests) {
        listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
        require(listener_ >= 0, "receiver socket failed");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(listener_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listener_, 8) != 0) {
            ::close(listener_);
            listener_ = -1;
            throw std::runtime_error("receiver bind or listen failed");
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(listener_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            ::close(listener_);
            listener_ = -1;
            throw std::runtime_error("receiver getsockname failed");
        }
        port_ = ntohs(addr.sin_port);
        thread_ = std::thread([this] { serve(); });
    }
    ~LoopbackReceiver() {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
        if (listener_ >= 0) ::close(listener_);
    }
    std::string url() const {
        return "http://127.0.0.1:" + std::to_string(port_) + "/events";
    }
    void stop() {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
        if (listener_ >= 0) {
            ::close(listener_);
            listener_ = -1;
        }
        require(error_.empty(), "receiver error: " + error_);
    }

private:
    int listener_ = -1;
    unsigned short port_ = 0;
    std::size_t max_requests_ = 1;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    std::string error_;

    static std::string read_body(int client) {
        std::string request;
        std::size_t expected = std::string::npos;
        std::size_t body_offset = 0;
        std::size_t content_length = 0;
        while (expected == std::string::npos || request.size() < expected) {
            pollfd wait{client, POLLIN, 0};
            const int rc = ::poll(&wait, 1, 5000);
            if (rc < 0 && errno == EINTR) continue;
            if (rc <= 0) throw std::runtime_error("receiver client poll failed");
            char buffer[4096];
            const auto count = ::recv(client, buffer, sizeof(buffer), 0);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) throw std::runtime_error("receiver recv failed");
            request.append(buffer, static_cast<std::size_t>(count));
            if (expected != std::string::npos) continue;
            const auto end = request.find("\r\n\r\n");
            if (end == std::string::npos) continue;
            std::string headers = request.substr(0, end);
            std::transform(headers.begin(), headers.end(), headers.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            const auto pos = headers.find("\r\ncontent-length:");
            if (pos != std::string::npos) {
                content_length = static_cast<std::size_t>(std::stoull(headers.substr(pos + 17)));
            }
            body_offset = end + 4;
            expected = body_offset + content_length;
        }
        return request.substr(body_offset, content_length);
    }

    void serve() noexcept {
        try {
            while (bodies.size() < max_requests_ && !stop_.load()) {
                pollfd wait{listener_, POLLIN, 0};
                const int rc = ::poll(&wait, 1, 50);
                if (rc < 0) {
                    if (errno == EINTR) continue;
                    throw std::runtime_error("receiver accept poll failed");
                }
                if (rc == 0) continue;
                const int client = ::accept(listener_, nullptr, nullptr);
                if (client < 0) {
                    if (errno == EINTR) continue;
                    throw std::runtime_error("receiver accept failed");
                }
#ifdef SO_NOSIGPIPE
                int enabled = 1;
                ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
                bodies.push_back(read_body(client));
                const std::string reply =
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
                std::size_t sent = 0;
                while (sent < reply.size()) {
                    const auto count = ::send(client, reply.data() + sent, reply.size() - sent,
#ifdef MSG_NOSIGNAL
                                              MSG_NOSIGNAL
#else
                                              0
#endif
                    );
                    if (count < 0 && errno == EINTR) continue;
                    if (count <= 0) break;
                    sent += static_cast<std::size_t>(count);
                }
                ::close(client);
            }
        } catch (const std::exception& e) {
            error_ = e.what();
        }
    }
};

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
        "--feed-complete",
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

void row_r0(const std::string& runner, const std::string& library,
            const std::vector<pf_bar_t>& bars) {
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
        "--feed-complete",
    });
    require(rc == 0, "pineforge-live exited with " + std::to_string(rc));

    const std::string companion = read_text(trade_text);
    require(companion.find("\"counts\":{\"T\":1}") != std::string::npos,
            "pineforge-live did not seal trailing bucket via strategy_stream_end: " + companion);
    require(companion.find(",0,1,\"rth-open\",\"rth-close\",\"open-0930\",\"close-tail\"]")
            != std::string::npos,
            "trade-text row does not match batch close on trailing bucket: " + companion);
}

void row_r2(const std::string& runner, const std::string& library,
            const std::vector<pf_bar_t>& bars, const BatchOracle& oracle) {
    TempDir tmp;
    fs::path config, warmup, feed;
    write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
    const fs::path ledger = tmp.path / "orders.sqlite3";
    const fs::path trade_text = tmp.path / "trade-text.jsonl";

    const auto run_res = run_process_capture_both({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", feed.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
        "--trade-text", trade_text.string(),
        "--feed-complete",
    });
    require(run_res.exit_code == 0,
            "r2 live run exited with " + std::to_string(run_res.exit_code) + ": " + run_res.stderr_text);

    std::string report_out;
    const int rep_rc = run_process_capture({runner, "report", "--ledger", ledger.string()}, report_out);
    require(rep_rc == 0, "r2 report exited with " + std::to_string(rep_rc));
    check_report_matches_oracle(report_out, oracle, "r2 report");

    const std::string companion = read_text(trade_text);
    require(companion.find("\"" + oracle.entry_id + "\",\"" + oracle.exit_id + "\"") != std::string::npos
                && companion.find("\"" + oracle.exit_comment + "\"") != std::string::npos,
            "r2 trade-text missing batch entry_id/exit_id/exit_comment");
}

void row_r3(const std::string& runner, const std::string& library,
            const std::vector<pf_bar_t>& bars, const BatchOracle& oracle) {
    // Full report-jsonl mode.
    {
        TempDir tmp;
        fs::path config, warmup, feed;
        write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
        const fs::path ledger = tmp.path / "orders-full.sqlite3";

        const auto run_res = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--report-jsonl=full",
            "--feed-complete",
        });
        require(run_res.exit_code == 0,
                "r3 full run exited with " + std::to_string(run_res.exit_code) + ": " + run_res.stderr_text);
        const auto lines = split_nonempty_lines(run_res.stdout_text);
        require(lines.size() >= 2,
                with_report_snippet("r3 full expected report lines plus summary", run_res.stdout_text));
        const std::string& last_report_text = lines[lines.size() - 2];
        try {
            const MiniJson last_report = parse_mini_json(last_report_text);
            require(last_report.at("schema_version").as_string() == "pineforge-native-report/v1",
                    "r3 full last report line schema mismatch");
            require(last_report.at("input_cursor").as_int() == 31,
                    "r3 full last report line input_cursor mismatch");
        } catch (const std::exception& e) {
            throw std::runtime_error(with_report_snippet(e.what(), last_report_text));
        }
        check_report_matches_oracle(last_report_text, oracle, "r3 full last report");
    }
    // Delta-v2 report-jsonl mode.
    {
        TempDir tmp;
        fs::path config, warmup, feed;
        write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
        const fs::path ledger = tmp.path / "orders-delta-v2.sqlite3";

        const auto run_res = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--report-jsonl=delta-v2",
            "--feed-complete",
        });
        require(run_res.exit_code == 0,
                "r3 delta-v2 run exited with " + std::to_string(run_res.exit_code) + ": " + run_res.stderr_text);
        const auto lines = split_nonempty_lines(run_res.stdout_text);
        bool found_cursor_31 = false;
        for (const auto& line : lines) {
            try {
                const MiniJson doc = parse_mini_json(line);
                if (!doc.has("schema_version") ||
                    doc.at("schema_version").as_string() != "pineforge-native-report-delta/v2") {
                    continue;
                }
                if (doc.has("input_cursor") && doc.at("input_cursor").as_int() == 31) {
                    found_cursor_31 = true;
                    const auto& arrays = doc.at("arrays");
                    const auto& trades = arrays.at("trades").at("items");
                    require(!trades.items.empty(), "r3 delta-v2 cursor 31 missing trades item");
                    check_trade_matches_oracle(trades.items.back(), oracle, "r3 delta-v2 trades");
                }
            } catch (const std::exception& e) {
                throw std::runtime_error(with_report_snippet(e.what(), line));
            }
        }
        require(found_cursor_31,
                with_report_snippet("r3 delta-v2 missing input_cursor 31 line", run_res.stdout_text));

        std::string report_out;
        const int rep_rc = run_process_capture({runner, "report", "--ledger", ledger.string()}, report_out);
        require(rep_rc == 0, "r3 delta-v2 report exited with " + std::to_string(rep_rc));
        check_report_matches_oracle(report_out, oracle, "r3 delta-v2 report");
    }
}

void row_r4(const std::string& runner, const std::string& library,
            const std::vector<pf_bar_t>& bars, const BatchOracle& oracle) {
    TempDir tmp;
    fs::path config, warmup, feed;
    write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
    const fs::path ledger = tmp.path / "orders.sqlite3";

    LoopbackReceiver receiver(1);
    const auto run_res = run_process_capture_both({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", feed.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
        "--webhook-url", receiver.url(),
        "--allow-insecure-http",
        "--feed-complete",
    });
    require(run_res.exit_code == 0,
            "r4 delivery run exited with " + std::to_string(run_res.exit_code) + ": " + run_res.stderr_text);
    receiver.stop();

    std::string actions_out;
    const int act_rc = run_process_capture({runner, "actions", "--ledger", ledger.string()}, actions_out);
    require(act_rc == 0, "r4 actions exited with " + std::to_string(act_rc));
    const auto action_lines = split_nonempty_lines(actions_out);
    require(action_lines.size() == 1, "r4 expected 1 journal action");
    require(receiver.bodies.size() == 1,
            "r4 expected 1 delivered request body (got " + std::to_string(receiver.bodies.size()) + ")");
    require(receiver.bodies[0] == action_lines[0],
            "r4 delivered request body differs from journal payload");
    check_exit_action_matches_oracle(receiver.bodies[0], oracle, "r4 delivered body");

    const auto out_lines = split_nonempty_lines(run_res.stdout_text);
    require(!out_lines.empty(), "r4 missing final JSON summary");
    const MiniJson summary = parse_mini_json(out_lines.back());
    require(summary.at("webhooks_pending").as_int() == 0,
            "r4 expected zero undelivered webhooks in final JSON");
    require(summary.at("webhooks_delivered").as_int() == 1,
            "r4 expected 1 webhooks_delivered in final JSON");
    require(summary.at("inputs_committed").as_int() == 31,
            "r4 expected inputs_committed == 31");
}

void row_r5(const std::string& runner, const std::string& library,
            const std::vector<pf_bar_t>& bars) {
    TempDir tmp;
    fs::path config, warmup, feed;
    write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
    const fs::path ledger = tmp.path / "orders.sqlite3";
    const fs::path trade_text_1 = tmp.path / "trade-text-1.jsonl";

    const auto run1 = run_process_capture_both({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", feed.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
        "--trade-text", trade_text_1.string(),
    });
    require(run1.exit_code == 0,
            "r5 default run exited with " + std::to_string(run1.exit_code) + ": " + run1.stderr_text);
    const auto out1_lines = split_nonempty_lines(run1.stdout_text);
    require(!out1_lines.empty(), "r5 default run missing summary");
    require(parse_mini_json(out1_lines.back()).at("inputs_committed").as_int() == 30,
            "r5 default run expected inputs_committed == 30");

    std::string actions1;
    require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, actions1) == 0,
            "r5 actions after default end failed");
    require(split_nonempty_lines(actions1).empty(),
            "r5 default end must leave journal empty, got: " + actions1);

    std::string report1;
    require(run_process_capture({runner, "report", "--ledger", ledger.string()}, report1) == 0,
            "r5 report after default end failed");
    check_report_is_open(report1, "r5 default report");

    const std::string companion1 = read_text(trade_text_1);
    require(companion1.find("rth-close") == std::string::npos,
            "r5 default end trade-text must hold no rth-close row: " + companion1);

    std::vector<pf_bar_t> bars_391 = bars;
    bars_391.push_back(make_next_session_open_bar());
    auto batch_391 = bars_391;
    const BatchOracle oracle_391 = check_batch_oracle(library, batch_391);

    const fs::path feed_31 = tmp.path / "feed-31.jsonl";
    write_feed_bars(feed_31, bars_391, 360, 391);
    const fs::path trade_text_2 = tmp.path / "trade-text-2.jsonl";

    const auto run2 = run_process_capture_both({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", feed_31.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
        "--trade-text", trade_text_2.string(),
    });
    require(run2.exit_code == 0,
            "r5 continuation run exited with " + std::to_string(run2.exit_code) + ": " + run2.stderr_text);

    std::string actions2;
    require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, actions2) == 0,
            "r5 actions after continuation failed");
    const auto action2_lines = split_nonempty_lines(actions2);
    require(action2_lines.size() == 1,
            "r5 continuation expected 1 journal action, got " + std::to_string(action2_lines.size()));
    check_exit_action_matches_oracle(action2_lines[0], oracle_391, "r5 continuation action");

    std::string report2;
    require(run_process_capture({runner, "report", "--ledger", ledger.string()}, report2) == 0,
            "r5 report after continuation failed");
    check_report_matches_oracle(report2, oracle_391, "r5 continuation report");
}

void row_r6(const std::string& runner, const std::string& library,
            const std::vector<pf_bar_t>& bars, const BatchOracle& oracle) {
    TempDir tmp;
    fs::path config, warmup, feed;
    write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
    const fs::path ledger = tmp.path / "orders.sqlite3";

    const auto run_res = run_process_capture_both({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", feed.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
        "--feed-complete",
    });
    require(run_res.exit_code == 0,
            "r6 run exited with " + std::to_string(run_res.exit_code) + ": " + run_res.stderr_text);
    const auto out_lines = split_nonempty_lines(run_res.stdout_text);
    require(!out_lines.empty(), "r6 missing final JSON summary");
    require(parse_mini_json(out_lines.back()).at("inputs_committed").as_int() == 31,
            "r6 expected inputs_committed == 31");

    std::string report_30;
    require(run_process_capture({runner, "report", "--ledger", ledger.string(), "--at-input", "30"},
                                report_30) == 0,
            "r6 report --at-input 30 failed");
    try {
        const MiniJson doc_30 = parse_mini_json(report_30);
        require(doc_30.at("input_cursor").as_int() == 30, "r6 at-input 30 cursor mismatch");
    } catch (const std::exception& e) {
        throw std::runtime_error(with_report_snippet(e.what(), report_30));
    }
    check_report_is_open(report_30, "r6 at-input 30");

    std::string report_final;
    require(run_process_capture({runner, "report", "--ledger", ledger.string()}, report_final) == 0,
            "r6 final report failed");
    try {
        const MiniJson doc_final = parse_mini_json(report_final);
        require(doc_final.at("input_cursor").as_int() == 31, "r6 final report cursor mismatch");
    } catch (const std::exception& e) {
        throw std::runtime_error(with_report_snippet(e.what(), report_final));
    }
    check_report_matches_oracle(report_final, oracle, "r6 final report");
}

void row_r7(const std::string& runner, const std::string& library,
            const std::vector<pf_bar_t>& bars) {
    TempDir tmp;
    fs::path config, warmup, feed;
    write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
    const fs::path ledger = tmp.path / "orders.sqlite3";

    const auto init_res = run_process_capture_both({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", feed.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
        "--feed-complete",
    });
    require(init_res.exit_code == 0,
            "r7 initial run exited with " + std::to_string(init_res.exit_code) + ": " + init_res.stderr_text);

    std::string base_actions;
    require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, base_actions) == 0,
            "r7 base actions failed");
    require(split_nonempty_lines(base_actions).size() == 1, "r7 base expected 1 action");
    std::string base_report;
    require(run_process_capture({runner, "report", "--ledger", ledger.string()}, base_report) == 0,
            "r7 base report failed");

    // (a) Same 30 lines again, without and with --feed-complete.
    for (const bool with_flag : {false, true}) {
        std::vector<std::string> cmd = {
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
        };
        if (with_flag) cmd.push_back("--feed-complete");
        const auto res = run_process_capture_both(cmd);
        require(res.exit_code == 0,
                "r7(a) rerun exited with " + std::to_string(res.exit_code) + ": " + res.stderr_text);
        const auto lines = split_nonempty_lines(res.stdout_text);
        require(!lines.empty() && parse_mini_json(lines.back()).at("inputs_committed").as_int() == 31,
                "r7(a) expected inputs_committed == 31");
        std::string cur_actions, cur_report;
        require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, cur_actions) == 0,
                "r7(a) actions failed");
        require(run_process_capture({runner, "report", "--ledger", ledger.string()}, cur_report) == 0,
                "r7(a) report failed");
        require(cur_actions == base_actions, "r7(a) journal changed on replay");
        require(cur_report == base_report, "r7(a) report changed on replay");
    }

    // (b) First 10 lines only (prefix via stdin, keeping today's short-feed behaviour).
    const fs::path feed_10 = tmp.path / "feed-10.jsonl";
    write_feed_bars(feed_10, bars, 360, 370);
    for (const bool with_flag : {false, true}) {
        std::vector<std::string> cmd = {
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", "-",
            "--ledger", ledger.string(),
            "--mode", "bars",
        };
        if (with_flag) cmd.push_back("--feed-complete");
        const auto res = run_process_capture_both(cmd, feed_10);
        require(res.exit_code == 0,
                "r7(b) short prefix exited with " + std::to_string(res.exit_code) + ": " + res.stderr_text);
        std::string cur_actions, cur_report;
        require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, cur_actions) == 0,
                "r7(b) actions failed");
        require(run_process_capture({runner, "report", "--ledger", ledger.string()}, cur_report) == 0,
                "r7(b) report failed");
        require(cur_actions == base_actions, "r7(b) journal changed on short prefix");
        require(cur_report == base_report, "r7(b) report changed on short prefix");
    }

    // (c) 31 lines on a final ledger: refused before any write with exact message.
    std::vector<pf_bar_t> bars_391 = bars;
    bars_391.push_back(make_next_session_open_bar());
    const fs::path feed_31 = tmp.path / "feed-31.jsonl";
    write_feed_bars(feed_31, bars_391, 360, 391);
    const auto res_c = run_process_capture_both({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", feed_31.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
    });
    require(res_c.exit_code != 0, "r7(c) longer feed on final ledger must exit non-zero");
    const std::string expected_err =
        "pineforge-live: this ledger is final: its stream ended after input 30; start a new ledger to continue";
    const auto err_lines = split_nonempty_lines(res_c.stderr_text);
    bool found_exact_err = false;
    for (const auto& line : err_lines) {
        if (line == expected_err) {
            found_exact_err = true;
            break;
        }
    }
    require(found_exact_err, "r7(c) stderr mismatch; got: " + res_c.stderr_text);

    std::string after_actions, after_report;
    require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, after_actions) == 0,
            "r7(c) actions after refusal failed");
    require(run_process_capture({runner, "report", "--ledger", ledger.string()}, after_report) == 0,
            "r7(c) report after refusal failed");
    require(after_actions == base_actions, "r7(c) journal changed after refusal");
    require(after_report == base_report, "r7(c) report changed after refusal");
}

void row_r8(const std::string& runner, const std::string& library,
            const std::vector<pf_bar_t>& bars, const BatchOracle& oracle) {
    // Uninterrupted opt-in reference for journal comparison.
    std::string ref_actions;
    {
        TempDir ref_tmp;
        fs::path config, warmup, feed;
        write_live_rth_inputs(ref_tmp.path, bars, config, warmup, feed);
        const fs::path ref_ledger = ref_tmp.path / "ref.sqlite3";
        const auto ref_res = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ref_ledger.string(),
            "--mode", "bars",
            "--feed-complete",
        });
        require(ref_res.exit_code == 0,
                "r8 reference run exited with " + std::to_string(ref_res.exit_code) + ": " + ref_res.stderr_text);
        require(run_process_capture({runner, "actions", "--ledger", ref_ledger.string()}, ref_actions) == 0,
                "r8 reference actions failed");
    }

    // Resumable stop via --max-events 10 with --feed-complete.
    {
        TempDir tmp;
        fs::path config, warmup, feed;
        write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
        const fs::path ledger = tmp.path / "max-events.sqlite3";

        const auto part1 = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--max-events", "10",
            "--feed-complete",
        });
        require(part1.exit_code == 0,
                "r8 max-events run exited with " + std::to_string(part1.exit_code) + ": " + part1.stderr_text);
        const auto p1_lines = split_nonempty_lines(part1.stdout_text);
        require(!p1_lines.empty() && parse_mini_json(p1_lines.back()).at("inputs_committed").as_int() == 10,
                "r8 max-events expected inputs_committed == 10");

        std::string actions_mid;
        require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, actions_mid) == 0,
                "r8 mid actions failed");
        require(split_nonempty_lines(actions_mid).empty(),
                "r8 max-events must not commit stream end");

        const auto part2 = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--feed-complete",
        });
        require(part2.exit_code == 0,
                "r8 resume run exited with " + std::to_string(part2.exit_code) + ": " + part2.stderr_text);
        const auto p2_lines = split_nonempty_lines(part2.stdout_text);
        require(!p2_lines.empty() && parse_mini_json(p2_lines.back()).at("inputs_committed").as_int() == 31,
                "r8 resume expected inputs_committed == 31");

        std::string actions_final, report_final;
        require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, actions_final) == 0,
                "r8 final actions failed");
        require(actions_final == ref_actions, "r8 resumed journal differs from uninterrupted run");
        require(run_process_capture({runner, "report", "--ledger", ledger.string()}, report_final) == 0,
                "r8 final report failed");
        check_report_matches_oracle(report_final, oracle, "r8 resumed report");
    }

    // Resumable stop via --max-ledger-bytes with --feed-complete.
    {
        TempDir tmp;
        fs::path config, warmup, feed;
        write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
        const fs::path ledger = tmp.path / "budget.sqlite3";

        const auto seed = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--max-events", "10",
        });
        require(seed.exit_code == 0,
                "r8 budget seed run exited with " + std::to_string(seed.exit_code) + ": " + seed.stderr_text);
        const std::uint64_t budget = ledger_disk_bytes(ledger) + 1;
        require(budget > 1, "r8 budget seed ledger has zero size");

        const auto capped = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--max-ledger-bytes", std::to_string(budget),
            "--feed-complete",
        });
        require(capped.exit_code == 3,
                "r8 storage-budget stop expected exit 3, got " + std::to_string(capped.exit_code)
                    + ": " + capped.stderr_text);
        // A budget refusal can stop the run before it prints its final JSON, so the committed count is read from the
        // ledger: after the 10 seeded inputs and no later than the 30th feed input (write_live_rth_inputs feeds bars
        // 360..389); 31 would mean the end committed.
        std::string cap_count_report;
        require(run_process_capture({runner, "report", "--ledger", ledger.string()}, cap_count_report) == 0,
                "r8 budget count report failed; stop stderr: " + capped.stderr_text.substr(0, 300));
        const auto cap_committed = parse_mini_json(cap_count_report).at("input_cursor").as_int();
        require(cap_committed >= 10 && cap_committed <= 30,
                "r8 storage-budget stop expected 10..30 inputs committed and no end, got "
                    + std::to_string(cap_committed) + "; stop stderr: " + capped.stderr_text.substr(0, 300));

        std::string cap_actions, cap_report;
        require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, cap_actions) == 0,
                "r8 budget actions failed");
        require(split_nonempty_lines(cap_actions).empty(),
                "r8 storage-budget stop must not commit stream end");
        require(run_process_capture({runner, "report", "--ledger", ledger.string()}, cap_report) == 0,
                "r8 budget report failed");
        check_report_is_open(cap_report, "r8 storage-budget report");

        const auto resumed = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--feed-complete",
        });
        require(resumed.exit_code == 0,
                "r8 post-budget resume exited with " + std::to_string(resumed.exit_code) + ": " + resumed.stderr_text);
        const auto res_lines = split_nonempty_lines(resumed.stdout_text);
        require(!res_lines.empty() && parse_mini_json(res_lines.back()).at("inputs_committed").as_int() == 31,
                "r8 post-budget resume expected inputs_committed == 31");
        std::string res_actions;
        require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, res_actions) == 0,
                "r8 post-budget actions failed");
        require(res_actions == ref_actions, "r8 post-budget journal differs from uninterrupted run");
    }
}

void row_r9(const std::string& runner, const std::string& library,
            const std::vector<pf_bar_t>& bars, const BatchOracle& oracle) {
    // With --order-events and --feed-complete: journal carries trailing bar's order events.
    {
        TempDir tmp;
        fs::path config, warmup, feed;
        write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
        const fs::path ledger = tmp.path / "order-events-complete.sqlite3";

        const auto run_res = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--order-events",
            "--feed-complete",
        });
        require(run_res.exit_code == 0,
                "r9 complete run exited with " + std::to_string(run_res.exit_code) + ": " + run_res.stderr_text);
        const auto out_lines = split_nonempty_lines(run_res.stdout_text);
        require(!out_lines.empty() && parse_mini_json(out_lines.back()).at("inputs_committed").as_int() == 31,
                "r9 complete run expected inputs_committed == 31");

        std::string actions_out;
        require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, actions_out) == 0,
                "r9 complete actions failed");
        const auto action_lines = split_nonempty_lines(actions_out);
        require(!action_lines.empty(), "r9 complete run expected trailing bar order events");
        bool saw_rth_close_fill = false;
        for (const auto& line : action_lines) {
            if (has_json_token(line, "event", "\"order_action\"")
                && has_json_token(line, "id", "\"" + oracle.exit_id + "\"")) {
                check_exit_action_matches_oracle(line, oracle, "r9 rth-close fill");
                saw_rth_close_fill = true;
            }
        }
        require(saw_rth_close_fill, "r9 complete journal missing rth-close fill: " + actions_out);

        // Reopen and replay final ledger under --order-events.
        const auto replay_res = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--order-events",
        });
        require(replay_res.exit_code == 0,
                "r9 replay run exited with " + std::to_string(replay_res.exit_code) + ": " + replay_res.stderr_text);
        std::string replay_actions;
        require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, replay_actions) == 0,
                "r9 replay actions failed");
        require(replay_actions == actions_out, "r9 journal changed on --order-events replay");
    }

    // With --order-events and without --feed-complete: trailing bar's order events are absent.
    {
        TempDir tmp;
        fs::path config, warmup, feed;
        write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
        const fs::path ledger = tmp.path / "order-events-default.sqlite3";

        const auto run_res = run_process_capture_both({
            runner, "run",
            "--strategy", library,
            "--native-config", config.string(),
            "--warmup", warmup.string(),
            "--feed", feed.string(),
            "--ledger", ledger.string(),
            "--mode", "bars",
            "--order-events",
        });
        require(run_res.exit_code == 0,
                "r9 default run exited with " + std::to_string(run_res.exit_code) + ": " + run_res.stderr_text);
        const auto out_lines = split_nonempty_lines(run_res.stdout_text);
        require(!out_lines.empty() && parse_mini_json(out_lines.back()).at("inputs_committed").as_int() == 30,
                "r9 default run expected inputs_committed == 30");

        std::string actions_out;
        require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, actions_out) == 0,
                "r9 default actions failed");
        require(split_nonempty_lines(actions_out).empty(),
                "r9 default run must emit no trailing bar order events, got: " + actions_out);
    }
}

void row_r10(const std::string& runner, const std::string& library,
             const std::vector<pf_bar_t>& bars) {
    TempDir tmp;
    fs::path config, warmup, feed;
    write_live_rth_inputs(tmp.path, bars, config, warmup, feed);
    const fs::path bad_feed = tmp.path / "stream-end-feed.jsonl";
    write_text(bad_feed, "{\"type\":\"stream_end\"}\n");
    const fs::path ledger = tmp.path / "orders.sqlite3";

    const auto run_res = run_process_capture_both({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", bad_feed.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
    });
    require(run_res.exit_code != 0, "r10 stream_end feed line must be refused");
    require(run_res.stderr_text.find("invalid feed message") != std::string::npos,
            "r10 expected invalid feed message on stderr, got: " + run_res.stderr_text);

    std::string actions_out, report_out;
    require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, actions_out) == 0,
            "r10 actions failed");
    require(split_nonempty_lines(actions_out).empty(),
            "r10 refused stream_end feed must commit no actions");
    require(run_process_capture({runner, "report", "--ledger", ledger.string()}, report_out) == 0,
            "r10 report failed");
    require(parse_mini_json(report_out).at("input_cursor").as_int() == 0,
            "r10 refused stream_end feed must commit 0 inputs");
}

void row_r11(const std::string& runner, const std::string& library,
             const std::vector<pf_bar_t>& bars, const BatchOracle& oracle) {
    // Without closing prints the bar of 15:59 ends the day's last hour, and the run goes on.
    TempDir tmp;
    fs::path config, warmup, feed;
    write_live_rth_inputs(tmp.path, bars, config, warmup, feed, false);
    const fs::path ledger = tmp.path / "orders.sqlite3";

    const auto run_res = run_process_capture_both({
        runner, "run",
        "--strategy", library,
        "--native-config", config.string(),
        "--warmup", warmup.string(),
        "--feed", feed.string(),
        "--ledger", ledger.string(),
        "--mode", "bars",
    });
    require(run_res.exit_code == 0,
            "r11 run exited with " + std::to_string(run_res.exit_code) + ": " + run_res.stderr_text);
    const auto out_lines = split_nonempty_lines(run_res.stdout_text);
    require(!out_lines.empty() && parse_mini_json(out_lines.back()).at("inputs_committed").as_int() == 30,
            "r11 expected inputs_committed == 30");

    std::string actions_out, report_out;
    require(run_process_capture({runner, "actions", "--ledger", ledger.string()}, actions_out) == 0,
            "r11 actions failed");
    const auto action_lines = split_nonempty_lines(actions_out);
    require(action_lines.size() == 1, "r11 expected 1 journal action, got: " + actions_out);
    check_exit_action_matches_oracle(action_lines[0], oracle, "r11 action");
    require(run_process_capture({runner, "report", "--ledger", ledger.string()}, report_out) == 0,
            "r11 report failed");
    check_report_matches_oracle(report_out, oracle, "r11 report");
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

        struct Row {
            const char* name;
            std::function<void()> fn;
        };
        const std::vector<Row> rows = {
            {"r0", [&] { row_r0(runner, library, bars); }},
            {"r1", [&] { check_live_stream_end_journal_and_report(runner, library, bars, oracle); }},
            {"r2", [&] { row_r2(runner, library, bars, oracle); }},
            {"r3", [&] { row_r3(runner, library, bars, oracle); }},
            {"r4", [&] { row_r4(runner, library, bars, oracle); }},
            {"r5", [&] { row_r5(runner, library, bars); }},
            {"r6", [&] { row_r6(runner, library, bars, oracle); }},
            {"r7", [&] { row_r7(runner, library, bars); }},
            {"r8", [&] { row_r8(runner, library, bars, oracle); }},
            {"r9", [&] { row_r9(runner, library, bars, oracle); }},
            {"r10", [&] { row_r10(runner, library, bars); }},
            {"r11", [&] { row_r11(runner, library, bars, oracle); }},
        };

        int failures = 0;
        for (const auto& row : rows) {
            try {
                row.fn();
                std::printf("%s: OK\n", row.name);
            } catch (const std::exception& error) {
                std::printf("%s: FAIL %s\n", row.name, error.what());
                ++failures;
            } catch (...) {
                std::printf("%s: FAIL unknown exception\n", row.name);
                ++failures;
            }
        }
        if (failures > 0) {
            std::fprintf(stderr, "FAIL test_issue_1165_live_stream_end: %d row(s) failed\n", failures);
            return 1;
        }
        std::puts("test_issue_1165_live_stream_end: OK");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL test_issue_1165_live_stream_end: %s\n", error.what());
        return 1;
    }
}
