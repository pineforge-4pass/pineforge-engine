// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <filesystem>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <set>
#include <sys/socket.h>
#include <unistd.h>

namespace pineforge::batch {
namespace {
constexpr int64_t safe = 9007199254740991LL;
constexpr auto policy = "selected-window/v1";
constexpr auto inventory_schema = "pineforge-request-feed-inventory/v1";
constexpr auto unsupported = "window_mode_unsupported";
const std::set<string> supported{"1","3","5","15","30","60","120","240"};

[[noreturn]] void invalid(const string& option) {
    throw Failure("The selected-window request is invalid.", "window_request_invalid",
                  object({{"option",option}}));
}
[[noreturn]] void incomplete(const string& reason) {
    throw Failure("the request-feed inventory is incomplete: " + reason, unsupported,
                  object({{"capability","selected_window_request_feed_inventory"}}));
}
void invariant(bool condition, const string& reason) {
    if (!condition) throw Failure(reason, "engine_invariant");
}
string canonical(const string& raw) {
    if (raw.empty()) return {};
    const bool suffix = string_view("DWMS").find(raw.back()) != string_view::npos;
    auto digits = raw.substr(0, raw.size()-suffix);
    if (digits.empty()) digits = "1";
    if (digits[0] == '0' || digits.find_first_not_of("0123456789") != string::npos) return {};
    if (!suffix) return digits;
    if (digits == "1" && (raw.back() == 'D' || raw.back() == 'W')) return raw.substr(raw.size()-1);
    return digits + raw.back();
}
int64_t parse_bound(const Value& args, string key) {
    const auto& s = args.get("--" + key).value;
    std::replace(key.begin(),key.end(),'-','_');
    int64_t n = 0;
    auto p = std::from_chars(s.data(),s.data()+s.size(),n);
    const auto sign = !s.empty() && s[0] == '-' ? 1u : 0u;
    if (p.ec != std::errc{} || p.ptr != s.data()+s.size() || n < -safe || n > safe ||
        (s.size() > sign+1 && s[sign] == '0')) invalid(key);
    return n;
}
void range_error(const Window& w) {
    throw Failure("The selected-window range is invalid.", "window_range_invalid",
                  object({{"start_ms",w.start},{"end_ms",w.end},{"fed_start_ms",w.fed_start}}));
}
void preroll_error(int64_t n) {
    throw Failure("Pre-roll must be between zero and 5000 script bars.", "window_preroll_out_of_range",
                  object({{"requested",n}}));
}
string inventory_bytes(const Options& o) {
    if (o.inventory.empty()) incomplete("no inventory path was given");
    std::ifstream f(o.inventory, std::ios::binary);
    if (!f) incomplete("the inventory cannot be read: " + string(std::strerror(errno)));
    const auto limit = o.inventory_limit.value_or(0);
    string data;
    char block[65536];
    while (f) {
        const auto remaining = static_cast<std::size_t>(limit) - data.size();
        f.read(block, limit ? std::min(sizeof block,remaining+1) : sizeof block);
        data.append(block,static_cast<std::size_t>(f.gcount()));
        if (limit && data.size() > static_cast<std::size_t>(limit))
            incomplete("the inventory is over " + std::to_string(limit) + " bytes");
    }
    if (f.bad()) incomplete("the inventory cannot be read");
    return data;
}
string artifact_digest(const string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) incomplete("the artifact cannot be read: " + string(std::strerror(errno)));
    Sha256 digest;
    char block[65536];
    while (f.read(block,sizeof block) || f.gcount())
        digest.update({block,static_cast<std::size_t>(f.gcount())});
    if (f.bad()) incomplete("the artifact cannot be read");
    return digest.hex_digest();
}
} // namespace

Window::Window(const Options& o) {
    if (o.capabilities) return;
    const auto& args = o.window;
    if (o.selected && o.binary)
        throw Failure("error: selected-window mode requires a CSV chart","run_request_invalid",
                      object({{"option","ohlcv_bin"}}));
    if (args.has("--report-shape")) {
        const auto& shape = args.at("--report-shape");
        if (!o.selected || shape.value == "compact/v1")
            throw Failure("This runner does not support the requested report shape.", "report_shape_unsupported",
                          object({{"shape",shape}}));
        if (shape.value != "full/v1")
            throw Failure("The report-shape request is invalid.", "report_shape_request_invalid",
                          object({{"option","report_shape"},{"value",shape}}));
    }
    if (args.has("--curve-point-budget"))
        throw Failure("The report-shape request is invalid.", "report_shape_request_invalid",
                      object({{"option","curve_point_budget"},{"value",args.at("--curve-point-budget")}}));
    if (args.has("--results-digest"))
        throw Failure("This runner does not support the requested results digest.", "results_digest_unsupported",
                      object({{"requested",args.at("--results-digest")}}));
    if (!o.selected) return;
    if (args.get("--report-policy").value != policy) invalid("report_policy");
    start = parse_bound(args,"window-start-ms");
    end = parse_bound(args,"window-end-ms");
    preroll = parse_bound(args,"preroll-bars");
    fed_start = parse_bound(args,"fed-start-ms");
    if (o.input_tf.empty()) invalid("input_tf");
    primary = canonical(o.script_tf);
    if (primary.empty()) invalid("script_tf");
    auto chart = canonical(o.input_tf);
    if (chart.empty() || chart.back() == 'M') invalid("input_tf");
    const auto unit = chart.back();
    int64_t mult = unit == 'S' ? 1 : unit == 'D' ? 86400 : unit == 'W' ? 604800 : 60;
    if (mult != 60) chart.pop_back();
    if (chart.empty()) chart = "1";
    if (chart.size() > 16 || std::stoll(chart) > safe/mult) invalid("input_tf");
    seconds = std::stoll(chart)*mult;
    if (o.start)
        throw Failure("The legacy trade-start option cannot be combined with selected-window mode.",
                      "window_legacy_flag_conflict",object({{"option","trade_start_ms"}}));
    if (preroll < 0 || preroll > 5000) preroll_error(preroll);
    if (start >= end || fed_start > start) range_error(*this);
    if (o.bench)
        throw Failure("error: --bench cannot be combined with selected-window mode",
                      "run_request_invalid",object({{"option","bench"}}));
}

void Window::admit(const Options& o) const {
    if (!supported.count(primary))
        throw Failure("selected-window mode is not supported for primary timeframe " + primary, unsupported,
                      object({{"capability","selected_window_chart_timeframe"},{"timeframe",primary}}));
    auto bytes = inventory_bytes(o);
    Value doc;
    try { doc = parse(bytes,true); }
    catch (const std::runtime_error&) {
        incomplete("the inventory is not strict JSON (bad UTF-8, syntax or a duplicate key)");
    }
    for (auto key : {"schema","source_sha256","artifact_sha256","primary_chart_timeframe","entries"})
        if (doc.keys.size() != 5 || !doc.has(key))
            incomplete("the inventory is not one object with exactly the five schema members");
    if (doc.at("schema").value != inventory_schema)
        incomplete(string("the inventory's schema is not ") + inventory_schema);
    if (doc.at("artifact_sha256").null()) incomplete("the inventory is unbound (artifact_sha256 is null)");
    for (const string name : {"source_sha256","artifact_sha256"}) {
        const auto& digest = doc.at(name);
        if (digest.kind != Value::Kind::String || digest.value.size() != 64 ||
            digest.value.find_first_not_of("0123456789abcdef") != string::npos)
            incomplete(name + " is not 64 lowercase hex digits");
    }
    const auto& binding = doc.at("primary_chart_timeframe");
    if (!binding.null() && (binding.kind != Value::Kind::String || canonical(binding.value).empty()))
        incomplete("primary_chart_timeframe is neither null nor a timeframe token");
    const auto& entries = doc.at("entries");
    if (entries.kind != Value::Kind::Array) incomplete("entries is not an array");
    for (std::size_t i = 0; i < entries.items.size(); ++i) {
        const auto& row = entries.items[i];
        const auto& kind = row.get("kind").value;
        auto str = [&](const char* key) { return row.get(key).kind == Value::Kind::String; };
        if ((kind == "token" && row.keys.size() == 2 && str("timeframe")) ||
            (kind == "input" && row.keys.size() == 3 && str("key") && str("default")) ||
            (kind == "unknown" && row.keys.size() == 1)) continue;
        incomplete("entry " + std::to_string(i) + " is not exactly one of the three entry shapes");
    }
    if (artifact_digest(o.so) != doc.at("artifact_sha256").value)
        incomplete("the inventory is bound to another artifact");
    if (!binding.null() && canonical(binding.value) != primary)
        incomplete("the inventory's chart binding is not the request's primary timeframe");
    std::set<string> frames;
    for (const auto& row : entries.items) {
        const auto& kind = row.at("kind").value;
        if (kind == "unknown") incomplete("an entry is not known before the strategy runs");
        if (kind == "token") {
            auto tf = canonical(row.at("timeframe").value);
            if (tf.empty()) incomplete("a token entry does not spell a timeframe token");
            frames.insert(tf);
        } else {
            const auto& key = row.at("key").value;
            auto tf = canonical((o.inputs.has(key) ? o.inputs.at(key) : row.at("default")).value);
            if (tf.empty()) incomplete("input '" + key + "' does not resolve to a timeframe token");
            frames.insert(tf);
        }
    }
    for (const auto& tf : frames) if (tf != "1" && tf != "D")
        throw Failure("selected-window mode is not supported for request-feed timeframe " + tf, unsupported,
                      object({{"capability","selected_window_request_feed_timeframe"},{"timeframe",tf}}));
}

namespace {
string planner_path() {
    namespace fs = std::filesystem;
#ifdef __APPLE__
    std::uint32_t n = 0;
    _NSGetExecutablePath(nullptr,&n);
    vector<char> path(n);
    check(!_NSGetExecutablePath(path.data(),&n),"cannot locate batch executable");
    auto self = fs::canonical(path.data());
#else
    auto self = fs::canonical("/proc/self/exe");
#endif
    return (self.parent_path().parent_path()/PF_BATCH_PLANNER_PATH).string();
}
const Library& planner() {
    static const Library local(planner_path());
    return local;
}
} // namespace

bool Window::available() {
    try {
        const auto& helper = planner();
        return PF_BATCH_API(helper,pf_selected_plan_version)() == 1 &&
               PF_BATCH_OPTION(helper,pf_plan_selected_primary_v1);
    } catch (const std::runtime_error&) { return false; }
}

void Window::prepare(const Options& o, Inputs& in) {
    load_info(o,in);
    auto& bars = in.chart;
    const auto& zone = in.info.get("timezone").value;
    const auto& session = in.info.get("session").value;
    const auto calendar = object({{"timezone",o.zone.empty() ? "UTC" : o.zone},
        {"session",session.empty() || session == "24x7" ? Value{} : Value(session)}});
    pf_selected_plan_request_v1 request{sizeof request,1,start,end,fed_start,
        static_cast<std::uint32_t>(preroll),1,o.input_tf.c_str(),primary.c_str(),o.zone.c_str(),
        zone.c_str(),session.c_str()};
    plan.struct_size = sizeof plan;
    plan.version = 1;
    check(available(), "incompatible selected planner");
    auto rc = PF_BATCH_API(planner(),pf_plan_selected_primary_v1)(&request,bars.data(),bars.count,&plan);
    if (rc == -2) throw Failure("the selected primary planner ran out of memory","out_of_memory");
    check(!rc, "selected primary planning failed");
    const auto& p = plan;
    const string option(p.option);
    if (p.status == 1) {
        if (option == "input_tf") invalid(option);
        if (option == "script_tf")
            throw Failure("This runner does not support the requested window mode.",unsupported,
                          object({{"capability","selected_window_chart_timeframe"},{"timeframe",primary}}));
        if (option == "preroll_bars") preroll_error(preroll);
        if (option == "start_ms" || option == "end_ms" || option == "fed_start_ms") range_error(*this);
    }
    if (p.status == 2)
        throw Failure("The requested window calendar is unsupported.", "window_calendar_unsupported",calendar);
    if (p.status == 3 && p.bound >= 0 && p.bound <= 2) {
        const char* names[] = {"start","end","fed_start"};
        throw Failure("A window boundary is not aligned to the script calendar.", "window_boundary_unaligned",
                      object({{"bound",names[p.bound]},{"value_ms",p.value_ms},
                              {"previous_boundary_ms",p.previous_boundary_ms},{"next_boundary_ms",p.next_boundary_ms}}));
    }
    if (p.status == 4)
        throw Failure("The primary feed lies outside the frozen range.", "window_feed_range_invalid",
                      object({{"time_ms",p.value_ms},{"fed_start_ms",fed_start},{"end_ms",end}}));
    if (p.status == 5)
        throw Failure("bar timestamps are not increasing (row at " + std::to_string(p.value_ms) +
                      " after " + std::to_string(p.previous_boundary_ms) + ")", "chart_bars_rejected",
                      object({{"field","timestamp"},{"reason","not_increasing"}}));
    invariant(!p.status, "the selected primary planner failed on an internal error ('" + option + "')");
    const auto requested = static_cast<std::uint64_t>(preroll);
    invariant(p.supplied_input_bars == static_cast<std::uint64_t>(bars.count) &&
              p.trim_index <= p.supplied_input_bars && p.fed_input_bars <= p.supplied_input_bars-p.trim_index &&
              p.supplied_script_bars == p.available_script_bars+p.window_script_bars &&
              p.fed_input_bars == p.preroll_input_bars+p.window_input_bars &&
              p.fed_script_bars == p.used_script_bars+p.window_script_bars &&
              p.used_script_bars == std::min(requested,p.available_script_bars) &&
              p.trimmed_script_bars == p.available_script_bars-p.used_script_bars &&
              bool(p.shortfall) == (p.available_script_bars < requested),
              "the plan breaks the wire's counting equalities");
    bars.offset = p.trim_index;
    bars.count = static_cast<int>(p.supplied_input_bars-p.trim_index);  // with the rows of a period cut by the start
    const auto evaluated = bars.offset ? bar_digest(bars,false) : bars.digest;
    auto stamp = [&](unsigned bit, int64_t v) -> Value {
        if (!(p.present_mask & (1u << bit))) return {};
        invariant(v >= -safe && v <= safe, "selected timestamp outside safe range");
        return v;
    };
    invariant(p.trim_start_ms >= -safe && p.trim_start_ms <= safe, "invalid selected trim timestamp");
    auto range = object({{"start_ms",start},{"end_ms",end},
        {"first_data_ms",stamp(6,p.window_first_data_ms)},{"last_data_ms",stamp(7,p.window_last_data_ms)},
        {"coverage",p.window_input_bars ? "nonempty" : "empty"}});
    auto feed = object({{"requested_start_ms",fed_start},
        {"first_data_ms",stamp(4,p.fed_first_data_ms)},{"last_data_ms",stamp(5,p.fed_last_data_ms)},
        {"supplied_first_data_ms",stamp(2,p.supplied_first_data_ms)},
        {"supplied_last_data_ms",stamp(3,p.supplied_last_data_ms)},
        {"input_tf_seconds",seconds},{"script_tf",primary},{"source_bytes_sha256",bars.raw_digest},
        {"source_values_sha256",bars.digest},{"evaluated_source_values_sha256",evaluated}});
    auto warmup = object({{"requested_script_bars",preroll},{"available_script_bars",p.available_script_bars},
        {"used_script_bars",p.used_script_bars},{"trimmed_script_bars",p.trimmed_script_bars},
        {"trim_start_ms",p.trim_start_ms},{"trimmed_input_bars",p.trim_index},
        {"first_bar_ms",stamp(0,p.preroll_first_bar_ms)},{"last_bar_ms",stamp(1,p.preroll_last_bar_ms)},
        {"shortfall",bool(p.shortfall)}});
    auto lookback = object({{"declared_required_chart_bars",Value{}},{"status","unknown"},
                            {"has_unbounded_state",Value{}}});
    auto counts = object({{"supplied_input_bars",p.supplied_input_bars},{"supplied_script_bars",p.supplied_script_bars},
        {"fed_input_bars",p.fed_input_bars},{"fed_script_bars",p.fed_script_bars},
        {"preroll_input_bars",p.preroll_input_bars},{"window_input_bars",p.window_input_bars},
        {"window_script_bars",p.window_script_bars},{"equity_points",o.validate_only ? 0 : p.window_script_bars+1},
        {"anchor_points",o.validate_only ? 0 : 1}});
    auto meter = object({{"billable_input_bars",p.window_input_bars},{"preroll_billable_input_bars",0},
                         {"basis","window-primary-input-bars/v1"}});
    auto indices = object({
        {"fed_script_index_of_window_first",p.window_script_bars ? Value(p.used_script_bars) : Value{}},
        {"supplied_script_index_of_window_first",p.window_script_bars ? Value(p.available_script_bars) : Value{}}});
    in.window = object({{"wire_version",1},{"policy",policy},{"applied",!o.validate_only},{"window",range},
        {"feed",feed},{"calendar",calendar},{"preroll",warmup},{"lookback",lookback},
        {"counts",counts},{"metering",meter},{"indices",indices}});
}

void Window::verify(const Run& run) const {
    pf_selected_window_counts_v1 n{};
    pf_execution_observation_v1 obs{};
    n.struct_size = sizeof n;
    obs.struct_size = sizeof obs;
    n.version = obs.version = 1;
    invariant(!PF_BATCH_API(run.lib,strategy_selected_window_counts_v1)(run.state,&n) &&
              !PF_BATCH_API(run.lib,strategy_execution_observation_v1)(run.state,&obs),
              "selected counts or observation unavailable");
    invariant(n.run_generation && n.run_generation == obs.run_generation &&
              n.attempt_serial && n.attempt_serial == obs.attempt_serial &&
              n.attempt_generation && n.attempt_generation == obs.attempt_generation,
              "selected counts do not belong to the observed attempt");
    invariant(n.fed_input_bars == plan.fed_input_bars && n.fed_script_bars == plan.fed_script_bars &&
              n.preroll_input_bars == plan.preroll_input_bars && n.preroll_script_bars == plan.used_script_bars &&
              n.window_input_bars == plan.window_input_bars && n.window_script_bars == plan.window_script_bars &&
              run.report.input_bars_processed == static_cast<int64_t>(plan.fed_input_bars) &&
              run.report.script_bars_processed == static_cast<int64_t>(plan.fed_script_bars) &&
              run.report.input_tf_seconds == seconds, "selected report disagrees with the primary plan");
}

Value report_shape(std::size_t points, std::size_t trades) {
    return object({{"version",1},{"name","full/v1"},{"curve_point_budget",Value{}},
                   {"canonical_equity_points",points},{"emitted_equity_points",points},
                   {"canonical_trades",trades},{"emitted_trades",trades},
                   {"retained_point_indices",Value{}},{"curve_decimated",false}});
}
void check_window(const Value& window, const Value& runtime, const Value& fp, const Rows& rows) {
    const auto& origin = fp.at("provenance");
    invariant(fp.at("version").integer() == 2 && origin.at("schema_version").integer() == 2 &&
              window.dump() == runtime.at("report_window").dump() &&
              window.dump() == origin.at("runtime").at("report_window").dump(),
              "selected report window or fingerprint placement mismatch");
    invariant(rows.report.equity.size == static_cast<std::size_t>(window.at("counts").at("equity_points").integer()),
              "selected curve count differs from the primary plan");
    const auto& capital = origin.at("strategy").at("initial_capital");
    invariant(rows.first.time_ms == window.at("window").at("start_ms").integer() &&
              rows.first.open_profit == 0 && std::isfinite(rows.first.equity) &&
              (capital.null() || capital.numeric() == rows.first.equity), "invalid selected curve anchor");
}

Phases::Phases(Clock& source, const Options& o)
    : clock(source), fd(o.validate_only || o.capabilities || o.memory_plan ? -1 : o.phase_fd),
      enabled(!o.validate_only && !o.capabilities && !o.memory_plan && (o.selected || fd >= 0)) {
    if (fd < 0) return;
    int flags = ::fcntl(fd,F_GETFL);
    int type{};
    socklen_t size = sizeof type;
    sockaddr_storage address{};
    socklen_t length = sizeof address;
    check(flags >= 0 && (flags & O_ACCMODE) != O_RDONLY &&
          !::getsockname(fd,reinterpret_cast<sockaddr*>(&address),&length) && address.ss_family == AF_UNIX &&
          !::getsockopt(fd,SOL_SOCKET,SO_TYPE,&type,&size) && type == SOCK_STREAM &&
          ::fcntl(fd,F_SETFL,flags | O_NONBLOCK) == 0, "invalid run phase stream descriptor");
}

Value Phases::timing() const {
    check(entered >= 4, "phase timing unavailable before serialization");
    return object({{"version",1},{"execution_ms",(times[2]-times[1])*1000.0},
                   {"result_assembly_ms",(times[3]-times[2])*1000.0},{"results_digest_ms",Value{}}});
}

unsigned Phases::advance(unsigned phase) {
    if (!enabled) return 0;
    static constexpr const char* names[] = {"preflight","execution","result_assembly","serialization","completed"};
    check(entered == phase && phase < times.size(), "invalid run phase order");
    const double now = clock.monotonic();
    check(std::isfinite(now) && (!phase || now >= times[phase-1]), "invalid phase clock");
    times[phase] = now;
    unsigned handed = 0;
    if (fd >= 0) {
        auto ms = [&](unsigned from, unsigned to) {
            const auto d = (times[to]-times[from])*1000.0;
            if (std::trunc(d) == d && std::abs(d) <= safe) return Value(static_cast<int64_t>(d));
            return Value(d);
        };
        auto record = object({{"record","run_phase"},{"version",1},{"sequence",phase+1},{"scope","run"},
                              {"trial_id",Value{}},{"phase",names[phase]},{"elapsed_ms",ms(0,phase)}});
        if (phase == 4) {
            record["execution_ms"] = ms(1,2);
            record["result_assembly_ms"] = ms(2,3);
            record["results_digest_ms"] = Value{};
            record["serialization_ms"] = ms(3,4);
        }
        const auto frame = record.dump() + '\n';
        check(frame.size() <= 1024 && ::write(fd,frame.data(),frame.size()) == static_cast<ssize_t>(frame.size()),
              "the run phase record could not be handed over");
        handed = static_cast<unsigned>(frame.size());
    }
    ++entered;
    return handed;
}
int Phases::boundary(void* context, const pf_execution_boundary_v1* b, pf_boundary_receipt_v1* r) noexcept {
    auto& phases = *static_cast<Phases*>(context);
    try {
        check(b && r && b->struct_size == sizeof *b && b->version == 1 && b->run_generation &&
              b->attempt_serial && r->struct_size == sizeof *r && r->version == 1 &&
              b->run_generation == r->run_generation && r->frame_bytes == UINT32_MAX &&
              !r->handed_bytes && !r->export_requested && !r->reserved, "invalid execution boundary");
        auto bytes = phases.advance(2);
        r->frame_bytes = r->handed_bytes = bytes;
        r->export_requested = phases.fd >= 0;
        return 0;
    } catch (...) {
        phases.failure = std::current_exception();
        return -1;
    }
}
} // namespace pineforge::batch
