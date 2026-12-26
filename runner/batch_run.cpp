// SPDX-License-Identifier: Apache-2.0
#include "batch_memory.hpp"
#include <pineforge/detail/heap_files.hpp>
#include <pineforge/metrics_fold.hpp>
#include <filesystem>
#include <map>

namespace pineforge::batch {
namespace {
using Buffer = std::array<char, 4096>;
struct Limit {
    using Setter = int (*)(const int64_t*, char*, std::size_t);
    Setter setter;
    Buffer error{};
    Limit(Setter fn, std::optional<int64_t> value, const char* option) : setter(fn) {
        if (!fn && value) throw Unsupported(option);
        if (fn && fn(value ? &*value : nullptr, error.data(), error.size()))
            throw Failure(string("error: ") + option + ": " + error.data(),
                          "run_request_invalid", object({{"option","arguments"}}));
    }
    ~Limit() { if (setter) setter(nullptr, error.data(), error.size()); }
};

Value receipt(const Run& run) {
    const auto get = PF_BATCH_OPTION(run.lib, strategy_get_effective_settings);
    if (!get) return {};
    Buffer error{};
    std::size_t n = 0;
    if (get(run.state, nullptr, 0, &n, error.data(), error.size()) != PF_SETTINGS_BUFFER_TOO_SMALL
        || n == 0 || n > 16 * 1024 * 1024) return {};
    vector<char> data(n + 1);
    if (get(run.state, data.data(), n, &n, error.data(), error.size())) return {};
    try {
        auto result = parse(data.data());
        if (result.at("version").integer() == 1) return result;
    } catch (const std::runtime_error&) {}
    return {};
}

[[noreturn]] void rejected(const Run& run, bool input, const string& key, int status, const string& message) {
    const string method = input ? "strategy_set_input" : "strategy_set_override";
    const auto reason = method + ": " + message;
    if (status != PF_SETTINGS_INVALID_ARGUMENT && status != PF_SETTINGS_UNSUPPORTED)
        throw Failure(reason, "engine_unclassified_error");
    if (message == "settings are frozen after execution begins" || message == "input was not installed"
        || message == "null strategy, key or value") throw Failure(reason, "engine_invariant");
    static const std::map<string, string> codes = {
        {"expected an integer","expected_integer"}, {"invalid integer exponent","invalid_integer_exponent"},
        {"invalid integer or trailing bytes","invalid_integer_or_trailing_bytes"},
        {"expected an integral value","expected_integral_value"}, {"integer out of range","integer_out_of_range"},
        {"invalid integer sign","invalid_integer_sign"}, {"expected a finite decimal number","expected_finite_decimal"},
        {"invalid numeric exponent","invalid_numeric_exponent"}, {"invalid number or trailing bytes","invalid_number_or_trailing_bytes"},
        {"number out of finite range","number_out_of_finite_range"}, {"number underflows to zero","number_underflows_to_zero"},
        {"number cannot be consumed by the strategy getter","number_not_consumable"},
        {"invalid boolean","invalid_boolean"}, {"invalid enum option","invalid_enum_option"},
        {"value below minimum","value_below_minimum"}, {"value above maximum","value_above_maximum"},
        {"invalid input option","invalid_input_option"}, {"unknown input key","unknown_key"},
        {"unknown override key","unknown_key"}, {"ambiguous input key","ambiguous_key"}};
    auto it = codes.find(message);
    if (message == "input cannot be honoured by this compiled strategy" ||
        (it == codes.end() && status == PF_SETTINGS_UNSUPPORTED))
        throw Failure(reason, "setting_unsupported");
    auto args = object({{"entrypoint",method},{"reason",it == codes.end() ? "unparseable_value" : it->second}});
    if (input) {
        auto doc = receipt(run);
        for (const auto& row : doc.get("inputs").items)
            if (row.get("name").value == key) args["input"] = key;
    }
    throw Failure(reason, "setting_rejected", args);
}

// The order tables of a jailed run. Only the last one takes room, two rows for each bar of the chart.
bool set_tables(const Library& lib, pf_strategy_t state, int64_t bars) {
    const pf_scratch_tables_v1 limits{sizeof limits,1,1,0, 0,0,0,0,0,0,0,0,0,0,
                                     2ULL*static_cast<std::uint64_t>(bars)};
    return !PF_BATCH_API(lib,strategy_set_scratch_tables_v1)(state,&limits);
}

// The total for the engine's stores. One that is too small for them never stops a run: they get the
// smallest total, which the engine names in its refusal, and the program says so once.
void limit_stores(const Library& lib, pf_strategy_t state, std::uint64_t total) {
    const auto set = PF_BATCH_OPTION(lib, strategy_set_cache_policy_v1);
    if (!set)
        throw Failure("memory limit requires strategy_set_cache_policy_v1",
                      "strategy_library_incompatible", object({{"reason","setter_missing"}}));
    const auto give = [&](std::uint64_t bytes) {
        const pf_cache_policy_entry_v1 entry{PF_CACHE_KIND_TOTAL_MEMORY, 0, bytes};
        const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &entry, {}};
        if (!set(state, &policy)) return;
        const Failure refused("cache policy rejected", "engine_unclassified_error");
        check_engine_status(lib, state, &refused);
    };
    try {
        give(total);
    } catch (const Failure& refused) {
        const string least = refused.args.get("minimum_bytes").value;
        if (refused.args.get("reason").value != "value_below_minimum" || least.empty()) throw;
        give(std::stoull(least));
        static bool told = false;
        if (!std::exchange(told, true))
            std::fprintf(stderr, "pineforge-run: the memory limit of %s bytes for the engine's stores is below "
                         "the smallest one; they get %s bytes\n", std::to_string(total).c_str(), least.c_str());
    }
}

void install(Run& r, const Options& o, const Inputs& inputs, bool checked) {
    const auto& lib = r.lib;
    {
        Limit history(PF_BATCH_OPTION(lib, pf_ta_lookback_limit_set_checked),
                      o.lookback, "--limit-ta-lookback");
        Limit arrays(PF_BATCH_OPTION(lib, pf_array_elements_limit_set_checked),
                     o.array_limit, "--limit-array-elements");
        Limit matrices(PF_BATCH_OPTION(lib, pf_matrix_elements_limit_set_checked),
                       o.matrix_limit, "--limit-matrix-elements");
        // Without this setter a library's maps have no end, which is what a 0 asks for.
        const auto pairs = PF_BATCH_OPTION(lib, pf_map_pairs_limit_set_checked);
        Limit maps(pairs, !pairs && o.map_limit == 0 ? std::nullopt : o.map_limit, "--limit-map-pairs");
        Limit series(PF_BATCH_OPTION(lib, pf_output_series_limit_set_checked),
                     o.series_limit == 0 ? std::nullopt : o.series_limit, "--limit-output-series");
        Buffer error{};
        int status = 0;
        if (checked)
            status = PF_BATCH_API(lib, strategy_create_checked)(nullptr, &r.state, error.data(), error.size());
        else r.state = PF_BATCH_API(lib, strategy_create)("{}");
        if (status || !r.state)
            throw Failure(string("strategy_create failed") + (error[0] ? ": " + string(error.data()) : ""),
                          "strategy_create_failed");
    }
    // Every run is configured here, so none starts without the limit.
    if (o.memory_limit) limit_stores(lib, r.state, *o.memory_limit);
    for (bool input : {true, false}) {
        const auto& pairs = input ? o.inputs : o.overrides;
        const auto legacy = input ? PF_BATCH_API(lib, strategy_set_input) : PF_BATCH_API(lib, strategy_set_override);
        const auto set = input ? PF_BATCH_OPTION(lib, strategy_set_input_checked) :
                                 PF_BATCH_OPTION(lib, strategy_set_override_checked);
        for (std::size_t i = 0; i < pairs.keys.size(); ++i) {
            const auto key = pairs.keys[i].c_str();
            const auto value = pairs.items[i].value.c_str();
            if (checked) {
                Buffer error{};
                int status = set(r.state, key, value, error.data(), error.size());
                if (status) rejected(r, input, pairs.keys[i], status, error.data());
            } else legacy(r.state, key, value);
        }
    }
    r.info = install_feeds(lib, r.state, inputs);
    if (auto fn = PF_BATCH_OPTION(lib, strategy_set_trade_start_time); fn && o.start)
        fn(r.state, *o.start);
    if (auto fn = PF_BATCH_OPTION(lib, strategy_set_chart_timezone); fn && !o.zone.empty())
        fn(r.state, o.zone.c_str());
    if (auto fn = PF_BATCH_OPTION(lib, strategy_set_magnifier_volume_weighted); fn && o.weighted)
        fn(r.state, 1);
    const auto& aux = inputs.aux_security;
    if (aux.count) {
        // The rows live in the inputs until the run ends. Lent, no bar is held twice. A library
        // from before this function copies them.
        const auto lend = PF_BATCH_OPTION(lib, strategy_set_aux_security_feed_borrowed_v1);
        const auto install = lend ? lend : PF_BATCH_API(lib, strategy_set_aux_security_feed);
        if (install(r.state, aux.data(), aux.count, o.aux_input_tf.c_str())) {
            const Failure refused("engine rejected auxiliary request.security feed",
                                  "security_feed_refused", object({{"reason","aux_feed_shape"}}));
            check_engine_status(lib, r.state, &refused);
        }
    }
    const auto& finer = inputs.aux_security_finer;
    if (finer.count && PF_BATCH_API(lib, strategy_set_aux_security_finer_feed)(
            r.state, finer.data(), finer.count, o.finer_input_tf.c_str())) {
        const Failure refused("engine rejected second auxiliary request.security feed",
                              "security_feed_refused", object({{"reason","aux_feed_shape"}}));
        check_engine_status(lib, r.state, &refused);
    }
    const auto& chart = inputs.magnifier_chart;
    if (chart.count && PF_BATCH_API(lib, strategy_set_chart_bars)(r.state, chart.data(), chart.count)) {
        const Failure refused("engine rejected the chart's own bars", "chart_bars_unreadable",
                              object({{"reason","value"}}));
        check_engine_status(lib, r.state, &refused);
    }
    if (o.outputs && PF_BATCH_API(lib,strategy_outputs_set_enabled)(r.state,1)) {
        r.check_status();
        throw Failure("--outputs: the library refused to record","outputs_rejected",object({{"reason","not_declared"}}));
    }
    if (o.jailed) {
        if (!PF_BATCH_OPTION(lib,strategy_set_scratch_tables_v1))
            throw Failure("bounded-memory execution requires strategy_set_scratch_tables_v1",
                          "strategy_library_incompatible",object({{"reason","setter_missing"}}));
        if (!set_tables(lib,r.state,inputs.chart.count))
            throw Failure("the fresh strategy refused its scratch-table manifest","engine_invariant");
        if (o.live_limit) {
            auto limit = PF_BATCH_OPTION(lib,strategy_set_scratch_live_order_ids_limit_v1);
            if (!limit)
                throw Failure("--limit-live-order-ids requires strategy_set_scratch_live_order_ids_limit_v1",
                              "strategy_library_incompatible",object({{"reason","setter_missing"}}));
            if (limit(r.state,*o.live_limit))
                throw Failure("the fresh strategy refused its live order ID limit","engine_invariant");
        }
        auto admit = PF_BATCH_OPTION(lib,strategy_require_report_scratch_arena_v1);
        if (!admit)
            throw Failure("the jailed profile requires strategy_require_report_scratch_arena_v1",
                          "strategy_library_incompatible",object({{"reason","symbol_missing"}}));
        // A plan is made before its caller makes the area.
        if (!o.memory_plan && admit(r.state)) {
            r.check_status();
            throw Failure("the jailed profile requires an attached scratch arena","report_sink_failed",
                          object({{"reason","arena_backing"}}));
        }
    }
}
void configure(Run& r, const Options& o, const Inputs& inputs, bool checked, bool body) {
    install(r, o, inputs, checked);
    r.capture.configure(o, r.lib, r.state, body, inputs.origin);
}
// What else a run can hand to the engine, and the call it needs. The last two are parts of the
// --symbol-feeds index, which are known once it is loaded.
struct Further { const char* name; bool used; const char* call; };
std::array<Further, 5> further_data(const Options& o, const Inputs& in) {
    bool columns = false;
    for (const auto& entry : in.instruments)
        for (const auto& feed : entry.feeds) columns = columns || feed.extras;
    return {{{"--trade-totals", !o.totals.empty(), "strategy_set_trade_totals_fd_v1"},
             {"--aux-security-finer-feed", !o.finer_feed.empty(), "strategy_set_aux_security_finer_feed"},
             {"--magnifier-chart", !o.magnifier_chart.empty(), "strategy_set_chart_bars"},
             {"recorded", !in.recorded.empty(), "strategy_set_recorded_series"},
             {"extras", columns, "strategy_set_symbol_feed_column"}}};
}
void require_calls(const Library& lib, const Options& o, const Inputs& in) {
    for (const auto& [name, used, call] : further_data(o, in))
        if (used && !lib.optional<void*>(call))
            throw Failure(string(*name == '-' ? "" : "--symbol-feeds: ") + name + ": not supported by this strategy",
                          "strategy_library_incompatible", object({{"reason","setter_missing"}}));
}

// Asks the engine on a handle with the settings of the run, which never runs. No
// bar is there yet: what the feeds add is counted for each symbol and each feed.
EngineMemory ask_engine(const Library& lib, const Options& o, bool checked, int64_t bars) {
    auto plan = PF_BATCH_OPTION(lib, strategy_memory_plan_v1);
    const auto set = PF_BATCH_OPTION(lib, strategy_set_report_sink_v1);
    if (!(plan && set) && (o.process_limited() || !o.memory_plan))
        throw Failure(string(o.process_limited() ? "the process memory limit" :
                             o.contained() ? "--container-memory-limit" : "the memory record") + " requires " +
                      (plan ? "strategy_set_report_sink_v1" : "strategy_memory_plan_v1"),
                      "strategy_library_incompatible", object({{"reason","setter_missing"}}));
    // Without a sink the engine keeps the report rows, and they have no upper number.
    if (!set) plan = nullptr;
    Run asked(lib);
    install(asked, o, Inputs(), checked);
    // The report rows of the run go to a sink. The engine only keeps its name here.
    // A jailed run without one leaves them in its area.
    if (set && !o.keeps_text()) {
        const pf_report_sink_v1 sink{sizeof sink, 1, "/dev/null", "", "/tmp"};
        check(!set(asked.state, &sink), "the fresh strategy refused its report sink");
    }
    EngineMemory memory;
    memory.text = receipt(asked).dump().size();
    if (o.outputs) {
        Buffer error{};
        std::size_t manifest = 0;
        PF_BATCH_API(lib, strategy_outputs_manifest)(asked.state, nullptr, 0, &manifest, error.data(), error.size());
        memory.text += manifest;
        memory.series = std::max(0, PF_BATCH_API(lib, strategy_outputs_series_count)(asked.state));
    }
    if (plan) {
        pf_memory_plan_input_v1 input{};
        input.struct_size = sizeof input;
        input.version = 1;
        // Without a timeframe the engine answers for the one that takes most, so
        // the number is the same for every target timeframe.
        input.input_tf = input.script_tf = "";
        input.bar_magnifier = *o.magnify;
        input.magnifier_samples = o.samples;
        for (const int64_t rows : {int64_t{0}, EngineMemory::far, 2 * EngineMemory::far, bars}) {
            input.chart_bars = rows;
            check(!o.jailed || set_tables(lib, asked.state, rows), "the fresh strategy refused its order tables");
            auto& answer = memory.plans.emplace_back();
            answer.struct_size = sizeof answer;
            answer.version = 1;
            if (plan(asked.state, &input, &answer)) {
                const Failure refused("the engine could not count its memory", "engine_unclassified_error");
                check_engine_status(lib, asked.state, &refused);
            }
        }
    }
    return memory;
}

// Puts the limit for work files where the engine reads it, and keeps it for the program's own. `auto` is
// none: it only counts, so the engine finds no number there.
void hand_over_work_limit(const Options& o) {
    if (o.work_limit_auto) {
        ::unsetenv(work_limit_variable);
        note_open_files();
    }
    if (!o.work_limit) return;
    check(!::setenv(work_limit_variable, std::to_string(*o.work_limit).c_str(), 1),
          "cannot hand over the limit for work files");
    // Nobody has set this number, so it stops no memory of the run on its way to the disk.
    if (o.contained()) ::setenv("PINEFORGE_HEAP_FILES", "on", 0);
    limit_own_files(*o.work_limit);
}

// What the orders, the lots, the names of the trades and the list in the warnings of this run take
// in files, asked far out like the plan. The question reads only.
void count_files(const Library& lib, pf_strategy_t state, BarFiles& files) {
    const auto ask = PF_BATCH_OPTION(lib, strategy_memory_plan_v1);
    pf_memory_plan_input_v1 input{};
    input.struct_size = sizeof input;
    input.version = 1;
    input.chart_bars = EngineMemory::far;
    input.input_tf = input.script_tf = "";
    pf_memory_plan_v1 answer{};
    answer.struct_size = sizeof answer;
    answer.version = 1;
    if (ask && !ask(state, &input, &answer)) files.add_plan(answer);
}

// Whether the run needed more than its files or its scratch area have, where the plan of these
// bars and trades gave them their size.
bool past_plan(const Options& o, const Failure& failure) {
    if (o.jailed) return failure.args.get("reason").value == "arena_exhausted";
    return failure.code == "run_resource_quota_exceeded" && o.contained();
}

// A run that has more in its files than its plan had room for goes on, and says so in one line.
void compare_with_plan(const BarFiles& files, std::uint64_t series, std::int64_t trades) {
    const std::uint64_t used = own_files(), room = files.file_limit(series);
    const std::uint64_t counted = files.counts[BarFiles::closed_trades];
    if (used <= room) return;
    string line = "pineforge-run: the files of this run take " + in_mib(used) + ", and its plan had room for " +
        in_mib(room) + ".";
    if (trades > 0 && static_cast<std::uint64_t>(trades) > counted)
        line += " The plan reckoned with " + std::to_string(counted) + " closed trades, and the run made " +
            std::to_string(trades) + ": name their number with --closed-trades.";
    std::fprintf(stderr, "%s\n", line.c_str());
}
// It goes on as well when nobody can count its bars before they are loaded, as with a pipe where no disk is.
// What the loader refuses too is left to its words.
void run_without_plan(const std::runtime_error& error) {
    const auto* const why = dynamic_cast<const Failure*>(&error);
    if (why && why->code == "run_request_invalid")
        std::fprintf(stderr, "pineforge-run: the files of this run can't be compared with a plan, because %s\n",
                     why->what());
}

// The closed trades of a run that has ended: from its metrics, or where it ended early from its
// report or from the rows that it had published.
std::int64_t trades_made(const Run& run) {
    const auto status = PF_BATCH_OPTION(run.lib, strategy_last_run_status);
    if (status && !status(run.state)) return run.report.metrics.all.num_trades;
    pf_report_sink_receipt_v1 rows{};
    rows.struct_size = sizeof rows;
    rows.version = 1;
    if (const auto ask = PF_BATCH_OPTION(run.lib, strategy_report_sink_receipt_v1)) ask(run.state, &rows);
    return std::max<std::int64_t>(rows.count_t, run.report.total_trades);
}
} // namespace

Run::~Run() { release(); }
void Run::release() {
    if (state) {
        PF_BATCH_API(lib, report_free)(&report);
        PF_BATCH_API(lib, strategy_free)(state);
        state = nullptr;
        report = {};
    }
}

void Run::check_status() const {
    check_engine_status(lib,state);
}
void check_engine_status(const Library& lib, pf_strategy_t state, const Failure* fallback) {
    auto message = PF_BATCH_OPTION(lib, strategy_get_last_error);
    auto code = PF_BATCH_OPTION(lib, strategy_get_last_error_code);
    auto args = PF_BATCH_OPTION(lib, strategy_get_last_error_args);
    auto status = PF_BATCH_OPTION(lib, strategy_last_run_status);
    auto detail = message ? text(message(state)) : "";
    auto name = code ? text(code(state)) : "";
    if (fallback)
        detail = string(fallback->what()) + (detail.empty() ? "" : ": " + detail);
    if (!name.empty()) {
        auto fields = object();
        if (args) {
            try {
                auto doc = parse(text(args(state)));
                if (doc.kind == Value::Kind::Object) fields = std::move(doc);
            } catch (const std::runtime_error&) {}
        }
        throw Failure(detail, name, fields);
    }
    if (fallback) throw Failure(detail, fallback->code, fallback->args);
    if (!detail.empty() || (status && status(state) == 1))
        throw Failure(detail.empty() ? "the run did not complete and the engine reported no error" : detail,
                      code ? "engine_unclassified_error" : "");
}

namespace {
using Receipt = metrics::MetricsExtentReceiptV1;
using Measure = std::int32_t (*)(const void*,Receipt*) noexcept;
bool prefer_streaming(const Library& lib, pf_strategy_t state, bool automatic) {
    using Set = std::int32_t (*)(void*,std::uint32_t,std::uint64_t) noexcept;
    auto set = lib.optional<Set>("strategy_set_metrics_streaming_v1");
    if (!set) return false;
    auto capability = lib.optional<std::int32_t (*)()>("strategy_metrics_only_capability_v1");
    if (automatic && capability && capability() == 0 &&
        lib.optional<Measure>("strategy_metrics_extent_receipt_v1") && !set(state,1,0x37)) return true;
    const auto status = set(state,0,0x7f);
    check(status == 0 || status == -1,"the metrics preference could not be configured");
    return false;
}
bool accepted_extent(Run& run) {
    Receipt receipt{};
    const auto get = run.lib.require<Measure>("strategy_metrics_extent_receipt_v1");
    if (get(run.state,&receipt) || receipt.version != 1 || receipt.struct_size != sizeof receipt) return false;
    run.check_status();
    if (receipt.route == metrics::MetricsRatioRouteV1::LegacyActualCurve) return true;
    const auto& plan = receipt.extent_plan;
    const auto& actual = receipt.actual_extent;
    if (receipt.route != metrics::MetricsRatioRouteV1::Streaming ||
        receipt.route_reason != metrics::MetricsRouteReasonV1::OrderedReplay ||
        receipt.streaming_sharpe != metrics::StreamingSharpeV1::On || receipt.metrics_needed != 0x37 ||
        receipt.plain_subset != 1 || receipt.failed_plain_inputs || receipt.mismatch_fields ||
        receipt.witness != metrics::MetricsExtentWitnessV1::Match || plan.present != 1 ||
        plan.attempt != receipt.actual_attempt || plan.input_generation != receipt.actual_input_generation ||
        plan.admitted_view != receipt.actual_admitted_view || plan.spec_identity != receipt.actual_spec_identity ||
        plan.extent.count != actual.count || plan.extent.empty != actual.empty ||
        plan.extent.first_time_ms != actual.first_time_ms || plan.extent.last_time_ms != actual.last_time_ms)
        return false;
    if (actual.count > 0 && (!run.report.equity_curve || !run.report.equity_curve_len)
        && std::isfinite(run.report.metrics.equity.cagr)) {
        auto read = PF_BATCH_OPTION(run.lib,strategy_initial_capital);
        auto capital = read ? read(run.state) : 0;
        if (receipt.actual_last_equity_valid != 1 || !std::isfinite(receipt.actual_last_equity) ||
            !std::isfinite(capital) || capital <= 0) return false;
        run.extent.emplace(actual.first_time_ms,actual.last_time_ms);
    }
    return true;
}
} // namespace

static std::optional<Report> prepare_inputs(Options& o, Inputs& inputs, Phases& phases, Window& window) {
    phases.advance(0);
    try {
        inputs.chart = load_bars(o.chart, o.binary, o.verify, inputs.rows_of(o.chart), {}, o.selected, nullptr,
                                 o.input_tf);
    } catch (const FeedInputError& error) {
        const string reason = error.reason;
        throw Failure("--ohlcv: " + string(error.what()), "chart_bars_unreadable",
                      object({{"reason", reason == "feed_unreadable" ? string("io") : reason}}));
    }
    judge_chart(o, inputs);
#ifdef PINEFORGE_TEST_PROGRAM
    if (const auto load = env("PF_BATCH_TEST_LOAD"); load == "1" || load == "looks") {
        // No strategy is admitted and no report is published in this test.
        load_feeds(o,inputs);
        for (const auto& entry : inputs.instruments)
            for (const auto& feed : entry.feeds) handoff(feed.bars,true);
        handoff(inputs.chart,false);
        if (std::getenv("PF_BATCH_TEST_GROUP")) {
            void* const volatile room = std::malloc(1024 * 1024);
            const bool found = room != nullptr;
            std::free(room);
            check(found, "no room behind the bars");
        }
        return Report("");
    }
#endif
    if (o.selected) {
        window.prepare(o,inputs);
        if (o.validate_only) {
            Report result("");
            result.start = object({{"engine","pineforge"},{"validation_only",true},
                                   {"report_window",inputs.window}}).dump() + "\n";
            return result;
        }
        load_feeds(o,inputs);
    } else if (!inputs.chart.count)
        throw Failure("--ohlcv: " + o.chart + ": no bars", "chart_bars_unreadable",
                      object({{"reason","empty"}}));
    phases.advance(1);
    return std::nullopt;
}

static Report produce(Options& o, Clock& clock, Phases& phases, Window& window,
                      std::optional<ProcessMemory>& memory) {
    // To count the memory of a run, and in a small container, the library is loaded first and the bars come later.
    bool counted = o.counted(), bars_later = counted;
    if (bars_later) steady_allocator();
    // Whether the program holds itself inside the container that it has found. Then its stores keep their usual
    // sizes, because what has no room goes to files. Elsewhere they get the sizes that fit into a small one. Where
    // the memory can't be counted they keep the usual ones too, and what is wrong with it shows in its usual place.
    bool inside = false, sizes = false;
    const auto runs_uncounted = [&] {
        sizes = false;
        return !o.counted();
    };
    // The report gets these, the library and the run when it still has to read from the engine.
    const auto kept_inputs = std::make_shared<Inputs>();
    Inputs& inputs = *kept_inputs;
    std::optional<BarFiles> files;
    std::uint64_t in_memory = 0, mapped_bars = 0; // bytes of its bar files, for the limit of the container
    if (!o.capabilities) {
        resolve_chart(o, inputs);
        if (o.found_limit) {
            inside = can_stay_inside(o);
            try {
                files.emplace(o, inputs, true);
                in_memory = files->memory_bytes;
                mapped_bars = files->mapped_bytes;
                if (!files->leave_room(*o.found_limit)) {
                    // Sizes that the caller has set stay, and nobody can work them out for each run.
                    sizes = !inside && !o.limited() && !o.memory_limit && !o.uncountable();
                    counted = counted || sizes;
                    if ((inside || sizes) && !bars_later) {
                        bars_later = true;
                        steady_allocator();
                    }
                }
            } catch (const std::runtime_error&) {}
        }
        if (bars_later || o.work_limit_auto) {
            try {
                files.emplace(o, inputs);
                inputs.csv_rows = files->csv_rows;
            } catch (const std::runtime_error& error) {
                if (!runs_uncounted()) throw;
                if (o.work_limit_auto) run_without_plan(error);
                counted = false;
                bars_later = bars_later && inside; // the limit still comes before the bars
            }
        }
        if (!bars_later) {
            auto early = prepare_inputs(o,inputs,phases,window);
            if (early) return std::move(*early);
        }
    }
    hand_over_work_limit(o);
    if (const auto expected = std::getenv("PINEFORGE_STRATEGY_SO_SHA256")) {
        o.so = std::filesystem::absolute(o.so).string();
        if ((bars_later ? file_sha(o.so) : sha(read_file(o.so))) != lowercase(expected))
            throw Failure("cannot load the strategy library: SHA-256 mismatch",
                          "strategy_library_incompatible", object({{"reason","load_failed"}}));
    }
    const auto kept_library = std::make_shared<Library>(o.so);
    const Library& lib = *kept_library;
    const int abi = PF_BATCH_API(lib, pf_abi_version)();
    if (abi != PF_ABI_VERSION)
        throw Failure("pineforge ABI mismatch: .so reports " + std::to_string(abi) +
                      ", harness expects " + std::to_string(PF_ABI_VERSION) + runner::compile_again,
                      "strategy_library_incompatible", object({{"reason","abi_mismatch"},{"abi",abi}}));
    for (auto key : {"strategy_create","strategy_set_input","strategy_set_override",
                     "run_backtest_full","strategy_free","report_free"})
        if (!lib.optional<void*>(key))
            throw Failure(string("the strategy library has no ") + key, "strategy_library_incompatible",
                          object({{"reason","symbol_missing"},{"missing",key}}));
    if (o.capabilities) {
        auto window_api = PF_BATCH_OPTION(lib,pf_selected_window_version);
        auto observer_api = PF_BATCH_OPTION(lib,pf_execution_observer_version);
        const bool ready = window_api && window_api() == 1 && observer_api && observer_api() == 1 &&
            PF_BATCH_OPTION(lib,strategy_set_selected_window_v1) &&
            PF_BATCH_OPTION(lib,strategy_selected_window_counts_v1) &&
            PF_BATCH_OPTION(lib,strategy_set_execution_observer_v1) &&
            PF_BATCH_OPTION(lib,strategy_execution_observation_v1) && Window::available();
        auto capabilities = object({{"selected_window_wire_version",ready ? 1 : 0},
            {"selected_window_contract_revisions",ready ? array({"1.3"}) : array()},
            {"report_policy",ready ? Value("selected-window/v1") : Value{}},
            {"fingerprint_version",ready ? Value(2) : Value{}},
            {"report_shapes",ready ? array({"full/v1"}) : array()},
            {"curve_point_budget",Value{}},{"results_digest_version",Value{}},{"results_digest_platform",Value{}}});
        const unsigned one = 1;
        const bool binary = *reinterpret_cast<const unsigned char*>(&one) && PF_BATCH_OPTION(lib,strategy_set_symbol_feed) &&
            PF_BATCH_OPTION(lib,strategy_set_symbol_facts) && PF_BATCH_OPTION(lib,strategy_set_symbol_feed_borrowed_v1);
        if (binary) capabilities["bars_bin_version"] = 1;
        // A range takes binary bars where a run without one does.
        capabilities["selected_window_bars_bin_version"] = ready && binary ? 1 : 0;
        auto known = array();
        for (const auto& [name, used, call] : further_data(o, inputs))
            if (lib.optional<void*>(call)) known.items.emplace_back(name);
        if (!known.items.empty()) capabilities["options"] = std::move(known);
        Report result("");
        result.start = object({{"engine","pineforge"},{"capabilities",capabilities}}).dump() + '\n';
        return result;
    }
    const auto version = PF_BATCH_OPTION(lib, strategy_settings_api_version);
    int checked = int(version != nullptr) + int(PF_BATCH_OPTION(lib, strategy_create_checked) != nullptr)
                + int(PF_BATCH_OPTION(lib, strategy_set_input_checked) != nullptr)
                + int(PF_BATCH_OPTION(lib, strategy_set_override_checked) != nullptr);
    if (checked && (checked != 4 || version() != 1))
        throw Failure("checked settings API mismatch: the strategy library must export "
                      "strategy_settings_api_version() == 1, strategy_create_checked, "
                      "strategy_set_input_checked and strategy_set_override_checked, or none of them; rebuild.",
                      "strategy_library_incompatible", object({{"reason","settings_api_mismatch"}}));
    struct AbortScope {
        decltype(&pf_run_abort_restore_sigterm_v1) restore;
        ~AbortScope() { if (restore) restore(); }
    } abort{nullptr};
    if (auto install = PF_BATCH_OPTION(lib, pf_run_abort_install_sigterm_v1)) {
        auto restore = PF_BATCH_API(lib, pf_run_abort_restore_sigterm_v1);
        check(!install(), "cannot install abort handler");
        abort.restore = restore;
    }
    if (o.outputs) {
        auto api = PF_BATCH_OPTION(lib,strategy_outputs_api_version);
        if (!api)
            throw Failure("--outputs: this library records no outputs (compile the script as an indicator, or with outputs on)",
                          "outputs_rejected",object({{"reason","not_declared"}}));
        for (auto fn : {"strategy_outputs_manifest","strategy_outputs_set_enabled","strategy_outputs_series_count",
                        "strategy_outputs_bars_len","strategy_outputs_bar_times_copy","strategy_outputs_series_copy",
                        "strategy_outputs_events_len","strategy_outputs_event_get","strategy_outputs_constants_copy"})
            if (!lib.optional<void*>(fn))
                throw Failure(string("--outputs: the library lacks ") + fn + ", which recording needs; rebuild.",
                              "strategy_library_incompatible",object({{"reason","outputs_api_mismatch"}}));
        auto number = api();
        if (number != 1)
            throw Failure("--outputs: the library's outputs API version is " + std::to_string(number) +
                          ", the harness reads 1; rebuild.", "strategy_library_incompatible",
                          object({{"reason","outputs_api_mismatch"}}));
    }
    require_calls(lib, o, inputs);
    // The switch comes first: the memory number is asked for the run as it will be.
    if (!o.magnify) {
        const auto declares = PF_BATCH_OPTION(lib, strategy_declares_bar_magnifier);
        o.magnify = declares && declares() == 1;
    }
    o.weighted = o.weighted && *o.magnify;
    std::optional<std::uint64_t> held;
    const auto stay_inside = [&] {
        if (inside) held = hold_in_container(o, in_memory, mapped_bars);
    };
    if (!o.limited()) stay_inside();
    if (counted) {
        if (o.selected) Window::available(); // loads its planner, so that it is counted
        try {
            memory.emplace(o, inputs, *files);
            memory->add(ask_engine(lib, o, checked, memory->chart_rows()));
            memory->note(held);
        } catch (const std::runtime_error&) {
            if (!runs_uncounted()) throw;
            memory.reset();
        }
        if (o.memory_plan) {
            Report result("");
            result.start = memory->document().dump() + '\n';
            return result;
        }
        if (o.limited()) {
            memory->admit();
            memory->hold(o.output);
            pineforge::detail::HeapFiles::place(o.directory);
            // Its container can have less than the caller says. Then the smaller limit holds.
            stay_inside();
            if (held) memory->note(held);
        }
        if (o.limited() || sizes) {
            o.memory_limit = memory->stores();
#ifdef PINEFORGE_TEST_PROGRAM
            diagnostic("stores " + std::to_string(*o.memory_limit));
#endif
        }
        if (o.contained() && o.disks.empty()) {
            // The engine reads this where the run starts. The files of a closed run lie in its area.
            if (o.jailed) limit_own_files(memory->file_share());
            else o.work_limit = memory->file_share();
            hand_over_work_limit(o);
            if (o.supervised) memory->tell_channel(o.share_fd);
        }
    }
    if (bars_later) {
        auto early = prepare_inputs(o,inputs,phases,window);
        if (early) return std::move(*early);
    }
    if (!o.selected) load_feeds(o, inputs);
    require_calls(lib, o, inputs); // again, for the parts of the index
    if (!o.aux_feed.empty()) {
        if (!PF_BATCH_OPTION(lib, strategy_set_aux_security_feed))
            throw Failure("--aux-security-feed requires strategy_set_aux_security_feed",
                          "strategy_library_incompatible", object({{"reason","setter_missing"}}));
        if (!inputs.aux_security.count) // else the plan of a range has read it
            inputs.aux_security = load_aux_security_bars(o.aux_feed, inputs.rows_of(o.aux_feed), o.aux_input_tf);
    }
    if (!o.finer_feed.empty())
        inputs.aux_security_finer = load_aux_security_bars(o.finer_feed, inputs.rows_of(o.finer_feed),
                                                           o.finer_input_tf, true);
    if (!o.magnifier_chart.empty())
        inputs.magnifier_chart = load_magnifier_chart(o.magnifier_chart, inputs.rows_of(o.magnifier_chart));
    drop_pipes();
    if (o.blocks) set_origin(o, inputs);
    const auto batch = PF_BATCH_API(lib, run_backtest_full);
    auto invoke = [&](Run& r) {
        handoff(inputs.chart, false);
        const pineforge::detail::HeapFiles::Run heap(o.directory);
        batch(r.state, inputs.chart.data(), inputs.chart.count, o.input_tf.c_str(), o.script_tf.c_str(),
              *o.magnify, o.samples, static_cast<pf_magnifier_distribution_t>(o.dist), &r.report);
    };
    auto samples = array();
    if (o.bench) {
        for (int i = -o.warmup; i < o.repeats; ++i) {
            Run trial(lib);
            configure(trial, o, inputs, checked, false);
            const auto start = i < 0 ? 0 : clock.counter();
            invoke(trial);
            if (i >= 0) samples.items.emplace_back(clock.counter() - start);
            if (o.jailed || !trial.capture.primary.empty()) trial.check_status();
        }
    }
    const auto kept_run = std::make_shared<Run>(lib);
    Run& run = *kept_run;
    configure(run, o, inputs, checked, true);
    // Only the loaded library knows how many series it records, and what its orders, lots, names
    // and warnings take.
    std::uint64_t recorded_series = 0;
    const bool compared = o.work_limit_auto && files;
    if (compared) {
        count_files(lib, run.state, *files);
        if (o.outputs) recorded_series = std::max(0, PF_BATCH_API(lib, strategy_outputs_series_count)(run.state));
    }
    const bool streaming = !o.metrics.empty() && prefer_streaming(lib,run.state,true);
    if (!streaming) {
        // These setters copy their inputs. Only metrics recovery can need another
        // installation now. Keep the digests and row counts for the report.
        inputs.aux_security_finer.rows.reset();
        inputs.magnifier_chart.rows.reset();
        for (auto& entry : inputs.instruments)
            for (auto& feed : entry.feeds) feed.extras.reset();
        for (auto& series : inputs.recorded) series.rows.values.clear();
    }
    const double started = clock.wall();
    run.settings = receipt(run);
    struct Registration {
        pf_strategy_t state;
        decltype(&strategy_set_selected_window_v1) select = nullptr;
        decltype(&strategy_set_execution_observer_v1) observe = nullptr;
        ~Registration() {
            if (observe) observe(state,nullptr);
            if (select) select(state,nullptr);
        }
    } registration{run.state};
    if (o.selected) {
        auto version_fn = PF_BATCH_OPTION(lib,pf_selected_window_version);
        if (!version_fn || version_fn() != 1) throw Unsupported("selected-window ABI");
        registration.select = PF_BATCH_API(lib,strategy_set_selected_window_v1);
        pf_selected_window_config_v1 config{sizeof config,1,window.start,window.end};
        auto status = registration.select(run.state,&config);
        if (status == -2) throw Failure("This runner does not support the requested window mode.",
                                        "window_mode_unsupported",object({{"capability","selected_window_v1"}}));
        check(status == 0, "selected window registration failed");
    }
    if (phases.enabled) {
        auto probe = PF_BATCH_OPTION(lib,pf_execution_observer_version);
        if (!probe || probe() != 1) throw Unsupported("execution observer ABI");
        registration.observe = PF_BATCH_API(lib,strategy_set_execution_observer_v1);
        pf_execution_observer_v1 observer{sizeof observer,1,&phases,Phases::boundary};
        check(!registration.observe(run.state,&observer), "observer registration failed");
    }
    invoke(run);
    if (streaming) {
        run.check_status();
        if (auto requested = PF_BATCH_OPTION(lib,pf_run_abort_requested_v1); requested && requested())
            throw Failure("native run aborted","run_aborted",object({{"bars_count",0},{"strategy_started",false}}));
        if (!accepted_extent(run)) {
            run.release();
            configure(run,o,inputs,checked,true);
            prefer_streaming(lib,run.state,false);
            check(receipt(run).dump() == run.settings.dump(), "metrics recovery changed settings");
            invoke(run);
            run.check_status();
            Receipt recovered{};
            if (!lib.require<Measure>("strategy_metrics_extent_receipt_v1")(run.state,&recovered))
                check(recovered.route != metrics::MetricsRatioRouteV1::LegacyRerun,
                      "the legacy metrics recovery requested another run");
        }
    }
    const double elapsed = clock.wall() - started;
    if (phases.failure) std::rethrow_exception(phases.failure);
    auto post_failure = [&](const char* reason) {
        return Failure("The engine could not finish producing the result after strategy execution completed.",
            "report_post_execution_failed", object({{"phase",phases.entered == 3 ? "result_assembly" : "serialization"},
                                                   {"reason",reason}}));
    };
    try {
        run.check_status();
        run.capture.check_totals(run.report);
        check(!phases.enabled || phases.entered == 3, "missing result assembly boundary");
        if (o.selected) window.verify(run);
        note_ignored_names(inputs);
        Report result = assemble(o,inputs,run,elapsed,samples,phases);
        if (!o.trade_text.empty()) write_trade_text(o,run);
        // Now the files of the engine and the lists for the report stand beside each other.
        if (compared) compare_with_plan(*files, recorded_series, trades_made(run));
        if (registration.observe) {
            auto fn = std::exchange(registration.observe,nullptr);
            check(!fn(run.state,nullptr), "observer removal failed");
        }
        if (o.blocks) run.capture.finish(result);
        if (!result.warnings.empty() && result.warnings.front().needs_run()) {
            // The caller may read the rows of the run to their end before it reads the report.
            run.capture.writer.reset();
            result.run = {kept_inputs, kept_library, kept_run};
        }
        return result;
    } catch (const Failure& e) {
        if (phases.entered >= 3 && e.code == "out_of_memory") throw post_failure("resource");
        if (phases.entered >= 3 && e.code == "engine_unclassified_error") throw post_failure("exception");
        if (files && past_plan(o, e))
            throw Failure(e.what() + files->trades_advice(trades_made(run)), e.code, e.args, e.status);
        throw;
    } catch (const std::bad_alloc&) {
        if (phases.entered >= 3) throw post_failure("resource");
        throw;
    } catch (const std::runtime_error&) {
        if (phases.entered >= 3) throw post_failure("exception");
        throw;
    }
}

Report execute(Options& o, Clock& clock, Phases& phases, Window& window) {
    std::optional<ProcessMemory> memory;
    string told;
    const auto limited = [&] { return stands_in_container() || (memory && memory->held()); };
    try {
        auto report = produce(o, clock, phases, window, memory);
        // Its size is known before its first byte, and the files that the run needed no more are gone.
        if (o.contained() && o.disks.empty() && !o.memory_plan) admit_report(o.output, report.bytes());
        return report;
    } catch (const std::bad_alloc&) {
        if (!limited()) throw;
    } catch (const Failure& error) {
        if (memory && o.jailed && error.args.get("reason").value == "arena_exhausted")
            throw Failure(error.what() + memory->area_advice(), error.code, error.args, error.status);
        if (memory && o.contained() && error.code == "run_resource_quota_exceeded")
            throw Failure(memory->share_advice(error.what()), error.code, error.args, error.status);
        if (error.code != "out_of_memory" || !limited()) throw;
        told = error.what();
    }
    // The run met the limit. All it held is free again.
    throw stands_in_container() ? out_of_container() : memory->failure(told);
}
} // namespace pineforge::batch
