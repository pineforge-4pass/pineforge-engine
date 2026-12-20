// A host can let slippage carry a fill through its limit.
//
// Nothing here reaches a source or compat header: this TU builds and runs in
// the kernel-only profile.
#include "native_current_fixture.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

Bar ohlc(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, T + static_cast<int64_t>(index) * 60000};
}

// A host that submits one priced opening at its first calculation and keeps
// every terms consultation the kernel makes, so the candidate's price kind
// (the level, or the print) and the kernel's default resolved price are
// visible. `terms_offset` makes it answer a price of its own.
struct LimitHost : Host {
    double units = 0.0;
    no::Limit limit;
    std::optional<double> terms_offset;
    mutable std::vector<NativeExecutionTermsFacts> consulted;

    no::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        consulted.push_back(facts);
        no::ExecutionTerms terms = Host::resolve_execution_terms(facts);
        if (terms_offset) terms.resolved_price = facts.default_resolved_price + *terms_offset;
        return terms;
    }
};

NativeRunSpec limit_spec(const char* key, std::uint32_t slippage_ticks) {
    NativeRunSpec s = spec(key, 0.0);
    s.price_tick = 0.25;
    s.slippage_ticks = slippage_ticks;
    return s;
}

// Run one tape: a flat bar at 100 whose calculation submits the limit, then
// `second`, whose path is what the limit meets.
void drive(LimitHost& h, const NativeRunSpec& s, const Bar& second) {
    h.calculation = [](Host& host) {
        auto& self = static_cast<LimitHost&>(host);
        if (self.calculations - 1 != 0) return;
        no::Request request = tx(self.units, "touch");
        request.trigger = self.limit;
        put(self, request);
    };
    const std::vector<Bar> bars = {ohlc(0, 100.0, 100.0, 100.0, 100.0), second};
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    h.run(bars.data(), static_cast<int>(bars.size()));
    completed(h);
}

struct Side {
    const char* name;
    double units;      // +1 buys, -1 sells
    double level;
    Bar crossing;      // reaches the level on the path, opens on the far side
    Bar gap;           // opens one tick inside the region
    Bar untouched;     // extreme one tick short of the level
    double raw_gap;    // the gap open
    double carried;
    double gap_carried;
};

const Side kSides[] = {
    {"buy", +1.0, 98.0,
     ohlc(1, 100.0, 101.0, 95.0, 99.0),
     ohlc(1, 97.75, 99.0, 97.5, 98.5),
     ohlc(1, 100.0, 101.0, 98.25, 99.0),
     97.75, 98.5, 98.25},
    {"sell", -1.0, 102.0,
     ohlc(1, 100.0, 105.0, 99.0, 101.0),
     ohlc(1, 102.25, 102.5, 101.0, 101.5),
     ohlc(1, 100.0, 101.75, 99.0, 101.0),
     102.25, 101.5, 101.75},
};

struct Outcome {
    std::vector<no::ExecutionAppliedEvent> fills;
    std::vector<no::MatchRejectedEvent> rejects;
    std::vector<NativeExecutionTermsFacts> consulted;
    std::vector<NativeOpenLot> lots;
    NativePhysicalPosition position;
    std::size_t working = 0;
    std::uint64_t continuation = 0;
    std::uint64_t broker = 0;
};

Outcome run_side(const Side& side, const Bar& second, bool fill_through,
                 std::uint32_t slippage_ticks, std::optional<double> terms_offset = std::nullopt) {
    LimitHost h;
    h.units = side.units;
    h.limit = no::Limit{side.level, fill_through};
    h.terms_offset = terms_offset;
    const std::string key = std::string("p5-fill-through-") + side.name;
    drive(h, limit_spec(key.c_str(), slippage_ticks), second);
    Outcome out;
    out.fills = events<no::ExecutionAppliedEvent>(h);
    out.rejects = events<no::MatchRejectedEvent>(h);
    out.consulted = h.consulted;
    out.lots = h.native_open_lots(second.close);
    out.position = h.physical_position();
    out.working = h.native_working_requests().size();
    out.continuation = h.native_continuation_hash();
    out.broker = h.broker_state_hash();
    return out;
}

// One fill, from the request the host submitted, booked at `resolved` from
// the modeled `raw` price; the book holds exactly that lot at that price.
void one_fill(const Outcome& out, const Side& side, double raw, double resolved,
              no::NativeCandidatePriceKind kind) {
    REQUIRE(out.fills.size() == 1);
    const auto& fill = out.fills[0];
    CHECK(fill.request().label == "touch");
    CHECK(fill.raw_price == raw);
    CHECK(fill.resolved_price == resolved);
    near(fill.opened_units, side.units);
    CHECK(fill.closed_units == 0.0);
    CHECK(out.rejects.empty());
    CHECK(out.working == 0);
    REQUIRE(out.consulted.size() == 1);
    const auto& facts = out.consulted[0];
    CHECK(facts.price_kind == kind);
    CHECK(facts.is_buy == (side.units > 0.0));
    CHECK(facts.raw_price == raw);
    CHECK(facts.trigger_level.has_value() && *facts.trigger_level == side.level);
    CHECK(out.position.lot_count == 1);
    CHECK(out.position.signed_units == side.units);
    CHECK(out.position.average_price == resolved);
    REQUIRE(out.lots.size() == 1);
    CHECK(out.lots[0].entry_price == resolved);
    CHECK(out.lots[0].signed_units == side.units);
    CHECK(out.lots[0].entry_label == "touch");
}

void crossing_is_capped_or_carried() {
    for (const auto& side : kSides) {
        scenario = side.name;
        const Outcome bounded = run_side(side, side.crossing, false, 2);
        const Outcome through = run_side(side, side.crossing, true, 2);
        one_fill(bounded, side, side.level, side.level, no::NativeCandidatePriceKind::TriggerLevel);
        one_fill(through, side, side.level, side.carried, no::NativeCandidatePriceKind::TriggerLevel);
        CHECK(bounded.consulted[0].default_resolved_price == side.level);
        CHECK(through.consulted[0].default_resolved_price == side.carried);
        // The continuation carries the open lot's booked price.
        CHECK(bounded.continuation != through.continuation);
        CHECK(bounded.broker != through.broker);
    }
}

void gap_open_books_the_print() {
    for (const auto& side : kSides) {
        scenario = side.name;
        const Outcome bounded = run_side(side, side.gap, false, 2);
        const Outcome through = run_side(side, side.gap, true, 2);
        // derived from rule 13: limits have no slippage.
        // expectation corrected: 98 -> 97.75 and 102 -> 102.25, because the better open sets both prices.
        one_fill(bounded, side, side.raw_gap, side.raw_gap, no::NativeCandidatePriceKind::PointPrice);
        one_fill(through, side, side.raw_gap, side.gap_carried,
                 no::NativeCandidatePriceKind::PointPrice);
        CHECK(bounded.consulted[0].default_resolved_price == side.raw_gap);
        CHECK(through.consulted[0].default_resolved_price == side.gap_carried);
        CHECK(bounded.continuation != through.continuation);
        CHECK(bounded.broker != through.broker);
    }
}

// Leave more room than the two ticks so the cap cannot hide a slipped quote.
void better_open_with_slippage() {
    struct Row {
        const char* name;
        double units;
        no::Trigger trigger;
        double call;
        double open;
        double expected;
    };
    const Row rows[] = {
        {"buy limit", 1, no::Limit{100}, 101, 98, 98},
        {"buy through", 1, no::Limit{100, true}, 101, 98, 98.5},
        {"sell limit", -1, no::Limit{100}, 99, 102, 102},
        {"sell through", -1, no::Limit{100, true}, 99, 102, 101.5},
        {"armed buy limit", 1, no::StopLimit{98, 100}, 95, 98, 98},
    };
    auto setup = limit_spec("better-open", 2);
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    for (const auto& row : rows) {
        scenario = row.name;
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, {no::Transact{row.units}, "gap", "", row.trigger});
        };
        run(host, setup, {row.call, row.open});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Open);
        CHECK(fills[0].raw_price == row.open);
        CHECK(fills[0].resolved_price == row.expected);
    }
}

// 3. The level still gates: a path that stops one tick short of it fills
//    nothing on either host, consults no terms, and leaves the request
//    working. The two books are the same empty book; the identities differ,
//    because the flag is folded whether or not it ever mattered.
void untouched_level_gates_both() {
    for (const auto& side : kSides) {
        scenario = side.name;
        const Outcome bounded = run_side(side, side.untouched, false, 2);
        const Outcome through = run_side(side, side.untouched, true, 2);
        for (const Outcome* out : {&bounded, &through}) {
            CHECK(out->fills.empty());
            CHECK(out->rejects.empty());
            CHECK(out->consulted.empty());
            CHECK(out->lots.empty());
            CHECK(out->position.lot_count == 0);
            CHECK(out->working == 1);
        }
        // The flag is folded whether or not it ever mattered: the working
        // request is broker state, so both identities differ over the same
        // empty book.
        CHECK(bounded.continuation != through.continuation);
        CHECK(bounded.broker != through.broker);
    }
}

// 4. Without slippage there is nothing to carry: both hosts book the level
//    and the same lot. The opt-in changes no price on its own.
void zero_slippage_books_the_level_on_both() {
    for (const auto& side : kSides) {
        scenario = side.name;
        const Outcome bounded = run_side(side, side.crossing, false, 0);
        const Outcome through = run_side(side, side.crossing, true, 0);
        one_fill(bounded, side, side.level, side.level, no::NativeCandidatePriceKind::TriggerLevel);
        one_fill(through, side, side.level, side.level, no::NativeCandidatePriceKind::TriggerLevel);
        CHECK(bounded.lots[0].entry_incarnation == through.lots[0].entry_incarnation);
        CHECK(bounded.lots[0].entry_time_ms == through.lots[0].entry_time_ms);
        CHECK(bounded.position.average_price == through.position.average_price);
        // Same book, different ledger: the filled request's definition still
        // carried the flag in the command history.
        // expectation corrected: continuation != and broker != -> both ==,
        // because v19 folds live state only (native-consumer/v9): the ledger
        // is a readback, and the two hosts' states are the same state.
        CHECK(bounded.continuation == through.continuation);
        CHECK(bounded.broker == through.broker);
    }
}

// 5. The bound is re-checked after the host's own terms. A host that answers
//    a price past the level is refused with InvalidTerms on a bounded limit —
//    the request ends there, nothing fills — and is booked verbatim on a
//    fill-through one. The buy answers 99 against 98, the sell 101 against
//    102 (default + 1 and default - 1: the adverse direction of each side).
void host_terms_past_the_level() {
    for (const auto& side : kSides) {
        scenario = side.name;
        const double offset = side.units > 0.0 ? 1.0 : -1.0;
        const double answered = side.level + offset;
        const Outcome bounded = run_side(side, side.crossing, false, 0, offset);
        const Outcome through = run_side(side, side.crossing, true, 0, offset);

        CHECK(bounded.fills.empty());
        REQUIRE(bounded.rejects.size() == 1);
        CHECK(bounded.rejects[0].reason == no::MatchRejectReason::InvalidTerms);
        CHECK(bounded.rejects[0].request().label == "touch");
        REQUIRE(bounded.rejects[0].attempted_terms.has_value());
        CHECK(bounded.rejects[0].attempted_terms->resolved_price == answered);
        REQUIRE(bounded.consulted.size() == 1);
        CHECK(bounded.consulted[0].default_resolved_price == side.level);
        CHECK(bounded.lots.empty());
        CHECK(bounded.position.lot_count == 0);
        CHECK(bounded.working == 0);

        one_fill(through, side, side.level, answered, no::NativeCandidatePriceKind::TriggerLevel);
        CHECK(through.consulted[0].default_resolved_price == side.level);
    }
}

// "A touch that isn't enough leaves no trace."
void opening_needs_the_full_depth() {
    for (const auto& side : kSides) {
        LimitHost h;
        h.set_syminfo_metadata("pricescale", 4);
        h.units = side.units;
        h.limit = no::Limit{side.level};
        auto setup = limit_spec("opening-depth", 0);
        setup.limit_fill_penetration_ticks = 2;
        drive(h, setup, side.gap);
        const auto fills = events<no::ExecutionAppliedEvent>(h);
        REQUIRE(fills.size() == 1);
        CHECK(fills[0].cursor.point.path_phase ==
              (side.units > 0 ? NativePathPhase::Low : NativePathPhase::High));
        CHECK(fills[0].resolved_price == side.level);
    }
}

// "Everything counts in ticks, `floor(price / tick + 0.5)`, the fills too."
void opening_uses_the_nearest_tick() {
    LimitHost h;
    h.set_syminfo_metadata("pricescale", 1);
    h.units = 1;
    h.limit = no::Limit{12};
    auto setup = limit_spec("opening-tick", 0);
    setup.price_tick = 1;
    setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    setup.grid_rounding = NativeGridRounding::Directional;
    drive(h, setup, ohlc(1, 10.8, 11, 10, 11));
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 1);
    // derived from the declared-tick rule: 10.8 is nearer to 11.
    CHECK(fills[0].resolved_price == 11);
}

// "But if it lies hardly past a tick, it stands on that tick."
void fractional_limit_waits_for_its_tick() {
    LimitHost h;
    h.set_syminfo_metadata("pricescale", 1);
    h.units = 1;
    h.limit = no::Limit{10.8};
    auto setup = limit_spec("fractional-level", 0);
    setup.price_tick = 1;
    drive(h, setup, ohlc(1, 12, 13, 10.6, 12));
    const auto crossed = events<no::ExecutionAppliedEvent>(h);
    // derived from the declared-tick rule: low 11 does not reach limit 10.
    CHECK(crossed.empty());
    CHECK(h.native_working_requests().size() == 1);
    // "Everything counts in ticks, `floor(price / tick + 0.5)`, the fills too."
    LimitHost reached;
    reached.set_syminfo_metadata("pricescale", 1);
    reached.units = 1;
    reached.limit = no::Limit{10.8};
    drive(reached, setup, ohlc(1, 12, 13, 10.4, 12));
    const auto fills = events<no::ExecutionAppliedEvent>(reached);
    REQUIRE(fills.size() == 1);
    // derived from the declared-tick rule: low 10 reaches limit 10.
    CHECK(fills[0].resolved_price == 10);

    // derived from the declared-tick rule: a tick alone sets the same level.
    LimitHost raw;
    raw.units = 1;
    raw.limit = no::Limit{10.8};
    drive(raw, setup, ohlc(1, 12, 13, 10.6, 12));
    const auto unscaled = events<no::ExecutionAppliedEvent>(raw);
    CHECK(unscaled.empty());
    CHECK(raw.native_working_requests().size() == 1);
    CHECK(events<no::MatchRejectedEvent>(raw).empty());
}

// Recorded on TradingView (2026-12-15): a level within the declared allowance stands on the tick.
void declared_price_step_places_the_stop() {
    struct Scaled : Host {
        Scaled() { set_syminfo_metadata("pricescale", 4); }
    } h;
    auto s = limit_spec("declared-scale", 0);
    h.calculation = [](Host& b) {
        if (b.calculations == 1) put(b, {no::Transact{1}, "buy", "", no::Stop{10.0001}});
    };
    run(h, s, {9, 10.1});
    completed(h);
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].resolved_price == 10);

    // Synthetic control: 10.1 reaches 10, then the next bar reaches 10.25.
    const auto unscaled = [&](double level, int bar, double expected) {
        Host raw;
        raw.calculation = [level](Host& b) {
            if (b.calculations == 1) put(b, {no::Transact{1}, "buy", "", no::Stop{level}});
        };
        run(raw, s, {9, 10.1, 10.25});
        completed(raw);
        const auto stops = events<no::ExecutionAppliedEvent>(raw);
        REQUIRE(stops.size() == 1);
        CHECK(stops[0].interval_index() == bar);
        CHECK(stops[0].resolved_price == expected);
    };
    constexpr double last = 10 + 1e-6;
    unscaled(last, 1, 10);
    // expectation corrected: 10 on bar 1 -> 10.25 on bar 2, because without a declared scale the engine counts in the tick's decimals (main's form for a tick without a declared scale).
    unscaled(std::nextafter(last, 11.0), 2, 10.25);

    // "But if it lies hardly past a tick, it stands on that tick."
    // A move count alone also leaves the stop and opening raw.
    Host pair;
    pair.set_syminfo_metadata("minmove", 1);
    s.price_tick = 1;
    pair.calculation = [](Host& b) {
        if (b.calculations == 1) put(b, {no::Transact{1}, "pair", "", no::StopLimit{10.005, 11}});
    };
    run(pair, s, {9, 10.1});
    completed(pair);
    const auto paired = events<no::ExecutionAppliedEvent>(pair);
    REQUIRE(paired.size() == 1);
    CHECK(paired[0].resolved_price == 10); // derived from the declared-tick rule
}

// "at its own price, if the price stands exactly n ticks beyond it;"
void exact_depth_at_activation() {
    Host host;
    auto s = limit_spec("armed-depth", 1);
    s.price_tick = 1;
    s.limit_fill_penetration_ticks = 2;
    host.calculation = [](Host& h) {
        if (h.calculations == 1)
            put(h, {no::Transact{1}, "armed", "", no::StopLimit{98, 100}});
    };
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    const Bar bars[]{ohlc(0, 95, 95, 95, 95), ohlc(1, 95, 103, 94, 102)};
    host.run(bars, 2);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].resolved_price == 100);
    CHECK(fills[0].cursor.point.path_phase == NativePathPhase::High);
}

// Recorded on TradingView (2026-12-15): a jump to the chart close pays the close even at exact depth.
void closing_jump_books_exact_depth() {
    Host h;
    auto s = limit_spec("closing-depth", 0);
    s.input_tf = s.script_tf = "2";
    s.price_tick = 1;
    s.limit_fill_penetration_ticks = 2;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    IntrabarPath::lower_tf lower;
    lower.tf = "1";
    lower.bars = {ohlc(0, 105, 106, 101, 102)};
    s.intrabar.value = lower;
    h.beginning = [](Host& b) {
        put(b, {no::Transact{1}, "buy", "", no::Limit{100}});
    };
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    const auto chart = ohlc(0, 105, 106, 98, 98);
    h.run(&chart, 1);
    completed(h);
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Close);
    CHECK(fills[0].raw_price == 98);
    CHECK(fills[0].resolved_price == 98);
}

// "But if it lies hardly past a tick, it stands on that tick."
// derived from the declared-tick rule: only 10.995 stays on 11.
void placement_keeps_the_working_level() {
    for (const double start : {10., 12.}) {
        Host h;
        h.set_syminfo_metadata("pricescale", 1);
        auto s = limit_spec("placement-level", 0);
        s.price_tick = 1;
        s.close_execution = NativeCloseExecution::NextEligiblePoint;
        h.calculation = [start](Host& b) {
            if (b.calculations != 1) return;
            put(b, {no::Transact{1}, "level", "", no::Limit{start == 10 ? 10.8 : 10.995}});
        };
        run(h, s, {start, 11});
        completed(h);
        const auto fills = events<no::ExecutionAppliedEvent>(h);
        const std::size_t expected = start == 12;
        CHECK(fills.size() == expected);
        CHECK(h.native_working_requests().size() == 1 - expected);
        for (const auto& fill : fills) CHECK(fill.resolved_price == 11);
    }
}

}  // namespace

int main() {
    test("declared price step places the stop", declared_price_step_places_the_stop);
    test("exact depth at activation", exact_depth_at_activation);
    test("exact depth at the closing jump", closing_jump_books_exact_depth);
    test("placement keeps the working level", placement_keeps_the_working_level);
    test("fractional limit waits for its tick", fractional_limit_waits_for_its_tick);
    test("crossing-is-capped-or-carried", crossing_is_capped_or_carried);
    test("opening depth", opening_needs_the_full_depth);
    test("opening tick", opening_uses_the_nearest_tick);
    test("gap-open-books-the-print", gap_open_books_the_print);
    test("better open with slippage", better_open_with_slippage);
    test("untouched-level-gates-both", untouched_level_gates_both);
    test("zero-slippage-books-the-level-on-both", zero_slippage_books_the_level_on_both);
    test("host-terms-past-the-level", host_terms_past_the_level);
    std::printf("test_native_limit_fill_through: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
