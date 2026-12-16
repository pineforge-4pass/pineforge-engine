// With point guards off the consumer always calls the notification,
// recalculation and margin bodies. The guarded path must deliver the
// same fills, trades, positions and money for the same inputs. Keep the
// host's callback comparison separate from the trader's results.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;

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
};

void fold_coordinate(Fnv& f, const NativeCoordinate& c) {
    f.v(c.ordinal); f.v(c.interval_index); f.v(c.input_interval_index);
    f.v(c.open_ms); f.v(c.eligible_open_ms);
    f.v(c.last_traded_close_ms); f.v(c.next_period_open_ms); f.v(c.next_input_open_ms);
    f.v(c.effective_time_ms); f.v(c.source_price_time_ms);
    f.v(static_cast<int>(c.provenance)); f.v(static_cast<int>(c.path_phase));
    f.v(static_cast<int>(c.completion));
}

void fold_interval(Fnv& f, const native_calendar::NativeInterval& i) {
    f.v(i.open_ms); f.v(i.eligible_open_ms); f.v(i.last_traded_close_ms);
    f.v(i.next_period_open_ms); f.v(i.next_input_open_ms);
}

void fold_decision(Fnv& f, const NativeDecisionContext& d) {
    fold_coordinate(f, d.coordinate);
    f.v(d.decision_floor_ms);
    fold_interval(f, d.input_interval);
    fold_interval(f, d.script_interval);
    f.v(d.sub_index); f.v(d.sub_count); f.v(d.is_terminal_sub_bar);
    f.v(d.in_session); f.v(d.opens_session_day); f.v(d.closes_session_day);
    f.v(d.closes_session_day_open_ended);
    f.v(d.sub_bar_open_ms); f.v(d.script_bar_open_ms);
    f.v(d.driver_statistics.intrabar_path_enabled);
    f.v(d.driver_statistics.sub_bars_per_script_bar);
    f.v(d.driver_statistics.samples_per_sub_bar);
    f.v(d.driver_statistics.sub_bars_processed);
    f.v(d.driver_statistics.sample_ticks_processed);
}

enum Hook : int {
    PrepareBegin, RunBegin, Input, Tick, TimeframeBar, BarOpen, Bar_, Recalculate, SubBar,
    Applied, Terms, Precommit, MarginRequirement, MarginAllowed, MarginUnits, MarginCall,
    AnchoredLevel, OwnsExcursions, ClosedExcursion, HashExtension, HookCount
};
constexpr const char* kHookNames[] = {
    "prepare_native_begin", "on_native_run_begin", "on_native_input", "on_native_tick",
    "on_native_timeframe_bar", "on_native_bar_open", "on_native_bar", "on_native_recalculate",
    "on_native_sub_bar", "on_native_applied", "resolve_execution_terms",
    "validate_execution_precommit", "resolve_margin_requirement", "margin_check_allowed",
    "resolve_margin_call_units", "on_native_margin_call", "resolve_anchored_level",
    "owns_lot_excursions", "closed_lot_excursion", "hash_host_extension"};
static_assert(sizeof(kHookNames) / sizeof(kHookNames[0]) == HookCount, "one name per hook");

auto trade_result(const Trade& t) {
    return std::make_tuple(t.entry_time, t.exit_time, t.entry_bar_index, t.exit_bar_index,
                           t.entry_id, t.exit_id, t.entry_comment, t.exit_comment,
                           t.is_long, t.qty, t.entry_price, t.exit_price, t.commission,
                           t.pnl, t.pnl_pct, t.max_runup, t.max_drawdown,
                           t.open_at_end, t.exit_from_bracket, t.close_cause);
}

// Own each value: the host is gone before its peer starts.
struct Outcome {
    std::vector<decltype(trade_result(Trade{}))> report;
    std::vector<std::tuple<std::int64_t, std::string, double, double, double, double>> fills;
    std::vector<std::tuple<std::int64_t, double, double, double>> balances;
    NativePhysicalPosition position;
    double profit = 0.0;
    std::size_t trades = 0;
    std::uint64_t fold = 0;
    std::uint64_t calls[HookCount] = {};
    std::uint64_t continuation = 0;
    std::uint64_t broker = 0;
    std::uint64_t events = 0;
    int kind = 0;
    int failure = 0;
};

// The run shapes. The fixed scenarios take them in order; the randomized
// sweep draws them.
enum class Shape : int {
    Batch, Margin, MarginCalc, MarginFx, EveryPoint, Synthesized, SynthesizedEveryPoint,
    VolumeWeighted, Lower, Aggregated, Subscribed, Anchored, Risk, Ticks, StreamBars, Count
};
constexpr const char* kShapeNames[] = {
    "batch", "margin", "margin_calculation", "margin_fx_roll", "every_point", "synthesized",
    "synthesized_every_point", "volume_weighted", "lower", "aggregated", "subscribed",
    "anchored", "risk", "ticks", "stream_bars"};
constexpr int kShapes = static_cast<int>(Shape::Count);
static_assert(sizeof(kShapeNames) / sizeof(kShapeNames[0]) == kShapes, "one name per shape");

struct LeanHost final : NativeStrategyHost {
    Shape shape = Shape::Batch;
    std::uint64_t seed = 1;
    Fnv fold;
    std::uint64_t calls[HookCount] = {};
    int closes = 0;
    NativeCalculationReason reason = NativeCalculationReason::BarClose;
    bool reading = false;

    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }

    std::uint64_t draw() {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return seed;
    }

    // Everything a host can read about the point it is called at.
    void observe(Hook hook) const {
        auto& self = const_cast<LeanHost&>(*this);
        ++self.calls[hook];
        if (reading) return;  // hash_host_extension inside a read below
        self.reading = true;
        Fnv& f = self.fold;
        f.v(static_cast<int>(hook));
        f.v(native_continuation_hash());
        const auto point = current_execution_point();
        f.v(point.has_value());
        if (point) {
            fold_decision(f, point->decision);
            f.v(point->price);
            f.v(static_cast<int>(point->quote_kind));
            f.v(point->quote_origin_ordinal);
        }
        const auto state = native_state();
        f.v(static_cast<int>(state.kind));
        f.v(static_cast<int>(state.phase));
        f.v(state.decision_floor_ms);
        const auto book = physical_position();
        f.v(book.signed_units);
        f.v(book.lot_count);
        f.v(native_recalculation_count());
        self.reading = false;
    }
    void observe_context(Hook hook, const NativeDecisionContext& context) const {
        observe(hook);
        fold_decision(const_cast<LeanHost&>(*this).fold, context);
    }

    void trade() {
        const std::uint64_t r = draw() % 10;
        const double q = 1.0 + static_cast<double>(draw() % 3);
        const auto& bar = current_bar_;
        switch (r) {
        case 0: case 1: (void)submit({no::Transact{q}, "l", ""}); break;
        case 2: (void)submit({no::Transact{-q}, "s", ""}); break;
        case 3: (void)submit({no::Flatten{}, "x", ""}); break;
        case 4: {
            no::Request limit{no::Transact{q}, "lim", ""};
            limit.trigger = no::Limit{std::round((bar.close - 1.0) * 100.0) / 100.0};
            (void)submit(limit);
            break;
        }
        case 5: {
            no::Request stop{no::Transact{-q}, "stp", ""};
            stop.trigger = no::Stop{std::round((bar.close - 1.5) * 100.0) / 100.0};
            (void)submit(stop);
            break;
        }
        case 6: (void)cancel_all(); break;
        default: break;
        }
    }

    void prepare_native_begin(const NativeBeginArgs&) override { observe(PrepareBegin); }
    void on_native_run_begin() override {
        observe(RunBegin);
        if (shape != Shape::Anchored) return;
        const auto parent = submit({no::Transact{1.0}, "entry", ""});
        if (!parent.handle) return;
        no::Request leg{no::Reduce{no::OwnerOpenedUnits{}}, "leg", "bracket"};
        leg.trigger = no::Stop{0.0};
        leg.owner = no::WaitForApplied{*parent.handle};
        leg.anchor = no::FromOwnerFill{-2.0, true};
        (void)submit(leg);
    }
    void on_native_input(const Bar&, const NativeInputContext& context) override {
        observe(Input);
        fold_interval(fold, context.input_interval);
        fold_interval(fold, context.script_interval);
    }
    void on_native_tick(const Bar&, const NativeTickContext& context) override {
        observe_context(Tick, context.decision);
        if (draw() % 3 == 0) trade();
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext&) override {
        observe(TimeframeBar);
        fold.v(bar.close);
    }
    void on_native_bar_open(const Bar& bar, const NativeDecisionContext& context) override {
        observe_context(BarOpen, context);
        fold.v(bar.high);
        if (draw() % 4 == 0) trade();
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason why,
                               const no::ExecutionAppliedEvent* cause) override {
        observe_context(Recalculate, ctx);
        fold.v(static_cast<int>(why));
        reason = why;
        NativeStrategyHost::on_native_recalculate(bar, ctx, why, cause);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        observe_context(Bar_, context);
        if (reason != NativeCalculationReason::BarClose) return;
        const int index = closes++;
        // A broker-state read from the callback: hash_host_extension runs
        // inside it.
        if (index % 5 == 2) fold.v(broker_state_hash());
        if (shape == Shape::Margin || shape == Shape::MarginCalc || shape == Shape::MarginFx) {
            if (index == 0) (void)submit({no::Transact{20.0}, "entry", ""});
            if (index == 5) (void)submit({no::Transact{-15.0}, "short", ""});
            return;
        }
        trade();
    }
    void on_native_sub_bar(const Bar& sub, const NativeDecisionContext& context) override {
        observe_context(SubBar, context);
        fold.v(sub.close);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        observe_context(Applied, context);
        fold.v(event.ordinal);
    }
    no::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        observe(Terms);
        return NativeStrategyHost::resolve_execution_terms(facts);
    }
    NativePrecommitVerdict validate_execution_precommit(
            const NativePrecommitView& view) const override {
        observe(Precommit);
        return NativeStrategyHost::validate_execution_precommit(view);
    }
    std::optional<NativeMarginDecision> resolve_margin_requirement(
            const NativeMarginRequirementView& view) const override {
        observe(MarginRequirement);
        return NativeStrategyHost::resolve_margin_requirement(view);
    }
    bool margin_check_allowed(const NativeMarginCheckPoint& point) const override {
        observe(MarginAllowed);
        const_cast<LeanHost&>(*this).fold.v(static_cast<int>(point.kind));
        return NativeStrategyHost::margin_check_allowed(point);
    }
    std::optional<double> resolve_margin_call_units(
            const NativeMarginCallView& view) const override {
        observe(MarginUnits);
        return NativeStrategyHost::resolve_margin_call_units(view);
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        observe(MarginCall);
        fold.v(event.units);
    }
    std::optional<double> resolve_anchored_level(
            const NativeAnchoredLevelView& view) const override {
        observe(AnchoredLevel);
        return NativeStrategyHost::resolve_anchored_level(view);
    }
    bool owns_lot_excursions() const noexcept override {
        observe(OwnsExcursions);
        return shape == Shape::Batch;
    }
    ClosedLotExcursion closed_lot_excursion(const ClosedLotExcursionFacts& facts) const override {
        observe(ClosedExcursion);
        return NativeStrategyHost::closed_lot_excursion(facts);
    }
    void hash_host_extension(BrokerStateHashSink& sink) const override {
        observe(HashExtension);
        NativeStrategyHost::hash_host_extension(sink);
    }
};

NativeRunSpec base_spec() {
    NativeRunSpec s;
    s.identity = {"perf-l1-lean-path", 1};
    s.input_tf = "1";
    s.script_tf = "1";
    s.ticker = "MOCK";
    s.tickerid = "TEST:MOCK";
    s.type = "crypto";
    s.currency = "USD";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 100000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.5;
    return s;
}

std::vector<Bar> walk_bars(int n, std::int64_t step, std::uint64_t seed) {
    std::vector<Bar> bars;
    double p = 100.0;
    for (int i = 0; i < n; ++i) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        const double o = p;
        const double c = std::round((o + static_cast<double>(static_cast<int>(seed % 9) - 4) * 0.25)
                                    * 100.0) / 100.0;
        const double h = std::max(o, c) + 0.5 + static_cast<double>(seed % 3) * 0.25;
        const double l = std::min(o, c) - 0.5 - static_cast<double>((seed >> 8) % 3) * 0.25;
        bars.push_back(Bar{o, h, l, c, 1.0 + static_cast<double>((seed >> 16) % 9),
                           kT0 + i * step});
        p = c;
    }
    return bars;
}

NativeRunSpec shape_spec(Shape shape, bool tolerant, NativeCalculationTrigger cadence) {
    NativeRunSpec s = base_spec();
    s.slot_label_policy = tolerant ? NativeSlotLabelPolicy::FeedTolerant
                                   : NativeSlotLabelPolicy::Canonical;
    s.calculation = cadence;
    switch (shape) {
    case Shape::Batch:
        s.report_policy = NativeReportPolicy::KernelRecorded;
        break;
    case Shape::Margin:
    case Shape::MarginCalc:
    case Shape::MarginFx: {
        s.initial_capital = 1000.0;
        s.fee_value = 0.0;
        NativeMarginModel m;
        m.initial_long = 0.5;
        m.initial_short = 0.5;
        m.maintenance_long = 0.5;
        m.maintenance_short = 0.5;
        if (shape == Shape::MarginCalc) m.check = NativeLiquidationCheck::CalculationOnly;
        s.margin = m;
        s.close_execution = NativeCloseExecution::AfterCalculation;
        break;
    }
    case Shape::EveryPoint:
        s.calculation = NativeCalculationTrigger::EveryModeledPoint;
        s.max_recalculations_per_point = 2;
        break;
    case Shape::Synthesized:
    case Shape::SynthesizedEveryPoint:
    case Shape::VolumeWeighted: {
        IntrabarPath::synthesized path;
        path.samples = shape == Shape::VolumeWeighted ? 5 : 4;
        path.distribution = shape == Shape::Synthesized ? MagnifierDistribution::ENDPOINTS
                                                        : MagnifierDistribution::UNIFORM;
        path.volume_weighted = shape == Shape::VolumeWeighted;
        s.intrabar.value = path;
        if (shape == Shape::SynthesizedEveryPoint)
            s.calculation = NativeCalculationTrigger::EveryModeledPoint;
        break;
    }
    case Shape::Lower: {
        s.input_tf = "5";
        s.script_tf = "5";
        IntrabarPath::lower_tf path;
        path.tf = "1";
        path.bars = walk_bars(20 * 5, kMinute, 0x1234567ULL);
        s.intrabar.value = path;
        break;
    }
    case Shape::Aggregated:
        s.script_tf = "5";
        break;
    case Shape::Subscribed: {
        NativeTimeframeSubscription five;
        five.tf = "5";
        s.subscriptions.push_back(five);
        break;
    }
    case Shape::Anchored:
        s.report_policy = NativeReportPolicy::KernelRecorded;
        break;
    case Shape::Risk: {
        NativeRiskLimits risk;
        NativeLossLimit loss;
        loss.value = 3.0;
        risk.max_intraday_loss = loss;
        risk.max_fills_per_day = 12;
        risk.action = NativeRiskAction::FlattenAndBlock;
        s.risk = risk;
        break;
    }
    case Shape::Ticks:
        s.calculation = NativeCalculationTrigger::BarClose;
        break;
    default:
        break;
    }
    return s;
}

Outcome run_shape(Shape shape, bool tolerant, NativeCalculationTrigger cadence,
                  std::uint64_t seed, bool guards, int bars_n) {
    LeanHost host;
    host.shape = shape;
    host.seed = seed;
    host.consumer().set_point_guards(guards);
    // Read back the full sequence of fills and their account balances.
    host.consumer().set_retention_override(NativeEventRetention::Full);
    Outcome out;
    if (host.configure_native(shape_spec(shape, tolerant, cadence)).status
        != NativeSetupStatus::Applied) {
        out.kind = -1;
        return out;
    }
    if (shape == Shape::MarginFx) {
        NativeFxCurve curve;
        curve.effective_from_ms = {kT0 - 24 * 60 * kMinute, kT0 + 3 * kMinute,
                                   kT0 + 9 * kMinute};
        curve.account_per_quote = {1.0, 1.4, 0.9};
        (void)host.configure_native_fx_curve(curve);
    }
    host.set_broker_state_hash_recording(seed % 2 == 0);
    switch (shape) {
    case Shape::Ticks: {
        const auto warmup = walk_bars(3, kMinute, seed);
        if (!host.stream_begin(warmup.data(), 3, "1", "1")) break;
        std::uint64_t sequence = 0;
        for (int k = 0; k < bars_n; ++k) {
            const TradeTick tick{kT0 + 3 * kMinute + k * 20000, ++sequence,
                                 100.0 + 0.25 * static_cast<double>(k % 7), 1.0};
            if (!host.stream_push_tick(tick)) break;
        }
        (void)host.stream_end(true);
        break;
    }
    case Shape::StreamBars: {
        const auto bars = walk_bars(bars_n, kMinute, seed);
        if (!host.stream_begin(bars.data(), 4, "1", "1")) break;
        for (int i = 4; i < bars_n; ++i) {
            if (!host.stream_push_bar(bars[i])) break;
        }
        (void)host.stream_end(false);
        break;
    }
    case Shape::Lower: {
        const auto bars = walk_bars(20, 5 * kMinute, seed);
        host.run(bars.data(), static_cast<int>(bars.size()));
        break;
    }
    default: {
        const auto bars = walk_bars(bars_n, kMinute, seed);
        host.run(bars.data(), static_cast<int>(bars.size()));
        break;
    }
    }
    out.fold = host.fold.h;
    for (int i = 0; i < HookCount; ++i) out.calls[i] = host.calls[i];
    host.reading = true;
    out.continuation = host.native_continuation_hash();
    out.broker = host.broker_state_hash();
    const auto state = host.native_state();
    out.kind = static_cast<int>(state.kind);
    out.failure = static_cast<int>(state.failure.code);
    out.position = host.physical_position();
    out.profit = host.raw_net_profit_sum();
    out.trades = host.closed_trade_count();
    for (int i = 0; i < host.report_trade_count(); ++i)
        out.report.push_back(trade_result(host.get_report_trade(i)));
    for (const auto& row : host.native_events(0)) {
        ++out.events;
        if (row.account) {
            const auto& a = *row.account;
            out.balances.emplace_back(a.effective_time_ms, a.marked_equity,
                                      a.realized_balance, a.signed_units);
        }
        if (!row.command) continue;
        if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command))
            out.fills.emplace_back(fill->effective_time_ms(), fill->request().label,
                                   fill->resolved_price, fill->opened_units,
                                   fill->closed_units, fill->current_ticket);
    }
    return out;
}

const char* difference(const Outcome& a, const Outcome& b) {
    if (a.kind != b.kind || a.failure != b.failure) return "run status";
    if (a.fills != b.fills) return "fills";
    if (a.balances != b.balances) return "account after fills";
    if (a.trades != b.trades || a.report != b.report) return "trades";
    if (a.profit != b.profit) return "net profit";
    if (a.position.signed_units != b.position.signed_units
        || a.position.average_price != b.position.average_price
        || a.position.lot_count != b.position.lot_count) return "final position";
    // Keep the existing comparison of the callbacks and journal between
    // these two runs. Neither run depends on a previous format of the fold.
    if (a.fold != b.fold || a.continuation != b.continuation || a.broker != b.broker
        || a.events != b.events) return "callback or journal";
    for (int i = 0; i < HookCount; ++i) {
        if (a.calls[i] != b.calls[i]) return kHookNames[i];
    }
    return nullptr;
}

struct Scenario {
    Shape shape;
    bool tolerant;
    NativeCalculationTrigger cadence;
    std::uint64_t seed;
    int bars;
};

std::vector<Scenario> fixed_scenarios() {
    std::vector<Scenario> out;
    for (int shape = 0; shape < kShapes; ++shape) {
        for (int tolerant = 0; tolerant < 2; ++tolerant) {
            const auto cadence = shape % 3 == 0 ? NativeCalculationTrigger::BarCloseAndFills
                                                : NativeCalculationTrigger::BarClose;
            out.push_back({static_cast<Shape>(shape), tolerant == 1, cadence,
                           0x9E3779B97F4A7C15ULL + 7919ULL * static_cast<std::uint64_t>(shape)
                               + static_cast<std::uint64_t>(tolerant),
                           24});
        }
    }
    return out;
}

std::string scenario_name(const Scenario& s) {
    return std::string(kShapeNames[static_cast<int>(s.shape)])
        + (s.tolerant ? "/tolerant" : "/canonical");
}

Outcome compare_guards(const Scenario& s) {
    const Outcome on = run_shape(s.shape, s.tolerant, s.cadence, s.seed, true, s.bars);
    const Outcome off = run_shape(s.shape, s.tolerant, s.cadence, s.seed, false, s.bars);
    if (on.kind < 0 || off.kind < 0) {
        std::fprintf(stderr, "%s NOT COMPARED: setup failed (on %d, off %d)\n",
                     scenario_name(s).c_str(), on.kind, off.kind);
        CHECK(on.kind >= 0 && off.kind >= 0);
        return on;
    }
    const char* moved = difference(on, off);
    if (moved)
        std::fprintf(stderr, "%s seed %llu: guards changed %s\n", scenario_name(s).c_str(),
                     static_cast<unsigned long long>(s.seed), moved);
    CHECK(moved == nullptr);
    return on;
}

void guards_are_their_bodies() {
    int scenarios = 0;
    int trades = 0;
    std::uint64_t hooks[HookCount] = {};
    for (const auto& s : fixed_scenarios()) {
        const Outcome on = compare_guards(s);
        for (int i = 0; i < HookCount; ++i) hooks[i] += on.calls[i];
        ++scenarios;
    }
    // Not vacuous: every hook of the host was reached by the fixed scenarios.
    for (int i = 0; i < HookCount; ++i) {
        if (hooks[i] == 0) std::fprintf(stderr, "  hook never reached: %s\n", kHookNames[i]);
        CHECK(hooks[i] > 0);
    }
    std::mt19937_64 rng(0xC0FFEE11D00DULL);
    const NativeCalculationTrigger cadences[] = {
        NativeCalculationTrigger::BarClose, NativeCalculationTrigger::BarCloseAndFills,
        NativeCalculationTrigger::EveryModeledPoint};
    for (int round = 0; round < 420; ++round) {
        const Shape shape = static_cast<Shape>(rng() % kShapes);
        const bool tolerant = rng() % 2 == 0;
        const auto cadence = cadences[rng() % 3];
        const std::uint64_t seed = rng() | 1;
        const int n = 12 + static_cast<int>(rng() % 40);
        const Outcome on = compare_guards({shape, tolerant, cadence, seed, n});
        trades += static_cast<int>(on.trades);
        ++scenarios;
    }
    CHECK(trades > 1000);
    if (failed == 0)
        std::printf("  %d scenarios agree with the guards on and off (%d randomized trades)\n",
                    scenarios, trades);
}

}  // namespace

int main() {
    guards_are_their_bodies();
    std::printf("test_native_lean_path: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
