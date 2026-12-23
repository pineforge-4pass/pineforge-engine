// The kernel asks which hooks a host has, and works for no hook that is missing.
//
// NativeExecutionConsumer::listens answers whether a call of a hook would run
// a version of the host's own, or only the one of NativeStrategyHost. Four
// witnesses:
//
//   1. The answer is exact for every hook: a host with its calculation alone,
//      one class for each hook, a hook that comes from a class between, one
//      that calls the base's version, a host that is the second base of its
//      class or a virtual one, a host that asks for its attempts with their
//      closing rows, a hook declared absent, and a C host's table.
//   2. A host without the optional hooks and one that has them all, empty,
//      give the same run, value for value. So do two of which only one hears
//      of its fills, or of the end of a print: each hook that is there finds
//      the same run, and what it sends trades the same.
//   3. What only the missing hook would read is not made. No call at an
//      opening, no settlement preview, and behind a fill no copy of it and no
//      frame, at 10,000 bars and at 40,000.
//   4. A host that has put a foreign lot into its list ends its run when a close
//      comes to that lot. Nothing is booked by then, whether the host is asked
//      about its fills or not.
//
// Source-free: this TU runs in the kernel-only profile.
#include "native_run_outcome_compare.hpp"

#include "../src/engine_internal.hpp"
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_c_api.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

using namespace pineforge;

namespace {
using k3_book::BookConfig;
using k3_book::Path;
using outcome_compare::Tally;
using Hook = NativeExecutionConsumer::HostHook;
namespace no = pineforge::native_order;

Tally tally;
#define CHECK(condition) OUTCOME_CHECK(tally, condition)

constexpr Hook kHooks[] = {
    Hook::RunBegin, Hook::Input, Hook::Tick, Hook::TimeframeBar, Hook::BarOpen,
    Hook::Recalculate, Hook::SubBar, Hook::Applied, Hook::PrintEnd, Hook::Terms,
    Hook::Precommit, Hook::MarginCall, Hook::AnchoredLevel, Hook::Halt,
};

constexpr unsigned bit(Hook hook) { return 1U << static_cast<unsigned>(hook); }

unsigned hooks_of(const NativeStrategyHost& host) {
    unsigned answer = 0;
    for (const Hook hook : kHooks) {
        if (NativeExecutionConsumer::bound(host).listens(host, hook)) answer |= bit(hook);
    }
    return answer;
}

void expect(const NativeStrategyHost& host, unsigned hooks, const char* what) {
    const unsigned answer = hooks_of(host);
    CHECK(answer == hooks);
    if (answer != hooks) std::fprintf(stderr, "  %s: %#x, not %#x\n", what, answer, hooks);
}

// ---------------------------------------------------------------------------
// 1. The answer.
// ---------------------------------------------------------------------------

// Its calculation alone. Each hook below counts, so that no linker can fold
// it with the empty one of the base.
struct Quiet : NativeStrategyHost {
    mutable long calls = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};
struct HasRunBegin : Quiet {
    void on_native_run_begin() override { ++calls; }
};
struct HasInput : Quiet {
    void on_native_input(const Bar&, const NativeInputContext&) override { ++calls; }
};
struct HasTick : Quiet {
    void on_native_tick(const Bar&, const NativeTickContext&) override { ++calls; }
};
struct HasTimeframeBar : Quiet {
    void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext&) override { ++calls; }
};
struct HasBarOpen : Quiet {
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override { ++calls; }
};
struct HasRecalculate : Quiet {
    void on_native_recalculate(const Bar&, const NativeDecisionContext&, NativeCalculationReason,
                               const no::ExecutionAppliedEvent*) override { ++calls; }
};
struct HasSubBar : Quiet {
    void on_native_sub_bar(const Bar&, const NativeDecisionContext&) override { ++calls; }
};
struct HasApplied : Quiet {
    void on_native_applied(const no::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override { ++calls; }
};
struct HasPrintEnd : Quiet {
    void on_native_print_end(const NativeDecisionContext&) override { ++calls; }
};
struct HasTerms : Quiet {
    no::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        ++calls;
        return NativeStrategyHost::resolve_execution_terms(facts);
    }
};
struct HasPrecommit : Quiet {
    NativePrecommitVerdict validate_execution_precommit(
            const NativePrecommitView&) const override {
        ++calls;
        return NativePrecommitVerdict::Admit;
    }
};
struct HasMarginCall : Quiet {
    void on_native_margin_call(const no::MarginCallEvent&) override { ++calls; }
};
struct HasAnchoredLevel : Quiet {
    std::optional<double> resolve_anchored_level(const NativeAnchoredLevelView&) const override {
        ++calls;
        return std::nullopt;
    }
};
struct HasHalt : Quiet {
    void observe_native_halt(double, double) override { ++calls; }
};

struct Below final : HasBarOpen {
    void on_native_tick(const Bar&, const NativeTickContext&) override { ++calls; }
};
struct CallsTheBase final : Quiet {
    void on_native_bar_open(const Bar& bar, const NativeDecisionContext& at) override {
        NativeStrategyHost::on_native_bar_open(bar, at);
        ++calls;
    }
};
struct Beside {
    virtual ~Beside() = default;
    virtual long beside() const { return words[1]; }
    long words[3] = {};
};
struct SecondBase final : Beside, HasBarOpen {
    void on_native_applied(const no::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override { ++calls; }
};
struct VirtualBase final : Beside, virtual HasBarOpen {
    void on_native_applied(const no::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override { ++calls; }
};
struct AsksForRows final : Quiet, NativePrecommitRows {
    NativePrecommitVerdict validate_precommit_rows(const NativePrecommitView&, const double*,
                                                   std::size_t) const override {
        return NativePrecommitVerdict::Admit;
    }
};

void classes_name_their_hooks() {
    expect(Quiet{}, 0, "the calculation alone");
    expect(HasRunBegin{}, bit(Hook::RunBegin), "run begin");
    expect(HasInput{}, bit(Hook::Input), "input");
    expect(HasTick{}, bit(Hook::Tick), "tick");
    expect(HasTimeframeBar{}, bit(Hook::TimeframeBar), "timeframe bar");
    expect(HasBarOpen{}, bit(Hook::BarOpen), "bar open");
    expect(HasRecalculate{}, bit(Hook::Recalculate), "recalculate");
    expect(HasSubBar{}, bit(Hook::SubBar), "sub-bar");
    expect(HasApplied{}, bit(Hook::Applied), "applied");
    expect(HasPrintEnd{}, bit(Hook::PrintEnd), "print end");
    expect(HasTerms{}, bit(Hook::Terms), "terms");
    expect(HasPrecommit{}, bit(Hook::Precommit), "precommit");
    expect(HasMarginCall{}, bit(Hook::MarginCall), "margin call");
    expect(HasAnchoredLevel{}, bit(Hook::AnchoredLevel), "anchored level");
    expect(HasHalt{}, bit(Hook::Halt), "halt");

    expect(Below{}, bit(Hook::BarOpen) | bit(Hook::Tick), "a class between");
    expect(CallsTheBase{}, bit(Hook::BarOpen), "a hook that calls the base's");
    expect(SecondBase{}, bit(Hook::BarOpen) | bit(Hook::Applied), "the second base");
    expect(VirtualBase{}, bit(Hook::BarOpen) | bit(Hook::Applied), "a virtual base");
    expect(AsksForRows{}, bit(Hook::Precommit), "attempts with their rows");
}

// A declaration takes a hook away and gives it back. It makes none.
void declarations_only_take_away() {
    HasBarOpen opening;
    opening.declare_native_bar_open_hook(false);
    expect(opening, 0, "bar open declared absent");
    opening.declare_native_bar_open_hook(true);
    expect(opening, bit(Hook::BarOpen), "bar open declared again");
    HasPrecommit admission;
    admission.declare_native_precommit_hook(false);
    expect(admission, 0, "precommit declared absent");
    Quiet quiet;
    quiet.declare_native_bar_open_hook(true);
    quiet.declare_native_precommit_hook(true);
    expect(quiet, 0, "declared, but not there");
}

template <class... Args>
int answer(Args...) { return 0; }

void expect_table(const pf_native_callbacks_v1& table, unsigned hooks, const char* what) {
    pf_strategy_t handle = strategy_native_host_create_v1(&table);
    CHECK(handle != nullptr);
    if (!handle) return;
    const auto* host = dynamic_cast<NativeStrategyHost*>(static_cast<BacktestEngine*>(handle));
    CHECK(host != nullptr);
    if (host) expect(*host, hooks, what);
    strategy_native_host_free(handle);
}

void tables_name_their_hooks() {
    pf_native_callbacks_v1 bare{};
    bare.struct_size = static_cast<std::uint32_t>(sizeof(bare));
    bare.version = PF_NATIVE_API_VERSION;
    bare.on_bar = &answer;
    expect_table(bare, 0, "on_bar");
    auto table = bare;
    table.on_run_begin = &answer;
    expect_table(table, bit(Hook::RunBegin), "on_run_begin");
    table = bare;
    table.on_input = &answer;
    expect_table(table, bit(Hook::Input), "on_input");
    table = bare;
    table.on_tick = &answer;
    expect_table(table, bit(Hook::Tick), "on_tick");
    table = bare;
    table.on_timeframe_bar = &answer;
    expect_table(table, bit(Hook::TimeframeBar), "on_timeframe_bar");
    table = bare;
    table.on_bar_open = &answer;
    expect_table(table, bit(Hook::BarOpen), "on_bar_open");
    table = bare;
    table.on_recalculate = &answer;
    expect_table(table, bit(Hook::Recalculate), "on_recalculate");
    table = bare;
    table.on_sub_bar = &answer;
    expect_table(table, bit(Hook::SubBar), "on_sub_bar");
    table = bare;
    table.on_applied = &answer;
    expect_table(table, bit(Hook::Applied), "on_applied");
    table = bare;
    table.on_execution_terms = &answer;
    expect_table(table, bit(Hook::Terms), "on_execution_terms");
    table = bare;
    table.on_close_units = &answer;
    expect_table(table, bit(Hook::Terms), "on_close_units");
    table = bare;
    table.on_precommit = &answer;
    expect_table(table, bit(Hook::Precommit), "on_precommit");
    table = bare;
    table.on_margin_call = &answer;
    expect_table(table, bit(Hook::MarginCall), "on_margin_call");
    table = bare;
    table.on_anchored_level = &answer;
    expect_table(table, bit(Hook::AnchoredLevel), "on_anchored_level");
}

// ---------------------------------------------------------------------------
// 2. The same run.
// ---------------------------------------------------------------------------

// The hooks the book's host leaves out, each as the base has it.
class EveryHook final : public k3_book::BookHost {
public:
    using BookHost::BookHost;
    long openings = 0;
    mutable long attempts = 0;
    void on_native_input(const Bar&, const NativeInputContext&) override {}
    void on_native_tick(const Bar&, const NativeTickContext&) override {}
    void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext&) override {}
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override { ++openings; }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& at,
                               NativeCalculationReason,
                               const no::ExecutionAppliedEvent*) override {
        on_native_bar(bar, at);
    }
    void on_native_sub_bar(const Bar&, const NativeDecisionContext&) override {}
    void on_native_print_end(const NativeDecisionContext&) override {}
    NativePrecommitVerdict validate_execution_precommit(
            const NativePrecommitView&) const override {
        ++attempts;
        return NativePrecommitVerdict::Admit;
    }
    void on_native_margin_call(const no::MarginCallEvent&) override {}
    std::optional<double> resolve_anchored_level(const NativeAnchoredLevelView&) const override {
        return std::nullopt;
    }
};

void missing_hooks_change_no_value() {
    int runs = 0;
    long attempts = 0;
    std::uint64_t seed = 95001;
    const auto recorded = [](NativeRunSpec& spec) {
        spec.report_policy = NativeReportPolicy::KernelRecorded;
    };
    for (const int live : {1, 10, 40}) {
        for (const Path path : {Path::None, Path::Synthesized, Path::Lower}) {
            for (const bool on_fills : {false, true}) {
                BookConfig config;
                config.seed = seed++;
                config.live = live;
                config.bars = 60;
                config.path = path;
                config.calc_on_fills = on_fills;
                k3_book::BookHost without(config);
                EveryHook with(config);
                const unsigned few = hooks_of(without), all = hooks_of(with);
                const auto a = outcome_compare::run_book(without, config, recorded);
                const auto b = outcome_compare::run_book(with, config, recorded);
                if (!outcome_compare::same(tally, a, b)) outcome_compare::describe(config, "hooks");
                // A run looks at the hooks once, and the answer is the one from before it.
                CHECK(hooks_of(without) == few && hooks_of(with) == all && few != all);
                CHECK(a.applied > 0);
                CHECK(NativeExecutionConsumer::bound(without).opening_calls() == 0);
                CHECK(NativeExecutionConsumer::bound(with).opening_calls() == 60);
                CHECK(with.openings == 60);
                attempts += with.attempts;
                ++runs;
            }
        }
    }
    CHECK(attempts > 0);
    std::printf("the same run with and without the hooks: %d configurations, %ld attempts shown\n",
                runs, attempts);
}

// The book's host, which also sends market orders of its own. The first of two
// trades at once, the second at the next opening. It sends them from its
// calculation, and from the two hooks if they are to answer. If it isn't to
// answer for the terms, it gives back those that a fill has without the hook.
class Answering final : public k3_book::BookHost {
public:
    Answering(const BookConfig& config, bool to_fills, bool to_ends, bool to_terms)
        : BookHost(config), to_fills_(to_fills), to_ends_(to_ends), to_terms_(to_terms) {}
    std::uint64_t fills = 0, ends = 0; // calls of the two hooks
    // Questions for the terms of an order that names its units.
    mutable std::uint64_t plain = 0;
    NativeExecutionConsumer::FillWork behind() const {
        return NativeExecutionConsumer::bound(*this).fill_work();
    }

    no::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        if (to_terms_) return BookHost::resolve_execution_terms(facts);
        const auto& intent = facts.definition->request.intent;
        const auto* close = std::get_if<no::Reduce>(&intent);
        if (!std::holds_alternative<no::HostSized>(intent)
            && !(close && std::holds_alternative<no::ScopeFraction>(close->size))) ++plain;
        return NativeStrategyHost::resolve_execution_terms(facts);
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext& at) override {
        BookHost::on_native_bar(bar, at);
        if (++bars_ % 4 == 0) send();
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext& at) override {
        ++fills;
        if (!to_fills_) return;
        BookHost::on_native_applied(fill, at);
        if (fills % 5 == 0) send();
    }
    void on_native_print_end(const NativeDecisionContext& at) override {
        ++ends;
        if (!to_ends_) return;
        outcome.trace.push_back(at.coordinate.ordinal);
        outcome.trace.push_back(native_continuation_hash());
        if (ends % 3 == 0) send();
    }

private:
    void send() {
        ++sent_;
        const auto order = submit_market({no::Transact{sent_ % 3 ? 1.0 : -1.0}, "own", ""});
        if (sent_ % 2 && order.handle)
            (void)execute_current({*order.handle, NativeCurrentPriceRule::AsPresented});
    }

    bool to_fills_, to_ends_, to_terms_;
    int bars_ = 0, sent_ = 0;
};

// One of the hooks or two of them are missing in the first run, and empty in
// the second. Each call of an empty hook behind a fill is a frame that the
// first run has not. A run that calculates on its fills makes the frame of a
// fill for that. Without the terms hook an order that names its units fills
// as it is, and only the others have their terms worked out.
void missing_fill_hooks_change_no_value() {
    struct Case { bool to_fills, to_ends, to_terms; const char* what; };
    std::uint64_t seed = 95101;
    for (const Case& hears : {Case{false, false, true, "no notice"}, Case{false, true, true, "no fill"},
                              Case{true, false, true, "no print end"}, Case{true, true, false, "no terms"}}) {
        for (const int live : {1, 10}) {
            for (const Path path : {Path::None, Path::Synthesized, Path::Lower}) {
                for (const bool on_fills : {false, true}) {
                    BookConfig config;
                    config.seed = seed++;
                    config.live = live;
                    config.bars = 60;
                    config.path = path;
                    config.calc_on_fills = on_fills;
                    Answering without(config, hears.to_fills, hears.to_ends, hears.to_terms);
                    Answering with(config, hears.to_fills, hears.to_ends, hears.to_terms);
                    auto& kernel = NativeExecutionConsumer::bound(without);
                    if (!hears.to_fills) kernel.declare_hook(Hook::Applied, false);
                    if (!hears.to_ends) kernel.declare_hook(Hook::PrintEnd, false);
                    if (!hears.to_terms) kernel.declare_hook(Hook::Terms, false);
                    const auto a = outcome_compare::run_book(without, config, outcome_compare::as_is);
                    const auto b = outcome_compare::run_book(with, config, outcome_compare::as_is);
                    if (!outcome_compare::same(tally, a, b)) outcome_compare::describe(config, hears.what);
                    CHECK(a.trades > 0 && with.fills > 0 && with.ends > 0);
                    const auto spared = (hears.to_fills || on_fills ? 0 : with.fills)
                        + (hears.to_ends ? 0 : with.ends);
                    CHECK(without.behind().frames + spared == with.behind().frames);
                    CHECK(without.plain == 0 && (with.plain > 0) == !hears.to_terms);
                    CHECK(without.behind().terms + with.plain == with.behind().terms);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 3. The work that falls away.
// ---------------------------------------------------------------------------

// Buys one unit on every tenth bar, starting with the fifth, and closes it
// five bars later. Each order fills at the next opening.
struct Trader : NativeStrategyHost {
    long bars = 0;
    std::uint64_t calls = 0; // of the hooks behind a fill
    no::OrderIntent closing = no::Flatten{};
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (++bars % 5 != 0) return;
        no::Request request;
        if (bars % 10 != 0) request.intent = no::Transact{1.0};
        else request.intent = closing;
        request.label = "t";
        // Not submit_market: it refuses a share, whose units are known only at the fill.
        (void)submit(request);
    }
};
struct WatchingTrader final : Trader {
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {}
    NativePrecommitVerdict validate_execution_precommit(
            const NativePrecommitView&) const override {
        return NativePrecommitVerdict::Admit;
    }
};
struct HearsFills : Trader {
    void on_native_applied(const no::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override { ++calls; }
};
struct HearsEnds final : Trader {
    void on_native_print_end(const NativeDecisionContext&) override { ++calls; }
};
struct HearsBoth final : HearsFills {
    void on_native_print_end(const NativeDecisionContext&) override { ++calls; }
};
struct AnswersTerms final : Trader {
    no::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        return NativeStrategyHost::resolve_execution_terms(facts);
    }
};
// Closes the whole of what the book holds as a share of it.
struct ClosesShares final : Trader {
    ClosesShares() { closing = no::Reduce{no::ScopeFraction{1.0}}; }
};

struct Work {
    std::uint64_t openings = 0;
    std::uint64_t previews = 0;
    std::uint64_t calls = 0;
    std::uint64_t copies = 0;
    std::uint64_t frames = 0;
    std::uint64_t terms = 0;
    std::uint64_t state = 0;
    int trades = 0;
};

template <class Host>
Work work_of(int bars) {
    BookConfig config;
    config.bars = bars;
    const k3_book::Tape tape = k3_book::make_tape(config);
    Host host;
    Work work;
    CHECK(host.configure_native(k3_book::make_spec(config, tape)).status
          == NativeSetupStatus::Applied);
    internal::count_settlement_paths(true);
    host.run(tape.bars.data(), static_cast<int>(tape.bars.size()));
    const auto counts = internal::settlement_path_counts();
    internal::count_settlement_paths(false);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    const int preview = static_cast<int>(internal::SettlementEntry::Preview);
    work.openings = NativeExecutionConsumer::bound(host).opening_calls();
    work.previews = counts.fused[preview] + counts.staged[preview];
    work.calls = host.calls;
    const auto behind = NativeExecutionConsumer::bound(host).fill_work();
    work.copies = behind.copies;
    work.frames = behind.frames;
    work.terms = behind.terms;
    work.state = host.broker_state_hash();
    work.trades = host.trade_count();
    return work;
}

void missing_hooks_cost_nothing() {
    for (const int bars : {10000, 40000}) {
        const Work without = work_of<Trader>(bars);
        const Work with = work_of<WatchingTrader>(bars);
        // One order every five bars. The one sent on the last bar never fills.
        const int fills = bars / 5 - 1;
        CHECK(without.trades == fills / 2);
        CHECK(with.trades == fills / 2);
        CHECK(without.openings == 0);
        CHECK(without.previews == 0);
        CHECK(with.openings == static_cast<std::uint64_t>(bars));
        CHECK(with.previews == static_cast<std::uint64_t>(fills));
        std::printf("%d bars: %llu opening calls and %llu previews without the hooks, "
                    "%llu and %llu with them\n", bars,
                    static_cast<unsigned long long>(without.openings),
                    static_cast<unsigned long long>(without.previews),
                    static_cast<unsigned long long>(with.openings),
                    static_cast<unsigned long long>(with.previews));

        // Each order fills alone at its price, so there are as many ends as fills.
        const auto around = [&](const Work& work, std::uint64_t copies, std::uint64_t frames,
                                std::uint64_t terms, const char* who) {
            CHECK(work.copies == copies);
            CHECK(work.frames == frames);
            CHECK(work.calls == frames);
            CHECK(work.terms == terms);
            CHECK(work.trades == without.trades);
            std::printf("  %s: %llu copies, %llu frames and %llu times terms for %d fills\n", who,
                        static_cast<unsigned long long>(work.copies),
                        static_cast<unsigned long long>(work.frames),
                        static_cast<unsigned long long>(work.terms), fills);
        };
        const auto each = static_cast<std::uint64_t>(fills);
        const Work fills_heard = work_of<HearsFills>(bars), ends_heard = work_of<HearsEnds>(bars),
                   both_heard = work_of<HearsBoth>(bars), terms_given = work_of<AnswersTerms>(bars);
        around(without, 0, 0, 0, "hears nothing");
        around(fills_heard, each, each, 0, "hears its fills");
        around(ends_heard, 0, each, 0, "hears the ends");
        around(both_heard, each, 2 * each, 0, "hears both");
        around(terms_given, 0, 0, each, "answers for the terms");
        for (const Work& work : {fills_heard, ends_heard, both_heard, terms_given})
            CHECK(work.state == without.state);
        // The book gives such a close its size. The orders around it name theirs.
        around(work_of<ClosesShares>(bars), 0, 0, each / 2, "closes shares");
    }
}

// ---------------------------------------------------------------------------
// 4. A broken book.
// ---------------------------------------------------------------------------

// Gives its lot another number once the order that is to close it has been sent.
struct Forger : Trader {
    void on_native_bar(const Bar& bar, const NativeDecisionContext& at) override {
        Trader::on_native_bar(bar, at);
        if (bars == 10) ++pyramid_entries_.front().entry_incarnation;
    }
};
struct WatchingForger final : Forger {
    NativePrecommitVerdict validate_execution_precommit(
            const NativePrecommitView&) const override {
        return NativePrecommitVerdict::Admit;
    }
};

template <class Host>
void a_foreign_lot_is_not_traded() {
    BookConfig config;
    config.bars = 20;
    const k3_book::Tape tape = k3_book::make_tape(config);
    Host host;
    CHECK(host.configure_native(k3_book::make_spec(config, tape)).status
          == NativeSetupStatus::Applied);
    host.run(tape.bars.data(), static_cast<int>(tape.bars.size()));
    CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(host.last_error().find("native settlement inspection failed") != std::string::npos);
    CHECK(host.bars == 10 && host.trade_count() == 0);
    const auto* book = NativeExecutionConsumer::bound(host).order_state();
    CHECK(book && book->lots.size() == 1 && book->lots.front().steps > 0);
}

}  // namespace

int main() {
    classes_name_their_hooks();
    declarations_only_take_away();
    tables_name_their_hooks();
    missing_hooks_change_no_value();
    missing_fill_hooks_change_no_value();
    missing_hooks_cost_nothing();
    a_foreign_lot_is_not_traded<Forger>();
    a_foreign_lot_is_not_traded<WatchingForger>();
    if (tally.failures != 0) {
        std::fprintf(stderr, "test_native_host_hooks: %d failure(s) in %ld checks\n",
                     tally.failures, tally.checks);
        return 1;
    }
    std::printf("test_native_host_hooks: ok (%ld checks)\n", tally.checks);
    return 0;
}
