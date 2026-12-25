// A run can write its report to a file while it goes on, and bars on which nothing trades go by
// together. The file can't tell: each program here runs as it is and once more hearing every
// input, so that the driver takes each bar by itself. Both leave the same bytes in the file, the
// same figures and the same state, also where the run is stopped or the disk takes no more.
//
// Red where a run with a file takes each bar by itself, where its points go another way than
// those of a run without one, and where a row is left out or stands at another place.
//
// Source-free: this TU runs in the kernel-only profile.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"
#include <pineforge/pineforge.h>
#include <pineforge/report_sink_writer.hpp>
#include <pineforge/selected_window.h>

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <sys/resource.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    // Does the bar go by together with others? This is no question to the run.
    static bool in_stretch(const NativeExecutionConsumer& run) {
        return run.watch_ == NativeExecutionConsumer::Watch::Owed;
    }
};
}  // inline namespace engine_script_run_v23
}  // namespace pineforge

namespace {
using namespace r4_test;

constexpr std::int64_t kMinute = 60000;
constexpr std::uint64_t kWindow = 65536; // the file grows by so much at a time

struct Case {
    const char* name;
    NativeRunSpec spec;
    bool traces = false;                // leaves a row at every bar, between two points
    int reads_at = -1, stops_at = -1;   // a bar at which it reads its report, or stops the run
    std::uint64_t memory = 0, disk = 0; // the most that its stores and a file of it may take, if set
    int opens = 0, closes = 0;          // the bars ahead of which a selected window does so, if it closes
    bool rests = true;                  // most of its bars have to go by together
};

template<class T> void add(std::vector<std::uint64_t>& words, T value) {
    std::uint64_t word = 0;
    static_assert(sizeof value <= sizeof word);
    std::memcpy(&word, &value, sizeof value);
    words.push_back(word);
}

struct Report {
    ReportC value{};
    ~Report() { BacktestEngine::free_report(&value); }
};

struct File {
    std::string folder, path;
    File() {
        const char* const temporary = std::getenv("TMPDIR");
        folder = std::string(temporary && *temporary ? temporary : "/tmp") + "/stretch-file-XXXXXX";
        REQUIRE(::mkdtemp(folder.data()) != nullptr);
        path = folder + "/report";
    }
    ~File() {
        (void)std::remove(path.c_str());
        (void)::rmdir(folder.c_str());
    }
    std::string text() const {
        std::ifstream in(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }
};

// Holds two units between a stop and a goal, and buys the next ones when they are out.
struct Program : NativeStrategyHost {
    const Case* plan = nullptr;
    int bars = 0, together = 0, early = 0, long_ways = 0, inputs = 0;
    bool last_together = false;

    void on_native_run_begin() override {
        run_ = static_cast<const NativeExecutionConsumer*>(&execution_consumer());
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        last_together = NativeExecutionConsumerProbe::in_stretch(*run_);
        together += last_together;
        // The bar's point is written behind this calculation.
        long_ways += !point_is_a_row();
        const int at = bars++;
        // Ahead of a selected window nothing may trade.
        early += last_together && at < plan->opens;
        if (at >= plan->opens && std::exchange(wants_in_, false)) (void)submit({no::Transact{2}, "in", ""});
        if (plan->traces) trace("close", bar.close);
        if (at == plan->reads_at) {
            Report report;
            fill_report(&report.value);
        }
        if (at == plan->stops_at) request_abort();
    }

    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext&) override {
        if (!physical_position().lot_count) {
            (void)cancel_all();
            guarded_ = false;
            wants_in_ = true;
        } else if (!std::exchange(guarded_, true)) {
            (void)submit({no::Flatten{}, "stop", "", no::Stop{event.resolved_price - .4}});
            (void)submit({no::Flatten{}, "goal", "", no::Limit{event.resolved_price + .4}});
        }
    }

    // Behind its end: the state, the figures and what the file says of itself.
    std::vector<std::uint64_t> ending() {
        std::vector<std::uint64_t> words;
        const auto state = native_state();
        add(words, state.kind);
        add(words, state.completion);
        add(words, state.failure.code);
        add(words, state.failure.operation);
        add(words, state.failure.ordinal);
        add(words, last_run_status());
        add(words, bars);
        add(words, bars_in_market_);
        add(words, bar_index_);
        add(words, physical_position().signed_units);
        add(words, physical_position().average_price);
        // An answer that is thrown is one too.
        const auto tell = [&](auto question) {
            try {
                add(words, question());
            } catch (const std::exception& e) {
                for (const char letter : std::string(e.what())) add(words, letter);
            }
        };
        tell([&] { return native_continuation_hash(); });
        tell([&] { return broker_state_hash(); });
        tell([&] { return native_order_fill_digest(); });
        Report report;
        fill_report(&report.value);
        const auto& r = report.value;
        add(words, r.total_trades);
        add(words, r.net_profit);
        add(words, r.input_bars_processed);
        add(words, r.script_bars_processed);
        add(words, r.equity_curve_len);
        copy(words, r.metrics);
        pf_report_sink_receipt_v1 receipt{};
        receipt.struct_size = sizeof receipt;
        receipt.version = 1;
        CHECK(report_sink_receipt_v1(&receipt) == 0);
        copy(words, receipt);
        pf_selected_window_counts_v1 counts{};
        counts.struct_size = sizeof counts;
        counts.version = 1;
        add(words, strategy_selected_window_counts_v1(static_cast<BacktestEngine*>(this), &counts));
        copy(words, counts);
        return words;
    }

    // The points of the list as they have to stand in a file.
    std::string points() const {
        std::string rows;
        for (const auto& point : equity_curve_)
            rows += "[\"E\"," + std::to_string(point.time_ms) + ',' + report_sink::f64(point.equity)
                + ',' + report_sink::f64(point.open_profit) + "]\n";
        return rows;
    }

private:
    template<class T> static void copy(std::vector<std::uint64_t>& words, const T& value) {
        std::vector<std::uint64_t> all((sizeof value + 7) / 8);
        std::memcpy(all.data(), &value, sizeof value);
        words.insert(words.end(), all.begin(), all.end());
    }

    const NativeExecutionConsumer* run_ = nullptr;
    bool wants_in_ = true, guarded_ = false;
};

struct Listener final : Program {
    void on_native_input(const Bar&, const NativeInputContext&) override { ++inputs; }
};

// While it stands no file may grow past `bytes`.
struct DiskLimit {
    rlimit before{};
    explicit DiskLimit(std::uint64_t bytes) {
        REQUIRE(::getrlimit(RLIMIT_FSIZE, &before) == 0);
        const rlimit now{bytes ? static_cast<rlim_t>(bytes) : before.rlim_cur, before.rlim_max};
        REQUIRE(::setrlimit(RLIMIT_FSIZE, &now) == 0);
    }
    ~DiskLimit() { (void)::setrlimit(RLIMIT_FSIZE, &before); }
};

int limit_memory(Program& program, std::uint64_t bytes) {
    const pf_cache_policy_entry_v1 total{PF_CACHE_KIND_TOTAL_MEMORY, 0, bytes};
    const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &total, {}};
    return strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&program), &policy);
}

// The refusal of a total that is too small names the smallest one.
std::uint64_t smallest_memory() {
    Program program;
    REQUIRE(limit_memory(program, 1) != 0);
    const std::string said = strategy_get_last_error_args(static_cast<BacktestEngine*>(&program));
    const std::string name = "\"minimum_bytes\":\"";
    const auto at = said.find(name);
    REQUIRE(at != std::string::npos);
    return std::strtoull(said.c_str() + at + name.size(), nullptr, 10);
}

// What a run leaves behind.
struct Left {
    std::vector<std::uint64_t> ending;
    std::string error, file, points;
    int bars, together, early, long_ways, inputs;
    bool last_together;
};

template<class P>
Left play(const Case& run, const std::vector<Bar>& bars, bool into_a_file) {
    const File file;
    P program;
    program.plan = &run;
    if (run.memory) REQUIRE(limit_memory(program, run.memory) == 0);
    REQUIRE(program.configure_native(run.spec).status == NativeSetupStatus::Applied);
    program.set_trace_enabled(run.traces);
    if (run.closes) {
        const pf_selected_window_config_v1 window{sizeof window, 1, T + run.opens * kMinute,
                                                  T + run.closes * kMinute};
        REQUIRE(strategy_set_selected_window_v1(static_cast<BacktestEngine*>(&program), &window) == 0);
    }
    const pf_report_sink_v1 sink{sizeof sink, 1, file.path.c_str(), "run", file.folder.c_str()};
    if (into_a_file) REQUIRE(program.set_report_sink_v1(&sink) == 0);
    {
        const DiskLimit limit(run.disk);
        program.run(bars.data(), static_cast<int>(bars.size()));
    }
    Left left;
    left.error = std::string(strategy_get_last_error_code(static_cast<BacktestEngine*>(&program)))
        + ' ' + program.last_error();
    left.points = program.points();
    left.ending = program.ending();
    left.file = file.text();
    left.bars = program.bars;
    left.together = program.together;
    left.early = program.early;
    left.long_ways = program.long_ways;
    left.inputs = program.inputs;
    left.last_together = program.last_together;
    return left;
}

// Prices in hundredths that wander.
std::vector<Bar> feed(int count) {
    std::mt19937 random(20241223);
    const auto up_to = [&](unsigned most) { return static_cast<int>(random() % (most + 1)); };
    std::vector<Bar> bars;
    int close = 10000;
    for (int i = 0; i < count; ++i) {
        const int from = close;
        close += up_to(12) - 6;
        const int high = std::max(from, close) + up_to(3);
        const int low = std::min(from, close) - up_to(3);
        bars.push_back({from / 100., high / 100., low / 100., close / 100., 1. + up_to(9), T + i * kMinute});
    }
    return bars;
}

std::string points_in(const std::string& file) {
    std::string rows;
    std::size_t at = 0;
    for (std::size_t end; (end = file.find('\n', at)) != std::string::npos; at = end + 1)
        if (!file.compare(at, 5, "[\"E\",")) rows.append(file, at, end + 1 - at);
    return rows;
}

// Runs it as it is and hearing its inputs, and gives back what it left as it is.
Left same(const Case& run, const std::vector<Bar>& bars, bool into_a_file = true) {
    scenario = run.name;
    const auto calm = play<Program>(run, bars, into_a_file);
    const auto listener = play<Listener>(run, bars, into_a_file);
    CHECK(listener.inputs >= listener.bars && listener.together == 0);
    const bool same_file = calm.file == listener.file, same_ending = calm.ending == listener.ending
        && calm.error == listener.error && calm.bars == listener.bars;
    if (!same_file || !same_ending)
        std::printf("  %d and %d bars, files of %zu and %zu bytes, \"%s\" and \"%s\"\n", calm.bars,
                    listener.bars, calm.file.size(), listener.file.size(), calm.error.c_str(),
                    listener.error.c_str());
    CHECK(same_file);
    CHECK(same_ending);
    return calm;
}

NativeRunSpec quiet_spec(const char* key) {
    auto s = spec(key, .5);
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.event_retention = NativeEventRetention::Window;
    s.report_policy = NativeReportPolicy::KernelRecorded;
    return s;
}

const std::vector<Bar>& tape() {
    static const auto bars = feed(6500);
    return bars;
}

void to_the_end() {
    std::vector<Case> cases{{"points", quiet_spec("points")}, {"traces", quiet_spec("traces"), true},
                            {"reads its report", quiet_spec("reads"), true, 3100}};
    cases.push_back({"second currency", quiet_spec("currency")});
    cases.back().spec.account_fx = 31.5;
    cases.push_back({"little memory", quiet_spec("little"), true});
    cases.back().memory = smallest_memory() + kWindow;
    // The smallest has no room for the parts of a day. Without them the driver can't tell that
    // the next bar lies between two others, so each goes by itself.
    cases.push_back({"smallest memory", quiet_spec("smallest"), true});
    cases.back().memory = smallest_memory();
    cases.back().rests = false;
    const int count = static_cast<int>(tape().size());
    for (const auto& run : cases) {
        const auto left = same(run, tape());
        CHECK(left.bars == count && left.error == " ");
        // A run without a file keeps the same points in its list, and goes the same ways.
        auto in_memory = run;
        in_memory.memory = 0;
        const auto listed = play<Program>(in_memory, tape(), false);
        CHECK(points_in(left.file) == listed.points);
        CHECK(left.long_ways == listed.long_ways && left.long_ways < count / 10);
        CHECK(!run.rests || (left.together == listed.together && left.together > count / 2));
        std::printf("%s: %d of %d bars went by together, %d points by the longer way, a file of %zu bytes\n",
                    run.name, left.together, count, left.long_ways, left.file.size());
    }
}

// A selected window opens in the middle of the run, with its own counts, prices and extremes.
// One that closes before the last bar gets no report. The bars go by as ever, on either side.
void in_a_window() {
    const int count = static_cast<int>(tape().size());
    for (const bool into_a_file : {true, false})
        for (const int closes : {count, 5000}) {
            Case run{into_a_file ? "a window, into a file" : "a window", quiet_spec("window"), true};
            run.opens = 2500;
            run.closes = closes;
            const auto left = same(run, tape(), into_a_file);
            CHECK(left.bars == count);
            if (closes == count) CHECK(left.error == " ");
            const int early = left.early, late = left.together - left.early;
            // Ahead of it no order waits.
            CHECK(early > run.opens * 9 / 10);
            CHECK(late > (count - run.opens) / 2);
            std::printf("%s from bar %d to %d: %d bars ahead of it and %d behind its start went by "
                        "together, \"%s\"\n", run.name, run.opens, closes, early, late,
                        left.error.c_str());
        }
}

void stopped() {
    Case run{"stopped", quiet_spec("stopped"), true};
    for (const int at : {0, 1, 2, 40, 1000, 1001, 4000, 6498, 6499}) {
        run.stops_at = at;
        CHECK(same(run, tape()).bars == at + 1);
    }
}

// The file grows by a whole window at a time, so it ends with the last one that finds room.
void no_more_disk() {
    int inside = 0;
    for (const bool traces : {false, true})
        for (const std::uint64_t windows : {1, 2}) {
            Case run{"no more disk", quiet_spec("disk"), traces};
            run.disk = windows * kWindow;
            const auto left = same(run, tape());
            CHECK(left.file.size() == run.disk && left.bars < static_cast<int>(tape().size()));
            // The report or a work file of the run, whichever is full first.
            CHECK(left.error.find("report_sink_failed ") == 0
                  && left.error.find(std::strerror(EFBIG)) != std::string::npos);
            inside += left.last_together;
            std::printf("room for %d: failed at bar %d, %s, \"%s\"\n", static_cast<int>(windows),
                        left.bars, left.last_together ? "together with others" : "by itself",
                        left.error.c_str());
        }
    // Else this looks at nothing.
    CHECK(inside > 0);
}
}  // namespace

int main() {
    // A write past the limit is an error like any other then.
    std::signal(SIGXFSZ, SIG_IGN);
    test("to the end", to_the_end);
    test("in a window", in_a_window);
    test("stopped", stopped);
    test("no more disk", no_more_disk);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
