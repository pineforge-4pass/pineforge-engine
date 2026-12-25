// R5 lane PERF-P1, reverted to an eager latch by lane V19-A: the latched
// continuation, read for read, at every point that could separate a latch
// from the live fold.
//
// A host latches the continuation at a script point (the engine's
// last_script_continuation_* snapshot), and broker_state_hash() folds that
// latch for as long as it stands. Lane PERF-P1 took the latch as a VIEW -- the
// bytes the fold would consume, the history and driver digests left as holes
// at the logs' lengths -- and folded it on first read, because the v18 fold
// was the whole driver log and command history. Since v19
// (native-consumer/v9) the fold is the consumer's live state alone, so a view
// records as many words as the fold mixes, and the latch is taken at once
// again. The scenarios stay, pinning the latch where a view once had to be
// careful: a read long after the capture, with the logs grown underneath; a
// live native_continuation_hash() between the capture and the read; a read
// after Completed; a KernelRecorded report point that rewrites the latch after
// a capture; an abort; a stream's warmup and realtime legs; a begin that is
// refused before it resets anything; and the next begin of a reused host.
// Each scenario runs twice, and both runs read the pins.
//
// The report points the kernel records itself keep their words again: a run
// makes one a bar and mostly nobody reads it. late_readers() asks for the
// first time at each moment a program or a caller can, and both_folds() holds
// the words kept against the fold taken at once.
//
// Portability. The spec's zone is the fixed offset "UTC+0", which the
// resolver answers from its definition alone, so no tzdata file enters the
// digest (E23) and the pins hold on every host.
//
// Provenance of the pinned data: this TU with -DPINEFORGE_P1_HARVEST, which
// prints the observed reads as the initializers below. PERF-P1 harvested
// them on engine main fc7aad62; lane V19-A re-pinned them once, and each
// array's note gives the old and the new value. Rebuild them the same way;
// never edit one by hand.
//
// Fail-before of PERF-P1 (fc7aad62), first diagnostic without the harvest
// switch, kept as the row's history:
//   tests/test_native_continuation_view.cpp:102:20: error: no member named
//   'defer_continuation_views' in 'pineforge::NativeExecutionConsumer'
#include "../src/native_execution_consumer.hpp"
#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>

#include <cstdint>
#include <cstdio>
#include <iterator>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    static void report_point(NativeExecutionConsumer& consumer, NativeStrategyHost& host,
                             std::int64_t open_ms) {
        consumer.record_script_report_point(host, open_ms);
    }
};
}
}

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

int failures = 0;
int checks = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

bool at(const std::vector<int>& bars, int bar) {
    for (const int b : bars) if (b == bar) return true;
    return false;
}

// Every log the fold reads grows here: one working request accepted and
// cancelled a bar (command history), a market round trip every six bars
// (fills: the account log), their buys enrolled in one cohort (cohort
// receipts), a stop that stays working (the live table), and the driver log
// under all of it.
struct ViewHost final : NativeStrategyHost {
    std::vector<int> latch_at;       // latch at the end of these bars' callbacks
    std::vector<int> read_latch_at;  // broker_state_hash(), which folds the latch
    std::vector<int> read_live_at;   // native_continuation_hash(), which folds now
    int abort_at = -1;
    std::vector<std::uint64_t> reads;
    int bar = 0;
    no::CohortHandle cohort{};

    void on_native_run_begin() override {
        bar = 0;
        cohort = cohort_open();
    }

    void read_live() { reads.push_back(native_continuation_hash()); }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        auto rest = no::Request{no::Transact{1.0}, "rest", ""};
        rest.trigger = no::Limit{1.0};
        const auto accepted = submit(rest);
        if (accepted.handle) cancel(*accepted.handle);
        if (bar % 6 == 1) {
            const auto buy = submit(no::Request{no::Transact{1.0}, "buy", ""});
            if (buy.handle) cohort_add(cohort, *buy.handle);
        }
        if (bar % 6 == 4) submit(no::Request{no::Flatten{}, "flat", ""});
        if (bar == 3) {
            auto guard = no::Request{no::Transact{-1.0}, "guard", ""};
            guard.trigger = no::Stop{1.0};
            submit(guard);
        }
        if (at(read_live_at, bar)) read_live();
        if (at(read_latch_at, bar)) reads.push_back(broker_state_hash());
        if (at(latch_at, bar)) latch();
        if (bar == abort_at) request_abort();
        ++bar;
    }

    void latch() {
        last_script_continuation_hash_ = native_continuation_hash();
        last_script_continuation_valid_ = true;
    }

    void read_now() {
        reads.push_back(broker_state_hash());
        read_live();
        reads.push_back(broker_state_hash());
        const auto first = reads.size() - 3;
        std::fprintf(stderr, "first=%zu latch_valid=%d latch=%llu "
                     "broker_before=%llu live=%llu broker_after=%llu projected_latch=%llu\n",
                     first, static_cast<int>(last_script_continuation_valid_),
                     static_cast<unsigned long long>(last_script_continuation_hash_),
                     static_cast<unsigned long long>(reads[first]),
                     static_cast<unsigned long long>(reads[first + 1]),
                     static_cast<unsigned long long>(reads[first + 2]),
                     static_cast<unsigned long long>(
                         broker_state_hash_from_execution_hash(last_script_continuation_hash_)));
    }
};

NativeRunSpec view_spec(std::uint64_t run_number,
                        NativeReportPolicy policy = NativeReportPolicy::HostRecorded) {
    NativeRunSpec spec;
    spec.identity = {"p1-continuation-view", run_number};
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.tickerid = "TEST:P1";
    spec.timezone = "UTC+0";
    spec.session = "24x7";
    spec.initial_capital = 10000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.25;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 1;
    spec.close_execution = NativeCloseExecution::AfterCalculation;
    spec.report_policy = policy;
    return spec;
}

constexpr std::int64_t T = 1736121600000LL;

// Every price an exact binary fraction on the 0.25 tick.
std::vector<Bar> tape(int count, int from = 0) {
    std::vector<Bar> bars;
    for (int i = from; i < from + count; ++i) {
        const int phase = i % 8;
        const double p = 100.0 + 0.5 * (phase < 4 ? phase : 8 - phase) + 0.25 * (i % 3);
        bars.push_back({p, p + 0.5, p - 0.5, p + 0.25, 1.0,
                        T + static_cast<std::int64_t>(i) * 60000});
    }
    return bars;
}

constexpr int kBars = 60;

// A batch: reads long after a latch, a live read between a latch and its
// read, and reads after Completed.
void batch_schedule(ViewHost& host) {
    host.latch_at = {10, 30, kBars - 1};
    host.read_live_at = {12, 40};
    host.read_latch_at = {15, 35, 45};
}

bool configure(ViewHost& host, std::uint64_t run_number,
               NativeReportPolicy policy = NativeReportPolicy::HostRecorded) {
    const auto setup = host.configure_native(view_spec(run_number, policy));
    if (setup.status != NativeSetupStatus::Applied)
        std::fprintf(stderr, "configure refused: %s\n", host.last_error().c_str());
    CHECK(setup.status == NativeSetupStatus::Applied);
    return setup.status == NativeSetupStatus::Applied;
}

std::vector<std::uint64_t> batch() {
    ViewHost host;
    batch_schedule(host);
    if (!configure(host, 1)) return {};
    const auto bars = tape(kBars);
    host.run(bars.data(), kBars);
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    host.read_now();
    return host.reads;
}

// KernelRecorded: the consumer latches at every report point, after the
// callback that latched, so its latch replaces the host's.
std::vector<std::uint64_t> kernel_recorded() {
    ViewHost host;
    batch_schedule(host);
    host.read_latch_at = {11, 15, 31, 35};
    if (!configure(host, 1, NativeReportPolicy::KernelRecorded)) return {};
    const auto bars = tape(kBars);
    host.run(bars.data(), kBars);
    CHECK(host.last_error().empty());
    host.read_now();
    return host.reads;
}

// An abort after a latch: the run stops at its next bar, the latch stands.
std::vector<std::uint64_t> aborted() {
    ViewHost host;
    host.latch_at = {20};
    host.read_live_at = {22};
    host.abort_at = 25;
    if (!configure(host, 1)) return {};
    const auto bars = tape(kBars);
    host.run(bars.data(), kBars);
    host.read_now();
    return host.reads;
}

// A stream: latches in the warmup and at realtime bars, reads between pushes.
std::vector<std::uint64_t> stream() {
    ViewHost host;
    host.latch_at = {15, 21, 22, 23, 26, 29, 33};
    host.read_live_at = {24};
    host.read_latch_at = {18, 30};
    if (!configure(host, 1)) return {};
    const auto warmup = tape(20);
    CHECK(host.stream_begin(warmup.data(), 20, "1"));
    const auto live = tape(16, 20);
    for (std::size_t i = 0; i < live.size(); ++i) {
        CHECK(host.stream_push_bar(live[i]));
        host.reads.push_back(host.broker_state_hash());
        if (i % 3 == 0) host.read_live();
    }
    CHECK(host.stream_end());
    host.read_now();
    return host.reads;
}

// One host, three runs. The first run's latch is left unread and the second
// run reads a fresh latch. The third run follows a read of the second's.
std::vector<std::uint64_t> reused() {
    ViewHost host;
    batch_schedule(host);
    const auto bars = tape(kBars);
    if (!configure(host, 1)) return {};
    host.run(bars.data(), kBars);
    CHECK(host.last_error().empty());
    host.latch_at = {5, kBars - 1};
    host.read_latch_at = {0, 8};
    host.read_live_at = {3};
    if (!configure(host, 2)) return {};
    host.run(bars.data(), kBars);
    CHECK(host.last_error().empty());
    host.read_now();
    if (!configure(host, 3)) return {};
    host.run(bars.data(), kBars);
    CHECK(host.last_error().empty());
    host.read_now();
    return host.reads;
}

// A begin refused before it resets anything -- the next run's bars fail
// preflight -- leaves the run's latch standing, read after the refusal, the
// live fold first. The same staged spec then begins over valid bars.
std::vector<std::uint64_t> refused() {
    ViewHost host;
    batch_schedule(host);
    host.read_latch_at.clear();
    host.read_live_at.clear();
    const auto bars = tape(kBars);
    if (!configure(host, 1)) return {};
    host.run(bars.data(), kBars);
    CHECK(host.last_error().empty());
    if (!configure(host, 2)) return {};
    auto repeated = bars;
    repeated[5].timestamp = repeated[4].timestamp;
    host.run(repeated.data(), kBars);
    CHECK(!host.last_error().empty());
    host.read_live();
    host.read_now();
    host.run(bars.data(), kBars);
    CHECK(host.last_error().empty());
    host.read_now();
    return host.reads;
}

// The moments at which somebody can ask for a report point's digest first.
enum Moment { kAtInput, kInCalculation, kAfterCall, kAfterFill, kBetweenPushes, kAtTheEnd };

struct AskingHost final : NativeStrategyHost {
    int first = kAtTheEnd;      // ask at this moment of every bar
    bool everywhere = false;    // ask at all of them
    int waiting = 0;            // orders that wait through the whole run
    bool compare_folds = false;
    std::vector<std::uint64_t> reads[kAtTheEnd];
    int bar = 0;

    pf_strategy_t handle() { return static_cast<BacktestEngine*>(this); }
    bool asks(int moment) const { return everywhere || moment == first; }
    void ask(int moment) {
        if (asks(moment)) reads[moment].push_back(broker_state_hash());
    }

    void on_native_input(const Bar&, const NativeInputContext&) override { ask(kAtInput); }
    void on_native_applied(const no::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override { ask(kAfterFill); }
    void on_native_bar(const Bar& now, const NativeDecisionContext&) override {
        ask(kInCalculation);
        for (int i = 0; bar == 0 && i < waiting; ++i) {
            auto rest = no::Request{no::Transact{1.0}, "rest", ""};
            rest.trigger = no::Limit{1.0};
            submit(rest);
        }
        // Each fill comes at the next opening, behind this bar's point: two
        // openings, a close that takes the first lot, a close of the rest.
        const int step = bar % 10;
        if (step == 1) submit(no::Request{no::Transact{1.0}, "first", ""});
        if (step == 3) submit(no::Request{no::Transact{2.0}, "second", ""});
        if (step == 6) submit(no::Request{no::Transact{-1.0}, "cut", ""});
        if (step == 8) submit(no::Request{no::Flatten{}, "flat", ""});
        ask(kAfterCall);
        if (compare_folds) {
            auto& consumer = as_native_consumer(execution_consumer());
            NativeExecutionConsumerProbe::report_point(consumer, *this, now.timestamp);
            CHECK(broker_state_hash()
                  == broker_state_hash_from_execution_hash(consumer.continuation_hash()));
        }
        ++bar;
    }
};

void drive(AskingHost& host, bool live) {
    auto spec = view_spec(1, NativeReportPolicy::KernelRecorded);
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    const auto bars = tape(kBars);
    if (live) {
        CHECK(host.stream_begin(bars.data(), 20, "1"));
        for (std::size_t i = 20; i < bars.size(); ++i) {
            CHECK(host.stream_push_bar(bars[i]));
            if (host.asks(kBetweenPushes))
                host.reads[kBetweenPushes].push_back(strategy_stream_state_hash(host.handle()));
        }
        CHECK(host.stream_end());
    } else {
        host.run(bars.data(), kBars);
    }
    CHECK(host.last_error().empty());
}

// The reference records a row a bar, so each of its values is taken at the
// point itself. Every other run asks first at one moment, the last only when
// it has ended.
void late_readers() {
    for (const bool live : {false, true}) {
        AskingHost reference;
        reference.everywhere = true;
        reference.set_broker_state_hash_recording(true);
        drive(reference, live);
        for (int first = 0; first <= kAtTheEnd; ++first) {
            if (first == kBetweenPushes && !live) continue;
            AskingHost late;
            late.first = first;
            drive(late, live);
            if (first < kAtTheEnd) {
                CHECK(!late.reads[first].empty());
                CHECK(late.reads[first] == reference.reads[first]);
            }
            CHECK(late.broker_state_hash() == reference.broker_state_hash());
            CHECK(strategy_broker_state_hash(late.handle()) == reference.broker_state_hash());
            CHECK(strategy_stream_state_hash(late.handle())
                  == strategy_stream_state_hash(reference.handle()));
        }
    }
}

// The words kept and the fold taken at once read one state. The orders that
// wait in the second run have more words than a page has room for.
void both_folds() {
    for (const int waiting : {0, 40}) {
        AskingHost host;
        host.waiting = waiting;
        host.compare_folds = true;
        drive(host, false);
        CHECK(host.bar == kBars);
    }
}

struct Scenario {
    const char* name;
    std::vector<std::uint64_t> (*run)();
};

const Scenario kScenarios[] = {
    {"batch", batch},
    {"kernel_recorded", kernel_recorded},
    {"aborted", aborted},
    {"stream", stream},
    {"reused", reused},
    {"refused", refused},
};

#ifdef PINEFORGE_P1_HARVEST
void emit(const char* name, const std::vector<std::uint64_t>& reads) {
    std::printf("constexpr std::uint64_t k_%s[] = {\n", name);
    for (const auto h : reads) std::printf("    %lluull,\n", static_cast<unsigned long long>(h));
    std::printf("};\n");
}
#else
// K-IDX follow-up: re-pins the v19 coordinate/input-coordinate hash witness.
// ── Pinned data (see the provenance note at the top of this file) ───────
// P1_PINNED_DATA_BEGIN
// expectation corrected (k_batch, 8 of 8 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19):
//   16707671882135373688ull -> 3874706988099123825ull
//   3099669921249327852ull -> 15367836576748901385ull
//   2542166709198525756ull -> 15981468109940909710ull
//   14327396292160246865ull -> 1574352814059675780ull
//   7231218369080234634ull -> 15523529820165440383ull
//   15819661924728693342ull -> 7430567613918907405ull
//   599364476702305352ull -> 15506168331272403514ull
//   15819661924728693342ull -> 7430567613918907405ull
// expectation corrected (#1223, k_batch, 8 of 8 values), because the consumer identity stepped to native-consumer/v10; both runs of the scenario read the same values:
//   10282206035073575595ull -> 4261271130897247296ull
//   8117105284874503380ull -> 5313768398651702188ull
//   8848398979768703329ull -> 2351779142024966344ull
//   4739742555599573399ull -> 10060631661409301116ull
//   1352511348581510494ull -> 16786841780588361461ull
//   18082735004372283363ull -> 11923209062534746467ull
//   17267207790075143748ull -> 7544642359910818577ull
//   18082735004372283363ull -> 11923209062534746467ull
// expectation corrected: state hashes only; the native state hash steps to version 11, which also folds the declared tick, move and scale (own record of the layout)
// expectation corrected (k_batch, 8 of 8 values), because the state of a run folds its settings,
// its journal, its waiting orders and its open lots in another form (docs/pages/abi-stability.md,
// "Broker v22, consumer v14"). The account's highest and lowest equity are taken at its
// calculations alone (docs/pages/native-engine.md, "The scalar extremes"), and a program's first
// fill is no longer in it.
constexpr std::uint64_t k_batch[] = {
    6193121951707670371ull,
    4680599506264758350ull,
    17523971767054808266ull,
    13996486199201664537ull,
    11285509642427910779ull,
    11013954108396364444ull,
    3167744074002690982ull,
    11013954108396364444ull,
};
// expectation corrected (k_kernel_recorded, 9 of 9 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19):
//   5614733036278399145ull -> 11312775735583565012ull
//   11676015693735769359ull -> 3844111693087381867ull
//   5483622090882432494ull -> 13662970706453162980ull
//   13722241701431726219ull -> 8477441320119823741ull
//   4889216368716700511ull -> 15507625209878714049ull
//   14291832670492397018ull -> 16045639815131724759ull
//   1549062683499419271ull -> 3213001586562170957ull
//   8855897628712277785ull -> 519597647876169671ull
//   1549062683499419271ull -> 3213001586562170957ull
// expectation corrected (#1223, k_kernel_recorded, 9 of 9 values), because the consumer identity stepped to native-consumer/v10; both runs of the scenario read the same values:
//   4079040699515909993ull -> 7322101574835229443ull
//   8123678674598245289ull -> 13637672560979262300ull
//   12215185157324931552ull -> 3072280349891300586ull
//   17262264338911052226ull -> 2809203129181778933ull
//   12668708195714482216ull -> 9233902901390500677ull
//   10044851812123539492ull -> 3204437890961119683ull
//   616537690244417935ull -> 10309678382194518868ull
//   14571142726868795127ull -> 10212661705762251373ull
//   616537690244417935ull -> 10309678382194518868ull
// expectation corrected: state hashes only, as in k_batch
// expectation corrected (k_kernel_recorded, 9 of 9 values), for the reason given at k_batch.
constexpr std::uint64_t k_kernel_recorded[] = {
    4918025739984437610ull,
    7787968144612746735ull,
    13910642718694793739ull,
    16094714107468066791ull,
    3835133090582800932ull,
    4660420313701768488ull,
    3098228207694510194ull,
    14299172345472650148ull,
    3098228207694510194ull,
};
// expectation corrected (k_aborted, 4 of 4 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19):
//   16067046753788442231ull -> 14046605782901906062ull
//   9514302941284171977ull -> 16254129914904921141ull
//   7079798733135204626ull -> 1295792807353581922ull
//   9514302941284171977ull -> 16254129914904921141ull
// expectation corrected (#1223, k_aborted, 4 of 4 values), because the consumer identity stepped to native-consumer/v10; both runs of the scenario read the same values:
//   1685959831200146148ull -> 10143157234093348330ull
//   2777208674932158338ull -> 7018183468313519376ull
//   7516043338442549931ull -> 1641725102580827074ull
//   2777208674932158338ull -> 7018183468313519376ull
// expectation corrected: state hashes only, as in k_batch
// expectation corrected (k_aborted, 4 of 4 values), for the reason given at k_batch.
//   2284985244954911453ull -> 15472796905652129156ull
//   17883699570143059087ull -> 4152345242598372236ull
//   4054464166316958848ull -> 4722705418088830639ull
//   17883699570143059087ull -> 4152345242598372236ull
constexpr std::uint64_t k_aborted[] = {
    15472796905652129156ull,
    4152345242598372236ull,
    4722705418088830639ull,
    4152345242598372236ull,
};
// expectation corrected (k_stream, 28 of 28 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19):
//   16275711105144533401ull -> 15937882828208296805ull
//   5409785957580623172ull -> 11432425108529535082ull
//   7961469203483496765ull -> 16673418515298261931ull
//   1638545468783150428ull -> 5285458039005469452ull
//   10730343412533885313ull -> 18056941387629449960ull
//   8846305283544373266ull -> 2894462375496212427ull
//   5253566024529150784ull -> 14624429446677514850ull
//   4227322838956454298ull -> 2112674620346426867ull
//   1625478086044697179ull -> 2562611748235069338ull
//   18284859851896031180ull -> 5998374266004261071ull
//   5771476474414506679ull -> 13898182161176238454ull
//   16051197728738505637ull -> 14276627538157298320ull
//   3608236266614344830ull -> 17794722356796227927ull
//   10658298854972193689ull -> 8310987042865327773ull
//   11116849820015870269ull -> 12354683111785255661ull
//   18066808579993347745ull -> 3313601104948653732ull
//   14822839943623034916ull -> 3725435773589134000ull
//   14822839943623034916ull -> 3725435773589134000ull
//   6159132903231091562ull -> 10233812493322420892ull
//   14982653080744883739ull -> 8747004096016098601ull
//   9416702128817427488ull -> 761589802742250794ull
//   1392898661344125703ull -> 4152804575051141009ull
//   10316083322694488882ull -> 10104621249650088517ull
//   5069404992856400929ull -> 11817631875067567722ull
//   3718933773513696001ull -> 13519590318807349176ull
//   5069404992856400929ull -> 11817631875067567722ull
//   11284100477980189823ull -> 213879106190249824ull
//   5069404992856400929ull -> 11817631875067567722ull
// expectation corrected (#1223, k_stream, 28 of 28 values), because the consumer identity stepped to native-consumer/v10; both runs of the scenario read the same values:
//   9776873597807195832ull -> 5377949412133629989ull
//   11986069253580236917ull -> 4612918822097536426ull
//   17162291834872339403ull -> 9679592917270056230ull
//   13786842037793151004ull -> 3265313717492191918ull
//   8447372653719566623ull -> 4905426257628919721ull
//   17626625212449675552ull -> 15372987123088367039ull
//   8229491038000045297ull -> 2457417989785173861ull
//   10072266054313648201ull -> 15639259567676991174ull
//   3197159470215357145ull -> 2313753315221762718ull
//   10620998501987806702ull -> 5264681570237742427ull
//   12624016652927674722ull -> 10569758059515947061ull
//   16556044180419270596ull -> 13661209139817549416ull
//   16518141588396736915ull -> 27355526422702972ull
//   13799343351947421097ull -> 14250487331210945532ull
//   16028032644108071858ull -> 4970044649545054999ull
//   16971605674914249940ull -> 159483906831908985ull
//   2093050977296283999ull -> 5381565516357943786ull
//   2093050977296283999ull -> 5381565516357943786ull
//   2581144724447198593ull -> 11535744089711407714ull
//   10907065441645508020ull -> 9734360149140651815ull
//   8461248817837216019ull -> 444020424378451378ull
//   16002953856556132057ull -> 1601092955354059665ull
//   14714968428239803997ull -> 10866209432496244293ull
//   1342907117657859650ull -> 12579220057913723498ull
//   10370341518995788703ull -> 4540139989741628273ull
//   1342907117657859650ull -> 12579220057913723498ull
//   15555197184326437069ull -> 12012347670838520134ull
//   1342907117657859650ull -> 12579220057913723498ull
// expectation corrected: state hashes only, as in k_batch
// expectation corrected (k_stream, 28 of 28 values), for the reason given at k_batch.
constexpr std::uint64_t k_stream[] = {
    14788105914549593729ull,
    9977875337012643036ull,
    3416459761714783364ull,
    14792216119159483481ull,
    16983477384454044734ull,
    3360652333552998343ull,
    8353972273906258788ull,
    17504131446350097139ull,
    13344223417621551560ull,
    6403451702238662441ull,
    17833862646638381390ull,
    17929843055434611188ull,
    18443537891106386877ull,
    7710457459403301706ull,
    10832109889422800204ull,
    13796017827539465426ull,
    15442372657518356775ull,
    15442372657518356775ull,
    13750988727876457905ull,
    14041786953184964402ull,
    10392254781052516722ull,
    7226556425495517530ull,
    17787227084993243ull,
    2428952292069876186ull,
    6077476852196931308ull,
    2428952292069876186ull,
    17046122985906550950ull,
    2428952292069876186ull,
};
// expectation corrected (k_reused, 17 of 17 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19):
//   16707671882135373688ull -> 3874706988099123825ull
//   3099669921249327852ull -> 15367836576748901385ull
//   2542166709198525756ull -> 15981468109940909710ull
//   14327396292160246865ull -> 1574352814059675780ull
//   7231218369080234634ull -> 15523529820165440383ull
//   5881860634311433903ull -> 9335691473124626521ull
//   14056777621596896046ull -> 15291595157536991983ull
//   5633380384066313795ull -> 11095210267434077328ull
//   15819661924728693342ull -> 7430567613918907405ull
//   599364476702305352ull -> 15506168331272403514ull
//   15819661924728693342ull -> 7430567613918907405ull
//   5881860634311433903ull -> 9335691473124626521ull
//   14056777621596896046ull -> 15291595157536991983ull
//   5633380384066313795ull -> 11095210267434077328ull
//   15819661924728693342ull -> 7430567613918907405ull
//   599364476702305352ull -> 15506168331272403514ull
//   15819661924728693342ull -> 7430567613918907405ull
// expectation corrected (#1223, k_reused, 17 of 17 values), because the consumer identity stepped to native-consumer/v10; both runs of the scenario read the same values:
//   10282206035073575595ull -> 4261271130897247296ull
//   8117105284874503380ull -> 5313768398651702188ull
//   8848398979768703329ull -> 2351779142024966344ull
//   4739742555599573399ull -> 10060631661409301116ull
//   1352511348581510494ull -> 16786841780588361461ull
//   6763619293117683629ull -> 12150325508135285139ull
//   2018836319815576259ull -> 2765014484005672141ull
//   3214984387103191743ull -> 4793183898025187743ull
//   18082735004372283363ull -> 11923209062534746467ull
//   17267207790075143748ull -> 7544642359910818577ull
//   18082735004372283363ull -> 11923209062534746467ull
//   6763619293117683629ull -> 12150325508135285139ull
//   2018836319815576259ull -> 2765014484005672141ull
//   3214984387103191743ull -> 4793183898025187743ull
//   18082735004372283363ull -> 11923209062534746467ull
//   17267207790075143748ull -> 7544642359910818577ull
//   18082735004372283363ull -> 11923209062534746467ull
// expectation corrected: state hashes only, as in k_batch
// expectation corrected (k_reused, 17 of 17 values), for the reason given at k_batch.
constexpr std::uint64_t k_reused[] = {
    6193121951707670371ull,
    4680599506264758350ull,
    17523971767054808266ull,
    13996486199201664537ull,
    11285509642427910779ull,
    6174775715497601260ull,
    9016735952058787401ull,
    9048236223259172626ull,
    11013954108396364444ull,
    3167744074002690982ull,
    11013954108396364444ull,
    6174775715497601260ull,
    9016735952058787401ull,
    9048236223259172626ull,
    11013954108396364444ull,
    3167744074002690982ull,
    11013954108396364444ull,
};
// expectation corrected (k_refused, 7 of 7 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and the broker-state hash folds a running closed-row digest (pineforge-broker-state/v19):
//   16363529955321928359ull -> 9631061672234698124ull
//   15819661924728693342ull -> 7430567613918907405ull
//   16363529955321928359ull -> 9631061672234698124ull
//   15819661924728693342ull -> 7430567613918907405ull
//   15819661924728693342ull -> 7430567613918907405ull
//   599364476702305352ull -> 15506168331272403514ull
//   15819661924728693342ull -> 7430567613918907405ull
// expectation corrected (#1223, k_refused, 7 of 7 values), because the consumer identity stepped to native-consumer/v10; both runs of the scenario read the same values:
//   2939658939248907784ull -> 2199557172111877114ull
//   18082735004372283363ull -> 11923209062534746467ull
//   2939658939248907784ull -> 2199557172111877114ull
//   18082735004372283363ull -> 11923209062534746467ull
//   18082735004372283363ull -> 11923209062534746467ull
//   17267207790075143748ull -> 7544642359910818577ull
//   18082735004372283363ull -> 11923209062534746467ull
// expectation corrected: state hashes only, as in k_batch
// expectation corrected (k_refused, 7 of 7 values), for the reason given at k_batch.
constexpr std::uint64_t k_refused[] = {
    13107573750900112149ull,
    11013954108396364444ull,
    13107573750900112149ull,
    11013954108396364444ull,
    11013954108396364444ull,
    3167744074002690982ull,
    11013954108396364444ull,
};
// P1_PINNED_DATA_END

struct Pinned {
    const std::uint64_t* reads;
    std::size_t len;
};

const Pinned kPinned[] = {
    {k_batch, std::size(k_batch)},
    {k_kernel_recorded, std::size(k_kernel_recorded)},
    {k_aborted, std::size(k_aborted)},
    {k_stream, std::size(k_stream)},
    {k_reused, std::size(k_reused)},
    {k_refused, std::size(k_refused)},
};

std::size_t distinct(const Pinned& pinned) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < pinned.len; ++i) {
        bool seen = false;
        for (std::size_t j = 0; j < i; ++j) seen = seen || pinned.reads[j] == pinned.reads[i];
        if (!seen) ++count;
    }
    return count;
}

// Report every differing read so a broker mismatch cannot hide a later continuation change.
void same_reads(const char* scenario, int leg, const std::vector<std::uint64_t>& got,
                const std::uint64_t* want, std::size_t want_len) {
    CHECK(got.size() == want_len);
    for (std::size_t i = 0; i < got.size() && i < want_len; ++i) {
        if (got[i] != want[i]) {
            std::fprintf(stderr, "%s run %d read[%zu]: observed %llu, want %llu\n", scenario,
                         leg, i, static_cast<unsigned long long>(got[i]),
                         static_cast<unsigned long long>(want[i]));
            CHECK(got[i] == want[i]);
        }
    }
}
#endif

} // namespace

int main() {
#ifdef PINEFORGE_P1_HARVEST
    for (const auto& scenario : kScenarios) emit(scenario.name, scenario.run());
    return 0;
#else
    for (std::size_t s = 0; s < std::size(kScenarios); ++s) {
        const auto& scenario = kScenarios[s];
        for (int leg = 1; leg <= 2; ++leg)
            same_reads(scenario.name, leg, scenario.run(), kPinned[s].reads, kPinned[s].len);
    }
    // The pins are non-trivial: each scenario reads at least three values.
    for (const auto& pinned : kPinned) CHECK(distinct(pinned) >= 3);
    late_readers();
    both_folds();
    if (failures == 0)
        std::printf("test_native_continuation_view: %d checks, 0 failures\n", checks);
    return failures == 0 ? 0 : 1;
#endif
}
