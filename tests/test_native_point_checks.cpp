// R5 lane PERF-L1: the per-point checks and frames against the code they
// replaced.
//
// Two spellings change and nothing they compute may move (the second one,
// margin_sizing_price, left with the consumer's margin path in 2.0.0):
//   1. check_abort and check_abort_or_projection answer a boundary that
//      passes inline, and latch the failure out of line (latch_abort,
//      latch_projection_mismatch). Every boundary a cooperative abort can be
//      caught at -- before and after each input, after each callback kind --
//      must fail with the same NativeFailure and error text. A host requests
//      the abort at the n-th call of each hook, under both reporting modes
//      (Error, Quiet), and the outcome (lifecycle, failure code, operation,
//      ordinal, context kind, error text, trades and hook counts) is pinned.
//      The complete fold, including continuation, is compared between two
//      runs in the same semantic domain. Where a projected-field write is
//      caught is pinned hook by hook by tests/test_native_projection_witness.
//   3. A callback's current execution frame is constructed in place from its
//      parts. Each parts constructor must build exactly the aggregate the
//      callbacks built before, field for field, over random contexts.
//
// Fail-before: at the lane's base the frame has no parts constructor, so this
// TU does not compile there (the lane report records the first diagnostic);
// the harvest build compiles witness 3 out.
//
// Source-free: this TU runs in the kernel-only profile.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {

struct NativeExecutionConsumerProbe {
#ifndef PF_L1_HARVEST
    using Frame = NativeExecutionConsumer::CurrentExecutionFrame;
    static Frame parts(const NativeDecisionContext& decision, double price,
                       NativeCurrentQuoteKind kind, uint64_t origin, uint64_t cutoff) {
        return Frame(decision, price, kind, origin, cutoff);
    }
    static Frame from_point(const NativeCurrentPointView& point, uint64_t cutoff) {
        return Frame(point, cutoff);
    }
#endif
};

}  // inline namespace engine_script_run_v23
}  // namespace pineforge

using namespace pineforge;
namespace no = pineforge::native_order;
using Probe = NativeExecutionConsumerProbe;

namespace {

int passed = 0;
int failed = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (cond) {                                                              \
            ++passed;                                                            \
        } else {                                                                 \
            ++failed;                                                            \
            std::fprintf(stderr, "CHECK FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                                        \
    } while (0)

bool same_bits(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }

constexpr std::int64_t kT0 = 1704067200000LL;  // 2024-01-01 00:00 UTC
constexpr std::int64_t kMinute = 60000;

struct Fnv {
    std::uint64_t h = 1469598103934665603ULL;
    void bytes(const void* p, std::size_t n) {
        const auto* c = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i < n; ++i) {
            h ^= c[i];
            h *= 1099511628211ULL;
        }
    }
    template <class T> void v(const T& x) { bytes(&x, sizeof x); }
    void s(const std::string& x) {
        v(x.size());
        bytes(x.data(), x.size());
    }
};

// ---- 1. Cooperative aborts at every boundary --------------------------------

enum Hook : int { Input, BarOpen, Bar_, Recalculate, Applied, Tick, HookCount };
constexpr const char* kHookNames[] = {"on_native_input", "on_native_bar_open", "on_native_bar",
                                      "on_native_recalculate", "on_native_applied",
                                      "on_native_tick"};

enum class Run : int { Batch, Fills, Stream, Ticks, Count };
constexpr const char* kRunNames[] = {"batch", "fills", "stream", "ticks"};

struct Boundary {
    std::uint64_t ordinal;
    std::size_t trades;
    std::array<int, HookCount> calls;
    NativeRunPhase phase;
};

struct AbortHost final : NativeStrategyHost {
    Hook target = HookCount;
    int trigger = 0;
    std::array<int, HookCount> calls{};
    int closes = 0;

    std::vector<Boundary> boundaries;

    void poke(Hook hook) {
        if (++calls[hook] == trigger && hook == target) request_abort();
    }
    void boundary(std::uint64_t ordinal) {
        boundaries.push_back({ordinal, closed_trade_count(), calls, native_state().phase});
    }
    void on_native_input(const Bar&, const NativeInputContext&) override { poke(Input); }
    void on_native_bar_open(const Bar&, const NativeDecisionContext& ctx) override {
        poke(BarOpen);
        boundary(ctx.coordinate.ordinal);
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason why,
                               const no::ExecutionAppliedEvent* cause) override {
        poke(Recalculate);
        NativeStrategyHost::on_native_recalculate(bar, ctx, why, cause);
        boundary(ctx.coordinate.ordinal);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        poke(Bar_);
        const int index = closes++;
        if (index % 2 == 0) (void)submit({no::Transact{1.0}, "l", ""});
        else (void)submit({no::Flatten{}, "x", ""});
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext&) override {
        poke(Applied);
        boundary(event.ordinal);
    }
    void on_native_tick(const Bar&, const NativeTickContext& ctx) override {
        poke(Tick);
        if (calls[Tick] % 3 == 1) (void)submit({no::Transact{1.0}, "t", ""});
        boundary(ctx.decision.coordinate.ordinal);
    }
    void use_prepared_orders() {
        // The prepare/install pairs and direct commits must publish the
        // same state (native_execution_consumer.hpp:791-798).
        as_native_consumer(execution_consumer()).set_direct_mutation(false);
    }
};

NativeRunSpec abort_spec(Run run, bool silent) {
    NativeRunSpec s;
    s.identity = {"perf-l1-point-checks", 1};
    s.input_tf = "1";
    s.script_tf = "1";
    s.ticker = "MOCK";
    s.tickerid = "TEST:MOCK";
    s.type = "crypto";
    s.currency = "USD";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 10000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    if (run == Run::Fills) s.calculation = NativeCalculationTrigger::BarCloseAndFills;
    if (silent) s.abort_reporting = NativeAbortReporting::Quiet;
    return s;
}

std::vector<Bar> abort_bars(int n) {
    std::vector<Bar> bars;
    for (int i = 0; i < n; ++i) {
        const double p = 100.0 + (i % 5) - 2.0 * (i % 2);
        bars.push_back(Bar{p, p + 1.0, p - 1.0, p + 0.5, 1.0, kT0 + i * kMinute});
    }
    return bars;
}

bool drive(AbortHost& host, Run run, bool silent) {
    const auto setup = host.configure_native(abort_spec(run, silent));
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return false;
    const auto bars = abort_bars(8);
    bool accepted = true;
    const auto end_stream = [&](bool finalize) {
        if (!accepted) CHECK(host.last_error() == (silent ? "" : "native run aborted"));
        CHECK(host.stream_end(finalize) == accepted);
    };
    switch (run) {
    case Run::Batch:
    case Run::Fills:
        host.run(bars.data(), static_cast<int>(bars.size()));
        break;
    case Run::Stream:
        if (host.stream_begin(bars.data(), 3, "1", "1")) {
            for (int i = 3; i < 8 && accepted; ++i) accepted = host.stream_push_bar(bars[i]);
            end_stream(false);
        }
        break;
    case Run::Ticks:
        if (host.stream_begin(bars.data(), 2, "1", "1")) {
            std::uint64_t sequence = 0;
            for (int k = 0; k < 10 && accepted; ++k) {
                accepted = host.stream_push_tick(
                    TradeTick{kT0 + 2 * kMinute + k * 20000, ++sequence, 101.0 + 0.1 * k, 1.0});
            }
            end_stream(true);
        }
        break;
    case Run::Count:
        break;
    }
    return accepted;
}

// Every value a caught abort leaves behind, folded.
std::uint64_t abort_outcome(const AbortHost& host, bool accepted) {
    Fnv f;
    const auto state = host.native_state();
    f.v(static_cast<int>(state.kind));
    f.v(static_cast<int>(state.failure.code));
    f.v(static_cast<int>(state.failure.operation));
    f.v(state.failure.ordinal);
    f.v(state.failure.discriminator);
    f.v(static_cast<int>(state.failure.context.kind));
    f.v(accepted);
    f.s(host.last_error());
    f.v(host.closed_trade_count());
    f.v(host.native_continuation_hash());
    for (int i = 0; i < HookCount; ++i) f.v(host.calls[i]);
    return f.h;
}

// expectation corrected: v11 literal outcomes -> within-v13 replay.
// native_host.hpp:1314-1323 requires comparing continuations between runs:
// the fold includes the consumer version and the resolved zone resources.
// Pin the observable stop independently of either order implementation.
// The third confirmed input is absent on the stream with two warmup bars;
// only that stream has ticks. Each entry is the last reachable trigger (1, 3).
struct AbortPin {
    const char* name;
    std::array<int, HookCount> reached;
};

constexpr AbortPin kAbortPins[] = {
    //             input, open, bar, recalc, applied, tick
    {"batch",     {3, 3, 3, 3, 3, 0}},
    {"fills",     {3, 3, 3, 3, 3, 0}},
    {"stream",    {3, 3, 3, 3, 3, 0}},
    {"ticks",     {1, 3, 3, 3, 3, 3}},
};

// The decision callbacks return through finish_callback. Input precedes
// the open, and the recalculation hook forwards to the bar hook before
// that shared boundary. A completed run supplies each boundary's ordinal,
// closed rows and full set of hook counts before any later callbacks.
bool matches_boundary(const AbortHost& host, const AbortHost& control,
                      bool accepted, bool silent, const AbortPin& pin) {
    const auto& trace = control.boundaries;
    const auto at = std::find_if(trace.begin(), trace.end(), [&](const Boundary& point) {
        return point.calls[host.target] == host.trigger;
    });
    const bool reached = host.trigger <= pin.reached[host.target];
    if ((at != trace.end()) != reached) return false;
    const auto state = host.native_state();
    const auto& failure = state.failure;
    if (failure.context.kind != NativeFailureContextKind::None || failure.discriminator != 0)
        return false;
    if (!reached)
        return state.kind == NativeLifecycleKind::Completed
            && failure.code == NativeFailureCode::None
            && failure.operation == NativeFailureOperation::None && failure.ordinal == 0
            && accepted && host.last_error().empty()
            && host.calls == control.calls && host.closed_trade_count() == control.closed_trade_count()
            && host.native_continuation_hash() == control.native_continuation_hash();

    // The selected realtime boundaries all fall in a push. Its false
    // result is followed by stream_end, which refuses the failed host.
    const bool pushed = at->phase == NativeRunPhase::Realtime;
    return accepted == !pushed
        && state.kind == NativeLifecycleKind::Failed && failure.code == NativeFailureCode::Aborted
        && failure.operation == NativeFailureOperation::Callback && failure.ordinal == at->ordinal
        && host.closed_trade_count() == at->trades && host.calls == at->calls
        && host.last_error() == (pushed ? "native host already failed"
                                        : silent ? "" : "native run aborted");
}

void aborts_are_caught_where_they_were() {
    // market_driver.hpp:17 and CHANGELOG.md:45: revisit these abort boundaries
    // when the continuation identity advances beyond native-consumer/v13.
    CHECK(std::strcmp(kNativeConsumerSemanticVersion, "native-consumer/v13") == 0);
    const bool dump = std::getenv("PF_POINT_CHECKS_DUMP") != nullptr;
    static_assert(sizeof(kAbortPins) / sizeof(kAbortPins[0]) == static_cast<int>(Run::Count));
    int compared = 0;
    for (int run = 0; run < static_cast<int>(Run::Count); ++run) {
        const auto mode = static_cast<Run>(run);
        const auto& pin = kAbortPins[run];
        CHECK(std::strcmp(kRunNames[run], pin.name) == 0);
        for (int silent = 0; silent < 2; ++silent) {
            AbortHost control;
            const bool complete = drive(control, mode, silent) &&
                control.native_state().kind == NativeLifecycleKind::Completed;
            CHECK(complete);
            if (!complete) {
                std::fprintf(stderr, "NOT COMPARED %s: expected completed control, got %d\n",
                             pin.name, static_cast<int>(control.native_state().kind));
                return;
            }
            for (int hook = 0; hook < HookCount; ++hook) {
                for (int trigger : {1, 3}) {
                    const std::string name = std::string(kRunNames[run]) + (silent ? "/quiet/" : "/error/")
                        + kHookNames[hook] + "#" + std::to_string(trigger);
                    AbortHost host;
                    host.target = static_cast<Hook>(hook);
                    host.trigger = trigger;
                    const bool accepted = drive(host, mode, silent);
                    const auto outcome = abort_outcome(host, accepted);
                    if (dump) {
                        std::printf("    {\"%s\", %lluULL},\n", name.c_str(),
                                    static_cast<unsigned long long>(outcome));
                        continue;
                    }
                    AbortHost replay;
                    replay.use_prepared_orders();
                    replay.target = host.target;
                    replay.trigger = trigger;
                    const bool replay_accepted = drive(replay, mode, silent);
                    const bool boundary = matches_boundary(host, control, accepted, silent, pin);
                    if (!boundary) std::fprintf(stderr, "  abort boundary moved: %s\n", name.c_str());
                    CHECK(boundary);
                    const auto expected = abort_outcome(replay, replay_accepted);
                    const bool ok = outcome == expected;
                    if (!ok) std::fprintf(stderr,
                        "  abort outcome moved: %s (%s) direct=%llu prepared=%llu\n",
                        name.c_str(), kNativeConsumerSemanticVersion,
                        static_cast<unsigned long long>(outcome),
                        static_cast<unsigned long long>(expected));
                    CHECK(ok);
                    ++compared;
                }
            }
        }
    }
    if (dump) return;
    CHECK(compared == 96);
    std::printf("  %d abort outcomes compared\n", compared);
}

// ---- 3. Frames from their parts ---------------------------------------------

#ifndef PF_L1_HARVEST
// Field by field: the coordinate has padding, which a byte compare would read.
bool same_coordinate(const NativeCoordinate& a, const NativeCoordinate& b) {
    return a.ordinal == b.ordinal && a.interval_index == b.interval_index
        && a.input_interval_index == b.input_interval_index
        && a.open_ms == b.open_ms && a.eligible_open_ms == b.eligible_open_ms
        && a.last_traded_close_ms == b.last_traded_close_ms
        && a.next_period_open_ms == b.next_period_open_ms
        && a.next_input_open_ms == b.next_input_open_ms
        && a.effective_time_ms == b.effective_time_ms
        && a.source_price_time_ms == b.source_price_time_ms
        && a.provenance == b.provenance && a.path_phase == b.path_phase
        && a.completion == b.completion;
}

bool same_frame(const Probe::Frame& a, const Probe::Frame& b) {
    const auto& x = a.point;
    const auto& y = b.point;
    const auto& d = x.decision;
    const auto& e = y.decision;
    return a.acceptance_cutoff == b.acceptance_cutoff && same_bits(x.price, y.price)
        && x.quote_kind == y.quote_kind && x.quote_origin_ordinal == y.quote_origin_ordinal
        && same_coordinate(d.coordinate, e.coordinate)
        && d.decision_floor_ms == e.decision_floor_ms
        && std::memcmp(&d.input_interval, &e.input_interval, sizeof d.input_interval) == 0
        && std::memcmp(&d.script_interval, &e.script_interval, sizeof d.script_interval) == 0
        && d.sub_index == e.sub_index && d.sub_count == e.sub_count
        && d.is_terminal_sub_bar == e.is_terminal_sub_bar && d.in_session == e.in_session
        && d.opens_session_day == e.opens_session_day
        && d.closes_session_day == e.closes_session_day
        && d.closes_session_day_open_ended == e.closes_session_day_open_ended
        && d.sub_bar_open_ms == e.sub_bar_open_ms && d.script_bar_open_ms == e.script_bar_open_ms
        && d.driver_statistics.intrabar_path_enabled == e.driver_statistics.intrabar_path_enabled
        && d.driver_statistics.sub_bars_per_script_bar
               == e.driver_statistics.sub_bars_per_script_bar
        && d.driver_statistics.samples_per_sub_bar == e.driver_statistics.samples_per_sub_bar
        && d.driver_statistics.sub_bars_processed == e.driver_statistics.sub_bars_processed
        && d.driver_statistics.sample_ticks_processed
               == e.driver_statistics.sample_ticks_processed;
}

void frames_are_the_aggregates() {
    std::mt19937_64 rng(0xF4A3E5ULL);
    int compared = 0;
    for (int i = 0; i < 20000; ++i) {
        NativeDecisionContext decision;
        decision.coordinate.open_ms = static_cast<std::int64_t>(rng());
        decision.coordinate.eligible_open_ms = static_cast<std::int64_t>(rng());
        decision.coordinate.last_traded_close_ms = static_cast<std::int64_t>(rng());
        decision.coordinate.next_period_open_ms = static_cast<std::int64_t>(rng());
        decision.coordinate.next_input_open_ms = static_cast<std::int64_t>(rng());
        decision.coordinate.effective_time_ms = static_cast<std::int64_t>(rng());
        decision.coordinate.source_price_time_ms = static_cast<std::int64_t>(rng());
        decision.coordinate.ordinal = rng();
        decision.coordinate.interval_index = static_cast<int>(rng() % 100000);
        decision.coordinate.input_interval_index = static_cast<int>(rng() % 100000);
        decision.coordinate.provenance = static_cast<NativePriceProvenance>(rng() % 8);
        decision.coordinate.path_phase = static_cast<NativePathPhase>(rng() % 5);
        decision.decision_floor_ms = static_cast<std::int64_t>(rng());
        decision.input_interval.open_ms = static_cast<std::int64_t>(rng());
        decision.script_interval.next_input_open_ms = static_cast<std::int64_t>(rng());
        decision.sub_index = static_cast<int>(rng() % 9);
        decision.sub_count = static_cast<int>(rng() % 9) + 1;
        decision.is_terminal_sub_bar = rng() % 2 == 0;
        decision.in_session = rng() % 2 == 0;
        decision.closes_session_day = rng() % 2 == 0;
        decision.sub_bar_open_ms = static_cast<std::int64_t>(rng());
        decision.script_bar_open_ms = static_cast<std::int64_t>(rng());
        decision.driver_statistics.sample_ticks_processed = rng();
        const double price = static_cast<double>(rng() % 100000) / 7.0;
        const auto kind = static_cast<NativeCurrentQuoteKind>(rng() % 2);
        const std::uint64_t origin = rng();
        const std::uint64_t cutoff = rng();
        // The aggregates the bar-open, tick and applied callbacks built.
        NativeCurrentPointView current;
        current.decision = decision;
        current.price = price;
        current.quote_kind = kind;
        current.quote_origin_ordinal = origin;
        CHECK(same_frame(Probe::parts(decision, price, kind, origin, cutoff),
                         Probe::Frame{current, cutoff}));
        CHECK(same_frame(Probe::from_point(current, cutoff), Probe::Frame{current, cutoff}));
        // The calculation callback's: the view's default quote kind and origin.
        NativeCurrentPointView calculation;
        calculation.decision = decision;
        calculation.price = price;
        CHECK(same_frame(Probe::parts(decision, price, NativeCurrentQuoteKind::MarketDecision,
                                      0, cutoff),
                         Probe::Frame{calculation, cutoff}));
        ++compared;
    }
    std::printf("  %d frames built from their parts are the aggregates\n", compared);
}
#endif

}  // namespace

int main() {
    aborts_are_caught_where_they_were();
    if (std::getenv("PF_POINT_CHECKS_DUMP") != nullptr) return 0;
#ifndef PF_L1_HARVEST
    frames_are_the_aggregates();
#endif
    std::printf("test_native_point_checks: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
