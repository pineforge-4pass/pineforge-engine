// R5 lane PERF-L1: the per-point checks and frames against the code they
// replaced.
//
// Three spellings change and nothing they compute may move:
//   1. check_abort and check_abort_or_projection answer a boundary that
//      passes inline, and latch the failure out of line (latch_abort,
//      latch_projection_mismatch). Every boundary a cooperative abort can be
//      caught at -- before and after each input, after each callback kind --
//      must fail with the same NativeFailure and error text. A host requests
//      the abort at the n-th call of each hook, under both reporting modes
//      (Error, Quiet), and the outcome (lifecycle, failure code, operation,
//      ordinal, context kind, error text, trades, continuation) is pinned:
//      harvested at the lane's base (f71cd820, built with -DPF_L1_HARVEST,
//      run with PF_POINT_CHECKS_DUMP=1). Where a projected-field write is
//      caught is pinned hook by hook by tests/test_native_projection_witness.
//   2. margin_sizing_price walks the modeled waypoints without local arrays.
//      It is compared exhaustively with the pre-lane array formula, restated
//      verbatim below: every phase, both sides, both leg orders, fallbacks
//      and waypoint prices drawn from finite, zero, negative, infinite and NaN
//      values, and random bars.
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
inline namespace engine_script_run_v22 {

struct NativeExecutionConsumerProbe {
    static void set_margin_path(NativeExecutionConsumer& c, const Bar& bar, bool high_first,
                                bool has_path) {
        c.margin_path_bar_ = bar;
        c.margin_path_high_first_ = high_first;
        c.has_margin_path_ = has_path;
    }
    static double sizing(const NativeExecutionConsumer& c, bool short_side, NativePathPhase phase,
                         double fallback) {
        return c.margin_sizing_price(short_side, phase, fallback);
    }
    // The native contract as an array walk: the worst positive price from the cursor on.
    // The cursor's own price stands if none is positive or the phase has no waypoint.
    static double reference_sizing(const NativeExecutionConsumer& c, bool short_side,
                                   NativePathPhase phase, double fallback) {
        if (!c.has_margin_path_) return fallback;
        const NativePathPhase order[4] = {
            NativePathPhase::Open,
            c.margin_path_high_first_ ? NativePathPhase::High : NativePathPhase::Low,
            c.margin_path_high_first_ ? NativePathPhase::Low : NativePathPhase::High,
            NativePathPhase::Close,
        };
        const double prices[4] = {
            c.margin_path_bar_.open,
            c.margin_path_high_first_ ? c.margin_path_bar_.high : c.margin_path_bar_.low,
            c.margin_path_high_first_ ? c.margin_path_bar_.low : c.margin_path_bar_.high,
            c.margin_path_bar_.close,
        };
        int current = -1;
        for (int index = 0; index < 4; ++index) {
            if (order[index] == phase) {
                current = index;
                break;
            }
        }
        if (current < 0) return fallback;
        double adverse = fallback;
        bool found = false;
        for (int index = current; index < 4; ++index) {
            const double price = index == current ? fallback : prices[index];
            if (!std::isfinite(price) || !(price > 0.0)) continue;
            if (!found || (short_side ? price > adverse : price < adverse)) {
                adverse = price;
                found = true;
            }
        }
        return adverse;
    }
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

}  // inline namespace engine_script_run_v22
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

struct AbortHost final : NativeStrategyHost {
    Hook target = HookCount;
    int trigger = 0;
    int calls[HookCount] = {};
    int closes = 0;

    void poke(Hook hook) {
        if (++calls[hook] == trigger && hook == target) request_abort();
    }
    void on_native_input(const Bar&, const NativeInputContext&) override { poke(Input); }
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override { poke(BarOpen); }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason why,
                               const no::ExecutionAppliedEvent* cause) override {
        poke(Recalculate);
        NativeStrategyHost::on_native_recalculate(bar, ctx, why, cause);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        poke(Bar_);
        const int index = closes++;
        if (index % 2 == 0) (void)submit({no::Transact{1.0}, "l", ""});
        else (void)submit({no::Flatten{}, "x", ""});
    }
    void on_native_applied(const no::ExecutionAppliedEvent&,
                           const NativeDecisionContext&) override {
        poke(Applied);
    }
    void on_native_tick(const Bar&, const NativeTickContext&) override {
        poke(Tick);
        if (calls[Tick] % 3 == 1) (void)submit({no::Transact{1.0}, "t", ""});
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

// Every value a caught abort leaves behind, folded.
std::uint64_t abort_outcome(Run run, bool silent, Hook hook, int trigger) {
    AbortHost host;
    host.target = hook;
    host.trigger = trigger;
    Fnv f;
    if (host.configure_native(abort_spec(run, silent)).status != NativeSetupStatus::Applied)
        return 0;
    const auto bars = abort_bars(8);
    bool accepted = true;
    switch (run) {
    case Run::Batch:
    case Run::Fills:
        host.run(bars.data(), static_cast<int>(bars.size()));
        break;
    case Run::Stream:
        if (host.stream_begin(bars.data(), 3, "1", "1")) {
            for (int i = 3; i < 8 && accepted; ++i) accepted = host.stream_push_bar(bars[i]);
            (void)host.stream_end(false);
        }
        break;
    case Run::Ticks:
        if (host.stream_begin(bars.data(), 2, "1", "1")) {
            std::uint64_t sequence = 0;
            for (int k = 0; k < 10 && accepted; ++k) {
                accepted = host.stream_push_tick(
                    TradeTick{kT0 + 2 * kMinute + k * 20000, ++sequence, 101.0 + 0.1 * k, 1.0});
            }
            (void)host.stream_end(true);
        }
        break;
    case Run::Count:
        break;
    }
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

struct AbortPin {
    const char* name;
    std::uint64_t outcome;
};

// Harvested at f71cd820 (the lane's base): -DPF_L1_HARVEST, PF_POINT_CHECKS_DUMP=1.
// expectation corrected (96 values), because v19 folds the continuation over live state word-wise (native-consumer/v9) and each outcome folds native_continuation_hash() -- with that one read masked every outcome (lifecycle, failure code, operation, ordinal, discriminator, context kind, acceptance, error text, trade count, hook counts) is identical on 6976a808 and here; re-harvested the same way on INT19's tree; V19-A's tip (6211dc94) gives the same rows:
//   batch/error/on_native_input#1: outcome 1756094627297721218ULL -> 6393539083915214569ULL
//   batch/error/on_native_input#3: outcome 11369826695567426895ULL -> 12506965903089361792ULL
//   batch/error/on_native_bar_open#1: outcome 1756094627297721218ULL -> 6393539083915214569ULL
//   batch/error/on_native_bar_open#3: outcome 11369826695567426895ULL -> 12506965903089361792ULL
//   batch/error/on_native_bar#1: outcome 11856778920235710666ULL -> 2421246306453684171ULL
//   batch/error/on_native_bar#3: outcome 13682263432178950015ULL -> 1057123432612222053ULL
//   batch/error/on_native_recalculate#1: outcome 11856778920235710666ULL -> 2421246306453684171ULL
//   batch/error/on_native_recalculate#3: outcome 13682263432178950015ULL -> 1057123432612222053ULL
//   batch/error/on_native_applied#1: outcome 3755823117091528113ULL -> 5339722451315730454ULL
//   batch/error/on_native_applied#3: outcome 3748145109051711506ULL -> 1462432089140135432ULL
//   batch/error/on_native_tick#1: outcome 9490533002201463192ULL -> 14678299568377943283ULL
//   batch/error/on_native_tick#3: outcome 9490533002201463192ULL -> 14678299568377943283ULL
//   batch/quiet/on_native_input#1: outcome 7445641636614247716ULL -> 17464479845175602237ULL
//   batch/quiet/on_native_input#3: outcome 11765673491801525143ULL -> 2814996419086419291ULL
//   batch/quiet/on_native_bar_open#1: outcome 7445641636614247716ULL -> 17464479845175602237ULL
//   batch/quiet/on_native_bar_open#3: outcome 11765673491801525143ULL -> 2814996419086419291ULL
//   batch/quiet/on_native_bar#1: outcome 2499690141214795442ULL -> 8097870827278573096ULL
//   batch/quiet/on_native_bar#3: outcome 1699454288256336028ULL -> 8283080006278880170ULL
//   batch/quiet/on_native_recalculate#1: outcome 2499690141214795442ULL -> 8097870827278573096ULL
//   batch/quiet/on_native_recalculate#3: outcome 1699454288256336028ULL -> 8283080006278880170ULL
//   batch/quiet/on_native_applied#1: outcome 15528389346274352663ULL -> 7077975767914576205ULL
//   batch/quiet/on_native_applied#3: outcome 11565094891479924078ULL -> 18015243225726523608ULL
//   batch/quiet/on_native_tick#1: outcome 14776523166362922754ULL -> 18134814941465191729ULL
//   batch/quiet/on_native_tick#3: outcome 14776523166362922754ULL -> 18134814941465191729ULL
//   fills/error/on_native_input#1: outcome 118487784913891337ULL -> 17367621735129790840ULL
//   fills/error/on_native_input#3: outcome 10137690147833345466ULL -> 6438362476430832568ULL
//   fills/error/on_native_bar_open#1: outcome 118487784913891337ULL -> 17367621735129790840ULL
//   fills/error/on_native_bar_open#3: outcome 10137690147833345466ULL -> 6438362476430832568ULL
//   fills/error/on_native_bar#1: outcome 1495795819466735193ULL -> 8524839639049974501ULL
//   fills/error/on_native_bar#3: outcome 3287078954014157192ULL -> 1218036926535466279ULL
//   fills/error/on_native_recalculate#1: outcome 1495795819466735193ULL -> 8524839639049974501ULL
//   fills/error/on_native_recalculate#3: outcome 3287078954014157192ULL -> 1218036926535466279ULL
//   fills/error/on_native_applied#1: outcome 13619160401413074268ULL -> 16321821413986659647ULL
//   fills/error/on_native_applied#3: outcome 3672600079008313916ULL -> 4158348421283583503ULL
//   fills/error/on_native_tick#1: outcome 15212882780062550854ULL -> 7005226954935592032ULL
//   fills/error/on_native_tick#3: outcome 15212882780062550854ULL -> 7005226954935592032ULL
//   fills/quiet/on_native_input#1: outcome 8607891012036161609ULL -> 12196372944623838614ULL
//   fills/quiet/on_native_input#3: outcome 18067290218334227015ULL -> 17546638886976472941ULL
//   fills/quiet/on_native_bar_open#1: outcome 8607891012036161609ULL -> 12196372944623838614ULL
//   fills/quiet/on_native_bar_open#3: outcome 18067290218334227015ULL -> 17546638886976472941ULL
//   fills/quiet/on_native_bar#1: outcome 15300703146662902309ULL -> 14651796593170546901ULL
//   fills/quiet/on_native_bar#3: outcome 11807124725506397264ULL -> 7653501279252472751ULL
//   fills/quiet/on_native_recalculate#1: outcome 15300703146662902309ULL -> 14651796593170546901ULL
//   fills/quiet/on_native_recalculate#3: outcome 11807124725506397264ULL -> 7653501279252472751ULL
//   fills/quiet/on_native_applied#1: outcome 134644673297929323ULL -> 11885385292447102941ULL
//   fills/quiet/on_native_applied#3: outcome 649033997403019299ULL -> 2766548411790701755ULL
//   fills/quiet/on_native_tick#1: outcome 15705536381643470312ULL -> 9309647628106394874ULL
//   fills/quiet/on_native_tick#3: outcome 15705536381643470312ULL -> 9309647628106394874ULL
//   stream/error/on_native_input#1: outcome 1756094627297721218ULL -> 6393539083915214569ULL
//   stream/error/on_native_input#3: outcome 11369826695567426895ULL -> 12506965903089361792ULL
//   stream/error/on_native_bar_open#1: outcome 1756094627297721218ULL -> 6393539083915214569ULL
//   stream/error/on_native_bar_open#3: outcome 11369826695567426895ULL -> 12506965903089361792ULL
//   stream/error/on_native_bar#1: outcome 11856778920235710666ULL -> 2421246306453684171ULL
//   stream/error/on_native_bar#3: outcome 13682263432178950015ULL -> 1057123432612222053ULL
//   stream/error/on_native_recalculate#1: outcome 11856778920235710666ULL -> 2421246306453684171ULL
//   stream/error/on_native_recalculate#3: outcome 13682263432178950015ULL -> 1057123432612222053ULL
//   stream/error/on_native_applied#1: outcome 3755823117091528113ULL -> 5339722451315730454ULL
//   stream/error/on_native_applied#3: outcome 9325307024482353376ULL -> 1519443849186252878ULL
//   stream/error/on_native_tick#1: outcome 5260220416353173450ULL -> 3038203095228297971ULL
//   stream/error/on_native_tick#3: outcome 5260220416353173450ULL -> 3038203095228297971ULL
//   stream/quiet/on_native_input#1: outcome 7445641636614247716ULL -> 17464479845175602237ULL
//   stream/quiet/on_native_input#3: outcome 11765673491801525143ULL -> 2814996419086419291ULL
//   stream/quiet/on_native_bar_open#1: outcome 7445641636614247716ULL -> 17464479845175602237ULL
//   stream/quiet/on_native_bar_open#3: outcome 11765673491801525143ULL -> 2814996419086419291ULL
//   stream/quiet/on_native_bar#1: outcome 2499690141214795442ULL -> 8097870827278573096ULL
//   stream/quiet/on_native_bar#3: outcome 1699454288256336028ULL -> 8283080006278880170ULL
//   stream/quiet/on_native_recalculate#1: outcome 2499690141214795442ULL -> 8097870827278573096ULL
//   stream/quiet/on_native_recalculate#3: outcome 1699454288256336028ULL -> 8283080006278880170ULL
//   stream/quiet/on_native_applied#1: outcome 15528389346274352663ULL -> 7077975767914576205ULL
//   stream/quiet/on_native_applied#3: outcome 6155098625071516347ULL -> 7687428441803015905ULL
//   stream/quiet/on_native_tick#1: outcome 3723743665420506340ULL -> 17056314215193477229ULL
//   stream/quiet/on_native_tick#3: outcome 3723743665420506340ULL -> 17056314215193477229ULL
//   ticks/error/on_native_input#1: outcome 1756094627297721218ULL -> 6393539083915214569ULL
//   ticks/error/on_native_input#3: outcome 14829410450328021149ULL -> 12695806500583197548ULL
//   ticks/error/on_native_bar_open#1: outcome 1756094627297721218ULL -> 6393539083915214569ULL
//   ticks/error/on_native_bar_open#3: outcome 14829410450328021149ULL -> 12695806500583197548ULL
//   ticks/error/on_native_bar#1: outcome 11856778920235710666ULL -> 2421246306453684171ULL
//   ticks/error/on_native_bar#3: outcome 18336705861861220719ULL -> 17972753170949413387ULL
//   ticks/error/on_native_recalculate#1: outcome 11856778920235710666ULL -> 2421246306453684171ULL
//   ticks/error/on_native_recalculate#3: outcome 18336705861861220719ULL -> 17972753170949413387ULL
//   ticks/error/on_native_applied#1: outcome 3755823117091528113ULL -> 5339722451315730454ULL
//   ticks/error/on_native_applied#3: outcome 7763277276465876675ULL -> 2877234677515189003ULL
//   ticks/error/on_native_tick#1: outcome 6007603818950591425ULL -> 755879435947172223ULL
//   ticks/error/on_native_tick#3: outcome 7701426453337871836ULL -> 3586158540922747583ULL
//   ticks/quiet/on_native_input#1: outcome 7445641636614247716ULL -> 17464479845175602237ULL
//   ticks/quiet/on_native_input#3: outcome 2214991549771150920ULL -> 16192858612202111790ULL
//   ticks/quiet/on_native_bar_open#1: outcome 7445641636614247716ULL -> 17464479845175602237ULL
//   ticks/quiet/on_native_bar_open#3: outcome 2214991549771150920ULL -> 16192858612202111790ULL
//   ticks/quiet/on_native_bar#1: outcome 2499690141214795442ULL -> 8097870827278573096ULL
//   ticks/quiet/on_native_bar#3: outcome 1758333363839272318ULL -> 2497908218272532287ULL
//   ticks/quiet/on_native_recalculate#1: outcome 2499690141214795442ULL -> 8097870827278573096ULL
//   ticks/quiet/on_native_recalculate#3: outcome 1758333363839272318ULL -> 2497908218272532287ULL
//   ticks/quiet/on_native_applied#1: outcome 15528389346274352663ULL -> 7077975767914576205ULL
//   ticks/quiet/on_native_applied#3: outcome 355827270336707373ULL -> 17168120311484485675ULL
//   ticks/quiet/on_native_tick#1: outcome 8520651042860323138ULL -> 17346655304003294423ULL
//   ticks/quiet/on_native_tick#3: outcome 10915210028839708168ULL -> 9104465125362721709ULL
// K-IDX (Option A) re-pins the v19 continuation witnesses once: the
// script-space coordinate and named input coordinate are now folded.
// expectation corrected (#1223, 96 values), because the consumer identity stepped to native-consumer/v10 and each outcome folds native_continuation_hash() -- with that one read masked, the 96 outcomes of this change and of its base are equal:
//   batch/error/on_native_input#1: outcome 3560323808188698715ULL -> 9473082325040601229ULL
//   batch/error/on_native_input#3: outcome 3242237994065292507ULL -> 18223872024832851546ULL
//   batch/error/on_native_bar_open#1: outcome 3560323808188698715ULL -> 9473082325040601229ULL
//   batch/error/on_native_bar_open#3: outcome 3242237994065292507ULL -> 18223872024832851546ULL
//   batch/error/on_native_bar#1: outcome 18274505253103044355ULL -> 4829326471355535304ULL
//   batch/error/on_native_bar#3: outcome 7128076562107178007ULL -> 13484935229784564686ULL
//   batch/error/on_native_recalculate#1: outcome 18274505253103044355ULL -> 4829326471355535304ULL
//   batch/error/on_native_recalculate#3: outcome 7128076562107178007ULL -> 13484935229784564686ULL
//   batch/error/on_native_applied#1: outcome 5962112538319194182ULL -> 12733307219515988535ULL
//   batch/error/on_native_applied#3: outcome 16761785072693880059ULL -> 4273899574993911506ULL
//   batch/error/on_native_tick#1: outcome 1064083451052185069ULL -> 12092032109202844509ULL
//   batch/error/on_native_tick#3: outcome 1064083451052185069ULL -> 12092032109202844509ULL
//   batch/quiet/on_native_input#1: outcome 15855411169808214460ULL -> 2254716550910021613ULL
//   batch/quiet/on_native_input#3: outcome 18330722405539334964ULL -> 6937967597449959219ULL
//   batch/quiet/on_native_bar_open#1: outcome 15855411169808214460ULL -> 2254716550910021613ULL
//   batch/quiet/on_native_bar_open#3: outcome 18330722405539334964ULL -> 6937967597449959219ULL
//   batch/quiet/on_native_bar#1: outcome 15244034026730534949ULL -> 8144777810829762698ULL
//   batch/quiet/on_native_bar#3: outcome 15522275516133939991ULL -> 15251866293946542890ULL
//   batch/quiet/on_native_recalculate#1: outcome 15244034026730534949ULL -> 8144777810829762698ULL
//   batch/quiet/on_native_recalculate#3: outcome 15522275516133939991ULL -> 15251866293946542890ULL
//   batch/quiet/on_native_applied#1: outcome 6325881143001360144ULL -> 8803518492462469211ULL
//   batch/quiet/on_native_applied#3: outcome 927968700415268790ULL -> 3307321598423640018ULL
//   batch/quiet/on_native_tick#1: outcome 12893583462929514494ULL -> 6049519621971328621ULL
//   batch/quiet/on_native_tick#3: outcome 12893583462929514494ULL -> 6049519621971328621ULL
//   fills/error/on_native_input#1: outcome 9374070082406354326ULL -> 2442663989778278687ULL
//   fills/error/on_native_input#3: outcome 16134613282448265837ULL -> 14457350106685828891ULL
//   fills/error/on_native_bar_open#1: outcome 9374070082406354326ULL -> 2442663989778278687ULL
//   fills/error/on_native_bar_open#3: outcome 16134613282448265837ULL -> 14457350106685828891ULL
//   fills/error/on_native_bar#1: outcome 9660291061496025695ULL -> 5961617200345023300ULL
//   fills/error/on_native_bar#3: outcome 3200898139300934636ULL -> 3416475028463275359ULL
//   fills/error/on_native_recalculate#1: outcome 9660291061496025695ULL -> 5961617200345023300ULL
//   fills/error/on_native_recalculate#3: outcome 3200898139300934636ULL -> 3416475028463275359ULL
//   fills/error/on_native_applied#1: outcome 1873181469488193620ULL -> 9543784261228651758ULL
//   fills/error/on_native_applied#3: outcome 18364593085729179025ULL -> 14053464347794754557ULL
//   fills/error/on_native_tick#1: outcome 11599053408032152495ULL -> 17058539389797522101ULL
//   fills/error/on_native_tick#3: outcome 11599053408032152495ULL -> 17058539389797522101ULL
//   fills/quiet/on_native_input#1: outcome 512806339783699407ULL -> 10386771595755177127ULL
//   fills/quiet/on_native_input#3: outcome 14585734011108505323ULL -> 7947393180873953431ULL
//   fills/quiet/on_native_bar_open#1: outcome 512806339783699407ULL -> 10386771595755177127ULL
//   fills/quiet/on_native_bar_open#3: outcome 14585734011108505323ULL -> 7947393180873953431ULL
//   fills/quiet/on_native_bar#1: outcome 15746413390901049547ULL -> 16104176023277966687ULL
//   fills/quiet/on_native_bar#3: outcome 10179067546779602528ULL -> 3193840847384830392ULL
//   fills/quiet/on_native_recalculate#1: outcome 15746413390901049547ULL -> 16104176023277966687ULL
//   fills/quiet/on_native_recalculate#3: outcome 10179067546779602528ULL -> 3193840847384830392ULL
//   fills/quiet/on_native_applied#1: outcome 9247821118085001503ULL -> 6800417079421518322ULL
//   fills/quiet/on_native_applied#3: outcome 2125704302211299148ULL -> 4650669060787532233ULL
//   fills/quiet/on_native_tick#1: outcome 3967827899961809128ULL -> 18041276704482949244ULL
//   fills/quiet/on_native_tick#3: outcome 3967827899961809128ULL -> 18041276704482949244ULL
//   stream/error/on_native_input#1: outcome 3560323808188698715ULL -> 9473082325040601229ULL
//   stream/error/on_native_input#3: outcome 3242237994065292507ULL -> 18223872024832851546ULL
//   stream/error/on_native_bar_open#1: outcome 3560323808188698715ULL -> 9473082325040601229ULL
//   stream/error/on_native_bar_open#3: outcome 3242237994065292507ULL -> 18223872024832851546ULL
//   stream/error/on_native_bar#1: outcome 18274505253103044355ULL -> 4829326471355535304ULL
//   stream/error/on_native_bar#3: outcome 7128076562107178007ULL -> 13484935229784564686ULL
//   stream/error/on_native_recalculate#1: outcome 18274505253103044355ULL -> 4829326471355535304ULL
//   stream/error/on_native_recalculate#3: outcome 7128076562107178007ULL -> 13484935229784564686ULL
//   stream/error/on_native_applied#1: outcome 5962112538319194182ULL -> 12733307219515988535ULL
//   stream/error/on_native_applied#3: outcome 18140500761115835465ULL -> 15381665113845259744ULL
//   stream/error/on_native_tick#1: outcome 5948355266559318192ULL -> 2329874892889466450ULL
//   stream/error/on_native_tick#3: outcome 5948355266559318192ULL -> 2329874892889466450ULL
//   stream/quiet/on_native_input#1: outcome 15855411169808214460ULL -> 2254716550910021613ULL
//   stream/quiet/on_native_input#3: outcome 18330722405539334964ULL -> 6937967597449959219ULL
//   stream/quiet/on_native_bar_open#1: outcome 15855411169808214460ULL -> 2254716550910021613ULL
//   stream/quiet/on_native_bar_open#3: outcome 18330722405539334964ULL -> 6937967597449959219ULL
//   stream/quiet/on_native_bar#1: outcome 15244034026730534949ULL -> 8144777810829762698ULL
//   stream/quiet/on_native_bar#3: outcome 15522275516133939991ULL -> 15251866293946542890ULL
//   stream/quiet/on_native_recalculate#1: outcome 15244034026730534949ULL -> 8144777810829762698ULL
//   stream/quiet/on_native_recalculate#3: outcome 15522275516133939991ULL -> 15251866293946542890ULL
//   stream/quiet/on_native_applied#1: outcome 6325881143001360144ULL -> 8803518492462469211ULL
//   stream/quiet/on_native_applied#3: outcome 12530950112278122443ULL -> 2602048074716530655ULL
//   stream/quiet/on_native_tick#1: outcome 9176002025615057620ULL -> 1151434079957547493ULL
//   stream/quiet/on_native_tick#3: outcome 9176002025615057620ULL -> 1151434079957547493ULL
//   ticks/error/on_native_input#1: outcome 3560323808188698715ULL -> 9473082325040601229ULL
//   ticks/error/on_native_input#3: outcome 15687464029531470305ULL -> 18408084444698160470ULL
//   ticks/error/on_native_bar_open#1: outcome 3560323808188698715ULL -> 9473082325040601229ULL
//   ticks/error/on_native_bar_open#3: outcome 5108157892528261551ULL -> 818208158445968154ULL
//   ticks/error/on_native_bar#1: outcome 18274505253103044355ULL -> 4829326471355535304ULL
//   ticks/error/on_native_bar#3: outcome 6361503886016708341ULL -> 4747610183727109236ULL
//   ticks/error/on_native_recalculate#1: outcome 18274505253103044355ULL -> 4829326471355535304ULL
//   ticks/error/on_native_recalculate#3: outcome 6361503886016708341ULL -> 4747610183727109236ULL
//   ticks/error/on_native_applied#1: outcome 5962112538319194182ULL -> 12733307219515988535ULL
//   ticks/error/on_native_applied#3: outcome 3149056426174221995ULL -> 3476321593672500712ULL
//   ticks/error/on_native_tick#1: outcome 4628335762932789707ULL -> 8365359441752637708ULL
//   ticks/error/on_native_tick#3: outcome 10406301246512927860ULL -> 11391282413026036481ULL
//   ticks/quiet/on_native_input#1: outcome 15855411169808214460ULL -> 2254716550910021613ULL
//   ticks/quiet/on_native_input#3: outcome 9151933444660716830ULL -> 1155456334165635553ULL
//   ticks/quiet/on_native_bar_open#1: outcome 15855411169808214460ULL -> 2254716550910021613ULL
//   ticks/quiet/on_native_bar_open#3: outcome 14963993053955339346ULL -> 17360644908878230984ULL
//   ticks/quiet/on_native_bar#1: outcome 15244034026730534949ULL -> 8144777810829762698ULL
//   ticks/quiet/on_native_bar#3: outcome 1720213511754958597ULL -> 2606540465569526823ULL
//   ticks/quiet/on_native_recalculate#1: outcome 15244034026730534949ULL -> 8144777810829762698ULL
//   ticks/quiet/on_native_recalculate#3: outcome 1720213511754958597ULL -> 2606540465569526823ULL
//   ticks/quiet/on_native_applied#1: outcome 6325881143001360144ULL -> 8803518492462469211ULL
//   ticks/quiet/on_native_applied#3: outcome 5526391268637285087ULL -> 16865061349276239521ULL
//   ticks/quiet/on_native_tick#1: outcome 15282445465359080177ULL -> 17863824643880360133ULL
//   ticks/quiet/on_native_tick#3: outcome 11810021588016248208ULL -> 7672470915619981150ULL
// expectation corrected: state hashes only, version 11 of the native state hash (own record of the layout)
constexpr AbortPin kAbortPins[] = {
        {"batch/error/on_native_input#1", 13179355993686044823ULL},
        {"batch/error/on_native_input#3", 10352814043138968559ULL},
        {"batch/error/on_native_bar_open#1", 13179355993686044823ULL},
        {"batch/error/on_native_bar_open#3", 10352814043138968559ULL},
        {"batch/error/on_native_bar#1", 11724484765021698288ULL},
        {"batch/error/on_native_bar#3", 5878015851674877398ULL},
        {"batch/error/on_native_recalculate#1", 11724484765021698288ULL},
        {"batch/error/on_native_recalculate#3", 5878015851674877398ULL},
        {"batch/error/on_native_applied#1", 11814513877935219742ULL},
        {"batch/error/on_native_applied#3", 14318846904660953276ULL},
        {"batch/error/on_native_tick#1", 7239181929217125898ULL},
        {"batch/error/on_native_tick#3", 7239181929217125898ULL},
        {"batch/quiet/on_native_input#1", 1009342096714222785ULL},
        {"batch/quiet/on_native_input#3", 15241694836412211826ULL},
        {"batch/quiet/on_native_bar_open#1", 1009342096714222785ULL},
        {"batch/quiet/on_native_bar_open#3", 15241694836412211826ULL},
        {"batch/quiet/on_native_bar#1", 12455481321620978899ULL},
        {"batch/quiet/on_native_bar#3", 9432668597758313953ULL},
        {"batch/quiet/on_native_recalculate#1", 12455481321620978899ULL},
        {"batch/quiet/on_native_recalculate#3", 9432668597758313953ULL},
        {"batch/quiet/on_native_applied#1", 2247877082337407618ULL},
        {"batch/quiet/on_native_applied#3", 13838644337534609531ULL},
        {"batch/quiet/on_native_tick#1", 3523129565236711573ULL},
        {"batch/quiet/on_native_tick#3", 3523129565236711573ULL},
        {"fills/error/on_native_input#1", 7320383018524557720ULL},
        {"fills/error/on_native_input#3", 14406288520557559437ULL},
        {"fills/error/on_native_bar_open#1", 7320383018524557720ULL},
        {"fills/error/on_native_bar_open#3", 14406288520557559437ULL},
        {"fills/error/on_native_bar#1", 16589623283104024469ULL},
        {"fills/error/on_native_bar#3", 13712906208050389751ULL},
        {"fills/error/on_native_recalculate#1", 16589623283104024469ULL},
        {"fills/error/on_native_recalculate#3", 13712906208050389751ULL},
        {"fills/error/on_native_applied#1", 10880163739190210414ULL},
        {"fills/error/on_native_applied#3", 4996277835843457552ULL},
        {"fills/error/on_native_tick#1", 15068661021485504562ULL},
        {"fills/error/on_native_tick#3", 15068661021485504562ULL},
        {"fills/quiet/on_native_input#1", 7310920870601820813ULL},
        {"fills/quiet/on_native_input#3", 1984983554005193564ULL},
        {"fills/quiet/on_native_bar_open#1", 7310920870601820813ULL},
        {"fills/quiet/on_native_bar_open#3", 1984983554005193564ULL},
        {"fills/quiet/on_native_bar#1", 14712360652631847967ULL},
        {"fills/quiet/on_native_bar#3", 11613260169147449898ULL},
        {"fills/quiet/on_native_recalculate#1", 14712360652631847967ULL},
        {"fills/quiet/on_native_recalculate#3", 11613260169147449898ULL},
        {"fills/quiet/on_native_applied#1", 7642349941465521371ULL},
        {"fills/quiet/on_native_applied#3", 12265436471952463899ULL},
        {"fills/quiet/on_native_tick#1", 9383852207015482431ULL},
        {"fills/quiet/on_native_tick#3", 9383852207015482431ULL},
        {"stream/error/on_native_input#1", 13179355993686044823ULL},
        {"stream/error/on_native_input#3", 10352814043138968559ULL},
        {"stream/error/on_native_bar_open#1", 13179355993686044823ULL},
        {"stream/error/on_native_bar_open#3", 10352814043138968559ULL},
        {"stream/error/on_native_bar#1", 11724484765021698288ULL},
        {"stream/error/on_native_bar#3", 5878015851674877398ULL},
        {"stream/error/on_native_recalculate#1", 11724484765021698288ULL},
        {"stream/error/on_native_recalculate#3", 5878015851674877398ULL},
        {"stream/error/on_native_applied#1", 11814513877935219742ULL},
        {"stream/error/on_native_applied#3", 12868609923943970730ULL},
        {"stream/error/on_native_tick#1", 5255090845994733892ULL},
        {"stream/error/on_native_tick#3", 5255090845994733892ULL},
        {"stream/quiet/on_native_input#1", 1009342096714222785ULL},
        {"stream/quiet/on_native_input#3", 15241694836412211826ULL},
        {"stream/quiet/on_native_bar_open#1", 1009342096714222785ULL},
        {"stream/quiet/on_native_bar_open#3", 15241694836412211826ULL},
        {"stream/quiet/on_native_bar#1", 12455481321620978899ULL},
        {"stream/quiet/on_native_bar#3", 9432668597758313953ULL},
        {"stream/quiet/on_native_recalculate#1", 12455481321620978899ULL},
        {"stream/quiet/on_native_recalculate#3", 9432668597758313953ULL},
        {"stream/quiet/on_native_applied#1", 2247877082337407618ULL},
        {"stream/quiet/on_native_applied#3", 6730676838374054854ULL},
        {"stream/quiet/on_native_tick#1", 5844339621258060346ULL},
        {"stream/quiet/on_native_tick#3", 5844339621258060346ULL},
        // expectation corrected (#1164): deliver_tick invokes deliver_bar_open_checks on each newly opened script bar (src/native_execution_consumer.cpp:12437, 9459), shifting the ticks-mode abort outcomes.
        {"ticks/error/on_native_input#1", 13179355993686044823ULL},
        {"ticks/error/on_native_input#3", 2211472082088297489ULL},
        {"ticks/error/on_native_bar_open#1", 13179355993686044823ULL},
        {"ticks/error/on_native_bar_open#3", 15772895234254270174ULL},
        {"ticks/error/on_native_bar#1", 11724484765021698288ULL},
        {"ticks/error/on_native_bar#3", 17780206807457142926ULL},
        {"ticks/error/on_native_recalculate#1", 11724484765021698288ULL},
        {"ticks/error/on_native_recalculate#3", 17780206807457142926ULL},
        {"ticks/error/on_native_applied#1", 11814513877935219742ULL},
        {"ticks/error/on_native_applied#3", 15685785414461658618ULL},
        {"ticks/error/on_native_tick#1", 10927640740733533811ULL},
        {"ticks/error/on_native_tick#3", 10340519100819397478ULL},
        {"ticks/quiet/on_native_input#1", 1009342096714222785ULL},
        {"ticks/quiet/on_native_input#3", 10048040324244851718ULL},
        {"ticks/quiet/on_native_bar_open#1", 1009342096714222785ULL},
        {"ticks/quiet/on_native_bar_open#3", 7599758989501419966ULL},
        {"ticks/quiet/on_native_bar#1", 12455481321620978899ULL},
        {"ticks/quiet/on_native_bar#3", 79170494562466025ULL},
        {"ticks/quiet/on_native_recalculate#1", 12455481321620978899ULL},
        {"ticks/quiet/on_native_recalculate#3", 79170494562466025ULL},
        {"ticks/quiet/on_native_applied#1", 2247877082337407618ULL},
        {"ticks/quiet/on_native_applied#3", 1872656261982017556ULL},
        {"ticks/quiet/on_native_tick#1", 4119420883537534171ULL},
        {"ticks/quiet/on_native_tick#3", 627166005898075715ULL},
};

void aborts_are_caught_where_they_were() {
    const bool dump = std::getenv("PF_POINT_CHECKS_DUMP") != nullptr;
    std::size_t index = 0;
    int aborted = 0;
    for (int run = 0; run < static_cast<int>(Run::Count); ++run) {
        for (int silent = 0; silent < 2; ++silent) {
            for (int hook = 0; hook < HookCount; ++hook) {
                for (int trigger : {1, 3}) {
                    const std::string name = std::string(kRunNames[run]) + (silent ? "/quiet/" : "/error/")
                        + kHookNames[hook] + "#" + std::to_string(trigger);
                    const std::uint64_t outcome = abort_outcome(
                        static_cast<Run>(run), silent == 1, static_cast<Hook>(hook), trigger);
                    if (dump) {
                        std::printf("    {\"%s\", %lluULL},\n", name.c_str(),
                                    static_cast<unsigned long long>(outcome));
                        continue;
                    }
                    CHECK(index < sizeof(kAbortPins) / sizeof(kAbortPins[0]));
                    if (index >= sizeof(kAbortPins) / sizeof(kAbortPins[0])) return;
                    const AbortPin& pin = kAbortPins[index++];
                    const bool ok = name == pin.name && outcome == pin.outcome;
                    if (!ok) std::fprintf(stderr, "  abort outcome moved: %s\n", name.c_str());
                    CHECK(ok);
                    ++aborted;
                }
            }
        }
    }
    if (dump) return;
    CHECK(index == sizeof(kAbortPins) / sizeof(kAbortPins[0]));
    std::printf("  %d abort boundaries fail as they did\n", aborted);
}

// ---- 2. The margin sizing price ------------------------------------------------

struct SizingHost final : NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
};

void sizing_price_is_the_array_walk() {
    SizingHost host;
    NativeExecutionConsumer& c = host.consumer();
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double values[] = {101.0, 99.5, 100.0, 0.0, -3.0, inf, -inf, nan, 1e-300, 250.0};
    const NativePathPhase phases[] = {NativePathPhase::None, NativePathPhase::Open,
                                      NativePathPhase::High, NativePathPhase::Low,
                                      NativePathPhase::Close,
                                      static_cast<NativePathPhase>(7)};
    std::uint64_t compared = 0;
    const auto compare = [&](const Bar& bar) {
        for (int has_path = 0; has_path < 2; ++has_path) {
            for (int high_first = 0; high_first < 2; ++high_first) {
                Probe::set_margin_path(c, bar, high_first == 1, has_path == 1);
                for (int short_side = 0; short_side < 2; ++short_side) {
                    for (NativePathPhase phase : phases) {
                        for (double fallback : values) {
                            const double got = Probe::sizing(c, short_side == 1, phase, fallback);
                            const double want =
                                Probe::reference_sizing(c, short_side == 1, phase, fallback);
                            ++compared;
                            if (!same_bits(got, want)) {
                                ++failed;
                                std::fprintf(stderr, "  sizing price moved\n");
                                return;
                            }
                            ++passed;
                        }
                    }
                }
            }
        }
    };
    // Every assignment of the special values to the four waypoints.
    for (double open : values)
        for (double high : values)
            for (double low : values)
                for (double close : values) compare(Bar{open, high, low, close, 1.0, kT0});
    std::mt19937_64 rng(0x51A7E5ULL);
    std::uniform_real_distribution<double> price(50.0, 150.0);
    for (int i = 0; i < 2000; ++i) {
        const double o = price(rng), h = price(rng), l = price(rng), cl = price(rng);
        compare(Bar{o, std::max({o, h, l, cl}), std::min({o, h, l, cl}), cl, 1.0, kT0});
    }
    std::printf("  %llu sizing prices equal the array walk\n",
                static_cast<unsigned long long>(compared));
    CHECK(compared > 1000000);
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
    sizing_price_is_the_array_walk();
#ifndef PF_L1_HARVEST
    frames_are_the_aggregates();
#endif
    std::printf("test_native_point_checks: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
