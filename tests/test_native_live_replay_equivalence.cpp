// SPDX-License-Identifier: Apache-2.0
// Issue #1163: order-by-order and fill-by-fill live == replay proof for
// confirmed bars (1m, chart timeframe, and --native-config).
#include "../runner/json.hpp"
#include "../runner/native_startup.hpp"
#include "../runner/report.hpp"

#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <sqlite3.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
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
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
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
    return std::string(std::istreambuf_iterator<char>(input), {});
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

ProcessResult run_process(const std::vector<std::string>& command, const fs::path& workdir) {
    const fs::path stdout_path = workdir / "child.stdout";
    const fs::path stderr_path = workdir / "child.stderr";
    const int out_fd = ::open(stdout_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    const int err_fd = ::open(stderr_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    require(out_fd >= 0 && err_fd >= 0, "cannot open child output files");
    std::vector<std::string> owned = command;
    std::vector<char*> argv;
    argv.reserve(owned.size() + 1);
    for (auto& arg : owned) argv.push_back(arg.data());
    argv.push_back(nullptr);
    const pid_t pid = ::fork();
    require(pid >= 0, "fork failed");
    if (pid == 0) {
        if (::dup2(out_fd, STDOUT_FILENO) < 0 || ::dup2(err_fd, STDERR_FILENO) < 0) _exit(126);
        ::close(out_fd);
        ::close(err_fd);
        ::execve(argv[0], argv.data(), environ);
        _exit(127);
    }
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
    int (*retain_events)(void*) = nullptr;
    int (*export_fills)(void*, const char*) = nullptr;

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
        retain_events = sym<decltype(retain_events)>("pf_replay_retain_events");
        export_fills = sym<decltype(export_fills)>("pf_replay_export_fills");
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
    std::string raw_actions_stdout;
    bool saw_entry = false;
    bool saw_exit = false;
    bool saw_buy = false;
    bool saw_sell = false;
};

LiveJournal read_and_validate_live_journal(const std::string& runner_bin,
                                           const fs::path& ledger_path,
                                           const fs::path& workdir,
                                           const CaseSpec& spec,
                                           bool require_full_coverage) {
    const auto actions_res = run_process(
        {runner_bin, "actions", "--ledger", ledger_path.string(), "--after", "0"}, workdir);
    require(actions_res.exit_code == 0,
            spec.name + " pineforge-live actions failed: " + actions_res.stderr_text);
    const auto cli_payloads = split_lines(actions_res.stdout_text);
    std::vector<std::string> db_payloads;
    LiveJournal journal;
    journal.raw_actions_stdout = actions_res.stdout_text;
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
        require(row.at("schema_version").text() == "pineforge-native-order-action/v1" &&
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
                                  bool use_from_input, std::size_t overlap) {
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
        verify_stop_resume_bars_case(runner, library, lib, bars5, 27, 58, true, 12);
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

}  // namespace

int main(int argc, char** argv) {
    std::locale::global(std::locale::classic());
    if (argc != 4) {
        std::cerr << "usage: " << argv[0]
                  << " <pineforge-live> <strategy.so> <bars-1m|bars-chart-tf|bars-native-config"
                     "|ticks-pine|ticks-native-config|batch-intake-pine|batch-intake-native-config"
                     "|stop-resume-pine|stop-resume-native-config>\n";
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
        else if (mode == "batch-intake-pine") run_batch_intake_pine(runner, library);
        else if (mode == "batch-intake-native-config")
            run_batch_intake_native_config(runner, library);
        else if (mode == "stop-resume-pine") run_stop_resume_pine(runner, library);
        else if (mode == "stop-resume-native-config")
            run_stop_resume_native_config(runner, library);
        else throw std::runtime_error("unknown mode: " + mode);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
