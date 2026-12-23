// A host can let slippage carry a fill through its limit.
//
// Nothing here reaches a source or compat header: this TU builds and runs in
// the kernel-only profile.
#include "native_current_fixture.hpp"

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
        // "Its bound ... caps the resolved fill at the level after slippage" (native-engine.md):
        // 97.75 + 0.50 = 98.25 is held at 98, 102.25 - 0.50 = 101.75 at 102.
        // expectation corrected: 97.75 -> 98 and 102.25 -> 102, because a bounded limit takes slippage.
        one_fill(bounded, side, side.raw_gap, side.level, no::NativeCandidatePriceKind::PointPrice);
        one_fill(through, side, side.raw_gap, side.gap_carried,
                 no::NativeCandidatePriceKind::PointPrice);
        CHECK(bounded.consulted[0].default_resolved_price == side.level);
        CHECK(through.consulted[0].default_resolved_price == side.gap_carried);
        CHECK(bounded.continuation != through.continuation);
        CHECK(bounded.broker != through.broker);
    }
}

// Leave more room than the two ticks so the cap cannot hide a slipped quote:
// 98 + 0.50 = 98.50 and 102 - 0.50 = 101.50 are still better than 100.
// Without slippage every row books its opening price.
void better_open_with_slippage() {
    struct Row {
        const char* name;
        double units;
        no::Trigger trigger;
        double call;
        double open;
        double expected;
    };
    // expectation corrected: 98 -> 98.5 and 102 -> 101.5 without fill_through, because the bound
    // "caps the resolved fill at the level after slippage" (native-engine.md) and takes none away.
    const Row rows[] = {
        {"buy limit", 1, no::Limit{100}, 101, 98, 98.5},
        {"buy through", 1, no::Limit{100, true}, 101, 98, 98.5},
        {"sell limit", -1, no::Limit{100}, 99, 102, 101.5},
        {"sell through", -1, no::Limit{100, true}, 99, 102, 101.5},
        {"armed buy limit", 1, no::StopLimit{98, 100}, 95, 98, 98.5},
        {"armed sell limit", -1, no::StopLimit{102, 100}, 105, 102, 101.5},
    };
    for (const auto& row : rows) for (const std::uint32_t ticks : {0u, 2u}) {
        scenario = row.name;
        auto setup = limit_spec("better-open", ticks);
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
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
        CHECK(fills[0].resolved_price == (ticks ? row.expected : row.open));
    }
}

// From 100, with two ticks of 0.01. An opening past the level pays them:
// 107.50 - 0.02 = 107.48 and 92.50 + 0.02 = 92.52. A level reached on the way
// would book 103.98 and 96.02, so the bound holds 104 and 96.
void take_profit_with_slippage() {
    struct Row {
        const char* name;
        double units;
        double level;
        Bar next;
        double raw;
        double expected;
    };
    const Row rows[] = {
        {"long take-profit past an opening", 1, 104, ohlc(1, 107.5, 108, 107, 107.5), 107.5, 107.48},
        {"long take-profit on the way", 1, 104, ohlc(1, 101, 105, 100.5, 104.5), 104, 104},
        {"short take-profit past an opening", -1, 96, ohlc(1, 92.5, 93, 92, 92.5), 92.5, 92.52},
        {"short take-profit on the way", -1, 96, ohlc(1, 99, 99.5, 95, 95.5), 96, 96},
    };
    for (const auto& row : rows) {
        scenario = row.name;
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            apply(h, put(h, tx(row.units)));
            auto take = reduce(1, "take");
            take.trigger = no::Limit{row.level};
            put(h, take);
        };
        auto setup = spec("take-profit");
        setup.slippage_ticks = 2;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        const Bar bars[]{ohlc(0, 100, 100, 100, 100), row.next};
        host.run(bars, 2);
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 2);
        CHECK(fills[1].request().label == "take" && fills[1].interval_index() == 1);
        near(fills[1].raw_price, row.raw);
        near(fills[1].resolved_price, row.expected);
        REQUIRE(host.rows().size() == 1);
        near(host.rows()[0].exit_price, row.expected);
    }
}

// The price already stands at 100 when the calculation at the close sends the
// limit. It trades at the next opening, two ticks of 0.25 worse and never past
// its level. A current execution takes market orders only, so it and its preview
// refuse the limit and leave it to that opening.
void reached_when_sent() {
    struct Row {
        const char* name;
        double units;
        double level;
        double expected;
    };
    const Row rows[] = {
        {"buy limit with room", 1, 101, 100.5},
        {"buy limit one tick away", 1, 100.25, 100.25},
        {"sell limit with room", -1, 99, 99.5},
        {"sell limit one tick away", -1, 99.75, 99.75},
    };
    for (const auto& row : rows) {
        scenario = row.name;
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            const auto sent = put(h, {no::Transact{row.units}, "reached", "", no::Limit{row.level}});
            CHECK(h.inspect_current_execution(command(sent)).refusal
                  == NativeCurrentRefusal::UnsupportedRequest);
            const auto now = h.execute_current(command(sent));
            REQUIRE(std::holds_alternative<NativeCurrentRefusal>(now));
            CHECK(std::get<NativeCurrentRefusal>(now) == NativeCurrentRefusal::UnsupportedRequest);
        };
        run(host, limit_spec("reached-when-sent", 2), {100, 100});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        // "Behind a bar's closing calculation only market orders trade: an order at a price
        // has its first turn at the next opening" (docs/pages/native-engine.md).
        // expectation corrected: bar 0 -> 1, because the round behind the calculation is
        // for market orders alone.
        CHECK(fills[0].interval_index() == 1);
        CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Open);
        CHECK(fills[0].raw_price == 100);
        CHECK(fills[0].resolved_price == row.expected);
    }
}

// The slipped price sizes the entry and is the price it is booked at:
// 982 / 98.50 = 9.97 gives 9 whole units, where 982 / 98 would give 10;
// 1017 / 101.50 = 10.02 gives 10, where 1017 / 102 would give 9.
void cash_buys_at_the_slipped_price() {
    struct Row {
        const char* name;
        no::Side side;
        double cash;
        double call;
        double open;
        double units;
        double expected;
    };
    const Row rows[] = {
        {"cash buys at a limit", no::Side::Long, 982, 101, 98, 9, 98.5},
        {"cash sells at a limit", no::Side::Short, 1017, 99, 102, -10, 101.5},
    };
    for (const auto& row : rows) {
        scenario = row.name;
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            no::Sized sized{row.side, no::CashValue{row.cash}};
            sized.time = no::SizeTime::AtMatch;
            put(h, {sized, "cash", "", no::Limit{100}});
        };
        auto setup = limit_spec("cash-at-a-limit", 2);
        setup.quantity_grid = 1;
        run(host, setup, {row.call, row.open});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        CHECK(fills[0].raw_price == row.open);
        CHECK(fills[0].resolved_price == row.expected);
        CHECK(fills[0].opened_units == row.units);
        const auto position = host.physical_position();
        CHECK(position.signed_units == row.units);
        CHECK(position.average_price == row.expected);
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

// The opening is one tick past the level where two are asked of a bar's way. "An opening
// that has reached the limit trades it at that price" (native_run_spec.hpp).
// expectation corrected: the way, at the level of 98 (102), -> the opening, at 97.75
// (102.25), as in version 1.16.0.
void opening_needs_no_depth() {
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
        CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Open);
        CHECK(fills[0].resolved_price == side.raw_gap);
    }
}

// "`Directional` rounds toward the region the order needs: a buy limit down"
// (native-engine.md, "Price grid").
void opening_uses_the_tick_on_the_limits_side() {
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
    // expectation corrected: 11 -> 10, because the fill takes the lower tick again, as in 1.16.0,
    // and not the nearest one.
    CHECK(fills[0].resolved_price == 10);
}

// "A resting level works at the tick its order needs: ... down for a sell stop or a buy limit"
// (native-engine.md, "Price grid"), in a run that puts its levels on the grid.
void fractional_limit_waits_for_its_tick() {
    LimitHost h;
    h.set_syminfo_metadata("pricescale", 1);
    h.units = 1;
    h.limit = no::Limit{10.8};
    auto setup = limit_spec("fractional-level", 0);
    setup.price_tick = 1;
    setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    drive(h, setup, ohlc(1, 12, 13, 10.6, 12));
    const auto crossed = events<no::ExecutionAppliedEvent>(h);
    // derived from the declared-tick rule: low 11 does not reach limit 10.
    CHECK(crossed.empty());
    CHECK(h.native_working_requests().size() == 1);
    // "A print counts at its nearest tick with `HalfUp`" (native-engine.md, "Price grid").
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

// "Every other level goes to the next tick the way its order needs, but for a billionth of a tick"
// (native-engine.md, "Levels on the tick"). What the instrument declares about its price step
// plays no part for a program.
void price_tick_alone_places_the_stop() {
    auto s = limit_spec("tick-alone", 0);
    s.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    // Synthetic control: 10.1 counts as 10, then the next bar reaches 10.25.
    const auto stop = [&](bool declared, double level, int bar, double expected) {
        Host h;
        if (declared) h.set_syminfo_metadata("pricescale", 4);
        h.calculation = [level](Host& b) {
            if (b.calculations == 1) put(b, {no::Transact{1}, "buy", "", no::Stop{level}});
        };
        run(h, s, {9, 10.1, 10.25});
        completed(h);
        const auto stops = events<no::ExecutionAppliedEvent>(h);
        REQUIRE(stops.size() == 1);
        CHECK(stops[0].interval_index() == bar);
        CHECK(stops[0].resolved_price == expected);
    };
    for (const bool declared : {false, true}) {
        // Half a billionth of a tick past 10 is the tick 10, two billionths are the tick 10.25.
        stop(declared, 10 + 1.25e-10, 1, 10);
        stop(declared, 10 + 5e-10, 2, 10.25);
        // expectation corrected: 10 on bar 1 -> 10.25 on bar 2 for both levels, because only a
        // billionth of a tick is left out of account, whatever the scale says. As in version 1.16.0.
        stop(declared, 10 + 1e-6, 2, 10.25);
        stop(declared, 10.0001, 2, 10.25);
    }

    // A move count alone changes nothing either: 10.005 works at 11, which bar 2 opens at.
    // expectation corrected: 10 on bar 1 -> 11 on bar 2, because of the same billionth.
    Host pair;
    pair.set_syminfo_metadata("minmove", 1);
    s.price_tick = 1;
    pair.calculation = [](Host& b) {
        if (b.calculations == 1) put(b, {no::Transact{1}, "pair", "", no::StopLimit{10.005, 11}});
    };
    run(pair, s, {9, 10.1, 11});
    completed(pair);
    const auto paired = events<no::ExecutionAppliedEvent>(pair);
    REQUIRE(paired.size() == 1);
    CHECK(paired[0].interval_index() == 2);
    CHECK(paired[0].resolved_price == 11);
}

// "Not asked ... of a stop-limit" (native_run_spec.hpp).
void no_depth_at_activation() {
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
    // expectation corrected: 100 -> 99, because the limit is good at once where its stop is met:
    // 98 and one tick of slippage. With a distance the exact depth booked the level.
    CHECK(fills[0].resolved_price == 99);
    CHECK(fills[0].cursor.point.path_phase == NativePathPhase::High);
}

// The chart closes at 98 and its smaller bar at 102. The chart's own close "is
// then no price for a program's orders" (native-engine.md, "Sub-bars"). The next
// bar opens at 98: "An opening that has reached the limit trades it at that
// price" (native_run_spec.hpp).
void exact_depth_waits_for_the_next_opening() {
    Host h;
    auto s = limit_spec("closing-depth", 0);
    s.input_tf = s.script_tf = "2";
    s.price_tick = 1;
    s.limit_fill_penetration_ticks = 2;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    IntrabarPath::lower_tf lower;
    lower.tf = "1";
    lower.bars = {ohlc(0, 105, 106, 101, 102), ohlc(2, 98, 98, 98, 98)};
    s.intrabar.value = lower;
    h.beginning = [](Host& b) {
        put(b, {no::Transact{1}, "buy", "", no::Limit{100}});
    };
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    const Bar chart[]{ohlc(0, 105, 106, 98, 98), ohlc(2, 98, 98, 98, 98)};
    h.run(chart, 2);
    completed(h);
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 1);
    // expectation corrected: bar 0's close -> bar 1's opening, because "what
    // stands or is sent there has its next look at the next opening".
    CHECK(fills[0].interval_index() == 1);
    CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills[0].raw_price == 98);
    CHECK(fills[0].resolved_price == 98);
}

// The same sentence for a buy limit: 10.8 and 10.995 work at 10, which an opening at 11 does not
// reach, and a level half a billionth of a tick under 11 is the tick 11 and trades there.
void placement_keeps_the_working_level() {
    struct Row {
        double start;
        double level;
        std::size_t expected;
    };
    // expectation corrected: a fill at 11 -> none for 10.995, because 0.005 of a tick is more
    // than a billionth of one. As in version 1.16.0.
    for (const Row& row : {Row{10, 10.8, 0}, Row{12, 10.995, 0}, Row{12, 11 - 5e-10, 1}}) {
        Host h;
        h.set_syminfo_metadata("pricescale", 1);
        auto s = limit_spec("placement-level", 0);
        s.price_tick = 1;
        s.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
        s.close_execution = NativeCloseExecution::NextEligiblePoint;
        h.calculation = [level = row.level](Host& b) {
            if (b.calculations != 1) return;
            put(b, {no::Transact{1}, "level", "", no::Limit{level}});
        };
        run(h, s, {row.start, 11});
        completed(h);
        const auto fills = events<no::ExecutionAppliedEvent>(h);
        const std::size_t expected = row.expected;
        CHECK(fills.size() == expected);
        CHECK(h.native_working_requests().size() == 1 - expected);
        for (const auto& fill : fills) CHECK(fill.resolved_price == 11);
    }
}

}  // namespace

int main() {
    test("the tick alone places the stop", price_tick_alone_places_the_stop);
    test("no depth at activation", no_depth_at_activation);
    test("exact depth behind the chart's own close", exact_depth_waits_for_the_next_opening);
    test("placement keeps the working level", placement_keeps_the_working_level);
    test("fractional limit waits for its tick", fractional_limit_waits_for_its_tick);
    test("crossing-is-capped-or-carried", crossing_is_capped_or_carried);
    test("opening depth", opening_needs_no_depth);
    test("opening tick", opening_uses_the_tick_on_the_limits_side);
    test("gap-open-books-the-print", gap_open_books_the_print);
    test("better open with slippage", better_open_with_slippage);
    test("take-profit with slippage", take_profit_with_slippage);
    test("reached when sent", reached_when_sent);
    test("cash buys at the slipped price", cash_buys_at_the_slipped_price);
    test("untouched-level-gates-both", untouched_level_gates_both);
    test("zero-slippage-books-the-level-on-both", zero_slippage_books_the_level_on_both);
    test("host-terms-past-the-level", host_terms_past_the_level);
    std::printf("test_native_limit_fill_through: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
