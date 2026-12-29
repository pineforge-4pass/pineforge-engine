// SPDX-License-Identifier: Apache-2.0
#include "json.hpp"
#include "capabilities.hpp"
#include "currency_rates.hpp"
#include "deployment_identity.hpp"
#include "native_startup.hpp"
#include "live_memory.hpp"
#include "out_of_memory.hpp"
#include "strategy_library.hpp"
#include "store.hpp"
#include "transport.hpp"
#include "delivery.hpp"
#include "report.hpp"
#include "service.hpp"
#include "ledger_observability.hpp"
#include "order_events.hpp"
#include "saved_run.hpp"
#include <pineforge/pineforge.h>
#include <pineforge/native_calendar.hpp>
#include "../src/native_calendar_memo.hpp"
#include "../src/session_grid_policy.hpp"
#include "../src/live_report.hpp"
#include "../src/source/multi_day_periods.hpp"
#include "../src/trade_text_writer.hpp"
#include <pineforge/trade_text_source.hpp>
#include <pineforge/detail/scratch_directory.hpp>
#include <pineforge/detail/waiting_pages.hpp>
#include <pineforge/source/pine_ticker_id.hpp>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <locale>
#include <map>
#include <optional>
#include <poll.h>
#include <set>
#include <sstream>
#include <thread>
#include <unistd.h>
#if defined(__linux__)
#include <sys/sendfile.h>
#endif

namespace {
using namespace pineforge::live;
namespace fs = std::filesystem;
std::atomic<std::sig_atomic_t> stopped{0};
static_assert(std::atomic<std::sig_atomic_t>::is_always_lock_free);
void signal_stop(int) { stopped = 1; }
constexpr std::size_t MAX_FRAME = 1024 * 1024;
constexpr std::size_t MAX_ARTIFACT = 512 * MAX_FRAME, MAX_LIBRARY = 4096 * MAX_FRAME;  // a library is only hashed
constexpr const char* kStreamEndRecord = "{\"type\":\"stream_end\"}";
// What `--version` says. No run and no ledger knows it.
constexpr const char* kRelease = "2.0.2-repaired";
// The program as it was started, for a command that can be typed as it stands.
std::string program = "pineforge-live";
// The ledger that the line names. Whoever has none yet hears nothing of a new one.
std::string ledger_name;
// What a run says last, however it ends: main() prints it behind the reason or the summary.
std::string last_words;
bool last_words_unknown = false;

// A cumulative JSONL line goes to descriptor 1 as it is produced: scalar
// members and the newest rows through one fixed buffer, settled rows straight
// from their spool file. Nothing here is proportional to the report.
class StdoutReportSink final : public ReportByteSink {
public:
    void write(std::string_view bytes) override {
        if (bytes.size() > sizeof buffer_ - used_) flush();
        if (bytes.size() > sizeof buffer_) {
            put(bytes.data(), bytes.size());
            return;
        }
        std::memcpy(buffer_ + used_, bytes.data(), bytes.size());
        used_ += bytes.size();
    }
    void write_file(int descriptor, std::uint64_t offset, std::uint64_t count) override {
        flush();
#if defined(__linux__)
        auto position = static_cast<off_t>(offset);
        while (count) {
            const auto sent = ::sendfile(STDOUT_FILENO, descriptor, &position,
                static_cast<std::size_t>(std::min<std::uint64_t>(count, std::uint64_t{1} << 30)));
            if (sent > 0) {
                count -= static_cast<std::uint64_t>(sent);
                continue;
            }
            if (sent < 0 && errno == EINTR) continue;
            if (sent < 0 && errno == EAGAIN) {
                wait_writable();
                continue;
            }
            break; // Not a sendfile target: the copy below writes or reports it.
        }
        offset = static_cast<std::uint64_t>(position);
#endif
        if (count) ReportByteSink::write_file(descriptor, offset, count);
    }
    void flush() {
        put(buffer_, used_);
        used_ = 0;
    }

private:
    static void wait_writable() {
        pollfd descriptor{STDOUT_FILENO, POLLOUT, 0};
        (void)::poll(&descriptor, 1, -1);
    }
    static void put(const char* data, std::size_t size) {
        while (size) {
            const auto wrote = ::write(STDOUT_FILENO, data, size);
            if (wrote < 0 && errno == EINTR) continue;
            if (wrote < 0 && errno == EAGAIN) {
                wait_writable();
                continue;
            }
            if (wrote <= 0)
                throw std::runtime_error("report-jsonl stdout write failed; committed input remains durable");
            data += wrote;
            size -= static_cast<std::size_t>(wrote);
        }
    }
    char buffer_[65536];
    std::size_t used_ = 0;
};

enum class ReportJsonlMode { Off, Delta, Full, DeltaV2 };

// How far a strategy's own arrays, matrices and maps may grow: 0 for no end, unset for the
// default of its kind of host.
struct ListEnds {
    std::optional<std::int64_t> array, matrix, map;
};

struct Config {
    std::string strategy, warmup, feed = "-", ledger, webhook, mode = "", input_tf, script_tf,
                                  symbol, name = "strategy";
    std::string session = "24x7", timezone = "UTC", chart_timezone = "UTC", secret_env, feed_url,
                subscribe_path, native_config, routes_path;
    std::string status_file, control_dir, trade_text_path;
    // The timeframe of closed input bars that are finer than a Pine chart's, else empty. The runner
    // cuts chart bars out of them, and `input_tf`, which the strategy is told, is the chart's.
    std::string finer_tf;
    RoutingConfig routing;
    std::vector<std::pair<std::string, std::string>> inputs, overrides, syminfo;
    std::set<std::string> explicit_flags;
    NativeConfigValues native;
    std::uint32_t native_limit_fill_penetration_ticks = 0;
    std::optional<pineforge::native_calendar::Timeframe> input_clock;
    std::optional<pineforge::native_calendar::Timeframe> chart_clock;  // only beside `finer_tf`
    std::optional<pineforge::native_calendar::SessionCalendar> input_calendar;
    mutable pineforge::native_calendar::SessionDayMemo input_calendar_memo;
    pineforge::SymInfo input_symbol;  // the hours of that calendar, and the dates that the run lists
    pineforge::SessionDates trading_days;  // the run's list of all of them, or none
    bool closing_prints = false;     // the feed sends one more bar, or trades, stamped at the close itself
    std::uint64_t from_input = 0, max_events = 0, max_attempts = 8;
    std::uint64_t checkpoint_interval = kDefaultReportCheckpointInterval;
    std::uint64_t status_interval = 1, max_ledger_bytes = 0, feed_idle_timeout = 15, feed_message_timeout = 15;
    std::uint64_t feed_connect_timeout = 0;
    std::uint64_t ratio_interval = 1;
    // What a --native-config stream keeps of the kernel's event record:
    // window (flat), commands, or full (the whole-run record). Absent (the
    // default): the runner leaves the spec's own retention untouched, as 1.13.0 did.
    std::optional<pineforge::NativeEventRetention> native_event_retention;
    double ledger_warn_fraction = kDefaultLedgerWarnFreeFraction;
    long poll_ms = 1000;
    bool check = false, allow_http = false, ledger_unbounded = false, order_events = false, feed_complete = false;
    ReportJsonlMode report_jsonl = ReportJsonlMode::Off;
    std::optional<std::int64_t> max_output_series;
    ListEnds list_ends;
    std::optional<std::uint64_t> memory_limit;
    // The whole process. Auto: the number that the run names for itself.
    std::optional<std::uint64_t> process_limit;
    bool process_limit_auto = false, memory_plan = false;
    bool counts_memory() const { return process_limit || process_limit_auto || memory_plan; }
};

void help() {
    std::cout << "PineForge native live runner (C++17)\n"
                 "Usage: pineforge-live run --strategy strategy.so --warmup history.csv\n"
                 "       --script-tf 15 --mode ticks|bars --ledger orders.sqlite3\n"
                 "       --symbol EXCHANGE:SYMBOL [--webhook-url https://receiver.example/events]\n"
                 "       [--feed events.jsonl|- | --feed-url https://...|wss://...]\n"
                 "Options: --input-tf SCRIPT_TF (default; in bars mode also a finer one that divides it)\n"
                 "         --name NAME --session 24x7 --timezone UTC\n"
                 "         --input TITLE=VALUE --override KEY=VALUE (repeatable)\n"
                 "         --syminfo KEY=VALUE --chart-timezone UTC\n"
                 "         --limit-output-series N (N >= 0; 0 or absent = unlimited)\n"
                 "         --limit-array-elements N --limit-matrix-elements N --limit-map-pairs N\n"
                 "           (the strategy's own lists; N >= 0; 0 = no end; absent = the script's defaults)\n"
                 "         --memory-limit BYTES (overrides PINEFORGE_MEMORY_LIMIT_BYTES)\n"
                 "         --memory-plan (print the memory this run needs as JSON; start nothing)\n"
                 "         --process-memory-limit BYTES|auto (whole process; the plan's minimum_bytes are possible, but slow;\n"
                 "           overrides PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES)\n"
                 "         --subscribe subscription.json (WebSocket only)\n"
                 "         --webhook-secret-env NAME --allow-insecure-http\n"
                 "         --webhook-routes FILE (strict per-action routing; optional webhooks)\n"
                 "         --from-input N --max-events N\n"
                 "         --max-attempts 1 (each order leaves once, not up to 3 times; beside a routes file it does nothing)\n"
                 "         --checkpoint-interval K (first boundary, then doubles; default 1024)\n"
                 "         --native-config FILE (strict native run specification)\n"
                 "         --native-event-retention window|commands|full (native-config only; opt-in:\n"
                 "           absent keeps the spec's whole event record; window keeps only the unread window)\n"
                 "         --order-events (emit order lifecycle events in the journal; changes deployment identity and fill event_ids)\n"
                 "         --feed-complete (treat a clean end as final; run and commit the stream end)\n"
                 "         --check (one HTTP snapshot) --poll-ms 1000\n"
                 "         --report-jsonl[=full] (mirror cumulative reports to stdout)\n"
                 "         --report-jsonl=delta (mirror committed report deltas to stdout)\n"
                 "         --report-jsonl=delta-v2 (change-only deltas with ratio freshness)\n"
                 "         --trade-text PATH (finished report text companion; new file only)\n"
                 "         --ratio-interval K (positive; default 1 keeps exact ratios at every input)\n"
                 "         --status-file PATH --status-interval 1 (seconds, 1..300)\n"
                 "         --feed-connect-timeout S (network seconds; default 0 uses libcurl's largest connect option)\n"
                 "         --feed-idle-timeout S --feed-message-timeout S (seconds)\n"
                 "           stdin/network: default 0 = no limit, no upper cap; files: default 15, 1..300\n"
                 "           network values must fit milliseconds in a long; for connect, files and stdin ignore a well-formed value\n"
                 "           connect 0 adds no bound: ends on system/peer failure or nonzero --feed-message-timeout (includes connect)\n"
                 "         --control-dir PATH --max-ledger-bytes N (0 disables budget)\n"
                 "         --ledger-unbounded (explicit unlimited service ledger)\n"
                 "         --ledger-warn-free-fraction F (default " << kDefaultLedgerWarnFreeFraction <<
                 ", 0 < F <= 1; warning only)\n"
                 "JSONL: {\"type\":\"tick\",\"ts\":60000,\"seq\":1,\"price\":100,\"qty\":1}\n"
                 "       "
                 "{\"type\":\"bar\",\"bar\":{\"ts_open\":60000,\"o\":100,\"h\":102,\"l\":99,\"c\":"
                 "101,\"v\":4}}\n"
                 "       {\"type\":\"time\",\"ts\":120000} (nothing traded up to there; both modes)\n"
                 "Recovery replays immutable warmup + ledger inputs before any delivery, or loads the\n"
                 "state saved in <ledger>.state and replays the inputs behind it.\n"
                 "File/HTTP input defaults to the full recorded prefix; --from-input declares\n"
                 "the zero-based start of a resumed tail. HTTP polls use full snapshots.\n"
                 "Usage: pineforge-live actions --ledger L --after N [--follow] [--deployment D]\n"
                 "       pineforge-live status --ledger L [--deployment D] [--ledger-warn-free-fraction F]\n"
                 "         (sends nothing; while no run is going on, it also says which orders haven't arrived, or that none is missing)\n"
                 "       pineforge-live report --ledger L [--deployment D] [--at-input N] [--verify-full] [--delta-base]\n"
                 "       pineforge-live probe --status-file PATH --max-age S [--ready]\n"
                 "       pineforge-live redeliver --ledger L --deployment D --target T [--from N] [CHOICE]\n"
                 "         --undelivered-only (also without a choice): what your program has never answered with a yes,\n"
                 "           one after the other; it stops at the first one that isn't taken\n"
                 "         --failed-only: what got no yes at its last attempt; both can send what your program has had\n"
                 "         --include-delivered --yes: every order once more, also those that have been taken\n"
                 "       pineforge-live --version\n"
                 "Add --control-dir PATH to redeliver to request resending from a running runner.\n"
                 "Offline redeliver requires the ledger lock and accepts --max-ledger-bytes N (default 0, unlimited).\n";
}
std::uint64_t unsigned_arg(const std::string &s) {
    return Json::number(s).integer<std::uint64_t>();
}
std::uint64_t seconds_arg(const std::string& value) {
    const auto seconds = unsigned_arg(value);
    if (!seconds || seconds > 300) throw std::runtime_error("timeout/interval must be 1..300 seconds");
    return seconds;
}
void validate_script_tf(const std::string &tf) {
    const auto seconds = period_seconds(tf);
    if (!seconds)
        throw std::runtime_error("script timeframe names no seconds, minutes, days, weeks or months: " + tf);
    if (*seconds > INT_MAX)
        throw std::runtime_error("script timeframe exceeds native integer range");
}
std::pair<std::string, std::string> pair_arg(const std::string &s) {
    auto n = s.find('=');
    if (n == 0 || n == std::string::npos)
        throw std::runtime_error("expected KEY=VALUE");
    return {s.substr(0, n), s.substr(n + 1)};
}
// The numbers of a symbol that the engine works with, and which of them may be zero or less.
// A switch is 0 or 1. Nothing for any other name.
enum class SymbolNumber { Any, NotNegative, Positive, Switch };
std::optional<SymbolNumber> symbol_number(std::string_view name) {
    for (const char* step : {"mintick", "pointvalue", "qty_step", "mincontract", "pricescale", "minmove",
                             "account_currency_fx", "series_origin_ms", "security_range_start_ms"})
        if (name == step) return SymbolNumber::Positive;
    if (name == "margin_long" || name == "margin_short") return SymbolNumber::NotNegative;
    if (name == "closing_prints") return SymbolNumber::Switch;
    if (name == "bar_index_offset" || name.rfind("symbol_calendar_", 0) == 0) return SymbolNumber::Any;
    return std::nullopt;
}
std::uint64_t memory_bytes(std::string_view value,
                           const char* refusal = "expected a whole number of bytes for --memory-limit") {
    std::uint64_t bytes = 0;
    const auto last = value.data() + value.size();
    const auto result = std::from_chars(value.data(), last, bytes);
    if (result.ec != std::errc{} || result.ptr != last)
        throw std::runtime_error(refusal);
    return bytes;
}
std::int64_t list_end(const std::string& option, const std::string& value) {
    const auto end = Json::number(value).integer<std::int64_t>();
    if (end < 0) throw std::runtime_error(option.substr(2) + " must not be negative");
    return end;
}
void set_process_limit(Config& c, const std::string& option, std::string_view value) {
    c.process_limit_auto = value == "auto";
    if (!c.process_limit_auto)
        c.process_limit = memory_bytes(value,
            (option + " requires auto or a whole number of bytes up to 18446744073709551615").c_str());
}
// Refuses by name what has no largest number in a run without an end.
void require_countable(const Config& c) {
    const std::string option = c.memory_plan ? "--memory-plan" : "the process memory limit";
    if (c.native_event_retention && *c.native_event_retention != pineforge::NativeEventRetention::Window)
        throw std::runtime_error(option + " cannot be combined with --native-event-retention " +
            (*c.native_event_retention == pineforge::NativeEventRetention::Full ? "full" : "commands") +
            ": the events that it keeps grow with the inputs");
}
Config args(int argc, char **argv) {
    Config c;
    if (argc < 2 || std::string(argv[1]) != "run")
        throw std::runtime_error("expected run; use --help");
    std::set<std::string> seen;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--report-jsonl" || a.rfind("--report-jsonl=", 0) == 0) {
            if (!seen.insert("--report-jsonl").second)
                throw std::runtime_error("duplicate option: --report-jsonl");
            c.explicit_flags.insert(a);
            if (a == "--report-jsonl" || a == "--report-jsonl=full")
                c.report_jsonl = ReportJsonlMode::Full;
            else if (a == "--report-jsonl=delta")
                c.report_jsonl = ReportJsonlMode::Delta;
            else if (a == "--report-jsonl=delta-v2")
                c.report_jsonl = ReportJsonlMode::DeltaV2;
            else
                throw std::runtime_error("unknown option: " + a);
            continue;
        }
        if (a != "--input" && a != "--override" && a != "--syminfo" && !seen.insert(a).second)
            throw std::runtime_error("duplicate option: " + a);
        c.explicit_flags.insert(a);
        if (a == "--ledger-unbounded") {
            c.ledger_unbounded = true;
            continue;
        }
        if (a == "--check") {
            c.check = true;
            continue;
        }
        if (a == "--allow-insecure-http") {
            c.allow_http = true;
            continue;
        }
        if (a == "--order-events") {
            c.order_events = true;
            continue;
        }
        if (a == "--feed-complete") {
            c.feed_complete = true;
            continue;
        }
        if (a == "--memory-plan") {
            c.memory_plan = true;
            continue;
        }
        if (i + 1 == argc)
            throw std::runtime_error("missing option value: " + a);
        std::string v = argv[++i];
        if (a == "--memory-limit")
            c.memory_limit = memory_bytes(v);
        else if (a == "--process-memory-limit")
            set_process_limit(c, a, v);
        else if (a == "--strategy")
            c.strategy = v;
        else if (a == "--warmup")
            c.warmup = v;
        else if (a == "--feed")
            c.feed = v;
        else if (a == "--feed-url")
            c.feed_url = v;
        else if (a == "--ledger")
            ledger_name = c.ledger = v;
        else if (a == "--webhook-url")
            c.webhook = v;
        else if (a == "--webhook-routes")
            c.routes_path = v;
        else if (a == "--mode")
            c.mode = v;
        else if (a == "--input-tf")
            c.input_tf = v;
        else if (a == "--script-tf")
            c.script_tf = v;
        else if (a == "--symbol")
            c.symbol = v;
        else if (a == "--name")
            c.name = v;
        else if (a == "--session")
            c.session = v;
        else if (a == "--timezone")
            c.timezone = v;
        else if (a == "--webhook-secret-env")
            c.secret_env = v;
        else if (a == "--chart-timezone")
            c.chart_timezone = v;
        else if (a == "--syminfo") {
            c.syminfo.push_back(pair_arg(v));
            for (const auto& [field, option] : {std::pair<const char*, const char*>{"session", "--session"},
                                                {"timezone", "--timezone"}, {"tickerid", "--symbol"}})
                if (c.syminfo.back().first == field)
                    throw std::runtime_error(std::string("--syminfo ") + field + ": use " + option);
        }
        else if (a == "--subscribe")
            c.subscribe_path = v;
        else if (a == "--input")
            c.inputs.push_back(pair_arg(v));
        else if (a == "--override")
            c.overrides.push_back(pair_arg(v));
        else if (a == "--from-input")
            c.from_input = unsigned_arg(v);
        else if (a == "--max-events")
            c.max_events = unsigned_arg(v);
        else if (a == "--limit-output-series") {
            c.max_output_series = Json::number(v).integer<std::int64_t>();
            if (*c.max_output_series < 0)
                throw std::runtime_error("max-output-series must not be negative");
        }
        else if (a == "--limit-array-elements")
            c.list_ends.array = list_end(a, v);
        else if (a == "--limit-matrix-elements")
            c.list_ends.matrix = list_end(a, v);
        else if (a == "--limit-map-pairs")
            c.list_ends.map = list_end(a, v);
        else if (a == "--ratio-interval") {
            c.ratio_interval = unsigned_arg(v);
            if (!c.ratio_interval) throw std::runtime_error("ratio-interval must be positive");
        }
        else if (a == "--max-attempts")
            c.max_attempts = unsigned_arg(v);
        else if (a == "--checkpoint-interval") {
            c.checkpoint_interval = unsigned_arg(v);
            if (!c.checkpoint_interval)
                throw std::runtime_error("checkpoint-interval must be positive");
        }
        else if (a == "--native-config")
            c.native_config = v;
        else if (a == "--native-event-retention") {
            if (v == "window") c.native_event_retention = pineforge::NativeEventRetention::Window;
            else if (v == "commands") c.native_event_retention = pineforge::NativeEventRetention::Commands;
            else if (v == "full") c.native_event_retention = pineforge::NativeEventRetention::Full;
            else throw std::runtime_error("native-event-retention must be window, commands or full");
        }
        else if (a == "--status-file") c.status_file = v;
        else if (a == "--trade-text") {
            if (v.empty()) throw std::runtime_error("trade-text path must not be empty");
            c.trade_text_path = v;
        }
        else if (a == "--control-dir") c.control_dir = v;
        else if (a == "--status-interval") c.status_interval = seconds_arg(v);
        else if (a == "--feed-connect-timeout") {
            try { c.feed_connect_timeout = unsigned_arg(v); }
            catch (const std::exception&) {
                throw std::runtime_error(a + " requires nonnegative integer seconds");
            }
        }
        else if (a == "--feed-idle-timeout") c.feed_idle_timeout = unsigned_arg(v);
        else if (a == "--feed-message-timeout") c.feed_message_timeout = unsigned_arg(v);
        else if (a == "--ledger-warn-free-fraction") c.ledger_warn_fraction = ledger_warn_free_fraction(v);
        else if (a == "--max-ledger-bytes") {
            c.max_ledger_bytes = unsigned_arg(v);
            if (c.max_ledger_bytes > static_cast<std::uint64_t>(INT64_MAX))
                throw std::runtime_error("ledger budget exceeds supported range");
        }
        else if (a == "--poll-ms") {
            auto n = unsigned_arg(v);
            if (n < 100 || n > 3600000)
                throw std::runtime_error("poll-ms out of range");
            c.poll_ms = static_cast<long>(n);
        } else
            throw std::runtime_error("unknown option: " + a);
    }
    if (c.strategy.empty() || c.warmup.empty() || c.ledger.empty())
        throw std::runtime_error("strategy, warmup and ledger are required");
    if (c.mode != "bars" && c.mode != "ticks")
        throw std::runtime_error("mode must be bars or ticks");
    if (!c.native_config.empty()) {
        if (!c.inputs.empty() || !c.overrides.empty() || !c.syminfo.empty())
            throw std::runtime_error("native-config refuses --input, --override and --syminfo");
    } else {
        if (c.explicit_flags.count("--native-event-retention"))
            throw std::runtime_error("native-event-retention requires --native-config");
        if (c.symbol.empty() || c.script_tf.empty())
            throw std::runtime_error("symbol and script-tf are required");
        validate_script_tf(c.script_tf);
        if (c.input_tf.empty()) c.input_tf = c.script_tf;
        namespace calendar = pineforge::native_calendar;
        const auto input = calendar::parse_timeframe(c.input_tf);
        const auto script = calendar::parse_timeframe(c.script_tf);
        const auto pairing = input && script ? calendar::compatibility(*input, *script) : calendar::TimeframeCompatibility{};
        // A finer input bar has to end by its chart bar's end. Groups of days don't end with the week,
        // and weeks don't end with the month.
        const bool finer_bars = c.mode == "bars" && calendar::pairing_aggregates(pairing) &&
            (pairing.pairing != calendar::TimeframePairing::CalendarToCalendar ||
             (input->unit() == calendar::TimeframeUnit::Day && input->count() == 1));
        if (pairing.pairing != calendar::TimeframePairing::Passthrough && !finer_bars)
            throw LedgerCannotGoOn("chart delivery refuses --input-tf " + c.input_tf + " with --script-tf " + c.script_tf +
                "; omit --input-tf or set it to " + c.script_tf + "; a ledger made with --input-tf 1 can't go on");
        if (finer_bars) c.finer_tf = c.input_tf;
        c.input_tf = c.script_tf;
        if (c.chart_timezone.empty())
            c.chart_timezone = "UTC";
    }
    if (!c.feed_url.empty() && seen.count("--feed"))
        throw std::runtime_error("choose feed or feed-url");
    if (c.feed_url.empty() && c.feed == "-") {
        if (!seen.count("--feed-idle-timeout")) c.feed_idle_timeout = 0;
        if (!seen.count("--feed-message-timeout")) c.feed_message_timeout = 0;
    }
    if (!c.feed_url.empty()) {
        if (!seen.count("--feed-idle-timeout")) c.feed_idle_timeout = 0;
        if (!seen.count("--feed-message-timeout")) c.feed_message_timeout = 0;
    }
    const auto validate_feed_timeout = [&](const char* flag, std::uint64_t seconds) {
        if (!c.feed_url.empty() && seconds > static_cast<std::uint64_t>(LONG_MAX) / 1000)
            throw std::runtime_error(std::string(flag) + " exceeds milliseconds range for network feeds");
        if (c.feed_url.empty() && c.feed != "-" && (!seconds || seconds > 300))
            throw std::runtime_error(std::string(flag) + " must be 1..300 seconds for file feeds");
    };
    validate_feed_timeout("--feed-idle-timeout", c.feed_idle_timeout);
    validate_feed_timeout("--feed-message-timeout", c.feed_message_timeout);
    if (!c.feed_url.empty())
        (void)feed_connect_timeout_ms(c.feed_connect_timeout, static_cast<long>(c.feed_message_timeout * 1000));
    const bool websocket = c.feed_url.rfind("ws://", 0) == 0 || c.feed_url.rfind("wss://", 0) == 0;
    if (!c.feed_url.empty() && !websocket && c.from_input)
        throw std::runtime_error("HTTP snapshots require from-input 0");
    if (!c.subscribe_path.empty() && !websocket)
        throw std::runtime_error("subscribe requires WebSocket feed-url");
    if (!c.max_attempts || c.max_attempts > 1000)
        throw std::runtime_error("max-attempts must be 1..1000");
    if (!c.allow_http && (c.webhook.rfind("http://", 0) == 0 ||
                          c.feed_url.rfind("http://", 0) == 0 || c.feed_url.rfind("ws://", 0) == 0))
        throw std::runtime_error("HTTP/WS requires --allow-insecure-http; use TLS otherwise");
    for (const auto* list : {&c.inputs, &c.overrides, &c.syminfo}) {
        std::set<std::string> keys;
        for (const auto &[k, v] : *list) {
            if (list == &c.syminfo && (k == "session_corrections" || k == "session_holidays"))
                continue;
            if (!keys.insert(k).second)
                throw std::runtime_error("duplicate strategy setting: " + k);
        }
    }
    auto ledger = fs::weakly_canonical(fs::absolute(c.ledger));
    if (!c.status_file.empty()) {
        const auto status = fs::weakly_canonical(fs::absolute(c.status_file));
        for (const auto& protected_path : {c.ledger, c.ledger + "-wal", c.ledger + "-shm", c.ledger + ".lock",
                c.ledger + ".state", c.strategy, c.warmup, c.feed == "-" ? std::string{} : c.feed, c.subscribe_path, c.routes_path,
                c.native_config, c.trade_text_path})
            if (!protected_path.empty() && status == fs::weakly_canonical(fs::absolute(protected_path)))
                throw std::runtime_error("status-file must not replace a ledger or input artifact");
    }
    for (const auto &src : {c.strategy, c.warmup, c.feed == "-" ? std::string{} : c.feed,
                            c.subscribe_path, c.routes_path, c.native_config})
        if (!src.empty()) {
            auto path = fs::weakly_canonical(fs::absolute(src));
            for (const auto &suffix : {"", "-wal", "-shm", ".lock", ".state"})
                if (path == fs::path(ledger.string() + suffix))
                    throw std::runtime_error("ledger/sidecar overlaps an input artifact");
        }
    validate_ledger_budget(!c.status_file.empty(), c.max_ledger_bytes, c.ledger_unbounded);
    if (!c.trade_text_path.empty()) {
        const auto target = fs::weakly_canonical(fs::absolute(c.trade_text_path));
        for (const auto& protected_path : {c.ledger, c.ledger + "-wal", c.ledger + "-shm", c.ledger + ".lock",
                c.ledger + ".state", c.strategy, c.warmup, c.feed == "-" ? std::string{} : c.feed, c.subscribe_path, c.routes_path,
                c.native_config, c.status_file})
            if (!protected_path.empty() && target == fs::weakly_canonical(fs::absolute(protected_path)))
                throw std::runtime_error("trade-text must not replace a ledger or input artifact");
        if (fs::exists(fs::symlink_status(fs::absolute(c.trade_text_path))))
            throw std::runtime_error("trade-text requires a new output path");
        // The companion is written after the stop is recorded, so a directory that cannot take
        // the file must fail here, before anything runs, not after the exit summary is lost.
        std::error_code directory_error;
        const auto directory = fs::absolute(c.trade_text_path).parent_path();
        if (!fs::is_directory(directory, directory_error) || ::access(directory.c_str(), W_OK | X_OK) != 0)
            throw std::runtime_error("trade-text parent directory must exist and be writable");
    }
    if (!c.memory_limit) {
        if (const char* value = std::getenv("PINEFORGE_MEMORY_LIMIT_BYTES"))
            c.memory_limit = memory_bytes(value);
    }
    if (!seen.count("--process-memory-limit")) {
        if (const char* value = std::getenv("PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES"))
            set_process_limit(c, "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES", value);
    }
    if (c.counts_memory()) require_countable(c);
    return c;
}
std::string read_file(const std::string &path, std::size_t limit) {
    std::string out;
    read_pieces(path, limit, [&](std::string_view piece) { out.append(piece); });
    return out;
}
bool line(std::istream &in, std::string &out) {
    out.clear();
    char c;
    while (in.get(c)) {
        if (c == '\n')
            return true;
        out += c;
        if (out.size() > MAX_FRAME)
            throw std::runtime_error("input line exceeds 1 MiB");
    }
    if (in.bad())
        throw std::runtime_error("feed read failed");
    return !out.empty();
}
bool blank(const std::string &s) { return s.find_first_not_of(" \t\r\n") == std::string::npos; }

class OutputSeriesLimitScope {
    decltype(&pf_output_series_limit_set_checked) setter_ = nullptr;
    decltype(&pf_output_series_limit_failure) failure_ = nullptr;
public:
    OutputSeriesLimitScope(void* library, const std::optional<std::int64_t>& maximum) {
        const std::int64_t* requested = maximum && *maximum != 0 ? &*maximum : nullptr;
        setter_ = reinterpret_cast<decltype(setter_)>(
            dlsym(library, "pf_output_series_limit_set_checked"));
        failure_ = reinterpret_cast<decltype(failure_)>(
            dlsym(library, "pf_output_series_limit_failure"));
        if (!setter_ && !failure_ && !requested) return;
        if (!setter_ || !failure_)
            throw std::runtime_error("strategy lacks the output series limit API; rebuild");
        char error[512]{};
        if (setter_(requested, error, sizeof(error)) != PF_SETTINGS_OK)
            throw std::runtime_error(std::string("output series limit refused: ") + error);
    }
    ~OutputSeriesLimitScope() {
        if (setter_) setter_(nullptr, nullptr, 0);
    }
    std::string creation_failure(std::string text) const {
        std::int64_t maximum = 0;
        if (failure_ && failure_(&maximum) == 1)
            text += "; outputs_limit {\"max\":" + std::to_string(maximum)
                + ",\"reason\":\"too_many_series\"}";
        return text;
    }
};

// One end of ListEnds. The strategy takes it when it is made.
class ListEndScope {
    decltype(&pf_map_pairs_limit_set_checked) setter_;
public:
    ListEndScope(void* library, const char* setter, const char* option,
                 const std::optional<std::int64_t>& end)
        : setter_(pineforge::runner::lookup<decltype(setter_)>(library, setter)) {
        if (!setter_ && end)
            throw std::runtime_error(std::string(option) + ": the strategy lacks " + setter + "; rebuild");
        char error[512]{};
        if (setter_ && setter_(end ? &*end : nullptr, error, sizeof(error)) != PF_SETTINGS_OK)
            throw std::runtime_error(std::string(option) + " refused: " + error);
    }
    ListEndScope(const ListEndScope&) = delete;
    ListEndScope& operator=(const ListEndScope&) = delete;
    ~ListEndScope() {
        if (setter_) setter_(nullptr, nullptr, 0);
    }
};

class Strategy {
    void *library_ = nullptr;
    decltype(&strategy_stream_begin) begin_ = nullptr;
    decltype(&strategy_configure_native_v1) configure_native_ = nullptr;
    decltype(&strategy_set_input_checked) set_input_checked_ = nullptr;
    decltype(&strategy_set_override_checked) set_override_checked_ = nullptr;
    decltype(&strategy_get_effective_settings) settings_receipt_ = nullptr;
    decltype(&strategy_capabilities_receipt) capabilities_receipt_ = nullptr;
    decltype(&strategy_capabilities_receipt) confirmed_bar_receipt_ = nullptr;
    decltype(&strategy_capabilities_receipt) requested_periods_receipt_ = nullptr;
    decltype(&strategy_get_last_error_code) error_code_ = nullptr;
    template <class T> T symbol(const char *name) {
        auto p = pineforge::runner::lookup<T>(library_, name);
        if (!p)
            throw std::runtime_error(std::string("compiled strategy lacks native ABI symbol: ") +
                                     name);
        return p;
    }
    template <class T> T optional_symbol(const char *name) {
        return pineforge::runner::lookup<T>(library_, name);
    }
    void release() {
        free_engine();
        if (library_)
            dlclose(library_);
        library_ = nullptr;
    }
    bool out_of_memory() const {
        const char* code = error_code_ ? error_code_(state) : nullptr;
        return code && std::strcmp(code, "out_of_memory") == 0;
    }

  public:
    pf_strategy_t state = nullptr;
    decltype(&strategy_free) free = nullptr;
    decltype(&strategy_get_last_error) error = nullptr;
    decltype(&strategy_stream_push_tick) tick = nullptr;
    decltype(&strategy_stream_push_calculation) calculation = nullptr;  // set for a script that wants one a trade
    decltype(&strategy_stream_push_bar) bar = nullptr;
    decltype(&strategy_stream_advance_time) advance = nullptr;
    decltype(&strategy_stream_end) end = nullptr;
    decltype(&strategy_stream_order_actions_len) count = nullptr;
    decltype(&strategy_stream_order_action_get) get = nullptr;
    decltype(&strategy_stream_order_actions_clear) clear = nullptr;
    decltype(&strategy_stream_state_hash) hash = nullptr;
    decltype(&strategy_write_run_warnings_v1) warnings = nullptr;  // an old library has none
    decltype(&strategy_stream_fill_report) fill_report = nullptr;
    decltype(&strategy_initial_capital) initial_capital = nullptr;
    decltype(&report_free) free_report = nullptr;
    decltype(&strategy_script_bars_processed) script_bars_processed = nullptr;
    int contract = 1;
    bool has_configure_native = false;
    bool has_current_engine_layout = false;
    Strategy() = default;
    ~Strategy() { release(); }
    Strategy(const Strategy &) = delete;
    Strategy &operator=(const Strategy &) = delete;
    // The library stays: a failure on its way can still need its code.
    void free_engine() {
        if (state && free)
            free(state);
        state = nullptr;
    }
    void check(int rc) {
        if (rc != 0) {
            const char *e = error ? error(state) : nullptr;
            const auto text = std::string("native stream refused: ") + (e ? e : "unknown error");
            if (memory_limited && out_of_memory()) throw OutOfMemory(text);
            throw std::runtime_error(text);
        }
    }
    // The engine answers 0 when it could not read its state. Where memory ran
    // out that is no hash, and it must not reach the ledger.
    std::uint64_t state_hash() {
        const auto value = hash(state);
        if (!value && memory_limited && out_of_memory())
            throw OutOfMemory("native state hash could not be read");
        return value;
    }
    // Divides these bytes among the engine's stores, or the smallest total where they are too few.
    void limit_stores(std::uint64_t bytes) {
        const auto set = symbol<decltype(&strategy_set_cache_policy_v1)>(
            "strategy_set_cache_policy_v1");
        const pf_cache_policy_entry_v1 entry{PF_CACHE_KIND_TOTAL_MEMORY, 0, bytes};
        const pf_cache_policy_v1 policy{sizeof(policy), 1, 1, &entry, {}};
        if (set(state, &policy) != 0) {
            const auto args = optional_symbol<decltype(&strategy_get_last_error_args)>(
                "strategy_get_last_error_args");
            const char* reason = args ? args(state) : error(state);
            if (const auto least = smallest_total(bytes, reason)) return limit_stores(least);
            throw std::runtime_error(std::string("memory limit rejected: ") + (reason ? reason : "unsupported"));
        }
    }
    // What the engine needs for a stream that starts from so many bars. Ask
    // with the settings of the run and before it begins.
    std::optional<pf_memory_plan_v1> memory_plan(const Config& c, std::int64_t bars) {
        const auto ask = optional_symbol<decltype(&strategy_memory_plan_v1)>("strategy_memory_plan_v1");
        if (!ask) return std::nullopt;
        pf_memory_plan_input_v1 input{};
        input.struct_size = sizeof(input);
        input.version = 1;
        input.chart_bars = bars;
        input.input_tf = c.input_tf.c_str();
        input.script_tf = c.script_tf.c_str();
        pf_memory_plan_v1 plan{};
        plan.struct_size = sizeof(plan);
        plan.version = 1;
        if (ask(state, &input, &plan) != 0)
            throw std::runtime_error("the engine could not count its memory");
        return plan;
    }
    void load(const std::string &path, const std::optional<std::int64_t>& maximum,
              const ListEnds& ends, const std::optional<std::uint64_t>& memory_limit) {
        library_ = dlopen(fs::absolute(path).c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!library_)
            throw std::runtime_error(std::string("cannot load compiled strategy library: ") + dlerror());
        try {
            auto abi = symbol<decltype(&pf_abi_version)>("pf_abi_version");
            if (abi() != PF_ABI_VERSION)
                throw std::runtime_error("strategy ABI mismatch");
            if (symbol<decltype(&strategy_stream_api_version)>("strategy_stream_api_version")() !=
                1)
                throw std::runtime_error("native stream extension version mismatch");
            auto engine_layout = optional_symbol<decltype(&strategy_stream_engine_layout_version)>(
                "strategy_stream_engine_layout_version");
            const auto declared_layout = engine_layout ? engine_layout() : 0u;
            // A nonzero declaration promises a concrete BacktestEngine
            // layout. Refuse stale promises before creating a strategy or
            // reading a handle under the runner's compiled C++ layout.
            if (declared_layout != 0u && declared_layout != PF_STREAM_ENGINE_LAYOUT_VERSION)
                throw std::runtime_error(
                    "strategy engine layout mismatch: module=" + std::to_string(declared_layout)
                    + " runtime=" + std::to_string(PF_STREAM_ENGINE_LAYOUT_VERSION));
            has_current_engine_layout = declared_layout == PF_STREAM_ENGINE_LAYOUT_VERSION;
            free = symbol<decltype(&strategy_free)>("strategy_free");
            error = symbol<decltype(error)>("strategy_get_last_error");
            error_code_ = optional_symbol<decltype(error_code_)>("strategy_get_last_error_code");
            tick = symbol<decltype(tick)>("strategy_stream_push_tick");
            bar = symbol<decltype(bar)>("strategy_stream_push_bar");
            advance = symbol<decltype(advance)>("strategy_stream_advance_time");
            end = optional_symbol<decltype(end)>("strategy_stream_end");
            count = symbol<decltype(count)>("strategy_stream_order_actions_len");
            get = symbol<decltype(get)>("strategy_stream_order_action_get");
            clear = symbol<decltype(clear)>("strategy_stream_order_actions_clear");
            hash = symbol<decltype(hash)>("strategy_stream_state_hash");
            warnings = optional_symbol<decltype(warnings)>("strategy_write_run_warnings_v1");
            fill_report = symbol<decltype(fill_report)>("strategy_stream_fill_report");
            initial_capital = optional_symbol<decltype(initial_capital)>("strategy_initial_capital");
            free_report = optional_symbol<decltype(free_report)>("report_free");
            if (!free_report)
                free_report = symbol<decltype(free_report)>("strategy_native_report_free_v1");
            script_bars_processed =
                optional_symbol<decltype(script_bars_processed)>("strategy_script_bars_processed");
            begin_ = symbol<decltype(&strategy_stream_begin)>("strategy_stream_begin");
            auto capabilities_version = optional_symbol<decltype(&strategy_capabilities_api_version)>(
                "strategy_capabilities_api_version");
            if (capabilities_version) {
                if (capabilities_version() != PF_CAPABILITIES_API_VERSION)
                    throw std::runtime_error("capabilities extension version mismatch");
                capabilities_receipt_ = symbol<decltype(capabilities_receipt_)>(
                    "strategy_capabilities_receipt");
                auto confirmed_version = optional_symbol<decltype(&strategy_capabilities_api_version)>(
                    "strategy_confirmed_bar_api_version");
                if (confirmed_version) {
                    if (confirmed_version() == 1u)
                        confirmed_bar_receipt_ = symbol<decltype(confirmed_bar_receipt_)>(
                            "strategy_confirmed_bar_receipt");
                } else if (optional_symbol<decltype(confirmed_bar_receipt_)>("strategy_confirmed_bar_receipt")) {
                    throw std::runtime_error("confirmed-bar capabilities extension lacks version");
                }
                // Only a library that leaves a request's period to the run has this one.
                auto periods_version = optional_symbol<decltype(&strategy_capabilities_api_version)>(
                    "strategy_requested_periods_api_version");
                if (confirmed_bar_receipt_ && periods_version && periods_version() == 1u)
                    requested_periods_receipt_ = symbol<decltype(requested_periods_receipt_)>(
                        "strategy_requested_periods_receipt");
            } else {
                std::cerr << "pineforge-live: warning: compiled strategy lacks execution capabilities; "
                             "close-only eligibility cannot be proved (legacy behavior retained)\n";
            }
            OutputSeriesLimitScope series_limit(library_, maximum);
            const ListEndScope arrays(library_, "pf_array_elements_limit_set_checked",
                                      "--limit-array-elements", ends.array);
            const ListEndScope matrices(library_, "pf_matrix_elements_limit_set_checked",
                                        "--limit-matrix-elements", ends.matrix);
            const ListEndScope maps(library_, "pf_map_pairs_limit_set_checked",
                                    "--limit-map-pairs", ends.map);
            auto settings_version = optional_symbol<decltype(&strategy_settings_api_version)>(
                "strategy_settings_api_version");
            if (settings_version) {
                if (settings_version() != PF_SETTINGS_API_VERSION)
                    throw std::runtime_error("settings extension version mismatch");
                set_input_checked_ = symbol<decltype(set_input_checked_)>("strategy_set_input_checked");
                set_override_checked_ = symbol<decltype(set_override_checked_)>("strategy_set_override_checked");
                settings_receipt_ = symbol<decltype(settings_receipt_)>("strategy_get_effective_settings");
                char message[512]{};
                auto create = symbol<decltype(&strategy_create_checked)>("strategy_create_checked");
                if (create(nullptr, &state, message, sizeof(message)) != PF_SETTINGS_OK)
                    throw std::runtime_error(series_limit.creation_failure(std::string("strategy creation failed: ") + message));
            } else {
                std::cerr << "pineforge-live: warning: compiled strategy lacks checked settings; "
                             "legacy settings may be ignored or defaulted\n";
                state = symbol<decltype(&strategy_create)>("strategy_create")(nullptr);
            }
            if (!state)
                throw std::runtime_error(series_limit.creation_failure("strategy creation failed"));
            if (memory_limit) limit_stores(*memory_limit);
            auto contract_fn = optional_symbol<decltype(&strategy_execution_contract)>(
                "strategy_execution_contract");
            contract = 1;
            if (contract_fn) {
                contract = contract_fn(state);
                if (contract != 1 && contract != 2)
                    throw std::runtime_error("unknown strategy execution contract");
            }
            configure_native_ = optional_symbol<decltype(&strategy_configure_native_v1)>(
                "strategy_configure_native_v1");
            has_configure_native = configure_native_ != nullptr;
        } catch (...) {
            release();
            throw;
        }
    }
    std::string effective_settings() const {
        if (!settings_receipt_)
            return {};
        char message[512]{};
        std::size_t required = 0;
        if (settings_receipt_(state, nullptr, 0, &required, message, sizeof(message)) !=
                PF_SETTINGS_BUFFER_TOO_SMALL || required == 0 || required > MAX_FRAME)
            throw std::runtime_error(std::string("settings receipt refused: ") + message);
        std::vector<char> receipt(required);
        if (settings_receipt_(state, receipt.data(), receipt.size(), &required, message,
                              sizeof(message)) != PF_SETTINGS_OK)
            throw std::runtime_error(std::string("settings receipt refused: ") + message);
        std::string document(receipt.data());
        parse_json(document);
        return document;
    }
    std::string capabilities(bool confirmed = false) const {
        return receipt_text(confirmed ? confirmed_bar_receipt_ : capabilities_receipt_);
    }
    bool tells_requested_periods() const { return requested_periods_receipt_ != nullptr; }
    std::string requested_periods() const { return receipt_text(requested_periods_receipt_); }
    std::string receipt_text(decltype(&strategy_capabilities_receipt) receipt_function) const {
        if (!receipt_function)
            return {};
        char message[512]{};
        std::size_t required = 0;
        if (receipt_function(state, nullptr, 0, &required, message, sizeof(message)) !=
                PF_SETTINGS_BUFFER_TOO_SMALL || required == 0 || required > MAX_FRAME)
            throw std::runtime_error(std::string("capabilities receipt refused: ") + message);
        std::vector<char> receipt(required);
        const auto capacity = receipt.size();
        if (receipt_function(state, receipt.data(), capacity, &required, message,
                                  sizeof(message)) != PF_SETTINGS_OK || required != capacity ||
                receipt.back() != '\0' || std::strlen(receipt.data()) + 1 != capacity)
            throw std::runtime_error(std::string("capabilities receipt refused: ") + message);
        return std::string(receipt.data(), capacity - 1);
    }
    void require_contract(const Config &c) const {
        if (c.native.present) {
            if (contract != 2)
                throw std::runtime_error("native-config requires NativeMarketV1");
            if (!has_configure_native)
                throw std::runtime_error(
                    "compiled strategy lacks native ABI symbol: strategy_configure_native_v1");
        }
    }
    void configure(const Config &c) {
        if (c.native.present) {
            pf_native_run_spec_v1 spec{};
            spec.struct_size = sizeof(spec);
            spec.session_key = c.native.session_key.c_str();
            spec.run_number = c.native.run_number;
            spec.input_tf = c.native.input_tf.c_str();
            spec.script_tf = c.native.script_tf.c_str();
            spec.ticker = c.native.ticker.c_str();
            spec.tickerid = c.native.tickerid.c_str();
            spec.type = c.native.type.c_str();
            spec.currency = c.native.currency.c_str();
            spec.basecurrency = c.native.basecurrency.c_str();
            spec.description = c.native.description.c_str();
            spec.country = c.native.country.c_str();
            std::vector<pf_session_correction_v1> corrections;
            for (const auto& [date, session] : c.native.session_corrections)
                corrections.push_back({date, session.c_str()});
            spec.session_corrections = corrections.data();
            spec.session_correction_count = corrections.size();
            spec.session_holidays = c.native.session_holidays.data();
            spec.session_holiday_count = c.native.session_holidays.size();
            spec.volumetype = c.native.volumetype.c_str();
            spec.timezone = c.native.timezone.c_str();
            spec.session = c.native.session.c_str();
            spec.chart_timezone = c.native.chart_timezone.c_str();
            spec.initial_capital = c.native.initial_capital;
            spec.point_value = c.native.point_value;
            spec.account_fx = c.native.account_fx;
            spec.price_tick = c.native.price_tick;
            spec.slippage_ticks = c.native.slippage_ticks;
            spec.fee_kind = c.native.fee_kind;
            spec.fee_value = c.native.fee_value;
            spec.optional_mask = c.native.optional_mask;
            spec.close_execution = c.native.close_execution;
            spec.allowed_open_directions = c.native.allowed_open_directions;
            spec.quantity_grid = c.native.quantity_grid;
            spec.max_abs_units = c.native.max_abs_units;
            spec.initial_margin_fraction = c.native.initial_margin_fraction;
            spec.max_open_lots = c.native.max_open_lots;
            spec.limit_fill_penetration_ticks = c.native_limit_fill_penetration_ticks;
            if (configure_native_(state, &spec) != 0) {
                const char *e = error(state);
                throw std::runtime_error(std::string("native configure refused: ") +
                                         (e ? e : "unknown error"));
            }
            return;
        }
        auto set_input = symbol<decltype(&strategy_set_input)>("strategy_set_input");
        auto set_override = symbol<decltype(&strategy_set_override)>("strategy_set_override");
        for (const auto &[key, value] : c.inputs) {
            if (set_input_checked_) {
                char message[512]{};
                if (set_input_checked_(state, key.c_str(), value.c_str(), message,
                                       sizeof(message)) != PF_SETTINGS_OK)
                    throw std::runtime_error("input '" + key + "' refused: " + message);
            } else {
                set_input(state, key.c_str(), value.c_str());
            }
        }
        for (const auto &[key, value] : c.overrides) {
            // A library that doesn't list this one among its settings leaves it to the engine.
            if (key == "backtest_fill_limits_assumption" && !lists_override(effective_settings(), key)) {
                symbol<decltype(&strategy_set_syminfo_metadata)>("strategy_set_syminfo_metadata")(
                    state, key.c_str(), parse_limit_fill_penetration_assumption(value));
                continue;
            }
            if (set_override_checked_) {
                char message[512]{};
                if (set_override_checked_(state, key.c_str(), value.c_str(), message,
                                          sizeof(message)) != PF_SETTINGS_OK)
                    throw std::runtime_error("override '" + key + "' refused: " + message);
            } else {
                set_override(state, key.c_str(), value.c_str());
            }
        }
        // The runner needs a clock even when the caller supplied no symbol hours or zone.
        if (c.explicit_flags.count("--timezone"))
            symbol<decltype(&strategy_set_syminfo_timezone)>("strategy_set_syminfo_timezone")(
                state, c.timezone.c_str());
        symbol<decltype(&strategy_set_chart_timezone)>("strategy_set_chart_timezone")(
            state, c.chart_timezone.c_str());
        if (c.explicit_flags.count("--session"))
            symbol<decltype(&strategy_set_syminfo_session)>("strategy_set_syminfo_session")(
                state, c.session.c_str());
        auto set_string =
            symbol<decltype(&strategy_set_syminfo_string)>("strategy_set_syminfo_string");
        if (set_string(state, "tickerid", c.symbol.c_str()) != 0)
            throw std::runtime_error("strategy rejected tickerid");
        // The chart's ID can carry data settings around its symbol.
        const auto ticker = pineforge::source::ticker_id_ticker(c.symbol);
        if (set_string(state, "ticker", ticker.c_str()) != 0)
            throw std::runtime_error("strategy rejected ticker");
        const auto set_number = [&](const std::string& key, double value) {
            symbol<decltype(&strategy_set_syminfo_metadata)>("strategy_set_syminfo_metadata")(
                state, key.c_str(), value);
        };
        for (const auto &[key, value] : c.syminfo) {
            if (pineforge::detail::symbol_text(key).first) {
                if (set_string(state, key.c_str(), value.c_str()) != 0)
                    throw std::runtime_error("strategy rejected --syminfo " + key);
            } else if (key == "session_corrections") {
                auto add = symbol<decltype(&strategy_add_syminfo_session_correction)>(
                    "strategy_add_syminfo_session_correction");
                const auto date = pineforge::parse_session_date(std::string_view(value).substr(0, 8));
                if (!date || value.size() < 9 || value[8] != '=' || add(state, date, value.c_str() + 9))
                    throw std::runtime_error("session_corrections requires yyyymmdd=session");
            } else if (key == "session_holidays") {
                auto add = symbol<decltype(&strategy_add_syminfo_session_holiday)>(
                    "strategy_add_syminfo_session_holiday");
                if (add(state, pineforge::parse_session_date(value)))
                    throw std::runtime_error("session_holidays requires yyyymmdd");
            } else if (key == "currency_rates") {
                const auto pairs = pineforge::runner::currency_pairs(parse_json(value));
                auto set = symbol<decltype(&strategy_set_currency_rate_series)>(
                    "strategy_set_currency_rate_series");
                for (const auto& pair : pairs)
                    if (set(state, pair.from.c_str(), pair.to.c_str(), pair.times.data(),
                            pair.rates.data(), static_cast<std::int64_t>(pair.times.size())))
                        throw std::runtime_error("strategy rejected the currency_rates from " + pair.from +
                                                 " to " + pair.to + ": a pair has two different currency codes, "
                                                 "rising times and positive rates");
            } else if (key == "variable_tick_size") {
                // A tick, then pairs of a price and the tick from that price on.
                std::vector<double> prices, ticks;
                std::istringstream numbers(value);
                for (double number; numbers >> number;)
                    (ticks.size() > prices.size() ? prices : ticks).push_back(number);
                if (!numbers.eof() || prices.empty() || ticks.size() != prices.size() + 1 ||
                    symbol<decltype(&strategy_set_syminfo_tick_table)>("strategy_set_syminfo_tick_table")(
                        state, prices.data(), ticks.data(), static_cast<int>(prices.size())) != 0)
                    throw std::runtime_error("variable_tick_size requires a tick, then prices and ticks in turn");
            } else if (const auto range = symbol_number(key)) {
                double v = parse_json(value).real();
                if (*range == SymbolNumber::Positive && v <= 0)
                    throw std::runtime_error("symbol " + key + " must be positive");
                if (*range == SymbolNumber::NotNegative && v < 0)
                    throw std::runtime_error("symbol margins must be nonnegative");
                if (*range == SymbolNumber::Switch && v != 0 && v != 1)
                    throw std::runtime_error(key + " is 0 or 1");
                if (key == "mintick")
                    symbol<decltype(&strategy_set_syminfo_mintick)>("strategy_set_syminfo_mintick")(
                        state, v);
                else if (key == "pointvalue")
                    symbol<decltype(&strategy_set_syminfo_pointvalue)>(
                        "strategy_set_syminfo_pointvalue")(state, v);
                else
                    set_number(key, v);
            } else {
                // Only the script knows whether it reads this field as a text or as a number.
                std::optional<double> number;
                try {
                    number = parse_json(value).real();
                } catch (const std::exception&) {}
                if (number) set_number(key, *number);
                if (set_string(state, key.c_str(), value.c_str()) != 0 && !number) {
                    const char* why = error(state);
                    throw std::runtime_error("strategy rejected --syminfo " + key + (why && *why ? ": " : "")
                                             + (why ? why : ""));
                }
                std::cerr << "pineforge-live: notice: --syminfo " << key << " is no field that this runner knows; "
                             "the strategy gets it as written\n";
            }
        }
    }
    void calculate_on_each_trade() {
        calculation = symbol<decltype(calculation)>("strategy_stream_push_calculation");
    }
    void begin(const Config &c, const std::vector<pf_bar_t> &warmup) {
        check(begin_(state, warmup.data(), static_cast<int>(warmup.size()), c.input_tf.c_str(),
                     c.script_tf.c_str()));
        clear(state);
    }
};

// `here` is what helps a run to go on, most often with its ledger. Behind the replay of a recorded input it would not.
struct InputGap : std::runtime_error {
    std::string here;
    bool another_run;
    explicit InputGap(const std::string& text, std::string help = {}, bool another = false)
        : std::runtime_error(text), here(std::move(help)), another_run(another) {}
};
struct FinalLedgerError : LedgerCannotGoOn { using LedgerCannotGoOn::LedgerCannotGoOn; };
// Every run asks the market's calendar where a bar opens and where it ends,
// whoever wrote the strategy.
pineforge::native_calendar::NativeInterval interval_at(const Config& config,
        const pineforge::native_calendar::Timeframe& clock, std::int64_t timestamp) {
    namespace calendar = pineforge::native_calendar;
    // A bar of days can have the usual opening of a date with hours of its own.
    const auto opens = calendar::named_opening(*config.input_calendar, *config.input_clock, timestamp,
                                               config.input_calendar_memo);
    const auto interval = calendar::interval_containing(*config.input_calendar, clock, opens,
                                                        config.input_calendar_memo);
    if (!interval)
        throw std::runtime_error("input bar is outside the configured calendar");
    return *interval;
}
std::int64_t input_close(const Config& config, std::int64_t timestamp) {
    const auto slot = interval_at(config, *config.input_clock, timestamp);
    if (slot.last_traded_close_ms > slot.eligible_open_ms) return slot.last_traded_close_ms;
    // Hours that name no days leave out the weekend. A bar there ends as on any other day.
    const auto any_day = pineforge::native_calendar::interval_containing(
        config.input_calendar->without_day_mask(), *config.input_clock, timestamp);
    return any_day ? any_day->last_traded_close_ms : slot.last_traded_close_ms;
}
// Trading on a listed day off belongs to the next day that trades, also when that one opens a bar of
// several dates. The chart bar of both, when the finer input bar at `timestamp` lies on that day off.
std::optional<pineforge::native_calendar::PeriodBounds> early_bar(const Config& config, std::int64_t timestamp) {
    namespace calendar = pineforge::native_calendar;
    if (!calendar::joins_dates(*config.input_clock, *config.chart_clock)) return std::nullopt;
    const auto holding = [&](std::int64_t at) {
        return calendar::early_period(*config.input_calendar, config.input_symbol, *config.chart_clock, at,
                                      config.input_calendar_memo, calendar::fixed_bucket_ms(*config.input_clock));
    };
    const auto bar = holding(timestamp);
    // A closing print lies behind the trading that it ends.
    return bar || !config.closing_prints ? bar : holding(timestamp - 1);
}
// Where the chart bar that holds a finer input bar opens by the usual hours: its first traded instant.
std::int64_t chart_open(const Config& config, std::int64_t timestamp) {
    if (const auto early = early_bar(config, timestamp)) timestamp = early->next_open_ms - 1;
    return interval_at(config, *config.chart_clock, timestamp).eligible_open_ms;
}
// Trading on a listed day off counts for the next date that trades. That can be a weekend day, which its
// bars alone show. Whether the one at `timestamp` is such a bar, behind one at `begun` on the day off.
bool behind_day_off(const Config& config, std::int64_t begun, std::int64_t timestamp) {
    using Days = pineforge::internal::TradingCalendarScope;
    if (!pineforge::native_calendar::joins_dates(*config.input_clock, *config.chart_clock)) return false;
    pineforge::internal::EarlyOpenings openings;
    openings.unit = pineforge::calendar_period_for(config.input_clock->literal());
    Days::note_early_opening(begun, config.input_symbol, openings);
    return Days::name_shown_date(timestamp, config.input_symbol, openings, false);
}
// Whether the finer input bar at `timestamp` goes on in the chart bar that began with the one at `begun`.
// `before` is the one before it. On a daily chart the day off and such a weekend day are one bar. A bar of
// several dates has begun with the day off by then and goes on.
bool same_chart_bar(const Config& config, std::int64_t begun, std::int64_t before, std::int64_t timestamp) {
    if (pineforge::native_calendar::single_days(*config.chart_clock) && behind_day_off(config, begun, before))
        begun = before;
    return behind_day_off(config, begun, timestamp) || chart_open(config, begun) == chart_open(config, timestamp);
}
// The label of the chart bar that begins with the finer input bar at `timestamp`. A bar of days, weeks
// or months carries the opening of its first day that trades, by the listed days too.
std::int64_t chart_label(const Config& config, std::int64_t timestamp) {
    if (const auto early = early_bar(config, timestamp)) return early->open_ms;
    using Days = pineforge::internal::TradingCalendarScope;
    const auto slot = interval_at(config, *config.chart_clock, timestamp);
    if (config.chart_clock->is_fixed()) return slot.eligible_open_ms;
    const auto& symbol = config.input_symbol;
    pineforge::internal::EarlyOpenings openings;
    openings.unit = pineforge::calendar_period_for(config.input_clock->literal());
    openings.width_ms = pineforge::native_calendar::fixed_bucket_ms(*config.input_clock);
    Days::note_early_opening(timestamp, symbol, openings);
    const Days days(nullptr, nullptr, &symbol, &openings);
    return Days::first_traded_open(slot.eligible_open_ms, slot.next_period_open_ms, symbol.timezone,
                                   symbol.session);
}
// Whether another input bar can come in the chart bar of the one at `timestamp`, by the usual hours,
// the `listed` days and, if it was said, the time before which nothing traded. Where trading on a
// weekend or on a listed day off ends, only that time tells.
bool chart_bar_goes_on(const Config& config, const pineforge::SymInfo& listed, std::int64_t timestamp,
                       std::int64_t quiet = pineforge::native_calendar::kNothingSaid) {
    namespace calendar = pineforge::native_calendar;
    const auto slot = interval_at(config, *config.input_clock, timestamp);
    const auto opens = chart_open(config, timestamp);
    // Behind a day off the bars of the next trading day still come.
    const bool early = early_bar(config, timestamp).has_value();
    if (early && quiet <= opens) return true;
    if (config.closing_prints) {
        // A closing print ends its chart bar. Until it comes, or a time behind the close is said,
        // the bar waits for it.
        const auto ends = [&](std::int64_t at) {
            return calendar::trading_ends_at(*config.input_calendar, listed, at, config.input_calendar_memo);
        };
        if (!early && ends(timestamp)) return false;
        const auto close = early ? interval_at(config, *config.chart_clock, opens).last_traded_close_ms
                                 : slot.next_period_open_ms;
        if (quiet <= close && ends(close) && chart_open(config, close) == opens) return true;
    }
    if (!early && calendar::closed_until(*config.input_calendar, listed, slot.eligible_open_ms, timestamp, timestamp,
                                         config.input_calendar_memo)) {
        const auto last = quiet == calendar::kNothingSaid ? std::nullopt : calendar::interval_containing(
            config.input_calendar->without_day_mask(), *config.input_clock, quiet - 1);
        return !last || chart_open(config, last->next_input_open_ms) == opens;
    }
    auto due = slot.next_input_open_ms;
    while (chart_open(config, due) == opens) {
        const auto next = calendar::next_open_with_bars(*config.input_calendar, listed, *config.input_clock, due,
                                                        timestamp, due + 1, config.input_calendar_memo, quiet);
        if (next == due) return true;
        due = next;
    }
    // The next required bar may be in a later period. A bar on a day
    // omitted by the default week can still belong to this one.
    if (!calendar::joins_days(*config.input_clock, *config.chart_clock)) return false;
    const auto last = calendar::interval_containing(config.input_calendar->without_day_mask(),
        *config.input_clock, quiet == calendar::kNothingSaid ? timestamp : quiet - 1);
    if (!last) return false;
    const auto possible = last->next_input_open_ms;
    return calendar::follows_on_any_day(*config.input_calendar, *config.input_clock, timestamp, possible,
                                        config.input_calendar_memo, quiet) && chart_open(config, possible) == opens;
}
// The same for the chart bar `part`, whose last input bar so far is the one at `last`.
bool part_goes_on(const Config& config, const pineforge::SymInfo& listed, const pf_bar_t& part, std::int64_t last,
                  std::int64_t quiet = pineforge::native_calendar::kNothingSaid) {
    // One of several dates that began with a day off ends with its week or month, not with such a weekend day.
    const bool begins_early = pineforge::native_calendar::joins_days(*config.input_clock, *config.chart_clock)
        && behind_day_off(config, part.timestamp, last);
    return chart_bar_goes_on(config, listed, begins_early ? part.timestamp : last, quiet);
}
// Gives the input bars in `part` to the strategy as one chart bar.
template <class Give>
void hand_over(const Config& config, std::optional<pf_bar_t>& part, const Give& give) {
    auto whole = *part;
    whole.timestamp = chart_label(config, whole.timestamp);
    part.reset();
    give(whole);
}
// Cuts chart bars out of finer input bars. The strategy gets a chart bar with the last input bar
// that is due in it, or else, and where it `waits`, with the first one of the next chart bar. The input
// bar before this one was at `before`.
template <class Waits, class Give>
void gather(const Config& config, const pineforge::SymInfo& listed, std::optional<pf_bar_t>& part,
            std::int64_t before, const pf_bar_t& bar, const Waits& waits, const Give& give) {
    if (part && !same_chart_bar(config, part->timestamp, before, bar.timestamp)) hand_over(config, part, give);
    if (part) {
        part->high = std::max(part->high, bar.high);
        part->low = std::min(part->low, bar.low);
        part->close = bar.close;
        part->volume += bar.volume;
    } else {
        part = bar;
    }
    if (!part_goes_on(config, listed, *part, bar.timestamp) && !waits()) hand_over(config, part, give);
}
// A market that publishes no volume sends null, or leaves the field out.
double volume_of(const Json &event, const char *field) {
    const auto *volume = event.find(field);
    return volume && volume->kind != Json::Kind::Null ? volume->real()
                                                      : std::numeric_limits<double>::quiet_NaN();
}
// The strategy doesn't see an input bar that came too late for its chart bar, and a backtest has it in
// that one. So the runner names the first.
void name_late_bar(const Config& config, std::int64_t opens) {
    static bool named = false;
    if (named) return;
    named = true;
    std::tm local{};
    pineforge::decompose_ms_local(opens, config.input_symbol.timezone, local);
    const char* const setting = config.native.present ? "closing_prints in the native config"
                                                     : "--syminfo closing_prints=1";
    std::cerr << "pineforge-live: notice: the bar of " << std::put_time(&local, "%Y-%m-%d %H:%M") << " ("
              << config.input_symbol.timezone << ") came when its chart bar had gone to the strategy, at the end of "
                 "the hours that session_corrections gives this date, so it is in none. If it is the closing print, "
                 "set " << setting << ". That is another run, so " << kBeginAnew << '\n';
}
// Says each warning of the engine once on the screen, as soon as the run has it. A backtest has them in its report.
class EngineWarnings {
    // The engine's text without the lists in it: one can have a row for each bar of the history.
    struct Text {
        std::string rest;
        std::uint64_t size = 0;  // of the whole text
        int lists = 0;
        bool quoted = false, escaped = false;

        void add(char letter) {
            if (quoted) {
                quoted = escaped || letter != '"';
                escaped = !escaped && letter == '\\';
            } else if (letter == '"') {
                quoted = true;
            } else if (letter == '[') {
                if (++lists == 2) rest += "null";
            } else if (letter == ']' && lists-- > 1) {
                return;
            }
            if (lists < 2) rest += letter;
        }
        static int take(void* self, const char* piece, std::uint64_t size) {
            auto& text = *static_cast<Text*>(self);
            text.size += size;
            try {
                std::for_each(piece, piece + size, [&](char letter) { text.add(letter); });
            } catch (...) {
                return 1;
            }
            return 0;
        }
    };
    Text known_;
    std::chrono::steady_clock::time_point read_;
    std::set<std::string> said_;

    static void add_facts(const Json& args, std::string& facts) {
        for (const auto& [name, fact] : args.members) {
            if (fact.kind == Json::Kind::Object) {
                add_facts(fact, facts);
            } else if (name != "hint" && fact.kind != Json::Kind::Null) {
                const auto shown = fact.dump();
                const bool words = fact.kind == Json::Kind::String;
                facts += (facts.empty() ? "" : ", ") + name + ": "
                    + (words ? shown.substr(1, shown.size() - 2) : shown);
            }
        }
    }

  public:
    // `last` behind the last input. The engine writes its text piece by piece, for it keeps each one that it hands over
    // whole up to the end of the run, and one of its counts goes on with the days.
    void say(const Strategy& strategy, bool last = false) {
        if (!strategy.warnings) return;
        const auto now = std::chrono::steady_clock::now();
        // To read a row for each bar of a long history takes milliseconds, too long behind every trade.
        if (known_.size > 65536 && !last && now - read_ < std::chrono::minutes(1)) return;
        read_ = now;
        Text text;
        if (strategy.warnings(strategy.state, &Text::take, &text) || text.rest == known_.rest) return;
        known_ = std::move(text);
        try {
            for (const auto& warning : parse_json(known_.rest).items) {
                const auto code = warning.at("code").text();
                auto args = warning.at("args");
                std::string facts;
                add_facts(args, facts);
                const auto* const hint = args.find("hint");
                const auto line = code + (hint ? ": " + hint->text() : "") + (facts.empty() ? "" : " (" + facts + ")");
                args.members.erase("days");  // the engine goes on counting them
                if (said_.insert(code + args.dump()).second)
                    std::cerr << "pineforge-live: warning: " << line << '\n';
            }
        } catch (const std::runtime_error&) {}  // a text that nobody can read does not end the run
    }
};
void apply(Strategy &s, const Config &c, Cursor &cursor, const Json &frame) {
    const auto give = [&](const pf_bar_t& whole) {
        // No finer bar is missing before this chart bar, so no chart bar is.
        if (c.chart_clock && cursor.quiet_until != pineforge::native_calendar::kNothingSaid)
            s.check(s.advance(s.state, whole.timestamp));
        s.check(s.bar(s.state, &whole));
    };
    // A short day that was listed later ends a chart bar for which the recorded run still
    // waited here: the strategy already has all that it had got by this input.
    const auto waits = [&] {
        return !cursor.recorded_hash.empty() && cursor.recorded_hash == std::to_string(s.state_hash());
    };
    auto type = frame.at("type").text();
    if (type == "tick") {
        only_fields(frame, {"type", "ts", "seq", "price", "qty"});
        if (c.mode != "ticks")
            throw std::runtime_error("bars mode refuses ticks");
        pf_trade_tick_t t{};
        t.timestamp = frame.at("ts").integer<std::int64_t>();
        t.sequence = frame.at("seq").integer<std::uint64_t>();
        t.price = frame.at("price").real();
        t.quantity = volume_of(frame, "qty");
        if (t.timestamp < 0 || !t.sequence)
            throw std::runtime_error("invalid trade tick");
        if (cursor.seen_tick &&
            (cursor.tick_seq == UINT64_MAX || t.sequence != cursor.tick_seq + 1))
            throw InputGap("tick sequence gap or regression");
        s.check(s.tick(s.state, &t));
        if (s.calculation)
            s.check(s.calculation(s.state, t.price, t.timestamp));
        cursor.tick_seq = t.sequence;
        cursor.seen_tick = true;
    } else if (type == "bar") {
        only_fields(frame, {"type", "bar"});
        if (c.mode != "bars")
            throw std::runtime_error("ticks mode uses trade ticks and explicit time boundaries");
        const auto &j = frame.at("bar");
        only_fields(j, {"ts_open", "o", "h", "l", "c", "v", "trade_count"});
        if (j.find("trade_count"))
            j.at("trade_count").integer<std::uint64_t>();
        pf_bar_t b{};
        b.timestamp = j.at("ts_open").integer<std::int64_t>();
        b.open = j.at("o").real();
        b.high = j.at("h").real();
        b.low = j.at("l").real();
        b.close = j.at("c").real();
        b.volume = volume_of(j, "v");
        // The engine's calendar answers here as it did for the warmup.
        // A chart bar already handed to the strategy cannot take another input. One that comes beside
        // the hours that a single date has of its own is in no chart bar.
        const bool over = c.chart_clock && !cursor.chart_bar &&
            chart_open(c, cursor.bar_timestamp) == chart_open(c, b.timestamp);
        const bool in_none = over && pineforge::native_calendar::trades_beside_own_hours(
            *c.input_calendar, b.timestamp, c.input_calendar_memo);
        const bool handed = over && !in_none;
        const auto* const days = c.trading_days.empty() ? nullptr : &c.trading_days;
        const bool follows = !handed &&
            pineforge::native_calendar::follows_without_gap(*c.input_calendar, c.input_symbol, *c.input_clock,
                cursor.bar_timestamp, b.timestamp, c.input_calendar_memo, cursor.quiet_until, days);
        const bool print = !follows && b.timestamp >= cursor.quiet_until &&
            pineforge::native_calendar::closing_print_follows(*c.input_calendar, c.input_symbol, *c.input_clock,
                cursor.bar_timestamp, b.timestamp, c.input_calendar_memo, cursor.quiet_until, days);
        if (!follows && (handed || !print || !c.closing_prints)) {
            std::string words = "input bar cadence must follow the configured input timeframe and session calendar", here;
            const auto missing = pineforge::native_calendar::missing_bar(*c.input_calendar, c.input_symbol,
                *c.input_clock, cursor.bar_timestamp, b.timestamp, c.input_calendar_memo, cursor.quiet_until, days);
            if (!missing) {  // It came before the next bar is due.
                const auto at = "timestamp " + std::to_string(b.timestamp);
                words += pineforge::native_calendar::in_session(*c.input_calendar, b.timestamp, c.input_calendar_memo)
                        || pineforge::native_calendar::trades_beside_own_hours(*c.input_calendar, b.timestamp,
                                                                               c.input_calendar_memo)
                    ? ": " + at + " does not follow " + std::to_string(cursor.bar_timestamp)
                    : ": the market is closed at " + at;
                if (print && !c.closing_prints) {
                    words += std::string(". If the feed sends closing prints, set ") +
                             (c.native.present ? "closing_prints in the native config" : "--syminfo closing_prints=1") +
                             "; leave a print in front of a break inside the trading day, such as noon or the end of a"
                             " night, out of the feed";
                    here = ". That setting is another run, so begin anew for it. To go on with this ledger leave the print at the "
                           "close out of the feed, too, and start the same line again";
                } else
                    here = ". Leave this bar out of the feed and start the same line again";
            } else
                here = std::string(" In this program that is: the same line again, with ") + (c.native.present
                    ? "the day in session_holidays or session_corrections of the native config"
                    : "--syminfo session_holidays=YYYYMMDD for a day off, or --syminfo session_corrections=YYYYMMDD=HHMM-HHMM for a short "
                      "day") + "; stream_advance_time is for programs that call the library themselves. If the market was open, hand in "
                    "the missing bars and start the same line again";
            throw InputGap(pineforge::native_calendar::gap_text(words.c_str(), *c.input_calendar, *c.input_clock, missing,
                                                                c.input_calendar_memo), here, !missing && print && !c.closing_prints);
        }
        if (!c.chart_clock) {
            give(b);
        } else {
            // The strategy can't refuse a bar that it doesn't see.
            if (b.high < std::max(b.open, b.close) || b.low > std::min(b.open, b.close) || b.volume < 0)
                throw std::runtime_error("native confirmed bar has invalid OHLCV");
            if (in_none) name_late_bar(c, b.timestamp);
            else gather(c, c.input_symbol, cursor.chart_bar, cursor.bar_timestamp, b, waits, give);
        }
        cursor.bar_timestamp = b.timestamp;
    } else if (type == "time") {
        only_fields(frame, {"type", "ts"});
        auto ts = frame.at("ts").integer<std::int64_t>();
        if (ts < 0)
            throw std::runtime_error("negative time boundary");
        // The time can lie inside a chart bar, whose opening the strategy would then refuse. So it
        // hears of the time when the next chart bar comes. One that has ended by then it gets here.
        if (!c.chart_clock)
            s.check(s.advance(s.state, ts));
        else if (ts < std::max(cursor.quiet_until, input_close(c, cursor.bar_timestamp)))
            throw std::runtime_error("native stream refused: native time advance regresses the decision floor");
        else if (cursor.chart_bar && !part_goes_on(c, c.input_symbol, *cursor.chart_bar, cursor.bar_timestamp, ts)
                 && !waits())
            hand_over(c, cursor.chart_bar, give);
        cursor.quiet_until = ts;
    } else if (type == "stream_end") {
        only_fields(frame, {"type"});
        if (s.end)
            s.check(s.end(s.state, 0));
    } else
        throw std::runtime_error("unknown input event type");
}
Json num(std::uint64_t value) { return Json::number(std::to_string(value)); }
Json real(double value) {
    if (!std::isfinite(value))
        throw std::runtime_error("nonfinite native action");
    return Json::number(number_text(value));
}
Json checkpoint_diagnostic_json(const std::optional<CheckpointDiagnostic>& diagnostic) {
    if (!diagnostic) return Json{};
    return Json::object({
        {"code", Json::string(checkpoint_failure_code_name(diagnostic->code))},
        {"cursor", num(diagnostic->cursor)}, {"message", Json::string(diagnostic->message)},
        {"count", num(diagnostic->count)},
        {"reason", diagnostic->reason
            ? Json::string(checkpoint_write_failure_reason_name(*diagnostic->reason)) : Json{}},
        {"budget_count", num(diagnostic->budget_count)}, {"build_count", num(diagnostic->build_count)},
        {"io_count", num(diagnostic->io_count)}});
}
void log_checkpoint_diagnostic(const std::optional<CheckpointDiagnostic>& diagnostic) {
    if (diagnostic)
        std::cerr << "pineforge-live: " << Json::object({
            {"checkpoint_diagnostic", checkpoint_diagnostic_json(diagnostic)}}).dump() << '\n';
}
std::string cumulative_report(Strategy& strategy, const std::string& deployment,
                              std::uint64_t cursor, ReportDeltas& deltas,
                              pineforge::LiveReportAccumulator& accumulator,
                              std::optional<std::uint64_t> replay_hash,
                              bool final_input = false,
                              const std::function<void(std::uint64_t, const std::string&)>& commit = {}) {
    // Replay has just checked this input's state. A report is a snapshot,
    // not a stream advance. For a new input, read the state after taking
    // the snapshot and give that same value to the report and its commit.
    const auto publish = [&](const auto& snapshot, auto... args) {
        const auto hash = replay_hash ? *replay_hash : strategy.state_hash();
        if (!commit) return deltas.update(snapshot, deployment, cursor, hash, args...);
        return deltas.update(snapshot, deployment, cursor, hash, args...,
            [&](const std::string& payload) { commit(hash, payload); });
    };
    if (strategy.has_current_engine_layout) {
        const auto patch = accumulator.update(
            *pineforge::as_strategy(strategy.state), cursor, final_input);
        return publish(patch);
    } else {
        pf_report_t report{};
        struct Release {
            Strategy& strategy;
            pf_report_t& report;
            ~Release() { strategy.free_report(&report); }
        } release{strategy, report};
        strategy.check(strategy.fill_report(strategy.state, &report));
        std::optional<double> equity;
        if (strategy.initial_capital && report.equity_curve_len > 0)
            equity = strategy.initial_capital(strategy.state) + report.net_profit + report.metrics.equity.open_pl;
        return publish(report, equity);
    }
}
// One line of the default stream: the bytes of full_json() and a newline.
void write_cumulative_line(const ReportDeltas& deltas) {
    std::cout.flush();
    if (!std::cout) throw std::runtime_error("report-jsonl stdout write failed; committed input remains durable");
    StdoutReportSink sink;
    deltas.write_full(sink);
    sink.write("\n");
    sink.flush();
}
void finished_trade_text(const Config& config, const Strategy& strategy,
                          const std::string& deployment, std::uint64_t cursor) {
    if (config.trade_text_path.empty()) return;
    if (!strategy.has_current_engine_layout)
        throw std::runtime_error("trade-text requires the current engine layout; rebuild strategy");
    const auto& engine = *pineforge::as_strategy(strategy.state);
    const pineforge::report::EngineReportTradeSourceV1 source(engine);
    int fd;
    do {
        fd = ::open(config.trade_text_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) throw std::runtime_error("trade text companion open failed");
    struct Close {
        int fd;
        ~Close() { if (fd >= 0) ::close(fd); }
    } close{fd};
    const auto run_id = deployment + ":" + std::to_string(cursor);
    pineforge::report::write_trade_text_companion_to([&](std::string_view bytes) {
        while (!bytes.empty()) {
            const auto written = ::write(fd, bytes.data(), bytes.size());
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0 || pineforge::detail::pages_written(fd, static_cast<std::uint64_t>(written)))
                throw std::runtime_error("trade text companion write failed");
            bytes.remove_prefix(static_cast<std::size_t>(written));
        }
    }, run_id, source, 4096);
    close.fd = -1;
    if (::close(fd) != 0) throw std::runtime_error("trade text companion close failed");
}
std::vector<PreparedFillAction> prepared_fill_actions(Strategy &s, const Config &c,
                                                      const std::string &deployment) {
    std::vector<PreparedFillAction> out;
    int n = s.count(s.state);
    if (n < 0 || n > 1000000)
        throw std::runtime_error("invalid native action count");
    for (int i = 0; i < n; ++i) {
        pf_stream_order_action_t a{};
        s.check(s.get(s.state, i, &a));
        if (!a.sequence || a.quantity == 0 || a.timestamp_ms < 0)
            throw std::runtime_error("invalid native order action");
        std::string id = sha256_hex(deployment + ":" + std::to_string(a.sequence));
        Json payload = Json::object(
            {{"schema_version", Json::string("pineforge-native-order-action/v1")},
             {"event", Json::string("order_action")},
             {"event_id", Json::string(id)},
             {"deployment", Json::string(deployment)},
             {"strategy", Json::string(c.name)},
             {"symbol", Json::string(c.symbol)},
             {"timeframe", Json::string(c.script_tf)},
             {"sequence", num(a.sequence)},
             {"timestamp", Json::number(std::to_string(a.timestamp_ms))},
             {"bar_index", Json::number(std::to_string(a.bar_index))},
             {"order",
              Json::object(
                  {{"id", Json::string(a.order_id ? a.order_id : "")},
                   {"comment", Json::string(a.comment ? a.comment : "")},
                   // Units below zero trade as many the other way.
                   {"action", Json::string((a.is_entry == a.is_long) == (a.quantity > 0) ? "buy" : "sell")},
                   {"leg", Json::string(a.is_entry ? "entry" : "exit")},
                   {"contracts", real(std::abs(a.quantity))},
                   {"price", real(a.price)},
                   {"reduce_only", Json::boolean(!a.is_entry && a.quantity > 0)},
                   {"entry_incarnation", num(a.entry_incarnation)}})}});
        const std::string kind = a.is_entry ? "entry" : "exit";
        const std::string side = a.is_long ? "long" : "short";
        const auto target = c.routing.select(a.order_id ? a.order_id : "", kind, side);
        const auto delivery_id = c.routing.routed ? delivery_identity(id, target) : id;
        if (c.routing.routed) {
            payload.members["schema_version"] = Json::string("pineforge-native-order-action/v2");
            payload.members["target_id"] = target ? Json::string(*target) : Json{};
            payload.members["delivery_id"] = Json::string(delivery_id);
            payload.members["order"].members["kind"] = Json::string(kind);
            payload.members["order"].members["side"] = Json::string(side);
        }
        out.push_back({a.is_entry != 0, a.quantity, a.entry_incarnation,
                       Event{std::move(id), payload.dump(), target, delivery_id}});
    }
    return out;
}
std::vector<Event> actions(Strategy &s, const Config &c, const std::string &deployment) {
    std::vector<Event> out;
    auto fills = prepared_fill_actions(s, c, deployment);
    out.reserve(fills.size());
    for (auto &fill : fills) out.push_back(std::move(fill.event));
    return out;
}
void apply_record(Strategy &strategy, const Config &c, Cursor &cursor, const Json &record) {
    if (record.at("type").text() != "batch") {
        apply(strategy, c, cursor, record);
        return;
    }
    only_fields(record, {"type", "events"});
    const auto &events = record.at("events");
    if (events.kind != Json::Kind::Array || events.items.empty() || events.items.size() > 1024)
        throw std::runtime_error("normalized batch requires 1..1024 events");
    for (const auto &event : events.items)
        apply(strategy, c, cursor, event);
}
std::vector<Event> apply_record_with_order_events(Strategy &strategy, const Config &c,
                                                  Cursor &cursor, const Json &record,
                                                  const std::string &deployment,
                                                  OrderEventTracker &tracker) {
    std::vector<Event> out;
    auto *host = static_cast<pineforge::NativeStrategyHost *>(
        pineforge::as_strategy(strategy.state));
    const auto step = [&](const Json &item) {
        apply(strategy, c, cursor, item);
        auto fills = prepared_fill_actions(strategy, c, deployment);
        const std::int64_t bars_done = strategy.script_bars_processed
            ? strategy.script_bars_processed(strategy.state)
            : pineforge::as_strategy(strategy.state)->script_bars_processed();
        const std::int64_t fallback_bar = bars_done > 0 ? bars_done - 1 : 0;
        tracker.drain(*host, fills, fallback_bar, deployment, c.name, c.symbol, c.script_tf, out);
        strategy.clear(strategy.state);
    };
    if (record.at("type").text() != "batch") {
        step(record);
        return out;
    }
    only_fields(record, {"type", "events"});
    const auto &events = record.at("events");
    if (events.kind != Json::Kind::Array || events.items.empty() || events.items.size() > 1024)
        throw std::runtime_error("normalized batch requires 1..1024 events");
    for (const auto &event : events.items) step(event);
    return out;
}
void require_feed_event(const Json &event) {
    const auto type = event.at("type").text();
    if (type == "tick") {
        only_fields(event, {"type", "ts", "seq", "price", "qty"});
        event.at("ts").integer<std::int64_t>();
        event.at("seq").integer<std::uint64_t>();
        event.at("price").real();
        volume_of(event, "qty");
    } else if (type == "time") {
        only_fields(event, {"type", "ts"});
        event.at("ts").integer<std::int64_t>();
    } else if (type == "bar") {
        only_fields(event, {"type", "bar"});
        const auto &bar = event.at("bar");
        only_fields(bar, {"ts_open", "o", "h", "l", "c", "v", "trade_count"});
        if (bar.find("trade_count"))
            bar.at("trade_count").integer<std::uint64_t>();
        bar.at("ts_open").integer<std::int64_t>();
        for (const auto *field : {"o", "h", "l", "c"})
            bar.at(field).real();
        volume_of(bar, "v");
    } else
        throw std::runtime_error("expected tick, time or confirmed bar event");
}
Json feed_record(const std::string &message) {
    try {
        auto record = parse_json(message);
        if (record.kind == Json::Kind::Array)
            record = Json::object({{"type", Json::string("batch")}, {"events", std::move(record)}});
        if (record.at("type").text() == "batch") {
            only_fields(record, {"type", "events"});
            const auto &events = record.at("events");
            if (events.kind != Json::Kind::Array || events.items.empty() || events.items.size() > 1024)
                throw std::runtime_error("normalized batch requires 1..1024 events");
            for (const auto &event : events.items)
                require_feed_event(event);
        } else
            require_feed_event(record);
        return record;
    } catch (const std::exception &error) {
        if (ran_out_of_memory()) throw;
        throw std::runtime_error(
            std::string("invalid feed message: ") + error.what() +
            "; PineForge feed events required; use an external feed adapter (runner/README.md#feed-format)");
    }
}
LegacyIdentityFields legacy_fields(const Config &c) {
    return {c.mode,     c.input_tf, c.script_tf, c.session, c.timezone, c.chart_timezone,
            c.symbol,   c.name,     c.webhook,   c.inputs,  c.overrides, c.syminfo};
}
bool is_websocket(const std::string& url) {
    return url.rfind("ws://", 0) == 0 || url.rfind("wss://", 0) == 0;
}
// The settled rows of the report go to files beside the ledger.
std::string report_directory(const Config& c) {
    return fs::weakly_canonical(fs::absolute(c.ledger)).parent_path().string();
}
// The name of the memory filesystem that this directory is on, or null.
const char* memory_filesystem(const std::string& directory) {
#if defined(__linux__)
    struct statfs backing{};
    if (::statfs(directory.c_str(), &backing) == 0)
        return pineforge::detail::scratch_memory_filesystem_name(static_cast<std::uint64_t>(backing.f_type));
#else
    (void)directory;
#endif
    return nullptr;
}
// Without files the settled rows would stay in memory, and those have no
// largest number.
void require_report_files(const Config& c) {
    const std::string needed = "the process memory limit needs files beside the ledger for the report's settled rows: ";
    const auto directory = report_directory(c);
    try {
        ReportSpool probe(directory);
    } catch (const std::exception& error) {
        throw std::runtime_error(needed + error.what());
    }
    if (const char* memory = memory_filesystem(directory))
        throw std::runtime_error(needed + "the ledger's directory is on " + memory);
}
// Counts what this run needs, with the library loaded, the settings made and
// no bar read, and holds the process to its limit. False: only the numbers
// were asked for, and they are printed.
bool admit_memory(const Config& c, Strategy& strategy, std::size_t receivers,
                  std::optional<LiveMemory>& memory) {
    if (memory) {
        // The second try of this start: the limit holds already, with the same numbers.
        strategy.limit_stores(memory->stores());
        return true;
    }
    LiveRun run;
    run.history = c.warmup;
    run.native = c.native.present;
    run.status_file = !c.status_file.empty();
    run.sender = receivers || !c.control_dir.empty();
    run.receivers = receivers;
    run.at_once = c.routing.delivery.max_in_flight;
    run.feed_url = !c.feed_url.empty();
    run.feed_snapshots = run.feed_url && !is_websocket(c.feed_url);
    memory.emplace(run, c.process_limit, c.memory_limit);
    const auto ask = [&] {
        const auto plan = strategy.memory_plan(c, memory->bars());
        const auto next_bar = strategy.memory_plan(c, memory->bars() + 1);
        if (plan && next_bar) memory->add(*plan, *next_bar);
        return plan.has_value();
    };
    if (ask()) {
        // Smaller stores can need more beside them, so both answers count.
        strategy.limit_stores(memory->smallest_stores());
        ask();
        if (c.process_limit_auto) memory->set_limit(memory->number());
    } else if (!c.memory_plan) {
        throw std::runtime_error("the process memory limit requires strategy_memory_plan_v1");
    }
    if (c.memory_plan) {
        std::cout << memory->document() << '\n' << std::flush;
        if (!std::cout) throw std::runtime_error("memory plan stdout write failed");
        return false;
    }
    if (!strategy.has_current_engine_layout)
        throw std::runtime_error("the process memory limit requires the current engine layout; rebuild strategy");
    memory->admit();
    require_report_files(c);
    memory->hold();
    strategy.limit_stores(memory->stores());
    return true;
}

// The hours and the listed dates that the checks of the input bars read. The
// strategy has taken these rows before, so their form is right.
pineforge::SymInfo listed_dates(const Config& config) {
    pineforge::SymInfo symbol;
    symbol.timezone = config.input_calendar->timezone();
    symbol.session = config.input_calendar->literal();
    symbol.session_corrections = config.native.session_corrections;
    symbol.session_holidays = config.native.session_holidays;
    // The engine reads a program's hours the same way: a comma joins two windows.
    for (auto& day : symbol.session_corrections)
        day.second = pineforge::native_calendar::joined_windows(std::move(day.second));
    for (const auto& [key, value] : config.syminfo) {
        const auto date = pineforge::parse_session_date(std::string_view(value).substr(0, 8));
        if (key == "session_corrections") symbol.session_corrections.emplace_back(date, value.substr(9));
        if (key == "session_holidays") symbol.session_holidays.push_back(date);
    }
    pineforge::take_days_off(symbol.session_corrections, symbol.session_holidays);
    return symbol;
}
// The list of all trading days that --syminfo gives the strategy (symbol_calendar_days). Without all of its days the
// strategy refuses the run.
pineforge::SessionDates listed_trading_days(const Config& config) {
    std::map<std::string, std::int64_t> numbers;
    for (const auto& [key, value] : config.syminfo)
        if (key.rfind("symbol_calendar_", 0) == 0) numbers[key] = std::llround(parse_json(value).real());
    pineforge::SessionDates::Values days;
    const auto count = numbers.find("symbol_calendar_days");
    for (std::int64_t i = 0; count != numbers.end() && i < count->second; ++i) {
        const auto open = numbers.find("symbol_calendar_open:" + std::to_string(i));
        const auto close = numbers.find("symbol_calendar_close:" + std::to_string(i));
        if (open == numbers.end() || close == numbers.end()) return {};
        days.emplace_back(open->second, close->second);
    }
    return days;
}
// The currency that --syminfo names, else the one that the engine gives a symbol.
std::string symbol_currency(const Config& config) {
    for (const auto& [key, value] : config.syminfo)
        if (key == "currency") return value;
    return pineforge::SymInfo{}.currency;
}
// Of the listed days the identity has those before the trading day of the warmup's last bar.
// That day and later ones can turn out to be short or off while the deployment runs. The
// library's state counts a listed day once a bar of a later day has come, and the replay
// compares it.
std::string run_identity(const Config& c, const ArtifactDigests& artifacts, std::int64_t warmup_end) {
    namespace calendar = pineforge::native_calendar;
    const auto last = calendar::session_day_ordinal(*c.input_calendar, warmup_end);
    const auto coming = [&](std::int32_t date) {
        return last && calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100) >= *last;
    };
    const auto drop = [](auto& rows, const auto& which) {
        rows.erase(std::remove_if(rows.begin(), rows.end(), which), rows.end());
    };
    if (c.native.present) {
        auto native = c.native;
        drop(native.session_corrections, [&](const auto& row) { return coming(row.first); });
        drop(native.session_holidays, coming);
        return native_identity(native, c.mode, c.name, c.webhook, artifacts);
    }
    auto fields = legacy_fields(c);
    drop(fields.syminfo, [&](const auto& row) {
        return (row.first == "session_corrections" || row.first == "session_holidays")
            && coming(pineforge::parse_session_date(std::string_view(row.second).substr(0, 8)));
    });
    return identity(fields, artifacts);
}
// The numbers of some orders for the screen: the first five, and how many more there are.
struct OrderNumbers {
    std::uint64_t count = 0;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> first; // the number, and when it was last tried
    void add(const UndeliveredAction& order) {
        ++count;
        if (first.size() < 5) first.emplace_back(order_number(order), order.ended_at);
    }
    void take(OrderNumbers& later) {
        count += later.count;
        for (const auto& one : later.first)
            if (first.size() < 5) first.push_back(one);
        later = {};
    }
    std::string text(bool days = false) const {
        std::string out = count == 1 ? "number " : "numbers ";
        for (std::size_t i = 0; i < first.size(); ++i) {
            if (i) out += i + 1 == count ? " and " : ", ";
            out += std::to_string(first[i].first);
            if (!days) continue;
            const auto seconds = static_cast<std::time_t>(first[i].second / 1000);
            std::tm date{};
            char text[32];
            if (gmtime_r(&seconds, &date) && std::strftime(text, sizeof text, " (%Y-%m-%d)", &date)) out += text;
        }
        if (count > first.size()) out += " and " + std::to_string(count - first.size()) + " more";
        return out;
    }
};
// A word as a shell reads it back.
std::string shell_word(const std::string& word) {
    if (!word.empty() && word.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                                                "0123456789_@%+=:,./-") == std::string::npos) return word;
    std::string quoted = "'";
    for (const char c : word) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return quoted + "'";
}
enum class Moment { Start, Pause, Stopped, LedgerFull, NotBegun };
// An order that may have arrived, or that comes out of a price from before the start, waits so long before it leaves:
// whoever reads the words can still keep it back. Terminal or not: in a container or behind `| tee` nobody can tell that
// somebody reads. The variable is for tests: they play prices of long ago, and with 0 all leaves as it did before.
constexpr const char* kPauseVariable = "PINEFORGE_LIVE_START_PAUSE_SECONDS";
int pause_seconds() {
    // Read once, before the sender's thread asks as well: the engine sets the environment's TZ now and then.
    static const int seconds = [] {
        const char* text = std::getenv(kPauseVariable);
        if (!text || !*text) return 30;
        int value = 0;
        const char* const end = text + std::strlen(text);
        const auto read = std::from_chars(text, end, value);
        if (read.ec != std::errc{} || read.ptr != end || value < 0 || value > 30)
            throw std::runtime_error(std::string(kPauseVariable) + " must be a whole number from 0 to 30");
        return value;
    }();
    return seconds;
}
std::string pause_text() { return " in " + seconds_text(1000 * pause_seconds()); }
// Whoever has set the variable, for tests, hears of it at every start.
std::string pause_told() {
    const char* text = std::getenv(kPauseVariable);
    if (!text || !*text) return "";
    return std::string("pineforge-live: notice: ") + kPauseVariable + '=' + text + (pause_seconds()
        ? ": orders that are late, or that may have arrived, leave" + pause_text() + ".\n"
        : ": orders that are late, or that may have arrived, leave at once.\n");
}
template <class Book>
bool may_arrive_twice(const Book& ledger, const RoutingConfig& routing) {
    bool found = false;
    for (const auto& entry : routing.targets)
        if (!found) ledger.visit_undelivered(entry.first, 1, [&](const UndeliveredAction& order) {
            found = order.requests || (order.unsent && order.maybe_arrived);
            return !found;
        });
    return found;
}
// Which orders have not arrived, target by target, and what to do about them: for the start of a
// run, for its end and for `status`. Told from the ledger alone; empty where all of them have arrived.
// First the facts, a line for each kind. Then what to do: that depends on the program at the address.
template <class Book>
std::string undelivered_words(const Book& ledger, const std::string& path, const RoutingConfig& routing,
                              const std::string& deployment, Moment moment,
                              const std::function<std::string(std::uint64_t)>& price = {}) {
    constexpr std::uint64_t day = 86'400'000;
    const auto now = wall_time_ms();
    const bool pause = moment == Moment::Pause, start = pause || moment == Moment::Start;
    const std::string resume = moment == Moment::LedgerFull ? "start again with a larger --max-ledger-bytes"
        : moment == Moment::NotBegun ? "start again" : "start the same line again";
    const std::string leaves = pause ? pause_text() : start ? " now"
        : moment == Moment::NotBegun ? " as soon as a start gets through" : " when you " + resume;
    const std::string anew = kBeginAnew + std::string("\n");
    const std::string type = start ? "stop this run (Ctrl-C), type the next line, then start it again"
                                   : "type this before you start again";
    const auto by = [](std::uint64_t count, const char* one, const char* more) {
        return std::string(count == 1 ? one : more);
    };
    const auto keeps = [&](std::uint64_t count) {
        return pause ? by(count, " Ctrl-C keeps it back.\n", " Ctrl-C keeps them back.\n") : std::string("\n");
    };
    // Whatever the answer was: a program can have acted and said 500, or a server in front of it 502.
    const auto no_yes = [&](std::uint64_t count) {
        return by(count, " Your program hasn't answered it with a yes; it may have had it all the same.",
                  " Your program hasn't answered them with a yes; it may have had them all the same.");
    };
    std::string out;
    bool waits = false;
    for (const auto& entry : routing.targets) {
        const auto command = [&](std::uint64_t first) {
            return shell_word(program) + " redeliver --ledger " + shell_word(path) + " --deployment " + deployment +
                " --target " + entry.first + " --undelivered-only --from " + std::to_string(first) + "\n";
        };
        std::uint64_t waiting = 0, first_waiting = 0, first = 0, from = 0, older_from = 0;
        OrderNumbers again, cut, asked, vain, older;
        ledger.visit_undelivered(entry.first, 1, [&](const UndeliveredAction& order) {
            if (!first) first = order.ordinal;
            // It has been there, it leaves by itself, and once more for each open request: more than one of these?
            if (order.taken + order.unsent + order.requests > 1) {
                again.add(order);
                return true;
            }
            if (order.requests) {
                asked.add(order);
                return true;
            }
            if (!order.unsent && order.ended_at + day <= now) {
                // Somebody may have settled it by hand since. So the command begins behind it.
                if (!older_from) older_from = from ? from : order.ordinal;
                older.take(vain);
                older.add(order);
                from = 0;
                return true;
            }
            if (!order.unsent) vain.add(order);
            else if (order.maybe_arrived) cut.add(order);
            else if (!waiting++) first_waiting = order.ordinal;
            if (!from) from = order.ordinal;
            return true;
        });
        if (!waiting && !again.count && !cut.count && !asked.count && !vain.count && !older.count) continue;
        waits = waits || waiting;
        if (routing.routed) out += "Target " + entry.first + ":\n";
        if (again.count)
            out += std::to_string(again.count) + by(again.count, " order reaches", " orders reach") +
                " your program MORE THAN ONCE" + leaves + ", because `redeliver --control-dir` has asked for " +
                by(again.count, "it", "them") + " and that is still open: " + again.text() + "." + keeps(again.count);
        // An order can be in the account twice, or be missing there, or have come behind a later one.
        const bool account = again.count || waiting > 1 || cut.count || asked.count || vain.count;
        if (waiting)
            out += std::to_string(waiting) + by(waiting, " order never left", " orders never left") +
                (pause ? by(waiting, ", with ", ", the oldest with ") + price(first_waiting) : std::string()) +
                by(waiting, ": it leaves by itself", ": they leave by themselves") + leaves + (pause ? ", at today's price" : "") +
                by(waiting, ".", ", at one moment, and can arrive in another order.") + keeps(waiting);
        if (waiting && !account)
            out += std::string(pause ? "If another ledger has sent it already, or if you have settled it by hand, press Ctrl-C now. "
                                       "Then type that ledger's name, or "
                : start ? "What leaves now is out by the time you read this. If you have settled it by hand, stop this run (Ctrl-C), "
                        : "If you have settled it by hand, don't start this ledger again: ") + anew;
        if (cut.count)
            out += "N" + cut.text().substr(1) + by(cut.count, " was on its way", " were on their way") +
                " when the " + (start ? "last " : "") + "run stopped: " +
                by(cut.count, "it may have arrived, and it leaves once more",
                   "they may have arrived, and they leave once more") + leaves + "." + keeps(cut.count);
        if (asked.count)
            out += std::to_string(asked.count) + by(asked.count, " order was tried in vain and leaves",
                                                    " orders were tried in vain and leave") +
                " once more" + leaves + ", because `redeliver --control-dir` has asked for " + by(asked.count, "it", "them") +
                " and that is still open: " + asked.text() + "." + no_yes(asked.count) + keeps(asked.count);
        if (vain.count)
            out += std::to_string(vain.count) +
                by(vain.count, " order was tried in vain and does NOT leave by itself: ",
                   " orders were tried in vain and do NOT leave by themselves: ") + vain.text() + "." +
                no_yes(vain.count) + "\n";
        if (older.count)
            out += std::to_string(older.count) + by(older.count, " older order was", " older orders were") + " tried in vain" +
                (vain.count ? std::string(", too: ")
                    : by(older.count, " and does NOT leave by itself: ", " and do NOT leave by themselves: ")) +
                older.text(true) + "." + no_yes(older.count) + "\n";
        const auto it = by(older.count, "it", "them"), older_ones = by(older.count, "the older one", "the older ones");
        const auto today = "; " + by(older.count, "it goes", "they go") + " at today's price:\n";
        if (account) {
            const bool one = again.count + waiting + cut.count + asked.count + vain.count + older.count == 1;
            out += std::string("The next line shows what ") + (one ? "this order is" : "these orders are") +
                ", and sends nothing:\n" + shell_word(program) + " actions --ledger " + shell_word(path) + " --after " +
                std::to_string(first - 1) + "\n";
            if (start && !pause && (again.count || waiting || cut.count || asked.count))
                out += "What leaves now is out by the time you read this. ";
            // The half that goes wrong comes first, ahead of every line that sends. The other one is just the rest: no
            // third case, and nobody for whom both are true. A program that doesn't leave out what it has had trades it
            // twice, one that acts at once can get an exit ahead of its entry, and what is settled by hand must stay here.
            const bool late = pause && waiting;
            out += std::string("If your program doesn't leave out ") + kHadBefore + ", acts on each message as it comes, or if " +
                (late ? "another ledger has sent one of these or you have settled it by hand, " : "you have settled one of these by hand, ") +
                (late ? "press Ctrl-C now. Then type that ledger's name, or " : pause ? "press Ctrl-C now, "
                    : start ? "stop this run (Ctrl-C), "
                    : vain.count || older.count ? "don't start this ledger again and send nothing from it: "
                                                : "don't start this ledger again: ") + anew;
            const std::string rest = "Only if none of this is so (it waits for a missing number and leaves out one that it "
                                     "has had), ";
            if (vain.count) {
                out += rest + type + (start ? ". The line" : ". It") + " sends once more what your program hasn't answered "
                    "with a yes, one after the other, at today's price:\n" + command(from);
                if (older.count)
                    out += "That line leaves out " + older_ones + ". If your program still waits for " + it +
                        ", write --from " + std::to_string(older_from) + " there.\n";
            } else if (older.count)
                out += rest + (start ? "and it still waits for " : "just " + resume + ". But if it still waits for ") +
                    older_ones + ", " + type + today + command(older_from);
            else if (!start)
                out += rest + "just " + resume + ".\n";
        } else if (older.count)
            out += "If you have settled " + it + " by hand and your program goes on without " + it + ", leave " + it +
                ". If you haven't, and your program still waits for " + it + (start ? ": " : ", ") + type + today +
                command(older_from) + "If neither is so, " + (start ? "stop this run (Ctrl-C), " : "") + anew;
    }
    // Behind a start whose words have been taken to heart: the last line is the one that is read.
    if (!start && waits && !ledger.has_sent()) out += "If you meant another ledger, type its name: nothing has left from this one.\n";
    return out;
}
constexpr const char* kNoneMissing = "No order is missing.\n";
// "2026-12-29 09:30, America/New_York". For that the engine sets the time zone of the whole process for an instant, so only the
// thread on which the strategy calculates asks for it.
std::string market_clock(const Config& config, std::uint64_t time) {
    std::tm local{};
    pineforge::decompose_ms_local(static_cast<std::int64_t>(time), config.input_symbol.timezone, local);
    std::ostringstream out;
    out << std::put_time(&local, "%Y-%m-%d %H:%M") << ", " << config.input_symbol.timezone;
    return out.str();
}
// "a price that is 41 minutes old (2026-12-29 09:30, America/New_York)"
std::string price_text(std::uint64_t time, const std::string& clock) {
    const auto now = wall_time_ms();
    const auto seconds = now > time ? (now - time) / 1000 : 0;
    const auto [count, unit] = seconds < 60 ? std::pair{seconds, "second"} : seconds < 3600 ? std::pair{seconds / 60, "minute"}
        : seconds < 172800 ? std::pair{seconds / 3600, "hour"} : std::pair{seconds / 86400, "day"};
    return "a price that is " + std::to_string(count) + ' ' + unit + (count == 1 ? "" : "s") + " old (" + clock + ')';
}
// Of orders from before the start that the feed brings. Whoever has mistyped the ledger's name, lost its file, taken a new
// one or an old copy, or stands in another folder has traded them already. Whoever begins anew rightly knows them: they are
// those from between the history's end and the start. For everybody else they are late. Behind a later group the right
// ledger's name alone heals nothing any more: the groups before it can have left.
std::string old_words(std::uint64_t orders, std::uint64_t oldest, const std::string& clock, bool more) {
    const bool one = orders == 1;
    return "pineforge-live: notice: " + std::to_string(orders) + (more ? " more" : "") +
        (one ? " order comes from before this start, with " : " orders come from before this start, the oldest with ") +
        price_text(oldest, clock) +
        (one ? ". It leaves" : ". They leave") + pause_text() + ", at today's price, and no new order leaves ahead of " +
        (one ? "it" : "them") + ".\npineforge-live: notice: if another ledger has "
        "sent " + (one ? "it already, or if it is" : "them already, or if they are") + " too late for you, press Ctrl-C now: " +
        (more ? one ? "it hasn't left, but those that were named before can have. So " : "none of these has left, but those that were "
                "named before can have. So " : one ? "it hasn't left. Then type that ledger's name. Or begin with a history up to now: "
                                                   : "none of them has left. Then type that ledger's name. Or begin with a history up to now: ") +
        kBeginAnew + "\npineforge-live: notice: if you know " + (one ? "it" : "them") + ", as from step 4 there, and want " +
        (one ? "it" : "them") + ", let it run.\n";
}
// What a run expects of the program at its address, for whoever has not read the guide. An answer that is no yes is final.
std::string what_the_program_has_to_do(const RoutingConfig& routing) {
    const auto& delivery = routing.delivery;
    const std::string told = std::string("pineforge-live: notice: your program has to act on the orders in the order of their "
        "\"sequence\", to leave out ") + kHadBefore + ", also after a restart of its own, and to answer each one with a yes (200 to 299) within " +
        seconds_text(delivery.total_timeout_ms) + ".\npineforge-live: notice: without an answer in that time ";
    if (!delivery.transport_retries)
        return told + "an order counts as tried in vain and doesn't leave again by itself.\n";
    // How that is done stands on the list, where it can still be put right. A new ledger, for one, knows of no order.
    return told + "the same order leaves again, up to " + std::to_string(delivery.transport_retries + 1) +
        " times in all. If your program can't leave out a number: how each order is sent only once, and what you give up for it, "
        "stands under \"Your program can't leave out a number that it has had?\" at the top of "
        "https://github.com/pineforge-4pass/pineforge-engine/issues/1810\n";
}
// The same of a ledger with which no run is going on, for `status` and for a start that it refuses.
std::string stopped_words(const std::string& path) {
    const LedgerView view(path);
    const auto document = view.routing_document();
    if (document.empty()) throw std::runtime_error(kOldestLayout);
    const auto routing = restore_routes(document);
    if (routing.targets.empty()) return "This run has no address: its orders go to nobody.\n";
    const auto words = undelivered_words(view, path, routing, view.identity(), Moment::Stopped);
    return words.empty() ? kNoneMissing : words;
}
int run_stream(Config c, Strategy& strategy, std::optional<LiveMemory>& memory, SavedRun& saved) {
    const auto begun_at = wall_time_ms();
    pause_seconds(); // A wrong value of the variable is refused here.
    c.routing = c.routes_path.empty()
        ? single_target(c.webhook, c.secret_env, c.allow_http)
        : parse_routes(read_file(c.routes_path, MAX_FRAME), c.allow_http, c.webhook, c.secret_env);
    auto targets = c.routing.load_secrets();
    if (c.routing.routed)
        c.webhook = c.routing.default_target ? c.routing.targets.at(*c.routing.default_target).url : "";
    else if (c.explicit_flags.count("--max-attempts"))
        c.routing.delivery.transport_retries = static_cast<unsigned>(std::min<std::uint64_t>(2, c.max_attempts - 1));
    if (c.feed_url.rfind("ws://", 0) == 0 || c.feed_url.rfind("wss://", 0) == 0) {
        HttpOptions feed;
        feed.url = c.feed_url;
        feed.allow_insecure_http = c.allow_http;
        validate_websocket(feed);
    }
    if (!c.native_config.empty()) {
        const auto native_text = read_file(c.native_config, MAX_FRAME);
        c.native = parse_native_config(native_text);
        c.native_limit_fill_penetration_ticks =
            parse_native_limit_fill_penetration(parse_json(native_text).at("execution"));
        NativeClockBindings clock{c.input_tf, c.script_tf, c.timezone, c.session,
                                  c.chart_timezone, c.symbol, c.explicit_flags};
        apply_native_config(clock, c.native);
        c.input_tf = clock.input_tf;
        c.script_tf = clock.script_tf;
        c.timezone = clock.timezone;
        c.session = clock.session;
        c.chart_timezone = clock.chart_timezone;
        c.symbol = clock.symbol;
        validate_native_config(c.native);
    }
    const bool counted = c.counts_memory();
    WarmupFile original;
    if (!counted) original = read_warmup(c.warmup, MAX_ARTIFACT);
    ArtifactDigests artifacts{original.sha256, file_sha256(c.strategy, MAX_LIBRARY)};
    strategy.load(c.strategy, c.max_output_series, c.list_ends, c.memory_limit);
    if (file_sha256(c.strategy, MAX_LIBRARY) != artifacts.library)
        throw std::runtime_error("strategy library changed during initialization");
    // Known at load, so refuse before the run rather than after its stop is recorded.
    if (!c.trade_text_path.empty() && !strategy.has_current_engine_layout)
        throw std::runtime_error("trade-text requires the current engine layout; rebuild strategy");
    if (c.order_events && !strategy.has_current_engine_layout)
        throw std::runtime_error("order-events requires the current engine layout; rebuild strategy");
    strategy.require_contract(c);
    if (counted) {
        // The number stands before the first bar is read.
        strategy.configure(c);
        if (!admit_memory(c, strategy, targets.size(), memory)) return 0;
        original = read_warmup(c.warmup, MAX_ARTIFACT, static_cast<std::size_t>(memory->bars()));
        artifacts.warmup = original.sha256;
    }
    if (original.refused) std::rethrow_exception(original.refused);
    auto& warmup = original.bars;
    // What the warmup and the feed hold: the chart's own bars, or finer ones.
    const auto& bars_tf = c.finer_tf.empty() ? c.input_tf : c.finer_tf;
    c.input_clock = pineforge::native_calendar::parse_timeframe(bars_tf);
    if (!c.finer_tf.empty()) c.chart_clock = pineforge::native_calendar::parse_timeframe(c.script_tf);
    require_timezone_files(c.timezone, c.chart_timezone);
    // In a script's hours every comma starts a new grid. In a program's it joins two windows.
    c.input_calendar = c.native.present
        ? pineforge::native_calendar::parse_session(c.session, c.timezone)
        : pineforge::native_calendar::parse_session(c.session, c.timezone,
                                                    pineforge::native_calendar::as_written);
    if (!c.input_clock || !c.input_calendar)
        throw std::runtime_error("input timeframe or session calendar is invalid");
    // The same count of weeks and months as in native_run_spec.
    if (!c.native.present) c.input_calendar = c.input_calendar->restarting_periods_each_year();
    if (!counted) strategy.configure(c);
    c.input_symbol = listed_dates(c);
    c.trading_days = listed_trading_days(c);
    c.input_calendar_memo.own_hours(*c.input_calendar, c.input_symbol.session_corrections);
    c.closing_prints = (c.native.optional_mask & PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS) != 0;
    for (const auto& [key, value] : c.syminfo)
        if (key == "closing_prints") c.closing_prints = parse_json(value).real() == 1;
    // The events of a limited run may not grow with its inputs.
    if (counted && c.native.present) c.native_event_retention = pineforge::NativeEventRetention::Window;
    // The v1 native configuration keeps the kernel's whole event record: a row
    // per driver point for the life of the stream. This runner reads none of
    // it, but a native host may poll it, so only a stream that asks
    // (--native-event-retention) keeps less. Without the option nothing is
    // overridden and what native_events() returns is the 1.13.0 record. The
    // spec and every hash are unchanged; a module without the layout stamp
    // keeps the whole record.
    const bool apply_event_retention = c.native.present && c.native_event_retention &&
                                       strategy.has_current_engine_layout;
    const bool window_retention = apply_event_retention &&
                                  c.native_event_retention == pineforge::NativeEventRetention::Window;
    if (c.native_event_retention && !strategy.has_current_engine_layout)
        std::cerr << "pineforge-live: warning: --native-event-retention is not applied to this module: "
                     "no current engine layout stamp (strategy_stream_engine_layout_version); "
                     "keeping the whole event record and TEXT checkpoint storage\n";
    // --order-events needs no more than a converted strategy keeps by itself:
    // the reader's own mark holds every row that it has not read.
    if (apply_event_retention)
        pineforge::keep_live_event_window(*pineforge::as_strategy(strategy.state),
                                          *c.native_event_retention);
    const auto settings_receipt = strategy.effective_settings();
    const auto capabilities_receipt = strategy.capabilities();
    const auto confirmed_bar_receipt = strategy.capabilities(true);
    NativeConfigValues clock = c.native;
    clock.input_tf = bars_tf;
    clock.script_tf = c.script_tf;
    clock.timezone = c.timezone;
    clock.chart_timezone = c.chart_timezone;
    clock.session = c.session;
    // The strategy asks the same for a run over all bars, with the same hours.
    const auto ends_early = [&c](std::int64_t seconds) {
        return pineforge::session_grid_policy::opens_in_break(c.session, c.timezone, seconds * 1000);
    };
    if (!capabilities_receipt.empty()) {
        require_close_only_capabilities(capabilities_receipt,
                                       confirmed_bar_receipt,
                                       c.mode, c.input_tf, c.script_tf,
                                       c.overrides,
                                       strategy.tells_requested_periods(), ends_early);
        // A native configuration states its rate. Elsewhere the engine knows whether it was given one.
        // Closed bars take rates that change, ticks one rate that holds at every time.
        const bool has_rate = c.native.present || (strategy.has_current_engine_layout &&
            pineforge::as_strategy(strategy.state)
                ->has_account_currency_fx_at(c.mode == "bars" ? warmup.back().timestamp
                                                              : std::numeric_limits<std::int64_t>::min()));
        require_account_rate(capabilities_receipt, symbol_currency(c), has_rate);
        if (declares_switch(capabilities_receipt, "calc_on_every_tick"))
            strategy.calculate_on_each_trade();
        for (const auto& idle : idle_switches(capabilities_receipt))
            std::cerr << "pineforge-live: notice: " << idle << '\n';
    } else if (!c.native.present && !strategy.has_current_engine_layout) {
        // The engine of this version holds the script's own number. Any other library has to know it.
        require_fill_limits(settings_receipt, c.overrides);
    }
    clock.session_corrections = c.input_symbol.session_corrections;
    clock.session_holidays = c.input_symbol.session_holidays;
    if (c.closing_prints) clock.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS;
    require_native_warmup(clock, warmup);
    std::string deployment = run_identity(c, artifacts, warmup.back().timestamp);
    if (c.native.present && c.native_limit_fill_penetration_ticks > 0)
        deployment = sha256_hex(deployment + ":limit-fill-penetration-ticks-v1:" +
                                std::to_string(c.native_limit_fill_penetration_ticks));
    deployment = bind_deployment_identity(deployment, settings_receipt, capabilities_receipt,
                                          c.routing.routed, c.routing.file_identity, confirmed_bar_receipt);
    // The opt-in changes immutable report payloads, so replay must use the
    // same interval. The default keeps the historical deployment identity.
    if (c.ratio_interval > 1)
        deployment = sha256_hex(deployment + ":ratio-interval-v1:" + std::to_string(c.ratio_interval));
    if (c.order_events)
        deployment = sha256_hex(deployment + ":order-events-v1");
    const auto warmup_end = warmup.back().timestamp;
    Cursor cursor;
    cursor.bar_timestamp = warmup_end;
    if (c.chart_clock) {
        // The strategy warms up on whole chart bars, and the rest of the rows waits for the feed.
        // The usual hours alone tell the last one's end: a day listed later must not move it.
        pineforge::SymInfo usual;
        usual.timezone = c.input_symbol.timezone;
        usual.session = c.input_symbol.session;
        std::size_t whole = 0;
        auto before = warmup.front().timestamp;
        for (const auto bar : warmup) {
            gather(c, usual, cursor.chart_bar, before, bar, [] { return false; },
                   [&](const pf_bar_t& chart) { warmup[whole++] = chart; });
            before = bar.timestamp;
        }
        if (!whole)
            throw std::runtime_error("warmup requires at least one bar");
        warmup.resize(whole);
    }
    OrderEventTracker order_event_tracker;
    // The state's hash, once the ledger has taken it and until the next input. A save takes this one.
    std::optional<std::uint64_t> taken_hash;
    LiveState live{
        strategy.has_current_engine_layout ? pineforge::as_strategy(strategy.state) : nullptr,
        artifacts.library, deployment, [&] { return taken_hash ? *taken_hash : strategy.state_hash(); },
        cursor, order_event_tracker};
    try {
        // A switched PineStrategyHost is native-bound but owns its run spec
        // through prepare_native_begin.  Let that provider admit the stream
        // when the CLI uses ordinary source settings; strict native modules
        // still refuse at begin if no external configuration was supplied.
        if (!saved.load(live, warmup, c.input_tf, c.script_tf)) strategy.begin(c, warmup);
    } catch (const std::runtime_error& error) {
        const std::string text = error.what();
        if (!c.native.present
            && text.find("native stream_begin requires Ready") != std::string::npos) {
            throw std::runtime_error("native strategy requires --native-config");
        }
        if (c.native.present
            && (text.find("Pine native adapter failed to configure projected run spec")
                    != std::string::npos
                || text.find("configure refused while ready") != std::string::npos
                || text.find("native host already failed") != std::string::npos)) {
            throw std::runtime_error("native-config requires NativeMarketV1");
        }
        throw;
    }
    // The run has registered the periods that come from inputs. No ledger exists yet.
    if (strategy.tells_requested_periods())
        require_requested_periods(strategy.requested_periods(), confirmed_bar_receipt, c.script_tf, ends_early);
    // A Pine strategy keeps its own copy of the bars and a native module keeps
    // none. The runner reads only the time of the last one from here on.
    std::vector<pf_bar_t>().swap(warmup);
    if (c.order_events && !saved.loaded())
        order_event_tracker.sync_after_warmup(
            *static_cast<pineforge::NativeStrategyHost*>(
                pineforge::as_strategy(strategy.state)));
    ControlDirectory controls(c.control_dir);
    LedgerOptions ledger_options;
    ledger_options.report_checkpoint_interval = c.checkpoint_interval;
    // The window and the memory limit also stream large checkpoints when
    // the first report was small enough to fit in one frame.
    const bool report_in_files = window_retention || counted;
    ledger_options.stream_large_checkpoints = report_in_files;
    // A spool file that later cannot be created or written (a full disk, a
    // file-size limit) keeps its rows in memory, as 1.13.0 kept them all; the
    // run goes on with the same bytes and says so once.
    pineforge::live::report_spool_failure_handler().store(+[](const std::string& cause) {
        std::cerr << "pineforge-live: warning: the live report's settled rows stay in memory: "
                  << cause << '\n';
    });
#ifdef PINEFORGE_TEST_PROGRAM
    // The bytes that one spool file may hold in a test.
    if (const char* limit = std::getenv("PINEFORGE_LIVE_TEST_SPOOL_FILE_LIMIT"); limit && *limit) {
        const std::string text(limit);
        if (text.size() > 18 || text.find_first_not_of("0123456789") != std::string::npos)
            throw std::invalid_argument("PINEFORGE_LIVE_TEST_SPOOL_FILE_LIMIT must be a byte count");
        pineforge::live::report_spool_file_limit().store(std::stoull(text));
    }
#endif
    Ledger ledger = [&] {
        try {
            return Ledger(c.ledger, deployment, c.max_ledger_bytes, ledger_options);
        } catch (const LedgerCannotGoOn&) {
            // Whoever goes from here to a new ledger would never hear of an order that was on its way.
            try { if (!c.routing.targets.empty()) last_words = stopped_words(c.ledger); }
            catch (...) { last_words_unknown = true; }
            throw;
        }
    }();
    ServiceFile service(c.status_file, c.status_interval * 1000);
    ledger.bind_routing(c.routing.stored_document());
    bool sending = false, storage_stop = false;
    struct AtTheEnd {
        std::function<std::string()> words;
        ~AtTheEnd() {
            try { last_words = words(); }
            catch (...) { last_words_unknown = true; }
        }
    } at_the_end{[&] {
        const auto told = undelivered_words(ledger, c.ledger, c.routing, deployment, !sending && !stopped ? Moment::NotBegun
            : storage_stop ? Moment::LedgerFull : Moment::Stopped);
        return told.empty() && sending && !c.routing.targets.empty() ? kNoneMissing : told;
    }};
    // All modes fold the same carried patches. Only cumulative output, legacy
    // verification and checkpoint equality need to serialize the document.
    // Rows the report has settled leave the process in every mode: they go to
    // anonymous spool files beside the ledger. Only the opt-in window and the
    // memory limit also move the curve to a scratch file there; a default run
    // keeps it in memory, as 1.13.0 did.
    auto report_scratch = report_directory(c);
    try {
        ReportSpool probe(report_scratch); // Can this directory hold an unnamed file?
    } catch (const std::exception& error) {
        if (counted) throw;
        // The recovery fold can already have warned about the same refusal.
        if (!pineforge::live::report_spool_failure_reported().exchange(true))
            std::cerr << "pineforge-live: warning: the live report's settled rows stay in memory: "
                      << error.what() << '\n';
        report_scratch.clear();
    }
    // O_TMPFILE and mkstemp both work on a memory filesystem, so the probe
    // above admits it; the spooled rows then sit in RAM as page cache. Say so,
    // as the curve's warning below does (the curve scratch refuses it).
    if (!report_scratch.empty()) {
        if (const char* backing = memory_filesystem(report_scratch))
            std::cerr << "pineforge-live: warning: the live report's settled rows stay in memory: "
                      << "the ledger's directory is on " << backing << '\n';
    }
    ReportDeltas report_deltas(true, c.report_jsonl == ReportJsonlMode::DeltaV2, c.chart_timezone,
                               report_scratch);
    std::unique_ptr<pineforge::LiveReportAccumulator> accumulator;
    if (report_in_files) {
        if (report_scratch.empty()) {
            std::cerr << "pineforge-live: warning: the live report's equity curve stays in memory: "
                      << "the ledger's directory cannot hold scratch files\n";
        } else {
            try {
                accumulator = std::make_unique<pineforge::LiveReportAccumulator>(c.ratio_interval,
                    report_scratch, pineforge::as_strategy(strategy.state));
            } catch (const std::exception& error) {
                if (counted) throw;
                // The engine's scratch needs a disk-backed directory. A ledger on a
                // memory filesystem keeps the curve where it always was.
                std::cerr << "pineforge-live: warning: the live report's equity curve stays in memory: "
                          << error.what() << '\n';
            }
        }
    }
    if (!accumulator) accumulator = std::make_unique<pineforge::LiveReportAccumulator>(c.ratio_interval);
    auto& report_accumulator = *accumulator;
    live.reader = accumulator.get();
    if (saved.loaded()) report_accumulator.go_on_from(saved.reader_place());
    auto recorded = ledger.input_count();
    const auto verify_report = [&](std::uint64_t report_cursor,
                                   std::optional<std::uint64_t> replay_hash,
                                   const std::string& stored = std::string{},
                                   std::optional<std::uint64_t> checkpoint = std::nullopt) {
        // A finite feed can have forced a non-periodic final boundary. Its
        // immutable freshness marker supplies that same boundary on replay.
        bool final_input = false;
        const bool compare_report = !checkpoint || report_cursor >= *checkpoint;
        if (c.ratio_interval > 1 && !stored.empty()) {
            if (const auto as_of = stored_report_ratio_cursor(stored, compare_report))
                final_input = *as_of == report_cursor;
        } else if (!stored.empty() && report_cursor < recorded) {
            // The committed delta states the four ratios. Computing them would
            // walk the whole equity curve at every replayed input, so only the
            // newest input's are computed. A whole report of an older ledger
            // has no fields and is computed as well.
            if (const auto delta = parse_json(stored); delta.find("fields"))
                replay_ratios(delta, report_accumulator.committed_ratios(report_cursor));
        }
        const auto payload = cumulative_report(strategy, deployment, report_cursor, report_deltas,
                                               report_accumulator, replay_hash, final_input);
        if (compare_report)
            ledger.verify_report(report_cursor, payload, [&] { return report_deltas.full_json(); });
        if (checkpoint && report_cursor == *checkpoint)
            ledger.verify_report_checkpoint(report_cursor,
                [&](ReportByteSink& sink) { report_deltas.write_full(sink); });
    };
    const ReportPayloadSource whole_report = [&](ReportByteSink& sink) { report_deltas.write_full(sink); };
    saved.begin_replay();
    if (strategy.has_current_engine_layout) {
        // The warm-up's trades, equity points and state hashes pass through one at
        // a time, and the ledger reads the text from the spooled rows.
        report_deltas.begin([&](const pineforge::report::LiveReportVisitor& visitor) {
            return report_accumulator.visit_update(
                *pineforge::as_strategy(strategy.state), saved.inputs(), visitor);
        }, deployment, [&] { return *(taken_hash = strategy.state_hash()); }, saved.inputs());
        if (saved.loaded())
            saved.compare(saved.inputs() ? ledger.input(saved.inputs() - 1) : std::nullopt, whole_report);
        if (!saved.inputs()) ledger.verify_first_report(
            [&](pineforge::live::ReportByteSink& sink) { report_deltas.write_first(sink); },
            [&] { return report_deltas.full_json(); });
    } else {
        verify_report(0, std::nullopt);
    }
    std::optional<CheckpointDiagnostic> checkpoint_diagnostic;
    const auto note_checkpoint_diagnostic = [&](std::optional<CheckpointDiagnostic> diagnostic) {
        if (!diagnostic || (checkpoint_diagnostic &&
            checkpoint_diagnostic->code == diagnostic->code &&
            checkpoint_diagnostic->cursor == diagnostic->cursor &&
            checkpoint_diagnostic->count == diagnostic->count)) return false;
        checkpoint_diagnostic = std::move(diagnostic);
        log_checkpoint_diagnostic(checkpoint_diagnostic);
        return true;
    };
    note_checkpoint_diagnostic(ledger.checkpoint_diagnostic());
    std::optional<std::uint64_t> verified_report_checkpoint;
    try {
        verified_report_checkpoint = ledger.verified_report_checkpoint(recorded, saved.inputs());
    } catch (const CheckpointFailure& failure) {
        note_checkpoint_diagnostic(CheckpointDiagnostic{
            failure.code(), failure.cursor(), failure.what()});
        verified_report_checkpoint.reset();
    }
    // A legacy ledger can acquire missing reports during replay. Its newest
    // stored cursor stays ahead of the loop until the first new high.
    auto latest_report = ledger.report_cursor();
    auto recovering = Json::object({{"deployment", Json::string(deployment)}, {"state", Json::string("recovering")},
        {"checkpoint_diagnostic", checkpoint_diagnostic_json(checkpoint_diagnostic)},
        {"ready", Json::boolean(false)}, {"readiness", Json::object({
            {"validated_strategy_warmup", Json::boolean(true)}, {"recovered_ledger", Json::boolean(false)},
            {"verified_source_prefix", Json::boolean(false)}, {"no_unhealed_input_gap", Json::boolean(true)},
            {"storage_below_budget", Json::boolean(!c.max_ledger_bytes || ledger_bytes(c.ledger) <= c.max_ledger_bytes)}})},
        {"metrics", Json::object({{"committed_input", num(recorded)}, {"last_seq", Json{}},
            {"source_timestamp_ms", Json{}}, {"source_lag_ms", Json{}}, {"feed_idle_ms", Json{}}, {"queue_bytes", num(0)},
            {"ledger_bytes", num(ledger_bytes(c.ledger))}, {"report_cursor", num(latest_report)}, {"targets", Json::object({})}})}});
    recovering.members["metrics"].members["ledger_storage"] =
        LedgerObservability(c.ledger, c.ledger_warn_fraction, false).sample(recorded);
    service.publish(recovering, true);
    bool ledger_final = false;
    Json last_feed_input;
    for (std::uint64_t i = saved.inputs(); i < recorded; ++i) {
        if (stopped)
            return 0;
        auto row = ledger.replay_input(i);
        if (!row)
            throw std::runtime_error("ledger input hole");
        if (i + 1 == recorded)
            ledger_final = row->canonical_json == kStreamEndRecord;
        auto parsed_input = parse_json(row->canonical_json);
        std::vector<Event> events;
        cursor.recorded_hash = row->state_hash;
        taken_hash.reset();
        try {
            if (c.order_events) {
                events = apply_record_with_order_events(
                    strategy, c, cursor, parsed_input, deployment, order_event_tracker);
            } else {
                apply_record(strategy, c, cursor, parsed_input);
                events = actions(strategy, c, deployment);
            }
        } catch (const InputGap& gap) {
            // A one-minute ledger of 1.16.0 can hold minutes of a closed market.
            throw LedgerCannotGoOn(std::string(gap.what()) + " (the ledger holds this bar and cannot go on: begin a new one)",
                ". If you have named a day off or a short day since, one that was over already, take that out again and start the old line");
        }
        const auto state_hash = strategy.state_hash();
        taken_hash = state_hash;
        if (row->state_hash != std::to_string(state_hash) ||
            events.size() != row->events.size())
            throw LedgerCannotGoOn("native replay state/action count mismatch", kReplayDiffers);
        for (std::size_t k = 0; k < events.size(); ++k)
            if (events[k].id != row->events[k].id || events[k].payload != row->events[k].payload ||
                events[k].target_id != row->events[k].target_id || events[k].delivery_id != row->events[k].delivery_id)
                throw LedgerCannotGoOn("native replay order-action mismatch", kReplayDiffers);
        verify_report(i + 1, state_hash, row->report_json, verified_report_checkpoint);
        strategy.clear(strategy.state);
        if (!ledger_final && recorded - i <= 2) last_feed_input = std::move(parsed_input);
        if (i + 1 > latest_report) {
            latest_report = i + 1;
            recovering.members["metrics"].members["report_cursor"] = num(latest_report);
        }
        service.publish(recovering);
    }
    cursor.recorded_hash.clear();
    // Of a run that goes on from its saved state the last input isn't played again.
    const auto feed_inputs = ledger_final ? recorded - 1 : recorded;
    if (feed_inputs && saved.inputs() >= feed_inputs)
        last_feed_input = parse_json(ledger.input(feed_inputs - 1)->canonical_json);
    // Ahead of each save, which keeps the engine's list as it was read last.
    EngineWarnings engine_warnings;
    engine_warnings.say(strategy);
    saved.go_on(live, recorded);
    // A run that has ended can't go on, so its state is of no use.
    if (!ledger_final) saved.save_now(live, recorded, whole_report);
    std::uint64_t feed_recorded = ledger_final ? recorded - 1 : recorded;
    ledger.checkpoint_recovered_report(recorded);
    if (c.from_input > feed_recorded)
        throw std::runtime_error("from-input skips unrecorded inputs");
    std::string held;
    if (strategy.has_current_engine_layout) {
        // The lots that the warmup and the recorded inputs leave open, oldest first.
        static_cast<const pineforge::NativeStrategyHost*>(
            pineforge::as_strategy(strategy.state))->native_visit_open_lots(
                std::numeric_limits<double>::quiet_NaN(), &held,
                [](void* context, const pineforge::NativeOpenLotView& lot) {
                    auto& text = *static_cast<std::string*>(context);
                    const bool is_long = lot.signed_units > 0;
                    if (!text.empty()) text += "; ";
                    text += (is_long ? "long " : "short ") +
                            number_text(is_long ? lot.signed_units : -lot.signed_units) + " at " +
                            number_text(lot.entry_price) + ' ' + Json::quote(lot.entry_label);
                });
        if (held.empty()) held = "nothing";
        std::cerr << "pineforge-live: notice: before the first new input the strategy holds " + held + '\n';
    }
    // An exit that comes hours later can't be named here. Whoever has mistyped the ledger's name can see it by this line.
    if (!recorded && !c.routing.targets.empty())
        std::cerr << "pineforge-live: notice: " << c.ledger << " is a new ledger. Before its first order leaves, your account has to "
                     "hold what the strategy holds by your history" << (held.empty() ? "" : ": " + held) << ".\n";
    std::uint64_t processed = 0, replayed_prefix = 0;
    if (!c.routing.targets.empty()) std::cerr << what_the_program_has_to_do(c.routing);
    if (c.routing.routed && c.explicit_flags.count("--max-attempts"))
        std::cerr << "pineforge-live: notice: --max-attempts does nothing beside a routes file: its \"transport_retries\" counts\n";
    // A trade has its own time, a bar the time of its close. A line with several of them has that of its newest one, for the
    // feed is that far, or that of its oldest one: nobody can say out of which an order came, and one old price makes it late.
    const auto source_time = [&](const Json& record, bool oldest) {
        const auto one = [&](const Json& event) {
            return event.at("type").text() == "bar"
                ? static_cast<std::uint64_t>(input_close(c, event.at("bar").at("ts_open").integer<std::int64_t>()))
                : event.at("ts").integer<std::uint64_t>();
        };
        if (record.at("type").text() != "batch") return one(record);
        std::uint64_t time = oldest ? UINT64_MAX : 0;
        for (const auto& event : record.at("events").items) time = oldest ? std::min(time, one(event)) : std::max(time, one(event));
        return time;
    };
    const auto history_ends = static_cast<std::uint64_t>(input_close(c, warmup_end));
    // An order from before this start is late, and another ledger can have sent it already: it is named, and waits. Here
    // those that wait in the ledger, further on those that the feed brings out of prices from before the start. A short stop
    // alone changes nothing: from a ledger that has sent before, what is younger than a minute leaves at once. From one that
    // hasn't, what comes with the first new trade is old, too: a bar of the history has decided it, and an earlier trade can
    // have carried it out. A bar that closes behind the start leaves no such question, for a feed can't leave one out.
    const bool names_old = !c.routing.targets.empty() && pause_seconds();
    if (!c.routing.targets.empty()) std::cerr << pause_told();
    bool short_stop = names_old && ledger.has_sent(), first_trade = names_old && !short_stop && c.mode == "ticks";
    const auto is_old = [&](std::uint64_t time) {
        if (time > begun_at || (short_stop && begun_at < time + 60'000)) return false;
        short_stop = false;
        return true;
    };
    const auto price_time = [&](std::uint64_t place) {
        const auto index = ledger.input_index(place);
        const auto record = parse_json(ledger.input(index)->canonical_json);
        if (record.at("type").text() != "stream_end") return source_time(record, true);
        // The end of the stream has no time of its own, but that of the last price in front of it.
        return index ? source_time(parse_json(ledger.input(index - 1)->canonical_json), false) : history_ends;
    };
    std::uint64_t first_waiting = 0;
    if (names_old) for (const auto& entry : c.routing.targets)
        ledger.visit_undelivered(entry.first, 1, [&](const UndeliveredAction& order) {
            if (order.taken || !order.unsent || order.maybe_arrived || order.requests) return true;
            first_waiting = first_waiting ? std::min(first_waiting, order.ordinal) : order.ordinal;
            return false;
        });
    const bool late = first_waiting && is_old(std::min(begun_at, price_time(first_waiting)));
    const bool pause = names_old && (may_arrive_twice(ledger, c.routing) || late);
    std::cerr << undelivered_words(ledger, c.ledger, c.routing, deployment, pause ? Moment::Pause : Moment::Start,
                                   [&](std::uint64_t place) { return price_text(price_time(place), market_clock(c, price_time(place))); });
    const auto pause_ends = std::chrono::steady_clock::now() + std::chrono::seconds(pause ? pause_seconds() : 0);
    while (!stopped && std::chrono::steady_clock::now() < pause_ends) {
        service.heartbeat();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    sending = true; // but nothing leaves if a stop has come: a sender that begins stopped ends at once
    std::uint64_t last_order = names_old ? ledger.last_order() : 0;
    OldOrders old_orders;
    if (names_old) old_orders = {old_words, std::chrono::seconds(pause_seconds()), last_order};
    DeliveryWorker delivery(ledger, c.routing.delivery, std::move(targets), std::nullopt,
                            [] { return stopped != 0; }, c.control_dir, deployment, std::move(old_orders));
    // Before these orders are committed: from then on the sender sees them.
    const auto tell_the_sender = [&](const std::vector<Event>& events, bool with_a_price, const auto& price_from) {
        if (!names_old) return;
        const bool decided_before = first_trade;
        if (with_a_price) first_trade = false;
        last_order += events.size();
        const auto orders = std::count_if(events.begin(), events.end(), [](const Event& event) { return event.target_id.has_value(); });
        if (!orders) return;
        const std::uint64_t time = price_from();
        if (decided_before || is_old(time))
            delivery.old_orders(last_order, static_cast<std::uint64_t>(orders), time, [&] { return market_clock(c, time); });
    };
    const auto has_a_price = [](const Json& record) {
        const auto* events = record.find("events");
        const auto price = [](const Json& event) { return event.at("type").text() != "time"; };
        return events ? std::any_of(events->items.begin(), events->items.end(), price) : price(record);
    };
    bool prefix_verified = feed_recorded == 0 || c.from_input == feed_recorded;
    std::uint64_t source_timestamp = history_ends;
    std::uint64_t intake_bytes = 0;
    if (feed_recorded) source_timestamp = source_time(last_feed_input, false);
    last_feed_input = {};
    // Arrival age includes processing; it is independent of the stdin deadline clock.
    std::optional<std::chrono::steady_clock::time_point> feed_last_input;
    const auto note_feed_input = [&] { feed_last_input = std::chrono::steady_clock::now(); };
    LedgerObservability ledger_observability(c.ledger, c.ledger_warn_fraction);
    auto last_pulse = std::chrono::steady_clock::time_point{};
    std::string last_state;
    std::string last_storage_state;
    bool last_ready = false;
    const auto pulse = [&](bool force = false) {
        const bool checkpoint_changed = note_checkpoint_diagnostic(ledger.checkpoint_diagnostic());
        if (!service.enabled() && !c.max_ledger_bytes) return;
        service.heartbeat();
        const auto clock = std::chrono::steady_clock::now();
        const auto bytes = c.max_ledger_bytes ? ledger_bytes(c.ledger) : 0;
        if (c.max_ledger_bytes && bytes > c.max_ledger_bytes) storage_stop = true;
        if (!service.enabled()) return;
        const std::string state = storage_stop ? "storage_budget" : stopped ? "draining" : "running";
        const bool ready = prefix_verified && !storage_stop && !stopped;
        auto storage = ledger_observability.sample(ledger.input_count());
        const auto storage_state = storage.at("state").text();
        const bool changed = state != last_state || ready != last_ready || checkpoint_changed ||
            storage_state != last_storage_state;
        if (!force && !changed && clock - last_pulse < std::chrono::seconds(c.status_interval)) return;
        last_pulse = clock;
        last_state = state;
        last_ready = ready;
        last_storage_state = storage_state;
        const auto now = wall_time_ms();
        auto pending = parse_json(ledger.delivery_metrics_json(now));
        for (const auto& [name, target] : c.routing.targets) {
            (void)target;
            if (!pending.members.count(name)) pending.members[name] = Json::object({
                {"pending_count", num(0)}, {"oldest_age_ms", Json{}}});
        }
        service.publish(Json::object({{"deployment", Json::string(deployment)},
            {"state", Json::string(state)},
            {"checkpoint_diagnostic", checkpoint_diagnostic_json(checkpoint_diagnostic)},
            {"ready", Json::boolean(ready)},
            {"readiness", Json::object({{"validated_strategy_warmup", Json::boolean(true)},
                {"recovered_ledger", Json::boolean(true)}, {"verified_source_prefix", Json::boolean(prefix_verified)},
                {"no_unhealed_input_gap", Json::boolean(true)}, {"storage_below_budget", Json::boolean(!storage_stop)}})},
            {"metrics", Json::object({{"committed_input", num(ledger.input_count())},
                {"last_seq", cursor.seen_tick ? num(cursor.tick_seq) : Json{}},
                {"source_timestamp_ms", num(source_timestamp)}, {"source_lag_ms", num(now > source_timestamp ? now - source_timestamp : 0)},
                {"feed_idle_ms", feed_last_input ? num(static_cast<std::uint64_t>(
                    std::max<std::chrono::milliseconds::rep>(0, std::chrono::duration_cast<std::chrono::milliseconds>(clock - *feed_last_input).count()))) : Json{}},
                {"queue_bytes", num(intake_bytes + delivery.queue_bytes())}, {"ledger_bytes", num(c.max_ledger_bytes ? bytes : ledger_bytes(c.ledger))},
                {"ledger_storage", std::move(storage)},
                {"control_errors", num(delivery.control_errors())},
                {"report_cursor", num(ledger.report_cursor())}, {"targets", std::move(pending)}})}}), force || changed);
    };
    pulse(true);
    auto consume_message = [&](const std::string &message, std::uint64_t &index, bool final_input = false) {
        delivery.check();
        auto frame = feed_record(message);
        auto canonical = frame.dump();
        if (ledger_final && index >= feed_recorded)
            throw FinalLedgerError("this ledger is final: its stream ended after input " +
                                   std::to_string(feed_recorded) + "; start a new ledger to continue");
        if (auto previous = ledger.input(index)) {
            if (previous->canonical_json != canonical)
                throw LedgerCannotGoOn("input conflicts with committed prefix", ": input " + std::to_string(index) + " of the feed "
                    "isn't the one that this ledger holds. Put the old feed back and start the same line again, or begin anew");
            ++replayed_prefix;
        } else {
            const auto committed_feed = ledger_final ? ledger.input_count() - 1 : ledger.input_count();
            if (index != committed_feed) {
                service.input_gap();
                throw InputGap("input sequence is not contiguous");
            }
            // The entire feed message advances in memory before one
            // input/state/outbox transaction. Failure discards this instance;
            // interruption and delivery begin only after every event commits.
            std::vector<Event> events;
            taken_hash.reset();
            const auto begun = std::chrono::steady_clock::now();
            try {
                if (c.order_events) {
                    events = apply_record_with_order_events(
                        strategy, c, cursor, frame, deployment, order_event_tracker);
                } else {
                    apply_record(strategy, c, cursor, frame);
                    events = actions(strategy, c, deployment);
                }
            } catch (const InputGap& gap) {
                service.input_gap();
                if (gap.another_run) throw LedgerCannotGoOn(gap.what() + gap.here);
                throw std::runtime_error(gap.what() + gap.here);
            }
            const auto calculation = std::chrono::steady_clock::now() - begun;
            tell_the_sender(events, has_a_price(frame), [&] { return source_time(frame, true); });
            const bool last = final_input || (c.max_events && processed + 1 >= c.max_events);
            auto report = cumulative_report(strategy, deployment, index + 1, report_deltas,
                report_accumulator, std::nullopt, last, [&](std::uint64_t hash, const std::string& payload) {
                    ledger.commit_input(index, canonical, hash, events, payload);
                    taken_hash = hash;
                });
            strategy.clear(strategy.state);
            ++processed;
            source_timestamp = source_time(frame, false);
            if (c.report_jsonl == ReportJsonlMode::Full) {
                write_cumulative_line(report_deltas);
            } else if (c.report_jsonl != ReportJsonlMode::Off) {
                // The committed patch is a JSON object. Add the stream
                // cursor without reparsing its rows as a bounded input frame.
                std::cout << "{\"input_cursor\":" << num(index + 1).dump() << ','
                          << std::string_view(report).substr(1);
                std::cout << '\n' << std::flush;
                if (!std::cout) throw std::runtime_error("report-jsonl stdout write failed; committed input remains durable");
            }
            engine_warnings.say(strategy);
            saved.behind_input(live, index + 1, whole_report, calculation);
        }
        ++index;
        if (index >= feed_recorded) prefix_verified = true;
        pulse();
    };
    auto consume = [&](std::istream &in, std::uint64_t start, bool full_snapshot) {
        std::string row;
        std::uint64_t index = start;
        while (!stopped && !storage_stop && line(in, row)) {
            if (c.feed_url.empty()) note_feed_input();
            if (blank(row))
                continue;
            bool last = false;
            if (c.ratio_interval > 1 && (c.feed_url.empty() || c.check)) {
                // File/string streams can reveal EOF without delaying intake
                // from a live pipe or socket. Whitespace is insignificant JSON.
                in >> std::ws;
                last = in.peek() == std::char_traits<char>::eof();
            }
            consume_message(row, index, last);
            if (c.max_events && processed >= c.max_events)
                break;
        }
        if (full_snapshot && !stopped && !storage_stop && !(c.max_events && processed >= c.max_events) &&
            index < feed_recorded)
            throw LedgerCannotGoOn("input snapshot omits committed prefix", ": the feed has " + std::to_string(index) + " of the " +
                std::to_string(feed_recorded) + " inputs that this ledger holds. Put the old feed back and start the same line "
                "again, or begin anew");
    };
    const auto refresh_final_report = [&] {
        // EOF, stop and budget refusal can reveal the final cursor after its
        // commit. Refresh last, without a ledger write. A refused input has
        // advanced the engine, so only its committed document is usable.
        const auto final_cursor = ledger.input_count();
        if (!strategy.has_current_engine_layout || c.ratio_interval <= 1) return;
        const auto final_report = storage_stop || c.report_jsonl == ReportJsonlMode::DeltaV2
            ? report_deltas.final_ratio_refresh()
            : report_accumulator.ratios_as_of_input() != final_cursor
                ? cumulative_report(strategy, deployment, final_cursor,
                    report_deltas, report_accumulator, std::nullopt, true) : std::string{};
        if (!final_report.empty() && c.report_jsonl == ReportJsonlMode::Full) {
            write_cumulative_line(report_deltas);
        } else if (!final_report.empty() && c.report_jsonl != ReportJsonlMode::Off) {
            std::cout << "{\"input_cursor\":" << num(final_cursor).dump() << ','
                      << std::string_view(final_report).substr(1);
            std::cout << '\n' << std::flush;
            if (!std::cout) throw std::runtime_error("report-jsonl stdout write failed; committed input remains durable");
        }
    };
    try {
        if (c.feed_url.empty()) {
            if (c.feed == "-") {
                std::uint64_t index = c.from_input;
                std::string pending;
                char buffer[65536];
                auto last_data = std::chrono::steady_clock::now();
                auto message_started = last_data;
                while (!stopped && !storage_stop && !(c.max_events && processed >= c.max_events)) {
                    delivery.check();
                    intake_bytes = pending.size();
                    pulse();
                    if (storage_stop) break;
                    const auto now = std::chrono::steady_clock::now();
                    // Convert elapsed time, so large unsigned bounds never narrow.
                    const auto idle_seconds = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::seconds>(now - last_data).count());
                    const auto message_seconds = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::seconds>(now - message_started).count());
                    if ((c.feed_idle_timeout && idle_seconds >= c.feed_idle_timeout) ||
                        (c.feed_message_timeout && !pending.empty() && message_seconds >= c.feed_message_timeout))
                        throw std::runtime_error("native stdin idle or message timeout");
                    pollfd fd{STDIN_FILENO, POLLIN, 0};
                    int rc = poll(&fd, 1, 100);
                    if (rc < 0) {
                        if (errno == EINTR)
                            continue;
                        throw std::runtime_error("stdin poll failed");
                    }
                    if (!rc)
                        continue;
                    if (stopped) break;
                    auto n = read(STDIN_FILENO, buffer, sizeof buffer);
                    if (n < 0) {
                        if (errno == EINTR)
                            continue;
                        throw std::runtime_error("stdin read failed");
                    }
                    if (stopped) break;
                    if (!n) {
                        if (!blank(pending))
                            consume_message(pending, index, true);
                        break;
                    }
                    last_data = std::chrono::steady_clock::now();
                    feed_last_input = last_data;
                    if (pending.empty()) message_started = last_data;
                    pending.append(buffer, static_cast<std::size_t>(n));
                    bool consumed = false;
                    for (;;) {
                        auto end = pending.find('\n');
                        if (end == std::string::npos)
                            break;
                        if (end > MAX_FRAME)
                            throw std::runtime_error("input line exceeds 1 MiB");
                        auto message = pending.substr(0, end);
                        pending.erase(0, end + 1);
                        intake_bytes = pending.size();
                        message_started = std::chrono::steady_clock::now();
                        if (!blank(message)) {
                            consume_message(message, index);
                            consumed = true;
                        }
                        if (stopped || storage_stop || (c.max_events && processed >= c.max_events))
                            break;
                    }
                    if (pending.size() > MAX_FRAME)
                        throw std::runtime_error("input line exceeds 1 MiB");
                    // Feed deadlines count waiting, excluding the consume pass.
                    last_data = std::chrono::steady_clock::now();
                    if (consumed && !pending.empty()) message_started = last_data;
                }
            } else {
                std::ifstream input(c.feed);
                if (!input)
                    throw std::runtime_error("cannot open feed");
                consume(input, c.from_input, true);
            }
        } else if (c.feed_url.rfind("ws://", 0) == 0 || c.feed_url.rfind("wss://", 0) == 0) {
            const auto feed = feed_http_options(c.feed_url, c.allow_http, true, c.feed_connect_timeout,
                                                c.feed_idle_timeout, c.feed_message_timeout);
            std::string subscription =
                c.subscribe_path.empty() ? "" : read_file(c.subscribe_path, MAX_FRAME);
            std::uint64_t index = c.from_input;
            receive_websocket(
                feed, subscription,
                [&](std::string_view bytes) {
                    note_feed_input();
                    consume_message(std::string(bytes), index);
                    return !stopped && !storage_stop && !(c.max_events && processed >= c.max_events);
                },
                [&] { delivery.check(); pulse(); return stopped != 0 || storage_stop; },
                [&](std::size_t bytes) { intake_bytes = bytes; }, note_feed_input);
        } else {
            const auto feed = feed_http_options(c.feed_url, c.allow_http, false, c.feed_connect_timeout,
                                                c.feed_idle_timeout, c.feed_message_timeout);
            do {
                delivery.check();
                pulse();
                if (storage_stop || stopped) break;
                auto snapshot = get_feed_snapshot(feed, [&] { pulse(); return stopped != 0 || storage_stop; },
                    note_feed_input);
                std::istringstream input(snapshot);
                consume(input, 0, true);
                recorded = ledger.input_count();
                feed_recorded = ledger_final ? recorded - 1 : recorded;
                if (c.check || stopped || storage_stop || (c.max_events && processed >= c.max_events))
                    break;
                for (long n = 0; n < c.poll_ms && !stopped; n += 100) {
                    delivery.check();
                    pulse();
                    if (storage_stop) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            } while (!stopped && !storage_stop);
        }
        if (!ledger_final) saved.save_now(live, ledger.input_count(), whole_report);
        if (c.feed_complete && !ledger_final && strategy.end && !stopped && !storage_stop
            && !(c.max_events && processed >= c.max_events)) {
            const std::uint64_t end_index = ledger.input_count();
            const Json end_frame = Json::object({{"type", Json::string("stream_end")}});
            const std::string end_canonical = kStreamEndRecord;
            std::vector<Event> events;
            if (c.order_events) {
                events = apply_record_with_order_events(
                    strategy, c, cursor, end_frame, deployment, order_event_tracker);
            } else {
                apply_record(strategy, c, cursor, end_frame);
                events = actions(strategy, c, deployment);
            }
            tell_the_sender(events, false, [&] { return source_timestamp; });
            auto report = cumulative_report(strategy, deployment, end_index + 1, report_deltas,
                report_accumulator, std::nullopt, true, [&](std::uint64_t hash, const std::string& payload) {
                    ledger.commit_input(end_index, end_canonical, hash, events, payload);
                });
            strategy.clear(strategy.state);
            engine_warnings.say(strategy, true);
            ledger_final = true;
            if (c.report_jsonl == ReportJsonlMode::Full) {
                write_cumulative_line(report_deltas);
            } else if (c.report_jsonl != ReportJsonlMode::Off) {
                std::cout << "{\"input_cursor\":" << num(end_index + 1).dump() << ','
                          << std::string_view(report).substr(1);
                std::cout << '\n' << std::flush;
                if (!std::cout) throw std::runtime_error("report-jsonl stdout write failed; committed input remains durable");
            }
        }
        refresh_final_report();
        if (stopped || storage_stop) delivery.limit_drain();
        delivery.finish(false);
    } catch (const LedgerBudgetExceeded& error) {
        // The strategy may already have advanced in memory. Stop this instance;
        // restart replays only the input transactions that were admitted.
        storage_stop = true;
        try { delivery.finish(true); } catch (...) {}
        std::cerr << "pineforge-live: " << error.what() << '\n';
        // A terminal refresh failure must preserve the typed storage stop.
        try { refresh_final_report(); }
        catch (const std::exception& refresh_error) {
            std::cerr << "pineforge-live: final report refresh failed after storage stop: "
                      << refresh_error.what() << '\n';
        } catch (...) {
            std::cerr << "pineforge-live: final report refresh failed after storage stop: unknown exception\n";
        }
    } catch (const FinalLedgerError&) {
        try { service.stop("failed"); } catch (...) {}
        delivery.limit_drain();
        try { delivery.finish(false); } catch (...) {}
        throw;
    } catch (const std::exception& error) {
        // At the limit the engine goes first: what is left to do needs memory.
        const bool at_limit = ran_out_of_memory();
        if (at_limit) strategy.free_engine();
        const std::string reason = at_limit ? memory->failure(error.what()) : error.what();
        try { service.stop("failed"); } catch (...) {}
        delivery.limit_drain();
        try { delivery.finish(false); } catch (...) {}
        const auto unsent = "; " + std::to_string(ledger.unsent_count()) + " actions not sent";
        if (const auto* refusal = dynamic_cast<const LedgerCannotGoOn*>(&error))
            throw LedgerCannotGoOn(reason, refusal->advice + unsent);
        throw std::runtime_error(reason + unsent);
    }
    auto pending = ledger.unsent_count();
    pulse(true);
    service.stop(storage_stop ? "storage_budget" : "stopped");
    if (!storage_stop) finished_trade_text(c, strategy, deployment, ledger.input_count());
    std::cout << Json::object(
                     {{"deployment", Json::string(deployment)},
                      {"effective_settings", settings_receipt.empty() ? Json{} : parse_json(settings_receipt)},
                      {"execution_capabilities", capabilities_receipt.empty() ? Json{} : parse_json(capabilities_receipt)},
                      {"confirmed_bar_capabilities", confirmed_bar_receipt.empty() ? Json{} : parse_json(confirmed_bar_receipt)},
                      {"inputs_committed", num(ledger.input_count())},
                      {"inputs_processed", num(processed)},
                      {"prefix_skipped", num(replayed_prefix)},
                      {"webhooks_delivered", num(delivery.delivered())},
                      {"webhook_failures", num(delivery.failed())},
                      {"webhooks_pending", num(pending)},
                      {"last_tick_sequence", cursor.seen_tick ? num(cursor.tick_seq) : Json{}}})
                     .dump()
              << '\n';
    return storage_stop ? 3 : 0;
}

int run(int argc, char** argv) {
    auto c = args(argc, argv);
    if (c.counts_memory()) {
        pineforge::runner::steady_allocator();
        steady_threads();
    }
    std::optional<LiveMemory> memory; // one limit for the process, so also for a second try
    // A saved state that turns out to be no good: once more from the start, without it.
    for (SavedRun saved(c.ledger + ".state");; c = args(argc, argv)) {
        // Both outlive a failure: its code can lie in the strategy library, and
        // the last sentence names the parts.
        Strategy strategy;
        try {
            return run_stream(std::move(c), strategy, memory, saved);
        } catch (const std::exception& error) {
            // At the limit the engine goes first: what is left to do needs memory.
            if (saved.on_trial) strategy.free_engine();
            if (saved.turn_down(error.what())) continue;
            if (!ran_out_of_memory()) throw;
            throw std::runtime_error(memory->failure(error.what()));
        }
    }
}

int probe_command(int argc, char** argv) {
    std::string path;
    std::uint64_t max_age = 0;
    bool ready = false;
    std::set<std::string> seen;
    for (int index = 2; index < argc; ++index) {
        const std::string option = argv[index];
        if (!seen.insert(option).second) throw std::runtime_error("duplicate probe option");
        if (option == "--ready") { ready = true; continue; }
        if (index + 1 == argc) throw std::runtime_error("missing probe option value");
        const std::string value = argv[++index];
        if (option == "--status-file") path = value;
        else if (option == "--max-age") {
            max_age = unsigned_arg(value);
            if (!max_age || max_age > 86400) throw std::runtime_error("max-age must be 1..86400 seconds");
        } else throw std::runtime_error("unknown probe option");
    }
    if (path.empty() || !max_age) throw std::runtime_error("probe requires status-file and max-age");
    return probe_status(parse_json(read_file(path, MAX_FRAME)), max_age * 1000, ready) ? 0 : 1;
}

// `redeliver --undelivered-only`: one after the other, each with its own further tries. A worker that has
// them all sends the next one while the one before waits for its second try, so an exit could come ahead of
// its entry. It ends at the first one that isn't taken. What an open request asks for is left out: the next
// run sends it, taken or not.
int send_undelivered(Ledger& ledger, const LedgerView& view, const DeliveryOptions& settings,
                     const std::map<std::string, HttpOptions>& targets, const std::string& target,
                     std::uint64_t from) {
    std::vector<StoredEvent> orders;
    OrderNumbers requested;
    view.visit_undelivered(target, from, [&](const UndeliveredAction& order) {
        if (order.requests) requested.add(order);
        else orders.push_back(order);
        return true;
    });
    const auto selected = orders.size();
    std::string not_taken;
    for (std::size_t i = 0; i < selected && !stopped && not_taken.empty(); ++i) {
        const auto place = orders[i].ordinal;
        DeliveryWorker delivery(ledger, settings, targets, std::vector<StoredEvent>{orders[i]},
                                [] { return stopped != 0; });
        delivery.finish();
        if (stopped) break;
        view.visit_undelivered(target, place, [&](const UndeliveredAction& left) {
            if (left.ordinal == place)
                not_taken = "Number " + std::to_string(order_number(left)) + " was not taken (" +
                    (left.http_status ? "answer " + std::to_string(left.http_status) : "no answer") + ")" +
                    (i + 1 == selected ? ".\n" : ": nothing behind it was sent. If your program has it already, "
                        "go on with --from " + std::to_string(place + 1) + ".\n");
            return false;
        });
    }
    std::uint64_t failed = 0, pending = 0;
    view.visit_undelivered(target, from, [&](const UndeliveredAction& left) {
        if (!left.requests) ++(left.unsent ? pending : failed);
        return true;
    });
    std::cout << Json::object({{"selected", num(selected)}, {"delivered", num(selected - failed - pending)},
        {"failed", num(failed)}, {"pending", num(pending)}}).dump() << '\n';
    std::cerr << not_taken;
    if (requested.count)
        std::cerr << 'N' << requested.text().substr(1) << (requested.count == 1
            ? " was left out: `redeliver --control-dir` has asked for it and that is still open, so it leaves by itself when the run goes on.\n"
            : " were left out: `redeliver --control-dir` has asked for them and that is still open, so they leave by themselves when the run goes on.\n");
    return stopped ? 0 : (failed || pending ? 2 : 0);
}

int ledger_command(int argc, char** argv) {
    const std::string command = argv[1];
    std::string path, target, deployment, control_dir;
    std::uint64_t after = 0, from = 1, max_ledger_bytes = 0;
    double ledger_warn_fraction = kDefaultLedgerWarnFreeFraction;
    std::optional<std::uint64_t> at_input;
    bool follow = false, failed_only = false, verify_full = false, delta_base = false;
    bool undelivered_only = false, include_delivered = false, confirmed = false;
    std::set<std::string> seen;
    for (int index = 2; index < argc; ++index) {
        const std::string option = argv[index];
        if (!seen.insert(option).second) throw std::runtime_error("duplicate option: " + option);
        if (command == "actions" && option == "--follow") { follow = true; continue; }
        if (command == "redeliver" && option == "--failed-only") { failed_only = true; continue; }
        if (command == "redeliver" && option == "--undelivered-only") { undelivered_only = true; continue; }
        if (command == "redeliver" && option == "--include-delivered") { include_delivered = true; continue; }
        if (command == "redeliver" && option == "--yes") { confirmed = true; continue; }
        if (command == "report" && option == "--verify-full") { verify_full = true; continue; }
        if (command == "report" && option == "--delta-base") { delta_base = true; continue; }
        if (index + 1 == argc) throw std::runtime_error("missing option value: " + option);
        const std::string value = argv[++index];
        if (option == "--ledger") path = value;
        else if (option == "--deployment") deployment = value;
        else if (command == "actions" && option == "--after") after = unsigned_arg(value);
        else if (command == "report" && option == "--at-input") at_input = unsigned_arg(value);
        else if (command == "status" && option == "--ledger-warn-free-fraction")
            ledger_warn_fraction = ledger_warn_free_fraction(value);
        else if (command == "redeliver" && option == "--from") from = unsigned_arg(value);
        else if (command == "redeliver" && option == "--target") target = value;
        else if (command == "redeliver" && option == "--control-dir") control_dir = value;
        else if (command == "redeliver" && option == "--max-ledger-bytes") {
            max_ledger_bytes = unsigned_arg(value);
            if (max_ledger_bytes > static_cast<std::uint64_t>(INT64_MAX))
                throw std::runtime_error("ledger budget exceeds supported range");
        }
        else throw std::runtime_error("unknown option: " + option);
    }
    if (path.empty()) throw std::runtime_error("ledger is required");
    if (command == "redeliver" && deployment.empty())
        throw std::runtime_error("redeliver requires --deployment <id>");
    if (undelivered_only + failed_only + include_delivered > 1)
        throw std::runtime_error("redeliver takes one of --undelivered-only, --failed-only and --include-delivered");
    if (confirmed && !include_delivered) throw std::runtime_error("--yes goes with --include-delivered alone");
    // Whoever says nothing sends nothing again that has been taken.
    undelivered_only = !failed_only && !include_delivered;
    LedgerView view(path);
    if (!deployment.empty() && deployment != view.identity())
        throw std::runtime_error("ledger deployment identity mismatch");
    if (command == "report") {
        const auto report = delta_base ? view.report_delta_base_json(at_input, verify_full)
            : verify_full ? view.report_json_full(at_input) : view.report_json(at_input);
        log_checkpoint_diagnostic(view.checkpoint_diagnostic());
        std::cout << report << '\n';
        return 0;
    }
    if (command == "status") {
        auto status = parse_json(view.status_json());
        status.members["ledger_storage"] = LedgerObservability(path, ledger_warn_fraction, false).sample(view.input_count());
        std::cout << status.dump() << std::endl;
        // For whoever asks before the next start: what the last run said at its end. An answer always comes, for
        // the program of 2.0.2 is silent here. While a run holds the ledger, an order that has failed can still
        // wait for its next try.
        if (ledger_running(path)) {
            std::cerr << "A run is going on with this ledger. Ask again when it is stopped: "
                         "then this says which orders haven't arrived.\n";
            return 0;
        }
        try {
            std::cerr << stopped_words(path);
        } catch (const std::exception& error) {
            std::cerr << "pineforge-live: which orders haven't arrived can't be said: " << error.what() << '\n';
        }
        return 0;
    }
    if (command == "actions") {
        do {
            const auto events = view.actions_after(after);
            for (const auto& event : events) {
                std::cout << event.payload << '\n' << std::flush;
                after = event.ordinal;
            }
            if (events.size() == 256) continue;
            if (!follow) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        } while (!stopped);
        return stopped ? 130 : 0;
    }
    if (target.empty()) throw std::runtime_error("redeliver requires target");
    if (!control_dir.empty() && seen.count("--max-ledger-bytes"))
        throw std::runtime_error("live redelivery uses the running owner's ledger budget; --max-ledger-bytes is for offline redelivery");
    const auto document = view.routing_document();
    if (document.empty()) throw std::runtime_error(kOldestLayout);
    auto routing = restore_routes(document);
    if (!routing.targets.count(target)) throw std::runtime_error("undefined webhook target: " + target);
    if (!from || from > static_cast<std::uint64_t>(INT64_MAX))
        throw std::runtime_error("redeliver from must be 1..INT64_MAX");
    if (include_delivered && !confirmed) {
        const auto all = view.redelivery_events(target, from, false).size();
        std::size_t missing = 0;
        view.visit_undelivered(target, from, [&](const UndeliveredAction& order) {
            missing += !order.taken;
            return true;
        });
        std::cerr << "This would send " << all << (all == 1 ? " order, " : " orders, ") << all - missing
                  << " of them once more after they have been taken: a program that acts on each message trades "
                     "those twice, at today's price. Nothing was sent. If you want just that, add --yes.\n";
        return 2;
    }
    if (!control_dir.empty()) {
        if (undelivered_only) {
            // A request knows `failed_only` alone. What has no finished attempt leaves a running program by itself.
            // But one that was taken, sent again and refused then has failed as well, and would go out once more.
            std::set<std::uint64_t> missing;
            view.visit_undelivered(target, from, [&](const UndeliveredAction& order) {
                if (order.requests)
                    throw std::runtime_error("a request for number " + std::to_string(order_number(order)) +
                        " is still open: the running program sends it already. Nothing more was asked for");
                missing.insert(order.ordinal);
                return true;
            });
            for (const auto& event : view.redelivery_events(target, from, true))
                if (!missing.count(event.ordinal))
                    throw std::runtime_error("number " + std::to_string(order_number(event)) + " has been taken, but its last "
                        "attempt failed: a running program would send it once more. Nothing was sent. Stop the run and "
                        "type the same line without --control-dir");
        }
        const auto identifier = sha256_hex(deployment + ":" + std::to_string(getpid()) + ":" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ControlDirectory controls(control_dir, false);
        if (!ledger_running(path))
            throw std::runtime_error("no run is going on with this ledger. Type the same line without --control-dir");
        controls.submit(Json::object({{"schema_version", Json::string("pineforge-redelivery-request/v1")},
            {"deployment", Json::string(deployment)}, {"request_id", Json::string(identifier)},
            {"target", Json::string(target)}, {"from", num(from)}, {"failed_only", Json::boolean(!include_delivered)}}));
        std::cout << Json::object({{"request_id", Json::string(identifier)}, {"queued", Json::boolean(true)}}).dump() << '\n';
        return 0;
    }
    for (auto position = routing.targets.begin(); position != routing.targets.end();) {
        if (position->first != target) position = routing.targets.erase(position);
        else ++position;
    }
    auto targets = routing.load_secrets();
    Ledger ledger(path, view.identity(), max_ledger_bytes);
    if (undelivered_only) return send_undelivered(ledger, view, routing.delivery, targets, target, from);
    auto events = view.redelivery_events(target, from, failed_only);
    const auto selected = events.size();
    std::set<std::string> selected_ids;
    for (const auto& event : events) selected_ids.insert(event.id);
    DeliveryWorker delivery(ledger, routing.delivery, std::move(targets), std::move(events),
                            [] { return stopped != 0; });
    delivery.finish();
    std::uint64_t failed = 0, pending = 0;
    for (const auto& event : view.redelivery_events(target, from, true))
        if (selected_ids.count(event.id)) ++failed;
    auto low = from ? from - 1 : 0;
    while (const auto next = ledger.next_delivery_event(low)) {
        low = next->event.ordinal;
        if (next->unsent && selected_ids.count(next->event.id)) ++pending;
    }
    std::cout << Json::object({{"selected", num(selected)}, {"delivered", num(delivery.delivered())},
        {"failed", num(failed)}, {"pending", num(pending)}}).dump() << '\n';
    return stopped ? 0 : (failed || pending ? 2 : 0);
}
int end_of_run(int code) {
    std::cerr << (last_words_unknown
        ? "The ledger can't be read now, so nobody can say which orders haven't arrived.\n" : last_words);
    return code;
}
} // namespace
int main(int argc, char **argv) {
    std::locale::global(std::locale::classic());
    capture_proxy_environment();
    std::signal(SIGINT, signal_stop);
    std::signal(SIGTERM, signal_stop);
    std::signal(SIGPIPE, SIG_IGN);
    try {
        if (argc == 1 ||
            (argc == 2 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "help"))) {
            help();
            return 0;
        }
        program = argv[0];
        const std::string command = argv[1];
        if (argc == 2 && command == "--version") {
            std::cout << "pineforge-live " << kRelease << '\n';
            return 0;
        }
        if (command == "probe") return probe_command(argc, argv);
        if (command == "actions" || command == "status" || command == "redeliver" || command == "report")
            return ledger_command(argc, argv);
        return end_of_run(run(argc, argv));
    } catch (const LedgerCannotGoOn &e) {
        std::cerr << "pineforge-live: " << e.what() << e.advice << '\n';
        std::error_code unknown;
        if (std::filesystem::exists(ledger_name, unknown))
            std::cerr << "With an address for your orders a new ledger alone sends every one of them since the end of your history once "
                         "more: " << kBeginAnew << '\n';
        return end_of_run(1);
    } catch (const LedgerBudgetExceeded &e) {
        std::cerr << "pineforge-live: " << e.what() << '\n';
        return end_of_run(3);
    } catch (const std::exception &e) {
        std::cerr << "pineforge-live: " << e.what() << '\n';
        return end_of_run(1);
    } catch (...) {
        std::cerr << "pineforge-live: unknown C++ exception\n";
        return end_of_run(1);
    }
}
