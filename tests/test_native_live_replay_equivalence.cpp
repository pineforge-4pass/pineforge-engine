// SPDX-License-Identifier: Apache-2.0
// Issue #1163: order-by-order and fill-by-fill live == replay proof for
// confirmed bars (1m, chart timeframe, and --native-config).
#include "../runner/json.hpp"
#include "../runner/native_startup.hpp"
#include "../runner/report.hpp"
#include "../runner/routing.hpp"
#include "../runner/service.hpp"
#include "../runner/transport.hpp"
#include "../src/trade_text_writer.hpp"
#include "native_live_replay_local_servers.hpp"

#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/trade_text_source.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <locale>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

extern char** environ;

using namespace pineforge::live;
namespace fs = std::filesystem;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void require_precondition(bool condition, const std::string& case_name,
                          const std::string& reason, const std::string& actual,
                          const std::string& expected) {
    if (!condition) {
        throw std::runtime_error("NOT COMPARED [" + case_name + "] " + reason +
                                 " (actual=" + actual + ", expected=" + expected + ")");
    }
}

std::uint64_t double_bits(double value) {
    if (value == 0.0) value = 0.0;
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

std::string read_file(const fs::path& path) {
    std::ifstream input(path);
    require(static_cast<bool>(input), "cannot read file: " + path.string());
    // In blocks. Byte by byte a ledger takes minutes under the address checker.
    std::ostringstream text;
    text << input.rdbuf();
    return text.str();
}

void write_file(const fs::path& path, const std::string& text) {
    std::ofstream output(path);
    output << text;
    require(static_cast<bool>(output), "cannot write file: " + path.string());
}

struct TemporaryDirectory {
    fs::path path;
    TemporaryDirectory() {
        auto pattern = (fs::temp_directory_path() / "pineforge-live-replay-XXXXXX").string();
        std::vector<char> name(pattern.begin(), pattern.end());
        name.push_back('\0');
        const auto* created = mkdtemp(name.data());
        require(created != nullptr, "cannot create temporary fixture directory");
        path = created;
    }
    ~TemporaryDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
};

struct ProcessResult {
    int exit_code = -1;
    std::string stdout_text;
    std::string stderr_text;
};

ProcessResult run_process(
        const std::vector<std::string>& command, const fs::path& workdir,
        const std::vector<std::pair<std::string, std::string>>& extra_env = {},
        const std::optional<std::string>& stdin_text = std::nullopt) {
    const fs::path stdout_path = workdir / "child.stdout";
    const fs::path stderr_path = workdir / "child.stderr";
    const fs::path stdin_path = workdir / "child.stdin";
    int in_fd = -1;
    if (stdin_text.has_value()) {
        write_file(stdin_path, *stdin_text);
        in_fd = ::open(stdin_path.c_str(), O_RDONLY);
        require(in_fd >= 0, "cannot open child stdin file");
    }
    const int out_fd = ::open(stdout_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    const int err_fd = ::open(stderr_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    require(out_fd >= 0 && err_fd >= 0, "cannot open child output files");
    std::vector<std::string> owned = command;
    std::vector<char*> argv;
    argv.reserve(owned.size() + 1);
    for (auto& arg : owned) argv.push_back(arg.data());
    argv.push_back(nullptr);
    std::vector<std::string> env_storage;
    std::vector<char*> envp;
    if (!extra_env.empty()) {
        std::set<std::string> overrides;
        for (const auto& [k, v] : extra_env) overrides.insert(k);
        for (char** p = environ; p && *p; ++p) {
            std::string_view entry(*p);
            const auto eq = entry.find('=');
            const std::string name(eq == std::string_view::npos ? entry : entry.substr(0, eq));
            if (!overrides.count(name)) envp.push_back(*p);
        }
        env_storage.reserve(extra_env.size());
        for (const auto& [k, v] : extra_env) {
            env_storage.push_back(k + "=" + v);
            envp.push_back(env_storage.back().data());
        }
        envp.push_back(nullptr);
    }
    const pid_t pid = ::fork();
    require(pid >= 0, "fork failed");
    if (pid == 0) {
        if (in_fd >= 0 && ::dup2(in_fd, STDIN_FILENO) < 0) _exit(126);
        if (::dup2(out_fd, STDOUT_FILENO) < 0 || ::dup2(err_fd, STDERR_FILENO) < 0) _exit(126);
        if (in_fd >= 0) ::close(in_fd);
        ::close(out_fd);
        ::close(err_fd);
        ::execve(argv[0], argv.data(), envp.empty() ? environ : envp.data());
        _exit(127);
    }
    if (in_fd >= 0) ::close(in_fd);
    ::close(out_fd);
    ::close(err_fd);
    int status = 0;
    pid_t waited = -1;
    do { waited = ::waitpid(pid, &status, 0); } while (waited < 0 && errno == EINTR);
    require(waited == pid, "waitpid failed");
    ProcessResult result;
    result.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    result.stdout_text = read_file(stdout_path);
    result.stderr_text = read_file(stderr_path);
    return result;
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string row;
    while (std::getline(in, row)) {
        if (!row.empty()) lines.push_back(row);
    }
    return lines;
}

struct FillRecord {
    std::uint64_t sequence = 0;
    std::int64_t timestamp = 0;
    std::int32_t bar_index = -1;
    std::string id;
    std::string comment;
    std::string action;
    std::string leg;
    double contracts = 0.0;
    double price = 0.0;
    bool reduce_only = false;
    std::uint64_t entry_incarnation = 0;
};

FillRecord parse_fill_record(const Json& row, bool has_sequence) {
    FillRecord fill;
    if (has_sequence) fill.sequence = row.at("sequence").integer<std::uint64_t>();
    fill.timestamp = row.at("timestamp").integer<std::int64_t>();
    fill.bar_index = row.at("bar_index").integer<std::int32_t>();
    const auto& order = row.at("order");
    fill.id = order.at("id").text();
    fill.comment = order.at("comment").text();
    fill.action = order.at("action").text();
    fill.leg = order.at("leg").text();
    fill.contracts = order.at("contracts").real();
    fill.price = order.at("price").real();
    const auto& ro = order.at("reduce_only");
    require(ro.kind == Json::Kind::Bool, "reduce_only must be boolean");
    fill.reduce_only = (ro.value == "true");
    fill.entry_incarnation = order.at("entry_incarnation").integer<std::uint64_t>();
    return fill;
}

std::string format_fill(const FillRecord& f) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17)
        << "{seq=" << f.sequence << " ts=" << f.timestamp << " bar=" << f.bar_index
        << " action=" << f.action << " leg=" << f.leg
        << " reduce_only=" << (f.reduce_only ? "true" : "false")
        << " qty=" << f.contracts << " price=" << f.price
        << " id=\"" << f.id << "\" comment=\"" << f.comment
        << "\" inc=" << f.entry_incarnation << "}";
    return out.str();
}

void compare_fill(const std::string& label, std::size_t index,
                  const FillRecord& expected, const FillRecord& actual,
                  bool check_sequence) {
    const bool same = (!check_sequence || expected.sequence == actual.sequence) &&
                      expected.timestamp == actual.timestamp &&
                      expected.bar_index == actual.bar_index &&
                      expected.id == actual.id &&
                      expected.comment == actual.comment &&
                      expected.action == actual.action &&
                      expected.leg == actual.leg &&
                      double_bits(expected.contracts) == double_bits(actual.contracts) &&
                      double_bits(expected.price) == double_bits(actual.price) &&
                      expected.reduce_only == actual.reduce_only &&
                      expected.entry_incarnation == actual.entry_incarnation;
    if (!same) {
        throw std::runtime_error(label + " mismatch at fill[" + std::to_string(index) +
                                 "]: expected=" + format_fill(expected) +
                                 " actual=" + format_fill(actual));
    }
}

struct SqliteReader {
    sqlite3* db = nullptr;
    explicit SqliteReader(const fs::path& path) {
        const int rc = sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr);
        if (rc != SQLITE_OK) {
            const std::string msg = db ? sqlite3_errmsg(db) : "sqlite3_open_v2 failed";
            if (db) sqlite3_close(db);
            throw std::runtime_error("cannot open ledger: " + msg);
        }
    }
    ~SqliteReader() {
        if (db) sqlite3_close(db);
    }
    SqliteReader(const SqliteReader&) = delete;
    SqliteReader& operator=(const SqliteReader&) = delete;

    std::vector<std::string> column_text(const char* sql) const {
        sqlite3_stmt* stmt = nullptr;
        require(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK,
                std::string("sqlite prepare failed: ") + sqlite3_errmsg(db));
        struct Finalize {
            sqlite3_stmt* s;
            ~Finalize() { sqlite3_finalize(s); }
        } fin{stmt};
        std::vector<std::string> rows;
        for (;;) {
            const int rc = sqlite3_step(stmt);
            if (rc == SQLITE_DONE) break;
            require(rc == SQLITE_ROW, std::string("sqlite step failed: ") + sqlite3_errmsg(db));
            const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
            const int bytes = sqlite3_column_bytes(stmt, 0);
            rows.emplace_back(text ? text : "", static_cast<std::size_t>(bytes));
        }
        return rows;
    }
};

struct ReplayOrderEventStep {
    std::uint64_t min_ordinal = 0;
    std::uint64_t max_ordinal = 0;
    std::int64_t step_bar = 0;
    std::int64_t decision_floor = 0;
};

class StrategyLib {
    void* handle_ = nullptr;
    template <class Fn>
    Fn sym(const char* name) const {
        void* p = dlsym(handle_, name);
        require(p != nullptr, std::string("missing strategy symbol: ") + name);
        return reinterpret_cast<Fn>(p);
    }
    template <class Fn>
    Fn opt_sym(const char* name) const {
        return reinterpret_cast<Fn>(dlsym(handle_, name));
    }

public:
    decltype(&strategy_create) create = nullptr;
    decltype(&strategy_free) destroy = nullptr;
    decltype(&strategy_get_last_error) last_error = nullptr;
    decltype(&run_backtest_full) run_full = nullptr;
    decltype(&report_free) free_report = nullptr;
    decltype(&strategy_stream_begin) stream_begin = nullptr;
    decltype(&strategy_stream_push_bar) stream_push_bar = nullptr;
    decltype(&strategy_stream_push_tick) stream_push_tick = nullptr;
    decltype(&strategy_stream_push_ticks) stream_push_ticks = nullptr;
    decltype(&strategy_stream_advance_time) stream_advance_time = nullptr;
    decltype(&strategy_stream_order_actions_len) actions_len = nullptr;
    decltype(&strategy_stream_order_action_get) action_get = nullptr;
    decltype(&strategy_stream_order_actions_clear) actions_clear = nullptr;
    decltype(&strategy_stream_state_hash) state_hash = nullptr;
    decltype(&strategy_stream_fill_report) stream_fill_report = nullptr;
    decltype(&strategy_configure_native_v1) configure_native = nullptr;
    decltype(&strategy_set_syminfo_timezone) set_timezone = nullptr;
    decltype(&strategy_set_chart_timezone) set_chart_timezone = nullptr;
    decltype(&strategy_set_syminfo_session) set_session = nullptr;
    decltype(&strategy_set_syminfo_string) set_sym_string = nullptr;
    decltype(&strategy_set_syminfo_mintick) set_mintick = nullptr;
    decltype(&strategy_set_syminfo_pointvalue) set_pointvalue = nullptr;
    decltype(&strategy_set_syminfo_metadata) set_metadata = nullptr;
    decltype(&strategy_stream_engine_layout_version) engine_layout_version = nullptr;
    int (*retain_events)(void*) = nullptr;
    int (*export_fills)(void*, const char*) = nullptr;
    int (*step_snapshot)(void*, std::uint64_t*, std::int64_t*, std::int64_t*) = nullptr;
    int (*export_order_events)(void*, const char*, const ReplayOrderEventStep*, std::size_t,
                               int) = nullptr;

    explicit StrategyLib(const std::string& path) {
        handle_ = dlopen(fs::absolute(path).c_str(), RTLD_NOW | RTLD_LOCAL);
        require(handle_ != nullptr, "dlopen failed for " + path);
        create = sym<decltype(create)>("strategy_create");
        destroy = sym<decltype(destroy)>("strategy_free");
        last_error = sym<decltype(last_error)>("strategy_get_last_error");
        run_full = sym<decltype(run_full)>("run_backtest_full");
        free_report = sym<decltype(free_report)>("report_free");
        stream_begin = sym<decltype(stream_begin)>("strategy_stream_begin");
        stream_push_bar = sym<decltype(stream_push_bar)>("strategy_stream_push_bar");
        stream_push_tick = sym<decltype(stream_push_tick)>("strategy_stream_push_tick");
        stream_push_ticks = sym<decltype(stream_push_ticks)>("strategy_stream_push_ticks");
        stream_advance_time = sym<decltype(stream_advance_time)>("strategy_stream_advance_time");
        actions_len = sym<decltype(actions_len)>("strategy_stream_order_actions_len");
        action_get = sym<decltype(action_get)>("strategy_stream_order_action_get");
        actions_clear = sym<decltype(actions_clear)>("strategy_stream_order_actions_clear");
        state_hash = sym<decltype(state_hash)>("strategy_stream_state_hash");
        stream_fill_report = sym<decltype(stream_fill_report)>("strategy_stream_fill_report");
        configure_native = opt_sym<decltype(configure_native)>("strategy_configure_native_v1");
        set_timezone = sym<decltype(set_timezone)>("strategy_set_syminfo_timezone");
        set_chart_timezone = sym<decltype(set_chart_timezone)>("strategy_set_chart_timezone");
        set_session = sym<decltype(set_session)>("strategy_set_syminfo_session");
        set_sym_string = sym<decltype(set_sym_string)>("strategy_set_syminfo_string");
        set_mintick = sym<decltype(set_mintick)>("strategy_set_syminfo_mintick");
        set_pointvalue = sym<decltype(set_pointvalue)>("strategy_set_syminfo_pointvalue");
        set_metadata = sym<decltype(set_metadata)>("strategy_set_syminfo_metadata");
        engine_layout_version =
            opt_sym<decltype(engine_layout_version)>("strategy_stream_engine_layout_version");
        retain_events = sym<decltype(retain_events)>("pf_replay_retain_events");
        export_fills = sym<decltype(export_fills)>("pf_replay_export_fills");
        step_snapshot = sym<decltype(step_snapshot)>("pf_replay_step_snapshot");
        export_order_events = sym<decltype(export_order_events)>("pf_replay_export_order_events");
    }
    ~StrategyLib() {
        if (handle_) dlclose(handle_);
    }
    StrategyLib(const StrategyLib&) = delete;
    StrategyLib& operator=(const StrategyLib&) = delete;
};

struct CaseSpec {
    std::string name;
    std::string input_tf = "1";
    std::string script_tf = "1";
    std::string timezone = "UTC";
    std::string chart_timezone = "UTC";
    std::string session = "24x7";
    std::string symbol = "TEST:EXAMPLE";
    double mintick = 0.25;
    double pointvalue = 2.0;
    double qty_step = 0.001;
    NativeConfigValues native;
    std::vector<pf_bar_t> bars;
    std::size_t split = 0;
    bool omit_input_tf = false;
};

std::string native_config_json(const NativeConfigValues& n) {
    const char* fee_name = n.fee_kind == 0 ? "Percent"
                         : n.fee_kind == 1 ? "CashPerUnit"
                                           : "CashPerExecution";
    const char* close_name = n.close_execution == 0 ? "NextEligiblePoint" : "AfterCalculation";
    Json exec = Json::object({
        {"initial_capital", json_real(n.initial_capital)},
        {"point_value", json_real(n.point_value)},
        {"account_fx", json_real(n.account_fx)},
        {"price_tick", json_real(n.price_tick)},
        {"slippage_ticks", json_u64(n.slippage_ticks)},
        {"fee_kind", Json::string(fee_name)},
        {"fee_value", json_real(n.fee_value)},
        {"quantity_grid", (n.optional_mask & 1u) ? json_real(n.quantity_grid) : Json{}},
        {"close_execution", Json::string(close_name)},
        {"max_abs_units", (n.optional_mask & 2u) ? json_real(n.max_abs_units) : Json{}},
        {"initial_margin_fraction",
         (n.optional_mask & 4u) ? json_real(n.initial_margin_fraction) : Json{}},
        {"max_open_lots", (n.optional_mask & 8u) ? json_u64(n.max_open_lots) : Json{}},
        {"allowed_open_directions", json_u64(n.allowed_open_directions)},
    });
    return Json::object({
        {"run", Json::object({{"session_key", Json::string(n.session_key)},
                              {"run_number", json_u64(n.run_number)}})},
        {"clock", Json::object({{"input_tf", Json::string(n.input_tf)},
                                {"script_tf", Json::string(n.script_tf)},
                                {"timezone", Json::string(n.timezone)},
                                {"session", Json::string(n.session)},
                                {"chart_timezone", Json::string(n.chart_timezone)}})},
        {"instrument", Json::object({{"ticker", Json::string(n.ticker)},
                                     {"tickerid", Json::string(n.tickerid)},
                                     {"type", Json::string(n.type)},
                                     {"currency", Json::string(n.currency)},
                                     {"basecurrency", Json::string(n.basecurrency)},
                                     {"description", Json::string(n.description)},
                                     {"volumetype", Json::string(n.volumetype)}})},
        {"execution", std::move(exec)},
    }).dump();
}

void configure_handle(const StrategyLib& lib, pf_strategy_t state, const CaseSpec& spec) {
    if (spec.native.present) {
        require(lib.configure_native != nullptr, "missing strategy_configure_native_v1");
        pf_native_run_spec_v1 raw{};
        raw.struct_size = sizeof(raw);
        raw.session_key = spec.native.session_key.c_str();
        raw.run_number = spec.native.run_number;
        raw.input_tf = spec.native.input_tf.c_str();
        raw.script_tf = spec.native.script_tf.c_str();
        raw.ticker = spec.native.ticker.c_str();
        raw.tickerid = spec.native.tickerid.c_str();
        raw.type = spec.native.type.c_str();
        raw.currency = spec.native.currency.c_str();
        raw.basecurrency = spec.native.basecurrency.c_str();
        raw.description = spec.native.description.c_str();
        raw.volumetype = spec.native.volumetype.c_str();
        raw.timezone = spec.native.timezone.c_str();
        raw.session = spec.native.session.c_str();
        raw.chart_timezone = spec.native.chart_timezone.c_str();
        raw.initial_capital = spec.native.initial_capital;
        raw.point_value = spec.native.point_value;
        raw.account_fx = spec.native.account_fx;
        raw.price_tick = spec.native.price_tick;
        raw.slippage_ticks = spec.native.slippage_ticks;
        raw.fee_kind = spec.native.fee_kind;
        raw.fee_value = spec.native.fee_value;
        raw.optional_mask = spec.native.optional_mask;
        raw.close_execution = spec.native.close_execution;
        raw.allowed_open_directions = spec.native.allowed_open_directions;
        raw.quantity_grid = spec.native.quantity_grid;
        raw.max_abs_units = spec.native.max_abs_units;
        raw.initial_margin_fraction = spec.native.initial_margin_fraction;
        raw.max_open_lots = spec.native.max_open_lots;
        const int rc = lib.configure_native(state, &raw);
        const char* err = lib.last_error(state);
        require(rc == 0, std::string("configure_native failed: ") + (err ? err : "unknown"));
        return;
    }
    lib.set_timezone(state, spec.timezone.c_str());
    lib.set_chart_timezone(state, spec.chart_timezone.c_str());
    lib.set_session(state, spec.session.c_str());
    require(lib.set_sym_string(state, "tickerid", spec.symbol.c_str()) == 0, "set tickerid");
    const auto colon = spec.symbol.find(':');
    const std::string ticker = colon == std::string::npos ? spec.symbol : spec.symbol.substr(colon + 1);
    require(lib.set_sym_string(state, "ticker", ticker.c_str()) == 0, "set ticker");
    require(lib.set_sym_string(state, "type", "crypto") == 0, "set type");
    require(lib.set_sym_string(state, "currency", "USDT") == 0, "set currency");
    require(lib.set_sym_string(state, "basecurrency", "ETH") == 0, "set basecurrency");
    lib.set_mintick(state, spec.mintick);
    lib.set_pointvalue(state, spec.pointvalue);
    lib.set_metadata(state, "qty_step", spec.qty_step);
}

struct ReplayOutput {
    std::vector<FillRecord> fills;
    std::vector<std::string> state_hashes;
    std::string report_json;
};

std::int64_t live_first_origin_input_index(const CaseSpec& spec) {
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    if (input_tf == script_tf) return static_cast<std::int64_t>(spec.split);
    const std::string& timezone = spec.native.present ? spec.native.timezone : spec.timezone;
    const std::string& session = spec.native.present ? spec.native.session : spec.session;
    const auto input_clock = pineforge::native_calendar::parse_timeframe(input_tf);
    const auto script_clock = pineforge::native_calendar::parse_timeframe(script_tf);
    const auto calendar = pineforge::native_calendar::parse_session(session, timezone);
    require(input_clock.has_value() && script_clock.has_value() && calendar.has_value(),
            "invalid calendar in live_first_origin_input_index");
    bool pending = false;
    std::int64_t pending_key = 0;
    std::int64_t pending_first = 0;
    std::int64_t pending_next_period = 0;
    for (std::size_t i = 0; i < spec.split; ++i) {
        const auto in_iv = pineforge::native_calendar::interval_containing(
            *calendar, *input_clock, spec.bars[i].timestamp);
        require(in_iv.has_value(), "warmup input interval lookup failed");
        const auto sc_iv = pineforge::native_calendar::interval_containing(
            *calendar, *script_clock, *input_clock, in_iv->open_ms);
        require(sc_iv.has_value(), "warmup script interval lookup failed");
        if (pending && pending_key != sc_iv->open_ms) pending = false;
        if (!pending) {
            pending = true;
            pending_key = sc_iv->open_ms;
            pending_first = static_cast<std::int64_t>(i);
            pending_next_period = sc_iv->next_period_open_ms;
        }
        if (in_iv->next_period_open_ms >= pending_next_period) pending = false;
    }
    return pending ? pending_first : static_cast<std::int64_t>(spec.split);
}

ReplayOutput run_kernel_batch_replay(const StrategyLib& lib, const CaseSpec& spec,
                                     const fs::path& fills_path) {
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "batch strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    require(lib.retain_events(state) == 0, "pf_replay_retain_events failed");
    std::vector<pf_bar_t> copy = spec.bars;
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    lib.run_full(state, copy.data(), static_cast<int>(copy.size()), input_tf.c_str(),
                 script_tf.c_str(), 0, 4, PF_MAGNIFIER_ENDPOINTS, &report);
    const char* err = lib.last_error(state);
    require(!err || *err == '\0', std::string("batch replay failed: ") + (err ? err : ""));
    require(lib.export_fills(state, fills_path.c_str()) == 0, "pf_replay_export_fills failed");
    ReplayOutput out;
    out.report_json = native_report_json(report).dump();
    const std::int64_t live_origin_floor = live_first_origin_input_index(spec);
    for (const auto& line : split_lines(read_file(fills_path))) {
        const auto row = parse_json(line);
        if (row.at("origin_input_index").integer<std::int64_t>() >= live_origin_floor) {
            out.fills.push_back(parse_fill_record(row, false));
        }
    }
    return out;
}

ReplayOutput run_kernel_stream_replay(const StrategyLib& lib, const CaseSpec& spec) {
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "stream strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    require(lib.stream_begin(state, spec.bars.data(), static_cast<int>(spec.split),
                             input_tf.c_str(), script_tf.c_str()) == 0,
            std::string("stream replay begin failed: ") +
                (lib.last_error(state) ? lib.last_error(state) : ""));
    lib.actions_clear(state);
    ReplayOutput out;
    for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
        require(lib.stream_push_bar(state, &spec.bars[i]) == 0,
                std::string("stream replay push_bar failed: ") +
                    (lib.last_error(state) ? lib.last_error(state) : ""));
        const int n = lib.actions_len(state);
        require(n >= 0, "negative stream actions len");
        for (int k = 0; k < n; ++k) {
            pf_stream_order_action_t raw{};
            require(lib.action_get(state, k, &raw) == 0, "stream action_get failed");
            FillRecord fill;
            fill.sequence = raw.sequence;
            fill.timestamp = raw.timestamp_ms;
            fill.bar_index = raw.bar_index;
            fill.id = raw.order_id ? raw.order_id : "";
            fill.comment = raw.comment ? raw.comment : "";
            fill.action = ((raw.is_entry ? raw.is_long : !raw.is_long) ? "buy" : "sell");
            fill.leg = raw.is_entry ? "entry" : "exit";
            fill.contracts = raw.quantity;
            fill.price = raw.price;
            fill.reduce_only = !raw.is_entry;
            fill.entry_incarnation = raw.entry_incarnation;
            out.fills.push_back(std::move(fill));
        }
        lib.actions_clear(state);
        out.state_hashes.push_back(std::to_string(lib.state_hash(state)));
    }
    require(lib.stream_fill_report(state, &report) == 0, "stream_fill_report failed");
    out.report_json = native_report_json(report).dump();
    return out;
}

std::string format_double(double v) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << v;
    return out.str();
}

void write_warmup_csv(const fs::path& path, const std::vector<pf_bar_t>& bars, std::size_t count) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << "timestamp,open,high,low,close,volume\n";
    for (std::size_t i = 0; i < count; ++i) {
        const auto& b = bars[i];
        out << b.timestamp << ',' << b.open << ',' << b.high << ','
            << b.low << ',' << b.close << ',' << b.volume << '\n';
    }
    write_file(path, out.str());
}

void write_feed_jsonl(const fs::path& path, const std::vector<pf_bar_t>& bars, std::size_t start) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17);
    for (std::size_t i = start; i < bars.size(); ++i) {
        const auto& b = bars[i];
        out << "{\"type\":\"bar\",\"bar\":{\"ts_open\":" << b.timestamp
            << ",\"o\":" << b.open << ",\"h\":" << b.high << ",\"l\":" << b.low
            << ",\"c\":" << b.close << ",\"v\":" << b.volume << "}}\n";
    }
    write_file(path, out.str());
}

void verify_case(const std::string& runner_bin, const std::string& library_path,
                 const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path batch_fills_path = tmp.path / "batch-fills.jsonl";
    require_precondition(spec.split > 0 && spec.split < spec.bars.size(), spec.name,
                         "non-empty warmup and live feed",
                         std::to_string(spec.split) + "/" + std::to_string(spec.bars.size()),
                         "0<split<bars");
    const std::size_t feed_count = spec.bars.size() - spec.split;
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);

    std::vector<std::string> run_cmd = {
        runner_bin, "run", "--strategy", library_path,
        "--warmup", warmup_path.string(), "--feed", feed_path.string(),
        "--ledger", ledger_path.string(), "--mode", "bars",
    };
    if (spec.native.present) {
        const fs::path config_path = tmp.path / "native.json";
        write_file(config_path, native_config_json(spec.native));
        run_cmd.push_back("--native-config");
        run_cmd.push_back(config_path.string());
    } else {
        if (!spec.omit_input_tf) {
            run_cmd.push_back("--input-tf");
            run_cmd.push_back(spec.input_tf);
        }
        run_cmd.insert(run_cmd.end(), {
            "--script-tf", spec.script_tf,
            "--symbol", spec.symbol, "--timezone", spec.timezone,
            "--chart-timezone", spec.chart_timezone, "--session", spec.session,
            "--syminfo", "type=crypto", "--syminfo", "currency=USDT",
            "--syminfo", "basecurrency=ETH",
            "--syminfo", "mintick=" + format_double(spec.mintick),
            "--syminfo", "pointvalue=" + format_double(spec.pointvalue),
            "--syminfo", "qty_step=" + format_double(spec.qty_step),
        });
    }

    const auto live_run = run_process(run_cmd, tmp.path);
    require(live_run.exit_code == 0,
            spec.name + " pineforge-live run failed (rc=" + std::to_string(live_run.exit_code) +
                "): " + live_run.stderr_text);
    const auto summary = parse_json(live_run.stdout_text);
    require_precondition(
        summary.at("inputs_committed").integer<std::uint64_t>() == feed_count &&
            summary.at("inputs_processed").integer<std::uint64_t>() == feed_count,
        spec.name, "committed/processed input count",
        summary.at("inputs_committed").value + "/" + summary.at("inputs_processed").value,
        std::to_string(feed_count));

    // Read the live fills journal through both the public actions CLI and SQLite.
    const auto actions_res = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, tmp.path);
    require(actions_res.exit_code == 0,
            spec.name + " pineforge-live actions failed: " + actions_res.stderr_text);
    const auto cli_payloads = split_lines(actions_res.stdout_text);
    std::vector<std::string> db_payloads;
    std::vector<std::string> live_hashes;
    {
        SqliteReader db(ledger_path);
        db_payloads = db.column_text("SELECT payload FROM events ORDER BY ordinal");
        live_hashes = db.column_text("SELECT state_hash FROM inputs ORDER BY input_index");
    }
    require_precondition(cli_payloads == db_payloads, spec.name,
                         "actions CLI journal matches SQLite events table",
                         std::to_string(cli_payloads.size()), std::to_string(db_payloads.size()));

    std::vector<FillRecord> live_fills;
    live_fills.reserve(cli_payloads.size());
    const std::string& expected_symbol = spec.native.present ? spec.native.tickerid : spec.symbol;
    const std::string& expected_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    bool saw_entry = false, saw_exit = false, saw_buy = false, saw_sell = false;
    for (const auto& payload : cli_payloads) {
        const auto row = parse_json(payload);
        require(row.at("schema_version").text() == "pineforge-native-order-action/v1" &&
                    row.at("event").text() == "order_action" &&
                    row.at("symbol").text() == expected_symbol &&
                    row.at("timeframe").text() == expected_tf,
                spec.name + " unexpected live journal envelope metadata");
        const auto fill = parse_fill_record(row, true);
        require(fill.sequence == live_fills.size() + 1,
                spec.name + " non-contiguous live fill sequence: " +
                    std::to_string(fill.sequence));
        if (fill.leg == "entry") saw_entry = true;
        if (fill.leg == "exit") saw_exit = true;
        if (fill.action == "buy") saw_buy = true;
        if (fill.action == "sell") saw_sell = true;
        require_precondition(fill.entry_incarnation > 0, spec.name,
                             "nonzero entry_incarnation on live fill",
                             std::to_string(fill.entry_incarnation), ">0");
        live_fills.push_back(fill);
    }

    const auto batch = run_kernel_batch_replay(lib, spec, batch_fills_path);
    const auto stream = run_kernel_stream_replay(lib, spec);

    require_precondition(!live_fills.empty(), spec.name, "non-empty live fills",
                         std::to_string(live_fills.size()), ">0");
    require_precondition(saw_entry && saw_exit && saw_buy && saw_sell, spec.name,
                         "coverage of entry/exit and buy/sell fills",
                         std::to_string(saw_entry) + "/" + std::to_string(saw_exit) + "/" +
                             std::to_string(saw_buy) + "/" + std::to_string(saw_sell),
                         "1/1/1/1");
    require_precondition(live_fills.size() == batch.fills.size(), spec.name,
                         "live fill count == batch replay fill count",
                         std::to_string(live_fills.size()), std::to_string(batch.fills.size()));
    require_precondition(live_fills.size() == stream.fills.size(), spec.name,
                         "live fill count == stream replay fill count",
                         std::to_string(live_fills.size()), std::to_string(stream.fills.size()));
    require_precondition(live_hashes.size() == stream.state_hashes.size(), spec.name,
                         "live input hash count == stream replay input hash count",
                         std::to_string(live_hashes.size()),
                         std::to_string(stream.state_hashes.size()));

    for (std::size_t i = 0; i < live_fills.size(); ++i) {
        compare_fill(spec.name + " live vs batch-replay", i, batch.fills[i], live_fills[i], false);
        compare_fill(spec.name + " live vs stream-replay", i, stream.fills[i], live_fills[i], true);
    }
    for (std::size_t i = 0; i < live_hashes.size(); ++i) {
        require(live_hashes[i] == stream.state_hashes[i],
                spec.name + " state_hash mismatch at input " + std::to_string(i) +
                    ": live=" + live_hashes[i] + " stream=" + stream.state_hashes[i]);
    }

    // Compare cumulative reports as well (never alone; fills already verified above).
    const auto report_res = run_process(
        {runner_bin, "report", "--ledger", ledger_path.string()}, tmp.path);
    require(report_res.exit_code == 0,
            spec.name + " pineforge-live report failed: " + report_res.stderr_text);
    const std::string live_report = parse_json(report_res.stdout_text).at("report").dump();
    require(live_report == batch.report_json,
            spec.name + " cumulative report differs from batch replay");
    require(live_report == stream.report_json,
            spec.name + " cumulative report differs from stream replay");

    // Exercise the runner's own recovery replay on the committed ledger.
    const auto replay_run = run_process(run_cmd, tmp.path);
    require(replay_run.exit_code == 0,
            spec.name + " pineforge-live recovery replay failed: " + replay_run.stderr_text);
    const auto replay_summary = parse_json(replay_run.stdout_text);
    require(replay_summary.at("inputs_processed").integer<std::uint64_t>() == 0 &&
                replay_summary.at("prefix_skipped").integer<std::uint64_t>() == feed_count,
            spec.name + " recovery replay summary mismatch");
    const auto actions_after = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, tmp.path);
    require(actions_after.exit_code == 0 && actions_after.stdout_text == actions_res.stdout_text,
            spec.name + " fills journal changed after recovery replay");

    std::cout << "PASS " << spec.name << " fills=" << live_fills.size()
              << " inputs=" << feed_count << " (live == batch-replay == stream-replay)\n";
}

double snap_quarter(double value) {
    return std::round(value * 4.0) / 4.0;
}

pf_bar_t make_wave_bar(std::int64_t timestamp, std::size_t index, double wave_divisor,
                       double wick) {
    const double phase0 = (static_cast<double>(index) / wave_divisor) * 0.65;
    const double phase1 = (static_cast<double>(index + 1) / wave_divisor) * 0.65;
    const double open = snap_quarter(100.0 + 6.0 * std::sin(phase0));
    const double close = snap_quarter(100.0 + 6.0 * std::sin(phase1));
    pf_bar_t bar{};
    bar.timestamp = timestamp;
    bar.open = open;
    bar.high = std::max(open, close) + wick;
    bar.low = std::min(open, close) - wick;
    bar.close = close;
    bar.volume = 10.0 + static_cast<double>(index % 7);
    return bar;
}

std::vector<pf_bar_t> make_contiguous_1m_bars(std::int64_t start_ms, std::size_t count,
                                              double wave_divisor = 1.0, double wick = 2.5) {
    std::vector<pf_bar_t> bars;
    bars.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::int64_t ts = start_ms + static_cast<std::int64_t>(i) * 60000;
        bars.push_back(make_wave_bar(ts, i, wave_divisor, wick));
    }
    return bars;
}

std::vector<pf_bar_t> make_calendar_bars(const std::string& timeframe, const std::string& timezone,
                                         const std::string& session, std::int64_t start_ms,
                                         std::size_t count, double wave_divisor = 1.0,
                                         double wick = 2.5) {
    const auto clock = pineforge::native_calendar::parse_timeframe(timeframe);
    const auto calendar = pineforge::native_calendar::parse_session(session, timezone);
    require(clock.has_value() && calendar.has_value(),
            "invalid calendar fixture: " + timeframe + " " + timezone + " " + session);
    std::vector<pf_bar_t> bars;
    bars.reserve(count);
    std::int64_t cursor = start_ms;
    for (std::size_t i = 0; i < count; ++i) {
        const auto interval = pineforge::native_calendar::interval_containing(*calendar, *clock, cursor);
        require(interval.has_value(), "calendar interval lookup failed");
        bars.push_back(make_wave_bar(interval->eligible_open_ms, i, wave_divisor, wick));
        cursor = interval->next_input_open_ms;
    }
    return bars;
}

void run_bars_1m(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec utc;
        utc.name = "bars-1m-utc-24x7";
        utc.input_tf = "1";
        utc.script_tf = "1";
        utc.timezone = "UTC";
        utc.chart_timezone = "UTC";
        utc.session = "24x7";
        utc.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        utc.split = 25;
        verify_case(runner, library, lib, utc);
    }
    {
        // Monday 2025-01-06 14:00 EST (19:00 UTC), 96 contiguous in-session 1m bars.
        CaseSpec ny;
        ny.name = "bars-1m-ny-rth";
        ny.input_tf = "1";
        ny.script_tf = "1";
        ny.timezone = "America/New_York";
        ny.chart_timezone = "America/New_York";
        ny.session = "0930-1600:23456";
        ny.bars = make_contiguous_1m_bars(INT64_C(1736190000000), 96);
        ny.split = 24;
        verify_case(runner, library, lib, ny);
    }
}

void run_bars_chart_tf(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec tf5;
        tf5.name = "bars-chart-tf-5m-utc";
        tf5.input_tf = "5";
        tf5.script_tf = "5";
        tf5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 108);
        tf5.split = 23;
        verify_case(runner, library, lib, tf5);
    }
    {
        // Friday 2025-03-07 09:30 EST (14:30 UTC), crossing March 9 DST spring-forward.
        CaseSpec tf15;
        tf15.name = "bars-chart-tf-15m-ny-dst";
        tf15.input_tf = "15";
        tf15.script_tf = "15";
        tf15.timezone = "America/New_York";
        tf15.chart_timezone = "America/New_York";
        tf15.session = "0930-1600:23456";
        tf15.bars = make_calendar_bars("15", "America/New_York", "0930-1600:23456",
                                       INT64_C(1741357800000), 96);
        tf15.split = 23;
        tf15.omit_input_tf = true;
        verify_case(runner, library, lib, tf15);
    }
    {
        // Monday 2025-03-03 09:30 EST (14:30 UTC), daily bars across March 9 DST.
        CaseSpec daily;
        daily.name = "bars-chart-tf-1D-ny-dst";
        daily.input_tf = "1D";
        daily.script_tf = "1D";
        daily.timezone = "America/New_York";
        daily.chart_timezone = "America/New_York";
        daily.session = "0930-1600:23456";
        daily.bars = make_calendar_bars("1D", "America/New_York", "0930-1600:23456",
                                        INT64_C(1741012200000), 60);
        daily.split = 17;
        verify_case(runner, library, lib, daily);
    }
    {
        // Monday 2025-01-06 00:00 UTC, weekly bars.
        CaseSpec weekly;
        weekly.name = "bars-chart-tf-1W-utc";
        weekly.input_tf = "1W";
        weekly.script_tf = "1W";
        weekly.bars = make_calendar_bars("1W", "UTC", "24x7", INT64_C(1736121600000), 60);
        weekly.split = 17;
        verify_case(runner, library, lib, weekly);
    }
}

NativeConfigValues base_native_config(const std::string& session_key, const std::string& script_tf) {
    NativeConfigValues n;
    n.present = true;
    n.session_key = session_key;
    n.run_number = 1;
    n.input_tf = "1";
    n.script_tf = script_tf;
    n.ticker = "EXAMPLE";
    n.tickerid = "TEST:EXAMPLE";
    n.type = "crypto";
    n.currency = "USDT";
    n.basecurrency = "ETH";
    n.description = "";
    n.volumetype = "";
    n.timezone = "UTC";
    n.session = "24x7";
    n.chart_timezone = "UTC";
    n.initial_capital = 100000.0;
    n.point_value = 2.0;
    n.account_fx = 1.0;
    n.price_tick = 0.25;
    n.slippage_ticks = 1;
    n.fee_kind = 2;  // CashPerExecution
    n.fee_value = 2.5;
    n.close_execution = 0;  // NextEligiblePoint
    n.allowed_open_directions = 3;
    return n;
}

void run_bars_native_config(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec m1;
        m1.name = "bars-native-config-1m-next-eligible";
        m1.native = base_native_config("replay-native-1m", "1");
        m1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        m1.split = 25;
        verify_case(runner, library, lib, m1);
    }
    {
        // 1m input aggregated to 5m script bars with a mid-bucket warmup split
        // (67 = 13 full 5m bars + 2 minutes into bar 14, whose pending entry
        // fills when the bucket seals in realtime) and all optional spec bounds.
        CaseSpec agg5;
        agg5.name = "bars-native-config-1m-to-5m-constrained";
        agg5.native = base_native_config("replay-native-5m", "5");
        agg5.native.fee_kind = 0;  // Percent
        agg5.native.fee_value = 0.05;
        agg5.native.quantity_grid = 0.5;
        agg5.native.max_abs_units = 10.0;
        agg5.native.initial_margin_fraction = 0.25;
        agg5.native.max_open_lots = 8;
        agg5.native.optional_mask = 0xfu;
        agg5.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 250, 5.0, 1.5);
        agg5.split = 67;
        verify_case(runner, library, lib, agg5);
    }
    {
        CaseSpec aoc;
        aoc.name = "bars-native-config-1m-after-calculation";
        aoc.native = base_native_config("replay-native-aoc", "1");
        aoc.native.price_tick = 0.01;
        aoc.native.slippage_ticks = 0;
        aoc.native.fee_kind = 1;  // CashPerUnit
        aoc.native.fee_value = 0.5;
        aoc.native.close_execution = 1;  // AfterCalculation
        aoc.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        aoc.split = 25;
        verify_case(runner, library, lib, aoc);
    }
    {
        // Monday 2025-01-06 14:00 EST across the overnight RTH close into Tuesday,
        // with a mid-bucket split (117 = 2 minutes into Monday's final 5m bar).
        CaseSpec ny_rth;
        ny_rth.name = "bars-native-config-1m-to-5m-ny-rth";
        ny_rth.native = base_native_config("replay-native-ny-rth", "5");
        ny_rth.native.timezone = "America/New_York";
        ny_rth.native.chart_timezone = "America/New_York";
        ny_rth.native.session = "0930-1600:23456";
        ny_rth.bars = make_calendar_bars("1", "America/New_York", "0930-1600:23456",
                                         INT64_C(1736190000000), 250, 5.0, 1.5);
        ny_rth.split = 117;
        verify_case(runner, library, lib, ny_rth);
    }
}

struct TickEvent {
    bool is_time = false;
    pf_trade_tick_t tick{};
    std::int64_t time_ms = 0;
};

std::string bar_event_json(const pf_bar_t& b) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17)
        << "{\"type\":\"bar\",\"bar\":{\"ts_open\":" << b.timestamp
        << ",\"o\":" << b.open << ",\"h\":" << b.high << ",\"l\":" << b.low
        << ",\"c\":" << b.close << ",\"v\":" << b.volume << "}}";
    return out.str();
}

std::string tick_event_json(const TickEvent& ev) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17);
    if (ev.is_time) {
        out << "{\"type\":\"time\",\"ts\":" << ev.time_ms << '}';
    } else {
        out << "{\"type\":\"tick\",\"ts\":" << ev.tick.timestamp
            << ",\"seq\":" << ev.tick.sequence
            << ",\"price\":" << ev.tick.price
            << ",\"qty\":" << ev.tick.quantity << '}';
    }
    return out.str();
}

std::string format_batch_frame(const std::vector<std::string>& items,
                               std::size_t start, std::size_t count, bool as_array) {
    require(count > 0 && count <= 1024 && start + count <= items.size(),
            "invalid batch frame slice");
    std::ostringstream out;
    out.imbue(std::locale::classic());
    if (as_array) out << '[';
    else out << "{\"type\":\"batch\",\"events\":[";
    for (std::size_t k = 0; k < count; ++k) {
        if (k > 0) out << ',';
        out << items[start + k];
    }
    if (as_array) out << ']';
    else out << "]}";
    return out.str();
}

void write_lines_file(const fs::path& path, const std::vector<std::string>& lines) {
    std::ostringstream out;
    for (const auto& row : lines) out << row << '\n';
    write_file(path, out.str());
}

std::vector<std::pair<std::size_t, std::size_t>> make_batch_slices(
        std::size_t total, const std::vector<std::size_t>& pattern) {
    require(!pattern.empty() && total > 0, "non-empty batch pattern and event stream required");
    std::vector<std::pair<std::size_t, std::size_t>> slices;
    std::size_t pos = 0;
    std::size_t step = 0;
    while (pos < total) {
        const std::size_t want = pattern[step % pattern.size()];
        const std::size_t count = std::min(want, total - pos);
        slices.emplace_back(pos, count);
        pos += count;
        ++step;
    }
    return slices;
}

std::vector<TickEvent> generate_tick_stream(const CaseSpec& spec, bool include_quiet_bars = true) {
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& timezone = spec.native.present ? spec.native.timezone : spec.timezone;
    const std::string& session = spec.native.present ? spec.native.session : spec.session;
    const auto input_clock = pineforge::native_calendar::parse_timeframe(input_tf);
    const auto calendar = pineforge::native_calendar::parse_session(session, timezone);
    require(input_clock.has_value() && calendar.has_value(),
            "invalid calendar in generate_tick_stream");
    std::vector<TickEvent> events;
    std::uint64_t seq = 0;
    std::int64_t prev_ts = -1;
    for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
        const auto& b = spec.bars[i];
        const auto iv = pineforge::native_calendar::interval_containing(
            *calendar, *input_clock, b.timestamp);
        require(iv.has_value(), "tick stream interval lookup failed");
        const std::int64_t duration = iv->last_traded_close_ms - iv->eligible_open_ms;
        require(duration >= 4, "tick bar duration too small");
        const std::size_t rel = i - spec.split;
        const bool is_last = (i + 1 == spec.bars.size());
        const bool quiet = include_quiet_bars && !is_last && rel > 2 && (rel % 17 == 5);
        if (quiet) {
            const std::int64_t boundary = iv->next_period_open_ms;
            require(prev_ts < 0 || boundary >= prev_ts, "quiet time boundary regressed");
            TickEvent ev;
            ev.is_time = true;
            ev.time_ms = boundary;
            events.push_back(ev);
            prev_ts = boundary;
            continue;
        }
        const double mid1 = (rel % 2 == 0) ? b.high : b.low;
        const double mid2 = (rel % 2 == 0) ? b.low : b.high;
        const double prices[4] = {b.open, mid1, mid2, b.close};
        const double qtys[4] = {1.0, 2.5, 1.5, 3.0};
        const std::int64_t offsets[4] = {0, duration / 4, duration / 2, (3 * duration) / 4};
        for (int k = 0; k < 4; ++k) {
            const std::int64_t ts = iv->eligible_open_ms + offsets[k];
            require(ts < iv->last_traded_close_ms && (prev_ts < 0 || ts >= prev_ts),
                    "tick timestamp out of interval or regressed");
            TickEvent ev;
            ev.is_time = false;
            ev.tick.timestamp = ts;
            ev.tick.sequence = ++seq;
            ev.tick.price = prices[k];
            ev.tick.quantity = qtys[k];
            events.push_back(ev);
            prev_ts = ts;
        }
        if (is_last || (rel % 2 == 0)) {
            const std::int64_t boundary = iv->next_period_open_ms;
            require(boundary >= prev_ts, "time boundary regressed");
            TickEvent ev;
            ev.is_time = true;
            ev.time_ms = boundary;
            events.push_back(ev);
            prev_ts = boundary;
        }
    }
    return events;
}

void drain_stream_actions(const StrategyLib& lib, pf_strategy_t state,
                          std::vector<FillRecord>& out) {
    const int n = lib.actions_len(state);
    require(n >= 0, "negative stream actions len");
    for (int k = 0; k < n; ++k) {
        pf_stream_order_action_t raw{};
        require(lib.action_get(state, k, &raw) == 0, "stream action_get failed");
        FillRecord fill;
        fill.sequence = raw.sequence;
        fill.timestamp = raw.timestamp_ms;
        fill.bar_index = raw.bar_index;
        fill.id = raw.order_id ? raw.order_id : "";
        fill.comment = raw.comment ? raw.comment : "";
        fill.action = ((raw.is_entry ? raw.is_long : !raw.is_long) ? "buy" : "sell");
        fill.leg = raw.is_entry ? "entry" : "exit";
        fill.contracts = raw.quantity;
        fill.price = raw.price;
        fill.reduce_only = !raw.is_entry;
        fill.entry_incarnation = raw.entry_incarnation;
        out.push_back(std::move(fill));
    }
    lib.actions_clear(state);
}

ReplayOutput run_kernel_bar_stream_replay_prefix(const StrategyLib& lib, const CaseSpec& spec,
                                                 std::size_t live_count) {
    require(spec.split + live_count <= spec.bars.size(), "bar stream prefix out of range");
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "bar prefix strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    require(lib.stream_begin(state, spec.bars.data(), static_cast<int>(spec.split),
                             input_tf.c_str(), script_tf.c_str()) == 0,
            std::string("bar prefix stream_begin failed: ") +
                (lib.last_error(state) ? lib.last_error(state) : ""));
    lib.actions_clear(state);
    ReplayOutput out;
    for (std::size_t i = 0; i < live_count; ++i) {
        require(lib.stream_push_bar(state, &spec.bars[spec.split + i]) == 0,
                std::string("bar prefix push_bar failed: ") +
                    (lib.last_error(state) ? lib.last_error(state) : ""));
        drain_stream_actions(lib, state, out.fills);
        out.state_hashes.push_back(std::to_string(lib.state_hash(state)));
    }
    require(lib.stream_fill_report(state, &report) == 0, "bar prefix stream_fill_report failed");
    out.report_json = native_report_json(report).dump();
    return out;
}

ReplayOutput run_kernel_tick_stream_replay(const StrategyLib& lib, const CaseSpec& spec,
                                           const std::vector<TickEvent>& events,
                                           std::size_t event_count) {
    require(event_count <= events.size(), "tick stream prefix out of range");
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "tick stream strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    require(lib.stream_begin(state, spec.bars.data(), static_cast<int>(spec.split),
                             input_tf.c_str(), script_tf.c_str()) == 0,
            std::string("tick stream begin failed: ") +
                (lib.last_error(state) ? lib.last_error(state) : ""));
    lib.actions_clear(state);
    ReplayOutput out;
    for (std::size_t i = 0; i < event_count; ++i) {
        const auto& ev = events[i];
        if (ev.is_time) {
            require(lib.stream_advance_time(state, ev.time_ms) == 0,
                    std::string("tick stream advance_time failed: ") +
                        (lib.last_error(state) ? lib.last_error(state) : ""));
        } else {
            require(lib.stream_push_tick(state, &ev.tick) == 0,
                    std::string("tick stream push_tick failed: ") +
                        (lib.last_error(state) ? lib.last_error(state) : ""));
        }
        drain_stream_actions(lib, state, out.fills);
        out.state_hashes.push_back(std::to_string(lib.state_hash(state)));
    }
    require(lib.stream_fill_report(state, &report) == 0, "tick stream_fill_report failed");
    out.report_json = native_report_json(report).dump();
    return out;
}

ReplayOutput run_kernel_tick_array_replay(const StrategyLib& lib, const CaseSpec& spec,
                                          const std::vector<TickEvent>& events,
                                          const fs::path& fills_path) {
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "tick array strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    require(lib.retain_events(state) == 0, "tick array pf_replay_retain_events failed");
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    require(lib.stream_begin(state, spec.bars.data(), static_cast<int>(spec.split),
                             input_tf.c_str(), script_tf.c_str()) == 0,
            std::string("tick array stream_begin failed: ") +
                (lib.last_error(state) ? lib.last_error(state) : ""));
    lib.actions_clear(state);
    std::size_t pos = 0;
    while (pos < events.size()) {
        if (events[pos].is_time) {
            require(lib.stream_advance_time(state, events[pos].time_ms) == 0,
                    std::string("tick array advance_time failed: ") +
                        (lib.last_error(state) ? lib.last_error(state) : ""));
            ++pos;
        } else {
            std::vector<pf_trade_tick_t> batch;
            while (pos < events.size() && !events[pos].is_time && batch.size() < 64) {
                batch.push_back(events[pos].tick);
                ++pos;
            }
            require(lib.stream_push_ticks(state, batch.data(),
                                          static_cast<int>(batch.size())) == 0,
                    std::string("tick array push_ticks failed: ") +
                        (lib.last_error(state) ? lib.last_error(state) : ""));
        }
        lib.actions_clear(state);
    }
    require(lib.stream_fill_report(state, &report) == 0, "tick array stream_fill_report failed");
    require(lib.export_fills(state, fills_path.c_str()) == 0,
            "tick array pf_replay_export_fills failed");
    ReplayOutput out;
    out.report_json = native_report_json(report).dump();
    const std::int64_t live_origin_floor = live_first_origin_input_index(spec);
    for (const auto& line : split_lines(read_file(fills_path))) {
        const auto row = parse_json(line);
        if (row.at("origin_input_index").integer<std::int64_t>() >= live_origin_floor) {
            out.fills.push_back(parse_fill_record(row, false));
        }
    }
    return out;
}

std::vector<std::string> build_live_run_cmd(
        const std::string& runner_bin, const std::string& library_path,
        const fs::path& warmup_path, const fs::path& feed_path,
        const fs::path& ledger_path, const std::string& mode,
        const CaseSpec& spec, const fs::path& config_path) {
    std::vector<std::string> cmd = {
        runner_bin, "run", "--strategy", library_path,
        "--warmup", warmup_path.string(), "--feed", feed_path.string(),
        "--ledger", ledger_path.string(), "--mode", mode,
    };
    if (spec.native.present) {
        cmd.push_back("--native-config");
        cmd.push_back(config_path.string());
    } else {
        if (!spec.omit_input_tf) {
            cmd.push_back("--input-tf");
            cmd.push_back(spec.input_tf);
        }
        cmd.insert(cmd.end(), {
            "--script-tf", spec.script_tf,
            "--symbol", spec.symbol, "--timezone", spec.timezone,
            "--chart-timezone", spec.chart_timezone, "--session", spec.session,
            "--syminfo", "type=crypto", "--syminfo", "currency=USDT",
            "--syminfo", "basecurrency=ETH",
            "--syminfo", "mintick=" + format_double(spec.mintick),
            "--syminfo", "pointvalue=" + format_double(spec.pointvalue),
            "--syminfo", "qty_step=" + format_double(spec.qty_step),
        });
    }
    return cmd;
}

struct LiveJournal {
    std::vector<FillRecord> fills;
    std::vector<std::string> state_hashes;
    std::vector<std::string> canonical_inputs;
    std::vector<std::string> raw_payloads;
    std::string raw_actions_stdout;
    bool saw_entry = false;
    bool saw_exit = false;
    bool saw_buy = false;
    bool saw_sell = false;
};

LiveJournal read_and_validate_live_journal(
        const std::string& runner_bin, const fs::path& ledger_path, const fs::path& workdir,
        const CaseSpec& spec, bool require_full_coverage,
        const std::string& expected_schema = "pineforge-native-order-action/v1") {
    const auto actions_res = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, workdir);
    require(actions_res.exit_code == 0,
            spec.name + " pineforge-live actions failed: " + actions_res.stderr_text);
    const auto cli_payloads = split_lines(actions_res.stdout_text);
    std::vector<std::string> db_payloads;
    LiveJournal journal;
    journal.raw_actions_stdout = actions_res.stdout_text;
    journal.raw_payloads = cli_payloads;
    {
        SqliteReader db(ledger_path);
        db_payloads = db.column_text("SELECT payload FROM events ORDER BY ordinal");
        journal.state_hashes = db.column_text("SELECT state_hash FROM inputs ORDER BY input_index");
        journal.canonical_inputs =
            db.column_text("SELECT canonical_json FROM inputs ORDER BY input_index");
    }
    require_precondition(cli_payloads == db_payloads, spec.name,
                         "actions CLI journal matches SQLite events table",
                         std::to_string(cli_payloads.size()), std::to_string(db_payloads.size()));
    journal.fills.reserve(cli_payloads.size());
    const std::string& expected_symbol = spec.native.present ? spec.native.tickerid : spec.symbol;
    const std::string& expected_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    for (const auto& payload : cli_payloads) {
        const auto row = parse_json(payload);
        require(row.at("schema_version").text() == expected_schema &&
                    row.at("event").text() == "order_action" &&
                    row.at("symbol").text() == expected_symbol &&
                    row.at("timeframe").text() == expected_tf,
                spec.name + " unexpected live journal envelope metadata");
        const auto fill = parse_fill_record(row, true);
        require(fill.sequence == journal.fills.size() + 1,
                spec.name + " non-contiguous live fill sequence: " +
                    std::to_string(fill.sequence));
        if (fill.leg == "entry") journal.saw_entry = true;
        if (fill.leg == "exit") journal.saw_exit = true;
        if (fill.action == "buy") journal.saw_buy = true;
        if (fill.action == "sell") journal.saw_sell = true;
        require_precondition(fill.entry_incarnation > 0, spec.name,
                             "nonzero entry_incarnation on live fill",
                             std::to_string(fill.entry_incarnation), ">0");
        journal.fills.push_back(fill);
    }
    if (require_full_coverage) {
        require_precondition(!journal.fills.empty(), spec.name, "non-empty live fills",
                             std::to_string(journal.fills.size()), ">0");
        require_precondition(
            journal.saw_entry && journal.saw_exit && journal.saw_buy && journal.saw_sell,
            spec.name, "coverage of entry/exit and buy/sell fills",
            std::to_string(journal.saw_entry) + "/" + std::to_string(journal.saw_exit) + "/" +
                std::to_string(journal.saw_buy) + "/" + std::to_string(journal.saw_sell),
            "1/1/1/1");
    }
    return journal;
}

std::string read_live_report(const std::string& runner_bin, const fs::path& ledger_path,
                             const fs::path& workdir, const std::string& label,
                             std::optional<std::uint64_t> at_input = std::nullopt) {
    std::vector<std::string> cmd = {runner_bin, "report", "--ledger", ledger_path.string()};
    if (at_input.has_value()) {
        cmd.push_back("--at-input");
        cmd.push_back(std::to_string(*at_input));
    }
    const auto res = run_process(cmd, workdir);
    require(res.exit_code == 0, label + " pineforge-live report failed: " + res.stderr_text);
    return parse_json(res.stdout_text).at("report").dump();
}

void verify_tick_case(const std::string& runner_bin, const std::string& library_path,
                      const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "ticks.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path array_fills_path = tmp.path / "tick-array-fills.jsonl";
    require_precondition(spec.split > 0 && spec.split < spec.bars.size(), spec.name,
                         "non-empty warmup and live ticks",
                         std::to_string(spec.split) + "/" + std::to_string(spec.bars.size()),
                         "0<split<bars");
    const auto events = generate_tick_stream(spec, true);
    require_precondition(!events.empty(), spec.name, "non-empty generated tick events",
                         std::to_string(events.size()), ">0");
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    std::vector<std::string> lines;
    lines.reserve(events.size());
    for (const auto& ev : events) lines.push_back(tick_event_json(ev));
    write_lines_file(feed_path, lines);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    const auto run_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path,
                                            ledger_path, "ticks", spec, config_path);
    const auto live_run = run_process(run_cmd, tmp.path);
    require(live_run.exit_code == 0,
            spec.name + " pineforge-live run failed (rc=" + std::to_string(live_run.exit_code) +
                "): " + live_run.stderr_text);
    const auto summary = parse_json(live_run.stdout_text);
    require_precondition(
        summary.at("inputs_committed").integer<std::uint64_t>() == events.size() &&
            summary.at("inputs_processed").integer<std::uint64_t>() == events.size(),
        spec.name, "committed/processed tick event count",
        summary.at("inputs_committed").value + "/" + summary.at("inputs_processed").value,
        std::to_string(events.size()));

    const auto journal =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const auto stream = run_kernel_tick_stream_replay(lib, spec, events, events.size());
    const auto array_rep = run_kernel_tick_array_replay(lib, spec, events, array_fills_path);

    require_precondition(journal.fills.size() == stream.fills.size(), spec.name,
                         "live fill count == tick stream replay fill count",
                         std::to_string(journal.fills.size()),
                         std::to_string(stream.fills.size()));
    require_precondition(journal.fills.size() == array_rep.fills.size(), spec.name,
                         "live fill count == tick array native_events fill count",
                         std::to_string(journal.fills.size()),
                         std::to_string(array_rep.fills.size()));
    require_precondition(journal.state_hashes.size() == stream.state_hashes.size(), spec.name,
                         "live input hash count == tick stream replay hash count",
                         std::to_string(journal.state_hashes.size()),
                         std::to_string(stream.state_hashes.size()));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        compare_fill(spec.name + " live vs tick-stream-replay", i, stream.fills[i],
                     journal.fills[i], true);
        compare_fill(spec.name + " live vs tick-array-events-replay", i, array_rep.fills[i],
                     journal.fills[i], false);
    }
    for (std::size_t i = 0; i < journal.state_hashes.size(); ++i) {
        require(journal.state_hashes[i] == stream.state_hashes[i],
                spec.name + " state_hash mismatch at input " + std::to_string(i) +
                    ": live=" + journal.state_hashes[i] + " stream=" + stream.state_hashes[i]);
    }
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    require(live_report == stream.report_json,
            spec.name + " cumulative report differs from tick stream replay");
    require(live_report == array_rep.report_json,
            spec.name + " cumulative report differs from tick array replay");

    const auto replay_run = run_process(run_cmd, tmp.path);
    require(replay_run.exit_code == 0,
            spec.name + " pineforge-live recovery replay failed: " + replay_run.stderr_text);
    const auto replay_summary = parse_json(replay_run.stdout_text);
    require(replay_summary.at("inputs_processed").integer<std::uint64_t>() == 0 &&
                replay_summary.at("prefix_skipped").integer<std::uint64_t>() == events.size(),
            spec.name + " recovery replay summary mismatch");
    const auto actions_after = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, tmp.path);
    require(actions_after.exit_code == 0 && actions_after.stdout_text == journal.raw_actions_stdout,
            spec.name + " fills journal changed after recovery replay");

    std::cout << "PASS " << spec.name << " fills=" << journal.fills.size()
              << " events=" << events.size()
              << " (live == tick-stream-replay == tick-array-events-replay)\n";
}

void verify_batch_framed_case(const std::string& runner_bin, const std::string& library_path,
                              const StrategyLib& lib, const CaseSpec& spec, bool tick_mode,
                              const std::vector<std::size_t>& batch_pattern) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "batched.jsonl";
    const fs::path swapped_path = tmp.path / "batched-swapped.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path primary_fills_path = tmp.path / "primary-fills.jsonl";
    require_precondition(spec.split > 0 && spec.split < spec.bars.size(), spec.name,
                         "non-empty warmup and live stream",
                         std::to_string(spec.split) + "/" + std::to_string(spec.bars.size()),
                         "0<split<bars");
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    std::vector<TickEvent> tick_events;
    std::vector<std::string> raw_events;
    if (tick_mode) {
        tick_events = generate_tick_stream(spec, true);
        raw_events.reserve(tick_events.size());
        for (const auto& ev : tick_events) raw_events.push_back(tick_event_json(ev));
    } else {
        raw_events.reserve(spec.bars.size() - spec.split);
        for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
            raw_events.push_back(bar_event_json(spec.bars[i]));
        }
    }
    const auto slices = make_batch_slices(raw_events.size(), batch_pattern);
    require_precondition(slices.size() >= 4 && slices.size() < raw_events.size(), spec.name,
                         "multi-frame batching covering both batch-object and array frames",
                         std::to_string(slices.size()) + "/" + std::to_string(raw_events.size()),
                         "4<=frames<events");
    std::vector<std::string> framed_lines;
    std::vector<std::string> swapped_lines;
    framed_lines.reserve(slices.size());
    swapped_lines.reserve(slices.size());
    for (std::size_t f = 0; f < slices.size(); ++f) {
        const auto [start, count] = slices[f];
        framed_lines.push_back(format_batch_frame(raw_events, start, count, (f % 2) == 1));
        swapped_lines.push_back(format_batch_frame(raw_events, start, count, (f % 2) == 0));
    }
    write_lines_file(feed_path, framed_lines);
    write_lines_file(swapped_path, swapped_lines);

    const std::string mode = tick_mode ? "ticks" : "bars";
    const auto run_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path,
                                            ledger_path, mode, spec, config_path);
    const auto live_run = run_process(run_cmd, tmp.path);
    require(live_run.exit_code == 0,
            spec.name + " pineforge-live batch run failed (rc=" +
                std::to_string(live_run.exit_code) + "): " + live_run.stderr_text);
    const auto summary = parse_json(live_run.stdout_text);
    require_precondition(
        summary.at("inputs_committed").integer<std::uint64_t>() == slices.size() &&
            summary.at("inputs_processed").integer<std::uint64_t>() == slices.size(),
        spec.name, "committed/processed batch frame count",
        summary.at("inputs_committed").value + "/" + summary.at("inputs_processed").value,
        std::to_string(slices.size()));

    const auto journal =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, true);
    require_precondition(journal.canonical_inputs.size() == slices.size(), spec.name,
                         "canonical ledger input count == batch frame count",
                         std::to_string(journal.canonical_inputs.size()),
                         std::to_string(slices.size()));
    for (std::size_t f = 0; f < slices.size(); ++f) {
        const auto parsed = parse_json(journal.canonical_inputs[f]);
        require(parsed.at("type").text() == "batch" &&
                    parsed.at("events").items.size() == slices[f].second,
                spec.name + " unexpected canonical batch frame at input " + std::to_string(f));
    }

    const ReplayOutput primary =
        tick_mode ? run_kernel_tick_array_replay(lib, spec, tick_events, primary_fills_path)
                  : run_kernel_batch_replay(lib, spec, primary_fills_path);
    const ReplayOutput stream =
        tick_mode ? run_kernel_tick_stream_replay(lib, spec, tick_events, tick_events.size())
                  : run_kernel_stream_replay(lib, spec);

    require_precondition(journal.fills.size() == primary.fills.size(), spec.name,
                         "live batch fill count == primary replay fill count",
                         std::to_string(journal.fills.size()),
                         std::to_string(primary.fills.size()));
    require_precondition(journal.fills.size() == stream.fills.size(), spec.name,
                         "live batch fill count == stream replay fill count",
                         std::to_string(journal.fills.size()),
                         std::to_string(stream.fills.size()));
    require_precondition(journal.state_hashes.size() == slices.size(), spec.name,
                         "live batch hash count == frame count",
                         std::to_string(journal.state_hashes.size()),
                         std::to_string(slices.size()));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        compare_fill(spec.name + " live-batch vs primary-replay", i, primary.fills[i],
                     journal.fills[i], false);
        compare_fill(spec.name + " live-batch vs stream-replay", i, stream.fills[i],
                     journal.fills[i], true);
    }
    for (std::size_t f = 0; f < slices.size(); ++f) {
        const std::size_t boundary_idx = slices[f].first + slices[f].second - 1;
        require(journal.state_hashes[f] == stream.state_hashes[boundary_idx],
                spec.name + " state_hash mismatch at batch frame " + std::to_string(f) +
                    ": live=" + journal.state_hashes[f] +
                    " stream=" + stream.state_hashes[boundary_idx]);
    }
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    require(live_report == primary.report_json,
            spec.name + " cumulative report differs from primary replay");
    require(live_report == stream.report_json,
            spec.name + " cumulative report differs from stream replay");

    // Re-run with swapped frame syntax (batch object <-> top-level array) on the
    // same ledger to prove canonical prefix equivalence and zero duplicate fills.
    const auto swapped_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, swapped_path,
                                                ledger_path, mode, spec, config_path);
    const auto swapped_run = run_process(swapped_cmd, tmp.path);
    require(swapped_run.exit_code == 0,
            spec.name + " swapped-syntax batch recovery failed: " + swapped_run.stderr_text);
    const auto swapped_summary = parse_json(swapped_run.stdout_text);
    require(swapped_summary.at("inputs_processed").integer<std::uint64_t>() == 0 &&
                swapped_summary.at("prefix_skipped").integer<std::uint64_t>() == slices.size(),
            spec.name + " swapped-syntax batch recovery summary mismatch");
    const auto actions_after = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, tmp.path);
    require(actions_after.exit_code == 0 && actions_after.stdout_text == journal.raw_actions_stdout,
            spec.name + " fills journal changed after swapped-syntax batch recovery");

    std::cout << "PASS " << spec.name << " fills=" << journal.fills.size()
              << " frames=" << slices.size() << " inner_events=" << raw_events.size()
              << " (batch-object + top-level-array == replay)\n";
}

void verify_stop_resume_bars_case(const std::string& runner_bin, const std::string& library_path,
                                  const StrategyLib& lib, const CaseSpec& spec,
                                  std::size_t cut1, std::size_t cut2,
                                  bool use_from_input, std::size_t overlap,
                                  const std::string& warmup_lots = {}) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path full_feed_path = tmp.path / "full.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path batch_fills_path = tmp.path / "batch-fills.jsonl";
    require_precondition(spec.split > 0 && spec.split < spec.bars.size(), spec.name,
                         "non-empty warmup and live bars",
                         std::to_string(spec.split) + "/" + std::to_string(spec.bars.size()),
                         "0<split<bars");
    const std::size_t feed_count = spec.bars.size() - spec.split;
    require_precondition(cut1 > 0 && cut1 < cut2 && cut2 < feed_count, spec.name,
                         "valid stop/resume cuts",
                         std::to_string(cut1) + "/" + std::to_string(cut2),
                         "0<cut1<cut2<" + std::to_string(feed_count));
    if (use_from_input) {
        require_precondition(overlap > 0 && overlap < cut1, spec.name, "valid overlap window",
                             std::to_string(overlap), "0<overlap<" + std::to_string(cut1));
    }
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    std::vector<std::string> bar_lines;
    bar_lines.reserve(feed_count);
    for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
        bar_lines.push_back(bar_event_json(spec.bars[i]));
    }
    write_lines_file(full_feed_path, bar_lines);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    // Step 1: stop mid-stream with --max-events cut1.
    auto cmd1 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                   ledger_path, "bars", spec, config_path);
    cmd1.push_back("--max-events");
    cmd1.push_back(std::to_string(cut1));
    const auto run1 = run_process(cmd1, tmp.path);
    require(run1.exit_code == 0, spec.name + " step 1 failed: " + run1.stderr_text);
    // No action tells of an entry in the warmup, so the run names the lots that it leaves open.
    require(warmup_lots.empty() ||
                run1.stderr_text.find("pineforge-live: notice: before the first new input the strategy holds " +
                                      warmup_lots + '\n') != std::string::npos,
            spec.name + " step 1 does not name " + warmup_lots + ": " + run1.stderr_text);
    const auto sum1 = parse_json(run1.stdout_text);
    require_precondition(
        sum1.at("inputs_committed").integer<std::uint64_t>() == cut1 &&
            sum1.at("inputs_processed").integer<std::uint64_t>() == cut1 &&
            sum1.at("prefix_skipped").integer<std::uint64_t>() == 0,
        spec.name, "step 1 max-events counts",
        sum1.at("inputs_committed").value + "/" + sum1.at("inputs_processed").value + "/" +
            sum1.at("prefix_skipped").value,
        std::to_string(cut1) + "/" + std::to_string(cut1) + "/0");
    const auto journal1 =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, false);
    const auto prefix1 = run_kernel_bar_stream_replay_prefix(lib, spec, cut1);
    require_precondition(!prefix1.fills.empty() && journal1.fills.size() == prefix1.fills.size(),
                         spec.name, "step 1 partial fills == stream prefix",
                         std::to_string(journal1.fills.size()),
                         std::to_string(prefix1.fills.size()));
    for (std::size_t i = 0; i < journal1.fills.size(); ++i) {
        compare_fill(spec.name + " step1 vs prefix1", i, prefix1.fills[i], journal1.fills[i], true);
    }
    require(read_live_report(runner_bin, ledger_path, tmp.path, spec.name + " step1") ==
                prefix1.report_json,
            spec.name + " step 1 report differs from stream prefix");

    // Step 2: resume to cut2 (either via full feed + --max-events or overlapping --from-input).
    const std::size_t step2_new = cut2 - cut1;
    std::uint64_t expected_skip2 = cut1;
    std::vector<std::string> cmd2;
    if (use_from_input) {
        const std::size_t from1 = cut1 - overlap;
        const fs::path tail1_path = tmp.path / "tail1.jsonl";
        write_lines_file(tail1_path, std::vector<std::string>(bar_lines.begin() + from1,
                                                              bar_lines.begin() + cut2));
        cmd2 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail1_path,
                                  ledger_path, "bars", spec, config_path);
        cmd2.push_back("--from-input");
        cmd2.push_back(std::to_string(from1));
        expected_skip2 = overlap;
    } else {
        cmd2 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                  ledger_path, "bars", spec, config_path);
        cmd2.push_back("--max-events");
        cmd2.push_back(std::to_string(step2_new));
    }
    const auto run2 = run_process(cmd2, tmp.path);
    require(run2.exit_code == 0, spec.name + " step 2 failed: " + run2.stderr_text);
    const auto sum2 = parse_json(run2.stdout_text);
    require_precondition(
        sum2.at("inputs_committed").integer<std::uint64_t>() == cut2 &&
            sum2.at("inputs_processed").integer<std::uint64_t>() == step2_new &&
            sum2.at("prefix_skipped").integer<std::uint64_t>() == expected_skip2,
        spec.name, "step 2 resume counts",
        sum2.at("inputs_committed").value + "/" + sum2.at("inputs_processed").value + "/" +
            sum2.at("prefix_skipped").value,
        std::to_string(cut2) + "/" + std::to_string(step2_new) + "/" +
            std::to_string(expected_skip2));
    const auto journal2 =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, false);
    const auto prefix2 = run_kernel_bar_stream_replay_prefix(lib, spec, cut2);
    require_precondition(prefix2.fills.size() > prefix1.fills.size() &&
                             journal2.fills.size() == prefix2.fills.size(),
                         spec.name, "step 2 fills grew and match stream prefix",
                         std::to_string(journal2.fills.size()),
                         std::to_string(prefix2.fills.size()));
    for (std::size_t i = 0; i < journal2.fills.size(); ++i) {
        compare_fill(spec.name + " step2 vs prefix2", i, prefix2.fills[i], journal2.fills[i], true);
    }

    // Step 3: resume to completion (full feed or exact --from-input cut2).
    const std::size_t step3_new = feed_count - cut2;
    std::uint64_t expected_skip3 = cut2;
    std::vector<std::string> cmd3;
    if (use_from_input) {
        const fs::path tail2_path = tmp.path / "tail2.jsonl";
        write_lines_file(tail2_path,
                         std::vector<std::string>(bar_lines.begin() + cut2, bar_lines.end()));
        cmd3 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail2_path,
                                  ledger_path, "bars", spec, config_path);
        cmd3.push_back("--from-input");
        cmd3.push_back(std::to_string(cut2));
        expected_skip3 = 0;
    } else {
        cmd3 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                  ledger_path, "bars", spec, config_path);
    }
    const auto run3 = run_process(cmd3, tmp.path);
    require(run3.exit_code == 0, spec.name + " step 3 failed: " + run3.stderr_text);
    const auto sum3 = parse_json(run3.stdout_text);
    require_precondition(
        sum3.at("inputs_committed").integer<std::uint64_t>() == feed_count &&
            sum3.at("inputs_processed").integer<std::uint64_t>() == step3_new &&
            sum3.at("prefix_skipped").integer<std::uint64_t>() == expected_skip3,
        spec.name, "step 3 completion counts",
        sum3.at("inputs_committed").value + "/" + sum3.at("inputs_processed").value + "/" +
            sum3.at("prefix_skipped").value,
        std::to_string(feed_count) + "/" + std::to_string(step3_new) + "/" +
            std::to_string(expected_skip3));

    const auto journal =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const auto batch = run_kernel_batch_replay(lib, spec, batch_fills_path);
    const auto stream = run_kernel_stream_replay(lib, spec);
    require_precondition(journal.fills.size() > prefix2.fills.size(), spec.name,
                         "step 3 tail emitted additional fills",
                         std::to_string(journal.fills.size()),
                         ">" + std::to_string(prefix2.fills.size()));
    require_precondition(journal.fills.size() == batch.fills.size() &&
                             journal.fills.size() == stream.fills.size(),
                         spec.name, "resumed bar fills == batch & stream replay",
                         std::to_string(journal.fills.size()),
                         std::to_string(batch.fills.size()) + "/" +
                             std::to_string(stream.fills.size()));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        compare_fill(spec.name + " resumed vs batch-replay", i, batch.fills[i], journal.fills[i],
                     false);
        compare_fill(spec.name + " resumed vs stream-replay", i, stream.fills[i], journal.fills[i],
                     true);
    }
    require_precondition(journal.state_hashes.size() == stream.state_hashes.size(), spec.name,
                         "resumed bar hash count", std::to_string(journal.state_hashes.size()),
                         std::to_string(stream.state_hashes.size()));
    for (std::size_t i = 0; i < journal.state_hashes.size(); ++i) {
        require(journal.state_hashes[i] == stream.state_hashes[i],
                spec.name + " state_hash mismatch at input " + std::to_string(i));
    }
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    require(live_report == batch.report_json && live_report == stream.report_json,
            spec.name + " final resumed report differs from replay");
    require(read_live_report(runner_bin, ledger_path, tmp.path, spec.name + " at cut1", cut1) ==
                prefix1.report_json,
            spec.name + " --at-input cut1 report differs from stream prefix");
    require(read_live_report(runner_bin, ledger_path, tmp.path, spec.name + " at cut2", cut2) ==
                prefix2.report_json,
            spec.name + " --at-input cut2 report differs from stream prefix");

    std::cout << "PASS " << spec.name << " fills=" << journal.fills.size()
              << " cuts=" << cut1 << "," << cut2 << "/" << feed_count
              << (use_from_input ? " (--max-events + --from-input == replay)\n"
                                 : " (--max-events multi-resume == replay)\n");
}

std::size_t find_midbar_tick_cut(const CaseSpec& spec, const std::vector<TickEvent>& events,
                                 std::size_t start_search) {
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& timezone = spec.native.present ? spec.native.timezone : spec.timezone;
    const std::string& session = spec.native.present ? spec.native.session : spec.session;
    const auto input_clock = pineforge::native_calendar::parse_timeframe(input_tf);
    const auto calendar = pineforge::native_calendar::parse_session(session, timezone);
    require(input_clock.has_value() && calendar.has_value(),
            "invalid calendar in find_midbar_tick_cut");
    for (std::size_t idx = std::max<std::size_t>(1, start_search); idx + 1 < events.size(); ++idx) {
        if (events[idx - 1].is_time || events[idx].is_time) continue;
        const auto prev_iv = pineforge::native_calendar::interval_containing(
            *calendar, *input_clock, events[idx - 1].tick.timestamp);
        const auto next_iv = pineforge::native_calendar::interval_containing(
            *calendar, *input_clock, events[idx].tick.timestamp);
        if (prev_iv && next_iv && prev_iv->open_ms == next_iv->open_ms) return idx;
    }
    throw std::runtime_error(spec.name + " could not locate mid-bar tick cut");
}

void verify_stop_resume_ticks_case(const std::string& runner_bin, const std::string& library_path,
                                   const StrategyLib& lib, const CaseSpec& spec,
                                   std::size_t overlap) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path full_feed_path = tmp.path / "ticks-full.jsonl";
    const fs::path tail1_path = tmp.path / "ticks-tail1.jsonl";
    const fs::path tail2_path = tmp.path / "ticks-tail2.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path array_fills_path = tmp.path / "tick-array-fills.jsonl";
    const auto events = generate_tick_stream(spec, true);
    const std::size_t cut1 = find_midbar_tick_cut(spec, events, events.size() / 3);
    const std::size_t cut2 = find_midbar_tick_cut(spec, events, (2 * events.size()) / 3);
    require_precondition(overlap > 0 && overlap < cut1 && cut1 < cut2 && cut2 < events.size(),
                         spec.name, "valid mid-bar tick stop/resume cuts",
                         std::to_string(cut1) + "/" + std::to_string(cut2),
                         "overlap<cut1<cut2<" + std::to_string(events.size()));

    write_warmup_csv(warmup_path, spec.bars, spec.split);
    std::vector<std::string> lines;
    lines.reserve(events.size());
    for (const auto& ev : events) lines.push_back(tick_event_json(ev));
    write_lines_file(full_feed_path, lines);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    // Step 1: stop mid-bar with --max-events cut1.
    auto cmd1 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                   ledger_path, "ticks", spec, config_path);
    cmd1.push_back("--max-events");
    cmd1.push_back(std::to_string(cut1));
    const auto run1 = run_process(cmd1, tmp.path);
    require(run1.exit_code == 0, spec.name + " step 1 failed: " + run1.stderr_text);
    const auto sum1 = parse_json(run1.stdout_text);
    require_precondition(
        sum1.at("inputs_committed").integer<std::uint64_t>() == cut1 &&
            sum1.at("inputs_processed").integer<std::uint64_t>() == cut1 &&
            sum1.at("last_tick_sequence").integer<std::uint64_t>() == events[cut1 - 1].tick.sequence,
        spec.name, "step 1 mid-bar stop summary",
        sum1.at("inputs_committed").value + "/" + sum1.at("last_tick_sequence").value,
        std::to_string(cut1) + "/" + std::to_string(events[cut1 - 1].tick.sequence));
    const auto journal1 =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, false);
    const auto prefix1 = run_kernel_tick_stream_replay(lib, spec, events, cut1);
    require_precondition(!prefix1.fills.empty() && journal1.fills.size() == prefix1.fills.size(),
                         spec.name, "step 1 tick fills == stream prefix",
                         std::to_string(journal1.fills.size()),
                         std::to_string(prefix1.fills.size()));
    for (std::size_t i = 0; i < journal1.fills.size(); ++i) {
        compare_fill(spec.name + " step1 vs tick-prefix1", i, prefix1.fills[i],
                     journal1.fills[i], true);
    }

    // Step 2: resume with overlapping --from-input through mid-bar cut2.
    const std::size_t from1 = cut1 - overlap;
    write_lines_file(tail1_path,
                     std::vector<std::string>(lines.begin() + from1, lines.begin() + cut2));
    auto cmd2 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail1_path,
                                   ledger_path, "ticks", spec, config_path);
    cmd2.push_back("--from-input");
    cmd2.push_back(std::to_string(from1));
    const auto run2 = run_process(cmd2, tmp.path);
    require(run2.exit_code == 0, spec.name + " step 2 failed: " + run2.stderr_text);
    const auto sum2 = parse_json(run2.stdout_text);
    require_precondition(
        sum2.at("inputs_committed").integer<std::uint64_t>() == cut2 &&
            sum2.at("inputs_processed").integer<std::uint64_t>() == (cut2 - cut1) &&
            sum2.at("prefix_skipped").integer<std::uint64_t>() == overlap &&
            sum2.at("last_tick_sequence").integer<std::uint64_t>() == events[cut2 - 1].tick.sequence,
        spec.name, "step 2 overlapping --from-input summary",
        sum2.at("inputs_committed").value + "/" + sum2.at("inputs_processed").value + "/" +
            sum2.at("prefix_skipped").value,
        std::to_string(cut2) + "/" + std::to_string(cut2 - cut1) + "/" + std::to_string(overlap));
    const auto prefix2 = run_kernel_tick_stream_replay(lib, spec, events, cut2);

    // Step 3: resume with exact --from-input cut2 to stream end.
    write_lines_file(tail2_path, std::vector<std::string>(lines.begin() + cut2, lines.end()));
    auto cmd3 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail2_path,
                                   ledger_path, "ticks", spec, config_path);
    cmd3.push_back("--from-input");
    cmd3.push_back(std::to_string(cut2));
    const auto run3 = run_process(cmd3, tmp.path);
    require(run3.exit_code == 0, spec.name + " step 3 failed: " + run3.stderr_text);
    const auto sum3 = parse_json(run3.stdout_text);
    require_precondition(
        sum3.at("inputs_committed").integer<std::uint64_t>() == events.size() &&
            sum3.at("inputs_processed").integer<std::uint64_t>() == (events.size() - cut2) &&
            sum3.at("prefix_skipped").integer<std::uint64_t>() == 0,
        spec.name, "step 3 exact --from-input summary",
        sum3.at("inputs_committed").value + "/" + sum3.at("inputs_processed").value + "/" +
            sum3.at("prefix_skipped").value,
        std::to_string(events.size()) + "/" + std::to_string(events.size() - cut2) + "/0");

    const auto journal =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const auto stream = run_kernel_tick_stream_replay(lib, spec, events, events.size());
    const auto array_rep = run_kernel_tick_array_replay(lib, spec, events, array_fills_path);
    require_precondition(prefix2.fills.size() > prefix1.fills.size() &&
                             journal.fills.size() > prefix2.fills.size(),
                         spec.name, "fills grew across both tick resumes",
                         std::to_string(prefix1.fills.size()) + "->" +
                             std::to_string(prefix2.fills.size()) + "->" +
                             std::to_string(journal.fills.size()),
                         "strictly increasing");
    require_precondition(journal.fills.size() == stream.fills.size() &&
                             journal.fills.size() == array_rep.fills.size(),
                         spec.name, "resumed tick fills == stream & array replay",
                         std::to_string(journal.fills.size()),
                         std::to_string(stream.fills.size()) + "/" +
                             std::to_string(array_rep.fills.size()));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        compare_fill(spec.name + " resumed-ticks vs stream-replay", i, stream.fills[i],
                     journal.fills[i], true);
        compare_fill(spec.name + " resumed-ticks vs array-events-replay", i, array_rep.fills[i],
                     journal.fills[i], false);
    }
    require_precondition(journal.state_hashes.size() == stream.state_hashes.size(), spec.name,
                         "resumed tick hash count", std::to_string(journal.state_hashes.size()),
                         std::to_string(stream.state_hashes.size()));
    for (std::size_t i = 0; i < journal.state_hashes.size(); ++i) {
        require(journal.state_hashes[i] == stream.state_hashes[i],
                spec.name + " tick state_hash mismatch at input " + std::to_string(i));
    }
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    require(live_report == stream.report_json && live_report == array_rep.report_json,
            spec.name + " final resumed tick report differs from replay");
    require(read_live_report(runner_bin, ledger_path, tmp.path, spec.name + " at cut1", cut1) ==
                prefix1.report_json,
            spec.name + " --at-input cut1 tick report differs from stream prefix");
    require(read_live_report(runner_bin, ledger_path, tmp.path, spec.name + " at cut2", cut2) ==
                prefix2.report_json,
            spec.name + " --at-input cut2 tick report differs from stream prefix");

    std::cout << "PASS " << spec.name << " fills=" << journal.fills.size()
              << " midbar_cuts=" << cut1 << "," << cut2 << "/" << events.size()
              << " (ticks --max-events + --from-input == replay)\n";
}

void verify_stop_resume_batch_case(const std::string& runner_bin, const std::string& library_path,
                                   const StrategyLib& lib, const CaseSpec& spec,
                                   const std::vector<std::size_t>& batch_pattern) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path full_path = tmp.path / "batch-full.jsonl";
    const fs::path tail1_path = tmp.path / "batch-tail1.jsonl";
    const fs::path tail2_path = tmp.path / "batch-tail2.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path array_fills_path = tmp.path / "tick-array-fills.jsonl";
    const auto events = generate_tick_stream(spec, true);
    std::vector<std::string> raw_events;
    raw_events.reserve(events.size());
    for (const auto& ev : events) raw_events.push_back(tick_event_json(ev));
    const auto slices = make_batch_slices(raw_events.size(), batch_pattern);
    const std::size_t cut1 = slices.size() / 3;
    const std::size_t cut2 = (2 * slices.size()) / 3;
    const std::size_t overlap = 3;
    require_precondition(overlap < cut1 && cut1 < cut2 && cut2 < slices.size(), spec.name,
                         "valid batch stop/resume cuts",
                         std::to_string(cut1) + "/" + std::to_string(cut2),
                         "3<cut1<cut2<" + std::to_string(slices.size()));

    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));
    std::vector<std::string> full_frames;
    std::vector<std::string> swapped_frames;
    full_frames.reserve(slices.size());
    swapped_frames.reserve(slices.size());
    for (std::size_t f = 0; f < slices.size(); ++f) {
        const auto [start, count] = slices[f];
        full_frames.push_back(format_batch_frame(raw_events, start, count, (f % 2) == 1));
        swapped_frames.push_back(format_batch_frame(raw_events, start, count, (f % 2) == 0));
    }
    write_lines_file(full_path, full_frames);

    // Step 1: stop after cut1 batch frames.
    auto cmd1 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_path,
                                   ledger_path, "ticks", spec, config_path);
    cmd1.push_back("--max-events");
    cmd1.push_back(std::to_string(cut1));
    const auto run1 = run_process(cmd1, tmp.path);
    require(run1.exit_code == 0, spec.name + " step 1 failed: " + run1.stderr_text);
    const auto sum1 = parse_json(run1.stdout_text);
    require_precondition(
        sum1.at("inputs_committed").integer<std::uint64_t>() == cut1 &&
            sum1.at("inputs_processed").integer<std::uint64_t>() == cut1,
        spec.name, "batch step 1 counts",
        sum1.at("inputs_committed").value + "/" + sum1.at("inputs_processed").value,
        std::to_string(cut1));

    // Step 2: resume with overlapping --from-input using swapped frame syntax on overlap.
    const std::size_t from1 = cut1 - overlap;
    write_lines_file(tail1_path, std::vector<std::string>(swapped_frames.begin() + from1,
                                                          swapped_frames.begin() + cut2));
    auto cmd2 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail1_path,
                                   ledger_path, "ticks", spec, config_path);
    cmd2.push_back("--from-input");
    cmd2.push_back(std::to_string(from1));
    const auto run2 = run_process(cmd2, tmp.path);
    require(run2.exit_code == 0, spec.name + " step 2 failed: " + run2.stderr_text);
    const auto sum2 = parse_json(run2.stdout_text);
    require_precondition(
        sum2.at("inputs_committed").integer<std::uint64_t>() == cut2 &&
            sum2.at("inputs_processed").integer<std::uint64_t>() == (cut2 - cut1) &&
            sum2.at("prefix_skipped").integer<std::uint64_t>() == overlap,
        spec.name, "batch step 2 swapped-overlap counts",
        sum2.at("inputs_committed").value + "/" + sum2.at("inputs_processed").value + "/" +
            sum2.at("prefix_skipped").value,
        std::to_string(cut2) + "/" + std::to_string(cut2 - cut1) + "/" + std::to_string(overlap));

    // Step 3: exact tail from cut2 to stream end.
    write_lines_file(tail2_path,
                     std::vector<std::string>(full_frames.begin() + cut2, full_frames.end()));
    auto cmd3 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail2_path,
                                   ledger_path, "ticks", spec, config_path);
    cmd3.push_back("--from-input");
    cmd3.push_back(std::to_string(cut2));
    const auto run3 = run_process(cmd3, tmp.path);
    require(run3.exit_code == 0, spec.name + " step 3 failed: " + run3.stderr_text);
    const auto sum3 = parse_json(run3.stdout_text);
    require_precondition(
        sum3.at("inputs_committed").integer<std::uint64_t>() == slices.size() &&
            sum3.at("inputs_processed").integer<std::uint64_t>() == (slices.size() - cut2) &&
            sum3.at("prefix_skipped").integer<std::uint64_t>() == 0,
        spec.name, "batch step 3 exact-tail counts",
        sum3.at("inputs_committed").value + "/" + sum3.at("inputs_processed").value + "/" +
            sum3.at("prefix_skipped").value,
        std::to_string(slices.size()) + "/" + std::to_string(slices.size() - cut2) + "/0");

    const auto journal =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const auto stream = run_kernel_tick_stream_replay(lib, spec, events, events.size());
    const auto array_rep = run_kernel_tick_array_replay(lib, spec, events, array_fills_path);
    require_precondition(journal.fills.size() == stream.fills.size() &&
                             journal.fills.size() == array_rep.fills.size(),
                         spec.name, "resumed batch tick fills == replay",
                         std::to_string(journal.fills.size()),
                         std::to_string(stream.fills.size()) + "/" +
                             std::to_string(array_rep.fills.size()));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        compare_fill(spec.name + " resumed-batch vs stream-replay", i, stream.fills[i],
                     journal.fills[i], true);
        compare_fill(spec.name + " resumed-batch vs array-events-replay", i, array_rep.fills[i],
                     journal.fills[i], false);
    }
    require_precondition(journal.state_hashes.size() == slices.size(), spec.name,
                         "resumed batch hash count == frame count",
                         std::to_string(journal.state_hashes.size()),
                         std::to_string(slices.size()));
    for (std::size_t f = 0; f < slices.size(); ++f) {
        const std::size_t boundary_idx = slices[f].first + slices[f].second - 1;
        require(journal.state_hashes[f] == stream.state_hashes[boundary_idx],
                spec.name + " batch state_hash mismatch at frame " + std::to_string(f));
    }
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    require(live_report == stream.report_json && live_report == array_rep.report_json,
            spec.name + " resumed batch report differs from replay");

    std::cout << "PASS " << spec.name << " fills=" << journal.fills.size()
              << " frame_cuts=" << cut1 << "," << cut2 << "/" << slices.size()
              << " (batch --max-events + --from-input == replay)\n";
}

void run_ticks_pine(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec utc1;
        utc1.name = "ticks-pine-1m-utc-24x7";
        utc1.input_tf = "1";
        utc1.script_tf = "1";
        utc1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        utc1.split = 25;
        verify_tick_case(runner, library, lib, utc1);
    }
    {
        CaseSpec utc5;
        utc5.name = "ticks-pine-5m-utc-24x7";
        utc5.input_tf = "5";
        utc5.script_tf = "5";
        utc5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 88);
        utc5.split = 23;
        utc5.omit_input_tf = true;
        verify_tick_case(runner, library, lib, utc5);
    }
    {
        // Monday 2025-01-06 14:00 EST across overnight RTH close into Tuesday.
        CaseSpec ny5;
        ny5.name = "ticks-pine-5m-ny-rth";
        ny5.input_tf = "5";
        ny5.script_tf = "5";
        ny5.timezone = "America/New_York";
        ny5.chart_timezone = "America/New_York";
        ny5.session = "0930-1600:23456";
        ny5.bars = make_calendar_bars("5", "America/New_York", "0930-1600:23456",
                                      INT64_C(1736190000000), 88);
        ny5.split = 20;
        verify_tick_case(runner, library, lib, ny5);
    }
}

void run_ticks_native_config(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec m1;
        m1.name = "ticks-native-config-1m-next-eligible";
        m1.native = base_native_config("replay-ticks-1m", "1");
        m1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        m1.split = 25;
        verify_tick_case(runner, library, lib, m1);
    }
    {
        CaseSpec agg5;
        agg5.name = "ticks-native-config-1m-to-5m-constrained";
        agg5.native = base_native_config("replay-ticks-5m", "5");
        agg5.native.fee_kind = 0;  // Percent
        agg5.native.fee_value = 0.05;
        agg5.native.quantity_grid = 0.5;
        agg5.native.max_abs_units = 10.0;
        agg5.native.initial_margin_fraction = 0.25;
        agg5.native.max_open_lots = 8;
        agg5.native.optional_mask = 0xfu;
        agg5.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 250, 5.0, 1.5);
        agg5.split = 67;
        verify_tick_case(runner, library, lib, agg5);
    }
    {
        CaseSpec aoc;
        aoc.name = "ticks-native-config-1m-after-calculation";
        aoc.native = base_native_config("replay-ticks-aoc", "1");
        aoc.native.price_tick = 0.01;
        aoc.native.slippage_ticks = 0;
        aoc.native.fee_kind = 1;  // CashPerUnit
        aoc.native.fee_value = 0.5;
        aoc.native.close_execution = 1;  // AfterCalculation
        aoc.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        aoc.split = 25;
        verify_tick_case(runner, library, lib, aoc);
    }
    {
        CaseSpec ny_rth;
        ny_rth.name = "ticks-native-config-1m-to-5m-ny-rth";
        ny_rth.native = base_native_config("replay-ticks-ny-rth", "5");
        ny_rth.native.timezone = "America/New_York";
        ny_rth.native.chart_timezone = "America/New_York";
        ny_rth.native.session = "0930-1600:23456";
        ny_rth.bars = make_calendar_bars("1", "America/New_York", "0930-1600:23456",
                                         INT64_C(1736190000000), 250, 5.0, 1.5);
        ny_rth.split = 117;
        verify_tick_case(runner, library, lib, ny_rth);
    }
}

// The market's calendar gives the opening and the end of a module's bars, on
// minutes, hours and days.
void run_native_config_input(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        // 25 = 8 whole script bars and the first third of the ninth.
        CaseSpec m5;
        m5.name = "native-config-input-5m-to-15m";
        m5.native = base_native_config("replay-native-input-5m", "15");
        m5.native.input_tf = "5";
        m5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 150, 3.0, 1.5);
        m5.split = 25;
        verify_case(runner, library, lib, m5);
        m5.name = "native-config-input-ticks-5m-to-15m";
        verify_tick_case(runner, library, lib, m5);
    }
    {
        // Monday 2025-01-06 09:30 EST (14:30 UTC). A day has seven bars, the
        // last one of half an hour.
        CaseSpec hours;
        hours.name = "native-config-input-60m-ny-rth";
        hours.native = base_native_config("replay-native-input-60m", "60");
        hours.native.input_tf = "60";
        hours.native.timezone = "America/New_York";
        hours.native.chart_timezone = "America/New_York";
        hours.native.session = "0930-1600:23456";
        hours.bars = make_calendar_bars("60", "America/New_York", "0930-1600:23456",
                                        INT64_C(1736173800000), 100);
        hours.split = 25;
        verify_case(runner, library, lib, hours);
    }
    {
        // Monday 2025-03-03 09:30 EST (14:30 UTC), daily bars across March 9 DST.
        CaseSpec daily;
        daily.name = "native-config-input-1D-ny-dst";
        daily.native = base_native_config("replay-native-input-1D", "1D");
        daily.native.input_tf = "1D";
        daily.native.timezone = "America/New_York";
        daily.native.chart_timezone = "America/New_York";
        daily.native.session = "0930-1600:23456";
        daily.bars = make_calendar_bars("1D", "America/New_York", "0930-1600:23456",
                                        INT64_C(1741012200000), 60);
        daily.split = 17;
        verify_case(runner, library, lib, daily);
    }
}

void run_batch_intake_pine(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec bars1;
        bars1.name = "batch-framed-bars-pine-1m";
        bars1.input_tf = "1";
        bars1.script_tf = "1";
        bars1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        bars1.split = 25;
        verify_batch_framed_case(runner, library, lib, bars1, false, {1, 2, 4, 6, 3});
    }
    {
        CaseSpec ticks5;
        ticks5.name = "batch-framed-ticks-pine-5m";
        ticks5.input_tf = "5";
        ticks5.script_tf = "5";
        ticks5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 88);
        ticks5.split = 23;
        ticks5.omit_input_tf = true;
        verify_batch_framed_case(runner, library, lib, ticks5, true, {1, 3, 5, 9, 13});
    }
}

void run_batch_intake_native_config(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec bars5;
        bars5.name = "batch-framed-bars-native-config";
        bars5.native = base_native_config("replay-batch-bars-5m", "5");
        bars5.native.fee_kind = 0;
        bars5.native.fee_value = 0.05;
        bars5.native.quantity_grid = 0.5;
        bars5.native.max_abs_units = 10.0;
        bars5.native.initial_margin_fraction = 0.25;
        bars5.native.max_open_lots = 8;
        bars5.native.optional_mask = 0xfu;
        bars5.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 250, 5.0, 1.5);
        bars5.split = 67;
        verify_batch_framed_case(runner, library, lib, bars5, false, {1, 2, 3, 5, 7});
    }
    {
        CaseSpec ticks5;
        ticks5.name = "batch-framed-ticks-native-config";
        ticks5.native = base_native_config("replay-batch-ticks-5m", "5");
        ticks5.native.fee_kind = 0;
        ticks5.native.fee_value = 0.05;
        ticks5.native.quantity_grid = 0.5;
        ticks5.native.max_abs_units = 10.0;
        ticks5.native.initial_margin_fraction = 0.25;
        ticks5.native.max_open_lots = 8;
        ticks5.native.optional_mask = 0xfu;
        ticks5.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 250, 5.0, 1.5);
        ticks5.split = 67;
        verify_batch_framed_case(runner, library, lib, ticks5, true, {1, 3, 7, 11, 17});
    }
}

void run_stop_resume_pine(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec bars1;
        bars1.name = "stop-resume-bars-pine-1m-full";
        bars1.input_tf = "1";
        bars1.script_tf = "1";
        bars1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        bars1.split = 25;
        verify_stop_resume_bars_case(runner, library, lib, bars1, 29, 60, false, 0);
    }
    {
        CaseSpec bars5;
        bars5.name = "stop-resume-bars-pine-5m-from-input";
        bars5.input_tf = "5";
        bars5.script_tf = "5";
        bars5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 108);
        bars5.split = 23;
        bars5.omit_input_tf = true;
        // The warmup ends with bar 22. S1 sold 2 at the open of bar 20, 102.5, less one tick of slippage.
        // S2 sold 1 in bar 22 at its limit, 1 above the close of bar 21, 106.
        verify_stop_resume_bars_case(runner, library, lib, bars5, 27, 58, true, 12,
                                     "short 2 at 102.25 \"S1\"; short 1 at 107 \"S2\"");
    }
    {
        CaseSpec ticks1;
        ticks1.name = "stop-resume-ticks-pine-1m-from-input";
        ticks1.input_tf = "1";
        ticks1.script_tf = "1";
        ticks1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        ticks1.split = 25;
        verify_stop_resume_ticks_case(runner, library, lib, ticks1, 11);
    }
    {
        CaseSpec batch5;
        batch5.name = "stop-resume-batch-pine-from-input";
        batch5.input_tf = "5";
        batch5.script_tf = "5";
        batch5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 88);
        batch5.split = 23;
        batch5.omit_input_tf = true;
        verify_stop_resume_batch_case(runner, library, lib, batch5, {1, 3, 5, 9, 13});
    }
}

void run_stop_resume_native_config(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    auto make_constrained_5m = [](const std::string& name, const std::string& session_key) {
        CaseSpec spec;
        spec.name = name;
        spec.native = base_native_config(session_key, "5");
        spec.native.fee_kind = 0;
        spec.native.fee_value = 0.05;
        spec.native.quantity_grid = 0.5;
        spec.native.max_abs_units = 10.0;
        spec.native.initial_margin_fraction = 0.25;
        spec.native.max_open_lots = 8;
        spec.native.optional_mask = 0xfu;
        spec.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 250, 5.0, 1.5);
        spec.split = 67;
        return spec;
    };
    verify_stop_resume_bars_case(
        runner, library, lib,
        make_constrained_5m("stop-resume-bars-native-config-full", "replay-sr-bars-full"),
        42, 97, false, 0);
    verify_stop_resume_bars_case(
        runner, library, lib,
        make_constrained_5m("stop-resume-bars-native-config-from-input", "replay-sr-bars-from"),
        51, 122, true, 16);
    verify_stop_resume_ticks_case(
        runner, library, lib,
        make_constrained_5m("stop-resume-ticks-native-config-from-input", "replay-sr-ticks-from"),
        13);
}

std::vector<std::string> build_live_run_cmd_with_source(
        const std::string& runner_bin, const std::string& library_path,
        const fs::path& warmup_path, const std::string& source_flag,
        const std::string& source_value, const fs::path& ledger_path,
        const std::string& mode, const CaseSpec& spec, const fs::path& config_path) {
    std::vector<std::string> cmd = {
        runner_bin, "run", "--strategy", library_path,
        "--warmup", warmup_path.string(), source_flag, source_value,
        "--ledger", ledger_path.string(), "--mode", mode,
    };
    if (source_flag == "--feed-url") cmd.push_back("--allow-insecure-http");
    if (spec.native.present) {
        cmd.push_back("--native-config");
        cmd.push_back(config_path.string());
    } else {
        if (!spec.omit_input_tf) {
            cmd.push_back("--input-tf");
            cmd.push_back(spec.input_tf);
        }
        cmd.insert(cmd.end(), {
            "--script-tf", spec.script_tf,
            "--symbol", spec.symbol, "--timezone", spec.timezone,
            "--chart-timezone", spec.chart_timezone, "--session", spec.session,
            "--syminfo", "type=crypto", "--syminfo", "currency=USDT",
            "--syminfo", "basecurrency=ETH",
            "--syminfo", "mintick=" + format_double(spec.mintick),
            "--syminfo", "pointvalue=" + format_double(spec.pointvalue),
            "--syminfo", "qty_step=" + format_double(spec.qty_step),
        });
    }
    return cmd;
}

std::string join_lines(const std::vector<std::string>& lines, std::size_t count) {
    std::ostringstream out;
    for (std::size_t i = 0; i < count; ++i) out << lines[i] << '\n';
    return out.str();
}

void assert_journal_matches_replays(const std::string& label, const LiveJournal& journal,
                                    const ReplayOutput& primary, const ReplayOutput& stream,
                                    const std::string& live_report) {
    require_precondition(journal.fills.size() == primary.fills.size(), label,
                         "live fill count == primary replay fill count",
                         std::to_string(journal.fills.size()),
                         std::to_string(primary.fills.size()));
    require_precondition(journal.fills.size() == stream.fills.size(), label,
                         "live fill count == stream replay fill count",
                         std::to_string(journal.fills.size()),
                         std::to_string(stream.fills.size()));
    require_precondition(journal.state_hashes.size() == stream.state_hashes.size(), label,
                         "live hash count == stream replay hash count",
                         std::to_string(journal.state_hashes.size()),
                         std::to_string(stream.state_hashes.size()));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        compare_fill(label + " live vs primary-replay", i, primary.fills[i], journal.fills[i], false);
        compare_fill(label + " live vs stream-replay", i, stream.fills[i], journal.fills[i], true);
    }
    for (std::size_t i = 0; i < journal.state_hashes.size(); ++i) {
        require(journal.state_hashes[i] == stream.state_hashes[i],
                label + " state_hash mismatch at input " + std::to_string(i) +
                    ": live=" + journal.state_hashes[i] + " stream=" + stream.state_hashes[i]);
    }
    require(live_report == primary.report_json,
            label + " cumulative report differs from primary replay");
    require(live_report == stream.report_json,
            label + " cumulative report differs from stream replay");
}

CaseSpec make_transport_pine_1m_spec(const std::string& name, std::size_t total_bars = 120) {
    CaseSpec spec;
    spec.name = name;
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.bars = make_contiguous_1m_bars(INT64_C(1735689600000), total_bars);
    spec.split = 25;
    return spec;
}

CaseSpec make_transport_pine_5m_spec(const std::string& name, std::size_t total_bars = 88) {
    CaseSpec spec;
    spec.name = name;
    spec.input_tf = "5";
    spec.script_tf = "5";
    spec.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), total_bars);
    spec.split = 23;
    spec.omit_input_tf = true;
    return spec;
}

CaseSpec make_transport_native_5m_spec(const std::string& name, const std::string& session_key,
                                       std::size_t total_bars = 250) {
    CaseSpec spec;
    spec.name = name;
    spec.native = base_native_config(session_key, "5");
    spec.native.fee_kind = 0;
    spec.native.fee_value = 0.05;
    spec.native.quantity_grid = 0.5;
    spec.native.max_abs_units = 10.0;
    spec.native.initial_margin_fraction = 0.25;
    spec.native.max_open_lots = 8;
    spec.native.optional_mask = 0xfu;
    spec.bars = make_contiguous_1m_bars(INT64_C(1735689600000), total_bars, 5.0, 1.5);
    spec.split = 67;
    return spec;
}

void verify_http_polling_case(const std::string& runner_bin, const std::string& library_path,
                              const StrategyLib& lib, const CaseSpec& spec, bool tick_mode) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path check_ledger = tmp.path / "http-check.sqlite3";
    const fs::path poll_ledger = tmp.path / "http-poll.sqlite3";
    const fs::path primary_fills_path = tmp.path / "primary-fills.jsonl";
    require_precondition(spec.split > 0 && spec.split < spec.bars.size(), spec.name,
                         "non-empty warmup and live HTTP stream",
                         std::to_string(spec.split) + "/" + std::to_string(spec.bars.size()),
                         "0<split<bars");
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    std::vector<TickEvent> tick_events;
    std::vector<std::string> lines;
    if (tick_mode) {
        tick_events = generate_tick_stream(spec, true);
        lines.reserve(tick_events.size());
        for (const auto& ev : tick_events) lines.push_back(tick_event_json(ev));
    } else {
        lines.reserve(spec.bars.size() - spec.split);
        for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
            lines.push_back(bar_event_json(spec.bars[i]));
        }
    }
    const std::size_t cut1 = lines.size() / 3;
    const std::size_t cut2 = (2 * lines.size()) / 3;
    require_precondition(cut1 > 0 && cut1 < cut2 && cut2 < lines.size(), spec.name,
                         "valid multi-poll snapshot cuts",
                         std::to_string(cut1) + "/" + std::to_string(cut2),
                         "0<cut1<cut2<" + std::to_string(lines.size()));

    const ReplayOutput primary =
        tick_mode ? run_kernel_tick_array_replay(lib, spec, tick_events, primary_fills_path)
                  : run_kernel_batch_replay(lib, spec, primary_fills_path);
    const ReplayOutput stream =
        tick_mode ? run_kernel_tick_stream_replay(lib, spec, tick_events, tick_events.size())
                  : run_kernel_stream_replay(lib, spec);

    const std::string mode = tick_mode ? "ticks" : "bars";
    // Part A: single-shot --check HTTP snapshot + idempotent re-check.
    {
        replay_test::LocalHttpSnapshotServer check_server({join_lines(lines, lines.size())});
        auto check_cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed-url", check_server.url("/snapshot"),
            check_ledger, mode, spec, config_path);
        check_cmd.push_back("--check");
        const auto run1 = run_process(check_cmd, tmp.path);
        require(run1.exit_code == 0,
                spec.name + " HTTP --check failed (rc=" + std::to_string(run1.exit_code) +
                    "): " + run1.stderr_text);
        const auto sum1 = parse_json(run1.stdout_text);
        require_precondition(
            check_server.request_count() == 1 &&
                sum1.at("inputs_committed").integer<std::uint64_t>() == lines.size() &&
                sum1.at("inputs_processed").integer<std::uint64_t>() == lines.size(),
            spec.name, "HTTP --check request and input counts",
            std::to_string(check_server.request_count()) + ":" +
                sum1.at("inputs_committed").value + "/" + sum1.at("inputs_processed").value,
            "1:" + std::to_string(lines.size()) + "/" + std::to_string(lines.size()));
        const auto journal =
            read_and_validate_live_journal(runner_bin, check_ledger, tmp.path, spec, true);
        const std::string report =
            read_live_report(runner_bin, check_ledger, tmp.path, spec.name + " http-check");
        assert_journal_matches_replays(spec.name + " http-check", journal, primary, stream, report);

        const auto run2 = run_process(check_cmd, tmp.path);
        require(run2.exit_code == 0, spec.name + " HTTP re-check failed: " + run2.stderr_text);
        const auto sum2 = parse_json(run2.stdout_text);
        require(check_server.request_count() == 2 &&
                    sum2.at("inputs_processed").integer<std::uint64_t>() == 0 &&
                    sum2.at("prefix_skipped").integer<std::uint64_t>() == lines.size(),
                spec.name + " HTTP re-check summary mismatch");
        const auto actions_after = run_process(
            {runner_bin, "actions", "--ledger", check_ledger.string(), "--after", "0"}, tmp.path);
        require(actions_after.exit_code == 0 && actions_after.stdout_text == journal.raw_actions_stdout,
                spec.name + " HTTP re-check altered fills journal");
        check_server.stop();
    }

    // Part B: multi-poll growing HTTP snapshots (poll 1: cut1, poll 2: unchanged cut1,
    // poll 3: cut2, poll 4: full stream).
    {
        replay_test::LocalHttpSnapshotServer poll_server({
            join_lines(lines, cut1),
            join_lines(lines, cut1),
            join_lines(lines, cut2),
            join_lines(lines, lines.size()),
        });
        auto poll_cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed-url", poll_server.url("/poll"),
            poll_ledger, mode, spec, config_path);
        poll_cmd.insert(poll_cmd.end(),
                        {"--poll-ms", "100", "--max-events", std::to_string(lines.size())});
        const auto run_poll = run_process(poll_cmd, tmp.path);
        require(run_poll.exit_code == 0,
                spec.name + " HTTP multi-poll failed (rc=" + std::to_string(run_poll.exit_code) +
                    "): " + run_poll.stderr_text);
        const auto sum = parse_json(run_poll.stdout_text);
        const std::uint64_t expected_skips =
            static_cast<std::uint64_t>(cut1) + static_cast<std::uint64_t>(cut1) +
            static_cast<std::uint64_t>(cut2);
        require_precondition(
            poll_server.request_count() == 4 &&
                sum.at("inputs_committed").integer<std::uint64_t>() == lines.size() &&
                sum.at("inputs_processed").integer<std::uint64_t>() == lines.size() &&
                sum.at("prefix_skipped").integer<std::uint64_t>() == expected_skips,
            spec.name, "HTTP multi-poll request/commit/skip counts",
            std::to_string(poll_server.request_count()) + ":" + sum.at("inputs_committed").value +
                "/" + sum.at("prefix_skipped").value,
            "4:" + std::to_string(lines.size()) + "/" + std::to_string(expected_skips));
        const auto journal =
            read_and_validate_live_journal(runner_bin, poll_ledger, tmp.path, spec, true);
        const std::string report =
            read_live_report(runner_bin, poll_ledger, tmp.path, spec.name + " http-poll");
        assert_journal_matches_replays(spec.name + " http-poll", journal, primary, stream, report);
        poll_server.stop();
    }

    std::cout << "PASS " << spec.name << " fills=" << stream.fills.size()
              << " events=" << lines.size()
              << " (HTTP --check + 4-poll growing snapshots == replay)\n";
}

void run_http_polling_pine(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_http_polling_case(runner, library, lib,
                             make_transport_pine_1m_spec("http-polling-bars-pine-1m"), false);
    verify_http_polling_case(runner, library, lib,
                             make_transport_pine_5m_spec("http-polling-ticks-pine-5m"), true);
}

void run_http_polling_native_config(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_http_polling_case(
        runner, library, lib,
        make_transport_native_5m_spec("http-polling-bars-native-config", "replay-http-bars-5m"),
        false);
    verify_http_polling_case(
        runner, library, lib,
        make_transport_native_5m_spec("http-polling-ticks-native-config", "replay-http-ticks-5m"),
        true);
}

std::vector<std::string> encode_ws_messages(const std::vector<std::string>& messages,
                                            std::size_t start, std::size_t count) {
    std::vector<std::string> frames;
    frames.reserve(count + count / 5);
    for (std::size_t i = 0; i < count; ++i) {
        const std::string& msg = messages[start + i];
        if ((i % 7) == 0 && msg.size() > 16) {
            const std::size_t mid = msg.size() / 2;
            frames.push_back(replay_test::ws_frame(1, std::string_view(msg).substr(0, mid), false));
            frames.push_back(replay_test::ws_frame(9, "hb", true));
            frames.push_back(replay_test::ws_frame(0, std::string_view(msg).substr(mid), true));
        } else {
            frames.push_back(replay_test::ws_frame(1, msg, true));
        }
    }
    return frames;
}

void verify_websocket_case(const std::string& runner_bin, const std::string& library_path,
                           const StrategyLib& lib, const CaseSpec& spec, bool tick_mode,
                           bool with_subscribe) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path ledger_path = tmp.path / "ws.sqlite3";
    const fs::path sub_path = tmp.path / "subscribe.json";
    const fs::path primary_fills_path = tmp.path / "primary-fills.jsonl";
    require_precondition(spec.split > 0 && spec.split < spec.bars.size(), spec.name,
                         "non-empty warmup and live WebSocket stream",
                         std::to_string(spec.split) + "/" + std::to_string(spec.bars.size()),
                         "0<split<bars");
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    std::vector<TickEvent> tick_events;
    std::vector<std::string> messages;
    if (tick_mode) {
        tick_events = generate_tick_stream(spec, true);
        messages.reserve(tick_events.size());
        for (const auto& ev : tick_events) messages.push_back(tick_event_json(ev));
    } else {
        messages.reserve(spec.bars.size() - spec.split);
        for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
            messages.push_back(bar_event_json(spec.bars[i]));
        }
    }

    const std::string mode = tick_mode ? "ticks" : "bars";
    const std::string sub_payload =
        "{\"op\":\"subscribe\",\"channel\":\"" + mode + "\",\"symbol\":\"TEST:EXAMPLE\"}";
    if (with_subscribe) write_file(sub_path, sub_payload);

    if (!with_subscribe) {
        replay_test::LocalWebSocketServer server(
            encode_ws_messages(messages, 0, messages.size()), false);
        auto cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed-url", server.url("/stream"),
            ledger_path, mode, spec, config_path);
        cmd.insert(cmd.end(), {"--max-events", std::to_string(messages.size())});
        const auto res = run_process(cmd, tmp.path);
        server.stop();
        require(server.error().empty(), spec.name + " local WS server error: " + server.error());
        require(res.exit_code == 0,
                spec.name + " WS run failed (rc=" + std::to_string(res.exit_code) +
                    "): " + res.stderr_text);
        const auto sum = parse_json(res.stdout_text);
        require_precondition(
            sum.at("inputs_committed").integer<std::uint64_t>() == messages.size() &&
                sum.at("inputs_processed").integer<std::uint64_t>() == messages.size(),
            spec.name, "WS committed/processed counts",
            sum.at("inputs_committed").value + "/" + sum.at("inputs_processed").value,
            std::to_string(messages.size()));
    } else {
        const std::size_t cut = tick_mode ? find_midbar_tick_cut(spec, tick_events, messages.size() / 2)
                                          : messages.size() / 2;
        const std::size_t overlap = std::min<std::size_t>(9, cut - 1);
        require_precondition(overlap > 0 && cut > overlap && cut < messages.size(), spec.name,
                             "valid WS resume cut", std::to_string(cut),
                             "overlap<cut<" + std::to_string(messages.size()));
        {
            replay_test::LocalWebSocketServer server1(encode_ws_messages(messages, 0, cut), true);
            auto cmd1 = build_live_run_cmd_with_source(
                runner_bin, library_path, warmup_path, "--feed-url", server1.url("/stream"),
                ledger_path, mode, spec, config_path);
            cmd1.insert(cmd1.end(),
                        {"--subscribe", sub_path.string(), "--max-events", std::to_string(cut)});
            const auto res1 = run_process(cmd1, tmp.path);
            server1.stop();
            require(server1.error().empty(),
                    spec.name + " local WS server1 error: " + server1.error());
            require(res1.exit_code == 0,
                    spec.name + " WS step 1 failed: " + res1.stderr_text);
            const auto [op1, body1] = server1.subscription();
            require(op1 == 0x81u && body1 == sub_payload,
                    spec.name + " WS step 1 subscription payload mismatch");
            const auto journal1 =
                read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, false);
            const ReplayOutput prefix1 =
                tick_mode ? run_kernel_tick_stream_replay(lib, spec, tick_events, cut)
                          : run_kernel_bar_stream_replay_prefix(lib, spec, cut);
            require_precondition(!prefix1.fills.empty() && journal1.fills.size() == prefix1.fills.size(),
                                 spec.name, "WS step 1 fills == stream prefix",
                                 std::to_string(journal1.fills.size()),
                                 std::to_string(prefix1.fills.size()));
            for (std::size_t i = 0; i < journal1.fills.size(); ++i) {
                compare_fill(spec.name + " ws-step1 vs prefix1", i, prefix1.fills[i],
                             journal1.fills[i], true);
            }
        }
        {
            const std::size_t from_idx = cut - overlap;
            const std::size_t tail_len = messages.size() - from_idx;
            const std::size_t remaining = messages.size() - cut;
            replay_test::LocalWebSocketServer server2(
                encode_ws_messages(messages, from_idx, tail_len), true);
            auto cmd2 = build_live_run_cmd_with_source(
                runner_bin, library_path, warmup_path, "--feed-url", server2.url("/stream"),
                ledger_path, mode, spec, config_path);
            cmd2.insert(cmd2.end(),
                        {"--subscribe", sub_path.string(),
                         "--from-input", std::to_string(from_idx),
                         "--max-events", std::to_string(remaining)});
            const auto res2 = run_process(cmd2, tmp.path);
            server2.stop();
            require(server2.error().empty(),
                    spec.name + " local WS server2 error: " + server2.error());
            require(res2.exit_code == 0,
                    spec.name + " WS step 2 failed: " + res2.stderr_text);
            const auto [op2, body2] = server2.subscription();
            require(op2 == 0x81u && body2 == sub_payload,
                    spec.name + " WS step 2 subscription payload mismatch");
            const auto sum2 = parse_json(res2.stdout_text);
            require_precondition(
                sum2.at("inputs_committed").integer<std::uint64_t>() == messages.size() &&
                    sum2.at("inputs_processed").integer<std::uint64_t>() == remaining &&
                    sum2.at("prefix_skipped").integer<std::uint64_t>() == overlap,
                spec.name, "WS step 2 resume counts",
                sum2.at("inputs_committed").value + "/" + sum2.at("inputs_processed").value + "/" +
                    sum2.at("prefix_skipped").value,
                std::to_string(messages.size()) + "/" + std::to_string(remaining) + "/" +
                    std::to_string(overlap));
        }
    }

    const ReplayOutput primary =
        tick_mode ? run_kernel_tick_array_replay(lib, spec, tick_events, primary_fills_path)
                  : run_kernel_batch_replay(lib, spec, primary_fills_path);
    const ReplayOutput stream =
        tick_mode ? run_kernel_tick_stream_replay(lib, spec, tick_events, tick_events.size())
                  : run_kernel_stream_replay(lib, spec);
    const auto journal =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const std::string report =
        read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_journal_matches_replays(spec.name, journal, primary, stream, report);

    std::cout << "PASS " << spec.name << " fills=" << journal.fills.size()
              << " messages=" << messages.size()
              << (with_subscribe ? " (WS --subscribe + fragmented + resume == replay)\n"
                                 : " (WS no-subscribe + fragmented == replay)\n");
}

bool run_websocket_pine(const std::string& runner, const std::string& library) {
    if (!replay_test::supports_ws_runtime()) {
        std::cout << "SKIP websocket-pine: libcurl lacks WS protocol support\n";
        return false;
    }
    StrategyLib lib(library);
    verify_websocket_case(runner, library, lib,
                          make_transport_pine_1m_spec("websocket-bars-no-subscribe-pine"),
                          false, false);
    verify_websocket_case(runner, library, lib,
                          make_transport_pine_5m_spec("websocket-ticks-subscribe-pine"),
                          true, true);
    return true;
}

bool run_websocket_native_config(const std::string& runner, const std::string& library) {
    if (!replay_test::supports_ws_runtime()) {
        std::cout << "SKIP websocket-native-config: libcurl lacks WS protocol support\n";
        return false;
    }
    StrategyLib lib(library);
    verify_websocket_case(
        runner, library, lib,
        make_transport_native_5m_spec("websocket-bars-no-subscribe-native-config",
                                      "replay-ws-bars-5m"),
        false, false);
    verify_websocket_case(
        runner, library, lib,
        make_transport_native_5m_spec("websocket-ticks-subscribe-native-config",
                                      "replay-ws-ticks-5m"),
        true, true);
    return true;
}

void verify_webhook_single_case(const std::string& runner_bin, const std::string& library_path,
                                const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path ledger_path = tmp.path / "webhook-single.sqlite3";
    const fs::path batch_fills_path = tmp.path / "batch-fills.jsonl";
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    const ReplayOutput batch = run_kernel_batch_replay(lib, spec, batch_fills_path);
    const ReplayOutput stream = run_kernel_stream_replay(lib, spec);
    require_precondition(stream.fills.size() >= 4, spec.name,
                         "enough fills for selective failure and redeliver",
                         std::to_string(stream.fills.size()), ">=4");

    const std::string hmac_env_name = "PF_REPLAY_SINGLE_HMAC";
    const std::string hmac_value = "loopback-replay-single-hmac-01";
    const std::vector<std::pair<std::string, std::string>> child_env = {
        {hmac_env_name, hmac_value},
    };

    replay_test::LocalWebhookReceiver receiver;
    receiver.set_path_hmac("/single", hmac_value);
    receiver.set_fail_sequences("/single", {1, 3});

    auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger_path,
                                  "bars", spec, config_path);
    cmd.insert(cmd.end(), {"--webhook-url", receiver.url("/single"),
                           "--webhook-secret-env", hmac_env_name,
                           "--allow-insecure-http", "--max-attempts", "1"});
    const auto run1 = run_process(cmd, tmp.path, child_env);
    require(run1.exit_code == 0, spec.name + " webhook-url run failed: " + run1.stderr_text);
    require(run1.stdout_text.find(hmac_value) == std::string::npos &&
                run1.stderr_text.find(hmac_value) == std::string::npos,
            spec.name + " HMAC test value leaked to output");
    const auto sum1 = parse_json(run1.stdout_text);
    const std::string deployment = sum1.at("deployment").text();
    require_precondition(
        sum1.at("webhook_failures").integer<std::uint64_t>() == 2 &&
            sum1.at("webhooks_delivered").integer<std::uint64_t>() == stream.fills.size() - 2 &&
            sum1.at("webhooks_pending").integer<std::uint64_t>() == 0,
        spec.name, "initial single-target webhook counts",
        sum1.at("webhooks_delivered").value + "/" + sum1.at("webhook_failures").value + "/" +
            sum1.at("webhooks_pending").value,
        std::to_string(stream.fills.size() - 2) + "/2/0");

    const auto journal =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const std::string report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_journal_matches_replays(spec.name + " journal", journal, batch, stream, report);

    receiver.clear_failures();
    const auto redeliver_failed = run_process(
        {runner_bin, "redeliver", "--ledger", ledger_path.string(), "--deployment", deployment,
         "--target", "default", "--failed-only"},
        tmp.path, child_env);
    require(redeliver_failed.exit_code == 0,
            spec.name + " redeliver --failed-only failed: " + redeliver_failed.stderr_text);
    const auto rd_sum = parse_json(redeliver_failed.stdout_text);
    require_precondition(
        rd_sum.at("selected").integer<std::uint64_t>() == 2 &&
            rd_sum.at("delivered").integer<std::uint64_t>() == 2 &&
            rd_sum.at("failed").integer<std::uint64_t>() == 0 &&
            rd_sum.at("pending").integer<std::uint64_t>() == 0,
        spec.name, "redeliver --failed-only counts", redeliver_failed.stdout_text,
        "selected=2 delivered=2 failed=0 pending=0");

    const auto all_receipts = receiver.receipts();
    const auto errs = receiver.errors();
    require(errs.empty(), spec.name + " receiver validation error: " + (errs.empty() ? "" : errs[0]));
    std::map<std::uint64_t, replay_test::WebhookReceipt> ok_by_seq;
    std::size_t failed_count = 0;
    for (const auto& r : all_receipts) {
        require(r.path == "/single", spec.name + " unexpected webhook path: " + r.path);
        if (r.status == 500) {
            ++failed_count;
            continue;
        }
        require(r.status == 204, spec.name + " unexpected webhook status");
        require(ok_by_seq.emplace(r.sequence, r).second,
                spec.name + " duplicate 204 webhook delivery for sequence " +
                    std::to_string(r.sequence));
    }
    require_precondition(failed_count == 2 && ok_by_seq.size() == journal.fills.size(), spec.name,
                         "delivered 204 fill count == journal fill count",
                         std::to_string(ok_by_seq.size()) + " (500s=" +
                             std::to_string(failed_count) + ")",
                         std::to_string(journal.fills.size()) + " (500s=2)");
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        const std::uint64_t seq = static_cast<std::uint64_t>(i + 1);
        const auto it = ok_by_seq.find(seq);
        require(it != ok_by_seq.end(),
                spec.name + " missing delivered webhook for sequence " + std::to_string(seq));
        require(it->second.body == journal.raw_payloads[i],
                spec.name + " delivered webhook body differs from journal at sequence " +
                    std::to_string(seq));
        const FillRecord delivered_fill = parse_fill_record(parse_json(it->second.body), true);
        compare_fill(spec.name + " delivered vs batch-replay", i, batch.fills[i], delivered_fill,
                     false);
        compare_fill(spec.name + " delivered vs stream-replay", i, stream.fills[i], delivered_fill,
                     true);
    }

    // Exercise explicit --from N redelivery of already-delivered fills.
    const std::size_t before_count = all_receipts.size();
    const std::uint64_t from_seq = static_cast<std::uint64_t>(journal.fills.size() - 1);
    const auto redeliver_from = run_process(
        {runner_bin, "redeliver", "--ledger", ledger_path.string(), "--deployment", deployment,
         "--target", "default", "--from", std::to_string(from_seq), "--include-delivered", "--yes"},
        tmp.path, child_env);
    require(redeliver_from.exit_code == 0,
            spec.name + " redeliver --from failed: " + redeliver_from.stderr_text);
    const auto rf_sum = parse_json(redeliver_from.stdout_text);
    require(rf_sum.at("selected").integer<std::uint64_t>() == 2 &&
                rf_sum.at("delivered").integer<std::uint64_t>() == 2,
            spec.name + " redeliver --from counts mismatch");
    const auto after_receipts = receiver.receipts();
    require(after_receipts.size() == before_count + 2,
            spec.name + " redeliver --from receipt count mismatch");
    std::map<std::uint64_t, replay_test::WebhookReceipt> tail_by_seq;
    for (std::size_t idx = before_count; idx < after_receipts.size(); ++idx) {
        require(after_receipts[idx].status == 204, spec.name + " --from redeliver status");
        tail_by_seq.emplace(after_receipts[idx].sequence, after_receipts[idx]);
    }
    for (std::uint64_t s = from_seq; s <= static_cast<std::uint64_t>(journal.fills.size()); ++s) {
        const auto it = tail_by_seq.find(s);
        require(it != tail_by_seq.end() && it->second.body == journal.raw_payloads[s - 1] &&
                    it->second.idempotency_key == ok_by_seq.at(s).idempotency_key,
                spec.name + " redeliver --from payload/key mismatch at sequence " +
                    std::to_string(s));
    }
    receiver.stop();
    std::cout << "PASS " << spec.name << " fills=" << journal.fills.size()
              << " (--webhook-url + redeliver --failed-only/--from == journal == replay)\n";
}

void verify_webhook_routed_case(const std::string& runner_bin, const std::string& library_path,
                                const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path routes_path = tmp.path / "routes.json";
    const fs::path ledger_path = tmp.path / "webhook-routed.sqlite3";
    const fs::path batch_fills_path = tmp.path / "batch-fills.jsonl";
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    const ReplayOutput batch = run_kernel_batch_replay(lib, spec, batch_fills_path);
    const ReplayOutput stream = run_kernel_stream_replay(lib, spec);

    const std::vector<std::pair<std::string, std::string>> child_env = {
        {"PF_REPLAY_HMAC_ENTRIES", "loopback-replay-entries-hmac-02"},
        {"PF_REPLAY_HMAC_EXITS", "loopback-replay-exits-hmac-03"},
        {"PF_REPLAY_HMAC_FALLBACK", "loopback-replay-fallback-hmac-04"},
    };
    replay_test::LocalWebhookReceiver receiver;
    receiver.set_path_hmac("/entries", child_env[0].second);
    receiver.set_path_hmac("/exits", child_env[1].second);
    receiver.set_path_hmac("/fallback", child_env[2].second);
    receiver.set_fail_first_n("/exits", 1);

    Json rules;
    rules.kind = Json::Kind::Array;
    rules.items.push_back(Json::object({
        {"match", Json::object({{"kind", Json::string("entry")}, {"side", Json::string("long")}})},
        {"target", Json::string("entries")},
    }));
    rules.items.push_back(Json::object({
        {"match", Json::object({{"kind", Json::string("entry")}, {"side", Json::string("short")}})},
        {"target", Json{}},
    }));
    rules.items.push_back(Json::object({
        {"match", Json::object({{"kind", Json::string("exit")}})},
        {"target", Json::string("exits")},
    }));
    Json empty_backoff;
    empty_backoff.kind = Json::Kind::Array;
    const Json routes_doc = Json::object({
        {"schema_version", Json::number("1")},
        {"default_target", Json::string("fallback")},
        {"targets", Json::object({
            {"entries", Json::object({{"url", Json::string(receiver.url("/entries"))},
                                      {"secret_env", Json::string("PF_REPLAY_HMAC_ENTRIES")}})},
            {"exits", Json::object({{"url", Json::string(receiver.url("/exits"))},
                                    {"secret_env", Json::string("PF_REPLAY_HMAC_EXITS")}})},
            {"fallback", Json::object({{"url", Json::string(receiver.url("/fallback"))},
                                       {"secret_env", Json::string("PF_REPLAY_HMAC_FALLBACK")}})},
        })},
        {"rules", std::move(rules)},
        {"delivery", Json::object({
            {"max_in_flight", Json::number("8")},
            {"connect_timeout_ms", Json::number("2000")},
            {"total_timeout_ms", Json::number("5000")},
            {"transport_retries", Json::number("0")},
            {"retry_backoff_ms", std::move(empty_backoff)},
        })},
    });
    write_file(routes_path, routes_doc.dump());

    auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger_path,
                                  "bars", spec, config_path);
    cmd.insert(cmd.end(), {"--webhook-routes", routes_path.string(), "--allow-insecure-http"});
    const auto run1 = run_process(cmd, tmp.path, child_env);
    require(run1.exit_code == 0, spec.name + " routed run failed: " + run1.stderr_text);
    for (const auto& [k, v] : child_env) {
        (void)k;
        require(run1.stdout_text.find(v) == std::string::npos &&
                    run1.stderr_text.find(v) == std::string::npos,
                spec.name + " routed HMAC test value leaked to output");
    }
    const auto sum1 = parse_json(run1.stdout_text);
    const std::string deployment = sum1.at("deployment").text();

    const auto journal = read_and_validate_live_journal(
        runner_bin, ledger_path, tmp.path, spec, true, "pineforge-native-order-action/v2");
    const std::string report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_journal_matches_replays(spec.name + " routed-journal", journal, batch, stream, report);

    std::size_t expected_entries = 0, expected_exits = 0, expected_null = 0;
    std::map<std::uint64_t, std::optional<std::string>> expected_target_by_seq;
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        const auto row = parse_json(journal.raw_payloads[i]);
        const auto& f = journal.fills[i];
        const std::string side =
            (f.leg == "entry") ? (f.action == "buy" ? "long" : "short")
                               : (f.action == "sell" ? "long" : "short");
        require(row.at("order").at("kind").text() == f.leg &&
                    row.at("order").at("side").text() == side,
                spec.name + " v2 order.kind/side mismatch at seq " + std::to_string(f.sequence));
        std::optional<std::string> want_target;
        if (f.leg == "entry" && side == "long") {
            want_target = "entries";
            ++expected_entries;
        } else if (f.leg == "entry" && side == "short") {
            want_target = std::nullopt;
            ++expected_null;
        } else {
            want_target = "exits";
            ++expected_exits;
        }
        const auto& tid = row.at("target_id");
        if (want_target.has_value()) {
            require(tid.kind == Json::Kind::String && tid.text() == *want_target,
                    spec.name + " routed target_id mismatch at seq " + std::to_string(f.sequence));
        } else {
            require(tid.kind == Json::Kind::Null,
                    spec.name + " expected null target_id at seq " + std::to_string(f.sequence));
        }
        const std::string want_delivery_id = delivery_identity(row.at("event_id").text(), want_target);
        require(row.at("delivery_id").text() == want_delivery_id,
                spec.name + " v2 delivery_id mismatch at seq " + std::to_string(f.sequence));
        expected_target_by_seq[f.sequence] = want_target;
    }
    require_precondition(expected_entries > 0 && expected_exits > 0 && expected_null > 0,
                         spec.name, "routed coverage of entries, exits and null journal-only fills",
                         std::to_string(expected_entries) + "/" + std::to_string(expected_exits) +
                             "/" + std::to_string(expected_null),
                         ">0/>0/>0");
    require_precondition(
        sum1.at("webhook_failures").integer<std::uint64_t>() == 1 &&
            sum1.at("webhooks_delivered").integer<std::uint64_t>() ==
                expected_entries + expected_exits - 1,
        spec.name, "initial routed delivery counts",
        sum1.at("webhooks_delivered").value + "/" + sum1.at("webhook_failures").value,
        std::to_string(expected_entries + expected_exits - 1) + "/1");

    receiver.clear_failures();
    const auto rd = run_process(
        {runner_bin, "redeliver", "--ledger", ledger_path.string(), "--deployment", deployment,
         "--target", "exits", "--failed-only"},
        tmp.path, child_env);
    require(rd.exit_code == 0, spec.name + " routed redeliver failed: " + rd.stderr_text);
    const auto rd_sum = parse_json(rd.stdout_text);
    require_precondition(
        rd_sum.at("selected").integer<std::uint64_t>() == 1 &&
            rd_sum.at("delivered").integer<std::uint64_t>() == 1 &&
            rd_sum.at("failed").integer<std::uint64_t>() == 0 &&
            rd_sum.at("pending").integer<std::uint64_t>() == 0,
        spec.name, "routed redeliver counts", rd.stdout_text,
        "selected=1 delivered=1 failed=0 pending=0");

    const auto receipts = receiver.receipts();
    const auto errs = receiver.errors();
    require(errs.empty(), spec.name + " routed receiver error: " + (errs.empty() ? "" : errs[0]));
    std::map<std::uint64_t, replay_test::WebhookReceipt> ok_by_seq;
    std::size_t failed_exits = 0;
    for (const auto& r : receipts) {
        require(r.path != "/fallback", spec.name + " unexpected delivery to fallback target");
        const auto& want_target = expected_target_by_seq.at(r.sequence);
        require(want_target.has_value(),
                spec.name + " null-routed fill was unexpectedly delivered at seq " +
                    std::to_string(r.sequence));
        require(r.path == "/" + *want_target,
                spec.name + " fill routed to wrong path at seq " + std::to_string(r.sequence));
        if (r.status == 500) {
            require(r.path == "/exits", spec.name + " unexpected 500 on non-exits path");
            ++failed_exits;
            continue;
        }
        require(r.status == 204, spec.name + " unexpected routed webhook status");
        require(ok_by_seq.emplace(r.sequence, r).second,
                spec.name + " duplicate 204 routed delivery at seq " + std::to_string(r.sequence));
    }
    require_precondition(
        failed_exits == 1 && ok_by_seq.size() == expected_entries + expected_exits, spec.name,
        "routed delivered 204 count == non-null fill count",
        std::to_string(ok_by_seq.size()) + " (500s=" + std::to_string(failed_exits) + ")",
        std::to_string(expected_entries + expected_exits) + " (500s=1)");
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        const std::uint64_t seq = static_cast<std::uint64_t>(i + 1);
        if (!expected_target_by_seq.at(seq).has_value()) continue;
        const auto it = ok_by_seq.find(seq);
        require(it != ok_by_seq.end(),
                spec.name + " missing routed 204 receipt for seq " + std::to_string(seq));
        require(it->second.body == journal.raw_payloads[i],
                spec.name + " routed delivered body differs from journal at seq " +
                    std::to_string(seq));
        const FillRecord delivered_fill = parse_fill_record(parse_json(it->second.body), true);
        compare_fill(spec.name + " routed-delivered vs batch-replay", i, batch.fills[i],
                     delivered_fill, false);
        compare_fill(spec.name + " routed-delivered vs stream-replay", i, stream.fills[i],
                     delivered_fill, true);
    }
    receiver.stop();
    std::cout << "PASS " << spec.name << " fills=" << journal.fills.size()
              << " entries=" << expected_entries << " exits=" << expected_exits
              << " journal_only=" << expected_null
              << " (--webhook-routes v2 + redeliver == journal == replay)\n";
}

void run_webhook_pine(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_webhook_single_case(runner, library, lib,
                               make_transport_pine_1m_spec("webhook-single-pine-1m"));
    verify_webhook_routed_case(runner, library, lib,
                               make_transport_pine_5m_spec("webhook-routed-pine-5m"));
}

void run_webhook_native_config(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_webhook_single_case(
        runner, library, lib,
        make_transport_native_5m_spec("webhook-single-native-config", "replay-wh-single-5m"));
    verify_webhook_routed_case(
        runner, library, lib,
        make_transport_native_5m_spec("webhook-routed-native-config", "replay-wh-routed-5m"));
}

// How long one step of a running service may take before the test gives up on
// it. It is an upper bound, not a pause: a build with sanitizers on a slow
// machine that is full of other tests needs more than 15 seconds for a step.
constexpr int kServiceWaitMs = 180000;

template <class Pred>
void wait_for_condition(Pred&& pred, int timeout_ms, const std::string& label,
                        const replay_test::InteractiveRunner* runner = nullptr) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        try {
            if (pred()) return;
        } catch (const std::exception&) {
            // Transient file/SQLite lock while child writes atomically.
        }
        if (runner && runner->exited()) {
            throw std::runtime_error(label + ": runner exited early: " + runner->stderr_text());
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            throw std::runtime_error(label + ": timed out waiting for service condition" +
                                     (runner ? " (stderr: " + runner->stderr_text() + ")" : ""));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
}

std::uint64_t query_sqlite_u64(const fs::path& ledger_path, const char* sql) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(ledger_path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        throw std::runtime_error("sqlite open failed during poll");
    }
    struct Close {
        sqlite3* d;
        ~Close() { sqlite3_close(d); }
    } closer{db};
    sqlite3_busy_timeout(db, 100);
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        throw std::runtime_error("sqlite prepare failed during poll");
    }
    struct Fin {
        sqlite3_stmt* s;
        ~Fin() { sqlite3_finalize(s); }
    } fin{stmt};
    if (sqlite3_step(stmt) != SQLITE_ROW) throw std::runtime_error("sqlite step failed during poll");
    return static_cast<std::uint64_t>(sqlite3_column_int64(stmt, 0));
}

void verify_service_lifecycle_case(const std::string& runner_bin, const std::string& library_path,
                                   const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path ledger_path = tmp.path / "service.sqlite3";
    const fs::path status_path = tmp.path / "service.status.json";
    const fs::path control_dir = tmp.path / "control";
    const fs::path batch_fills_path = tmp.path / "batch-fills.jsonl";
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    std::vector<std::string> lines;
    lines.reserve(spec.bars.size() - spec.split);
    for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
        lines.push_back(bar_event_json(spec.bars[i]));
    }
    const std::size_t cut = lines.size() / 2;
    require_precondition(cut > 0 && cut < lines.size(), spec.name, "valid service stdin split",
                         std::to_string(cut), "0<cut<" + std::to_string(lines.size()));

    const ReplayOutput batch = run_kernel_batch_replay(lib, spec, batch_fills_path);
    const ReplayOutput stream = run_kernel_stream_replay(lib, spec);

    replay_test::LocalWebhookReceiver receiver;
    receiver.set_fail_first_n("/svc", 2);

    auto cmd = build_live_run_cmd_with_source(
        runner_bin, library_path, warmup_path, "--feed", "-", ledger_path, "bars", spec,
        config_path);
    cmd.insert(cmd.end(),
               {"--status-file", status_path.string(), "--status-interval", "1",
                "--control-dir", control_dir.string(), "--webhook-url", receiver.url("/svc"),
                "--allow-insecure-http", "--max-attempts", "1"});

    replay_test::InteractiveRunner proc(cmd, tmp.path, "service");
    wait_for_condition(
        [&] {
            if (!fs::exists(status_path)) return false;
            const auto doc = parse_json(read_file(status_path));
            return doc.at("state").text() == "running" && doc.at("ready").value == "true";
        },
        kServiceWaitMs, spec.name + " wait running", &proc);

    // Feed first half of bars and wait for durable commits + 2 failed delivery_log completions.
    proc.write_stdin(join_lines(lines, cut));
    wait_for_condition(
        [&] {
            const auto doc = parse_json(read_file(status_path));
            return doc.at("metrics").at("committed_input").integer<std::uint64_t>() == cut &&
                   query_sqlite_u64(
                       ledger_path,
                       "SELECT COUNT(*) FROM delivery_log WHERE phase='completed' AND success=0") ==
                       2;
        },
        kServiceWaitMs, spec.name + " wait first half committed and failed deliveries logged", &proc);

    // Live liveness + readiness probe must succeed while running.
    const auto probe_live = run_process(
        {runner_bin, "probe", "--status-file", status_path.string(), "--max-age", "10", "--ready"},
        tmp.path);
    require(probe_live.exit_code == 0,
            spec.name + " probe --ready failed while running: " + probe_live.stderr_text);

    const std::string deployment = parse_json(read_file(status_path)).at("deployment").text();
    receiver.clear_failures();
    const auto live_rd = run_process(
        {runner_bin, "redeliver", "--ledger", ledger_path.string(), "--deployment", deployment,
         "--target", "default", "--failed-only", "--control-dir", control_dir.string()},
        tmp.path);
    require(live_rd.exit_code == 0,
            spec.name + " live control-dir redeliver failed: " + live_rd.stderr_text);
    const auto rd_req = parse_json(live_rd.stdout_text);
    require(rd_req.at("queued").value == "true", spec.name + " control-dir request not queued");
    const std::string request_id = rd_req.at("request_id").text();
    const fs::path ack_path = control_dir / (request_id + ".ack.json");
    wait_for_condition([&] { return fs::exists(ack_path); }, kServiceWaitMs,
                       spec.name + " wait control-dir ack", &proc);
    const auto ack = parse_json(read_file(ack_path));
    require(ack.at("accepted").value == "true" &&
                ack.at("selected").integer<std::uint64_t>() == 2 &&
                ack.at("deployment").text() == deployment &&
                ack.at("request_id").text() == request_id,
            spec.name + " control-dir ack mismatch: " + ack.dump());
    const std::string req_sql =
        "SELECT COUNT(*) FROM delivery_log WHERE phase='completed' AND success=1 AND request_id='" +
        request_id + "'";
    wait_for_condition([&] { return query_sqlite_u64(ledger_path, req_sql.c_str()) == 2; },
                       kServiceWaitMs, spec.name + " wait live redelivery completion", &proc);

    // Feed remaining bars and close stdin for clean service stop.
    std::ostringstream tail;
    for (std::size_t i = cut; i < lines.size(); ++i) tail << lines[i] << '\n';
    proc.write_stdin(tail.str());
    proc.close_stdin();
    const int exit_code = proc.wait_exit();
    require(exit_code == 0,
            spec.name + " service run exit=" + std::to_string(exit_code) + ": " +
                proc.stderr_text());

    const auto final_status = parse_json(read_file(status_path));
    require(final_status.at("state").text() == "stopped" &&
                final_status.at("ready").value == "false" &&
                final_status.at("liveness").at("alive").value == "false" &&
                final_status.at("metrics").at("committed_input").integer<std::uint64_t>() ==
                    lines.size(),
            spec.name + " unexpected stopped status file: " + final_status.dump());
    const auto probe_stopped = run_process(
        {runner_bin, "probe", "--status-file", status_path.string(), "--max-age", "10"}, tmp.path);
    require(probe_stopped.exit_code == 1,
            spec.name + " probe unexpectedly succeeded after service stop");

    const auto journal =
        read_and_validate_live_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const std::string report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_journal_matches_replays(spec.name + " service-journal", journal, batch, stream, report);

    const auto receipts = receiver.receipts();
    const auto errs = receiver.errors();
    require(errs.empty(), spec.name + " service receiver error: " + (errs.empty() ? "" : errs[0]));
    std::map<std::uint64_t, replay_test::WebhookReceipt> ok_by_seq;
    for (const auto& r : receipts) {
        if (r.status == 204) {
            require(ok_by_seq.emplace(r.sequence, r).second,
                    spec.name + " duplicate 204 receipt at seq " + std::to_string(r.sequence));
        }
    }
    require_precondition(ok_by_seq.size() == journal.fills.size(), spec.name,
                         "service delivered 204 fills == journal fills",
                         std::to_string(ok_by_seq.size()), std::to_string(journal.fills.size()));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        const std::uint64_t seq = static_cast<std::uint64_t>(i + 1);
        const auto& r = ok_by_seq.at(seq);
        require(r.body == journal.raw_payloads[i],
                spec.name + " service delivered body differs from journal at seq " +
                    std::to_string(seq));
        const FillRecord f = parse_fill_record(parse_json(r.body), true);
        compare_fill(spec.name + " service-delivered vs stream-replay", i, stream.fills[i], f, true);
    }
    receiver.stop();
    std::cout << "PASS " << spec.name << " fills=" << journal.fills.size()
              << " (service --status-file + --control-dir + probe == replay)\n";
}

void verify_service_budget_case(const std::string& runner_bin, const std::string& library_path,
                                const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path empty_feed = tmp.path / "empty.jsonl";
    const fs::path full_feed = tmp.path / "full.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path probe0_ledger = tmp.path / "probe0.sqlite3";
    const fs::path probe_full_ledger = tmp.path / "probe-full.sqlite3";
    const fs::path budget_ledger = tmp.path / "budget.sqlite3";
    const fs::path status_stop_path = tmp.path / "budget-stop.status.json";
    const fs::path status_resume_path = tmp.path / "budget-resume.status.json";
    const fs::path batch_fills_path = tmp.path / "batch-fills.jsonl";
    const std::size_t feed_count = spec.bars.size() - spec.split;
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_file(empty_feed, "");
    write_feed_jsonl(full_feed, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    constexpr const char* kGenerousBudget = "67108864";
    auto probe0_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, empty_feed,
                                         probe0_ledger, "bars", spec, config_path);
    probe0_cmd.insert(probe0_cmd.end(), {"--max-ledger-bytes", kGenerousBudget});
    const auto p0 = run_process(probe0_cmd, tmp.path);
    require(p0.exit_code == 0, spec.name + " probe0 failed: " + p0.stderr_text);
    const std::uint64_t bytes_0 = ledger_bytes(probe0_ledger.string());

    auto probe_full_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed,
                                             probe_full_ledger, "bars", spec, config_path);
    probe_full_cmd.insert(probe_full_cmd.end(), {"--max-ledger-bytes", kGenerousBudget});
    const auto pf = run_process(probe_full_cmd, tmp.path);
    require(pf.exit_code == 0, spec.name + " probe_full failed: " + pf.stderr_text);
    const std::uint64_t bytes_full = ledger_bytes(probe_full_ledger.string());

    require_precondition(bytes_full > bytes_0 + 131072, spec.name,
                         "ledger byte growth sufficient for mid-stream budget stop",
                         std::to_string(bytes_0) + "->" + std::to_string(bytes_full),
                         "growth>131072");
    // Ledger::reserve() requires >=131 KiB of WAL sector-padding headroom above
    // current on-disk bytes, so setting the budget to bytes_full admits a large
    // prefix with fills while guaranteeing exit 3 before the final input.
    const std::uint64_t budget = bytes_full;

    auto budget_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed,
                                         budget_ledger, "bars", spec, config_path);
    budget_cmd.insert(budget_cmd.end(), {"--status-file", status_stop_path.string(),
                                         "--max-ledger-bytes", std::to_string(budget)});
    const auto stop_res = run_process(budget_cmd, tmp.path);
    require_precondition(stop_res.exit_code == 3, spec.name,
                         "storage budget stop exits with code 3",
                         std::to_string(stop_res.exit_code), "3");
    const auto stop_status = parse_json(read_file(status_stop_path));
    require(stop_status.at("state").text() == "storage_budget" &&
                stop_status.at("ready").value == "false" &&
                stop_status.at("readiness").at("storage_below_budget").value == "false" &&
                stop_status.at("liveness").at("alive").value == "false",
            spec.name + " unexpected storage_budget status: " + stop_status.dump());
    const auto probe_budget = run_process(
        {runner_bin, "probe", "--status-file", status_stop_path.string(), "--max-age", "10",
         "--ready"},
        tmp.path);
    require(probe_budget.exit_code == 1,
            spec.name + " probe --ready unexpectedly succeeded after storage_budget stop");

    const auto stop_sum = parse_json(stop_res.stdout_text);
    const std::uint64_t committed = stop_sum.at("inputs_committed").integer<std::uint64_t>();
    require_precondition(committed > 0 && committed < feed_count, spec.name,
                         "mid-stream durable commit count before budget stop",
                         std::to_string(committed), "0<K<" + std::to_string(feed_count));

    const auto partial_journal =
        read_and_validate_live_journal(runner_bin, budget_ledger, tmp.path, spec, false);
    const ReplayOutput prefix =
        run_kernel_bar_stream_replay_prefix(lib, spec, static_cast<std::size_t>(committed));
    require_precondition(!prefix.fills.empty() && partial_journal.fills.size() == prefix.fills.size(),
                         spec.name, "budget-stopped partial fills == stream prefix",
                         std::to_string(partial_journal.fills.size()),
                         std::to_string(prefix.fills.size()));
    for (std::size_t i = 0; i < partial_journal.fills.size(); ++i) {
        compare_fill(spec.name + " budget-stop vs stream-prefix", i, prefix.fills[i],
                     partial_journal.fills[i], true);
    }
    require_precondition(partial_journal.state_hashes.size() == prefix.state_hashes.size(),
                         spec.name, "budget-stopped hash count == prefix count",
                         std::to_string(partial_journal.state_hashes.size()),
                         std::to_string(prefix.state_hashes.size()));
    for (std::size_t i = 0; i < partial_journal.state_hashes.size(); ++i) {
        require(partial_journal.state_hashes[i] == prefix.state_hashes[i],
                spec.name + " budget-stopped state_hash mismatch at input " + std::to_string(i));
    }
    require(read_live_report(runner_bin, budget_ledger, tmp.path, spec.name + " budget-stop") ==
                prefix.report_json,
            spec.name + " budget-stopped report differs from stream prefix");

    // Resume the stopped ledger under a raised budget and prove full live == replay.
    auto resume_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed,
                                         budget_ledger, "bars", spec, config_path);
    resume_cmd.insert(resume_cmd.end(), {"--status-file", status_resume_path.string(),
                                         "--max-ledger-bytes", kGenerousBudget});
    const auto resume_res = run_process(resume_cmd, tmp.path);
    require(resume_res.exit_code == 0,
            spec.name + " budget resume failed: " + resume_res.stderr_text);
    const auto resume_sum = parse_json(resume_res.stdout_text);
    require_precondition(
        resume_sum.at("inputs_committed").integer<std::uint64_t>() == feed_count &&
            resume_sum.at("prefix_skipped").integer<std::uint64_t>() == committed &&
            resume_sum.at("inputs_processed").integer<std::uint64_t>() == feed_count - committed,
        spec.name, "budget resume counts",
        resume_sum.at("inputs_committed").value + "/" + resume_sum.at("prefix_skipped").value +
            "/" + resume_sum.at("inputs_processed").value,
        std::to_string(feed_count) + "/" + std::to_string(committed) + "/" +
            std::to_string(feed_count - committed));

    const auto final_journal =
        read_and_validate_live_journal(runner_bin, budget_ledger, tmp.path, spec, true);
    const ReplayOutput batch = run_kernel_batch_replay(lib, spec, batch_fills_path);
    const ReplayOutput stream = run_kernel_stream_replay(lib, spec);
    const std::string final_report =
        read_live_report(runner_bin, budget_ledger, tmp.path, spec.name + " budget-resumed");
    assert_journal_matches_replays(spec.name + " budget-resumed", final_journal, batch, stream,
                                   final_report);

    std::cout << "PASS " << spec.name << " stopped_at=" << committed << "/" << feed_count
              << " partial_fills=" << partial_journal.fills.size()
              << " total_fills=" << final_journal.fills.size()
              << " (--max-ledger-bytes exit 3 + resume == replay)\n";
}

void run_service_pine(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_service_lifecycle_case(runner, library, lib,
                                  make_transport_pine_1m_spec("service-lifecycle-pine-1m", 120));
    verify_service_budget_case(runner, library, lib,
                               make_transport_pine_1m_spec("service-budget-pine-1m", 320));
}

void run_service_native_config(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_service_lifecycle_case(
        runner, library, lib,
        make_transport_native_5m_spec("service-lifecycle-native-config", "replay-svc-life-5m", 250));
    verify_service_budget_case(
        runner, library, lib,
        make_transport_native_5m_spec("service-budget-native-config", "replay-svc-budget-5m", 480));
}

std::string export_replay_trade_text(const StrategyLib& lib, const CaseSpec& spec,
                                     const std::string& run_id, bool batch_mode) {
    require(lib.engine_layout_version != nullptr &&
                lib.engine_layout_version() == PF_STREAM_ENGINE_LAYOUT_VERSION,
            spec.name + " strategy lacks current engine layout version for trade-text replay");
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "trade-text replay strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    if (batch_mode) {
        std::vector<pf_bar_t> copy = spec.bars;
        lib.run_full(state, copy.data(), static_cast<int>(copy.size()), input_tf.c_str(),
                     script_tf.c_str(), 0, 4, PF_MAGNIFIER_ENDPOINTS, &report);
        const char* err = lib.last_error(state);
        require(!err || *err == '\0', std::string("trade-text batch replay failed: ") + err);
    } else {
        require(lib.stream_begin(state, spec.bars.data(), static_cast<int>(spec.split),
                                 input_tf.c_str(), script_tf.c_str()) == 0,
                "trade-text stream replay begin failed");
        lib.actions_clear(state);
        for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
            require(lib.stream_push_bar(state, &spec.bars[i]) == 0,
                    "trade-text stream replay push_bar failed");
            lib.actions_clear(state);
        }
    }
    const auto& engine = *static_cast<const pineforge::BacktestEngine*>(state);
    const pineforge::report::EngineReportTradeSourceV1 source(engine);
    std::ostringstream out;
    pineforge::report::write_trade_text_companion(out, run_id, source, 4096);
    return out.str();
}

void merge_json_fields_independent(Json& dst, const Json& changes) {
    if (changes.kind != Json::Kind::Object) {
        dst = changes;
        return;
    }
    dst.kind = Json::Kind::Object;
    for (const auto& [name, value] : changes.members) {
        merge_json_fields_independent(dst.members[name], value);
    }
}

void fold_report_delta_independent(Json& doc, const Json& delta) {
    merge_json_fields_independent(doc, delta.at("fields"));
    for (const auto& [name, patch] : delta.at("arrays").members) {
        auto& owner = (name == "closed_trades") ? doc : doc.members["report"];
        owner.kind = Json::Kind::Object;
        auto& values = owner.members[name];
        const auto offset = patch.at("offset").integer<std::size_t>();
        require(offset <= values.items.size() && patch.at("items").kind == Json::Kind::Array,
                "invalid report delta array offset");
        values.kind = Json::Kind::Array;
        values.items.resize(offset);
        values.items.insert(values.items.end(), patch.at("items").items.begin(),
                            patch.at("items").items.end());
    }
}

void verify_trade_text_matches_replays(const StrategyLib& lib, const CaseSpec& spec,
                                       const fs::path& trade_text_path,
                                       const std::string& run_id) {
    const std::string live_bytes = read_file(trade_text_path);
    const auto live_lines = split_lines(live_bytes);
    require_precondition(live_lines.size() >= 3, spec.name,
                         "trade-text companion contains header, trade rows and trailer",
                         std::to_string(live_lines.size()), ">=3");
    const std::string stream_bytes = export_replay_trade_text(lib, spec, run_id, false);
    const std::string batch_bytes = export_replay_trade_text(lib, spec, run_id, true);
    require(live_bytes == stream_bytes,
            spec.name + " --trade-text companion differs from stream replay");
    require(live_bytes == batch_bytes,
            spec.name + " --trade-text companion differs from batch replay");
}

void verify_report_variants_pine_case(const std::string& runner_bin,
                                      const std::string& library_path, const StrategyLib& lib,
                                      const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path batch_fills_path = tmp.path / "batch-fills.jsonl";
    const std::size_t feed_count = spec.bars.size() - spec.split;
    constexpr std::uint64_t kRatioInterval = 7;
    require_precondition(feed_count > 20 && (feed_count % kRatioInterval) != 0, spec.name,
                         "non-multiple feed count for ratio-interval",
                         std::to_string(feed_count), ">20 and %7!=0");
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);
    const std::string feed_text = read_file(feed_path);

    const ReplayOutput batch = run_kernel_batch_replay(lib, spec, batch_fills_path);
    const ReplayOutput stream = run_kernel_stream_replay(lib, spec);

    // 1. --report-jsonl=full + --trade-text
    {
        const fs::path ledger = tmp.path / "full.sqlite3";
        const fs::path trade_text = tmp.path / "full-trades.jsonl";
        auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger,
                                      "bars", spec, config_path);
        cmd.insert(cmd.end(), {"--report-jsonl=full", "--trade-text", trade_text.string()});
        const auto res = run_process(cmd, tmp.path);
        require(res.exit_code == 0, spec.name + " report-jsonl=full failed: " + res.stderr_text);
        const auto out_lines = split_lines(res.stdout_text);
        require_precondition(out_lines.size() == feed_count + 1, spec.name,
                             "report-jsonl=full line count", std::to_string(out_lines.size()),
                             std::to_string(feed_count + 1));
        for (std::size_t i = 0; i < feed_count; ++i) {
            const auto row = parse_json(out_lines[i]);
            require(row.at("schema_version").text() == "pineforge-native-report/v1" &&
                        row.at("input_cursor").integer<std::uint64_t>() == i + 1,
                    spec.name + " unexpected report-jsonl=full row at " + std::to_string(i));
        }
        const auto last_row = parse_json(out_lines[feed_count - 1]);
        require(last_row.at("report").dump() == stream.report_json,
                spec.name + " report-jsonl=full final stdout report differs from replay");
        const auto sum = parse_json(out_lines.back());
        const std::string run_id = sum.at("deployment").text() + ":" + std::to_string(feed_count);
        verify_trade_text_matches_replays(lib, spec, trade_text, run_id);
        const auto journal =
            read_and_validate_live_journal(runner_bin, ledger, tmp.path, spec, true);
        const std::string ledger_report = read_live_report(runner_bin, ledger, tmp.path, spec.name);
        assert_journal_matches_replays(spec.name + " full+trade-text", journal, batch, stream,
                                       ledger_report);
    }

    // 2. --report-jsonl=delta + --ratio-interval 7 (file feed)
    {
        const fs::path ledger = tmp.path / "delta.sqlite3";
        auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger,
                                      "bars", spec, config_path);
        cmd.insert(cmd.end(),
                   {"--report-jsonl=delta", "--ratio-interval", std::to_string(kRatioInterval)});
        const auto res = run_process(cmd, tmp.path);
        require(res.exit_code == 0, spec.name + " report-jsonl=delta failed: " + res.stderr_text);
        const auto out_lines = split_lines(res.stdout_text);
        require_precondition(out_lines.size() == feed_count + 1, spec.name,
                             "report-jsonl=delta line count", std::to_string(out_lines.size()),
                             std::to_string(feed_count + 1));
        Json folded;
        {
            SqliteReader db(ledger);
            const auto snap0 =
                db.column_text("SELECT payload FROM report_snapshots WHERE input_cursor=0");
            require(snap0.size() == 1, spec.name + " missing cursor-0 report_snapshots row");
            fold_report_delta_independent(folded, parse_json(snap0[0]));
        }
        for (std::size_t i = 0; i < feed_count; ++i) {
            const auto row = parse_json(out_lines[i]);
            const std::uint64_t cursor = i + 1;
            const std::uint64_t want_as_of =
                (cursor == feed_count) ? feed_count : (cursor / kRatioInterval) * kRatioInterval;
            require(row.at("schema_version").text() == "pineforge-native-report-delta/v1" &&
                        row.at("input_cursor").integer<std::uint64_t>() == cursor &&
                        row.at("ratios_as_of_input").integer<std::uint64_t>() == want_as_of,
                    spec.name + " unexpected report-jsonl=delta metadata at cursor " +
                        std::to_string(cursor));
            fold_report_delta_independent(folded, row);
        }
        require(folded.at("report").dump() == stream.report_json,
                spec.name + " folded report-jsonl=delta differs from replay");
        const auto prefix11 = run_kernel_bar_stream_replay_prefix(lib, spec, 11);
        const auto rep11 = run_process(
            {runner_bin, "report", "--ledger", ledger.string(), "--at-input", "11", "--verify-full"},
            tmp.path);
        require(rep11.exit_code == 0 &&
                    parse_json(rep11.stdout_text).at("report").dump() == prefix11.report_json,
                spec.name + " --ratio-interval --at-input 11 --verify-full differs from replay");
        const auto journal =
            read_and_validate_live_journal(runner_bin, ledger, tmp.path, spec, true);
        const std::string ledger_report = read_live_report(runner_bin, ledger, tmp.path, spec.name);
        assert_journal_matches_replays(spec.name + " delta+ratio7", journal, batch, stream,
                                       ledger_report);
    }

    // 3. --report-jsonl=delta-v2 + --ratio-interval 7 (stdin pipe with final ratio refresh)
    {
        const fs::path ledger = tmp.path / "delta-v2.sqlite3";
        auto cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed", "-", ledger, "bars", spec,
            config_path);
        cmd.insert(cmd.end(),
                   {"--report-jsonl=delta-v2", "--ratio-interval", std::to_string(kRatioInterval)});
        const auto res = run_process(cmd, tmp.path, {}, feed_text);
        require(res.exit_code == 0,
                spec.name + " report-jsonl=delta-v2 failed: " + res.stderr_text);
        const auto out_lines = split_lines(res.stdout_text);
        require_precondition(out_lines.size() == feed_count + 2, spec.name,
                             "report-jsonl=delta-v2 stdin line count (N input + 1 final + summary)",
                             std::to_string(out_lines.size()), std::to_string(feed_count + 2));
        const auto base_res = run_process(
            {runner_bin, "report", "--ledger", ledger.string(), "--at-input", "0", "--delta-base"},
            tmp.path);
        require(base_res.exit_code == 0,
                spec.name + " report --delta-base failed: " + base_res.stderr_text);
        const auto base_doc = parse_json(base_res.stdout_text);
        require(base_doc.at("schema_version").text() == "pineforge-native-report-base/v2",
                spec.name + " unexpected delta-base schema_version");
        Json folded = base_doc.at("document");
        for (std::size_t i = 0; i < feed_count; ++i) {
            const auto row = parse_json(out_lines[i]);
            const std::uint64_t cursor = i + 1;
            const std::uint64_t want_as_of = (cursor / kRatioInterval) * kRatioInterval;
            const bool want_exact = (want_as_of == cursor);
            require(row.at("schema_version").text() == "pineforge-native-report-delta/v2" &&
                        row.at("kind").text() == "input" &&
                        row.at("input_cursor").integer<std::uint64_t>() == cursor &&
                        row.at("ratios").at("as_of_input").integer<std::uint64_t>() == want_as_of &&
                        (row.at("ratios").at("exact").value == "true") == want_exact,
                    spec.name + " unexpected delta-v2 input row at cursor " +
                        std::to_string(cursor));
            fold_report_delta_independent(folded, row);
        }
        const auto final_row = parse_json(out_lines[feed_count]);
        require(final_row.at("schema_version").text() == "pineforge-native-report-delta/v2" &&
                    final_row.at("kind").text() == "final" &&
                    final_row.at("input_cursor").integer<std::uint64_t>() == feed_count &&
                    final_row.at("ratios").at("as_of_input").integer<std::uint64_t>() ==
                        feed_count &&
                    final_row.at("ratios").at("exact").value == "true",
                spec.name + " unexpected delta-v2 final refresh row");
        fold_report_delta_independent(folded, final_row);
        require(folded.at("report").dump() == stream.report_json,
                spec.name + " folded delta-v2 stdin report differs from replay");
        const auto journal =
            read_and_validate_live_journal(runner_bin, ledger, tmp.path, spec, true);
        const std::string ledger_report = read_live_report(runner_bin, ledger, tmp.path, spec.name);
        assert_journal_matches_replays(spec.name + " delta-v2+ratio7", journal, batch, stream,
                                       ledger_report);
    }

    std::cout << "PASS " << spec.name << " fills=" << stream.fills.size()
              << " (--report-jsonl=full|delta|delta-v2 + --ratio-interval + --trade-text == replay)\n";
}

void verify_report_variants_native_case(const std::string& runner_bin,
                                        const std::string& library_path, const StrategyLib& lib,
                                        const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path batch_fills_path = tmp.path / "batch-fills.jsonl";
    const std::size_t feed_count = spec.bars.size() - spec.split;
    constexpr std::uint64_t kRatioInterval = 7;
    require_precondition(feed_count > 20 && (feed_count % kRatioInterval) != 0, spec.name,
                         "non-multiple feed count for native ratio-interval",
                         std::to_string(feed_count), ">20 and %7!=0");
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);
    write_file(config_path, native_config_json(spec.native));
    const std::string feed_text = read_file(feed_path);

    const ReplayOutput batch = run_kernel_batch_replay(lib, spec, batch_fills_path);
    const ReplayOutput stream = run_kernel_stream_replay(lib, spec);

    // Baseline default retention run.
    const fs::path base_ledger = tmp.path / "default.sqlite3";
    const auto base_res = run_process(
        build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, base_ledger, "bars",
                           spec, config_path),
        tmp.path);
    require(base_res.exit_code == 0, spec.name + " default retention failed: " + base_res.stderr_text);
    const auto base_journal =
        read_and_validate_live_journal(runner_bin, base_ledger, tmp.path, spec, true);
    assert_journal_matches_replays(
        spec.name + " default-retention", base_journal, batch, stream,
        read_live_report(runner_bin, base_ledger, tmp.path, spec.name + " default"));

    // All three --native-event-retention values with --report-jsonl=full|delta and --trade-text.
    for (const std::string& retention : {"window", "commands", "full"}) {
        const fs::path ledger = tmp.path / ("ret-" + retention + ".sqlite3");
        const fs::path trade_text = tmp.path / ("ret-" + retention + "-trades.jsonl");
        auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger,
                                      "bars", spec, config_path);
        const std::string report_flag =
            (retention == "commands") ? "--report-jsonl=delta" : "--report-jsonl=full";
        cmd.insert(cmd.end(), {"--native-event-retention", retention, report_flag,
                               "--trade-text", trade_text.string()});
        const auto res = run_process(cmd, tmp.path);
        require(res.exit_code == 0,
                spec.name + " retention=" + retention + " failed: " + res.stderr_text);
        require(res.stderr_text.find("is not applied") == std::string::npos,
                spec.name + " --native-event-retention " + retention + " was not applied");
        const auto out_lines = split_lines(res.stdout_text);
        require_precondition(out_lines.size() == feed_count + 1, spec.name + " " + retention,
                             "stdout line count", std::to_string(out_lines.size()),
                             std::to_string(feed_count + 1));
        if (retention == "commands") {
            Json folded;
            {
                SqliteReader db(ledger);
                const auto snap0 =
                    db.column_text("SELECT payload FROM report_snapshots WHERE input_cursor=0");
                require(snap0.size() == 1, spec.name + " missing cursor-0 snapshot");
                fold_report_delta_independent(folded, parse_json(snap0[0]));
            }
            for (std::size_t i = 0; i < feed_count; ++i) {
                fold_report_delta_independent(folded, parse_json(out_lines[i]));
            }
            require(folded.at("report").dump() == stream.report_json,
                    spec.name + " retention=commands folded delta report differs from replay");
        } else {
            require(parse_json(out_lines[feed_count - 1]).at("report").dump() == stream.report_json,
                    spec.name + " retention=" + retention + " full report differs from replay");
        }
        const auto sum = parse_json(out_lines.back());
        const std::string run_id = sum.at("deployment").text() + ":" + std::to_string(feed_count);
        verify_trade_text_matches_replays(lib, spec, trade_text, run_id);
        const auto journal =
            read_and_validate_live_journal(runner_bin, ledger, tmp.path, spec, true);
        require(journal.raw_actions_stdout == base_journal.raw_actions_stdout,
                spec.name + " retention=" + retention + " altered actions journal bytes");
        assert_journal_matches_replays(
            spec.name + " retention=" + retention, journal, batch, stream,
            read_live_report(runner_bin, ledger, tmp.path, spec.name + " " + retention));
    }

    // Combined memory-bounded mode: --native-event-retention window + --report-jsonl=delta-v2 +
    // --ratio-interval 7 + --trade-text over stdin pipe.
    {
        const fs::path ledger = tmp.path / "window-delta-v2.sqlite3";
        const fs::path trade_text = tmp.path / "window-delta-v2-trades.jsonl";
        auto cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed", "-", ledger, "bars", spec,
            config_path);
        cmd.insert(cmd.end(),
                   {"--native-event-retention", "window", "--report-jsonl=delta-v2",
                    "--ratio-interval", std::to_string(kRatioInterval),
                    "--trade-text", trade_text.string()});
        const auto res = run_process(cmd, tmp.path, {}, feed_text);
        require(res.exit_code == 0,
                spec.name + " window+delta-v2+ratio7 failed: " + res.stderr_text);
        require(res.stderr_text.find("is not applied") == std::string::npos,
                spec.name + " window+delta-v2 retention was not applied");
        const auto out_lines = split_lines(res.stdout_text);
        require_precondition(out_lines.size() == feed_count + 2, spec.name + " window-delta-v2",
                             "stdin delta-v2 line count (N input + 1 final + summary)",
                             std::to_string(out_lines.size()), std::to_string(feed_count + 2));
        const auto base_rep = run_process(
            {runner_bin, "report", "--ledger", ledger.string(), "--at-input", "0", "--delta-base"},
            tmp.path);
        require(base_rep.exit_code == 0,
                spec.name + " window --delta-base failed: " + base_rep.stderr_text);
        Json folded = parse_json(base_rep.stdout_text).at("document");
        for (std::size_t i = 0; i < feed_count; ++i) {
            const auto row = parse_json(out_lines[i]);
            require(row.at("schema_version").text() == "pineforge-native-report-delta/v2" &&
                        row.at("kind").text() == "input",
                    spec.name + " unexpected window delta-v2 input row");
            fold_report_delta_independent(folded, row);
        }
        const auto final_row = parse_json(out_lines[feed_count]);
        require(final_row.at("kind").text() == "final" &&
                    final_row.at("ratios").at("exact").value == "true",
                spec.name + " unexpected window delta-v2 final refresh row");
        fold_report_delta_independent(folded, final_row);
        require(folded.at("report").dump() == stream.report_json,
                spec.name + " folded window+delta-v2 report differs from replay");

        const auto sum = parse_json(out_lines.back());
        const std::string run_id = sum.at("deployment").text() + ":" + std::to_string(feed_count);
        verify_trade_text_matches_replays(lib, spec, trade_text, run_id);
        const auto journal =
            read_and_validate_live_journal(runner_bin, ledger, tmp.path, spec, true);
        assert_journal_matches_replays(
            spec.name + " window+delta-v2+ratio7", journal, batch, stream,
            read_live_report(runner_bin, ledger, tmp.path, spec.name + " window-delta-v2"));
    }

    std::cout << "PASS " << spec.name << " fills=" << stream.fills.size()
              << " (--native-event-retention window|commands|full + --report-jsonl=full|delta|delta-v2"
                 " + --ratio-interval + --trade-text == replay)\n";
}

void run_report_variants_pine(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_report_variants_pine_case(
        runner, library, lib,
        make_transport_pine_1m_spec("report-variants-pine-1m", 120));
}

void run_report_variants_native_config(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_report_variants_native_case(
        runner, library, lib,
        make_transport_native_5m_spec("report-variants-native-config-5m", "replay-rep-var-5m",
                                      250));
}

struct OrderEventRecord {
    std::string event;
    std::uint64_t kernel_ordinal = 0;
    std::string event_id;
    std::string deployment;
    std::optional<std::int64_t> timestamp;
    std::optional<std::int64_t> bar_index;
    bool step_sourced_bar = false;
    bool step_sourced_timestamp = false;
    Json order;
};

struct OrderEventKindCounts {
    std::size_t creates = 0;
    std::size_t replaces = 0;
    std::size_t cancels = 0;
    std::size_t submit_rejects = 0;
    std::size_t replace_rejects = 0;
    std::size_t match_rejects = 0;
    std::size_t arms = 0;
    std::size_t quantity_bounds = 0;
    std::size_t no_effects = 0;
};

bool is_valid_order_event_kind(const std::string& kind) {
    return kind == "order_create" || kind == "order_replace" || kind == "order_cancel" ||
           kind == "order_reject" || kind == "order_arm" || kind == "order_quantity_bound" ||
           kind == "order_no_effect";
}

bool json_values_equal(const Json& expected, const Json& actual, const std::string& path,
                       std::string& diff) {
    if (expected.kind != actual.kind) {
        diff = path + " kind mismatch: expected=" + expected.dump() + " actual=" + actual.dump();
        return false;
    }
    switch (expected.kind) {
    case Json::Kind::Null:
        return true;
    case Json::Kind::Bool:
        if (expected.value != actual.value) {
            diff = path + " bool mismatch: expected=" + expected.value + " actual=" + actual.value;
            return false;
        }
        return true;
    case Json::Kind::String:
        if (expected.text() != actual.text()) {
            diff = path + " string mismatch: expected=" + expected.dump() +
                   " actual=" + actual.dump();
            return false;
        }
        return true;
    case Json::Kind::Number: {
        if (expected.value == actual.value) return true;
        const bool is_float =
            expected.value.find_first_of(".eE") != std::string::npos ||
            actual.value.find_first_of(".eE") != std::string::npos;
        if (!is_float) {
            diff = path + " integer mismatch: expected=" + expected.value +
                   " actual=" + actual.value;
            return false;
        }
        if (double_bits(expected.real()) != double_bits(actual.real())) {
            diff = path + " real mismatch: expected=" + expected.value + " actual=" + actual.value;
            return false;
        }
        return true;
    }
    case Json::Kind::Array:
        if (expected.items.size() != actual.items.size()) {
            diff = path + " array size mismatch: expected=" +
                   std::to_string(expected.items.size()) +
                   " actual=" + std::to_string(actual.items.size());
            return false;
        }
        for (std::size_t i = 0; i < expected.items.size(); ++i) {
            if (!json_values_equal(expected.items[i], actual.items[i],
                                   path + "[" + std::to_string(i) + "]", diff)) {
                return false;
            }
        }
        return true;
    case Json::Kind::Object:
        if (expected.members.size() != actual.members.size()) {
            diff = path + " key count mismatch: expected=" + expected.dump() +
                   " actual=" + actual.dump();
            return false;
        }
        for (const auto& [k, v] : expected.members) {
            const auto it = actual.members.find(k);
            if (it == actual.members.end()) {
                diff = path + "." + k + " missing in actual";
                return false;
            }
            if (!json_values_equal(v, it->second, path + "." + k, diff)) return false;
        }
        return true;
    }
    diff = path + " unknown json kind";
    return false;
}

OrderEventRecord parse_replay_order_event(const Json& row) {
    OrderEventRecord rec;
    rec.event = row.at("event").text();
    rec.kernel_ordinal = row.at("kernel_ordinal").integer<std::uint64_t>();
    const auto& bar_v = row.at("bar_index");
    if (bar_v.kind != Json::Kind::Null) rec.bar_index = bar_v.integer<std::int64_t>();
    const auto& ts_v = row.at("timestamp");
    if (ts_v.kind != Json::Kind::Null) rec.timestamp = ts_v.integer<std::int64_t>();
    rec.step_sourced_bar = (row.at("step_sourced_bar").value == "true");
    rec.step_sourced_timestamp = (row.at("step_sourced_timestamp").value == "true");
    rec.order = row.at("order");
    return rec;
}

void compare_order_event(const std::string& label, std::size_t index,
                         const OrderEventRecord& expected, const OrderEventRecord& actual,
                         bool compare_step_sourced) {
    const std::string prefix =
        label + " mismatch at order_event[" + std::to_string(index) + "] (ordinal=" +
        std::to_string(actual.kernel_ordinal) + ", kind=" + actual.event + "): ";
    require(expected.event == actual.event,
            prefix + "event expected=" + expected.event + " actual=" + actual.event);
    require(expected.kernel_ordinal == actual.kernel_ordinal,
            prefix + "kernel_ordinal expected=" + std::to_string(expected.kernel_ordinal) +
                " actual=" + std::to_string(actual.kernel_ordinal));
    require(actual.bar_index.has_value() && actual.timestamp.has_value(),
            prefix + "live record missing bar_index or timestamp");
    if (compare_step_sourced || !expected.step_sourced_bar) {
        require(expected.bar_index.has_value(),
                prefix + "replay missing bar_index for compared record");
        require(*expected.bar_index == *actual.bar_index,
                prefix + "bar_index expected=" + std::to_string(*expected.bar_index) +
                    " actual=" + std::to_string(*actual.bar_index));
    }
    if (compare_step_sourced || !expected.step_sourced_timestamp) {
        require(expected.timestamp.has_value(),
                prefix + "replay missing timestamp for compared record");
        require(*expected.timestamp == *actual.timestamp,
                prefix + "timestamp expected=" + std::to_string(*expected.timestamp) +
                    " actual=" + std::to_string(*actual.timestamp));
    }
    std::string diff;
    require(json_values_equal(expected.order, actual.order, "order", diff), prefix + diff);
}

struct OrderEventsReplayOutput {
    std::vector<OrderEventRecord> order_events;
    std::vector<FillRecord> fills;
    std::vector<std::string> state_hashes;
    std::string report_json;
    std::uint64_t warmup_end_ordinal = 0;
};

struct OrderEventsLiveJournal {
    std::vector<OrderEventRecord> order_events;
    std::vector<FillRecord> fills;
    std::vector<std::string> fill_payloads;
    std::vector<std::uint64_t> fill_db_ordinals;
    std::vector<std::string> state_hashes;
    std::vector<std::string> canonical_inputs;
    std::string raw_actions_stdout;
    std::string deployment;
    OrderEventKindCounts counts;
    bool saw_entry = false;
    bool saw_exit = false;
    bool saw_buy = false;
    bool saw_sell = false;
};

OrderEventsLiveJournal read_and_validate_order_events_journal(
        const std::string& runner_bin, const fs::path& ledger_path, const fs::path& workdir,
        const CaseSpec& spec, bool require_full_coverage,
        const std::string& expected_fill_schema = "pineforge-native-order-action/v1") {
    const auto actions_res = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, workdir);
    require(actions_res.exit_code == 0,
            spec.name + " pineforge-live actions failed: " + actions_res.stderr_text);
    const auto cli_payloads = split_lines(actions_res.stdout_text);
    std::vector<std::string> db_payloads;
    std::vector<std::string> db_ordinals;
    OrderEventsLiveJournal journal;
    journal.raw_actions_stdout = actions_res.stdout_text;
    {
        SqliteReader db(ledger_path);
        db_payloads = db.column_text("SELECT payload FROM events ORDER BY ordinal");
        db_ordinals = db.column_text("SELECT ordinal FROM events ORDER BY ordinal");
        journal.state_hashes = db.column_text("SELECT state_hash FROM inputs ORDER BY input_index");
        journal.canonical_inputs =
            db.column_text("SELECT canonical_json FROM inputs ORDER BY input_index");
    }
    require_precondition(cli_payloads == db_payloads, spec.name,
                         "actions CLI journal matches SQLite events table byte for byte",
                         std::to_string(cli_payloads.size()), std::to_string(db_payloads.size()));
    require_precondition(db_ordinals.size() == cli_payloads.size(), spec.name,
                         "SQLite events ordinal count matches payload count",
                         std::to_string(db_ordinals.size()), std::to_string(cli_payloads.size()));

    const std::string& expected_symbol = spec.native.present ? spec.native.tickerid : spec.symbol;
    const std::string& expected_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    std::uint64_t prev_kernel_ordinal = 0;

    for (std::size_t idx = 0; idx < cli_payloads.size(); ++idx) {
        const auto row = parse_json(cli_payloads[idx]);
        const std::string schema = row.at("schema_version").text();
        const std::string row_deployment = row.at("deployment").text();
        require(!row_deployment.empty(), spec.name + " empty deployment in live journal record");
        if (journal.deployment.empty()) journal.deployment = row_deployment;
        else require(journal.deployment == row_deployment,
                     spec.name + " inconsistent deployment across live journal records");
        require(row.at("symbol").text() == expected_symbol &&
                    row.at("timeframe").text() == expected_tf,
                spec.name + " unexpected symbol/timeframe in live journal record");

        if (schema == "pineforge-native-order-event/v1") {
            OrderEventRecord rec;
            rec.event = row.at("event").text();
            require(is_valid_order_event_kind(rec.event),
                    spec.name + " unexpected order event kind: " + rec.event);
            rec.kernel_ordinal = row.at("kernel_ordinal").integer<std::uint64_t>();
            require(rec.kernel_ordinal > prev_kernel_ordinal,
                    spec.name + " non-increasing kernel_ordinal: " +
                        std::to_string(rec.kernel_ordinal));
            prev_kernel_ordinal = rec.kernel_ordinal;
            rec.deployment = row_deployment;
            rec.event_id = row.at("event_id").text();
            const std::string expected_id = sha256_hex(
                row_deployment + ":order-event:" + std::to_string(rec.kernel_ordinal) + ":" +
                rec.event);
            require(rec.event_id == expected_id,
                    spec.name + " event_id sha256 mismatch at ordinal " +
                        std::to_string(rec.kernel_ordinal));
            rec.timestamp = row.at("timestamp").integer<std::int64_t>();
            rec.bar_index = row.at("bar_index").integer<std::int64_t>();
            rec.order = row.at("order");

            if (rec.event == "order_create") ++journal.counts.creates;
            else if (rec.event == "order_replace") ++journal.counts.replaces;
            else if (rec.event == "order_cancel") ++journal.counts.cancels;
            else if (rec.event == "order_arm") ++journal.counts.arms;
            else if (rec.event == "order_quantity_bound") ++journal.counts.quantity_bounds;
            else if (rec.event == "order_no_effect") ++journal.counts.no_effects;
            else if (rec.event == "order_reject") {
                const std::string stage = rec.order.at("reject_stage").text();
                if (stage == "submit") ++journal.counts.submit_rejects;
                else if (stage == "replace") ++journal.counts.replace_rejects;
                else if (stage == "match") ++journal.counts.match_rejects;
                else throw std::runtime_error(spec.name + " unknown reject_stage: " + stage);
            }
            journal.order_events.push_back(std::move(rec));
        } else if (schema == expected_fill_schema) {
            require(row.at("event").text() == "order_action",
                    spec.name + " unexpected fill event kind: " + row.at("event").text());
            const auto fill = parse_fill_record(row, true);
            require(fill.sequence == journal.fills.size() + 1,
                    spec.name + " non-contiguous live fill sequence: " +
                        std::to_string(fill.sequence));
            require_precondition(fill.entry_incarnation > 0, spec.name,
                                 "nonzero entry_incarnation on live fill",
                                 std::to_string(fill.entry_incarnation), ">0");
            if (fill.leg == "entry") journal.saw_entry = true;
            if (fill.leg == "exit") journal.saw_exit = true;
            if (fill.action == "buy") journal.saw_buy = true;
            if (fill.action == "sell") journal.saw_sell = true;
            journal.fills.push_back(fill);
            journal.fill_payloads.push_back(cli_payloads[idx]);
            journal.fill_db_ordinals.push_back(std::stoull(db_ordinals[idx]));
        } else {
            throw std::runtime_error(spec.name + " unexpected schema_version: " + schema);
        }
    }

    if (require_full_coverage) {
        require_precondition(!journal.order_events.empty(), spec.name,
                             "non-empty live order_events",
                             std::to_string(journal.order_events.size()), ">0");
        require_precondition(!journal.fills.empty(), spec.name, "non-empty live fills",
                             std::to_string(journal.fills.size()), ">0");
        require_precondition(
            journal.saw_entry && journal.saw_exit && journal.saw_buy && journal.saw_sell,
            spec.name, "coverage of entry/exit and buy/sell fills",
            std::to_string(journal.saw_entry) + "/" + std::to_string(journal.saw_exit) + "/" +
                std::to_string(journal.saw_buy) + "/" + std::to_string(journal.saw_sell),
            "1/1/1/1");
    }
    return journal;
}

void assert_order_event_ids_preserved(const std::string& label,
                                      const std::vector<OrderEventRecord>& earlier,
                                      const std::vector<OrderEventRecord>& later) {
    require_precondition(later.size() >= earlier.size(), label,
                         "resumed order_events count >= earlier prefix count",
                         std::to_string(later.size()), ">=" + std::to_string(earlier.size()));
    for (std::size_t i = 0; i < earlier.size(); ++i) {
        require(earlier[i].event_id == later[i].event_id &&
                    earlier[i].kernel_ordinal == later[i].kernel_ordinal &&
                    earlier[i].event == later[i].event,
                label + " event_id changed across resume at index " + std::to_string(i));
    }
}

OrderEventsReplayOutput run_kernel_batch_order_events_replay(
        const StrategyLib& lib, const CaseSpec& spec, const fs::path& workdir,
        std::uint64_t warmup_end_ordinal) {
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "batch oe strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    require(lib.retain_events(state) == 0, "batch oe pf_replay_retain_events failed");
    std::vector<pf_bar_t> copy = spec.bars;
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    lib.run_full(state, copy.data(), static_cast<int>(copy.size()), input_tf.c_str(),
                 script_tf.c_str(), 0, 4, PF_MAGNIFIER_ENDPOINTS, &report);
    const char* err = lib.last_error(state);
    require(!err || *err == '\0', std::string("batch oe replay failed: ") + (err ? err : ""));
    const fs::path fills_path = workdir / "oe-batch-fills.jsonl";
    const fs::path oe_path = workdir / "oe-batch-order-events.jsonl";
    require(lib.export_fills(state, fills_path.c_str()) == 0, "batch oe export_fills failed");
    require(lib.export_order_events(state, oe_path.c_str(), nullptr, 0, 0) == 0,
            "batch oe export_order_events failed");

    OrderEventsReplayOutput out;
    out.report_json = native_report_json(report).dump();
    out.warmup_end_ordinal = warmup_end_ordinal;
    const std::int64_t live_origin_floor = live_first_origin_input_index(spec);
    for (const auto& line : split_lines(read_file(fills_path))) {
        const auto row = parse_json(line);
        if (row.at("origin_input_index").integer<std::int64_t>() >= live_origin_floor) {
            out.fills.push_back(parse_fill_record(row, false));
        }
    }
    for (const auto& line : split_lines(read_file(oe_path))) {
        const auto rec = parse_replay_order_event(parse_json(line));
        if (rec.kernel_ordinal > warmup_end_ordinal) {
            out.order_events.push_back(rec);
        }
    }
    return out;
}

OrderEventsReplayOutput run_kernel_bar_stream_order_events_replay(
        const StrategyLib& lib, const CaseSpec& spec, std::size_t live_count,
        const fs::path& workdir) {
    require(spec.split + live_count <= spec.bars.size(), "bar oe stream prefix out of range");
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "bar oe stream strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    require(lib.retain_events(state) == 0, "bar oe stream pf_replay_retain_events failed");
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    require(lib.stream_begin(state, spec.bars.data(), static_cast<int>(spec.split),
                             input_tf.c_str(), script_tf.c_str()) == 0,
            std::string("bar oe stream_begin failed: ") +
                (lib.last_error(state) ? lib.last_error(state) : ""));
    lib.actions_clear(state);

    OrderEventsReplayOutput out;
    std::uint64_t cur_ord = 0;
    std::int64_t step_bar = 0, floor_ms = 0;
    require(lib.step_snapshot(state, &cur_ord, &step_bar, &floor_ms) == 0,
            "bar oe warmup step_snapshot failed");
    out.warmup_end_ordinal = cur_ord;

    std::vector<ReplayOrderEventStep> steps;
    steps.reserve(live_count);
    for (std::size_t i = 0; i < live_count; ++i) {
        require(lib.stream_push_bar(state, &spec.bars[spec.split + i]) == 0,
                std::string("bar oe push_bar failed: ") +
                    (lib.last_error(state) ? lib.last_error(state) : ""));
        drain_stream_actions(lib, state, out.fills);
        out.state_hashes.push_back(std::to_string(lib.state_hash(state)));
        std::uint64_t next_ord = cur_ord;
        require(lib.step_snapshot(state, &next_ord, &step_bar, &floor_ms) == 0,
                "bar oe step_snapshot failed");
        if (next_ord > cur_ord) {
            steps.push_back({cur_ord + 1, next_ord, step_bar, floor_ms});
            cur_ord = next_ord;
        }
    }
    const fs::path oe_path = workdir / "oe-bar-stream-order-events.jsonl";
    require(lib.export_order_events(state, oe_path.c_str(), steps.data(), steps.size(), 1) == 0,
            "bar oe export_order_events failed");
    for (const auto& line : split_lines(read_file(oe_path))) {
        out.order_events.push_back(parse_replay_order_event(parse_json(line)));
    }
    require(lib.stream_fill_report(state, &report) == 0, "bar oe stream_fill_report failed");
    out.report_json = native_report_json(report).dump();
    return out;
}

OrderEventsReplayOutput run_kernel_tick_stream_order_events_replay(
        const StrategyLib& lib, const CaseSpec& spec, const std::vector<TickEvent>& events,
        std::size_t event_count, const fs::path& workdir) {
    require(event_count <= events.size(), "tick oe stream prefix out of range");
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "tick oe stream strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    require(lib.retain_events(state) == 0, "tick oe stream pf_replay_retain_events failed");
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    require(lib.stream_begin(state, spec.bars.data(), static_cast<int>(spec.split),
                             input_tf.c_str(), script_tf.c_str()) == 0,
            std::string("tick oe stream_begin failed: ") +
                (lib.last_error(state) ? lib.last_error(state) : ""));
    lib.actions_clear(state);

    OrderEventsReplayOutput out;
    std::uint64_t cur_ord = 0;
    std::int64_t step_bar = 0, floor_ms = 0;
    require(lib.step_snapshot(state, &cur_ord, &step_bar, &floor_ms) == 0,
            "tick oe warmup step_snapshot failed");
    out.warmup_end_ordinal = cur_ord;

    std::vector<ReplayOrderEventStep> steps;
    steps.reserve(event_count);
    for (std::size_t i = 0; i < event_count; ++i) {
        const auto& ev = events[i];
        if (ev.is_time) {
            require(lib.stream_advance_time(state, ev.time_ms) == 0,
                    std::string("tick oe advance_time failed: ") +
                        (lib.last_error(state) ? lib.last_error(state) : ""));
        } else {
            require(lib.stream_push_tick(state, &ev.tick) == 0,
                    std::string("tick oe push_tick failed: ") +
                        (lib.last_error(state) ? lib.last_error(state) : ""));
        }
        drain_stream_actions(lib, state, out.fills);
        out.state_hashes.push_back(std::to_string(lib.state_hash(state)));
        std::uint64_t next_ord = cur_ord;
        require(lib.step_snapshot(state, &next_ord, &step_bar, &floor_ms) == 0,
                "tick oe step_snapshot failed");
        if (next_ord > cur_ord) {
            steps.push_back({cur_ord + 1, next_ord, step_bar, floor_ms});
            cur_ord = next_ord;
        }
    }
    const fs::path oe_path = workdir / "oe-tick-stream-order-events.jsonl";
    require(lib.export_order_events(state, oe_path.c_str(), steps.data(), steps.size(), 1) == 0,
            "tick oe export_order_events failed");
    for (const auto& line : split_lines(read_file(oe_path))) {
        out.order_events.push_back(parse_replay_order_event(parse_json(line)));
    }
    require(lib.stream_fill_report(state, &report) == 0, "tick oe stream_fill_report failed");
    out.report_json = native_report_json(report).dump();
    return out;
}

OrderEventsReplayOutput run_kernel_tick_array_order_events_replay(
        const StrategyLib& lib, const CaseSpec& spec, const std::vector<TickEvent>& events,
        const fs::path& workdir) {
    pf_strategy_t state = lib.create(nullptr);
    require(state != nullptr, "tick array oe strategy_create failed");
    pf_report_t report{};
    struct Guard {
        const StrategyLib& lib;
        pf_strategy_t state;
        pf_report_t& report;
        ~Guard() {
            lib.free_report(&report);
            lib.destroy(state);
        }
    } guard{lib, state, report};
    configure_handle(lib, state, spec);
    require(lib.retain_events(state) == 0, "tick array oe pf_replay_retain_events failed");
    const std::string& input_tf = spec.native.present ? spec.native.input_tf : spec.input_tf;
    const std::string& script_tf = spec.native.present ? spec.native.script_tf : spec.script_tf;
    require(lib.stream_begin(state, spec.bars.data(), static_cast<int>(spec.split),
                             input_tf.c_str(), script_tf.c_str()) == 0,
            std::string("tick array oe stream_begin failed: ") +
                (lib.last_error(state) ? lib.last_error(state) : ""));
    lib.actions_clear(state);
    std::uint64_t warmup_ord = 0;
    std::int64_t step_bar = 0, floor_ms = 0;
    require(lib.step_snapshot(state, &warmup_ord, &step_bar, &floor_ms) == 0,
            "tick array oe warmup step_snapshot failed");
    std::size_t pos = 0;
    while (pos < events.size()) {
        if (events[pos].is_time) {
            require(lib.stream_advance_time(state, events[pos].time_ms) == 0,
                    std::string("tick array oe advance_time failed: ") +
                        (lib.last_error(state) ? lib.last_error(state) : ""));
            ++pos;
        } else {
            std::vector<pf_trade_tick_t> batch;
            while (pos < events.size() && !events[pos].is_time && batch.size() < 64) {
                batch.push_back(events[pos].tick);
                ++pos;
            }
            require(lib.stream_push_ticks(state, batch.data(), static_cast<int>(batch.size())) == 0,
                    std::string("tick array oe push_ticks failed: ") +
                        (lib.last_error(state) ? lib.last_error(state) : ""));
        }
        lib.actions_clear(state);
    }
    require(lib.stream_fill_report(state, &report) == 0, "tick array oe stream_fill_report failed");
    const fs::path fills_path = workdir / "oe-tick-array-fills.jsonl";
    const fs::path oe_path = workdir / "oe-tick-array-order-events.jsonl";
    require(lib.export_fills(state, fills_path.c_str()) == 0, "tick array oe export_fills failed");
    require(lib.export_order_events(state, oe_path.c_str(), nullptr, 0, 0) == 0,
            "tick array oe export_order_events failed");
    OrderEventsReplayOutput out;
    out.report_json = native_report_json(report).dump();
    out.warmup_end_ordinal = warmup_ord;
    const std::int64_t live_origin_floor = live_first_origin_input_index(spec);
    for (const auto& line : split_lines(read_file(fills_path))) {
        const auto row = parse_json(line);
        if (row.at("origin_input_index").integer<std::int64_t>() >= live_origin_floor) {
            out.fills.push_back(parse_fill_record(row, false));
        }
    }
    for (const auto& line : split_lines(read_file(oe_path))) {
        const auto rec = parse_replay_order_event(parse_json(line));
        if (rec.kernel_ordinal > warmup_ord) {
            out.order_events.push_back(rec);
        }
    }
    return out;
}

constexpr const char* kArrayReplayStepNote =
    "array-replay omits step-sourced order_create/order_replace bar_index and drain-step fallback "
    "bar_index/timestamp; stream-replay compares all fields";

std::string format_order_event_counts(const OrderEventKindCounts& c) {
    return "create=" + std::to_string(c.creates) +
           " replace=" + std::to_string(c.replaces) +
           " cancel=" + std::to_string(c.cancels) +
           " reject=" + std::to_string(c.submit_rejects) + "/" +
           std::to_string(c.replace_rejects) + "/" + std::to_string(c.match_rejects) +
           " arm=" + std::to_string(c.arms) +
           " qbound=" + std::to_string(c.quantity_bounds) +
           " no_effect=" + std::to_string(c.no_effects);
}

void assert_order_events_match_replays(const std::string& label,
                                       const OrderEventsLiveJournal& journal,
                                       const OrderEventsReplayOutput& array_rep,
                                       const OrderEventsReplayOutput& stream,
                                       const std::string& live_report,
                                       bool check_hashes = true) {
    require_precondition(journal.order_events.size() == stream.order_events.size(), label,
                         "live order_event count == stream replay count",
                         std::to_string(journal.order_events.size()),
                         std::to_string(stream.order_events.size()));
    require_precondition(journal.order_events.size() == array_rep.order_events.size(), label,
                         "live order_event count == array replay count",
                         std::to_string(journal.order_events.size()),
                         std::to_string(array_rep.order_events.size()));
    for (std::size_t i = 0; i < journal.order_events.size(); ++i) {
        compare_order_event(label + " live vs stream-replay", i, stream.order_events[i],
                            journal.order_events[i], true);
        compare_order_event(label + " live vs array-replay", i, array_rep.order_events[i],
                            journal.order_events[i], false);
    }
    require_precondition(journal.fills.size() == stream.fills.size(), label,
                         "live fill count == stream replay count",
                         std::to_string(journal.fills.size()), std::to_string(stream.fills.size()));
    require_precondition(journal.fills.size() == array_rep.fills.size(), label,
                         "live fill count == array replay count",
                         std::to_string(journal.fills.size()),
                         std::to_string(array_rep.fills.size()));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        compare_fill(label + " live vs array-replay", i, array_rep.fills[i], journal.fills[i],
                     false);
        compare_fill(label + " live vs stream-replay", i, stream.fills[i], journal.fills[i], true);
    }
    if (check_hashes) {
        require_precondition(journal.state_hashes.size() == stream.state_hashes.size(), label,
                             "live hash count == stream replay hash count",
                             std::to_string(journal.state_hashes.size()),
                             std::to_string(stream.state_hashes.size()));
        for (std::size_t i = 0; i < journal.state_hashes.size(); ++i) {
            require(journal.state_hashes[i] == stream.state_hashes[i],
                    label + " state_hash mismatch at input " + std::to_string(i));
        }
    }
    require(live_report == array_rep.report_json,
            label + " cumulative report differs from array replay");
    require(live_report == stream.report_json,
            label + " cumulative report differs from stream replay");
}

void verify_bars_order_events_case(const std::string& runner_bin, const std::string& library_path,
                                   const StrategyLib& lib, const CaseSpec& spec,
                                   bool require_all_kinds = false) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    require_precondition(spec.split > 0 && spec.split < spec.bars.size(), spec.name,
                         "non-empty warmup and live feed",
                         std::to_string(spec.split) + "/" + std::to_string(spec.bars.size()),
                         "0<split<bars");
    const std::size_t feed_count = spec.bars.size() - spec.split;
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    auto run_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger_path,
                                      "bars", spec, config_path);
    run_cmd.push_back("--order-events");
    const auto live_run = run_process(run_cmd, tmp.path);
    require(live_run.exit_code == 0,
            spec.name + " pineforge-live --order-events failed (rc=" +
                std::to_string(live_run.exit_code) + "): " + live_run.stderr_text);
    const auto summary = parse_json(live_run.stdout_text);
    require_precondition(
        summary.at("inputs_committed").integer<std::uint64_t>() == feed_count &&
            summary.at("inputs_processed").integer<std::uint64_t>() == feed_count,
        spec.name, "committed/processed input count",
        summary.at("inputs_committed").value + "/" + summary.at("inputs_processed").value,
        std::to_string(feed_count));

    const auto journal =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, true);
    require(journal.deployment == summary.at("deployment").text(),
            spec.name + " deployment mismatch between run summary and journal");
    if (require_all_kinds) {
        const auto& c = journal.counts;
        require_precondition(
            c.creates > 0 && c.replaces > 0 && c.cancels > 0 && c.submit_rejects > 0 &&
                c.replace_rejects > 0 && c.match_rejects > 0 && c.arms > 0 &&
                c.quantity_bounds > 0 && c.no_effects > 0,
            spec.name, "coverage of all 9 non-fill order record kinds",
            format_order_event_counts(c), "all >0");
    }

    const auto stream = run_kernel_bar_stream_order_events_replay(lib, spec, feed_count, tmp.path);
    const auto batch = run_kernel_batch_order_events_replay(lib, spec, tmp.path,
                                                            stream.warmup_end_ordinal);
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name, journal, batch, stream, live_report);

    const auto replay_run = run_process(run_cmd, tmp.path);
    require(replay_run.exit_code == 0,
            spec.name + " recovery replay failed: " + replay_run.stderr_text);
    const auto replay_summary = parse_json(replay_run.stdout_text);
    require(replay_summary.at("inputs_processed").integer<std::uint64_t>() == 0 &&
                replay_summary.at("prefix_skipped").integer<std::uint64_t>() == feed_count,
            spec.name + " recovery replay summary mismatch");
    const auto actions_after = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, tmp.path);
    require(actions_after.exit_code == 0 && actions_after.stdout_text == journal.raw_actions_stdout,
            spec.name + " order-events journal changed after recovery replay");

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " (" << format_order_event_counts(journal.counts) << ") fills="
              << journal.fills.size() << " [" << kArrayReplayStepNote << "]\n";
}

void verify_ticks_order_events_case(const std::string& runner_bin, const std::string& library_path,
                                    const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "ticks.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    require_precondition(spec.split > 0 && spec.split < spec.bars.size(), spec.name,
                         "non-empty warmup and live ticks",
                         std::to_string(spec.split) + "/" + std::to_string(spec.bars.size()),
                         "0<split<bars");
    const auto events = generate_tick_stream(spec, true);
    require_precondition(!events.empty(), spec.name, "non-empty generated tick events",
                         std::to_string(events.size()), ">0");
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    std::vector<std::string> lines;
    lines.reserve(events.size());
    for (const auto& ev : events) lines.push_back(tick_event_json(ev));
    write_lines_file(feed_path, lines);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    auto run_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger_path,
                                      "ticks", spec, config_path);
    run_cmd.push_back("--order-events");
    const auto live_run = run_process(run_cmd, tmp.path);
    require(live_run.exit_code == 0,
            spec.name + " pineforge-live ticks --order-events failed (rc=" +
                std::to_string(live_run.exit_code) + "): " + live_run.stderr_text);
    const auto summary = parse_json(live_run.stdout_text);
    require_precondition(
        summary.at("inputs_committed").integer<std::uint64_t>() == events.size() &&
            summary.at("inputs_processed").integer<std::uint64_t>() == events.size(),
        spec.name, "committed/processed tick count",
        summary.at("inputs_committed").value + "/" + summary.at("inputs_processed").value,
        std::to_string(events.size()));

    const auto journal =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const auto stream =
        run_kernel_tick_stream_order_events_replay(lib, spec, events, events.size(), tmp.path);
    const auto array_rep =
        run_kernel_tick_array_order_events_replay(lib, spec, events, tmp.path);
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name, journal, array_rep, stream, live_report);

    const auto replay_run = run_process(run_cmd, tmp.path);
    require(replay_run.exit_code == 0,
            spec.name + " tick recovery replay failed: " + replay_run.stderr_text);
    const auto replay_summary = parse_json(replay_run.stdout_text);
    require(replay_summary.at("inputs_processed").integer<std::uint64_t>() == 0 &&
                replay_summary.at("prefix_skipped").integer<std::uint64_t>() == events.size(),
            spec.name + " tick recovery replay summary mismatch");
    const auto actions_after = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, tmp.path);
    require(actions_after.exit_code == 0 && actions_after.stdout_text == journal.raw_actions_stdout,
            spec.name + " tick order-events journal changed after recovery replay");

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " (" << format_order_event_counts(journal.counts) << ") fills="
              << journal.fills.size() << " [" << kArrayReplayStepNote << "]\n";
}

void verify_batch_framed_order_events_case(const std::string& runner_bin,
                                           const std::string& library_path, const StrategyLib& lib,
                                           const CaseSpec& spec, bool tick_mode,
                                           const std::vector<std::size_t>& batch_pattern) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "batched.jsonl";
    const fs::path swapped_path = tmp.path / "batched-swapped.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    std::vector<TickEvent> tick_events;
    std::vector<std::string> raw_events;
    if (tick_mode) {
        tick_events = generate_tick_stream(spec, true);
        raw_events.reserve(tick_events.size());
        for (const auto& ev : tick_events) raw_events.push_back(tick_event_json(ev));
    } else {
        raw_events.reserve(spec.bars.size() - spec.split);
        for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
            raw_events.push_back(bar_event_json(spec.bars[i]));
        }
    }
    const auto slices = make_batch_slices(raw_events.size(), batch_pattern);
    std::vector<std::string> framed_lines, swapped_lines;
    for (std::size_t f = 0; f < slices.size(); ++f) {
        const auto [start, count] = slices[f];
        framed_lines.push_back(format_batch_frame(raw_events, start, count, (f % 2) == 1));
        swapped_lines.push_back(format_batch_frame(raw_events, start, count, (f % 2) == 0));
    }
    write_lines_file(feed_path, framed_lines);
    write_lines_file(swapped_path, swapped_lines);

    const std::string mode = tick_mode ? "ticks" : "bars";
    auto run_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger_path,
                                      mode, spec, config_path);
    run_cmd.push_back("--order-events");
    const auto live_run = run_process(run_cmd, tmp.path);
    require(live_run.exit_code == 0,
            spec.name + " batch --order-events failed: " + live_run.stderr_text);
    const auto summary = parse_json(live_run.stdout_text);
    require_precondition(
        summary.at("inputs_committed").integer<std::uint64_t>() == slices.size() &&
            summary.at("inputs_processed").integer<std::uint64_t>() == slices.size(),
        spec.name, "committed/processed batch frame count",
        summary.at("inputs_committed").value + "/" + summary.at("inputs_processed").value,
        std::to_string(slices.size()));

    const auto journal =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const OrderEventsReplayOutput stream =
        tick_mode ? run_kernel_tick_stream_order_events_replay(lib, spec, tick_events,
                                                               tick_events.size(), tmp.path)
                  : run_kernel_bar_stream_order_events_replay(lib, spec,
                                                              spec.bars.size() - spec.split,
                                                              tmp.path);
    const OrderEventsReplayOutput array_rep =
        tick_mode ? run_kernel_tick_array_order_events_replay(lib, spec, tick_events, tmp.path)
                  : run_kernel_batch_order_events_replay(lib, spec, tmp.path,
                                                         stream.warmup_end_ordinal);
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name, journal, array_rep, stream, live_report, false);
    require_precondition(journal.state_hashes.size() == slices.size(), spec.name,
                         "live batch hash count == frame count",
                         std::to_string(journal.state_hashes.size()),
                         std::to_string(slices.size()));
    for (std::size_t f = 0; f < slices.size(); ++f) {
        const std::size_t boundary_idx = slices[f].first + slices[f].second - 1;
        require(journal.state_hashes[f] == stream.state_hashes[boundary_idx],
                spec.name + " batch state_hash mismatch at frame " + std::to_string(f));
    }

    auto swapped_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, swapped_path,
                                          ledger_path, mode, spec, config_path);
    swapped_cmd.push_back("--order-events");
    const auto swapped_run = run_process(swapped_cmd, tmp.path);
    require(swapped_run.exit_code == 0,
            spec.name + " swapped batch recovery failed: " + swapped_run.stderr_text);
    const auto actions_after = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, tmp.path);
    require(actions_after.exit_code == 0 && actions_after.stdout_text == journal.raw_actions_stdout,
            spec.name + " batch order-events journal changed after swapped recovery");

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " (" << format_order_event_counts(journal.counts) << ") frames=" << slices.size()
              << " [" << kArrayReplayStepNote << "]\n";
}

OrderEventsLiveJournal verify_stop_resume_bars_order_events_case(
        const std::string& runner_bin, const std::string& library_path,
        const StrategyLib& lib, const CaseSpec& spec, std::size_t cut1, std::size_t cut2,
        bool use_from_input, std::size_t overlap) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path full_feed_path = tmp.path / "full.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path oneshot_ledger = tmp.path / "oneshot.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    const std::size_t feed_count = spec.bars.size() - spec.split;
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    std::vector<std::string> bar_lines;
    bar_lines.reserve(feed_count);
    for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
        bar_lines.push_back(bar_event_json(spec.bars[i]));
    }
    write_lines_file(full_feed_path, bar_lines);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    // Step 1: stop mid-stream with --max-events cut1.
    auto cmd1 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                   ledger_path, "bars", spec, config_path);
    cmd1.insert(cmd1.end(), {"--order-events", "--max-events", std::to_string(cut1)});
    const auto run1 = run_process(cmd1, tmp.path);
    require(run1.exit_code == 0, spec.name + " step 1 failed: " + run1.stderr_text);
    const auto journal1 =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, false);
    const auto prefix1 = run_kernel_bar_stream_order_events_replay(lib, spec, cut1, tmp.path);
    require_precondition(!prefix1.order_events.empty() &&
                             journal1.order_events.size() == prefix1.order_events.size(),
                         spec.name, "step 1 order_events == stream prefix",
                         std::to_string(journal1.order_events.size()),
                         std::to_string(prefix1.order_events.size()));
    for (std::size_t i = 0; i < journal1.order_events.size(); ++i) {
        compare_order_event(spec.name + " step1 vs prefix1", i, prefix1.order_events[i],
                            journal1.order_events[i], true);
    }

    // Step 2: resume to cut2.
    std::vector<std::string> cmd2;
    if (use_from_input) {
        const std::size_t from1 = cut1 - overlap;
        const fs::path tail1_path = tmp.path / "tail1.jsonl";
        write_lines_file(tail1_path, std::vector<std::string>(bar_lines.begin() + from1,
                                                              bar_lines.begin() + cut2));
        cmd2 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail1_path, ledger_path,
                                  "bars", spec, config_path);
        cmd2.insert(cmd2.end(), {"--order-events", "--from-input", std::to_string(from1)});
    } else {
        cmd2 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                  ledger_path, "bars", spec, config_path);
        cmd2.insert(cmd2.end(),
                    {"--order-events", "--max-events", std::to_string(cut2 - cut1)});
    }
    const auto run2 = run_process(cmd2, tmp.path);
    require(run2.exit_code == 0, spec.name + " step 2 failed: " + run2.stderr_text);
    const auto journal2 =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, false);
    const auto prefix2 = run_kernel_bar_stream_order_events_replay(lib, spec, cut2, tmp.path);
    require_precondition(prefix2.order_events.size() > prefix1.order_events.size() &&
                             journal2.order_events.size() == prefix2.order_events.size(),
                         spec.name, "step 2 order_events grew and match stream prefix",
                         std::to_string(journal2.order_events.size()),
                         std::to_string(prefix2.order_events.size()));
    assert_order_event_ids_preserved(spec.name + " step1->step2", journal1.order_events,
                                     journal2.order_events);
    for (std::size_t i = 0; i < journal2.order_events.size(); ++i) {
        compare_order_event(spec.name + " step2 vs prefix2", i, prefix2.order_events[i],
                            journal2.order_events[i], true);
    }

    // Step 3: resume to completion.
    std::vector<std::string> cmd3;
    if (use_from_input) {
        const fs::path tail2_path = tmp.path / "tail2.jsonl";
        write_lines_file(tail2_path,
                         std::vector<std::string>(bar_lines.begin() + cut2, bar_lines.end()));
        cmd3 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail2_path, ledger_path,
                                  "bars", spec, config_path);
        cmd3.insert(cmd3.end(), {"--order-events", "--from-input", std::to_string(cut2)});
    } else {
        cmd3 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                  ledger_path, "bars", spec, config_path);
        cmd3.push_back("--order-events");
    }
    const auto run3 = run_process(cmd3, tmp.path);
    require(run3.exit_code == 0, spec.name + " step 3 failed: " + run3.stderr_text);

    // One-shot run proves byte-identical journal & event_ids against resumed union.
    auto oneshot_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                          oneshot_ledger, "bars", spec, config_path);
    oneshot_cmd.push_back("--order-events");
    const auto oneshot_run = run_process(oneshot_cmd, tmp.path);
    require(oneshot_run.exit_code == 0, spec.name + " one-shot failed: " + oneshot_run.stderr_text);
    const auto oneshot_journal =
        read_and_validate_order_events_journal(runner_bin, oneshot_ledger, tmp.path, spec, true);

    const auto journal =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, true);
    assert_order_event_ids_preserved(spec.name + " step2->final", journal2.order_events,
                                     journal.order_events);
    require(journal.raw_actions_stdout == oneshot_journal.raw_actions_stdout,
            spec.name + " resumed journal differs from one-shot --order-events journal");

    const auto stream = run_kernel_bar_stream_order_events_replay(lib, spec, feed_count, tmp.path);
    const auto batch = run_kernel_batch_order_events_replay(lib, spec, tmp.path,
                                                            stream.warmup_end_ordinal);
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name, journal, batch, stream, live_report);

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " (" << format_order_event_counts(journal.counts) << ") event_id_stable=true ["
              << kArrayReplayStepNote << "]\n";
    return journal;
}

void verify_stop_resume_ticks_order_events_case(const std::string& runner_bin,
                                                const std::string& library_path,
                                                const StrategyLib& lib, const CaseSpec& spec,
                                                std::size_t overlap) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path full_feed_path = tmp.path / "ticks-full.jsonl";
    const fs::path tail1_path = tmp.path / "ticks-tail1.jsonl";
    const fs::path tail2_path = tmp.path / "ticks-tail2.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path oneshot_ledger = tmp.path / "oneshot.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    const auto events = generate_tick_stream(spec, true);
    const std::size_t cut1 = find_midbar_tick_cut(spec, events, events.size() / 3);
    const std::size_t cut2 = find_midbar_tick_cut(spec, events, (2 * events.size()) / 3);
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    std::vector<std::string> lines;
    lines.reserve(events.size());
    for (const auto& ev : events) lines.push_back(tick_event_json(ev));
    write_lines_file(full_feed_path, lines);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    auto cmd1 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                   ledger_path, "ticks", spec, config_path);
    cmd1.insert(cmd1.end(), {"--order-events", "--max-events", std::to_string(cut1)});
    const auto run1 = run_process(cmd1, tmp.path);
    require(run1.exit_code == 0, spec.name + " step 1 failed: " + run1.stderr_text);
    const auto journal1 =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, false);
    const auto prefix1 =
        run_kernel_tick_stream_order_events_replay(lib, spec, events, cut1, tmp.path);
    require_precondition(!prefix1.order_events.empty() &&
                             journal1.order_events.size() == prefix1.order_events.size(),
                         spec.name, "step 1 tick order_events == stream prefix",
                         std::to_string(journal1.order_events.size()),
                         std::to_string(prefix1.order_events.size()));
    for (std::size_t i = 0; i < journal1.order_events.size(); ++i) {
        compare_order_event(spec.name + " step1 vs tick-prefix1", i, prefix1.order_events[i],
                            journal1.order_events[i], true);
    }

    const std::size_t from1 = cut1 - overlap;
    write_lines_file(tail1_path,
                     std::vector<std::string>(lines.begin() + from1, lines.begin() + cut2));
    auto cmd2 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail1_path, ledger_path,
                                   "ticks", spec, config_path);
    cmd2.insert(cmd2.end(), {"--order-events", "--from-input", std::to_string(from1)});
    const auto run2 = run_process(cmd2, tmp.path);
    require(run2.exit_code == 0, spec.name + " step 2 failed: " + run2.stderr_text);
    const auto journal2 =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, false);
    assert_order_event_ids_preserved(spec.name + " step1->step2", journal1.order_events,
                                     journal2.order_events);

    write_lines_file(tail2_path, std::vector<std::string>(lines.begin() + cut2, lines.end()));
    auto cmd3 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail2_path, ledger_path,
                                   "ticks", spec, config_path);
    cmd3.insert(cmd3.end(), {"--order-events", "--from-input", std::to_string(cut2)});
    const auto run3 = run_process(cmd3, tmp.path);
    require(run3.exit_code == 0, spec.name + " step 3 failed: " + run3.stderr_text);

    auto oneshot_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed_path,
                                          oneshot_ledger, "ticks", spec, config_path);
    oneshot_cmd.push_back("--order-events");
    const auto oneshot_run = run_process(oneshot_cmd, tmp.path);
    require(oneshot_run.exit_code == 0, spec.name + " one-shot failed: " + oneshot_run.stderr_text);
    const auto oneshot_journal =
        read_and_validate_order_events_journal(runner_bin, oneshot_ledger, tmp.path, spec, true);

    const auto journal =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, true);
    assert_order_event_ids_preserved(spec.name + " step2->final", journal2.order_events,
                                     journal.order_events);
    require(journal.raw_actions_stdout == oneshot_journal.raw_actions_stdout,
            spec.name + " resumed tick journal differs from one-shot --order-events journal");

    const auto stream =
        run_kernel_tick_stream_order_events_replay(lib, spec, events, events.size(), tmp.path);
    const auto array_rep =
        run_kernel_tick_array_order_events_replay(lib, spec, events, tmp.path);
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name, journal, array_rep, stream, live_report);

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " (" << format_order_event_counts(journal.counts) << ") event_id_stable=true ["
              << kArrayReplayStepNote << "]\n";
}

void verify_stop_resume_batch_order_events_case(const std::string& runner_bin,
                                                const std::string& library_path,
                                                const StrategyLib& lib, const CaseSpec& spec,
                                                const std::vector<std::size_t>& batch_pattern) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path full_path = tmp.path / "batch-full.jsonl";
    const fs::path tail1_path = tmp.path / "batch-tail1.jsonl";
    const fs::path tail2_path = tmp.path / "batch-tail2.jsonl";
    const fs::path ledger_path = tmp.path / "ledger.sqlite3";
    const fs::path config_path = tmp.path / "native.json";
    const auto events = generate_tick_stream(spec, true);
    std::vector<std::string> raw_events;
    raw_events.reserve(events.size());
    for (const auto& ev : events) raw_events.push_back(tick_event_json(ev));
    const auto slices = make_batch_slices(raw_events.size(), batch_pattern);
    const std::size_t cut1 = slices.size() / 3;
    const std::size_t cut2 = (2 * slices.size()) / 3;
    const std::size_t overlap = 3;
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    std::vector<std::string> full_frames, swapped_frames;
    for (std::size_t f = 0; f < slices.size(); ++f) {
        const auto [start, count] = slices[f];
        full_frames.push_back(format_batch_frame(raw_events, start, count, (f % 2) == 1));
        swapped_frames.push_back(format_batch_frame(raw_events, start, count, (f % 2) == 0));
    }
    write_lines_file(full_path, full_frames);

    auto cmd1 = build_live_run_cmd(runner_bin, library_path, warmup_path, full_path, ledger_path,
                                   "ticks", spec, config_path);
    cmd1.insert(cmd1.end(), {"--order-events", "--max-events", std::to_string(cut1)});
    require(run_process(cmd1, tmp.path).exit_code == 0, spec.name + " batch step 1 failed");
    const auto journal1 =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, false);

    const std::size_t from1 = cut1 - overlap;
    write_lines_file(tail1_path, std::vector<std::string>(swapped_frames.begin() + from1,
                                                          swapped_frames.begin() + cut2));
    auto cmd2 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail1_path, ledger_path,
                                   "ticks", spec, config_path);
    cmd2.insert(cmd2.end(), {"--order-events", "--from-input", std::to_string(from1)});
    require(run_process(cmd2, tmp.path).exit_code == 0, spec.name + " batch step 2 failed");
    const auto journal2 =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, false);
    assert_order_event_ids_preserved(spec.name + " batch step1->step2", journal1.order_events,
                                     journal2.order_events);

    write_lines_file(tail2_path,
                     std::vector<std::string>(full_frames.begin() + cut2, full_frames.end()));
    auto cmd3 = build_live_run_cmd(runner_bin, library_path, warmup_path, tail2_path, ledger_path,
                                   "ticks", spec, config_path);
    cmd3.insert(cmd3.end(), {"--order-events", "--from-input", std::to_string(cut2)});
    require(run_process(cmd3, tmp.path).exit_code == 0, spec.name + " batch step 3 failed");

    const auto journal =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, true);
    assert_order_event_ids_preserved(spec.name + " batch step2->final", journal2.order_events,
                                     journal.order_events);
    const auto stream =
        run_kernel_tick_stream_order_events_replay(lib, spec, events, events.size(), tmp.path);
    const auto array_rep =
        run_kernel_tick_array_order_events_replay(lib, spec, events, tmp.path);
    const std::string live_report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name, journal, array_rep, stream, live_report, false);
    require_precondition(journal.state_hashes.size() == slices.size(), spec.name,
                         "resumed batch hash count == frame count",
                         std::to_string(journal.state_hashes.size()),
                         std::to_string(slices.size()));
    for (std::size_t f = 0; f < slices.size(); ++f) {
        const std::size_t boundary_idx = slices[f].first + slices[f].second - 1;
        require(journal.state_hashes[f] == stream.state_hashes[boundary_idx],
                spec.name + " batch state_hash mismatch at frame " + std::to_string(f));
    }

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " (" << format_order_event_counts(journal.counts) << ") event_id_stable=true ["
              << kArrayReplayStepNote << "]\n";
}

void verify_http_polling_order_events_case(const std::string& runner_bin,
                                           const std::string& library_path, const StrategyLib& lib,
                                           const CaseSpec& spec, bool tick_mode) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path check_ledger = tmp.path / "http-check.sqlite3";
    const fs::path poll_ledger = tmp.path / "http-poll.sqlite3";
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    std::vector<TickEvent> tick_events;
    std::vector<std::string> lines;
    if (tick_mode) {
        tick_events = generate_tick_stream(spec, true);
        lines.reserve(tick_events.size());
        for (const auto& ev : tick_events) lines.push_back(tick_event_json(ev));
    } else {
        lines.reserve(spec.bars.size() - spec.split);
        for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
            lines.push_back(bar_event_json(spec.bars[i]));
        }
    }
    const std::size_t cut1 = lines.size() / 3;
    const std::size_t cut2 = (2 * lines.size()) / 3;

    const OrderEventsReplayOutput stream =
        tick_mode ? run_kernel_tick_stream_order_events_replay(lib, spec, tick_events,
                                                               tick_events.size(), tmp.path)
                  : run_kernel_bar_stream_order_events_replay(lib, spec,
                                                              spec.bars.size() - spec.split,
                                                              tmp.path);
    const OrderEventsReplayOutput array_rep =
        tick_mode ? run_kernel_tick_array_order_events_replay(lib, spec, tick_events, tmp.path)
                  : run_kernel_batch_order_events_replay(lib, spec, tmp.path,
                                                         stream.warmup_end_ordinal);
    const std::string mode = tick_mode ? "ticks" : "bars";

    {
        replay_test::LocalHttpSnapshotServer check_server({join_lines(lines, lines.size())});
        auto check_cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed-url", check_server.url("/snapshot"),
            check_ledger, mode, spec, config_path);
        check_cmd.insert(check_cmd.end(), {"--order-events", "--check"});
        const auto run1 = run_process(check_cmd, tmp.path);
        require(run1.exit_code == 0,
                spec.name + " HTTP --check --order-events failed: " + run1.stderr_text);
        const auto journal =
            read_and_validate_order_events_journal(runner_bin, check_ledger, tmp.path, spec, true);
        const std::string report =
            read_live_report(runner_bin, check_ledger, tmp.path, spec.name + " http-check");
        assert_order_events_match_replays(spec.name + " http-check", journal, array_rep, stream,
                                          report);
        const auto run2 = run_process(check_cmd, tmp.path);
        require(run2.exit_code == 0, spec.name + " HTTP re-check failed: " + run2.stderr_text);
        const auto actions_after = run_process(
            {runner_bin, "actions", "--ledger", check_ledger.string(), "--after", "0"}, tmp.path);
        require(actions_after.exit_code == 0 &&
                    actions_after.stdout_text == journal.raw_actions_stdout,
                spec.name + " HTTP re-check altered order-events journal");
        check_server.stop();
    }

    {
        replay_test::LocalHttpSnapshotServer poll_server({
            join_lines(lines, cut1),
            join_lines(lines, cut1),
            join_lines(lines, cut2),
            join_lines(lines, lines.size()),
        });
        auto poll_cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed-url", poll_server.url("/poll"),
            poll_ledger, mode, spec, config_path);
        poll_cmd.insert(poll_cmd.end(),
                        {"--order-events", "--poll-ms", "100", "--max-events",
                         std::to_string(lines.size())});
        const auto run_poll = run_process(poll_cmd, tmp.path);
        require(run_poll.exit_code == 0,
                spec.name + " HTTP multi-poll --order-events failed: " + run_poll.stderr_text);
        const auto journal =
            read_and_validate_order_events_journal(runner_bin, poll_ledger, tmp.path, spec, true);
        const std::string report =
            read_live_report(runner_bin, poll_ledger, tmp.path, spec.name + " http-poll");
        assert_order_events_match_replays(spec.name + " http-poll", journal, array_rep, stream,
                                          report);
        poll_server.stop();
    }

    std::cout << "PASS " << spec.name << " order_events=" << stream.order_events.size()
              << " events=" << lines.size() << " [" << kArrayReplayStepNote << "]\n";
}

void verify_websocket_order_events_case(const std::string& runner_bin,
                                        const std::string& library_path, const StrategyLib& lib,
                                        const CaseSpec& spec, bool tick_mode, bool with_subscribe) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path ledger_path = tmp.path / "ws.sqlite3";
    const fs::path sub_path = tmp.path / "subscribe.json";
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    std::vector<TickEvent> tick_events;
    std::vector<std::string> messages;
    if (tick_mode) {
        tick_events = generate_tick_stream(spec, true);
        messages.reserve(tick_events.size());
        for (const auto& ev : tick_events) messages.push_back(tick_event_json(ev));
    } else {
        messages.reserve(spec.bars.size() - spec.split);
        for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
            messages.push_back(bar_event_json(spec.bars[i]));
        }
    }
    const std::string mode = tick_mode ? "ticks" : "bars";
    const std::string sub_payload =
        "{\"op\":\"subscribe\",\"channel\":\"" + mode + "\",\"symbol\":\"TEST:EXAMPLE\"}";
    if (with_subscribe) write_file(sub_path, sub_payload);

    std::vector<OrderEventRecord> step1_events;
    if (!with_subscribe) {
        replay_test::LocalWebSocketServer server(
            encode_ws_messages(messages, 0, messages.size()), false);
        auto cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed-url", server.url("/stream"),
            ledger_path, mode, spec, config_path);
        cmd.insert(cmd.end(), {"--order-events", "--max-events", std::to_string(messages.size())});
        const auto res = run_process(cmd, tmp.path);
        server.stop();
        require(server.error().empty(), spec.name + " local WS server error: " + server.error());
        require(res.exit_code == 0, spec.name + " WS --order-events failed: " + res.stderr_text);
    } else {
        const std::size_t cut =
            tick_mode ? find_midbar_tick_cut(spec, tick_events, messages.size() / 2)
                      : messages.size() / 2;
        const std::size_t overlap = std::min<std::size_t>(9, cut - 1);
        {
            replay_test::LocalWebSocketServer server1(encode_ws_messages(messages, 0, cut), true);
            auto cmd1 = build_live_run_cmd_with_source(
                runner_bin, library_path, warmup_path, "--feed-url", server1.url("/stream"),
                ledger_path, mode, spec, config_path);
            cmd1.insert(cmd1.end(), {"--order-events", "--subscribe", sub_path.string(),
                                     "--max-events", std::to_string(cut)});
            const auto res1 = run_process(cmd1, tmp.path);
            server1.stop();
            require(server1.error().empty(),
                    spec.name + " local WS server1 error: " + server1.error());
            require(res1.exit_code == 0, spec.name + " WS step 1 failed: " + res1.stderr_text);
            const auto journal1 =
                read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, false);
            const auto prefix1 =
                tick_mode ? run_kernel_tick_stream_order_events_replay(lib, spec, tick_events, cut,
                                                                       tmp.path)
                          : run_kernel_bar_stream_order_events_replay(lib, spec, cut, tmp.path);
            require_precondition(journal1.order_events.size() == prefix1.order_events.size(),
                                 spec.name, "WS step 1 order_events == stream prefix",
                                 std::to_string(journal1.order_events.size()),
                                 std::to_string(prefix1.order_events.size()));
            for (std::size_t i = 0; i < journal1.order_events.size(); ++i) {
                compare_order_event(spec.name + " ws-step1 vs prefix1", i, prefix1.order_events[i],
                                    journal1.order_events[i], true);
            }
            step1_events = journal1.order_events;
        }
        {
            const std::size_t from_idx = cut - overlap;
            const std::size_t remaining = messages.size() - cut;
            replay_test::LocalWebSocketServer server2(
                encode_ws_messages(messages, from_idx, messages.size() - from_idx), true);
            auto cmd2 = build_live_run_cmd_with_source(
                runner_bin, library_path, warmup_path, "--feed-url", server2.url("/stream"),
                ledger_path, mode, spec, config_path);
            cmd2.insert(cmd2.end(),
                        {"--order-events", "--subscribe", sub_path.string(),
                         "--from-input", std::to_string(from_idx),
                         "--max-events", std::to_string(remaining)});
            const auto res2 = run_process(cmd2, tmp.path);
            server2.stop();
            require(server2.error().empty(),
                    spec.name + " local WS server2 error: " + server2.error());
            require(res2.exit_code == 0, spec.name + " WS step 2 failed: " + res2.stderr_text);
        }
    }

    const OrderEventsReplayOutput stream =
        tick_mode ? run_kernel_tick_stream_order_events_replay(lib, spec, tick_events,
                                                               tick_events.size(), tmp.path)
                  : run_kernel_bar_stream_order_events_replay(lib, spec,
                                                              spec.bars.size() - spec.split,
                                                              tmp.path);
    const OrderEventsReplayOutput array_rep =
        tick_mode ? run_kernel_tick_array_order_events_replay(lib, spec, tick_events, tmp.path)
                  : run_kernel_batch_order_events_replay(lib, spec, tmp.path,
                                                         stream.warmup_end_ordinal);
    const auto journal =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, true);
    if (!step1_events.empty()) {
        assert_order_event_ids_preserved(spec.name + " ws-resume", step1_events,
                                         journal.order_events);
    }
    const std::string report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name, journal, array_rep, stream, report);

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " (" << format_order_event_counts(journal.counts) << ") ["
              << kArrayReplayStepNote << "]\n";
}

void verify_webhook_single_order_events_case(const std::string& runner_bin,
                                             const std::string& library_path,
                                             const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path ledger_path = tmp.path / "webhook-single-oe.sqlite3";
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    const auto stream = run_kernel_bar_stream_order_events_replay(
        lib, spec, spec.bars.size() - spec.split, tmp.path);
    const auto batch =
        run_kernel_batch_order_events_replay(lib, spec, tmp.path, stream.warmup_end_ordinal);
    require_precondition(stream.fills.size() >= 4, spec.name,
                         "enough fills for selective failure and redeliver",
                         std::to_string(stream.fills.size()), ">=4");

    const std::string hmac_env_name = "PF_REPLAY_SINGLE_OE_HMAC";
    const std::string hmac_value = "loopback-replay-single-oe-hmac-01";
    const std::vector<std::pair<std::string, std::string>> child_env = {
        {hmac_env_name, hmac_value},
    };
    replay_test::LocalWebhookReceiver receiver;
    receiver.set_path_hmac("/single", hmac_value);
    receiver.set_fail_sequences("/single", {1, 3});

    auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger_path,
                                  "bars", spec, config_path);
    cmd.insert(cmd.end(), {"--order-events", "--webhook-url", receiver.url("/single"),
                           "--webhook-secret-env", hmac_env_name, "--allow-insecure-http",
                           "--max-attempts", "1"});
    const auto run1 = run_process(cmd, tmp.path, child_env);
    require(run1.exit_code == 0, spec.name + " webhook --order-events failed: " + run1.stderr_text);
    const auto sum1 = parse_json(run1.stdout_text);
    const std::string deployment = sum1.at("deployment").text();
    require_precondition(
        sum1.at("webhook_failures").integer<std::uint64_t>() == 2 &&
            sum1.at("webhooks_delivered").integer<std::uint64_t>() == stream.fills.size() - 2 &&
            sum1.at("webhooks_pending").integer<std::uint64_t>() == 0,
        spec.name, "single-target webhook counts stay fill-only under --order-events",
        sum1.at("webhooks_delivered").value + "/" + sum1.at("webhook_failures").value + "/" +
            sum1.at("webhooks_pending").value,
        std::to_string(stream.fills.size() - 2) + "/2/0");

    const auto journal =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const std::string report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name + " journal", journal, batch, stream, report);
    require(query_sqlite_u64(
                ledger_path,
                "SELECT COUNT(*) FROM events e JOIN event_routes r ON r.ordinal=e.ordinal "
                "WHERE e.payload LIKE '%pineforge-native-order-event/v1%' "
                "AND r.target_id IS NOT NULL") == 0,
            spec.name + " order_event unexpectedly assigned non-null target_id");

    receiver.clear_failures();
    const auto redeliver_failed = run_process(
        {runner_bin, "redeliver", "--ledger", ledger_path.string(), "--deployment", deployment,
         "--target", "default", "--failed-only"},
        tmp.path, child_env);
    require(redeliver_failed.exit_code == 0,
            spec.name + " redeliver --failed-only failed: " + redeliver_failed.stderr_text);
    const auto rd_sum = parse_json(redeliver_failed.stdout_text);
    require_precondition(
        rd_sum.at("selected").integer<std::uint64_t>() == 2 &&
            rd_sum.at("delivered").integer<std::uint64_t>() == 2,
        spec.name, "redeliver --failed-only counts", redeliver_failed.stdout_text,
        "selected=2 delivered=2");

    const auto all_receipts = receiver.receipts();
    require(receiver.errors().empty(), spec.name + " receiver validation error");
    std::map<std::uint64_t, replay_test::WebhookReceipt> ok_by_seq;
    for (const auto& r : all_receipts) {
        const auto doc = parse_json(r.body);
        require(doc.at("schema_version").text() == "pineforge-native-order-action/v1",
                spec.name + " non-fill order_event was delivered to webhook");
        if (r.status == 204) {
            require(ok_by_seq.emplace(r.sequence, r).second,
                    spec.name + " duplicate 204 delivery for seq " + std::to_string(r.sequence));
        }
    }
    require_precondition(ok_by_seq.size() == journal.fills.size(), spec.name,
                         "delivered 204 payloads stay fill-only set",
                         std::to_string(ok_by_seq.size()), std::to_string(journal.fills.size()));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        const std::uint64_t seq = static_cast<std::uint64_t>(i + 1);
        require(ok_by_seq.at(seq).body == journal.fill_payloads[i],
                spec.name + " delivered webhook body differs from journal at seq " +
                    std::to_string(seq));
    }

    // Exercise --from using the SQLite events.ordinal of the second-to-last fill;
    // any order_events at or after that ordinal must remain un-selected and undelivered.
    const std::uint64_t from_db_ord = journal.fill_db_ordinals[journal.fills.size() - 2];
    const auto redeliver_from = run_process(
        {runner_bin, "redeliver", "--ledger", ledger_path.string(), "--deployment", deployment,
         "--target", "default", "--from", std::to_string(from_db_ord), "--include-delivered", "--yes"},
        tmp.path, child_env);
    require(redeliver_from.exit_code == 0,
            spec.name + " redeliver --from failed: " + redeliver_from.stderr_text);
    const auto rf_sum = parse_json(redeliver_from.stdout_text);
    require(rf_sum.at("selected").integer<std::uint64_t>() == 2 &&
                rf_sum.at("delivered").integer<std::uint64_t>() == 2,
            spec.name + " redeliver --from selected unexpected count under --order-events");
    receiver.stop();

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " fills=" << journal.fills.size() << " delivered_order_events=0 ["
              << kArrayReplayStepNote << "]\n";
}

void verify_webhook_routed_order_events_case(const std::string& runner_bin,
                                             const std::string& library_path,
                                             const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path routes_path = tmp.path / "routes.json";
    const fs::path ledger_path = tmp.path / "webhook-routed-oe.sqlite3";
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    const auto stream = run_kernel_bar_stream_order_events_replay(
        lib, spec, spec.bars.size() - spec.split, tmp.path);
    const auto batch =
        run_kernel_batch_order_events_replay(lib, spec, tmp.path, stream.warmup_end_ordinal);

    const std::vector<std::pair<std::string, std::string>> child_env = {
        {"PF_REPLAY_OE_HMAC_ENTRIES", "loopback-replay-oe-entries-hmac-02"},
        {"PF_REPLAY_OE_HMAC_EXITS", "loopback-replay-oe-exits-hmac-03"},
        {"PF_REPLAY_OE_HMAC_FALLBACK", "loopback-replay-oe-fallback-hmac-04"},
    };
    replay_test::LocalWebhookReceiver receiver;
    receiver.set_path_hmac("/entries", child_env[0].second);
    receiver.set_path_hmac("/exits", child_env[1].second);
    receiver.set_path_hmac("/fallback", child_env[2].second);
    receiver.set_fail_first_n("/exits", 1);

    Json rules;
    rules.kind = Json::Kind::Array;
    rules.items.push_back(Json::object({
        {"match", Json::object({{"kind", Json::string("entry")}, {"side", Json::string("long")}})},
        {"target", Json::string("entries")},
    }));
    rules.items.push_back(Json::object({
        {"match", Json::object({{"kind", Json::string("entry")}, {"side", Json::string("short")}})},
        {"target", Json{}},
    }));
    rules.items.push_back(Json::object({
        {"match", Json::object({{"kind", Json::string("exit")}})},
        {"target", Json::string("exits")},
    }));
    Json empty_backoff;
    empty_backoff.kind = Json::Kind::Array;
    const Json routes_doc = Json::object({
        {"schema_version", Json::number("1")},
        {"default_target", Json::string("fallback")},
        {"targets", Json::object({
            {"entries", Json::object({{"url", Json::string(receiver.url("/entries"))},
                                      {"secret_env", Json::string("PF_REPLAY_OE_HMAC_ENTRIES")}})},
            {"exits", Json::object({{"url", Json::string(receiver.url("/exits"))},
                                    {"secret_env", Json::string("PF_REPLAY_OE_HMAC_EXITS")}})},
            {"fallback", Json::object({{"url", Json::string(receiver.url("/fallback"))},
                                       {"secret_env", Json::string("PF_REPLAY_OE_HMAC_FALLBACK")}})},
        })},
        {"rules", std::move(rules)},
        {"delivery", Json::object({
            {"max_in_flight", Json::number("8")},
            {"connect_timeout_ms", Json::number("2000")},
            {"total_timeout_ms", Json::number("5000")},
            {"transport_retries", Json::number("0")},
            {"retry_backoff_ms", std::move(empty_backoff)},
        })},
    });
    write_file(routes_path, routes_doc.dump());

    auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger_path,
                                  "bars", spec, config_path);
    cmd.insert(cmd.end(), {"--order-events", "--webhook-routes", routes_path.string(),
                           "--allow-insecure-http"});
    const auto run1 = run_process(cmd, tmp.path, child_env);
    require(run1.exit_code == 0, spec.name + " routed --order-events failed: " + run1.stderr_text);
    const auto sum1 = parse_json(run1.stdout_text);
    const std::string deployment = sum1.at("deployment").text();

    const auto journal = read_and_validate_order_events_journal(
        runner_bin, ledger_path, tmp.path, spec, true, "pineforge-native-order-action/v2");
    const std::string report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name + " routed-journal", journal, batch, stream, report);
    require(query_sqlite_u64(
                ledger_path,
                "SELECT COUNT(*) FROM events e JOIN event_routes r ON r.ordinal=e.ordinal "
                "WHERE e.payload LIKE '%pineforge-native-order-event/v1%' "
                "AND r.target_id IS NOT NULL") == 0,
            spec.name + " routed order_event unexpectedly assigned non-null target_id");

    std::size_t expected_entries = 0, expected_exits = 0, expected_null = 0;
    std::map<std::uint64_t, std::optional<std::string>> expected_target_by_seq;
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        const auto& f = journal.fills[i];
        const std::string side =
            (f.leg == "entry") ? (f.action == "buy" ? "long" : "short")
                               : (f.action == "sell" ? "long" : "short");
        if (f.leg == "entry" && side == "long") {
            expected_target_by_seq[f.sequence] = "entries";
            ++expected_entries;
        } else if (f.leg == "entry" && side == "short") {
            expected_target_by_seq[f.sequence] = std::nullopt;
            ++expected_null;
        } else {
            expected_target_by_seq[f.sequence] = "exits";
            ++expected_exits;
        }
    }
    require_precondition(expected_entries > 0 && expected_exits > 0 && expected_null > 0,
                         spec.name, "routed coverage of entries, exits and null journal-only fills",
                         std::to_string(expected_entries) + "/" + std::to_string(expected_exits) +
                             "/" + std::to_string(expected_null),
                         ">0/>0/>0");
    require_precondition(
        sum1.at("webhook_failures").integer<std::uint64_t>() == 1 &&
            sum1.at("webhooks_delivered").integer<std::uint64_t>() ==
                expected_entries + expected_exits - 1,
        spec.name, "initial routed delivery counts stay fill-only under --order-events",
        sum1.at("webhooks_delivered").value + "/" + sum1.at("webhook_failures").value,
        std::to_string(expected_entries + expected_exits - 1) + "/1");

    receiver.clear_failures();
    const auto rd = run_process(
        {runner_bin, "redeliver", "--ledger", ledger_path.string(), "--deployment", deployment,
         "--target", "exits", "--failed-only"},
        tmp.path, child_env);
    require(rd.exit_code == 0, spec.name + " routed redeliver failed: " + rd.stderr_text);

    const auto receipts = receiver.receipts();
    require(receiver.errors().empty(), spec.name + " routed receiver error");
    std::map<std::uint64_t, replay_test::WebhookReceipt> ok_by_seq;
    for (const auto& r : receipts) {
        const auto doc = parse_json(r.body);
        require(doc.at("schema_version").text() == "pineforge-native-order-action/v2",
                spec.name + " non-fill order_event delivered to routed webhook");
        require(r.path != "/fallback", spec.name + " unexpected delivery to fallback target");
        const auto& want_target = expected_target_by_seq.at(r.sequence);
        require(want_target.has_value() && r.path == "/" + *want_target,
                spec.name + " fill routed to wrong path at seq " + std::to_string(r.sequence));
        if (r.status == 204) {
            require(ok_by_seq.emplace(r.sequence, r).second,
                    spec.name + " duplicate 204 routed delivery at seq " +
                        std::to_string(r.sequence));
        }
    }
    require_precondition(ok_by_seq.size() == expected_entries + expected_exits, spec.name,
                         "routed 204 payloads stay fill-only set",
                         std::to_string(ok_by_seq.size()),
                         std::to_string(expected_entries + expected_exits));
    for (std::size_t i = 0; i < journal.fills.size(); ++i) {
        const std::uint64_t seq = static_cast<std::uint64_t>(i + 1);
        if (!expected_target_by_seq.at(seq).has_value()) continue;
        require(ok_by_seq.at(seq).body == journal.fill_payloads[i],
                spec.name + " routed delivered body differs from journal at seq " +
                    std::to_string(seq));
    }
    receiver.stop();

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " fills=" << journal.fills.size() << " delivered_order_events=0 ["
              << kArrayReplayStepNote << "]\n";
}

void verify_service_lifecycle_order_events_case(const std::string& runner_bin,
                                                const std::string& library_path,
                                                const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path ledger_path = tmp.path / "service-oe.sqlite3";
    const fs::path status_path = tmp.path / "service-oe.status.json";
    const fs::path control_dir = tmp.path / "control";
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    std::vector<std::string> lines;
    lines.reserve(spec.bars.size() - spec.split);
    for (std::size_t i = spec.split; i < spec.bars.size(); ++i) {
        lines.push_back(bar_event_json(spec.bars[i]));
    }
    const std::size_t cut = lines.size() / 2;
    const auto stream = run_kernel_bar_stream_order_events_replay(
        lib, spec, spec.bars.size() - spec.split, tmp.path);
    const auto batch =
        run_kernel_batch_order_events_replay(lib, spec, tmp.path, stream.warmup_end_ordinal);

    replay_test::LocalWebhookReceiver receiver;
    receiver.set_fail_first_n("/svc", 2);

    auto cmd = build_live_run_cmd_with_source(
        runner_bin, library_path, warmup_path, "--feed", "-", ledger_path, "bars", spec,
        config_path);
    cmd.insert(cmd.end(),
               {"--order-events", "--status-file", status_path.string(), "--status-interval", "1",
                "--control-dir", control_dir.string(), "--webhook-url", receiver.url("/svc"),
                "--allow-insecure-http", "--max-attempts", "1"});

    replay_test::InteractiveRunner proc(cmd, tmp.path, "service-oe");
    wait_for_condition(
        [&] {
            if (!fs::exists(status_path)) return false;
            const auto doc = parse_json(read_file(status_path));
            return doc.at("state").text() == "running" && doc.at("ready").value == "true";
        },
        kServiceWaitMs, spec.name + " wait running", &proc);

    proc.write_stdin(join_lines(lines, cut));
    wait_for_condition(
        [&] {
            const auto doc = parse_json(read_file(status_path));
            return doc.at("metrics").at("committed_input").integer<std::uint64_t>() == cut &&
                   query_sqlite_u64(
                       ledger_path,
                       "SELECT COUNT(*) FROM delivery_log WHERE phase='completed' AND success=0") ==
                       2;
        },
        kServiceWaitMs, spec.name + " wait first half committed and failed deliveries logged", &proc);

    const auto probe_live = run_process(
        {runner_bin, "probe", "--status-file", status_path.string(), "--max-age", "10", "--ready"},
        tmp.path);
    require(probe_live.exit_code == 0,
            spec.name + " probe --ready failed while running: " + probe_live.stderr_text);

    const std::string deployment = parse_json(read_file(status_path)).at("deployment").text();
    receiver.clear_failures();
    const auto live_rd = run_process(
        {runner_bin, "redeliver", "--ledger", ledger_path.string(), "--deployment", deployment,
         "--target", "default", "--failed-only", "--control-dir", control_dir.string()},
        tmp.path);
    require(live_rd.exit_code == 0,
            spec.name + " live control-dir redeliver failed: " + live_rd.stderr_text);
    const std::string request_id = parse_json(live_rd.stdout_text).at("request_id").text();
    const fs::path ack_path = control_dir / (request_id + ".ack.json");
    wait_for_condition([&] { return fs::exists(ack_path); }, kServiceWaitMs,
                       spec.name + " wait control-dir ack", &proc);
    const std::string req_sql =
        "SELECT COUNT(*) FROM delivery_log WHERE phase='completed' AND success=1 AND request_id='" +
        request_id + "'";
    wait_for_condition([&] { return query_sqlite_u64(ledger_path, req_sql.c_str()) == 2; },
                       kServiceWaitMs, spec.name + " wait live redelivery completion", &proc);

    std::ostringstream tail;
    for (std::size_t i = cut; i < lines.size(); ++i) tail << lines[i] << '\n';
    proc.write_stdin(tail.str());
    proc.close_stdin();
    require(proc.wait_exit() == 0, spec.name + " service --order-events failed: " + proc.stderr_text());

    const auto journal =
        read_and_validate_order_events_journal(runner_bin, ledger_path, tmp.path, spec, true);
    const std::string report = read_live_report(runner_bin, ledger_path, tmp.path, spec.name);
    assert_order_events_match_replays(spec.name + " service-journal", journal, batch, stream,
                                      report);

    std::map<std::uint64_t, replay_test::WebhookReceipt> ok_by_seq;
    for (const auto& r : receiver.receipts()) {
        require(parse_json(r.body).at("schema_version").text() ==
                    "pineforge-native-order-action/v1",
                spec.name + " non-fill order_event delivered in service mode");
        if (r.status == 204) {
            require(ok_by_seq.emplace(r.sequence, r).second,
                    spec.name + " duplicate 204 receipt at seq " + std::to_string(r.sequence));
        }
    }
    require_precondition(ok_by_seq.size() == journal.fills.size(), spec.name,
                         "service delivered 204 fills == journal fills",
                         std::to_string(ok_by_seq.size()), std::to_string(journal.fills.size()));
    receiver.stop();

    std::cout << "PASS " << spec.name << " order_events=" << journal.order_events.size()
              << " fills=" << journal.fills.size() << " delivered_order_events=0 ["
              << kArrayReplayStepNote << "]\n";
}

void verify_service_budget_order_events_case(const std::string& runner_bin,
                                             const std::string& library_path,
                                             const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path empty_feed = tmp.path / "empty.jsonl";
    const fs::path full_feed = tmp.path / "full.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const fs::path probe0_ledger = tmp.path / "probe0-oe.sqlite3";
    const fs::path probe_full_ledger = tmp.path / "probe-full-oe.sqlite3";
    const fs::path budget_ledger = tmp.path / "budget-oe.sqlite3";
    const fs::path status_stop_path = tmp.path / "budget-stop-oe.status.json";
    const fs::path status_resume_path = tmp.path / "budget-resume-oe.status.json";
    const std::size_t feed_count = spec.bars.size() - spec.split;
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_file(empty_feed, "");
    write_feed_jsonl(full_feed, spec.bars, spec.split);
    if (spec.native.present) write_file(config_path, native_config_json(spec.native));

    constexpr const char* kGenerousBudget = "67108864";
    auto probe0_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, empty_feed,
                                         probe0_ledger, "bars", spec, config_path);
    probe0_cmd.insert(probe0_cmd.end(), {"--order-events", "--max-ledger-bytes", kGenerousBudget});
    require(run_process(probe0_cmd, tmp.path).exit_code == 0, spec.name + " probe0 failed");
    const std::uint64_t bytes_0 = ledger_bytes(probe0_ledger.string());

    auto probe_full_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed,
                                             probe_full_ledger, "bars", spec, config_path);
    probe_full_cmd.insert(probe_full_cmd.end(),
                          {"--order-events", "--max-ledger-bytes", kGenerousBudget});
    require(run_process(probe_full_cmd, tmp.path).exit_code == 0, spec.name + " probe_full failed");
    const std::uint64_t bytes_full = ledger_bytes(probe_full_ledger.string());
    require_precondition(bytes_full > bytes_0 + 131072, spec.name,
                         "ledger byte growth sufficient for mid-stream budget stop",
                         std::to_string(bytes_0) + "->" + std::to_string(bytes_full),
                         "growth>131072");

    auto budget_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed,
                                         budget_ledger, "bars", spec, config_path);
    budget_cmd.insert(budget_cmd.end(), {"--order-events", "--status-file",
                                         status_stop_path.string(), "--max-ledger-bytes",
                                         std::to_string(bytes_full)});
    const auto stop_res = run_process(budget_cmd, tmp.path);
    require_precondition(stop_res.exit_code == 3, spec.name,
                         "storage budget stop exits with code 3",
                         std::to_string(stop_res.exit_code), "3");
    const auto stop_sum = parse_json(stop_res.stdout_text);
    const std::uint64_t committed = stop_sum.at("inputs_committed").integer<std::uint64_t>();
    require_precondition(committed > 0 && committed < feed_count, spec.name,
                         "mid-stream durable commit count before budget stop",
                         std::to_string(committed), "0<K<" + std::to_string(feed_count));

    const auto partial_journal =
        read_and_validate_order_events_journal(runner_bin, budget_ledger, tmp.path, spec, false);
    const auto prefix = run_kernel_bar_stream_order_events_replay(
        lib, spec, static_cast<std::size_t>(committed), tmp.path);
    require_precondition(!prefix.order_events.empty() &&
                             partial_journal.order_events.size() == prefix.order_events.size(),
                         spec.name, "budget-stopped partial order_events == stream prefix",
                         std::to_string(partial_journal.order_events.size()),
                         std::to_string(prefix.order_events.size()));
    for (std::size_t i = 0; i < partial_journal.order_events.size(); ++i) {
        compare_order_event(spec.name + " budget-stop vs stream-prefix", i, prefix.order_events[i],
                            partial_journal.order_events[i], true);
    }
    require_precondition(partial_journal.fills.size() == prefix.fills.size(), spec.name,
                         "budget-stopped partial fills == stream prefix",
                         std::to_string(partial_journal.fills.size()),
                         std::to_string(prefix.fills.size()));
    for (std::size_t i = 0; i < partial_journal.fills.size(); ++i) {
        compare_fill(spec.name + " budget-stop fills vs stream-prefix", i, prefix.fills[i],
                     partial_journal.fills[i], true);
    }

    auto resume_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, full_feed,
                                         budget_ledger, "bars", spec, config_path);
    resume_cmd.insert(resume_cmd.end(), {"--order-events", "--status-file",
                                         status_resume_path.string(), "--max-ledger-bytes",
                                         kGenerousBudget});
    const auto resume_res = run_process(resume_cmd, tmp.path);
    require(resume_res.exit_code == 0,
            spec.name + " budget resume --order-events failed: " + resume_res.stderr_text);
    const auto final_journal =
        read_and_validate_order_events_journal(runner_bin, budget_ledger, tmp.path, spec, true);
    assert_order_event_ids_preserved(spec.name + " budget-stop->resumed",
                                     partial_journal.order_events, final_journal.order_events);
    const auto stream = run_kernel_bar_stream_order_events_replay(lib, spec, feed_count, tmp.path);
    const auto batch =
        run_kernel_batch_order_events_replay(lib, spec, tmp.path, stream.warmup_end_ordinal);
    const std::string final_report =
        read_live_report(runner_bin, budget_ledger, tmp.path, spec.name + " budget-resumed");
    assert_order_events_match_replays(spec.name + " budget-resumed", final_journal, batch, stream,
                                      final_report);

    std::cout << "PASS " << spec.name << " stopped_at=" << committed << "/" << feed_count
              << " partial_oe=" << partial_journal.order_events.size()
              << " total_oe=" << final_journal.order_events.size() << " [" << kArrayReplayStepNote
              << "]\n";
}

void verify_report_variants_pine_order_events_case(const std::string& runner_bin,
                                                   const std::string& library_path,
                                                   const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const std::size_t feed_count = spec.bars.size() - spec.split;
    constexpr std::uint64_t kRatioInterval = 7;
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);
    const std::string feed_text = read_file(feed_path);

    const auto stream = run_kernel_bar_stream_order_events_replay(lib, spec, feed_count, tmp.path);
    const auto batch =
        run_kernel_batch_order_events_replay(lib, spec, tmp.path, stream.warmup_end_ordinal);

    // 1. --report-jsonl=full + --trade-text + --order-events
    {
        const fs::path ledger = tmp.path / "full-oe.sqlite3";
        const fs::path trade_text = tmp.path / "full-oe-trades.jsonl";
        auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger,
                                      "bars", spec, config_path);
        cmd.insert(cmd.end(),
                   {"--order-events", "--report-jsonl=full", "--trade-text", trade_text.string()});
        const auto res = run_process(cmd, tmp.path);
        require(res.exit_code == 0, spec.name + " full --order-events failed: " + res.stderr_text);
        const auto out_lines = split_lines(res.stdout_text);
        const auto sum = parse_json(out_lines.back());
        const std::string run_id = sum.at("deployment").text() + ":" + std::to_string(feed_count);
        verify_trade_text_matches_replays(lib, spec, trade_text, run_id);
        const auto journal =
            read_and_validate_order_events_journal(runner_bin, ledger, tmp.path, spec, true);
        const std::string ledger_report = read_live_report(runner_bin, ledger, tmp.path, spec.name);
        assert_order_events_match_replays(spec.name + " full+trade-text", journal, batch, stream,
                                          ledger_report);
    }

    // 2. --report-jsonl=delta + --ratio-interval 7 + --order-events
    {
        const fs::path ledger = tmp.path / "delta-oe.sqlite3";
        auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger,
                                      "bars", spec, config_path);
        cmd.insert(cmd.end(), {"--order-events", "--report-jsonl=delta", "--ratio-interval",
                               std::to_string(kRatioInterval)});
        const auto res = run_process(cmd, tmp.path);
        require(res.exit_code == 0, spec.name + " delta --order-events failed: " + res.stderr_text);
        const auto journal =
            read_and_validate_order_events_journal(runner_bin, ledger, tmp.path, spec, true);
        const std::string ledger_report = read_live_report(runner_bin, ledger, tmp.path, spec.name);
        assert_order_events_match_replays(spec.name + " delta+ratio7", journal, batch, stream,
                                          ledger_report);
    }

    // 3. --report-jsonl=delta-v2 + --ratio-interval 7 + --order-events (stdin pipe)
    {
        const fs::path ledger = tmp.path / "delta-v2-oe.sqlite3";
        auto cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed", "-", ledger, "bars", spec,
            config_path);
        cmd.insert(cmd.end(), {"--order-events", "--report-jsonl=delta-v2", "--ratio-interval",
                               std::to_string(kRatioInterval)});
        const auto res = run_process(cmd, tmp.path, {}, feed_text);
        require(res.exit_code == 0,
                spec.name + " delta-v2 --order-events failed: " + res.stderr_text);
        const auto journal =
            read_and_validate_order_events_journal(runner_bin, ledger, tmp.path, spec, true);
        const std::string ledger_report = read_live_report(runner_bin, ledger, tmp.path, spec.name);
        assert_order_events_match_replays(spec.name + " delta-v2+ratio7", journal, batch, stream,
                                          ledger_report);
    }

    std::cout << "PASS " << spec.name << " order_events=" << stream.order_events.size() << " ["
              << kArrayReplayStepNote << "]\n";
}

void verify_report_variants_native_order_events_case(const std::string& runner_bin,
                                                     const std::string& library_path,
                                                     const StrategyLib& lib, const CaseSpec& spec) {
    TemporaryDirectory tmp;
    const fs::path warmup_path = tmp.path / "warmup.csv";
    const fs::path feed_path = tmp.path / "feed.jsonl";
    const fs::path config_path = tmp.path / "native.json";
    const std::size_t feed_count = spec.bars.size() - spec.split;
    constexpr std::uint64_t kRatioInterval = 7;
    write_warmup_csv(warmup_path, spec.bars, spec.split);
    write_feed_jsonl(feed_path, spec.bars, spec.split);
    write_file(config_path, native_config_json(spec.native));
    const std::string feed_text = read_file(feed_path);

    const auto stream = run_kernel_bar_stream_order_events_replay(lib, spec, feed_count, tmp.path);
    const auto batch =
        run_kernel_batch_order_events_replay(lib, spec, tmp.path, stream.warmup_end_ordinal);

    const fs::path base_ledger = tmp.path / "default-oe.sqlite3";
    auto base_cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path,
                                       base_ledger, "bars", spec, config_path);
    base_cmd.push_back("--order-events");
    const auto base_res = run_process(base_cmd, tmp.path);
    require(base_res.exit_code == 0,
            spec.name + " default retention --order-events failed: " + base_res.stderr_text);
    const auto base_journal =
        read_and_validate_order_events_journal(runner_bin, base_ledger, tmp.path, spec, true);
    assert_order_events_match_replays(
        spec.name + " default-retention", base_journal, batch, stream,
        read_live_report(runner_bin, base_ledger, tmp.path, spec.name + " default"));

    for (const std::string& retention : {"window", "commands", "full"}) {
        const fs::path ledger = tmp.path / ("ret-oe-" + retention + ".sqlite3");
        const fs::path trade_text = tmp.path / ("ret-oe-" + retention + "-trades.jsonl");
        auto cmd = build_live_run_cmd(runner_bin, library_path, warmup_path, feed_path, ledger,
                                      "bars", spec, config_path);
        const std::string report_flag =
            (retention == "commands") ? "--report-jsonl=delta" : "--report-jsonl=full";
        cmd.insert(cmd.end(), {"--order-events", "--native-event-retention", retention, report_flag,
                               "--trade-text", trade_text.string()});
        const auto res = run_process(cmd, tmp.path);
        require(res.exit_code == 0,
                spec.name + " retention=" + retention + " --order-events failed: " +
                    res.stderr_text);
        require(res.stderr_text.find("is not applied") == std::string::npos,
                spec.name + " --native-event-retention " + retention + " was not applied");
        const auto out_lines = split_lines(res.stdout_text);
        const auto sum = parse_json(out_lines.back());
        const std::string run_id = sum.at("deployment").text() + ":" + std::to_string(feed_count);
        verify_trade_text_matches_replays(lib, spec, trade_text, run_id);
        const auto journal =
            read_and_validate_order_events_journal(runner_bin, ledger, tmp.path, spec, true);
        require(journal.raw_actions_stdout == base_journal.raw_actions_stdout,
                spec.name + " retention=" + retention + " altered --order-events journal bytes");
        assert_order_events_match_replays(
            spec.name + " retention=" + retention, journal, batch, stream,
            read_live_report(runner_bin, ledger, tmp.path, spec.name + " " + retention));
    }

    {
        const fs::path ledger = tmp.path / "window-delta-v2-oe.sqlite3";
        const fs::path trade_text = tmp.path / "window-delta-v2-oe-trades.jsonl";
        auto cmd = build_live_run_cmd_with_source(
            runner_bin, library_path, warmup_path, "--feed", "-", ledger, "bars", spec,
            config_path);
        cmd.insert(cmd.end(), {"--order-events", "--native-event-retention", "window",
                               "--report-jsonl=delta-v2", "--ratio-interval",
                               std::to_string(kRatioInterval), "--trade-text",
                               trade_text.string()});
        const auto res = run_process(cmd, tmp.path, {}, feed_text);
        require(res.exit_code == 0,
                spec.name + " window+delta-v2 --order-events failed: " + res.stderr_text);
        const auto out_lines = split_lines(res.stdout_text);
        const auto sum = parse_json(out_lines.back());
        const std::string run_id = sum.at("deployment").text() + ":" + std::to_string(feed_count);
        verify_trade_text_matches_replays(lib, spec, trade_text, run_id);
        const auto journal =
            read_and_validate_order_events_journal(runner_bin, ledger, tmp.path, spec, true);
        assert_order_events_match_replays(
            spec.name + " window+delta-v2+ratio7", journal, batch, stream,
            read_live_report(runner_bin, ledger, tmp.path, spec.name + " window-delta-v2"));
    }

    std::cout << "PASS " << spec.name << " order_events=" << stream.order_events.size()
              << " retention=default|window|commands|full [" << kArrayReplayStepNote << "]\n";
}

void run_bars_1m_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec utc;
        utc.name = "bars-1m-utc-24x7-order-events";
        utc.input_tf = "1";
        utc.script_tf = "1";
        utc.timezone = "UTC";
        utc.chart_timezone = "UTC";
        utc.session = "24x7";
        utc.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        utc.split = 25;
        verify_bars_order_events_case(runner, library, lib, utc);
    }
    {
        CaseSpec ny;
        ny.name = "bars-1m-ny-rth-order-events";
        ny.input_tf = "1";
        ny.script_tf = "1";
        ny.timezone = "America/New_York";
        ny.chart_timezone = "America/New_York";
        ny.session = "0930-1600:23456";
        ny.bars = make_contiguous_1m_bars(INT64_C(1736190000000), 96);
        ny.split = 24;
        verify_bars_order_events_case(runner, library, lib, ny);
    }
}

void run_bars_chart_tf_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec tf5;
        tf5.name = "bars-chart-tf-5m-utc-order-events";
        tf5.input_tf = "5";
        tf5.script_tf = "5";
        tf5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 108);
        tf5.split = 23;
        verify_bars_order_events_case(runner, library, lib, tf5);
    }
    {
        CaseSpec tf15;
        tf15.name = "bars-chart-tf-15m-ny-dst-order-events";
        tf15.input_tf = "15";
        tf15.script_tf = "15";
        tf15.timezone = "America/New_York";
        tf15.chart_timezone = "America/New_York";
        tf15.session = "0930-1600:23456";
        tf15.bars = make_calendar_bars("15", "America/New_York", "0930-1600:23456",
                                       INT64_C(1741357800000), 96);
        tf15.split = 23;
        tf15.omit_input_tf = true;
        verify_bars_order_events_case(runner, library, lib, tf15);
    }
    {
        CaseSpec daily;
        daily.name = "bars-chart-tf-1D-ny-dst-order-events";
        daily.input_tf = "1D";
        daily.script_tf = "1D";
        daily.timezone = "America/New_York";
        daily.chart_timezone = "America/New_York";
        daily.session = "0930-1600:23456";
        daily.bars = make_calendar_bars("1D", "America/New_York", "0930-1600:23456",
                                        INT64_C(1741012200000), 60);
        daily.split = 17;
        verify_bars_order_events_case(runner, library, lib, daily);
    }
    {
        CaseSpec weekly;
        weekly.name = "bars-chart-tf-1W-utc-order-events";
        weekly.input_tf = "1W";
        weekly.script_tf = "1W";
        weekly.bars = make_calendar_bars("1W", "UTC", "24x7", INT64_C(1736121600000), 60);
        weekly.split = 17;
        verify_bars_order_events_case(runner, library, lib, weekly);
    }
}

void run_bars_native_config_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec m1;
        m1.name = "bars-native-config-1m-next-eligible-order-events";
        m1.native = base_native_config("replay-native-1m", "1");
        m1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        m1.split = 25;
        verify_bars_order_events_case(runner, library, lib, m1);
    }
    {
        CaseSpec agg5;
        agg5.name = "bars-native-config-1m-to-5m-constrained-order-events";
        agg5.native = base_native_config("replay-native-5m", "5");
        agg5.native.fee_kind = 0;
        agg5.native.fee_value = 0.05;
        agg5.native.quantity_grid = 0.5;
        agg5.native.max_abs_units = 10.0;
        agg5.native.initial_margin_fraction = 0.25;
        agg5.native.max_open_lots = 8;
        agg5.native.optional_mask = 0xfu;
        agg5.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 250, 5.0, 1.5);
        agg5.split = 67;
        verify_bars_order_events_case(runner, library, lib, agg5);
    }
    {
        CaseSpec aoc;
        aoc.name = "bars-native-config-1m-after-calculation-order-events";
        aoc.native = base_native_config("replay-native-aoc", "1");
        aoc.native.price_tick = 0.01;
        aoc.native.slippage_ticks = 0;
        aoc.native.fee_kind = 1;
        aoc.native.fee_value = 0.5;
        aoc.native.close_execution = 1;
        aoc.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        aoc.split = 25;
        verify_bars_order_events_case(runner, library, lib, aoc);
    }
    {
        CaseSpec ny_rth;
        ny_rth.name = "bars-native-config-1m-to-5m-ny-rth-order-events";
        ny_rth.native = base_native_config("replay-native-ny-rth", "5");
        ny_rth.native.timezone = "America/New_York";
        ny_rth.native.chart_timezone = "America/New_York";
        ny_rth.native.session = "0930-1600:23456";
        ny_rth.bars = make_calendar_bars("1", "America/New_York", "0930-1600:23456",
                                         INT64_C(1736190000000), 250, 5.0, 1.5);
        ny_rth.split = 117;
        verify_bars_order_events_case(runner, library, lib, ny_rth);
    }
    {
        CaseSpec lc;
        lc.name = "bars-native-config-1m-lifecycle-order-events";
        lc.native = base_native_config("replay-oe-lifecycle-1m", "1");
        lc.native.max_abs_units = 5.0;
        lc.native.optional_mask = 2u;
        lc.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        lc.split = 25;
        verify_bars_order_events_case(runner, library, lib, lc, true);
    }
}

void run_ticks_pine_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec utc1;
        utc1.name = "ticks-pine-1m-utc-24x7-order-events";
        utc1.input_tf = "1";
        utc1.script_tf = "1";
        utc1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        utc1.split = 25;
        verify_ticks_order_events_case(runner, library, lib, utc1);
    }
    {
        CaseSpec utc5;
        utc5.name = "ticks-pine-5m-utc-24x7-order-events";
        utc5.input_tf = "5";
        utc5.script_tf = "5";
        utc5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 88);
        utc5.split = 23;
        utc5.omit_input_tf = true;
        verify_ticks_order_events_case(runner, library, lib, utc5);
    }
    {
        CaseSpec ny5;
        ny5.name = "ticks-pine-5m-ny-rth-order-events";
        ny5.input_tf = "5";
        ny5.script_tf = "5";
        ny5.timezone = "America/New_York";
        ny5.chart_timezone = "America/New_York";
        ny5.session = "0930-1600:23456";
        ny5.bars = make_calendar_bars("5", "America/New_York", "0930-1600:23456",
                                      INT64_C(1736190000000), 88);
        ny5.split = 20;
        verify_ticks_order_events_case(runner, library, lib, ny5);
    }
}

void run_ticks_native_config_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec m1;
        m1.name = "ticks-native-config-1m-next-eligible-order-events";
        m1.native = base_native_config("replay-ticks-1m", "1");
        m1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        m1.split = 25;
        verify_ticks_order_events_case(runner, library, lib, m1);
    }
    {
        CaseSpec agg5;
        agg5.name = "ticks-native-config-1m-to-5m-constrained-order-events";
        agg5.native = base_native_config("replay-ticks-5m", "5");
        agg5.native.fee_kind = 0;
        agg5.native.fee_value = 0.05;
        agg5.native.quantity_grid = 0.5;
        agg5.native.max_abs_units = 10.0;
        agg5.native.initial_margin_fraction = 0.25;
        agg5.native.max_open_lots = 8;
        agg5.native.optional_mask = 0xfu;
        agg5.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 250, 5.0, 1.5);
        agg5.split = 67;
        verify_ticks_order_events_case(runner, library, lib, agg5);
    }
    {
        CaseSpec aoc;
        aoc.name = "ticks-native-config-1m-after-calculation-order-events";
        aoc.native = base_native_config("replay-ticks-aoc", "1");
        aoc.native.price_tick = 0.01;
        aoc.native.slippage_ticks = 0;
        aoc.native.fee_kind = 1;
        aoc.native.fee_value = 0.5;
        aoc.native.close_execution = 1;
        aoc.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        aoc.split = 25;
        verify_ticks_order_events_case(runner, library, lib, aoc);
    }
    {
        CaseSpec ny_rth;
        ny_rth.name = "ticks-native-config-1m-to-5m-ny-rth-order-events";
        ny_rth.native = base_native_config("replay-ticks-ny-rth", "5");
        ny_rth.native.timezone = "America/New_York";
        ny_rth.native.chart_timezone = "America/New_York";
        ny_rth.native.session = "0930-1600:23456";
        ny_rth.bars = make_calendar_bars("1", "America/New_York", "0930-1600:23456",
                                         INT64_C(1736190000000), 250, 5.0, 1.5);
        ny_rth.split = 117;
        verify_ticks_order_events_case(runner, library, lib, ny_rth);
    }
}

void run_batch_intake_pine_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec bars1;
        bars1.name = "batch-framed-bars-pine-1m-order-events";
        bars1.input_tf = "1";
        bars1.script_tf = "1";
        bars1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        bars1.split = 25;
        verify_batch_framed_order_events_case(runner, library, lib, bars1, false, {1, 2, 4, 6, 3});
    }
    {
        CaseSpec ticks5;
        ticks5.name = "batch-framed-ticks-pine-5m-order-events";
        ticks5.input_tf = "5";
        ticks5.script_tf = "5";
        ticks5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 88);
        ticks5.split = 23;
        ticks5.omit_input_tf = true;
        verify_batch_framed_order_events_case(runner, library, lib, ticks5, true, {1, 3, 5, 9, 13});
    }
}

void run_batch_intake_native_config_order_events(const std::string& runner,
                                                 const std::string& library) {
    StrategyLib lib(library);
    verify_batch_framed_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("batch-framed-bars-native-config-order-events",
                                      "replay-batch-bars-5m"),
        false, {1, 2, 3, 5, 7});
    verify_batch_framed_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("batch-framed-ticks-native-config-order-events",
                                      "replay-batch-ticks-5m"),
        true, {1, 3, 7, 11, 17});
}

void run_stop_resume_pine_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    {
        CaseSpec bars1;
        bars1.name = "stop-resume-bars-pine-1m-full-order-events";
        bars1.input_tf = "1";
        bars1.script_tf = "1";
        bars1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        bars1.split = 25;
        verify_stop_resume_bars_order_events_case(runner, library, lib, bars1, 29, 60, false, 0);
    }
    {
        CaseSpec bars5;
        bars5.name = "stop-resume-bars-pine-5m-from-input-order-events";
        bars5.input_tf = "5";
        bars5.script_tf = "5";
        bars5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 108);
        bars5.split = 23;
        bars5.omit_input_tf = true;
        verify_stop_resume_bars_order_events_case(runner, library, lib, bars5, 27, 58, true, 12);
    }
    {
        CaseSpec ticks1;
        ticks1.name = "stop-resume-ticks-pine-1m-from-input-order-events";
        ticks1.input_tf = "1";
        ticks1.script_tf = "1";
        ticks1.bars = make_contiguous_1m_bars(INT64_C(1735689600000), 120);
        ticks1.split = 25;
        verify_stop_resume_ticks_order_events_case(runner, library, lib, ticks1, 11);
    }
    {
        CaseSpec batch5;
        batch5.name = "stop-resume-batch-pine-from-input-order-events";
        batch5.input_tf = "5";
        batch5.script_tf = "5";
        batch5.bars = make_calendar_bars("5", "UTC", "24x7", INT64_C(1735689600000), 88);
        batch5.split = 23;
        batch5.omit_input_tf = true;
        verify_stop_resume_batch_order_events_case(runner, library, lib, batch5, {1, 3, 5, 9, 13});
    }
}

// 5,000 inputs with two restarts. "again" is placed at every bar and never fills. "near" fills at
// bar 40 and takes 100 units off "dear", which costs too much at bar 4500 and is refused. The live
// run has long let go of its placement by then. The replays keep every row.
void run_waiting_pine_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    CaseSpec spec;
    spec.name = "stop-resume-bars-pine-1m-waiting-order-events";
    spec.symbol = "TEST:WAITING";
    spec.split = 25;
    for (int i = 0; i < 5025; ++i) {
        const double level = i == 40 ? 112.0 : i == 4500 ? 150.0 : 100.0;
        const double wick = level == 100.0 ? 1.0 : 0.0;
        spec.bars.push_back({level, level + wick, level - wick, level, 10.0,
                             INT64_C(1735689600000) + i * INT64_C(60000)});
    }
    const auto journal =
        verify_stop_resume_bars_order_events_case(runner, library, lib, spec, 1500, 3500, false, 0);
    std::size_t refused = 0;
    for (const auto& row : journal.order_events) {
        if (row.event == "order_reject" && row.order.at("id").text() == "dear" &&
            row.order.at("quantity").real() == 400.0) {
            ++refused;
        }
    }
    require_precondition(journal.order_events.size() > 5000 && refused == 1, spec.name,
                         "an order event for every input, and one refused order of 400 units",
                         std::to_string(journal.order_events.size()) + "/" + std::to_string(refused),
                         ">5000/1");
}

void run_stop_resume_native_config_order_events(const std::string& runner,
                                                const std::string& library) {
    StrategyLib lib(library);
    verify_stop_resume_bars_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("stop-resume-bars-native-config-full-order-events",
                                      "replay-sr-bars-full"),
        42, 97, false, 0);
    verify_stop_resume_bars_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("stop-resume-bars-native-config-from-input-order-events",
                                      "replay-sr-bars-from"),
        51, 122, true, 16);
    verify_stop_resume_ticks_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("stop-resume-ticks-native-config-from-input-order-events",
                                      "replay-sr-ticks-from"),
        13);
}

void run_http_polling_pine_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_http_polling_order_events_case(
        runner, library, lib, make_transport_pine_1m_spec("http-polling-bars-pine-1m-order-events"),
        false);
    verify_http_polling_order_events_case(
        runner, library, lib,
        make_transport_pine_5m_spec("http-polling-ticks-pine-5m-order-events"), true);
}

void run_http_polling_native_config_order_events(const std::string& runner,
                                                 const std::string& library) {
    StrategyLib lib(library);
    verify_http_polling_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("http-polling-bars-native-config-order-events",
                                      "replay-http-bars-5m"),
        false);
    verify_http_polling_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("http-polling-ticks-native-config-order-events",
                                      "replay-http-ticks-5m"),
        true);
}

bool run_websocket_pine_order_events(const std::string& runner, const std::string& library) {
    if (!replay_test::supports_ws_runtime()) {
        std::cout << "NOT COMPARED [websocket-pine-order-events] "
                     "libcurl lacks WS protocol support (exit 77)\n";
        return false;
    }
    StrategyLib lib(library);
    verify_websocket_order_events_case(
        runner, library, lib,
        make_transport_pine_1m_spec("websocket-bars-no-subscribe-pine-order-events"), false, false);
    verify_websocket_order_events_case(
        runner, library, lib,
        make_transport_pine_5m_spec("websocket-ticks-subscribe-pine-order-events"), true, true);
    return true;
}

bool run_websocket_native_config_order_events(const std::string& runner,
                                              const std::string& library) {
    if (!replay_test::supports_ws_runtime()) {
        std::cout << "NOT COMPARED [websocket-native-config-order-events] "
                     "libcurl lacks WS protocol support (exit 77)\n";
        return false;
    }
    StrategyLib lib(library);
    verify_websocket_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("websocket-bars-no-subscribe-native-config-order-events",
                                      "replay-ws-bars-5m"),
        false, false);
    verify_websocket_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("websocket-ticks-subscribe-native-config-order-events",
                                      "replay-ws-ticks-5m"),
        true, true);
    return true;
}

void run_webhook_pine_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_webhook_single_order_events_case(
        runner, library, lib, make_transport_pine_1m_spec("webhook-single-pine-1m-order-events"));
    verify_webhook_routed_order_events_case(
        runner, library, lib, make_transport_pine_5m_spec("webhook-routed-pine-5m-order-events"));
}

void run_webhook_native_config_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_webhook_single_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("webhook-single-native-config-order-events",
                                      "replay-wh-single-5m"));
    verify_webhook_routed_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("webhook-routed-native-config-order-events",
                                      "replay-wh-routed-5m"));
}

void run_service_pine_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_service_lifecycle_order_events_case(
        runner, library, lib,
        make_transport_pine_1m_spec("service-lifecycle-pine-1m-order-events", 120));
    verify_service_budget_order_events_case(
        runner, library, lib,
        make_transport_pine_1m_spec("service-budget-pine-1m-order-events", 320));
}

void run_service_native_config_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_service_lifecycle_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("service-lifecycle-native-config-order-events",
                                      "replay-svc-life-5m", 250));
    verify_service_budget_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("service-budget-native-config-order-events",
                                      "replay-svc-budget-5m", 480));
}

void run_report_variants_pine_order_events(const std::string& runner, const std::string& library) {
    StrategyLib lib(library);
    verify_report_variants_pine_order_events_case(
        runner, library, lib,
        make_transport_pine_1m_spec("report-variants-pine-1m-order-events", 120));
}

void run_report_variants_native_config_order_events(const std::string& runner,
                                                    const std::string& library) {
    StrategyLib lib(library);
    verify_report_variants_native_order_events_case(
        runner, library, lib,
        make_transport_native_5m_spec("report-variants-native-config-5m-order-events",
                                      "replay-rep-var-5m", 250));
}

}  // namespace

int main(int argc, char** argv) {
    std::locale::global(std::locale::classic());
    std::signal(SIGPIPE, SIG_IGN);
    if (argc != 4) {
        std::cerr << "usage: " << argv[0]
                  << " <pineforge-live> <strategy.so> <bars-1m|bars-chart-tf|bars-native-config"
                     "|native-config-input"
                     "|ticks-pine|ticks-native-config|batch-intake-pine|batch-intake-native-config"
                     "|stop-resume-pine|stop-resume-native-config|http-polling-pine"
                     "|http-polling-native-config|websocket-pine|websocket-native-config"
                     "|webhook-pine|webhook-native-config|service-pine|service-native-config"
                     "|report-variants-pine|report-variants-native-config"
                     "|*-order-events>\n";
        return 2;
    }
    try {
        const std::string runner = argv[1];
        const std::string library = argv[2];
        const std::string mode = argv[3];
        if (mode == "bars-1m") run_bars_1m(runner, library);
        else if (mode == "bars-chart-tf") run_bars_chart_tf(runner, library);
        else if (mode == "bars-native-config") run_bars_native_config(runner, library);
        else if (mode == "ticks-pine") run_ticks_pine(runner, library);
        else if (mode == "ticks-native-config") run_ticks_native_config(runner, library);
        else if (mode == "native-config-input") run_native_config_input(runner, library);
        else if (mode == "batch-intake-pine") run_batch_intake_pine(runner, library);
        else if (mode == "batch-intake-native-config")
            run_batch_intake_native_config(runner, library);
        else if (mode == "stop-resume-pine") run_stop_resume_pine(runner, library);
        else if (mode == "stop-resume-native-config")
            run_stop_resume_native_config(runner, library);
        else if (mode == "http-polling-pine") run_http_polling_pine(runner, library);
        else if (mode == "http-polling-native-config")
            run_http_polling_native_config(runner, library);
        else if (mode == "websocket-pine") return run_websocket_pine(runner, library) ? 0 : 77;
        else if (mode == "websocket-native-config")
            return run_websocket_native_config(runner, library) ? 0 : 77;
        else if (mode == "webhook-pine") run_webhook_pine(runner, library);
        else if (mode == "webhook-native-config") run_webhook_native_config(runner, library);
        else if (mode == "service-pine") run_service_pine(runner, library);
        else if (mode == "service-native-config") run_service_native_config(runner, library);
        else if (mode == "report-variants-pine") run_report_variants_pine(runner, library);
        else if (mode == "report-variants-native-config")
            run_report_variants_native_config(runner, library);
        else if (mode == "bars-1m-order-events") run_bars_1m_order_events(runner, library);
        else if (mode == "bars-chart-tf-order-events")
            run_bars_chart_tf_order_events(runner, library);
        else if (mode == "bars-native-config-order-events")
            run_bars_native_config_order_events(runner, library);
        else if (mode == "ticks-pine-order-events") run_ticks_pine_order_events(runner, library);
        else if (mode == "ticks-native-config-order-events")
            run_ticks_native_config_order_events(runner, library);
        else if (mode == "batch-intake-pine-order-events")
            run_batch_intake_pine_order_events(runner, library);
        else if (mode == "batch-intake-native-config-order-events")
            run_batch_intake_native_config_order_events(runner, library);
        else if (mode == "stop-resume-pine-order-events")
            run_stop_resume_pine_order_events(runner, library);
        else if (mode == "waiting-pine-order-events") run_waiting_pine_order_events(runner, library);
        else if (mode == "stop-resume-native-config-order-events")
            run_stop_resume_native_config_order_events(runner, library);
        else if (mode == "http-polling-pine-order-events")
            run_http_polling_pine_order_events(runner, library);
        else if (mode == "http-polling-native-config-order-events")
            run_http_polling_native_config_order_events(runner, library);
        else if (mode == "websocket-pine-order-events")
            return run_websocket_pine_order_events(runner, library) ? 0 : 77;
        else if (mode == "websocket-native-config-order-events")
            return run_websocket_native_config_order_events(runner, library) ? 0 : 77;
        else if (mode == "webhook-pine-order-events")
            run_webhook_pine_order_events(runner, library);
        else if (mode == "webhook-native-config-order-events")
            run_webhook_native_config_order_events(runner, library);
        else if (mode == "service-pine-order-events")
            run_service_pine_order_events(runner, library);
        else if (mode == "service-native-config-order-events")
            run_service_native_config_order_events(runner, library);
        else if (mode == "report-variants-pine-order-events")
            run_report_variants_pine_order_events(runner, library);
        else if (mode == "report-variants-native-config-order-events")
            run_report_variants_native_config_order_events(runner, library);
        else throw std::runtime_error("unknown mode: " + mode);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
