// R5 lane PERF-K24 (K4). A batch sizes the logs it appends to for its own
// length instead of regrowing them by doubling.
//
// Every script bar of a run appends driver points to the consumer's driver
// log and, whenever the host commands, events to the command history. Both
// are append-only vectors, and until this lane a batch grew them one doubling
// at a time: each regrowth moved the whole log into a freshly faulted block
// and unmapped the old one, 24-37 % of a bare kernel's CPU in lane PERF0-K.
// NativeExecutionConsumer::reserve_driver_log existed, but only the source
// host called it, before a begin that reset the history it also reserved.
// Now pump_batch reserves the driver log exactly where its length is a fact of
// the spec (one script bar per input, a fixed number of points per script bar)
// and sizes every other log from the rate the batch has shown so far, never
// beyond a fixed factor of what the log already holds.
//
// Capacity is not observable through any kernel surface, so the witnesses
// count the global allocator's traffic during run():
//  - a batch whose driver log length is structural asks for it once, whole
//    (at 16,500 bars: four blocks of at least an eighth of the log before the
//    change, one after);
//  - what a batch still holds when it ends grows with the batch's length only
//    by the driver points it recorded: a longer run of the same host holds no
//    more history and no doubling slack (1.99 times the recorded points'
//    bytes between 16,500 and 66,000 bars before the change, 1.016 after).
// The value half pins every observable the pump feeds -- trades, driver
// points, command events, the continuation and the broker hash -- for the
// pump's paths: structural and projected driver logs, both label policies,
// an intrabar synthesized path with and without volume weighting, the
// after-calculation close, an aggregated script timeframe, and a stream's
// warmup. The spec's zone is a fixed offset, so the continuation folds no
// tzdata file and the pins hold on every host.
//
// Provenance of the pinned data: this TU compiled unchanged against the
// engine at fc7aad62 (before the change) with -DPINEFORGE_K24_HARVEST, which
// prints the observed values as the initializers below instead of checking
// them. Rebuild them the same way; never edit one by hand to make a run pass.
#include <pineforge/native_host.hpp>

// Every allocation carries its size and whether it was made inside the
// recorded window in a header, so the window can count what it asked for and
// what of that it gave back. A block from before the window (a run's begin
// tears down what configure_native built) is never subtracted. Every
// replaceable form goes to the one allocator of this header.
#define PINEFORGE_TEST_ALLOCATION_BYTES 1
#include "global_allocation_replacement.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <optional>
#include <sstream>
#include <type_traits>
#include <variant>
#include <vector>

namespace {
constexpr std::size_t kMaxBlocks = std::size_t{1} << 16;
std::size_t g_block_sizes[kMaxBlocks];  // what the window asked for, in order
std::size_t g_block_count = 0;          // may pass kMaxBlocks; sizes past it are dropped

void record_block(std::size_t n) {
    if (g_block_count < kMaxBlocks) g_block_sizes[g_block_count] = n;
    ++g_block_count;
}
}  // namespace

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

int failures = 0;
#define CHECK(condition) do {                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

constexpr std::int64_t T = 1736121600000LL;  // 2025-01-06 00:00 UTC
constexpr std::int64_t kMinute = 60000;

std::int64_t wrap(std::int64_t value, std::int64_t period) {
    const std::int64_t r = value % period;
    return r < 0 ? r + period : r;
}

// A slow triangular trend with a one-point zig-zag, in quarter steps: every
// price sits on the 0.25 tick, and a bar swings through a bracket's legs.
double price_at(std::int64_t step) {
    const std::int64_t phase = wrap(step, 48);
    const std::int64_t triangle = phase < 24 ? phase : 48 - phase;
    return 100.0 + 0.25 * static_cast<double>(triangle) + (wrap(step, 2) == 0 ? 1.0 : -1.0);
}

std::vector<Bar> tape(int count, std::int64_t step_ms) {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const double open = price_at(i);
        const double close = price_at(i + 1);
        bars.push_back({open, (open > close ? open : close) + 0.25,
                        (open < close ? open : close) - 0.25, close,
                        1.0 + static_cast<double>(wrap(i, 4)),
                        T + static_cast<std::int64_t>(i) * step_ms});
    }
    return bars;
}

enum class Mode { Idle, Burst, Market, Reissue, Bracket };

no::Request leg(no::Trigger trigger, std::uint64_t group) {
    no::Request request;
    request.intent = no::Reduce{no::ExplicitUnits{1.0}};
    request.label = "x";
    request.trigger = trigger;
    no::Member member;
    member.group = group;
    member.cohort = 0;
    member.effect = no::GroupEffect::Cancel;
    request.group = member;
    return request;
}

// The shapes of PERF0-K's bare-kernel workloads: no orders; a burst of
// working orders on the first bar, cancelled on the second, then nothing; a
// market flip every ten bars; an entry whose two exit legs are re-priced
// every bar; a bracket armed by its entry's fill every sixth bar while flat.
struct Host final : NativeStrategyHost {
    Mode mode = Mode::Idle;
    int bar = 0;
    std::vector<no::RequestHandle> burst;
    std::optional<no::RequestHandle> take, stop;

    void on_native_run_begin() override {
        bar = 0;
        burst.clear();
        take.reset();
        stop.reset();
    }

    void place(std::optional<no::RequestHandle>& slot, const no::Request& request) {
        if (!slot) {
            const auto accepted = submit(request);
            if (accepted.handle) slot = *accepted.handle;
            return;
        }
        const auto replaced = replace(*slot, request);
        if (replaced.successor) slot = *replaced.successor; else slot.reset();
    }

    void on_native_bar(const Bar& b, const NativeDecisionContext&) override {
        ++bar;
        const double held = physical_position().signed_units;
        switch (mode) {
        case Mode::Idle:
            break;
        case Mode::Burst:
            if (bar == 1) {
                for (int i = 0; i < 100; ++i) {
                    no::Request request;
                    request.intent = no::Transact{1.0};
                    request.label = "b";
                    request.trigger = no::Limit{50.0 - 0.25 * i};
                    const auto accepted = submit(request);
                    if (accepted.handle) burst.push_back(*accepted.handle);
                }
            } else if (bar == 2) {
                for (const auto& handle : burst) cancel(handle);
            }
            break;
        case Mode::Market:
            if (bar % 10 == 0) {
                no::Request request;
                if (held == 0.0) request.intent = no::Transact{1.0}; else request.intent = no::Flatten{};
                request.label = "m";
                submit_market(request);
            }
            break;
        case Mode::Reissue:
            if (bar == 1) {
                no::Request request;
                request.intent = no::Transact{1.0};
                request.label = "L";
                submit_market(request);
            }
            if (held > 0.0) {
                place(take, leg(no::Limit{b.close + 40.0}, 1));
                place(stop, leg(no::Stop{b.close - 40.0}, 1));
            }
            break;
        case Mode::Bracket:
            if (held == 0.0 && bar % 6 == 0) {
                no::Request entry;
                entry.intent = no::Transact{1.0};
                entry.label = "E";
                const auto accepted = submit(entry);
                if (!accepted.handle) break;
                no::WaitForApplied owner;
                owner.parent = *accepted.handle;
                const auto group = static_cast<std::uint64_t>(bar);
                no::Request a = leg(no::Limit{b.close + 0.5}, group);
                no::Request s = leg(no::Stop{b.close - 0.5}, group);
                a.owner = owner;
                s.owner = owner;
                submit(a);
                submit(s);
            }
            break;
        }
    }
};

enum class Path { None, Synthesized, SynthesizedVolume };

struct Config {
    Mode mode;
    bool raw_labels;
    Path path;
    bool after_calculation;
    bool aggregated;  // input "1", script "5"
    bool stream;      // stream_begin over the tape but its last 40 bars, then push those
};

NativeRunSpec spec_for(const Config& c, const char* session_key) {
    NativeRunSpec spec;
    // Reads its whole event record once the run has ended (V19-B).
    spec.event_retention = NativeEventRetention::Full;
    spec.identity = {session_key, 1};
    spec.input_tf = c.aggregated ? "1" : "5";
    spec.script_tf = "5";
    spec.tickerid = "TEST:K24";
    spec.timezone = "UTC+5";
    spec.session = "24x7";
    spec.initial_capital = 100000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.25;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 1.0;
    if (c.raw_labels) spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    if (c.after_calculation) spec.close_execution = NativeCloseExecution::AfterCalculation;
    if (c.path != Path::None) {
        IntrabarPath::synthesized path;
        path.samples = 5;
        if (c.path == Path::SynthesizedVolume) {
            path.volume_weighted = true;
            path.volume_weighted_min_samples = 2;
            path.volume_weighted_max_samples = 9;
        }
        spec.intrabar.value = path;
    }
    return spec;
}

// ---- allocation witnesses ---------------------------------------------------

struct Traffic {
    std::vector<std::size_t> blocks;
    std::size_t held = 0;  // bytes the run allocated and had not freed at its end
    std::size_t driver_points = 0;
};

Traffic traffic(Mode mode, int count) {
    Host host;
    host.mode = mode;
    const Config config{mode, true, Path::None, false, false, false};
    const auto setup = host.configure_native(spec_for(config, "k24-traffic"));
    CHECK(setup.status == NativeSetupStatus::Applied);
    const std::vector<Bar> bars = tape(count, 5 * kMinute);
    Traffic out;
    g_block_count = 0;
    global_allocation::on_recorded = record_block;
    global_allocation::live_bytes = 0;
    global_allocation::recording = true;
    host.run(bars.data(), count);
    global_allocation::recording = false;
    out.held = global_allocation::live_bytes;
    CHECK(g_block_count <= kMaxBlocks);
    out.blocks.assign(g_block_sizes, g_block_sizes + std::min(g_block_count, kMaxBlocks));
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    for (const auto& event : host.native_events(0))
        if (event.driver) ++out.driver_points;
    return out;
}

constexpr int kTrafficBars = 16500;

void a_structural_batch_asks_for_its_driver_log_once() {
    const Traffic run = traffic(Mode::Idle, kTrafficBars);
    CHECK(run.driver_points == 4u * kTrafficBars);
    const std::size_t log_bytes = run.driver_points * sizeof(NativeDriverPoint);
    std::size_t large = 0, largest = 0;
    for (const std::size_t block : run.blocks) {
        if (block >= log_bytes / 8) ++large;
        if (block > largest) largest = block;
    }
    std::printf("idle batch of %d bars: %zu driver points, %zu blocks of at least an eighth "
                "of the log, largest %zu bytes for a %zu-byte log\n",
                kTrafficBars, run.driver_points, large, largest, log_bytes);
    CHECK(large == 1);
    CHECK(largest >= log_bytes);
}

void a_longer_batch_holds_only_the_points_it_recorded() {
    for (const Mode mode : {Mode::Idle, Mode::Burst}) {
        const Traffic small = traffic(mode, kTrafficBars);
        const Traffic large = traffic(mode, 4 * kTrafficBars);
        const std::size_t recorded =
            (large.driver_points - small.driver_points) * sizeof(NativeDriverPoint);
        const std::size_t grew = large.held - small.held;
        std::printf("%s batch, %d -> %d bars: holds %zu more bytes for %zu more bytes of "
                    "driver points (%.3fx)\n",
                    mode == Mode::Idle ? "idle" : "burst", kTrafficBars, 4 * kTrafficBars, grew,
                    recorded, static_cast<double>(grew) / static_cast<double>(recorded));
        CHECK(large.held >= small.held);
        CHECK(static_cast<double>(grew) <= 1.05 * static_cast<double>(recorded));
    }
}

// ---- the values the pump feeds ---------------------------------------------

struct Observed {
    int trades;
    std::uint64_t trade_digest;
    std::uint64_t driver_points;
    std::uint64_t command_events;
    std::uint64_t continuation;
    std::uint64_t broker;
};

std::uint64_t fnv(std::uint64_t h, double value) {
    unsigned char bytes[sizeof value];
    std::memcpy(bytes, &value, sizeof value);
    for (unsigned char byte : bytes) {
        h ^= byte;
        h *= 1099511628211ull;
    }
    return h;
}

void print_timeline_event(const char* session_key, const NativeMarketEvent& event) {
    if (event.driver) {
        std::fprintf(stderr, "session=%s ordinal=%" PRIu64
                     " driver bar=%d phase=%u price=%.17g\n",
                     session_key, event.ordinal, event.driver->coordinate.interval_index + 1,
                     static_cast<unsigned>(event.driver->coordinate.path_phase), event.driver->raw_price);
        return;
    }
    const char* const kinds[] = {
        "AcceptedEvent", "RejectedEvent", "ReplacedEvent", "ReplaceRejectedEvent",
        "CancelledEvent", "NotWorkingEvent", "InvalidHandleEvent", "NoEffectEvent",
        "MatchRejectedEvent", "ExecutionAppliedEvent", "CloseBoundEvent", "ActivatedEvent",
        "ReservationReducedEvent", "DeferredGroupAdjustmentEvent", "QuantityBoundEvent",
        "ArmedEvent", "TermsResolvedEvent", "MarginCallReceipt", "NativeRiskEvent"
    };
    static_assert(sizeof kinds / sizeof *kinds == std::variant_size_v<no::CommandEvent>);
    std::ostringstream line;
    line.precision(17);
    const auto request = [&](const no::Request& r) {
        if (const auto* parent = std::get_if<no::WaitForApplied>(&r.owner))
            line << " parent=" << parent->parent.incarnation;
        if (const auto* limit = std::get_if<no::Limit>(&r.trigger))
            line << " trigger=Limit level=" << limit->price;
        else if (const auto* stop = std::get_if<no::Stop>(&r.trigger))
            line << " trigger=Stop level=" << stop->price;
        else if (std::holds_alternative<no::Market>(r.trigger))
            line << " trigger=Market";
        if (const auto* member = r.group_member())
            line << " group=" << member->group << " cohort=" << member->cohort;
        if (const auto* flow = std::get_if<no::Transact>(&r.intent))
            line << " requested=" << flow->signed_units;
        if (const auto* close = std::get_if<no::Reduce>(&r.intent))
            if (const auto* size = std::get_if<no::ExplicitUnits>(&close->size))
                line << " requested=" << size->units;
    };
    const auto remaining = [&](const no::RemainingProjection& value) {
        if (const auto* units = std::get_if<no::RemainingProjectionUnits>(&value))
            line << " remaining=" << units->q;
        else line << " remaining_kind=" << value.index();
    };
    std::visit([&](const auto& row) {
        using E = std::decay_t<decltype(row)>;
        if constexpr (std::is_same_v<E, no::ReplacedEvent>) {
            line << " predecessor=" << row.predecessor().incarnation
                 << " successor=" << row.successor().incarnation;
            request(row.successor_request());
        } else if constexpr (std::is_same_v<E, no::RejectedEvent>) {
            request(row.request);
        } else if constexpr (std::is_same_v<E, no::ReplaceRejectedEvent>) {
            line << " handle=" << row.target().incarnation;
            request(row.attempted);
        } else if constexpr (std::is_same_v<E, no::NotWorkingEvent> || std::is_same_v<E, no::InvalidHandleEvent>) {
            line << " handle=" << row.target.incarnation;
            if (row.attempted) request(*row.attempted);
        } else if constexpr (!std::is_same_v<E, no::NativeRiskEvent>) {
            line << " handle=" << row.definition->handle.incarnation;
            request(row.definition->request);
        }
        if constexpr (std::is_same_v<E, no::RejectedEvent> || std::is_same_v<E, no::ReplaceRejectedEvent>
                      || std::is_same_v<E, no::MatchRejectedEvent> || std::is_same_v<E, no::CancelledEvent>)
            line << " reason=" << static_cast<unsigned>(row.reason);
        if constexpr (std::is_same_v<E, no::CancelledEvent>) remaining(row.unexecuted);
        if constexpr (std::is_same_v<E, no::NoEffectEvent> || std::is_same_v<E, no::MatchRejectedEvent>
                      || std::is_same_v<E, no::QuantityBoundEvent>) remaining(row.remaining);
        if constexpr (std::is_same_v<E, no::ReservationReducedEvent>) remaining(row.after);
        if constexpr (std::is_same_v<E, no::TermsResolvedEvent> || std::is_same_v<E, no::ExecutionAppliedEvent>)
            remaining(row.remaining_after);
        if constexpr (std::is_same_v<E, no::ExecutionAppliedEvent>)
            line << " applied=" << row.filled_working << " opened=" << row.opened_units
                 << " closed=" << row.closed_units << " price=" << row.resolved_price;
    }, *event.command);
    std::fprintf(stderr, "session=%s ordinal=%" PRIu64 " kind=%s%s\n",
                 session_key, event.ordinal, kinds[event.command->index()], line.str().c_str());
}

Observed observe(const Config& c, int count, const char* session_key) {
    Host host;
    host.mode = c.mode;
    const auto setup = host.configure_native(spec_for(c, session_key));
    CHECK(setup.status == NativeSetupStatus::Applied);
    const std::vector<Bar> bars = tape(count, (c.aggregated ? 1 : 5) * kMinute);
    if (c.stream) {
        constexpr int kTail = 40;
        CHECK(host.stream_begin(bars.data(), count - kTail, "", ""));
        for (int i = count - kTail; i < count; ++i) CHECK(host.stream_push_bar(bars[i]));
        CHECK(host.stream_end());
    } else {
        host.run(bars.data(), count);
    }
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    Observed out{};
    out.trades = host.trade_count();
    out.trade_digest = 1469598103934665603ull;
    for (int i = 0; i < host.trade_count(); ++i) {
        const auto& trade = host.get_trade(i);
        out.trade_digest = fnv(out.trade_digest, trade.entry_price);
        out.trade_digest = fnv(out.trade_digest, trade.exit_price);
        out.trade_digest = fnv(out.trade_digest, trade.qty);
        out.trade_digest = fnv(out.trade_digest, trade.pnl);
    }
    // Four driver points per raw bar. Include commands following the last close.
    const auto trace_points = std::strcmp(session_key, "k24-reissue-raw") == 0 ? 3u * 4
                            : std::strcmp(session_key, "k24-bracket-raw") == 0 ? 25u * 4 : 0u;
    for (const auto& event : host.native_events(0)) {
        if (event.driver) ++out.driver_points;
        if (event.command) ++out.command_events;
        if (trace_points && out.driver_points <= trace_points && (event.driver || event.command))
            print_timeline_event(session_key, event);
    }
    out.continuation = host.native_continuation_hash();
    out.broker = host.broker_state_hash();
    return out;
}

struct Pinned {
    const char* name;
    Config config;
    int bars;
    Observed expected;
};

// Raw-label runs are long enough to reach the projection's later checkpoints;
// canonical ones stay short (their calendar is the costly part of a bar).
// expectation corrected: the continuation and broker-state hash of every
// run moved once, because v19 folds the continuation over live state
// word-wise (native-consumer/v9) and the broker-state hash folds a running
// closed-row digest (pineforge-broker-state/v19); trades, trade digests,
// driver points and command events did not move:
//   k24-idle-raw: continuation 15539970654880779486ull -> 17651724755287230786ull, broker 1122760425777655983ull -> 5532199380425826332ull
//   k24-market-raw: continuation 2691280101907842234ull -> 12105252018339267424ull, broker 4988579385215033226ull -> 15174147556366118888ull
//   k24-reissue-raw: continuation 559917846442483075ull -> 9645562378066648731ull, broker 6145463019870918596ull -> 7090076358007169415ull
//   k24-bracket-raw: continuation 12662973670975696652ull -> 17521879095250218081ull, broker 13042963852800490529ull -> 10503022833842912387ull
//   k24-burst-raw: continuation 5169680609674392705ull -> 798486196248088765ull, broker 15585026011916021389ull -> 17373938088521880793ull
//   k24-bracket-synth: continuation 645448626090986029ull -> 4075442391936166510ull, broker 513613226666104824ull -> 4691396875037838892ull
//   k24-bracket-synth-volume: continuation 6659251462066295108ull -> 17477682317664326905ull, broker 12441617458333709903ull -> 9266881001929990480ull
//   k24-market-after-calc: continuation 16754399976542058856ull -> 6449396963817711530ull, broker 6653512602343788203ull -> 11954051044830210918ull
//   k24-bracket-aggregated: continuation 11576338549970754230ull -> 11268793798675469861ull, broker 2782850178320540896ull -> 5075748201224444045ull
//   k24-reissue-canonical: continuation 3546404124219280572ull -> 15679351232072391977ull, broker 16042671105544878872ull -> 96449490030966840ull
//   k24-bracket-canonical: continuation 15954092093213330626ull -> 6169224142335521897ull, broker 15258347239628143751ull -> 15272909929862720322ull
//   k24-bracket-stream: continuation 9764567397585213717ull -> 1886979334084681129ull, broker 16914546972851419556ull -> 15380761345244795255ull
// expectation corrected (v19-B): the continuation and broker-state hash of
// every run moved once more, because v19-B: each run keeps
// NativeEventRetention::Full to count its driver points and events, and the
// spec digest folds a retention that is not the default Window; the reissue
// runs also fold each replace successor's chain root. Trades, trade digests,
// driver points and command events did not move:
//   k24-idle-raw: continuation 17651724755287230786ull -> 7064720261992521123ull, broker 5532199380425826332ull -> 12470590214657723820ull
//   k24-market-raw: continuation 12105252018339267424ull -> 2807188055616340417ull, broker 15174147556366118888ull -> 3421832422185525800ull
//   k24-reissue-raw: continuation 9645562378066648731ull -> 138574470264575484ull, broker 7090076358007169415ull -> 14041681273026148620ull
//   k24-bracket-raw: continuation 17521879095250218081ull -> 1047605911260740056ull, broker 10503022833842912387ull -> 8878901545577481248ull
//   k24-burst-raw: continuation 798486196248088765ull -> 6235366456615652126ull, broker 17373938088521880793ull -> 16639775381939621756ull
//   k24-bracket-synth: continuation 4075442391936166510ull -> 7762032925305995059ull, broker 4691396875037838892ull -> 9762893318044456255ull
//   k24-bracket-synth-volume: continuation 17477682317664326905ull -> 5528847174455583299ull, broker 9266881001929990480ull -> 8396626339752131633ull
//   k24-market-after-calc: continuation 6449396963817711530ull -> 14566427108214292414ull, broker 11954051044830210918ull -> 752215177105200869ull
//   k24-bracket-aggregated: continuation 11268793798675469861ull -> 7891820420429602791ull, broker 5075748201224444045ull -> 7321557278893600124ull
//   k24-reissue-canonical: continuation 15679351232072391977ull -> 3609935701573586264ull, broker 96449490030966840ull -> 10739619068307988300ull
//   k24-bracket-canonical: continuation 6169224142335521897ull -> 15506983471220809652ull, broker 15272909929862720322ull -> 13995092185068427530ull
//   k24-bracket-stream: continuation 1886979334084681129ull -> 12255391317148595120ull, broker 15380761345244795255ull -> 2630080329691288926ull
// expectation corrected (#1223): the continuation and broker-state hash of
// every run moved once more, because the consumer identity stepped to
// native-consumer/v10; trades, trade digests, driver points and command events
// did not move:
//   k24-idle-raw: continuation 15485047192637436775ull -> 1332843249647859230ull, broker 1933090248169669312ull -> 15199019601302734284ull
//   k24-market-raw: continuation 15718429073431250401ull -> 6521142270326079564ull, broker 11927358717542670328ull -> 5183820008982591150ull
//   k24-reissue-raw: continuation 10152750287253952536ull -> 1289839554824707364ull, broker 13027128603243255810ull -> 17485006965732822276ull
//   k24-bracket-raw: continuation 9506515407418689311ull -> 14870703725605458316ull, broker 2934912856132406640ull -> 13947143469721991384ull
//   k24-burst-raw: continuation 13168892258055562412ull -> 4285413121603068541ull, broker 4125448607067718245ull -> 9065673423538790231ull
//   k24-bracket-synth: continuation 103001943591208460ull -> 1449640603699642931ull, broker 18101407798730592483ull -> 7121992269047623429ull
//   k24-bracket-synth-volume: continuation 14348902017929607696ull -> 18064372459156095600ull, broker 3509548862157985120ull -> 8699616423748598076ull
//   k24-market-after-calc: continuation 15568230906391022010ull -> 14331508991499708368ull, broker 11458602482202484137ull -> 13039059785212673762ull
//   k24-bracket-aggregated: continuation 12529398627084087264ull -> 3127638393823400965ull, broker 6200526233732972992ull -> 16988306099258757794ull
//   k24-reissue-canonical: continuation 5551559802372503035ull -> 4870038076554221985ull, broker 8520370268542286847ull -> 17457839840812343495ull
//   k24-bracket-canonical: continuation 8530355310871831166ull -> 11505912716051820270ull, broker 15387242329923191668ull -> 13843835811978902733ull
//   k24-bracket-stream: continuation 2837811687237632977ull -> 13264366486563430543ull, broker 14310862830168009855ull -> 753261945325961708ull
// expectation corrected, derived from rule 1: on the two synthesized paths the fills count in ticks, so their trades have a new digest
// the state hashes follow version 11 of the native state hash (own record of the layout)
// expectation corrected: continuation and broker hashes only; trades, digests, points and events hold.
const Pinned kPinned[] = {
    {"k24-idle-raw", {Mode::Idle, true, Path::None, false, false, false}, 3000,
     {0, 0x14650fb0739d0383ull, 12000ull, 0ull, 8249544726869317162ull, 14215704177502267606ull}},
    {"k24-market-raw", {Mode::Market, true, Path::None, false, false, false}, 3000,
     {149, 0xffd16e3a42465223ull, 12000ull, 748ull, 9012951426906062814ull, 5471392106616417530ull}},
    {"k24-reissue-raw", {Mode::Reissue, true, Path::None, false, false, false}, 3000,
     {0, 0x14650fb0739d0383ull, 12000ull, 11996ull, 8623811081679118621ull, 11099853448827493982ull}},
    {"k24-bracket-raw", {Mode::Bracket, true, Path::None, false, false, false}, 3000,
     {499, 0x48a8aa3386174115ull, 12000ull, 4494ull, 10319170576423369117ull, 15305101442782106832ull}},
    {"k24-burst-raw", {Mode::Burst, true, Path::None, false, false, false}, 3000,
     {0, 0x14650fb0739d0383ull, 12000ull, 200ull, 12117584631591415460ull, 2897523775698032162ull}},
    {"k24-bracket-synth", {Mode::Bracket, true, Path::Synthesized, false, false, false}, 3000,
     {499, 0x89d08d31c72b366bull, 15000ull, 4494ull, 3999388540926673462ull, 3597500102772210268ull}},
    {"k24-bracket-synth-volume",
     {Mode::Bracket, true, Path::SynthesizedVolume, false, false, false}, 3000,
     {499, 0x89d08d31c72b366bull, 15000ull, 4494ull, 9046651303004646415ull, 16640407658583682074ull}},
    {"k24-market-after-calc", {Mode::Market, true, Path::None, true, false, false}, 3000,
     {150, 0xe4072fd20cf282f3ull, 15000ull, 750ull, 16662556475263335951ull, 11584918357506180704ull}},
    {"k24-bracket-aggregated", {Mode::Bracket, true, Path::None, false, true, false}, 3000,
     {99, 0x4967ca06278a2d63ull, 2400ull, 845ull, 12706442786425879331ull, 4620486294420336473ull}},
    {"k24-reissue-canonical", {Mode::Reissue, false, Path::None, false, false, false}, 240,
     {0, 0x14650fb0739d0383ull, 960ull, 956ull, 15861492142422854155ull, 12524024288067552764ull}},
    {"k24-bracket-canonical", {Mode::Bracket, false, Path::None, false, false, false}, 240,
     {39, 0x5a55f2e6071c7686ull, 960ull, 354ull, 7953682193479228734ull, 9270680610551277823ull}},
    {"k24-bracket-stream", {Mode::Bracket, false, Path::None, false, false, true}, 240,
     {39, 0x5a55f2e6071c7686ull, 960ull, 354ull, 16937451756014541372ull, 12867759945846758754ull}},
};

void the_pump_feeds_the_same_run() {
    for (const auto& pin : kPinned) {
        const Observed got = observe(pin.config, pin.bars, pin.name);
#ifdef PINEFORGE_K24_HARVEST
        std::printf("     {%d, 0x%016" PRIx64 "ull, %" PRIu64 "ull, %" PRIu64 "ull, %" PRIu64
                    "ull, %" PRIu64 "ull}},  // %s\n",
                    got.trades, got.trade_digest, got.driver_points, got.command_events,
                    got.continuation, got.broker, pin.name);
#else
        const Observed& want = pin.expected;
        const bool same = got.trades == want.trades && got.trade_digest == want.trade_digest
            && got.driver_points == want.driver_points
            && got.command_events == want.command_events
            && got.continuation == want.continuation && got.broker == want.broker;
        if (!same) {
            std::fprintf(stderr,
                         "%s: trades %d digest %016" PRIx64 " points %" PRIu64 " events %" PRIu64
                         " continuation %" PRIu64 " broker %" PRIu64 "\n",
                         pin.name, got.trades, got.trade_digest, got.driver_points,
                         got.command_events, got.continuation, got.broker);
        }
        CHECK(same);
#endif
    }
}

} // namespace

int main() {
    the_pump_feeds_the_same_run();
#ifndef PINEFORGE_K24_HARVEST
// K-IDX follow-up: re-pins the v19 coordinate/input-coordinate hash witness.

    a_structural_batch_asks_for_its_driver_log_once();
    a_longer_batch_holds_only_the_points_it_recorded();
#endif
    if (failures == 0) std::printf("test_native_batch_log_presize: ok\n");
    return failures == 0 ? 0 : 1;
}
