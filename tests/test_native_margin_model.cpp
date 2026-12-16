/*
 * test_native_margin_model.cpp — R5 lane L4: the generic native margin model.
 *
 * Everything here is opt-in through NativeRunSpec::margin. The first scenario
 * pins that a spec WITHOUT a margin model still books the same fills, the same
 * book and the same run-spec fold as the pre-L4 tree, so the adapter — which
 * never sets the field — is byte-identical by construction.
 *
 * Hand arithmetic used throughout (point_value = 1, account fx = 1, no fee):
 *   equity(P)      = capital + realized + dir * (P - entry) * units
 *   required(P, m) = units * P * m
 *   liquidation L  : equity(L) == required(L, maintenance)
 *                  = (capital + realized - dir * units * entry)
 *                    / (units * (maintenance - dir))
 *   restore        = (required(mark) - equity(mark)) / (mark * maintenance)
 */
#include "native_current_fixture.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

constexpr const char* kLiquidationLabel = "__kernel_liquidation__";

// ── Portable spec-fold pins ─────────────────────────────────────────────
// A raw native_continuation_hash() constant is NOT pinnable: the consumer
// folds the run's resolved timezone identity, which since R5 lane E23 is the
// zone's CONTENT rather than the host's paths — the same value on every host,
// but a different one after a tzdata release that rewrites the zone's rules. native_run_spec_digest() is exactly the
// consumer's run-spec fold and nothing else, so it is the same number
// everywhere. Both constants are observed on THIS tree for the margin-free
// specs of scenarios 1+10 and guard the fold's field list and order; the
// neutrality claim itself is the equalities beside them — `margin` folds
// nothing while it is unset, and declaring a model (even one whose every field
// is its default) is what moves the fold — plus the fills, the book and the
// trade counts, which are unchanged from the pre-L4 tree.
// expectation corrected: 2166775980498865536 -> 17871597783527180193, because v19-B: this host keeps NativeEventRetention::Full to read its whole event record back, and the spec digest folds a retention that is not the default Window.
constexpr std::uint64_t kNeutralSpecDigest = 17871597783527180193ULL;
// expectation corrected: 17505314342075340318 -> 10784497393114828799, because v19-B: this host keeps NativeEventRetention::Full to read its whole event record back, and the spec digest folds a retention that is not the default Window.
constexpr std::uint64_t kNeutralRichSpecDigest = 10784497393114828799ULL;

Bar ohlc(int index, double open, double high, double low, double close,
         double volume = 1.0) {
    return {open, high, low, close, volume, T + static_cast<int64_t>(index) * 60000};
}

NativeRunSpec margin_spec(const char* key) {
    NativeRunSpec s;
    // Reads its whole event record once the run has ended (V19-B).
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, 1};
    s.input_tf = "1";
    s.script_tf = "1";
    s.tickerid = "TEST:MARGIN";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 1000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    s.close_execution = NativeCloseExecution::AfterCalculation;
    return s;
}

NativeMarginModel model(double initial_long, double initial_short,
                        std::optional<double> maintenance,
                        NativeLiquidationSizing sizing = NativeLiquidationSizing::RestoreMinimum,
                        double multiple = 1.0) {
    NativeMarginModel m;
    m.initial_long = initial_long;
    m.initial_short = initial_short;
    m.maintenance_long = maintenance;
    m.maintenance_short = maintenance;
    m.sizing = sizing;
    m.shortfall_multiple = multiple;
    return m;
}

// One host that opens a literal position on the first calculation and records
// every applied fill, every margin receipt, and their relative order.
struct MarginHost final : Host {
    double open_units = 0.0;
    std::function<void(MarginHost&)> bar_open;
    std::function<std::optional<double>(MarginHost&, const NativeMarginCallView&)> sizer;
    std::vector<std::string> order;
    std::vector<no::MarginCallEvent> margin_calls;
    std::vector<NativeMarginCallView> sizer_views;
    std::vector<std::optional<double>> level_at_bar_open;
    std::vector<std::optional<double>> level_at_calculation;
    int bars = 0;

    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        level_at_bar_open.push_back(native_liquidation_price());
        if (bar_open) bar_open(*this);
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        if (bars++ == 0 && open_units != 0.0) (void)put(*this, tx(open_units, "entry"));
        level_at_calculation.push_back(native_liquidation_price());
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(event, context);
        order.push_back("applied:" + std::to_string(event.ordinal));
    }
    void on_native_margin_call(const no::MarginCallEvent& event) override {
        order.push_back("margin:" + std::to_string(event.applied.ordinal));
        margin_calls.push_back(event);
    }
    std::optional<double> resolve_margin_call_units(
            const NativeMarginCallView& view) const override {
        auto& self = const_cast<MarginHost&>(*this);
        self.sizer_views.push_back(view);
        if (sizer) return sizer(self, view);
        return std::nullopt;
    }
};

void drive(MarginHost& host, const NativeRunSpec& s, const std::vector<Bar>& bars) {
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
}

std::vector<no::ExecutionAppliedEvent> liquidations(const MarginHost& host) {
    std::vector<no::ExecutionAppliedEvent> out;
    for (const auto& row : events<no::ExecutionAppliedEvent>(host)) {
        if (row.request().label == kLiquidationLabel) out.push_back(row);
    }
    return out;
}

// The twin tape: a fully margined 20-unit long opened at 100, then a bar whose
// adverse extreme (95) breaches a 50 % requirement.
std::vector<Bar> twin_tape() {
    return {ohlc(0, 100.0, 100.0, 100.0, 100.0), ohlc(1, 100.0, 101.0, 95.0, 96.0)};
}

// ---------------------------------------------------------------- 1 + 10
// A spec with no margin model books exactly what it booked before L4, and
// hashes to the constant recorded from the pre-L4 tree. Every request in this
// run is RequestOrigin::Host, so authorship folds nothing into the digest.
void neutral_without_margin() {
    auto s = margin_spec("l4-neutral");
    s.initial_margin_fraction = 0.5;
    MarginHost host;
    host.open_units = 20.0;
    drive(host, s, twin_tape());

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills.size() == 1);
    if (!fills.empty()) {
        near(fills[0].resolved_price, 100.0);
        near(fills[0].opened_units, 20.0);
        CHECK(fills[0].request().label == "entry");
    }
    CHECK(liquidations(host).empty());
    CHECK(host.margin_calls.empty());
    near(host.physical_position().signed_units, 20.0);
    // The portable half of the pre-L4 neutrality: the run-spec fold this run
    // applies is pinned, stating `margin` as absent keeps it exactly there,
    // and declaring a model is what moves it.
    const auto digest = native_run_spec_digest(s);
    if (digest != kNeutralSpecDigest) {
        std::printf("  neutral spec digest %llu, pinned %llu\n",
                    static_cast<unsigned long long>(digest),
                    static_cast<unsigned long long>(kNeutralSpecDigest));
    }
    CHECK(digest == kNeutralSpecDigest);
    auto stated = s;
    stated.margin.reset();
    CHECK(native_run_spec_digest(stated) == kNeutralSpecDigest);
    // Presence is the opt-in: a model left at every default still moves the
    // fold, against the same spec without one (no initial_margin_fraction
    // here, which the model would conflict with).
    auto bare = margin_spec("l4-neutral");
    auto declared = bare;
    declared.margin = NativeMarginModel{};
    CHECK(native_run_spec_digest(declared) != native_run_spec_digest(bare));
    // L4b: the model's two money bases default to the marked-equity model
    // this lane's arithmetic is written against, and a model that states them
    // there folds exactly what a pre-L4b model folded. Only moving one does.
    CHECK(declared.margin->basis == NativeMarginEquityBasis::MarkedEquity);
    CHECK(declared.margin->level_base == NativeLiquidationLevelBase::MarkedEquity);
    auto restated_bases = declared;
    restated_bases.margin->basis = NativeMarginEquityBasis::MarkedEquity;
    restated_bases.margin->level_base = NativeLiquidationLevelBase::MarkedEquity;
    CHECK(native_run_spec_digest(restated_bases) == native_run_spec_digest(declared));
    auto moved_basis = declared;
    moved_basis.margin->basis = NativeMarginEquityBasis::MarkedEquityBeforeOpenCommission;
    CHECK(native_run_spec_digest(moved_basis) != native_run_spec_digest(declared));
    auto moved_level_base = declared;
    moved_level_base.margin->level_base = NativeLiquidationLevelBase::RealizedOnly;
    CHECK(native_run_spec_digest(moved_level_base) != native_run_spec_digest(declared));
    CHECK(native_run_spec_digest(moved_basis) != native_run_spec_digest(moved_level_base));
    // The new check mode is folded by the field that always was.
    auto moved_check = declared;
    moved_check.margin->check = NativeLiquidationCheck::PathAdverseExtremeMark;
    CHECK(native_run_spec_digest(moved_check) != native_run_spec_digest(declared));

    // The run-level half, compared between two runs in this process rather
    // than against a constant: the same margin-free spec with `margin` spelled
    // out as absent books the same fill and reaches the same continuation.
    MarginHost restated;
    restated.open_units = 20.0;
    drive(restated, stated, twin_tape());
    CHECK(events<no::ExecutionAppliedEvent>(restated).size() == 1);
    CHECK(liquidations(restated).empty());
    near(restated.physical_position().signed_units, 20.0);
    CHECK(restated.native_continuation_hash() == host.native_continuation_hash());
    // No maintenance fraction anywhere: the accessor stays silent.
    CHECK(!host.native_liquidation_price().has_value());
}

// A richer margin-free population — market, resting limit, resting stop,
// cancel, pyramided add, flatten, slippage, percent fee, lot cap — so every
// RequestOrigin::Host definition and every CommandEvent tag takes part in the
// digest, which stays where the pre-L4 tree left it: authorship folds nothing
// for a host request.
struct RichHost final : Host {
    int bars = 0;
    std::optional<no::RequestHandle> resting;
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        const int index = bars++;
        if (index == 0) {
            (void)put(*this, tx(10.0, "entry"));
            no::Request limit = reduce(2.0, "take");
            limit.trigger = no::Limit{104.0, false};
            const auto out = submit(limit);
            if (out.handle) resting = *out.handle;
        } else if (index == 1) {
            no::Request stop = reduce(3.0, "protect");
            stop.trigger = no::Stop{97.0};
            (void)put(*this, stop);
        } else if (index == 2) {
            if (resting) (void)cancel(*resting);
            (void)put(*this, tx(4.0, "add"));
        } else if (index == 3) {
            (void)put(*this, flat("exit"));
        }
    }
};

void neutral_rich_population() {
    auto s = margin_spec("l4-neutral-rich");
    s.initial_capital = 100000.0;
    s.slippage_ticks = 2;
    s.fee_kind = NativeFeeKind::Percent;
    s.fee_value = 0.001;
    s.initial_margin_fraction = 0.25;
    s.max_open_lots = 4;
    RichHost host;
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    const std::vector<Bar> bars = {
        ohlc(0, 100.0, 102.0, 99.0, 101.0, 5.0),
        ohlc(1, 101.0, 105.0, 96.0, 98.0, 7.0),
        ohlc(2, 98.0, 99.5, 93.0, 94.0, 3.0),
        ohlc(3, 94.0, 107.0, 94.0, 106.0, 9.0),
        ohlc(4, 106.0, 106.5, 103.0, 104.0, 2.0),
    };
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    CHECK(host.trade_count() == 4);
    near(host.physical_position().signed_units, 0.0);

    const auto digest = native_run_spec_digest(s);
    if (digest != kNeutralRichSpecDigest) {
        std::printf("  rich spec digest %llu, pinned %llu\n",
                    static_cast<unsigned long long>(digest),
                    static_cast<unsigned long long>(kNeutralRichSpecDigest));
    }
    CHECK(digest == kNeutralRichSpecDigest);
    auto stated = s;
    stated.margin.reset();
    CHECK(native_run_spec_digest(stated) == kNeutralRichSpecDigest);

    // In process, not against a constant: the same population under the same
    // spec with `margin` stated as absent books the same trades, the same flat
    // book and the same continuation identity.
    RichHost restated;
    REQUIRE(restated.configure_native(stated).status == NativeSetupStatus::Applied);
    restated.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(restated.last_error().empty());
    CHECK(restated.trade_count() == 4);
    near(restated.physical_position().signed_units, 0.0);
    CHECK(restated.native_continuation_hash() == host.native_continuation_hash());
}

// ------------------------------------------------------------------- 2
void per_side_initial_margin() {
    // initial_long 0.5 admits a 10-unit long (500 <= 1000); initial_short 2.0
    // refuses the same short (2000 > 1000).
    for (const double units : {10.0, -10.0}) {
        auto s = margin_spec(units > 0 ? "l4-init-long" : "l4-init-short");
        s.margin = model(0.5, 2.0, std::nullopt);
        MarginHost host;
        host.open_units = units;
        drive(host, s, twin_tape());
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        const auto rejects = events<no::MatchRejectedEvent>(host);
        if (units > 0) {
            CHECK(fills.size() == 1);
            CHECK(rejects.empty());
            near(host.physical_position().signed_units, 10.0);
        } else {
            CHECK(fills.empty());
            REQUIRE(rejects.size() == 1);
            CHECK(rejects.front().reason == no::MatchRejectReason::InitialMargin);
            near(host.physical_position().signed_units, 0.0);
        }
    }
}

// ------------------------------------------------------------------- 3
// "A later look that finds nothing missing leaves a waiting call as it is; one that finds something missing counts it anew."
void a_rounded_requirement_is_covered() {
    auto s = margin_spec("covered-to-ten-digits");
    s.margin = model(.5, .5, std::nextafter(.5, 1.));
    s.margin->check = NativeLiquidationCheck::PathAdverseExtremeMark;
    MarginHost host;
    host.open_units = 20;
    drive(host, s, {ohlc(0, 100, 100, 100, 100), ohlc(1, 100, 100, 100, 100)});
    CHECK(host.sizer_views.empty());
    CHECK(host.margin_calls.empty());
    CHECK(host.physical_position().signed_units == 20);
}

void count_steps_before_multiplying() {
    // A restore of 1.6 gives four steps. Below a step the call is
    // one whole unit, expressed in the book's steps.
    // derived from rule 18c: every size is cut down to whole units (1e-8 without a declared step), never rounded up.
    // On the .3 grid, convert the 20 - 3 remaining steps to units once (rule 18).
    struct Row { double capital, step, expected, remaining; };
    for (const Row row : {Row{220, 1, 4, 2}, Row{275, 1, 1, 5}, Row{295, 1, 1, 5},
                          Row{295, .3, .9, (17 * 30'000'000.0) * 1e-8}}) {
        auto s = margin_spec("shortage-in-steps");
        s.quantity_grid = row.step;
        s.initial_capital = row.capital;
        s.margin = model(.25, .25, .5, NativeLiquidationSizing::ShortfallMultiple, 4);
        s.margin->check = NativeLiquidationCheck::CalculationOnly;
        MarginHost host;
        host.open_units = 6;
        drive(host, s, {ohlc(0, 100, 100, 100, 100), ohlc(1, 100, 100, 100, 100)});
        const auto fills = liquidations(host);
        REQUIRE(fills.size() == 1);
        CHECK(fills.front().closed_units == row.expected);
        CHECK(host.physical_position().signed_units == row.remaining);
    }
}

void maintenance_breach_sizes_by_policy() {
    // 20 @ 100, capital 1000, maintenance 0.5.
    //   L        = (1000 - 20*100) / (20 * (0.5 - 1))            = 100
    //   mark     = adverse extreme of {101, 95, 96}              = 95
    //   equity   = 1000 + 20 * (95 - 100)                        = 900
    //   required = 20 * 95 * 0.5                                 = 950
    //   restore  = (950 - 900) / (95 * 0.5)                      = 20/19
    // derived from rule 18c: every size is cut down to whole units (1e-8 without a declared step), never rounded up.
    const double restore = 1.05263157;
    const double fourfold = 4.21052631;  // No declared grid: cut 4 * 20/19 once.
    struct Case {
        const char* key;
        NativeLiquidationSizing sizing;
        double multiple;
        double units;
    };
    const Case cases[] = {
        {"l4-restore", NativeLiquidationSizing::RestoreMinimum, 1.0, restore},
        {"l4-mult1", NativeLiquidationSizing::ShortfallMultiple, 1.0, restore},
        {"l4-mult4", NativeLiquidationSizing::ShortfallMultiple, 4.0, fourfold},
        {"l4-flatten", NativeLiquidationSizing::Flatten, 1.0, 20.0},
    };
    for (const auto& row : cases) {
        auto s = margin_spec(row.key);
        s.margin = model(0.5, 0.5, 0.5, row.sizing, row.multiple);
        MarginHost host;
        host.open_units = 20.0;
        drive(host, s, twin_tape());
        const auto rows = liquidations(host);
        CHECK(rows.size() == 1);
        if (rows.size() != 1) continue;
        // The reduction fills AT the liquidation level, not at the extreme it
        // was sized against: the account runs out of margin at 100.
        near(rows[0].resolved_price, 100.0);
        near(rows[0].closed_units, row.units);
        near(host.physical_position().signed_units, 20.0 - row.units);
        CHECK(host.margin_calls.size() == 1);
        if (host.margin_calls.size() == 1) {
            const auto& call = host.margin_calls[0];
            CHECK(call.side == no::Side::Long);
            near(call.mark, 100.0);
            near(call.units, row.units);
            near(call.position_before, 20.0);
            near(call.position_after, 20.0 - row.units);
        }
    }
}

// ------------------------------------------------------------------- 4
void liquidation_price_accessor() {
    auto s = margin_spec("l4-level");
    s.margin = model(0.5, 0.5, 0.5);
    MarginHost host;
    host.open_units = 20.0;
    drive(host, s, twin_tape());
    // Bar 0 opens flat; bar 1 opens on the untouched 20-unit book.
    CHECK(host.level_at_bar_open.size() == 2);
    if (host.level_at_bar_open.size() == 2) {
        CHECK(!host.level_at_bar_open[0].has_value());
        REQUIRE(host.level_at_bar_open[1].has_value());
        near(*host.level_at_bar_open[1], 100.0);
    }
    // derived from rule 18c: every size is cut down to whole units (1e-8 without a declared step), never rounded up.
    const double left = 18.94736843;  // 20 - 1.05263157, still at 100
    CHECK(host.level_at_calculation.size() == 2);
    if (host.level_at_calculation.size() == 2) {
        REQUIRE(host.level_at_calculation[1].has_value());
        near(*host.level_at_calculation[1], (1000.0 - left * 100.0) / (left * -0.5));
        CHECK(*host.level_at_calculation[1] < 100.0);
    }
}

void nearly_parallel_slopes() {
    auto s = margin_spec("near-full-maintenance");
    s.initial_capital = 101.0;
    s.margin = model(0.5, 0.5, std::nextafter(1.0, 2.0));
    MarginHost host;
    host.open_units = 1.0;
    drive(host, s, {ohlc(0, 100.0, 100.0, 100.0, 100.0)});
    REQUIRE(host.physical_position().signed_units == 1.0);
    // Equity exceeds the entry cost by 1; the slopes differ by 2^-52.
    CHECK(!host.native_liquidation_price());

    // The same entry cost, now at 100 per point. Scaling before
    // subtracting would put the first share just outside the cutoff.
    s.point_value = 100.0;
    const auto bar = ohlc(0, 1, 1, 1, 1);
    s.margin->maintenance_long = 0.999999999999;
    MarginHost inside;
    inside.open_units = 1.0;
    drive(inside, s, {bar});
    REQUIRE(inside.physical_position().signed_units == 1.0);
    CHECK(!inside.native_liquidation_price());

    // Just outside, the distance from one scales exactly.
    const double share = 0.9999999999989981;
    s.margin->maintenance_long = share;
    MarginHost outside;
    outside.open_units = 1.0;
    drive(outside, s, {bar});
    REQUIRE(outside.physical_position().signed_units == 1.0);
    CHECK(outside.native_liquidation_price() == (101.0 - 100.0) / (100.0 * (share - 1.0)));
}

// ------------------------------------------------------------------- 5
// A host fill between the arming and the trigger moves both the level and the
// units: the first kernel request is withdrawn under Superseded and exactly
// one kernel request is live at any moment.
void repriced_under_superseded() {
    auto s = margin_spec("l4-reprice");
    s.margin = model(0.5, 0.5, 0.5);
    MarginHost host;
    host.open_units = 20.0;
    host.bar_open = [](MarginHost& self) {
        if (self.bars != 1) return;   // only the bar after the entry
        const auto handle = put(self, reduce(1.0, "host-trim"));
        (void)handle;
    };
    drive(host, s, {ohlc(0, 100.0, 100.0, 100.0, 100.0), ohlc(1, 100.0, 101.0, 90.0, 91.0)});

    std::size_t accepted = 0;
    std::size_t terminal = 0;
    std::size_t superseded = 0;
    std::size_t peak_live = 0;
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* e = std::get_if<no::AcceptedEvent>(&*row.command)) {
            if (e->request().label != kLiquidationLabel) continue;
            ++accepted;
            peak_live = std::max(peak_live, accepted - terminal);
        } else if (const auto* e = std::get_if<no::CancelledEvent>(&*row.command)) {
            if (e->request().label != kLiquidationLabel) continue;
            ++terminal;
            if (e->reason == no::CancelReason::Superseded) ++superseded;
        } else if (const auto* e = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
            if (e->request().label != kLiquidationLabel || !e->terminal) continue;
            ++terminal;
        }
    }
    CHECK(accepted == 2);
    CHECK(superseded == 1);
    CHECK(peak_live == 1);
    // The surviving request is the re-priced one: 19 @ 100 breaches at 90 by
    // 19*90*0.5 - (1000 - 190) = 855 - 810 = 45, restoring 45/(90*0.5) = 1.0
    // unit. The sell stop starts from L = (1000 - 1900) / (19 * -0.5).
    const auto rows = liquidations(host);
    CHECK(rows.size() == 1);
    if (rows.size() == 1) {
        // expectation corrected: 94.73684210526316 -> 94.73, because rule 12a puts a sell stop on the harder, lower tick.
        near(rows[0].resolved_price, 9473 * s.price_tick);
        near(rows[0].closed_units, 1.0);
    }
}

// ------------------------------------------------------------------- 6
void host_override_wins() {
    auto s = margin_spec("l4-override");
    s.margin = model(0.5, 0.5, 0.5, NativeLiquidationSizing::ShortfallMultiple, 4.0);
    MarginHost host;
    host.open_units = 20.0;
    host.sizer = [](MarginHost&, const NativeMarginCallView& view) -> std::optional<double> {
        near(view.position.signed_units, 20.0);
        near(view.mark, 95.0);
        near(view.equity, 900.0);
        near(view.required, 950.0);
        return 7.0;
    };
    drive(host, s, twin_tape());
    const auto rows = liquidations(host);
    CHECK(rows.size() == 1);
    if (rows.size() == 1) near(rows[0].closed_units, 7.0);
    near(host.physical_position().signed_units, 13.0);
    CHECK(!host.sizer_views.empty());
}

void liquidation_remainder() {
    const double step = 0x1p-36;
    const double below = std::nextafter(20.0, 0.0);
    const auto check = [](std::optional<double> grid, double units, double left) {
        auto s = margin_spec("liquidation-remainder");
        s.margin = model(0.5, 0.5, 0.5);
        s.quantity_grid = grid;
        MarginHost host;
        host.open_units = 20.0;
        host.sizer = [units](MarginHost&, const NativeMarginCallView&) { return units; };
        drive(host, s, twin_tape());
        const auto rows = liquidations(host);
        REQUIRE(rows.size() == 1);
        CHECK(std::holds_alternative<no::Flatten>(rows[0].request().intent) == (left == 0.0));
        CHECK(host.physical_position().signed_units == left);
    };
    check(step, 20.0 - step, 0.0);
    check(step, below, 0.0); // same step count as the holding
    check(std::nullopt, below, 0.0);
}

// The ninth crossing at 48 shares the first eight fills' ordinal.
void successive_levels_on_one_leg() {
    auto s = margin_spec("successive-levels");
    s.initial_capital = 816;
    s.margin = model(0.5, 0.5, 0.5);
    MarginHost host;
    host.open_units = 17;
    host.sizer = [](MarginHost&, const NativeMarginCallView&) { return 1.0; };
    drive(host, s, {ohlc(0, 96, 96, 96, 96), ohlc(1, 98, 99, 45, 98)});
    REQUIRE(!host.margin_calls.empty());
    const auto ordinal = host.margin_calls.front().cursor.point.ordinal;
    std::size_t calls = 0;
    for (const auto& call : host.margin_calls)
        if (call.cursor.point.ordinal == ordinal) ++calls;
    CHECK(calls == 8);
    REQUIRE(host.sizer_views.size() > calls);
    // The look after the eighth fill still asks for a size. It is
    // the only look on this path that cannot submit its order.
    const auto& withdrawn = host.sizer_views[calls];
    CHECK(withdrawn.cursor.point.ordinal == ordinal);
    CHECK(withdrawn.position.signed_units == 9);
    std::size_t submitted = 0;
    for (const auto& order : events<no::AcceptedEvent>(host))
        if (order.definition->origin == no::RequestOrigin::KernelLiquidation) ++submitted;
    CHECK(submitted + 1 == host.sizer_views.size());
}

// ------------------------------------------------------------------- 7
void margin_call_follows_applied() {
    auto s = margin_spec("l4-order");
    s.margin = model(0.5, 0.5, 0.5, NativeLiquidationSizing::Flatten);
    MarginHost host;
    host.open_units = 20.0;
    drive(host, s, twin_tape());
    const auto rows = liquidations(host);
    REQUIRE(rows.size() == 1);
    REQUIRE(host.margin_calls.size() == 1);
    const auto applied_tag = "applied:" + std::to_string(rows[0].ordinal);
    const auto margin_tag = "margin:" + std::to_string(rows[0].ordinal);
    std::size_t applied_at = host.order.size();
    std::size_t margin_at = host.order.size();
    for (std::size_t i = 0; i < host.order.size(); ++i) {
        if (host.order[i] == applied_tag) applied_at = i;
        if (host.order[i] == margin_tag) margin_at = i;
    }
    CHECK(applied_at < host.order.size());
    CHECK(margin_at == applied_at + 1);
    CHECK(host.margin_calls[0].cursor == rows[0].cursor);
    CHECK(host.margin_calls[0].applied.ordinal == rows[0].ordinal);
}

// Derived from rule 21 (machine play); no TradingView reading
// 20 * 100 * 0.50000000001 rounds to the available 1000.
// A raw comparison would send a sale to the sizing hook.
void rounded_requirement_at_equity() {
    auto s = margin_spec("rounded-requirement");
    s.margin = model(0.5, 0.5, 0.50000000001, NativeLiquidationSizing::Flatten);
    s.margin->check = NativeLiquidationCheck::CalculationOnly;
    MarginHost host;
    host.open_units = 20;
    const auto flat = ohlc(0, 100, 100, 100, 100);
    drive(host, s, {flat, ohlc(1, 100, 100, 100, 100)});
    REQUIRE(host.bars == 2);
    CHECK(host.sizer_views.empty());
    CHECK(host.physical_position().signed_units == 20);
}

// ------------------------------------------------------------------- 8
void calculation_only_never_fills_mid_path() {
    auto s = margin_spec("l4-calc-only");
    auto m = model(0.5, 0.5, 0.5);
    m.check = NativeLiquidationCheck::CalculationOnly;
    s.margin = m;
    MarginHost host;
    host.open_units = 20.0;
    drive(host, s, twin_tape());
    const auto rows = liquidations(host);
    CHECK(rows.size() == 1);
    if (rows.size() == 1) {
        // The calculation mark is bar 1's close, not the level and not the
        // path's adverse extreme:
        //   equity(96) = 920, required = 20*96*0.5 = 960,
        //   restore    = 40 / (96 * 0.5) = 5/6
        // derived from rule 18c: every size is cut down to whole units (1e-8 without a declared step), never rounded up.
        near(rows[0].resolved_price, 96.0);
        near(rows[0].closed_units, 0.83333333);
        // "With orders on the close a second round follows at this price;"
        CHECK(rows[0].cursor.point.provenance == NativePriceProvenance::AfterCalculationClose);
    }
    // Nothing rested: no kernel request was ever cancelled or left working.
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* e = std::get_if<no::AcceptedEvent>(&*row.command)) {
            if (e->request().label != kLiquidationLabel) continue;
            CHECK(std::holds_alternative<no::Market>(e->request().trigger));
        }
    }
}

// ------------------------------------------------------------------- 9
// "Otherwise the orders wait for the next open, also a margin call that the account sends only now."
void late_shortage_waits_for_open() {
    auto s = margin_spec("late-shortage");
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.margin = model(.5, .5, .5, NativeLiquidationSizing::Flatten);
    s.margin->check = NativeLiquidationCheck::CalculationOnly;
    MarginHost host;
    host.open_units = 20;
    drive(host, s, {ohlc(0, 100, 100, 100, 100), ohlc(1, 100, 101, 95, 96),
                    ohlc(2, 98, 98, 98, 98)});
    const auto fills = liquidations(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills[0].cursor.point.interval_index == 2);
    CHECK(fills[0].resolved_price == 98);
}

void mutually_exclusive_configuration() {
    auto s = margin_spec("l4-conflict");
    s.initial_margin_fraction = 0.5;
    s.margin = model(0.5, 0.5, 0.5);
    MarginHost host;
    const auto setup = host.configure_native(s);
    CHECK(setup.status == NativeSetupStatus::Failed);
    CHECK(setup.validation.error == NativeRunSpecError::MarginModelConflict);
    CHECK(setup.validation.field == NativeRunSpecField::MarginModel);

    // Each spelling alone stays valid.
    auto only_scalar = margin_spec("l4-scalar");
    only_scalar.initial_margin_fraction = 0.5;
    MarginHost a;
    CHECK(a.configure_native(only_scalar).status == NativeSetupStatus::Applied);
    auto only_model = margin_spec("l4-model");
    only_model.margin = model(0.5, 0.5, 0.5);
    MarginHost b;
    CHECK(b.configure_native(only_model).status == NativeSetupStatus::Applied);

    // A margin-model side that declares NEITHER broker function is refused.
    // (Wave-4 ruling: a zero per-side fraction on its own is the
    // maintenance-only spelling, so this refusal is named for what is missing
    // -- the side states no requirement at all -- and no longer for the
    // number, which is a legal zero.)
    auto bad = margin_spec("l4-bad");
    auto bad_model = model(0.5, 0.5, std::nullopt);
    bad_model.initial_long = 0.0;
    bad.margin = bad_model;
    MarginHost c;
    const auto refused = c.configure_native(bad);
    CHECK(refused.status == NativeSetupStatus::Failed);
    CHECK(refused.validation.error == NativeRunSpecError::MarginSideUndeclared);
    CHECK(refused.validation.field == NativeRunSpecField::MarginInitial);
}

// --------------------------------------------------------------- WAVE-4
// Opening admission and liquidation are two different broker functions, and
// a side may declare either without the other. `initial_<side> == 0.0` is the
// maintenance-only spelling: the kernel enforces no opening requirement on
// that side -- at the candidate gate AND at L3b's placement gate, which is
// the site a candidate verdict cannot reach -- while the side keeps the
// kernel's liquidation in full.
no::Request sized_long(no::SizeBasis basis, const char* label) {
    no::Sized sized;
    sized.side = no::Side::Long;
    sized.basis = basis;
    sized.time = no::SizeTime::AtAcceptance;
    sized.price = no::SizePrice::Signal;
    no::Request out;
    out.intent = sized;
    out.label = label;
    return out;
}

void finished(const Host& host) {
    CHECK(host.last_error().empty());
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
}

void maintenance_only_model() {
    // 2 000 of notional on 1 000 of equity. A full per-side initial refuses
    // the frozen quantity at PLACEMENT: Sized{AtAcceptance} resolves its
    // units before any candidate exists, so AdmitWithHostMargin -- which is
    // a candidate verdict -- cannot reach this gate.
    auto gated = margin_spec("l4-mo-gated");
    gated.margin = model(1.0, 1.0, 0.25);
    Host refused;
    bool reached_refusal = false;
    auto status = no::SubmitStatus::Accepted;
    std::optional<no::RequestRejectReason> reason;
    refused.calculation = [&](Host& h) {
        if (reached_refusal) return;
        reached_refusal = true;
        const auto out = h.submit(sized_long(no::CashValue{2000.0}, "entry"));
        status = out.status;
        reason = out.reason;
    };
    run(refused, gated, {100.0, 100.0});
    finished(refused);
    CHECK(reached_refusal);
    CHECK(status == no::SubmitStatus::Rejected);
    REQUIRE(reason.has_value());
    CHECK(*reason == no::RequestRejectReason::PlacementAdmission);
    CHECK(events<no::ExecutionAppliedEvent>(refused).empty());

    // The same opening under the maintenance-only spelling is placed and
    // applied. Nothing else about the spec moves: same capital, same price,
    // same maintenance fraction.
    auto owned = margin_spec("l4-mo-owned");
    owned.margin = model(0.0, 0.0, 0.25);
    Host admitted;
    bool reached_opening = false;
    double opened = 0.0;
    admitted.calculation = [&](Host& h) {
        if (reached_opening) return;
        reached_opening = true;
        const auto out = h.submit(sized_long(no::CashValue{2000.0}, "entry"));
        CHECK(out.status == no::SubmitStatus::Accepted);
        REQUIRE(out.handle.has_value());
        opened = apply(h, *out.handle).opened_units;
    };
    run(admitted, owned, {100.0, 100.0});
    finished(admitted);
    CHECK(reached_opening);
    near(opened, 20.0);
    near(admitted.physical_position().signed_units, 20.0);
    CHECK(events<no::ExecutionAppliedEvent>(admitted).size() == 1);

    // The liquidation mechanism is untouched. The same tape, the same
    // maintenance fraction and the same sizing policy liquidate on the same
    // bar, at the same level, for the same units, whether the model states a
    // positive opening requirement or waives it.
    auto with_gate = margin_spec("l4-mo-twin");
    with_gate.margin = model(0.5, 0.5, 0.5, NativeLiquidationSizing::ShortfallMultiple, 4.0);
    MarginHost gated_twin;
    gated_twin.open_units = 20.0;
    drive(gated_twin, with_gate, twin_tape());

    auto without_gate = margin_spec("l4-mo-twin");
    without_gate.margin = model(0.0, 0.0, 0.5, NativeLiquidationSizing::ShortfallMultiple, 4.0);
    MarginHost maintenance_twin;
    maintenance_twin.open_units = 20.0;
    drive(maintenance_twin, without_gate, twin_tape());

    const auto gated_rows = liquidations(gated_twin);
    const auto waived_rows = liquidations(maintenance_twin);
    REQUIRE(gated_rows.size() == 1);
    REQUIRE(waived_rows.size() == 1);
    CHECK(waived_rows[0].cursor.point.interval_index
          == gated_rows[0].cursor.point.interval_index);
    near(waived_rows[0].closed_units, gated_rows[0].closed_units);
    near(waived_rows[0].resolved_price, gated_rows[0].resolved_price);
    near(maintenance_twin.physical_position().signed_units,
         gated_twin.physical_position().signed_units);
    // The solved level itself, sampled at every bar open and every
    // calculation, and the applied/margin interleaving around it.
    CHECK(maintenance_twin.level_at_bar_open == gated_twin.level_at_bar_open);
    CHECK(maintenance_twin.level_at_calculation == gated_twin.level_at_calculation);
    CHECK(maintenance_twin.order == gated_twin.order);
    CHECK(maintenance_twin.margin_calls.size() == gated_twin.margin_calls.size());
    CHECK(events<no::ExecutionAppliedEvent>(maintenance_twin).size()
          == events<no::ExecutionAppliedEvent>(gated_twin).size());

    // One side maintenance-only and the other fully margined is legal: the
    // two sides are independent declarations.
    auto mixed = margin_spec("l4-mo-mixed");
    mixed.margin = model(0.0, 0.5, 0.5);
    MarginHost mixed_host;
    CHECK(mixed_host.configure_native(mixed).status == NativeSetupStatus::Applied);

    // A side with neither function is still refused, and named for it, even
    // when the other side declares both.
    auto undeclared = margin_spec("l4-mo-undeclared");
    auto one_sided = model(0.0, 0.5, std::nullopt);
    one_sided.maintenance_short = 0.5;
    undeclared.margin = one_sided;
    MarginHost undeclared_host;
    const auto side_refusal = undeclared_host.configure_native(undeclared);
    CHECK(side_refusal.status == NativeSetupStatus::Failed);
    CHECK(side_refusal.validation.error == NativeRunSpecError::MarginSideUndeclared);
    CHECK(side_refusal.validation.field == NativeRunSpecField::MarginInitial);

    // A STATED initial is still a number: negative or non-finite is the
    // numeric refusal it always was, not the maintenance-only spelling.
    auto negative = margin_spec("l4-mo-negative");
    auto negative_model = model(0.5, 0.5, 0.5);
    negative_model.initial_long = -0.5;
    negative.margin = negative_model;
    MarginHost negative_host;
    const auto numeric_refusal = negative_host.configure_native(negative);
    CHECK(numeric_refusal.status == NativeSetupStatus::Failed);
    CHECK(numeric_refusal.validation.error == NativeRunSpecError::NotFinitePositive);
    CHECK(numeric_refusal.validation.field == NativeRunSpecField::MarginInitial);

    // Zero is a value the fold sees, not an absence: the two spellings are
    // different specs, and restating a positive initial changes nothing.
    auto folded = margin_spec("l4-mo-fold");
    folded.margin = model(0.5, 0.5, 0.5);
    auto waived = folded;
    waived.margin->initial_long = 0.0;
    waived.margin->initial_short = 0.0;
    CHECK(native_run_spec_digest(waived) != native_run_spec_digest(folded));
    auto restated = folded;
    restated.margin->initial_long = 0.5;
    restated.margin->initial_short = 0.5;
    CHECK(native_run_spec_digest(restated) == native_run_spec_digest(folded));
}

// ------------------------------------------------------------------ TWIN
// tests/test_margin_call_l4a.cpp::test_leveraged_long_adverse_low drives the
// SAME tape through the Pine adapter with margin_long = 50 %: 20 units opened
// at 100 on a process-orders-on-close bar, then O100 H101 L95 C96. The adapter
// books 4 * 1.05263157 units of "Margin call" at 95.
//
// On the same bar and side the native model without a declared grid
// multiplies before the cut and books the reduction at the liquidation level.
void twin_of_adapter_margin_call() {
    auto s = margin_spec("l4-twin");
    s.margin = model(0.5, 0.5, 0.5, NativeLiquidationSizing::ShortfallMultiple, 4.0);
    MarginHost host;
    host.open_units = 20.0;
    drive(host, s, twin_tape());
    const auto rows = liquidations(host);
    REQUIRE(rows.size() == 1);
    // Same bar as the adapter's row (entry bar + 1).
    CHECK(rows[0].cursor.point.interval_index == 1);
    // derived from rule 18c: every size is cut down to whole units (1e-8 without a declared step), never rounded up.
    const double closed = 4.21052631;  // 4 * (950 - 900) / (95 * 0.5)
    near(rows[0].closed_units, closed);
    near(host.physical_position().signed_units, 20.0 - closed);
    // Itemized difference: adapter 95.0 (adverse-extreme fill pricing, MG15),
    // kernel 100.0 (the liquidation level). L4b adds the period-mark check
    // that books the adapter's price instead, and it is opt-in: this default
    // model still rests at the level.
    near(rows[0].resolved_price, 100.0);
    CHECK(host.margin_calls.size() == 1);
    if (host.margin_calls.size() == 1) near(host.margin_calls[0].mark, 100.0);
    CHECK(s.margin->check == NativeLiquidationCheck::PathAdverseExtreme);
}

void full_cut_at_fractional_rate() {
    auto s = margin_spec("full-cut-at-fractional-rate");
    s.initial_capital = 3.075;
    s.quantity_grid = 1;
    s.margin = model(.25, .25, .5125, NativeLiquidationSizing::ShortfallMultiple, 4);
    s.margin->check = NativeLiquidationCheck::CalculationOnly;
    MarginHost host;
    host.open_units = 8;
    drive(host, s, {ohlc(0, 1, 1, 1, 1), ohlc(1, 1, 1, 1, 1),
                    ohlc(2, .46, .46, .46, .46)});
    // The rounded shortage of 1.025 buys two steps at .5125 each.
    const auto fills = liquidations(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].interval_index() == 1);
    CHECK(std::holds_alternative<no::Flatten>(fills[0].request().intent));
    CHECK(fills[0].closed_units == 8);
    CHECK(host.physical_position().signed_units == 0);

    // Four units remain after the first cut. At 24 the shortage
    // is two, less than a quarter of the twelve needed per unit.
    s.initial_capital = 350;
    s.margin->maintenance_long = .5;
    MarginHost partial;
    partial.open_units = 8;
    drive(partial, s, {ohlc(0, 100, 100, 100, 100), ohlc(1, 100, 100, 100, 100),
                       ohlc(2, 24, 24, 24, 24)});
    const auto cuts = liquidations(partial);
    REQUIRE(cuts.size() == 2);
    CHECK(cuts[0].interval_index() == 1);
    CHECK(cuts[0].resolved_price == 100);
    CHECK(cuts[0].closed_units == 4);
    CHECK(cuts[1].interval_index() == 2);
    CHECK(cuts[1].resolved_price == 24);
    CHECK(cuts[1].closed_units == 1);
    CHECK(partial.physical_position().signed_units == 3);
}

}  // namespace

int main() {
    test("full cut at a fractional rate", full_cut_at_fractional_rate);
    test("count steps before multiplying", count_steps_before_multiplying);
    test("rounded requirement", a_rounded_requirement_is_covered);
    test("late shortage", late_shortage_waits_for_open);
    test("neutral-without-margin", neutral_without_margin);
    test("neutral-rich-population", neutral_rich_population);
    test("per-side-initial-margin", per_side_initial_margin);
    test("maintenance-breach-sizing", maintenance_breach_sizes_by_policy);
    test("liquidation-price", liquidation_price_accessor);
    test("near-full-maintenance", nearly_parallel_slopes);
    test("repriced-superseded", repriced_under_superseded);
    test("host-override", host_override_wins);
    test("liquidation-remainder", liquidation_remainder);
    test("successive-levels", successive_levels_on_one_leg);
    test("margin-call-order", margin_call_follows_applied);
    test("rounded-requirement", rounded_requirement_at_equity);
    test("calculation-only", calculation_only_never_fills_mid_path);
    test("configuration-conflict", mutually_exclusive_configuration);
    test("maintenance-only-model", maintenance_only_model);
    test("twin-adapter-margin-call", twin_of_adapter_margin_call);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
