// Issue #1203: pin the lean-path Ticks host and compare its bar-close-only twin.
// The host, scenarios and run fixture are copied from the step 1 diagnostic.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {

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

enum class Shape : int {
    Batch, Margin, MarginCalc, MarginFx, EveryPoint, Synthesized, SynthesizedEveryPoint,
    VolumeWeighted, Lower, Aggregated, Subscribed, Anchored, Risk, Ticks, StreamBars, Count
};
constexpr int kShapes = static_cast<int>(Shape::Count);

struct LeanHost : NativeStrategyHost {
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

struct BarCloseOnlyHost final : LeanHost {
    void on_native_tick(const Bar&, const NativeTickContext& context) override {
        observe_context(Tick, context.decision);
    }
    void on_native_bar_open(const Bar& bar, const NativeDecisionContext& context) override {
        observe_context(BarOpen, context);
        fold.v(bar.high);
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

struct Row {
    const char* id;
    const Scenario& scenario;

    const char* variant() const { return scenario.tolerant ? "tolerant" : "canonical"; }
};

bool require_result(const Row& row, const char* run, const char* stage,
                    int expected, int actual) {
    if (actual == expected) return true;
    std::printf("ISSUE1203 NOT COMPARED row=%s variant=%s run=%s stage=%s expected=%d actual=%d\n",
                row.id, row.variant(), run, stage, expected, actual);
    return false;
}

bool configure_run(LeanHost& host, const Row& row, const char* run) {
    const auto& s = row.scenario;
    host.shape = s.shape;
    host.seed = s.seed;
#ifndef PF_L1_HARVEST
    host.consumer().set_point_guards(true);
#endif
    const auto status = host.configure_native(shape_spec(s.shape, s.tolerant, s.cadence)).status;
    if (!require_result(row, run, "configure_native",
                        static_cast<int>(NativeSetupStatus::Applied), static_cast<int>(status))) {
        return false;
    }
    host.set_broker_state_hash_recording(s.seed % 2 == 0);
    return true;
}

struct RunBars {
    std::vector<Bar> warmup;
    std::vector<Bar> formed;
};

RunBars form_bars(const Scenario& s) {
    // The batch twin takes the three warm-up bars as ordinary leading inputs.
    RunBars bars;
    bars.warmup = walk_bars(3, kMinute, s.seed);
    bars.formed = bars.warmup;
    for (int m = 0; m * 3 < s.bars; ++m) {
        Bar bar{};
        bar.timestamp = kT0 + (3 + m) * kMinute;
        for (int j = 0; j < 3 && m * 3 + j < s.bars; ++j) {
            const int k = m * 3 + j;
            const double price = 100.0 + 0.25 * static_cast<double>(k % 7);
            if (j == 0) {
                bar.open = bar.high = bar.low = bar.close = price;
            } else {
                bar.high = std::max(bar.high, price);
                bar.low = std::min(bar.low, price);
                bar.close = price;
            }
            bar.volume += 1.0;
        }
        bars.formed.push_back(bar);
    }
    return bars;
}

bool run_ticks_and_batch(const Row& row, const RunBars& bars, LeanHost& ticks, LeanHost& batch) {
    const auto& s = row.scenario;
    if (!configure_run(ticks, row, "ticks")) return false;
    if (!require_result(row, "ticks", "stream_begin", 1,
                        ticks.stream_begin(bars.warmup.data(), 3, "1", "1"))) return false;
    std::uint64_t sequence = 0;
    for (int k = 0; k < s.bars; ++k) {
        const TradeTick tick{kT0 + 3 * kMinute + k * 20000, ++sequence,
                             100.0 + 0.25 * static_cast<double>(k % 7), 1.0};
        if (!ticks.stream_push_tick(tick)) {
            return require_result(row, "ticks", "stream_push_tick", s.bars, k);
        }
    }
    if (!require_result(row, "ticks", "stream_end", 1, ticks.stream_end(true))) return false;
    if (!require_result(row, "ticks", "native_failure_code", 0,
                        static_cast<int>(ticks.native_state().failure.code))) return false;

    if (!configure_run(batch, row, "batch")) return false;
    batch.run(bars.formed.data(), static_cast<int>(bars.formed.size()));
    return require_result(row, "batch", "native_failure_code", 0,
                          static_cast<int>(batch.native_state().failure.code));
}

bool same_entry(const Trade& a, const Trade& b) {
    return a.is_long == b.is_long && a.qty == b.qty
        && a.entry_bar_index == b.entry_bar_index && a.entry_time == b.entry_time
        && a.entry_price == b.entry_price && a.entry_id == b.entry_id;
}

bool same_trade(const Trade& a, const Trade& b) {
    return same_entry(a, b)
        && a.exit_bar_index == b.exit_bar_index && a.exit_time == b.exit_time
        && a.exit_price == b.exit_price && a.exit_id == b.exit_id;
}

void print_trade(const Row& row, const char* run, std::size_t i, const Trade* trade,
                 bool entry_only = false) {
    std::printf("ISSUE1203 TRADE row=%s variant=%s run=%s trade_index=%zu",
                row.id, row.variant(), run, i);
    if (!trade) {
        std::printf(" trade=<missing>\n");
        return;
    }
    const Trade& t = *trade;
    std::printf(" direction=%s quantity=%.17g entry_bar_index=%d entry_time=%lld"
                " entry_price=%.17g entry_id=\"%s\"",
                t.is_long ? "long" : "short", t.qty, t.entry_bar_index,
                static_cast<long long>(t.entry_time), t.entry_price, t.entry_id.c_str());
    if (!entry_only) {
        std::printf(" exit_bar_index=%d exit_time=%lld exit_price=%.17g exit_id=\"%s\"",
                    t.exit_bar_index, static_cast<long long>(t.exit_time), t.exit_price,
                    t.exit_id.c_str());
    }
    std::printf("\n");
}

Trade entry_pin(bool is_long, double qty, int index, std::int64_t time, double price, const char* id) {
    Trade pin{};
    pin.is_long = is_long;
    pin.qty = qty;
    pin.entry_bar_index = index;
    pin.entry_time = time;
    pin.entry_price = price;
    pin.entry_id = id;
    return pin;
}

bool require_pin_count(const Row& row, const char* run, std::size_t expected, std::size_t actual) {
    if (expected == actual) return true;
    std::printf("ISSUE1203 NOT COMPARED row=%s variant=%s run=%s scope=trade_fields"
                " reason=closed_trade_count expected=%zu actual=%zu\n",
                row.id, row.variant(), run, expected, actual);
    return false;
}

bool require_trade_pin(const Row& row, const char* run, std::size_t i,
                       const Trade& actual, const Trade& expected, bool entry_only) {
    if (entry_only ? same_entry(actual, expected) : same_trade(actual, expected)) return true;
    print_trade(row, run, i, &actual, entry_only);
    print_trade(row, "measured", i, &expected, entry_only);
    return false;
}

enum class Verdict { Pass, Fail, NotCompared };

// P1: one xorshift state feeds draw() on every tick, at bar open and at bar
// close. Starting with the first tick after warm-up, the ticks run draws and
// can trade where the batch cannot; even their later close decisions diverge.
// Pin the measured counts, and only trade fields from before that first tick.
Verdict check_original_pins(const Row& row, LeanHost& ticks, LeanHost& batch) {
    const bool tolerant = row.scenario.tolerant;
    const bool ticks_count_ok = require_pin_count(row, "ticks", tolerant ? 4 : 10,
                                                  ticks.closed_trade_count());
    const bool batch_count_ok = require_pin_count(row, "batch", tolerant ? 4 : 1,
                                                  batch.closed_trade_count());
    if (!ticks_count_ok || !batch_count_ok) return Verdict::Fail;

    if (!tolerant) {
        // issue1203-lines.txt:10 and :21.
        Trade pin = entry_pin(true, 1.0, 1, 1704067260000LL, 100.0, "l");
        pin.exit_bar_index = 2;
        pin.exit_time = 1704067320000LL;
        pin.exit_price = 98.5;
        pin.exit_id = "stp";
        const bool ticks_ok = require_trade_pin(row, "ticks", 0, ticks.closed_trade(0), pin, false);
        const bool batch_ok = require_trade_pin(row, "batch", 0, batch.closed_trade(0), pin, false);
        return ticks_ok && batch_ok ? Verdict::Pass : Verdict::Fail;
    }

    // issue1203-lines.txt:31–32 and :36–37. The observed exits are outside warm-up.
    const Trade pins[] = {
        entry_pin(true, 3.0, 1, 1704067260000LL, 100.75, "l"),
        entry_pin(true, 3.0, 1, 1704067260000LL, 100.75, "lim"),
    };
    bool ok = true;
    for (std::size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
        if (!require_trade_pin(row, "ticks", i, ticks.closed_trade(i), pins[i], true)) ok = false;
        if (!require_trade_pin(row, "batch", i, batch.closed_trade(i), pins[i], true)) ok = false;
    }
    return ok ? Verdict::Pass : Verdict::Fail;
}

enum class Comparison { Match, CountMismatch, TradeMismatch, Empty };

struct TradeComparison {
    Comparison result;
    std::size_t ticks_count;
    std::size_t batch_count;
    std::size_t index;
};

TradeComparison compare_trades(LeanHost& ticks, LeanHost& batch) {
    const std::size_t ticks_count = ticks.closed_trade_count();
    const std::size_t batch_count = batch.closed_trade_count();
    if (ticks_count != batch_count) {
        return {Comparison::CountMismatch, ticks_count, batch_count, std::min(ticks_count, batch_count)};
    }
    if (ticks_count == 0) return {Comparison::Empty, ticks_count, batch_count, 0};
    for (std::size_t i = 0; i < ticks_count; ++i) {
        if (!same_trade(ticks.closed_trade(i), batch.closed_trade(i))) {
            return {Comparison::TradeMismatch, ticks_count, batch_count, i};
        }
    }
    return {Comparison::Match, ticks_count, batch_count, 0};
}

void print_uncompared_fields(const Row& row, const char* reason, const TradeComparison& comparison) {
    std::printf("ISSUE1203 NOT COMPARED row=%s variant=%s scope=trade_fields reason=%s"
                " ticks_count=%zu batch_count=%zu\n",
                row.id, row.variant(), reason, comparison.ticks_count, comparison.batch_count);
}

void print_trade_at(const Row& row, const char* run, LeanHost& host,
                    std::size_t count, std::size_t index) {
    if (index < count) {
        const Trade& t = host.closed_trade(index);
        print_trade(row, run, index, &t);
    } else {
        print_trade(row, run, index, nullptr);
    }
}

// P2 canonical: the strategy places a 100.25 buy limit at bar 4's close (101.25).
// Bar 5 prints 101.50, 100.00 and 100.25 at 0, 20 and 40 seconds.
// The batch OHLC path crosses 100.25 and fills at the limit. The tick feed
// jumps through the limit and fills at the first qualifying print's better
// price of 100.00. Neither path fills worse than the limit.
Verdict check_canonical_twin(const Row& row, LeanHost& ticks, LeanHost& batch) {
    constexpr std::size_t kLimitTradeIndex = 2;
    constexpr std::int64_t kTicksExitTime = kT0 + 5 * kMinute + 20000;  // p2-run-lines.txt:3
    constexpr double kTicksExitPrice = 100.0;                         // p2-run-lines.txt:3
    constexpr std::int64_t kBatchExitTime = kT0 + 5 * kMinute;         // p2-run-lines.txt:4
    constexpr double kBatchExitPrice = 100.25;                        // p2-run-lines.txt:4

    const std::size_t ticks_count = ticks.closed_trade_count();
    const std::size_t batch_count = batch.closed_trade_count();
    if (ticks_count != batch_count || ticks_count <= kLimitTradeIndex) {
        const bool count_mismatch = ticks_count != batch_count;
        const std::size_t index = count_mismatch ? std::min(ticks_count, batch_count) : kLimitTradeIndex;
        std::printf("ISSUE1203 NOT COMPARED row=%s variant=%s scope=trade_fields reason=%s"
                    " ticks_count=%zu batch_count=%zu\n",
                    row.id, row.variant(), count_mismatch ? "closed_trade_count" : "missing_limit_trade",
                    ticks_count, batch_count);
        print_trade_at(row, "ticks", ticks, ticks_count, index);
        print_trade_at(row, "batch", batch, batch_count, index);
        return Verdict::Fail;
    }

    for (std::size_t i = 0; i < ticks_count; ++i) {
        const Trade& a = ticks.closed_trade(i);
        const Trade& b = batch.closed_trade(i);
        const bool match = i == kLimitTradeIndex
            ? same_entry(a, b) && a.exit_bar_index == b.exit_bar_index && a.exit_id == b.exit_id
                && a.exit_time == kTicksExitTime && a.exit_price == kTicksExitPrice
                && b.exit_time == kBatchExitTime && b.exit_price == kBatchExitPrice
            : same_trade(a, b);
        if (!match) {
            print_trade(row, "ticks", i, &a);
            print_trade(row, "batch", i, &b);
            return Verdict::Fail;
        }
    }
    return Verdict::Pass;
}

// P2 tolerant: control for trade-for-trade equality when the strategy decides
// only at bar close. Its seed draws a sequence that happens to place no limit
// that a print jumps through, so the trades stay equal.
Verdict check_twin(const Row& row, LeanHost& ticks, LeanHost& batch) {
    const auto comparison = compare_trades(ticks, batch);
    if (comparison.result == Comparison::Match) return Verdict::Pass;
    if (comparison.result == Comparison::Empty) {
        print_uncompared_fields(row, "empty_trade_lists", comparison);
        return Verdict::NotCompared;
    }
    if (comparison.result == Comparison::CountMismatch) {
        // No aligned field comparison; show the first unpaired trade and the missing side.
        print_uncompared_fields(row, "closed_trade_count", comparison);
    }
    print_trade_at(row, "ticks", ticks, comparison.ticks_count, comparison.index);
    print_trade_at(row, "batch", batch, comparison.batch_count, comparison.index);
    return Verdict::Fail;
}

// C1: use the same comparison on P1's original canonical runs.
bool check_negative_control(const Row& row, LeanHost& ticks, LeanHost& batch) {
    const auto comparison = compare_trades(ticks, batch);
    if (comparison.result == Comparison::CountMismatch) {
        print_uncompared_fields(row, "closed_trade_count", comparison);
    } else if (comparison.result == Comparison::Empty) {
        print_uncompared_fields(row, "empty_trade_lists", comparison);
    }
    const bool ok = comparison.result == Comparison::CountMismatch
        && comparison.ticks_count == 10 && comparison.batch_count == 1;
    std::printf("ISSUE1203 row=%s variant=%s verdict=%s check=detect_count_mismatch"
                " expected_ticks=10 actual_ticks=%zu expected_batch=1 actual_batch=%zu\n",
                row.id, row.variant(), ok ? "PASS" : "FAIL",
                comparison.ticks_count, comparison.batch_count);
    return ok;
}

using PairCheck = Verdict (*)(const Row&, LeanHost&, LeanHost&);

template <class Host>
struct RunPair {
    explicit RunPair(const Scenario& scenario) : bars(form_bars(scenario)) {}

    // Keep the bar inputs alive through trade readback and host destruction.
    RunBars bars;
    Host ticks;
    Host batch;
};

template <class Host>
Verdict run_row(const Row& row, RunPair<Host>& pair, PairCheck check) {
    const Verdict verdict = run_ticks_and_batch(row, pair.bars, pair.ticks, pair.batch)
        ? check(row, pair.ticks, pair.batch) : Verdict::NotCompared;
    const char* label = verdict == Verdict::Pass ? "PASS"
        : verdict == Verdict::Fail ? "FAIL" : "NOT COMPARED";
    std::printf("ISSUE1203 row=%s variant=%s verdict=%s\n", row.id, row.variant(), label);
    return verdict;
}

}  // namespace

int main() {
    const auto scenarios = fixed_scenarios();
    const auto canonical_index = 2 * static_cast<std::size_t>(Shape::Ticks);
    const auto& canonical = scenarios[canonical_index];
    const auto& tolerant = scenarios[canonical_index + 1];
    RunPair<LeanHost> original(canonical);

    bool ok = true;
    auto record = [&ok](Verdict verdict) {
        if (verdict != Verdict::Pass) ok = false;
        return verdict != Verdict::NotCompared;
    };
    if (!record(run_row({"P1", canonical}, original, check_original_pins))) {
        return 1;
    }
    {
        RunPair<LeanHost> pair(tolerant);
        if (!record(run_row({"P1", tolerant}, pair, check_original_pins))) return 1;
    }
    const Scenario* const cases[] = {&canonical, &tolerant};
    for (const Scenario* scenario : cases) {
        RunPair<BarCloseOnlyHost> pair(*scenario);
        const PairCheck check = scenario->tolerant ? check_twin : check_canonical_twin;
        if (!record(run_row({"P2", *scenario}, pair, check))) return 1;
    }
    if (!check_negative_control({"C1", canonical}, original.ticks, original.batch)) return 1;
    return ok ? 0 : 1;
}
