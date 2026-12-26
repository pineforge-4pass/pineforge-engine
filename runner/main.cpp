// SPDX-License-Identifier: Apache-2.0
#include "run_warnings.hpp"
#include "capabilities.hpp"
#include "currency_rates.hpp"
#include "deployment_identity.hpp"
#include "native_startup.hpp"
#include "live_heap.hpp"
#include "live_memory.hpp"
#include "market_facts.hpp"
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
#include "../src/native_calendar_memo.hpp"
#include "../src/session_grid_policy.hpp"
#include "../src/live_report.hpp"
#include "../src/source/multi_day_periods.hpp"
#include "../src/trade_text_writer.hpp"
#include "../src/trading_day.hpp"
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
constexpr std::size_t ANY_SIZE = std::numeric_limits<std::size_t>::max(), MAX_LIBRARY = 4096 * MAX_FRAME;  // a library is only hashed
constexpr const char* kStreamEndRecord = "{\"type\":\"stream_end\"}";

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
    RoutingConfig routing;
    std::vector<std::pair<std::string, std::string>> inputs, overrides, syminfo;
    std::string symbol_file, market_profile;  // --syminfo FILE and --market-profile NAME; their facts go into `syminfo`
    std::map<std::string, bool> as_in_file;   // those that the strategy gets as a number (true) or as a text alone
    std::vector<std::string> told;            // what the start says of them
    std::string facts_note;                   // of all these facts, for the ledger; empty without a file or a profile
    std::string days_off, days_off_until;     // whose days off count, and the last day that the profile's cover
    pineforge::runner::SisterProfile sister;  // the market's other profile
    std::set<std::string> explicit_flags;
    NativeConfigValues native;
    std::uint32_t native_limit_fill_penetration_ticks = 0;
    std::optional<pineforge::native_calendar::Timeframe> input_clock;
    std::optional<pineforge::native_calendar::SessionCalendar> input_calendar;
    mutable pineforge::native_calendar::SessionDayMemo input_calendar_memo;
    pineforge::SymInfo input_symbol;  // the hours of that calendar, and the dates that the run lists
    pineforge::SessionDates trading_days;  // the run's list of all of them, or none
    RowOpenings openings;                  // of the bars that the warmup and the feed hold
    bool closing_prints = false;     // the feed sends one more bar, or trades, stamped at the close itself
    bool prints_at_breaks = false;   // and in front of each break inside the trading day as well
    bool last_print = false;         // the word "last" was said: it sends none there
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
                 "         --syminfo KEY=VALUE|FILE (a pair goes before the JSON file) --chart-timezone UTC\n"
                 "         --market-profile NAME (the facts of a market, for all that --syminfo leaves open)\n"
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
                 "         --from-input N --max-events N --max-attempts 8\n"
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
                 "       pineforge-live report --ledger L [--deployment D] [--at-input N] [--verify-full] [--delta-base]\n"
                 "       pineforge-live probe --status-file PATH --max-age S [--ready]\n"
                 "       pineforge-live redeliver --ledger L --deployment D --target T [--from N] [--failed-only]\n"
                 "       pineforge-live --list-market-profiles | --show-market-profile NAME\n"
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
// The prints of a feed are 0, 1 or 2, and `all` is a word for 2. Nothing for any other name.
enum class SymbolNumber { Any, NotNegative, Positive, Prints };
std::optional<SymbolNumber> symbol_number(std::string_view name) {
    for (const char* step : {"mintick", "pointvalue", "qty_step", "mincontract", "pricescale", "minmove",
                             "account_currency_fx", "series_origin_ms", "security_range_start_ms"})
        if (name == step) return SymbolNumber::Positive;
    if (name == "margin_long" || name == "margin_short") return SymbolNumber::NotNegative;
    if (name == "closing_prints") return SymbolNumber::Prints;
    if (name == "bar_index_offset" || name.rfind("symbol_calendar_", 0) == 0) return SymbolNumber::Any;
    return std::nullopt;
}
// The names that --syminfo gives as a text or as a list.
bool symbol_words(std::string_view name) {
    for (const char* list : {"session_corrections", "session_holidays", "currency_rates", "variable_tick_size"})
        if (name == list) return true;
    return pineforge::detail::symbol_text(name).first != nullptr;
}
// The facts of the symbol that the run has been told so far.
pineforge::runner::FactPairs facts_of(const Config& c) {
    auto facts = c.syminfo;
    if (c.explicit_flags.count("--session")) facts.emplace_back("session", c.session);
    if (c.explicit_flags.count("--timezone")) facts.emplace_back("timezone", c.timezone);
    if (!c.symbol.empty()) facts.emplace_back("tickerid", c.symbol);
    return facts;
}
// The newest time in an input: a bar's opening, and the stamp of any other one.
std::int64_t input_time(const Json& record) {
    const auto type = record.at("type").text();
    if (type == "bar") return record.at("bar").at("ts_open").integer<std::int64_t>();
    if (type != "batch") return record.at("ts").integer<std::int64_t>();
    std::int64_t newest = 0;
    for (const auto& event : record.at("events").items) newest = std::max(newest, input_time(event));
    return newest;
}
// What the ledger has noted of the facts of its run, and how far that run has come. What is wrong with the file itself
// is said where it is opened to go on with.
pineforge::runner::LedgerNote ledger_note(const Config& c) {
    std::error_code none;
    if (!fs::exists(c.ledger, none)) return {};
    try {
        const LedgerView ledger(c.ledger);
        pineforge::runner::LedgerNote note{ledger.market_profile(), {}};
        if (note.text.empty()) return note;
        if (const auto input = ledger.last_timed_input(); !input.empty()) {
            note.last = input_time(parse_own_json(input));
        } else if (fs::is_regular_file(c.warmup, none)) {
            const auto history = read_warmup(c.warmup, ANY_SIZE);
            if (!history.bars.empty()) note.last = history.bars.back().timestamp;
        }
        return note;
    } catch (const std::exception&) {
        return {};
    }
}
// Takes what a file of facts and a market profile say of all that the line leaves open. A run without both ends in the
// first line.
void take_market_facts(Config& c) {
    if (c.symbol_file.empty() && c.market_profile.empty()) return;
    auto found = pineforge::runner::market_facts(c.symbol_file, c.market_profile, facts_of(c),
        c.market_profile.empty() ? pineforge::runner::LedgerNote{} : ledger_note(c));
    for (const auto& [name, value, number] : found.facts) {
        if (name == "session" || name == "timezone") {
            (name == "session" ? c.session : c.timezone) = value;
            c.explicit_flags.insert("--" + name);
        } else if (name == "tickerid") {
            c.symbol = value;
        } else {
            // A pair has no kind of its own, a value in a file has one.
            const bool counts = symbol_number(name).has_value(), words = symbol_words(name);
            if (number ? !counts : !words) c.as_in_file[name] = number;
            if (number ? words : counts) found.unused.push_back(name);
            if (name == "closing_prints") c.last_print = found.last_print;
            c.syminfo.emplace_back(name, value);
        }
    }
    c.told.insert(c.told.end(), found.told.begin(), found.told.end());
    std::string unused;
    for (const auto& name : found.unused) unused += (unused.empty() ? "" : ", ") + name;
    if (!unused.empty()) c.told.push_back("in the --syminfo file these names set nothing: " + unused);
    c.facts_note = found.noted;
    c.days_off = found.days_off;
    c.days_off_until = found.days_off_until;
    c.sister = found.sister;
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
            c.ledger = v;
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
        else if (a == "--market-profile") {
            if (v.empty()) throw std::runtime_error("--market-profile requires a name");
            c.market_profile = v;
        }
        else if (a == "--syminfo" && pineforge::runner::names_a_file(v)) {
            if (!c.symbol_file.empty())
                throw std::runtime_error("--syminfo takes one file: " + c.symbol_file + " or " + v);
            if (v.find('/') == std::string::npos && !fs::exists(v))
                throw std::runtime_error("--syminfo " + v + " is neither KEY=VALUE nor a file");
            c.symbol_file = v;
        }
        else if (a == "--syminfo") {
            c.syminfo.push_back(pair_arg(v));
            for (const auto& [field, option] : {std::pair<const char*, const char*>{"session", "--session"},
                                                {"timezone", "--timezone"}, {"tickerid", "--symbol"}})
                if (c.syminfo.back().first == field)
                    throw std::runtime_error(std::string("--syminfo ") + field + ": use " + option);
            // The words that a file with a symbol's facts and a native config have for its numbers. The identity of the
            // ledger holds the number.
            if (auto& [name, said] = c.syminfo.back(); name == "closing_prints" || name == "trades_at_zero") {
                if (name == "closing_prints") c.last_print = said == "last";
                said = pineforge::runner::number_of(name, said);
            }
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
        if (!c.inputs.empty() || !c.overrides.empty() || !c.syminfo.empty() || !c.symbol_file.empty())
            throw std::runtime_error("native-config refuses --input, --override and --syminfo");
        if (!c.market_profile.empty()) throw std::runtime_error("native-config refuses --market-profile");
    } else {
        if (c.explicit_flags.count("--native-event-retention"))
            throw std::runtime_error("native-event-retention requires --native-config");
        take_market_facts(c);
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
            throw std::runtime_error("chart delivery refuses --input-tf " + c.input_tf + " with --script-tf " + c.script_tf +
                                     "; omit --input-tf or set it to " + c.script_tf + "; existing input-1 ledgers must redeploy with a new ledger");
        // The strategy gets finer bars as they come and joins the chart's bars out of them, as in a backtest.
        if (!finer_bars) c.input_tf = c.script_tf;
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
                c.native_config, c.symbol_file, c.trade_text_path})
            if (!protected_path.empty() && status == fs::weakly_canonical(fs::absolute(protected_path)))
                throw std::runtime_error("status-file must not replace a ledger or input artifact");
    }
    for (const auto &src : {c.strategy, c.warmup, c.feed == "-" ? std::string{} : c.feed,
                            c.subscribe_path, c.routes_path, c.native_config, c.symbol_file})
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
                c.native_config, c.symbol_file, c.status_file})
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
        const LiveHeap::Work work; // each block of a list that goes is written into once more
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
                throw std::runtime_error("strategy ABI mismatch" + pineforge::runner::other_version(abi(), PF_ABI_VERSION));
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
                    "strategy engine layout mismatch"
                    + pineforge::runner::other_version(declared_layout, PF_STREAM_ENGINE_LAYOUT_VERSION));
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
        const auto set_number = [&](const std::string& key, double v) {
            symbol<decltype(&strategy_set_syminfo_metadata)>("strategy_set_syminfo_metadata")(state, key.c_str(), v);
        };
        if (c.days_off == "profile") set_number("days_off_until", pineforge::runner::day_number(c.days_off_until));
        for (const auto &[key, value] : c.syminfo) {
            if (key == "trades_at_zero") continue;  // this program goes by it, and the engine has no use for it
            if (const auto kind = c.as_in_file.find(key); kind != c.as_in_file.end()) {
                // As a backtest gives the strategy the same file, which takes no answer for these.
                if (kind->second) set_number(key, parse_json(value).real());
                else (void)set_string(state, key.c_str(), value.c_str());
            } else if (pineforge::detail::symbol_text(key).first) {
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
                // Out of a file they can be longer than a line of input.
                const auto pairs = pineforge::runner::currency_pairs(JsonParser(value, true, value.size()).run());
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
                if (*range == SymbolNumber::Prints && v != 0 && v != 1 && v != 2)
                    throw std::runtime_error(key + " is 0, 1, 2 or all");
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
    // The history can end with rows that say that nothing traded, up to `quiet_until`.
    void begin(const Config &c, const std::vector<pf_bar_t> &warmup, std::int64_t quiet_until) {
        check(begin_(state, warmup.data(), static_cast<int>(warmup.size()), c.input_tf.c_str(),
                     c.script_tf.c_str()));
        if (quiet_until != pineforge::native_calendar::kNothingSaid) check(advance(state, quiet_until));
        clear(state);
    }
};

struct InputGap : std::runtime_error { using std::runtime_error::runtime_error; };
struct FinalLedgerError : std::runtime_error { using std::runtime_error::runtime_error; };
// Every run asks the market's calendar where an input bar opens and where it ends,
// whoever wrote the strategy.
pineforge::native_calendar::NativeInterval input_slot(const Config& config, std::int64_t timestamp) {
    namespace calendar = pineforge::native_calendar;
    // A bar of days can have the usual opening of a date with hours of its own.
    const auto opens = calendar::named_opening(*config.input_calendar, *config.input_clock, timestamp,
                                               config.input_calendar_memo);
    const auto interval = calendar::interval_containing(*config.input_calendar, *config.input_clock, opens,
                                                        config.input_calendar_memo);
    if (!interval)
        throw std::runtime_error("input bar is outside the configured calendar");
    return *interval;
}
std::int64_t input_close(const Config& config, std::int64_t timestamp) {
    const auto slot = input_slot(config, timestamp);
    if (slot.last_traded_close_ms > slot.eligible_open_ms) return slot.last_traded_close_ms;
    // Hours that name no days leave out the weekend. A bar there ends as on any other day.
    const auto any_day = pineforge::native_calendar::interval_containing(
        config.input_calendar->without_day_mask(), *config.input_clock, timestamp);
    return any_day ? any_day->last_traded_close_ms : slot.last_traded_close_ms;
}
// The opening of the input bar that holds a row. A script's row behind a close where the hours go on for a while
// belongs to the last bar in front of that close, and the engine joins the two. A row of a day, a week or a month opens
// with the trading day for which it stands, wherever the feed stamps it.
std::int64_t bar_opening(const Config& config, std::int64_t timestamp) {
    const auto before = config.native.present ? std::nullopt : pineforge::native_calendar::bar_before_close(
        *config.input_calendar, config.input_symbol, *config.input_clock, timestamp, config.input_calendar_memo);
    return before && timestamp >= before->close_ms ? before->open_ms : config.openings.of(timestamp);
}
// Whether a listed day off, or the early close of a listed day, lies right behind the inputs so far: by the usual hours
// alone the next bar, or trade, would be due sooner.
bool listed_day_behind(const Config& config, const Cursor& cursor) {
    namespace calendar = pineforge::native_calendar;
    const auto clock = config.mode == "bars" ? *config.input_clock : *calendar::parse_timeframe("1");
    const auto* const days = config.trading_days.empty() ? nullptr : &config.trading_days;
    const auto due = [&](const pineforge::SymInfo& symbol,
                         calendar::SessionDayMemo& memo) -> std::optional<std::int64_t> {
        const auto opens = calendar::named_opening(*config.input_calendar, clock, cursor.bar_timestamp, memo);
        const auto last = calendar::interval_containing(*config.input_calendar, clock, opens, memo);
        if (!last) return std::nullopt;
        return calendar::next_open_with_bars(*config.input_calendar, symbol, clock, last->next_input_open_ms,
                                             cursor.bar_timestamp, std::numeric_limits<std::int64_t>::max(), memo,
                                             cursor.quiet_until, days);
    };
    pineforge::SymInfo usual;
    usual.timezone = config.input_symbol.timezone;
    usual.session = config.input_symbol.session;
    calendar::SessionDayMemo usual_hours;
    return due(config.input_symbol, config.input_calendar_memo) != due(usual, usual_hours);
}
// How long an input bar of days, of weeks or of months is at least.
std::int64_t least_length(const Config& c) {
    using Unit = pineforge::native_calendar::TimeframeUnit;
    const auto unit = c.input_clock->unit();
    return std::int64_t{86'400'000} * c.input_clock->count() * (unit == Unit::Day ? 1 : unit == Unit::Week ? 7 : 28);
}
// Whether a row in which nothing traded stands for a bar of its own, which opens at `opens`. On a date without trading
// there is none, although its midnight stands for the day behind it. A week or a month can begin with such a date.
bool has_own_bar(const Config& c, std::int64_t stamp, std::int64_t opens) {
    return c.input_clock->unit() == pineforge::native_calendar::TimeframeUnit::Day
        ? !c.openings.on_no_day(stamp) : opens - stamp < least_length(c);
}
// How far such a row tells the time: to the end of its bar if that was due, else its own time alone, `opens` then. A
// feed can stamp the next bar ahead of this one's end, as at a midnight by UTC while the evening still trades here.
// Then the time stays at that stamp, because the run takes no bar from before it.
std::int64_t quiet_by(const Config& c, std::int64_t stamp, std::int64_t opens, bool due) {
    const auto ends = due ? std::max(opens, input_close(c, opens)) : opens;
    if (opens == stamp || c.input_clock->is_fixed()) return ends;
    const auto next = stamp + least_length(c);
    return next < ends && c.openings.of(next) > opens ? next : ends;
}
// Whether an input says that nothing traded: with a `time`, or with a price at or below 0 where that is none.
bool nothing_traded(const Cursor& cursor, const Json& record) {
    const auto type = record.at("type").text();
    if (type == "batch") {
        const auto& events = record.at("events").items;
        return std::all_of(events.begin(), events.end(),
                           [&](const Json& event) { return nothing_traded(cursor, event); });
    }
    if (type == "tick") return !cursor.at_zero && record.at("price").real() <= 0;
    if (type != "bar") return type == "time";
    const auto price = [&record](const char* name) { return record.at("bar").at(name).real(); };
    return !cursor.at_zero && std::min({price("o"), price("h"), price("l"), price("c")}) <= 0;
}
// A market that publishes no volume sends null, or leaves the field out.
double volume_of(const Json &event, const char *field) {
    const auto *volume = event.find(field);
    return volume && volume->kind != Json::Kind::Null ? volume->real()
                                                      : std::numeric_limits<double>::quiet_NaN();
}
// Where trading ends inside this day, in front of a break. Where the hours go on for a while behind such an end, what
// trades there belongs to the bar before it, whatever the feed has said, and no print is asked for.
std::vector<std::int64_t> breaks_in(const pineforge::internal::TradingDay& day) {
    std::vector<std::int64_t> ends;
    for (std::size_t next = 1; next < day.parts.size(); ++next)
        if (const auto& part = day.parts[next - 1]; part.late_until <= part.to && part.to < day.parts[next].from)
            ends.push_back(part.to);
    return ends;
}
// The refusal of a history with a print there. It shows that the feed sends them, and a live run that hasn't been told
// waits for none: a chart bar or a request that ends there would go without it, and a backtest has it.
std::string print_at_a_break_text(const Config& config, std::int64_t opens) {
    std::tm local{};
    pineforge::decompose_ms_local(opens, config.input_symbol.timezone, local);
    std::ostringstream text;
    text << "the history's bar of " << std::put_time(&local, "%Y-%m-%d %H:%M") << " (" << config.input_symbol.timezone
         << ") is a closing print in front of a break inside the trading day, but closing_prints says that prints come "
            "at the last close of each trading day alone. If the feed sends one there, too, set "
         << (config.native.present ? "closing_prints in the native config to \"all\"" : "--syminfo closing_prints=all")
         << ", else leave such bars out of the history";
    return text.str();
}
// Hours with a break leave open what closing_prints=1 says of it. So the start asks for one of the two words and names
// the times at which such a day ends its trading. Empty for hours without a break. `at` is the time of a bar.
std::string prints_question(const Config& config, std::int64_t at) {
    const auto &zone = config.input_symbol.timezone, &session = config.input_symbol.session;
    const auto clock = [&zone](std::int64_t ms) {
        std::tm local{};
        pineforge::decompose_ms_local(ms, zone, local);
        std::ostringstream text;
        text << std::put_time(&local, "%H:%M");
        return text.str();
    };
    // Not each day of the week has to have the break. The dates that the run lists don't count here.
    for (std::int64_t ahead = 0; ahead < 7; ++ahead) {
        const auto day = pineforge::internal::trading_day_at(at + ahead * 86'400'000, zone, session);
        std::string times;
        if (day)
            for (const auto ms : breaks_in(*day)) times += (times.empty() ? "" : ", at ") + clock(ms);
        if (times.empty()) continue;
        const auto close = clock(day->closes);
        const bool native = config.native.present;
        return std::string(native ? "closing_prints true in the native config" : "closing_prints=1")
            + " doesn't say enough on these hours: trading ends at " + times + " and at " + close + " (" + zone
            + "), and " + close + " is the day's last close. "
            + (native ? "Set it to \"last\"" : "Set --syminfo closing_prints=last")
            + " if the feed sends a print at " + close + " alone, or " + (native ? "to \"all\"" : "closing_prints=all")
            + " if it sends one at each of these times, and leave closing_prints out if it sends none";
    }
    return {};
}
// What a run has to know of its feed's closing prints before it starts, unless they come at each end of trading. With a
// wrong answer it makes other trades than its backtest. No bar of days, weeks or months ends at a break.
void require_told_prints(const Config& config, const std::vector<pf_bar_t>& history) {
    namespace days = pineforge::internal;
    const auto chart = pineforge::native_calendar::parse_timeframe(config.script_tf);
    if (!config.closing_prints || config.prints_at_breaks || !chart || !chart->is_fixed()) return;
    const auto& symbol = config.input_symbol;
    const auto print = [&]() -> std::optional<std::int64_t> {
        const days::TradingCalendarScope listed(nullptr, &config.trading_days, &symbol);
        std::optional<days::TradingDay> day;
        for (const auto& bar : history) {
            if (day && day->trades_at(bar.timestamp)) continue;  // as nearly every row, and so it is no print
            day = days::trading_day_at(bar.timestamp, symbol.timezone, symbol.session);
            if (!day) continue;
            const auto breaks = breaks_in(*day);
            if (std::find(breaks.begin(), breaks.end(), bar.timestamp) != breaks.end()) return bar.timestamp;
        }
        return std::nullopt;
    }();
    if (print) throw std::runtime_error(print_at_a_break_text(config, *print));
    const auto question = config.last_print ? std::string() : prints_question(config, history.back().timestamp);
    if (!question.empty()) throw std::runtime_error(question);
}
// The first announced closing print that didn't come is named once: by the engine with its next input, or by the runner
// where a library gives no warnings. Whether nobody has named one yet.
bool first_missing_print() {
    static bool named = false;
    return !std::exchange(named, true);
}
// Follows a live feed that has announced closing prints.
class AnnouncedPrints {
    const Config& config_;
    const Cursor& cursor_;
    // The newest bar or trade, the end of that bar, when it came, and whether that was near its own time.
    std::int64_t at_ = 0, until_ = 0;
    std::chrono::steady_clock::time_point came_, looked_;
    bool live_ = false;
    // How late by the computer's clock a print may be before the screen says so. Its own bar comes when that is over.
    // The print of a closing auction can take minutes more, and one that did shows it. `late_`: the last close named.
    std::int64_t patience_, late_ = 0;

    // The close at which the feed owes its next print.
    std::optional<std::int64_t> owed() const {
        if (!until_) return std::nullopt;
        return pineforge::native_calendar::print_owed(*config_.input_calendar, config_.input_symbol,
                                                      config_.trading_days, at_, until_, config_.prints_at_breaks,
                                                      config_.input_calendar_memo);
    }
    std::tm clock_of(std::int64_t ms) const {
        std::tm local{};
        pineforge::decompose_ms_local(ms, config_.input_symbol.timezone, local);
        return local;
    }

  public:
    AnnouncedPrints(const Config& config, const Cursor& cursor) : config_(config), cursor_(cursor) {
        const bool bars = config.mode == "bars";
        patience_ = (bars ? pineforge::native_calendar::fixed_bucket_ms(*config.input_clock) : 60'000) + 120'000;
    }
    // Behind each new message of the feed.
    void follow(const Json& record) {
        const auto type = record.at("type").text();
        if (type == "batch") {
            for (const auto& event : record.at("events").items) follow(event);
            return;
        }
        const bool bar = type == "bar", trade = type == "tick", quiet = nothing_traded(cursor_, record);
        const auto time = bar ? config_.openings.of(record.at("bar").at("ts_open").integer<std::int64_t>())
                              : record.at("ts").integer<std::int64_t>();
        const auto now = static_cast<std::int64_t>(wall_time_ms());
        if (const auto close = owed()) {
            // The trade of an auction can be stamped later in the minute of the close.
            const auto minute = trade ? time - time % 60'000 : time;
            if (minute > *close && first_missing_print()) {
                const auto local = clock_of(*close);
                std::cerr << "pineforge-live: warning: " << pineforge::native_calendar::kMissingPrint << ": "
                          << pineforge::native_calendar::kMissingPrintHint
                          << std::put_time(&local, " (first_day: %Y-%m-%d, first_time: %H:%M)") << '\n';
            } else if (minute == *close && !quiet && live_ && now - *close < 3'600'000) {
                patience_ = std::max(patience_, now - *close);
            }
        }
        if (quiet) return;
        at_ = time;
        until_ = bar ? input_slot(config_, time).next_period_open_ms : time;
        live_ = std::abs(now - until_) < 600'000;
        came_ = std::chrono::steady_clock::now();
    }
    // While the feed is silent. Behind a burst of older inputs the next one can be the print.
    void look() {
        const auto clock = std::chrono::steady_clock::now();
        if (!live_ || clock - came_ < std::chrono::seconds(5) || clock - looked_ < std::chrono::seconds(1)) return;
        looked_ = clock;
        const auto now = static_cast<std::int64_t>(wall_time_ms());
        const auto close = owed();
        if (!close || now <= *close + patience_ || std::exchange(late_, *close) == *close) return;
        const auto local = clock_of(*close);
        std::cerr << "pineforge-live: notice: the closing print of " << std::put_time(&local, "%Y-%m-%d %H:%M") << " ("
                  << config_.input_symbol.timezone << ") hasn't come yet, " << (now - *close) / 60'000
                  << " minutes behind that close. What ends there waits for it. A closing auction can take ten minutes "
                     "and more, so don't hand in a print of your own while the feed can still send it: a second bar at "
                     "the same close stops the run. If the feed sends none, hand one in before the next input comes: "
                     "one more bar, or trade, stamped at the close, with the last price and volume 0, in the history "
                     "file as well\n";
    }
};

// Says each warning of the engine once on the screen, as soon as the run has it. A backtest has them in its report.
class EngineWarnings : public OtherWarnings {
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

  public:
    // From the note that the ledger has of an earlier start.
    using OtherWarnings::OtherWarnings;
    // Writes them all there, in the place of that note. Where none is left, because somebody has done
    // what they say, that note goes.
    void note(Ledger& ledger) {
        if (!std::exchange(changed_, false)) return;
        try {
            ledger.note_run_warnings(behind(known_.rest));
        } catch (const LedgerBudgetExceeded&) {
            // A full ledger ends the run at its next input.
        }
    }

    // `last` behind the last input. The engine writes its text piece by piece, for it keeps each one that it hands over
    // whole up to the end of the run, and some of its counts go on with the days and the entries.
    void say(const Strategy& strategy, bool last = false) {
        if (!strategy.warnings) return;
        const auto now = std::chrono::steady_clock::now();
        // To read a row for each bar of a long history takes milliseconds, too long behind every trade.
        if (known_.size > 65536 && !last && now - read_ < std::chrono::minutes(1)) return;
        read_ = now;
        Text text;
        if (strategy.warnings(strategy.state, &Text::take, &text) || text.rest == known_.rest) return;
        known_ = std::move(text);
        changed_ = true;
        try {
            for (const auto& warning : parse_json(known_.rest).items) {
                const auto code = warning.at("code").text();
                auto args = warning.at("args");
                const auto line = warning_line(code, args);
                leave_out(code);
                // The engine goes on counting these.
                for (const char* count : {"days", "entries", "of_entries"}) args.members.erase(count);
                if (said_.insert(code + args.dump()).second
                    && (code != pineforge::native_calendar::kMissingPrint || first_missing_print()))
                    std::cerr << "pineforge-live: warning: " << line << '\n';
            }
        } catch (const std::runtime_error&) {}  // a text that nobody can read does not end the run
        say_others();
    }
};
// Nothing traded up to this time.
void pass_quiet_time(Strategy& s, Cursor& cursor, std::int64_t until) {
    s.check(s.advance(s.state, until));
    cursor.quiet_until = until;
}
void apply(Strategy &s, const Config &c, Cursor &cursor, const Json &frame) {
    const LiveHeap::Work work;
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
        if (cursor.no_trade(t.timestamp, t.price)) {
            pass_quiet_time(s, cursor, t.timestamp);
        } else {
            s.check(s.tick(s.state, &t));
            if (s.calculation)
                s.check(s.calculation(s.state, t.price, t.timestamp));
        }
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
        // The engine's calendar answers here as it did for the warmup. It is asked by the opening of the bar, and the
        // strategy gets the stamp.
        const auto* const days = c.trading_days.empty() ? nullptr : &c.trading_days;
        const auto opens = bar_opening(c, b.timestamp);
        const bool behind_close = opens < b.timestamp && c.input_clock->is_fixed();
        const auto asked = behind_close ? b.timestamp : opens;
        const bool follows = (behind_close && opens == cursor.bar_timestamp) ||
            pineforge::native_calendar::follows_without_gap(*c.input_calendar, c.input_symbol, *c.input_clock,
                cursor.bar_timestamp, opens, c.input_calendar_memo,
                behind_close ? std::min(cursor.quiet_until, opens) : cursor.quiet_until, days);
        constexpr const char* cadence =
            "input bar cadence must follow the configured input timeframe and session calendar";
        // Where nothing traded, a bar that was due counts from its opening, and any other row from its own time.
        const bool own = has_own_bar(c, b.timestamp, opens), due = follows && own && !behind_close;
        const auto at = due ? opens : b.timestamp;
        if (cursor.no_trade(at, std::min({b.open, b.high, b.low, b.close}))) {
            namespace calendar = pineforge::native_calendar;
            // A bar that is missing in front of it is missing all the same.
            const auto missing = follows && own ? std::nullopt : calendar::missing_bar(*c.input_calendar,
                c.input_symbol, *c.input_clock, cursor.bar_timestamp, at, c.input_calendar_memo, cursor.quiet_until,
                days);
            if (missing && calendar::in_session(*c.input_calendar, *missing, c.input_calendar_memo))
                throw InputGap(calendar::gap_text(cadence, *c.input_calendar, *c.input_clock, missing,
                                                  c.input_calendar_memo));
            // The run can have come further already, as with one for a bar that has come.
            const auto until = quiet_by(c, b.timestamp, at, due);
            if (until > std::max(cursor.quiet_until, input_close(c, cursor.bar_timestamp)))
                pass_quiet_time(s, cursor, until);
            return;
        }
        const bool print = !follows && asked >= cursor.quiet_until &&
            pineforge::native_calendar::closing_print_follows(*c.input_calendar, c.input_symbol, *c.input_clock,
                cursor.bar_timestamp, asked, c.input_calendar_memo, cursor.quiet_until, days);
        const bool second = asked == cursor.bar_timestamp;
        if (second || (!follows && (!print || !c.closing_prints))) {
            std::string words = cadence;
            if (second)
                throw InputGap(pineforge::native_calendar::second_bar_text(
                    words.c_str(), *c.input_calendar, c.input_symbol, asked, c.input_calendar_memo));
            const auto missing = pineforge::native_calendar::missing_bar(*c.input_calendar, c.input_symbol,
                *c.input_clock, cursor.bar_timestamp, asked, c.input_calendar_memo, cursor.quiet_until, days);
            if (!missing && c.input_clock->is_fixed()
                && pineforge::native_calendar::in_extension(*c.input_calendar, asked, c.input_calendar_memo))
                throw InputGap(pineforge::native_calendar::behind_close_text(words.c_str(), *c.input_calendar, asked));
            if (!missing) {  // It came before the next bar is due.
                const bool beside = !pineforge::native_calendar::beside_bars_text(*c.input_calendar, c.input_symbol,
                    *c.input_clock, asked, c.closing_prints, c.input_calendar_memo).empty();
                std::string longer;
                if (pineforge::native_calendar::in_session(*c.input_calendar, asked, c.input_calendar_memo)
                    || pineforge::native_calendar::trades_beside_own_hours(*c.input_calendar, asked,
                                                                           c.input_calendar_memo)) {
                    words = pineforge::native_calendar::misplaced_bar_text(words.c_str(), *c.input_calendar,
                        c.input_symbol, *c.input_clock, cursor.bar_timestamp, asked, c.closing_prints,
                        c.input_calendar_memo, cursor.quiet_until);
                } else {
                    words += ": the market is closed at timestamp " + std::to_string(b.timestamp);
                    if (print && beside) words += pineforge::native_calendar::unfit_print_text(c.closing_prints);
                    else longer = pineforge::native_calendar::longer_day_text(*c.input_calendar, c.input_symbol,
                        c.trading_days, asked, day_hours_setting(c.native.present));
                    words += longer;
                }
                if (print && !beside) words += closing_prints_advice(c.native.present, !longer.empty());
                if (!c.native.present && c.market_profile.empty())
                    words += early_and_late_advice(c.session, c.timezone, asked);
            }
            throw InputGap(pineforge::native_calendar::gap_text(words.c_str(), *c.input_calendar, *c.input_clock, missing, c.input_calendar_memo));
        }
        s.check(s.bar(s.state, &b));
        cursor.bar_timestamp = opens;
    } else if (type == "time") {
        only_fields(frame, {"type", "ts"});
        auto ts = frame.at("ts").integer<std::int64_t>();
        if (ts < 0)
            throw std::runtime_error("negative time boundary");
        pass_quiet_time(s, cursor, ts);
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
    run.history_limit = ANY_SIZE;
    if (auto directory = report_directory(c); !memory_filesystem(directory)) run.folder = std::move(directory);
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
    // Without a limit the plan says what `auto` gives, and that is the same with and without a disk.
    if (c.process_limit || !c.memory_plan) memory->look_for_disk(report_directory(c));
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
Json run_identity(const Config& c, const ArtifactDigests& artifacts, std::int64_t warmup_end) {
    namespace calendar = pineforge::native_calendar;
    const auto last = pineforge::internal::trading_day_at(warmup_end, c.input_symbol.timezone, c.input_symbol.session);
    const auto coming = [&](std::int32_t date) {
        return last && calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100) >= last->date;
    };
    const auto drop = [](auto& rows, const auto& which) {
        rows.erase(std::remove_if(rows.begin(), rows.end(), which), rows.end());
    };
    if (c.native.present) {
        auto native = c.native;
        drop(native.session_corrections, [&](const auto& row) { return coming(row.first); });
        drop(native.session_holidays, coming);
        return native_identity_json(native, c.mode, c.name, c.webhook, artifacts);
    }
    auto fields = legacy_fields(c);
    drop(fields.syminfo, [&](const auto& row) {
        return (row.first == "session_corrections" || row.first == "session_holidays")
            && coming(pineforge::parse_session_date(std::string_view(row.second).substr(0, 8)));
    });
    return identity_json(fields, artifacts);
}
// The two warnings about prices at or below 0. The screen says them, and the ledger's list has them, too.
constexpr char kPriceOfZero[] = "price_of_zero", kPricesBelowZero[] = "prices_below_zero";
void warn(const char* code, const Json& facts) {
    std::cerr << "pineforge-live: warning: " << warning_line(code, facts) << '\n';
}
// What they hold: what to do, how many such prices there were, and the times of the first and the last by the clock of
// the exchange.
Json price_facts(const Config& config, std::string hint, std::uint64_t count, std::int64_t first,
                 const std::int64_t* last = nullptr) {
    auto facts = Json::object({{"hint", Json::string(std::move(hint))}, {"count", num(count)},
                               {"timezone", Json::string(config.input_symbol.timezone)}});
    const auto add = [&](const char* name, const char* form, std::int64_t ms) {
        std::tm local{};
        pineforge::decompose_ms_local(ms, config.input_symbol.timezone, local);
        std::ostringstream text;
        text << std::put_time(&local, form);
        facts.members[name] = Json::string(text.str());
    };
    add("first_day", "%Y-%m-%d", first);
    add("first_time", "%H:%M", first);
    if (last) add("last_day", "%Y-%m-%d", *last);
    if (last) add("last_time", "%H:%M", *last);
    return facts;
}
// Whether the strategy holds a position. A library that declares no engine layout doesn't tell.
bool holds_position(const Strategy& strategy) {
    bool held = false;
    if (strategy.has_current_engine_layout)
        static_cast<const pineforge::NativeStrategyHost*>(pineforge::as_strategy(strategy.state))
            ->native_visit_open_lots(std::numeric_limits<double>::quiet_NaN(), &held,
                [](void* context, const pineforge::NativeOpenLotView&) { *static_cast<bool*>(context) = true; });
    return held;
}
// The bars and trades with a price at or below 0, in the history and in the feed, that counted as time without a trade.
// The screen names the first one, also the first one in the feed that meets an open position, and at the end of the
// run, however it ends, their number. The ledger's list has the number as it stands.
class ZeroPrices {
    const Config& config_;
    const Cursor& cursor_;
    const Strategy& strategy_;
    EngineWarnings& warnings_;
    std::uint64_t seen_, said_ = 0;
    bool held_ = false;  // whether one has met an open position

    Json facts(bool held) const {
        return price_facts(config_, std::string("the history or the feed has a price at or below 0, and this market "
                "isn't known to trade there, so such a bar or trade counts as time in which nothing traded")
            + (held ? ", and the position stays as it is" : "")
            + (config_.native.present ? "" : "; if it can trade at 0 or below, say `trades_at_zero`: true in its facts "
                                             "(--syminfo trades_at_zero=true) and begin a new ledger"),
            cursor_.zeros, cursor_.first_zero, &cursor_.last_zero);
    }
    void say(bool held) {
        warn(kPriceOfZero, facts(held));
        said_ = cursor_.zeros;
    }
    void note() { warnings_.keep(kPriceOfZero, facts(held_), /*said=*/true); }

  public:
    ZeroPrices(const Config& config, const Cursor& cursor, const Strategy& strategy, EngineWarnings& warnings)
        : config_(config), cursor_(cursor), strategy_(strategy), warnings_(warnings), seen_(cursor.zeros) {
        if (!seen_) return;
        note();
        say(false);
    }
    ZeroPrices(const ZeroPrices&) = delete;
    ZeroPrices& operator=(const ZeroPrices&) = delete;
    ~ZeroPrices() {
        try { if (cursor_.zeros != said_) say(false); } catch (...) {}
    }
    // Behind each new input.
    void look() {
        if (std::exchange(seen_, cursor_.zeros) == cursor_.zeros) return;
        const bool held = !held_ && holds_position(strategy_);
        held_ = held_ || held;
        note();
        if (held || !said_) say(held);
    }
};
// Refuses a history that doesn't fit the hours. That of a market with a night never fits hours that are cut at
// midnight. The library warns of these when a run starts, and this one won't. By itself the refusal would send a person
// to the days off, so the warning goes ahead of it.
void judge_history(const Config& c, const NativeConfigValues& clock, const std::vector<pf_bar_t>& rows) {
    try {
        require_native_warmup(clock, rows, !c.native.present && c.market_profile.empty());
    } catch (const std::runtime_error&) {
        auto type = c.native.type;
        for (const auto& [name, value] : c.syminfo)
            if (name == "type") type = value;
        if (const auto cut = pineforge::native_calendar::cut_at_midnight(clock.session, type))
            warn(pineforge::native_calendar::kCutAtMidnight, parse_json(*cut));
        throw;
    }
}
// Checks the hours of the history and works out whether this market can trade at 0 or below: as the user says, else by
// a price below 0 in the history. Where it can't, a script's rows with such a price are time without a trade, as in the
// feed: the check sees those that stand for a bar of their own, so that no bar is missing there, and the strategy gets
// none. The history of a program stays as it is, and the engine refuses such a row in it. Where the bars of this feed
// open is told by the rows that have a price.
// Gives the facts of the warning that it says about a price below 0, or null.
Json take_history(Config& c, const NativeConfigValues& clock, std::vector<pf_bar_t>& rows, Cursor& cursor) {
    const auto lowest = [](const pf_bar_t& row) { return std::min({row.open, row.high, row.low, row.close}); };
    const auto below = [&](const pf_bar_t& row) { return lowest(row) < 0; };
    const auto priced = [&](const pf_bar_t& row) { return lowest(row) > 0; };
    const auto first = std::find_if(rows.begin(), rows.end(), below);
    cursor.at_zero = first != rows.end();
    bool said = false;
    for (const auto& [key, value] : c.syminfo) {
        if (key != "trades_at_zero") continue;
        if (value != "0" && value != "1") throw std::runtime_error(key + " is true or false");
        cursor.at_zero = value == "1";
        said = true;
    }
    const bool whole = cursor.at_zero || c.native.present;
    if (!whole && std::none_of(rows.begin(), rows.end(), priced))
        throw std::runtime_error("the warmup has a price at or below 0 in each row, so it holds no bar");
    std::vector<pf_bar_t> traded;  // shorter rows open at their stamps, and there can be millions of them
    if (!whole && !c.input_clock->is_fixed())
        std::copy_if(rows.begin(), rows.end(), std::back_inserter(traded), priced);
    c.openings = RowOpenings(clock, traded.empty() ? rows : traded, c.trading_days);
    Json facts;
    if (cursor.at_zero && !said) {
        facts = price_facts(c, std::string("the history has prices below 0, so this market counts as one that can "
                "trade at 0 or below, and such a price in the feed is taken as well")
            + (c.native.present ? "" : "; if it can't trade there, say `trades_at_zero`: false in its facts "
                                       "(--syminfo trades_at_zero=false)"),
            static_cast<std::uint64_t>(std::count_if(first, rows.end(), below)), c.openings.of(first->timestamp));
        warn(kPricesBelowZero, facts);
    }
    if (whole) {
        judge_history(c, clock, rows);
        return facts;
    }
    const auto told = rows.back().timestamp;
    std::vector<std::size_t> zeros;
    std::size_t kept = 0;
    bool due = false;
    std::int64_t opens = 0, before = std::numeric_limits<std::int64_t>::min();  // the opening of the last row kept
    for (auto row : rows) {
        opens = c.openings.of(row.timestamp);
        if (!priced(row)) {
            // Two rows can stand for one day, as Friday's and Saturday's where a file stamps its days at the close.
            due = opens > before && has_own_bar(c, row.timestamp, opens)
                && pineforge::native_calendar::in_session(*c.input_calendar, opens, c.input_calendar_memo);
            cursor.no_trade(due ? opens : row.timestamp, lowest(row));
            if (!due) continue;
            row.open = row.high = row.low = row.close = 0;
            zeros.push_back(kept);
        }
        before = opens;
        rows[kept++] = row;
    }
    rows.resize(kept);
    judge_history(c, clock, rows);
    if (!cursor.zeros) return facts;
    kept = 0;
    auto zero = zeros.begin();
    for (std::size_t place = 0; place < rows.size(); ++place) {
        if (zero != zeros.end() && *zero == place) ++zero;
        else rows[kept++] = rows[place];
    }
    rows.resize(kept);
    // Behind the last bar they tell the time, so that the first bar of the feed can follow. A Saturday's midnight by
    // UTC can lie in Friday's evening, and there the run has come further already.
    if (told > rows.back().timestamp) {
        const auto until = quiet_by(c, told, due ? opens : told, due && bar_opening(c, told) == opens);
        if (until >= input_close(c, bar_opening(c, rows.back().timestamp))) cursor.quiet_until = until;
    }
    return facts;
}
int run_stream(Config c, Strategy& strategy, std::optional<LiveMemory>& memory, SavedRun& saved) {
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
    if (!counted) original = read_warmup(c.warmup, ANY_SIZE);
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
        original = read_warmup(memory->history(), ANY_SIZE, static_cast<std::size_t>(memory->bars()));
        artifacts.warmup = original.sha256;
    }
    if (original.refused) std::rethrow_exception(original.refused);
    auto& warmup = original.bars;
    // What the warmup and the feed hold: the chart's own bars, or finer ones.
    c.input_clock = pineforge::native_calendar::parse_timeframe(c.input_tf);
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
    c.prints_at_breaks = (c.native.optional_mask & PF_NATIVE_SPEC_OPTIONAL_PRINTS_AT_BREAKS) != 0;
    if (c.native.present) c.last_print = c.native.last_print;
    for (const auto& [key, value] : c.syminfo)
        if (key == "closing_prints") {
            const double prints = parse_json(value).real();
            c.closing_prints = prints > 0;
            c.prints_at_breaks = prints == 2;
        }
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
    clock.input_tf = c.input_tf;
    clock.script_tf = c.script_tf;
    clock.timezone = c.timezone;
    clock.chart_timezone = c.chart_timezone;
    clock.session = c.session;
    // The strategy asks the same for a run over all bars, with the same hours.
    const auto ends_early = [&c](std::int64_t seconds) {
        return pineforge::session_grid_policy::opens_in_break(c.session, c.timezone, seconds * 1000);
    };
    if (!capabilities_receipt.empty()) {
        // A script is worked out once on each whole chart bar, also where it joins the bar itself.
        require_close_only_capabilities(capabilities_receipt,
                                       confirmed_bar_receipt,
                                       c.mode, c.native.present ? c.input_tf : c.script_tf, c.script_tf,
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
    if (c.prints_at_breaks) clock.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_PRINTS_AT_BREAKS;
    Cursor cursor;
    const auto below_zero = take_history(c, clock, warmup, cursor);
    require_told_prints(c, warmup);
    std::string deployment, parts;
    {
        const auto given = run_identity(c, artifacts, c.openings.of(warmup.back().timestamp));
        deployment = sha256_hex(given.dump());
        // All that the identity takes in here and below, sorted by its parts. A new ledger keeps a sum for each.
        parts = identity_parts(given, {
            {"module", "capabilities", capabilities_receipt}, {"module", "confirmed_bars", confirmed_bar_receipt},
            {"module", "settings", settings_receipt}, {"settings", "order_events", c.order_events ? "true" : "false"},
            {"settings", "limit_fill_penetration_ticks", std::to_string(c.native_limit_fill_penetration_ticks)},
            {"settings", "ratio_interval", std::to_string(c.ratio_interval)},
            {"webhook", "routes", c.routing.routed ? c.routing.file_identity : ""}});
    }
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
    // A runner before 1.4.0 named a ledger of one-minute input under a longer chart just so and filled its orders
    // otherwise. The two must not be taken for one. Among the parts the settings hold both timeframes.
    if (!c.native.present && c.input_tf != c.script_tf)
        deployment = sha256_hex(deployment + ":finer-bars-v1");
    const auto warmup_end = c.openings.of(warmup.back().timestamp);
    cursor.bar_timestamp = bar_opening(c, warmup.back().timestamp);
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
        const LiveHeap::Work work;
        if (!saved.load(live, warmup, c.input_tf, c.script_tf)) strategy.begin(c, warmup, cursor.quiet_until);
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
    ledger_options.identity_parts = parts;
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
    // Where the ledger has noted the facts of its run, a refusal names those that this start has otherwise.
    const auto with_other_facts = [&c](const std::string& text) {
        const auto other = pineforge::runner::other_facts(facts_of(c), ledger_note(c));
        return other.empty() ? text : text + "; this start has other facts than the ledger's run: " + other;
    };
    const auto open_ledger = [&]() -> Ledger {
        try {
            return Ledger(c.ledger, deployment, c.max_ledger_bytes, ledger_options);
        } catch (const std::runtime_error& error) {
            std::string text = error.what();
            if (text.find("deployment identity") == std::string::npos) throw;
            // It names the parts of the identity that this start has otherwise, too. A ledger from before has noted
            // none.
            try {
                const auto others = other_identity_parts(LedgerView(c.ledger).identity_parts(), parts);
                if (!others.empty()) text += "; what this start has otherwise than the ledger's run: " + others;
            } catch (const std::exception&) {}  // the refusal stands without them
            throw std::runtime_error(with_other_facts(text));
        }
    };
    Ledger ledger = open_ledger();
    ServiceFile service(c.status_file, c.status_interval * 1000);
    ledger.bind_routing(c.routing.stored_document());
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
            if (const auto delta = parse_own_json(stored); delta.find("fields"))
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
    const std::string day_came_late = c.input_symbol.session_holidays.empty()
            && c.input_symbol.session_corrections.empty() ? ""
        : ". If session_holidays or session_corrections has a new day since the last start, it came too late for this "
          "ledger: begin a new one";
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
        if (!saved.inputs()) {
            const auto first_report = [&] {
                ledger.verify_first_report(
                    [&](pineforge::live::ReportByteSink& sink) { report_deltas.write_first(sink); },
                    [&] { return report_deltas.full_json(); });
            };
            try {
                first_report();
            } catch (const pineforge::live::ReportMismatch& mismatch) {
                // As with the last inputs below: the history can end otherwise with the day behind it known.
                if (recorded) throw std::runtime_error(with_other_facts(mismatch.what() + day_came_late));
                if (!listed_day_behind(c, cursor)) throw;
                ledger.forget_first_report();
                first_report();
                std::cerr << "pineforge-live: notice: the run knows the listed day behind its history only now, so "
                             "the report of the history is recorded anew\n";
            }
        }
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
    // The run can have stopped in front of a day that nobody had named yet. With the day known, the last inputs end
    // what they had left open, such as a chart bar that an early close cuts short. They are recorded anew then, as in
    // a run that knew the day from the start. An input that has given an order away stays as it is.
    std::vector<pineforge::live::RecordedInput> anew;
    const auto ends_open = [&](std::uint64_t from) {
        for (auto i = from; i < recorded; ++i) {
            const auto row = ledger.input(i);
            if (!row || !row->events.empty() || row->canonical_json == kStreamEndRecord
                || (i > from && !nothing_traded(cursor, parse_own_json(row->canonical_json)))) return false;
        }
        return listed_day_behind(c, cursor);
    };
    for (std::uint64_t i = saved.inputs(); i < recorded; ++i) {
        if (stopped)
            return 0;
        auto row = ledger.replay_input(i);
        if (!row)
            throw std::runtime_error("ledger input hole");
        if (i + 1 == recorded)
            ledger_final = row->canonical_json == kStreamEndRecord;
        auto parsed_input = parse_own_json(row->canonical_json);
        std::vector<Event> events;
        taken_hash.reset();
        const auto zeros = cursor.zeros;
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
            throw std::runtime_error(std::string(gap.what()) +
                " (the ledger holds this bar and cannot go on: begin a new one)");
        }
        const auto state_hash = strategy.state_hash();
        taken_hash = state_hash;
        const bool same = row->state_hash == std::to_string(state_hash) && events.size() == row->events.size();
        if (anew.empty() && !same && !ends_open(i))
            throw std::runtime_error(with_other_facts("native replay state/action count mismatch"
                + (cursor.zeros == zeros ? day_came_late : ": input " + std::to_string(i + 1) + " has a price at or "
                   "below 0, and the version that recorded it took that for a price: begin a new ledger")));
        if (same && anew.empty()) {
            for (std::size_t k = 0; k < events.size(); ++k)
                if (events[k].id != row->events[k].id || events[k].payload != row->events[k].payload ||
                    events[k].target_id != row->events[k].target_id ||
                    events[k].delivery_id != row->events[k].delivery_id)
                    throw std::runtime_error("native replay order-action mismatch");
            verify_report(i + 1, state_hash, row->report_json, verified_report_checkpoint);
        } else {
            const bool last = c.ratio_interval > 1 && !row->report_json.empty()
                && stored_report_ratio_cursor(row->report_json, true) == i + 1;
            cumulative_report(strategy, deployment, i + 1, report_deltas, report_accumulator, state_hash, last,
                [&](std::uint64_t hash, const std::string& payload) {
                    anew.push_back({i, row->canonical_json, std::to_string(hash), payload, {}});
                    for (const auto& event : events) anew.back().events.push_back({event, 0, 0});
                });
        }
        strategy.clear(strategy.state);
        if (!ledger_final && recorded - i <= 2) last_feed_input = std::move(parsed_input);
        if (i + 1 > latest_report) {
            latest_report = i + 1;
            recovering.members["metrics"].members["report_cursor"] = num(latest_report);
        }
        service.publish(recovering);
    }
    if (!anew.empty()) {
        ledger.commit_last_inputs_anew(anew);
        std::cerr << "pineforge-live: notice: the run knows the listed day behind its last bar only now. "
                     "Inputs recorded anew: " << anew.size() << '\n';
    }
    // Of a run that goes on from its saved state the last input isn't played again.
    const auto feed_inputs = ledger_final ? recorded - 1 : recorded;
    if (feed_inputs && saved.inputs() >= feed_inputs)
        last_feed_input = parse_own_json(ledger.input(feed_inputs - 1)->canonical_json);
    // Ahead of each save, which keeps the engine's list as it was read last.
    EngineWarnings engine_warnings(saved.loaded() ? ledger.run_warnings() : std::string());
    constexpr char days_off_code[] = "market_profile_days_off";
    // Each start looks for these itself.
    for (const char* code : {days_off_code, kPriceOfZero, kPricesBelowZero}) engine_warnings.leave_out(code);
    engine_warnings.say(strategy);
    if (below_zero.kind != Json::Kind::Null) engine_warnings.keep(kPricesBelowZero, below_zero, /*said=*/true);
    ZeroPrices zero_prices(c, cursor, strategy, engine_warnings);
    saved.go_on(live, recorded);
    if (!c.facts_note.empty()) ledger.note_market_profile(c.facts_note);
    // Says once that a profile's days off are missing: here, or when the run comes to the end of them.
    bool days_off_said = c.market_profile.empty();
    const auto say_days_off = [&](const Json* input) {
        if (days_off_said) return;
        const auto missing = pineforge::runner::days_off_missing(c.market_profile, c.days_off, c.days_off_until,
            c.session, input ? std::max(warmup_end, input_time(*input)) : warmup_end);
        days_off_said = !missing.empty();
        if (!days_off_said) return;
        std::cerr << "pineforge-live: warning: " << missing << '\n';
        engine_warnings.keep(days_off_code, Json::object({{"hint", Json::string(missing)}}), /*said=*/true);
    };
    say_days_off(feed_inputs ? &last_feed_input : nullptr);
    engine_warnings.note(ledger);
    if (memory) memory->forget_history(); // from here on no start begins again
    // A run that has ended can't go on, so its state is of no use.
    if (!ledger_final) saved.save_now(live, recorded, whole_report);
    std::uint64_t feed_recorded = ledger_final ? recorded - 1 : recorded;
    ledger.checkpoint_recovered_report(recorded);
    if (c.from_input > feed_recorded)
        throw std::runtime_error("from-input skips unrecorded inputs");
    if (strategy.has_current_engine_layout) {
        // The lots that the warmup and the recorded inputs leave open, oldest first.
        std::string held;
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
    std::uint64_t processed = 0, replayed_prefix = 0;
    DeliveryWorker delivery(ledger, c.routing.delivery, std::move(targets), std::nullopt,
                            [] { return stopped != 0; }, c.control_dir, deployment);
    bool storage_stop = false;
    bool prefix_verified = feed_recorded == 0 || c.from_input == feed_recorded;
    std::uint64_t source_timestamp = static_cast<std::uint64_t>(input_close(c, warmup_end));
    std::uint64_t intake_bytes = 0;
    const auto source_time = [&](const Json& record, const auto& self) -> std::uint64_t {
        const auto type = record.at("type").text();
        if (type == "batch") {
            std::uint64_t newest = 0;
            for (const auto& event : record.at("events").items) newest = std::max(newest, self(event, self));
            return newest;
        }
        if (type == "bar")
            return static_cast<std::uint64_t>(input_close(
                c, c.openings.of(record.at("bar").at("ts_open").integer<std::int64_t>())));
        return record.at("ts").integer<std::uint64_t>();
    };
    if (feed_recorded) source_timestamp = source_time(last_feed_input, source_time);
    last_feed_input = {};
    // Arrival age includes processing; it is independent of the stdin deadline clock.
    std::optional<std::chrono::steady_clock::time_point> feed_last_input;
    const auto note_feed_input = [&] { feed_last_input = std::chrono::steady_clock::now(); };
    AnnouncedPrints announced_prints(c, cursor);
    LedgerObservability ledger_observability(c.ledger, c.ledger_warn_fraction);
    auto last_pulse = std::chrono::steady_clock::time_point{};
    std::string last_state;
    std::string last_storage_state;
    bool last_ready = false;
    const auto pulse = [&](bool force = false) {
        announced_prints.look();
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
        auto pending = parse_own_json(ledger.delivery_metrics_json(now));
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
                throw std::runtime_error("input conflicts with committed prefix");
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
            } catch (const InputGap&) { service.input_gap(); throw; }
            const auto calculation = std::chrono::steady_clock::now() - begun;
            const bool last = final_input || (c.max_events && processed + 1 >= c.max_events);
            auto report = cumulative_report(strategy, deployment, index + 1, report_deltas,
                report_accumulator, std::nullopt, last, [&](std::uint64_t hash, const std::string& payload) {
                    ledger.commit_input(index, canonical, hash, events, payload);
                    taken_hash = hash;
                });
            strategy.clear(strategy.state);
            ++processed;
            source_timestamp = source_time(frame, source_time);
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
            zero_prices.look();
            say_days_off(&frame);
            if (c.closing_prints) announced_prints.follow(frame);
            engine_warnings.note(ledger);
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
            throw std::runtime_error("input snapshot omits committed prefix");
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
            auto report = cumulative_report(strategy, deployment, end_index + 1, report_deltas,
                report_accumulator, std::nullopt, true, [&](std::uint64_t hash, const std::string& payload) {
                    ledger.commit_input(end_index, end_canonical, hash, events, payload);
                });
            strategy.clear(strategy.state);
            engine_warnings.say(strategy, true);
            engine_warnings.note(ledger);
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
        const auto pending = ledger.unsent_count();
        const auto status = parse_own_json(LedgerView(c.ledger).status_json());
        std::string guidance;
        for (const auto& [target, value] : status.at("targets").members)
            if (value.at("unsent").integer<std::uint64_t>())
                guidance += "; run `pineforge-live redeliver --ledger " + c.ledger +
                    " --deployment " + deployment + " --target " + target + "`";
        throw std::runtime_error(reason + "; " + std::to_string(pending) + " actions not sent" + guidance);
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

// Whether a refusal says that the data don't fit the hours: with a bar off their grid and with one in the closed market
// or, where `missing` is asked for, with one that is missing.
bool about_hours(std::string_view refusal, bool missing) {
    const auto has = [&](std::string_view words) { return refusal.find(words) != refusal.npos; };
    const bool closed = has("market is closed at");
    if (missing) return has("missing bar opens at") || (has("warmup bar is not aligned") && !closed);
    return closed || has("is not aligned");
}

int run(int argc, char** argv) {
    auto c = args(argc, argv);
    for (const auto& text : c.told) std::cerr << "pineforge-live: notice: " << text << '\n';
    const auto chart = pineforge::native_calendar::parse_timeframe(c.script_tf);
    const bool days = chart && chart->is_calendar();
    const auto sister = c.sister;
    const auto name_sister = [&](bool shown) {
        const auto words = pineforge::runner::sister_fits(sister, days, shown);
        if (!words.empty()) std::cerr << "pineforge-live: warning: " << words << '\n';
    };
    name_sister(false);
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
            if (ran_out_of_memory()) throw std::runtime_error(memory->failure(error.what()));
            // The data can be those of the market's other profile.
            if (!days) name_sister(about_hours(error.what(), sister.extended));
            throw;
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

int ledger_command(int argc, char** argv) {
    const std::string command = argv[1];
    std::string path, target, deployment, control_dir;
    std::uint64_t after = 0, from = 1, max_ledger_bytes = 0;
    double ledger_warn_fraction = kDefaultLedgerWarnFreeFraction;
    std::optional<std::uint64_t> at_input;
    bool follow = false, failed_only = false, verify_full = false, delta_base = false;
    std::set<std::string> seen;
    for (int index = 2; index < argc; ++index) {
        const std::string option = argv[index];
        if (!seen.insert(option).second) throw std::runtime_error("duplicate option: " + option);
        if (command == "actions" && option == "--follow") { follow = true; continue; }
        if (command == "redeliver" && option == "--failed-only") { failed_only = true; continue; }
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
        auto status = parse_own_json(view.status_json());
        status.members["ledger_storage"] = LedgerObservability(path, ledger_warn_fraction, false).sample(view.input_count());
        const auto warned = view.run_warnings();
        if (!warned.empty()) status.members["warnings"] = parse_own_json(warned);
        std::cout << status.dump() << '\n';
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
    if (document.empty()) throw std::runtime_error("resume this phase-A ledger with run before redelivering");
    auto routing = restore_routes(document);
    if (!routing.targets.count(target)) throw std::runtime_error("undefined webhook target: " + target);
    if (!from || from > static_cast<std::uint64_t>(INT64_MAX))
        throw std::runtime_error("redeliver from must be 1..INT64_MAX");
    if (!control_dir.empty()) {
        const auto identifier = sha256_hex(deployment + ":" + std::to_string(getpid()) + ":" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ControlDirectory controls(control_dir, false);
        if (!ledger_running(path)) throw std::runtime_error("no runner owns this ledger; use offline redeliver");
        controls.submit(Json::object({{"schema_version", Json::string("pineforge-redelivery-request/v1")},
            {"deployment", Json::string(deployment)}, {"request_id", Json::string(identifier)},
            {"target", Json::string(target)}, {"from", num(from)}, {"failed_only", Json::boolean(failed_only)}}));
        std::cout << Json::object({{"request_id", Json::string(identifier)}, {"queued", Json::boolean(true)}}).dump() << '\n';
        return 0;
    }
    for (auto position = routing.targets.begin(); position != routing.targets.end();) {
        if (position->first != target) position = routing.targets.erase(position);
        else ++position;
    }
    auto targets = routing.load_secrets();
    Ledger ledger(path, view.identity(), max_ledger_bytes);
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
        if (const auto code = pineforge::runner::print_market_profiles(argc, argv, "pineforge-live")) return *code;
        const std::string command = argv[1];
        if (command == "probe") return probe_command(argc, argv);
        if (command == "actions" || command == "status" || command == "redeliver" || command == "report")
            return ledger_command(argc, argv);
        return run(argc, argv);
    } catch (const LedgerBudgetExceeded &e) {
        std::cerr << "pineforge-live: " << e.what() << '\n';
        return 3;
    } catch (const std::exception &e) {
        std::cerr << "pineforge-live: " << e.what() << '\n';
        return 1;
    } catch (...) {
        std::cerr << "pineforge-live: unknown C++ exception\n";
        return 1;
    }
}
